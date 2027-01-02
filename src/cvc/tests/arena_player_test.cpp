/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// What an arena's host is given, without a game: the `arena:` block (arena_spec.h), the hand-made
// levels it names, the message a sandboxed application's process gets, the bindings a scheme keeps
// in state (control_bindings.h), and one local player's keys and gamepad as an intent
// (arena_player.h). Every frame's length is given, so no test reads the time.

#include <clocale>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cvc/ariadne/arena.h>
#include <cvc/ariadne/arena_player.h>
#include <cvc/ariadne/arena_spec.h>
#include <cvc/ariadne/control_bindings.h>
#include <cvc/ariadne/controls.h>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/keys.h>
#include <cvc/ariadne/value.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/types.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <gtest/gtest.h>
#include <initializer_list>
#include <locale>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ra = cvc::ariadne;
namespace arena = cvc::ariadne::arena;
namespace se = cvc::state_exec;
using ra::Value;

namespace {

// ── a block, as the loader hands it over ───────────────────────────────────────────────────────
Value t(const std::string &text) {
  Value v;
  v.scalar = text;
  return v;
}
Value list(std::initializer_list<const char *> items) {
  Value v;
  v.kind = Value::Kind::Sequence;
  for (const char *i : items)
    v.items.push_back(t(i));
  return v;
}
Value map(std::initializer_list<Value::Entry> entries) {
  Value v;
  v.kind = Value::Kind::Map;
  v.entries.assign(entries.begin(), entries.end());
  return v;
}
bool same(const Value &a, const Value &b) {
  if (a.kind != b.kind || a.scalar != b.scalar || a.items.size() != b.items.size() ||
      a.entries.size() != b.entries.size())
    return false;
  for (std::size_t i = 0; i < a.items.size(); ++i)
    if (!same(a.items[i], b.items[i]))
      return false;
  for (std::size_t i = 0; i < a.entries.size(); ++i)
    if (a.entries[i].first != b.entries[i].first || !same(a.entries[i].second, b.entries[i].second))
      return false;
  return true;
}

using lines = std::vector<std::string>;

void put(cvc::app &app, const std::string &path, const std::string &value) {
  app.root()(path).value(value);
}

// ── levels ──────────────────────────────────────────────────────────────────────────────────────
// A level of one brick, in the bottom row at column `c`, as a row and as the whole.
std::string brick_row(int c) {
  std::string row(12, '.');
  row[static_cast<std::size_t>(c)] = '1';
  return row;
}
std::string rows_text(int c) {
  std::string out;
  for (int r = 0; r < 7; ++r)
    out += "............,";
  return out + brick_row(c);
}
// The column of that brick: which level this is.
int column_of(const arena::level &l) {
  for (int c = 0; c < arena::kCols; ++c)
    if (l.cells[(arena::kRows - 1) * arena::kCols + c] == 1)
      return c;
  return -1;
}
std::vector<int> columns_of(const std::vector<arena::level> &levels) {
  std::vector<int> out;
  for (const arena::level &l : levels)
    out.push_back(column_of(l));
  return out;
}
// The same rows as a JSON array leaves them: children 0 to 7; the count is the caller's to write.
void put_items(cvc::app &app, const std::string &path, int c, int items = 8) {
  for (int r = 0; r < items; ++r)
    put(app, path + "." + std::to_string(r), r < 7 ? std::string(12, '.') : brick_row(c));
}
ra::arena_spec spec_with_levels(const std::string &key) {
  ra::arena_spec spec;
  spec.levels_key = key;
  return spec;
}

// ── a player ────────────────────────────────────────────────────────────────────────────────────
constexpr double kFrame = 1.0 / 60.0;

// One player in the document at `doc`, what the scope has written by hand.
struct seat {
  cvc::app app;
  ra::arena_player player;

  explicit seat(int number = 1, double heartbeat_s = 0.0)
      : player(app, {"doc", number, heartbeat_s}) {}

  void on(bool yes) { put(app, "doc.ariadne.input.on", yes ? "1" : "0"); }
  void keys(const std::string &json) { put(app, "doc.ariadne.input.keys", json); }
  void pad(const std::string &json, int slot = 0) {
    put(app, "doc.ariadne.input.pads." + std::to_string(slot), json);
  }
  ra::arena_player::input frame(double dt = kFrame, bool launch_starts = false) {
    return player.update(dt, launch_starts);
  }
  // The gate opens with nothing held.
  void open() {
    on(true);
    const ra::arena_player::input in = frame(0.0);
    EXPECT_TRUE(in.on);
    EXPECT_EQ(in.intent.steer, 0.0);
    EXPECT_FALSE(in.intent.jump);
  }
};

} // namespace

// ── the block ───────────────────────────────────────────────────────────────────────────────────

TEST(ArenaSpec, AnEmptyBlockIsTheDefaults) {
  ra::arena_spec s;
  s.group = "from before";
  lines warnings;
  ASSERT_TRUE(ra::parse_arena_spec(map({}), s, warnings));
  EXPECT_EQ(warnings, lines());
  EXPECT_EQ(s.game.kernel, "bricks@1");
  EXPECT_EQ(s.game.plant, "kinematic");
  EXPECT_EQ(s.game.rules.hz, 120);
  EXPECT_EQ(s.game.rules.seats, 4u);
  EXPECT_EQ(s.game.rules.bots, 0);
  EXPECT_EQ(s.game.rules.seed, arena::kExampleSeed);
  EXPECT_EQ(s.game.rules.ball_speed, 11.0);
  EXPECT_FALSE(s.game.rules.built) << "the world builds them";
  EXPECT_FALSE(s.attract);
  EXPECT_EQ(s.levels_key, "");
  EXPECT_EQ(s.group, "");
  EXPECT_EQ(s.draw.bind, "");
  EXPECT_EQ(s.draw.lanes, "lane");
  EXPECT_EQ(s.draw.banner, "banner");
  EXPECT_EQ(s.draw.frames.brick[5], 5);
  EXPECT_EQ(s.draw.frames.fast, 8);
  EXPECT_TRUE(same(s.block, map({})));
}

// A key with nothing after it is one that is not there.
TEST(ArenaSpec, AKeyWithNothingAfterItIsItsDefault) {
  ra::arena_spec s;
  lines warnings;
  ASSERT_TRUE(ra::parse_arena_spec(map({{"kind", t("")},
                                        {"hz", t("")},
                                        {"start", t("")},
                                        {"levels", t("")},
                                        {"rules", map({{"lives", t("")}})},
                                        {"bots", t("")},
                                        {"draw", t("")}}),
                                   s, warnings));
  EXPECT_EQ(warnings, lines());
  EXPECT_EQ(s.game.kernel, "bricks@1");
  EXPECT_EQ(s.game.rules.hz, 120);
  EXPECT_EQ(s.game.rules.lives, 3u);
  EXPECT_EQ(s.game.rules.bots, 0);
}

TEST(ArenaSpec, EveryKeyIsRead) {
  const Value block =
      map({{"kind", t("bricks@1")},
           {"plant", t("kinematic")},
           {"hz", t("240")},
           {"seats", t("3")},
           {"start", t("attract")},
           {"levels", map({{"generator", t("bricks_levels@1")}, {"seed", t("42")}})},
           {"rules",
            map({{"lives", t("2")},         {"paddle_w", t("4")},     {"goalie_scale", t("1.5")},
                 {"ball_r", t("0.3")},      {"brick_w", t("1.5")},    {"brick_h", t("0.7")},
                 {"ball_speed", t("12")},   {"ball_min", t("10")},    {"ball_max", t("22")},
                 {"paddle_speed", t("18")}, {"angle_k", t("1.25")},   {"min_vy_share", t("0.3")},
                 {"serve_balls", t("2")},   {"autolaunch_s", t("0")}, {"hold_s", t("15")},
                 {"stall_s", t("3")},       {"unstick_s", t("8")},    {"unstick_cos", t("0.8")},
                 {"unstick_sin", t("0.6")}, {"split_cos", t("0.6")},  {"split_sin", t("0.8")}})},
           {"bots", list({"2", "4"})},
           {"controls", map({{"group", t("Tierwall")}})},
           {"draw", map({{"bind", t("game")},
                         {"shapes", map({{"balls", t("s1")},
                                         {"paddles", t("s2")},
                                         {"goalie", t("s3")},
                                         {"bricks", t("s4")},
                                         {"lanes", t("s5")},
                                         {"tags", t("s6")},
                                         {"score", t("")},
                                         {"lives", t("s8")},
                                         {"level", t("s9")},
                                         {"banner", t("s10")}})},
                         {"frames", map({{"brick", list({"10", "11", "12", "13", "14", "15"})},
                                         {"cracked", list({"16", "17"})},
                                         {"steel", t("18")},
                                         {"split", t("19")},
                                         {"paddle", t("20")},
                                         {"flash", t("21")},
                                         {"goalie", t("22")},
                                         {"rescue", t("23")},
                                         {"ball", t("24")},
                                         {"neutral", t("25")},
                                         {"fast", t("26")}})}})}});
  ra::arena_spec s;
  lines warnings;
  ASSERT_TRUE(ra::parse_arena_spec(block, s, warnings));
  EXPECT_EQ(warnings, lines());
  const arena::rules &r = s.game.rules;
  EXPECT_EQ(r.hz, 240);
  EXPECT_EQ(r.seats, 3u);
  EXPECT_TRUE(s.attract);
  EXPECT_EQ(r.seed, 42u);
  EXPECT_EQ(r.lives, 2u);
  EXPECT_EQ(r.paddle_w, 4.0);
  EXPECT_EQ(r.goalie_scale, 1.5);
  EXPECT_EQ(r.ball_r, 0.3);
  EXPECT_EQ(r.brick_w, 1.5);
  EXPECT_EQ(r.brick_h, 0.7);
  EXPECT_EQ(r.ball_speed, 12.0);
  EXPECT_EQ(r.ball_min, 10.0);
  EXPECT_EQ(r.ball_max, 22.0);
  EXPECT_EQ(r.paddle_speed, 18.0);
  EXPECT_EQ(r.angle_k, 1.25);
  EXPECT_EQ(r.min_vy_share, 0.3);
  EXPECT_EQ(r.serve_balls, 2u);
  EXPECT_EQ(r.autolaunch_s, 0.0);
  EXPECT_EQ(r.hold_s, 15.0);
  EXPECT_EQ(r.stall_s, 3.0);
  EXPECT_EQ(r.unstick_s, 8.0);
  EXPECT_EQ(r.unstick_cos, 0.8);
  EXPECT_EQ(r.unstick_sin, 0.6);
  EXPECT_EQ(r.split_cos, 0.6);
  EXPECT_EQ(r.split_sin, 0.8);
  EXPECT_EQ(r.bots, 0b1010);
  EXPECT_EQ(s.group, "Tierwall");
  const ra::arena_draw_spec &d = s.draw;
  EXPECT_EQ(d.bind, "game");
  EXPECT_EQ((lines{d.balls, d.paddles, d.goalie, d.bricks, d.lanes, d.tags, d.score, d.lives,
                   d.level, d.banner}),
            (lines{"s1", "s2", "s3", "s4", "s5", "s6", "", "s8", "s9", "s10"}));
  const ra::arena_draw_spec::frame_numbers &f = d.frames;
  EXPECT_EQ((std::vector<int>{f.brick[0], f.brick[1], f.brick[2], f.brick[3], f.brick[4],
                              f.brick[5], f.cracked[0], f.cracked[1], f.steel, f.split, f.paddle,
                              f.flash, f.goalie, f.rescue, f.ball, f.neutral, f.fast}),
            (std::vector<int>{10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26}));
  EXPECT_TRUE(same(s.block, block)) << "as written: a sandboxed application's process reads it";
}

// What a sandboxed application's process reads is the block's own: no key it does not have, in any
// of its maps, and of two with one name the first, the one that counts.
TEST(ArenaSpec, TheBlockItKeepsHasItsOwnKeysOnceEach) {
  ra::arena_spec s;
  lines warnings;
  ASSERT_TRUE(ra::parse_arena_spec(
      map({{"x-note", t("a comment")},
           {"hz", t("60")},
           {"mystery", map({{"hz", t("120")}})},
           {"hz", t("240")},
           {"rules", map({{"gravity", t("9.8")}, {"lives", t("2")}, {"lives", t("5")}})},
           {"levels", map({{"x-note", list({"a", "b"})}, {"seed", t("42")}})},
           {"controls", map({{"colour", t("red")}})},
           {"draw", map({{"shapes", map({{"stars", t("s1")}, {"balls", t("s2")}})},
                         {"frames", map({{"steel", t("9")}, {"gold", t("10")}})}})}}),
      s, warnings));
  EXPECT_EQ(warnings.size(), 5u) << "one for each unknown key, none for a comment";
  EXPECT_EQ(s.game.rules.hz, 60);
  EXPECT_EQ(s.game.rules.lives, 2u);
  EXPECT_TRUE(same(s.block, map({{"hz", t("60")},
                                 {"rules", map({{"lives", t("2")}})},
                                 {"levels", map({{"seed", t("42")}})},
                                 {"controls", map({})},
                                 {"draw", map({{"shapes", map({{"balls", t("s2")}})},
                                               {"frames", map({{"steel", t("9")}})}})}})));
}

// Nothing the block holds is long, so that it fits one message to a process.
TEST(ArenaSpec, ATooLongTextOrListRefusesTheBlock) {
  const auto refusal = [](Value block) {
    ra::arena_spec s;
    lines warnings;
    return ra::parse_arena_spec(block, s, warnings) ? lines{"(taken)"} : warnings;
  };
  const Value longest = t(std::string(1024, 'a')), longer = t(std::string(1025, 'a'));
  const std::string why = ": holds a text of more than 1024 characters";
  const auto group = [](const Value &v) { return map({{"controls", map({{"group", v}})}}); };
  const auto bind = [](const Value &v) { return map({{"draw", map({{"bind", v}})}}); };
  const auto balls = [](const Value &v) {
    return map({{"draw", map({{"shapes", map({{"balls", v}})}})}});
  };
  const auto keys = [](const Value &v) { return map({{"levels", map({{"rows", v}})}}); };
  EXPECT_EQ(refusal(group(longest)), lines{"(taken)"});
  EXPECT_EQ(refusal(bind(longest)), lines{"(taken)"});
  EXPECT_EQ(refusal(balls(longest)), lines{"(taken)"});
  EXPECT_EQ(refusal(keys(longest)), lines{"(taken)"});
  EXPECT_EQ(refusal(group(longer)), lines{"arena.controls.group" + why});
  EXPECT_EQ(refusal(bind(longer)), lines{"arena.draw.bind" + why});
  EXPECT_EQ(refusal(balls(longer)), lines{"arena.draw.shapes.balls" + why});
  EXPECT_EQ(refusal(keys(longer)), lines{"arena.levels.rows" + why});
  const Value digits = t("11." + std::string(2000, '0')); // a number all the same
  EXPECT_EQ(refusal(map({{"rules", map({{"ball_speed", digits}})}})),
            lines{"arena.rules.ball_speed" + why});
  EXPECT_EQ(refusal(map({{"bots", list({"1", "2", "3", "4"})}})), lines{"(taken)"});
  EXPECT_EQ(refusal(map({{"bots", list({"1", "1", "1", "1", "1"})}})),
            lines{"arena.bots: names more than 4 seats"});
  const Value zeros = t(std::string(40, '0') + "1"); // in a list no key's limit sees it
  Value bots = list({"2"});
  bots.items.push_back(zeros);
  EXPECT_EQ(refusal(map({{"bots", bots}})).size(), 1u);
  EXPECT_NE(refusal(map({{"bots", bots}})), lines{"(taken)"});
}

// A seed is 64 bits: past 2^53 a double would lose its last digits.
TEST(ArenaSpec, ASeedKeepsAllItsDigits) {
  for (const auto &[text, seed] : std::vector<std::pair<const char *, std::uint64_t>>{
           {"9007199254740993", 9007199254740993ull},
           {"18446744073709551615", 18446744073709551615ull}}) {
    ra::arena_spec s;
    lines warnings;
    ASSERT_TRUE(ra::parse_arena_spec(map({{"levels", map({{"seed", t(text)}})}}), s, warnings));
    EXPECT_EQ(s.game.rules.seed, seed);
    EXPECT_EQ(warnings, lines());
  }
}

// `bots:` takes one seat as it takes a list.
TEST(ArenaSpec, OneBotNeedsNoList) {
  ra::arena_spec s;
  lines warnings;
  ASSERT_TRUE(ra::parse_arena_spec(map({{"bots", t("3")}}), s, warnings));
  EXPECT_EQ(s.game.rules.bots, 0b0100);
}

// An unknown kernel's rules are not this one's, so nothing is said of them.
TEST(ArenaSpec, AnUnknownKernelOrPlantIsOneWarningNamingWhatRuns) {
  const Value rules = map({{"gravity", t("9.8")}, {"lives", t("many")}});
  ra::arena_spec s;
  s.group = "from before";
  lines warnings;
  EXPECT_FALSE(ra::parse_arena_spec(map({{"kind", t("pong@1")}, {"rules", rules}}), s, warnings));
  EXPECT_EQ(warnings, lines{"arena.kind: no arena kernel 'pong@1' (this build runs bricks@1)"});
  EXPECT_EQ(s.group, "from before") << "a refused block changes nothing";
  warnings.clear();
  EXPECT_FALSE(ra::parse_arena_spec(map({{"plant", t("jolt")}, {"rules", rules}}), s, warnings));
  EXPECT_EQ(warnings, lines{"arena.plant: no arena plant 'jolt' (this build runs kinematic)"});
}

TEST(ArenaSpec, ARefusedBlockIsOneWarningAndNoArena) {
  const auto rule = [](const char *name, const char *value) {
    return Value::Entry("rules", map({{name, t(value)}}));
  };
  const auto level = [](const char *name, const char *value) {
    return Value::Entry("levels", map({{name, t(value)}}));
  };
  const auto turn = [](const char *cosine, const char *c, const char *sine, const char *s) {
    return Value::Entry("rules", map({{cosine, t(c)}, {sine, t(s)}}));
  };
  const std::string angle = ", wants the cosine (above 0) and the sine (0 or more) of one angle, "
                            "to about three decimals";
  struct refusal {
    std::vector<Value::Entry> entries;
    std::string warning;
  };
  const std::vector<refusal> refusals = {
      {{{"hz", t("100")}}, "arena.hz: must be 60, 120 or 240"},
      {{{"hz", t("fast")}}, "arena.hz: 'fast' is not a whole number from 0 to 1000000"},
      {{{"seats", t("5")}}, "arena.seats: must be 1 to 4"},
      {{{"seats", t("1")}, {"bots", list({"1"})}},
       "arena.bots: every bots: seat must be an enabled seat"},
      {{{"bots", list({"4", "5"})}}, "arena.bots: '5' is not a seat (1 to 4)"},
      {{{"start", t("later")}}, "arena.start: 'later' is neither play nor attract"},
      {{rule("ball_speed", "30")},
       "arena.rules: ball_speed: must satisfy 0 < ball_min <= ball_speed <= ball_max"},
      {{rule("ball_speed", "11,5")}, "arena.rules.ball_speed: '11,5' is not a number"},
      {{rule("hold_s", "nan")}, "arena.rules.hold_s: 'nan' is not a number"},
      {{rule("serve_balls", "1.5")},
       "arena.rules.serve_balls: '1.5' is not a whole number from 0 to 1000000"},
      {{rule("lives", "9")}, "arena.rules: lives: must be at least 1 and at most lives_max"},
      {{{"rules", list({"lives"})}}, "arena.rules: a list is not a map"},
      {{rule("unstick_s", "0")}, "arena.rules.unstick_s: must be above 0"},
      {{rule("unstick_s", "-1")}, "arena.rules.unstick_s: must be above 0"},
      {{turn("split_cos", "0.9", "split_sin", "0.3")},
       "arena.rules.split_cos: with split_sin" + angle},
      {{rule("split_cos", "0.6")}, "arena.rules.split_cos: with split_sin" + angle},
      {{turn("unstick_cos", "0.97", "unstick_sin", "0.26")},
       "arena.rules.unstick_cos: with unstick_sin" + angle},
      {{turn("unstick_cos", "-0.6", "unstick_sin", "0.8")},
       "arena.rules.unstick_cos: with unstick_sin" + angle},
      {{turn("unstick_cos", "0.6", "unstick_sin", "-0.8")},
       "arena.rules.unstick_cos: with unstick_sin" + angle},
      {{level("generator", "other@1")},
       "arena.levels.generator: no arena level generator "
       "'other@1' (this build runs bricks_levels@1)"},
      {{level("seed", "-1")},
       "arena.levels.seed: '-1' is not a whole number from 0 to 18446744073709551615"},
      {{level("seed", "18446744073709551616")},
       "arena.levels.seed: '18446744073709551616' is not a whole number from 0 to "
       "18446744073709551615"},
      {{{"controls", map({{"group", list({"a"})}})}}, "arena.controls.group: a list is not a text"},
      {{{"draw", map({{"frames", map({{"brick", list({"0", "1"})}})}})}},
       "arena.draw.frames.brick: wants a list of 6 whole numbers"},
  };
  for (const refusal &r : refusals) {
    Value block = map({{"unheard_of", t("1")}});
    block.entries.insert(block.entries.end(), r.entries.begin(), r.entries.end());
    ra::arena_spec s;
    lines warnings;
    EXPECT_FALSE(ra::parse_arena_spec(block, s, warnings)) << r.warning;
    EXPECT_EQ(warnings, lines{r.warning}) << "not of the ignored key as well";
  }
  ra::arena_spec s;
  lines warnings;
  EXPECT_FALSE(ra::parse_arena_spec(t("bricks@1"), s, warnings));
  EXPECT_EQ(warnings, lines{"arena: is not a map"});
}

// A turn's cosine and sine as people write them, the schema's own defaults among them, are scaled
// to the unit length the kernel wants; a pair it takes keeps its bits.
TEST(ArenaSpec, ATurnIsWrittenToThreeDecimals) {
  const arena::rules own;
  struct turn {
    std::vector<Value::Entry> rules;
    double within; // how far from 15 and 20 degrees the text is
  };
  const std::vector<turn> turns = {
      {{{"unstick_cos", t("0.9659258")}, {"unstick_sin", t("0.2588190")}}, 1e-7},
      {{{"split_cos", t("0.9396926")}, {"split_sin", t("0.3420201")}}, 1e-7},
      {{{"unstick_cos", t("0.966")}, {"unstick_sin", t("0.259")}}, 1e-3},
      {{{"split_cos", t("0.940")}, {"split_sin", t("0.342")}}, 1e-3},
      // One of a pair goes with the other's default.
      {{{"unstick_cos", t("0.9659258")}, {"split_sin", t("0.3420201")}}, 1e-7},
      {{{"unstick_sin", t("0.259")}, {"split_cos", t("0.940")}}, 1e-3},
  };
  for (std::size_t i = 0; i < turns.size(); ++i) {
    SCOPED_TRACE(i);
    Value rules = map({});
    rules.entries = turns[i].rules;
    ra::arena_spec s;
    lines warnings;
    ASSERT_TRUE(ra::parse_arena_spec(map({{"rules", rules}}), s, warnings))
        << ::testing::PrintToString(warnings);
    EXPECT_EQ(warnings, lines());
    arena::rules built = s.game.rules;
    std::string why;
    EXPECT_TRUE(arena::build_rules(built, &why)) << why;
    EXPECT_NEAR(built.unstick_cos, own.unstick_cos, turns[i].within);
    EXPECT_NEAR(built.unstick_sin, own.unstick_sin, turns[i].within);
    EXPECT_NEAR(built.split_cos, own.split_cos, turns[i].within);
    EXPECT_NEAR(built.split_sin, own.split_sin, turns[i].within);
  }
  // 5.6e-15 past unit length: scaling it would change its last bits.
  ra::arena_spec s;
  lines warnings;
  ASSERT_TRUE(ra::parse_arena_spec(map({{"rules", map({{"split_cos", t("0.9396926207859")},
                                                       {"split_sin", t("0.3420201433257")}})}}),
                                   s, warnings));
  EXPECT_EQ(s.game.rules.split_cos, 0.9396926207859);
  EXPECT_EQ(s.game.rules.split_sin, 0.3420201433257);
  EXPECT_EQ(s.game.rules.unstick_cos, own.unstick_cos);
  EXPECT_EQ(s.game.rules.unstick_sin, own.unstick_sin);
}

TEST(ArenaSpec, AKeyItHasNotIsIgnoredWithOneWarning) {
  ra::arena_spec s;
  lines warnings;
  ASSERT_TRUE(ra::parse_arena_spec(map({{"speed", t("fast")},
                                        {"hz", t("60")},
                                        {"levels", map({{"count", t("2")}})},
                                        {"rules", map({{"gravity", t("9.8")}, {"lives", t("5")}})},
                                        {"controls", map({{"keys", t("A")}})},
                                        {"draw", map({{"canvas", t("c")},
                                                      {"shapes", map({{"paddle", t("p")}})},
                                                      {"frames", map({{"gold", t("3")}})}})}}),
                                   s, warnings));
  EXPECT_EQ(warnings, (lines{"arena.levels: has no key 'count' — ignored",
                             "arena.rules: has no key 'gravity' — ignored",
                             "arena.controls: has no key 'keys' — ignored",
                             "arena.draw: has no key 'canvas' — ignored",
                             "arena.draw.shapes: has no key 'paddle' — ignored",
                             "arena.draw.frames: has no key 'gold' — ignored",
                             "arena: has no key 'speed' — ignored"}));
  EXPECT_EQ(s.game.rules.hz, 60) << "the rest of the block counts";
  EXPECT_EQ(s.game.rules.lives, 5u);
}

TEST(ArenaSpec, AnXKeyIsAComment) {
  ra::arena_spec s;
  lines warnings;
  ASSERT_TRUE(ra::parse_arena_spec(
      map({{"x-why", t("a demo")}, {"rules", map({{"x-hard", t("yes")}, {"lives", t("5")}})}}), s,
      warnings));
  EXPECT_EQ(warnings, lines{});
  EXPECT_EQ(s.game.rules.lives, 5u);
}

// The host writes at draw.bind and reads at levels.rows with no check of its own: neither may leave
// the document's scope or name what the runtime keeps in it, however the path is spelled.
TEST(ArenaSpec, AStateKeyThatIsNotTheDocumentsIsRefused) {
  const auto with = [](const std::string &section, const std::string &key,
                       const std::string &path) { return map({{section, map({{key, t(path)}})}}); };
  const std::vector<std::pair<std::string, std::string>> refused = {
      {"/shell.canvas", "'/shell.canvas' is outside the document's scope"},
      {"ariadne.input", "'ariadne.input' is the runtime's own (ariadne)"},
      {"tree.window", "'tree.window' is the runtime's own (tree)"},
      {"args", "'args' is the runtime's own (args)"},
      {"argv.0", "'argv.0' is the runtime's own (argv)"},
      {".ariadne.x", "'.ariadne.x' is the runtime's own (ariadne)"},
      {" tree . x", "' tree . x' is the runtime's own (tree)"},
      {" /shell.x", "' /shell.x' is outside the document's scope"},
      {"./shell.x", "'./shell.x' is outside the document's scope"},
      {".", "'.' is not a state key"}};
  for (const auto &[section, key] :
       std::vector<std::pair<std::string, std::string>>{{"draw", "bind"}, {"levels", "rows"}}) {
    for (const auto &[path, why] : refused) {
      ra::arena_spec s;
      lines warnings;
      EXPECT_FALSE(ra::parse_arena_spec(with(section, key, path), s, warnings)) << path;
      EXPECT_EQ(warnings, lines{"arena." + section + "." + key + ": " + why});
    }
    for (const char *path : {"game", "data.levels", "arena.field", "trees.a", "my.ariadne"}) {
      ra::arena_spec s;
      lines warnings;
      EXPECT_TRUE(ra::parse_arena_spec(with(section, key, path), s, warnings)) << path;
      EXPECT_EQ(section == "draw" ? s.draw.bind : s.levels_key, path);
      EXPECT_EQ(warnings, lines());
    }
  }
}

TEST(ArenaSpec, HandMadeLevelsTakeTheGeneratorsPlaceAndKeepTheSeed) {
  ra::arena_spec s;
  lines warnings;
  ASSERT_TRUE(ra::parse_arena_spec(
      map({{"levels", map({{"rows", t("my.levels")}, {"seed", t("5")}})}}), s, warnings));
  EXPECT_EQ(s.levels_key, "my.levels");
  EXPECT_EQ(s.game.rules.seed, 5u) << "it picks their bricks' tones";
  EXPECT_EQ(warnings, lines());
  ASSERT_TRUE(ra::parse_arena_spec(
      map({{"levels", map({{"rows", t("my.levels")}, {"generator", t("bricks_levels@1")}})}}), s,
      warnings));
  EXPECT_EQ(warnings, lines{"arena.levels.generator: rows: names the levels — ignored"});
}

// ── the levels ──────────────────────────────────────────────────────────────────────────────────

TEST(ArenaLevels, ASpecThatNamesNoneHasNone) {
  cvc::app app;
  std::vector<arena::level> out(1);
  EXPECT_EQ(ra::read_arena_levels(app, "doc", ra::arena_spec(), out), ra::arena_levels::none);
  EXPECT_TRUE(out.empty());
}

TEST(ArenaLevels, AreNumberedFromOneOrFromZeroWithoutAGap) {
  cvc::app app;
  std::vector<arena::level> out;
  const ra::arena_spec spec = spec_with_levels("lv");
  put(app, "lv.1.rows", rows_text(9)); // another scope's
  EXPECT_EQ(ra::read_arena_levels(app, "doc", spec, out), ra::arena_levels::waiting);
  put(app, "doc.lv.2.rows", rows_text(2));
  EXPECT_EQ(ra::read_arena_levels(app, "doc", spec, out), ra::arena_levels::waiting) << "no 1";
  put(app, "doc.lv.1.rows", rows_text(1));
  put(app, "doc.lv.10.rows", rows_text(10));
  EXPECT_EQ(ra::read_arena_levels(app, "doc", spec, out), ra::arena_levels::waiting) << "no 3";
  EXPECT_TRUE(out.empty());
  for (int n = 3; n < 10; ++n)
    put(app, "doc.lv." + std::to_string(n) + ".rows", rows_text(n));
  ASSERT_EQ(ra::read_arena_levels(app, "doc", spec, out), ra::arena_levels::ready);
  EXPECT_EQ(columns_of(out), (std::vector<int>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10})) << "by number";
  put(app, "doc.lv.0.rows", rows_text(0));
  ASSERT_EQ(ra::read_arena_levels(app, "doc", spec, out), ra::arena_levels::ready);
  EXPECT_EQ(columns_of(out), (std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10}));
  ASSERT_EQ(ra::read_arena_levels(app, "", spec, out), ra::arena_levels::ready) << "at the root";
  EXPECT_EQ(columns_of(out), std::vector<int>{9});
  EXPECT_EQ(arena::level_rows_text(out[0]).substr(7 * 13), brick_row(9));
}

// A text's rows may be spaced out, as a folded YAML text is.
TEST(ArenaLevels, ATextMayHaveSpaceAroundItsRows) {
  cvc::app app;
  std::string text = rows_text(4);
  for (std::size_t at = text.find(','); at != std::string::npos; at = text.find(',', at + 3))
    text.replace(at, 1, ",\n ");
  put(app, "doc.lv.1.rows", " " + text + "\n");
  std::vector<arena::level> out;
  std::string why;
  ASSERT_EQ(ra::read_arena_levels(app, "doc", spec_with_levels("lv"), out, &why),
            ra::arena_levels::ready)
      << why;
  EXPECT_EQ(columns_of(out), std::vector<int>{4});
}

// A JSON array's count is written after its items: until then the list is half written.
TEST(ArenaLevels, AListCountsOnceItsCountIsThere) {
  cvc::app app;
  const ra::arena_spec spec = spec_with_levels("lv");
  std::vector<arena::level> out;
  const auto read = [&] { return ra::read_arena_levels(app, "doc", spec, out); };
  put_items(app, "doc.lv.0.rows", 3, 5);
  EXPECT_EQ(read(), ra::arena_levels::waiting);
  put_items(app, "doc.lv.0.rows", 3);
  EXPECT_EQ(read(), ra::arena_levels::waiting) << "8 rows, but nobody said that is all";
  put(app, "doc.lv.0.rows", "8");
  ASSERT_EQ(read(), ra::arena_levels::ready);
  EXPECT_EQ(columns_of(out), std::vector<int>{3});
  put(app, "doc.lv", "2");
  EXPECT_EQ(read(), ra::arena_levels::waiting) << "a list of 2 levels, one of them there";
  put_items(app, "doc.lv.1.rows", 6);
  put(app, "doc.lv.1.rows", "8");
  ASSERT_EQ(read(), ra::arena_levels::ready);
  EXPECT_EQ(columns_of(out), (std::vector<int>{3, 6}));
}

// A program may say 0 first, then write the rows over several frames, then say 8.
TEST(ArenaLevels, AListWhoseCountIsBehindItsRowsWaits) {
  cvc::app app;
  const ra::arena_spec spec = spec_with_levels("lv");
  std::vector<arena::level> out;
  std::string why;
  const auto read = [&] { return ra::read_arena_levels(app, "doc", spec, out, &why); };
  put(app, "doc.lv.1.rows", "0");
  put_items(app, "doc.lv.1.rows", 3, 5);
  EXPECT_EQ(read(), ra::arena_levels::waiting) << why;
  put_items(app, "doc.lv.1.rows", 3);
  put(app, "doc.lv.1.rows", "7");
  EXPECT_EQ(read(), ra::arena_levels::waiting) << why;
  put(app, "doc.lv.1.rows", "8");
  ASSERT_EQ(read(), ra::arena_levels::ready) << why;
  EXPECT_EQ(columns_of(out), std::vector<int>{3});
}

TEST(ArenaLevels, ALevelTheKernelRefusesIsNamed) {
  cvc::app app;
  const ra::arena_spec spec = spec_with_levels("lv");
  std::vector<arena::level> out;
  std::string why;
  put(app, "doc.lv.1.rows", rows_text(1));
  std::string short_row = rows_text(2);
  short_row.pop_back();
  put(app, "doc.lv.2.rows", short_row);
  EXPECT_EQ(ra::read_arena_levels(app, "doc", spec, out, &why), ra::arena_levels::refused);
  EXPECT_EQ(why, "arena.levels.rows: lv.2: level rows: row 7 is 11 bytes, want 12");
  EXPECT_TRUE(out.empty()) << "not the first one alone";
}

// Which is said once all of them are there: a list still being written is looked through every
// frame, and none of its levels is parsed.
TEST(ArenaLevels, NoneIsParsedBeforeAllAreThere) {
  cvc::app app;
  const ra::arena_spec spec = spec_with_levels("lv");
  std::vector<arena::level> out;
  std::string why;
  put(app, "doc.lv.1.rows", "no level");
  put(app, "doc.lv.2.rows", "");
  EXPECT_EQ(ra::read_arena_levels(app, "doc", spec, out, &why), ra::arena_levels::waiting);
  EXPECT_EQ(why, "");
  put(app, "doc.lv.2.rows", rows_text(2));
  EXPECT_EQ(ra::read_arena_levels(app, "doc", spec, out, &why), ra::arena_levels::refused);
  EXPECT_EQ(why.rfind("arena.levels.rows: lv.1: ", 0), 0u) << why;
}

// A level that can never be one is refused at once, however much of it there is: it is not split
// and kept each frame while another is still to come.
TEST(ArenaLevels, ATooLongLevelIsRefusedAtOnce) {
  const std::string long_row(1100, '.');
  const std::vector<std::pair<std::string, std::string>> texts = {
      {"nine rows", rows_text(1) + "," + std::string(arena::kCols, '.')},
      {"a million commas", std::string(1 << 20, ',')},
      {"a long row", long_row},
      {"a list of nine", "9"},
      {"a list with a long row", "8"}};
  for (const auto &[what, text] : texts) {
    cvc::app app;
    const ra::arena_spec spec = spec_with_levels("lv");
    std::vector<arena::level> out;
    std::string why;
    put(app, "doc.lv.1.rows", text);
    put(app, "doc.lv.1.rows.0", long_row);
    put(app, "doc.lv.2.rows", "");
    EXPECT_EQ(ra::read_arena_levels(app, "doc", spec, out, &why), ra::arena_levels::refused)
        << what;
    EXPECT_EQ(why, "arena.levels.rows: lv.1.rows holds more than 8 rows of 12, or a text of more "
                   "than 1024 characters")
        << what;
  }
}

// More than a thousand are refused at once, whole or not, so nobody goes on reading them.
TEST(ArenaLevels, AThousandAtMost) {
  cvc::app app;
  const ra::arena_spec spec = spec_with_levels("lv");
  std::vector<arena::level> out;
  std::string why;
  for (int n = 1; n <= 1000; ++n)
    put(app, "doc.lv." + std::to_string(n) + ".rows", rows_text(n % arena::kCols));
  ASSERT_EQ(ra::read_arena_levels(app, "doc", spec, out, &why), ra::arena_levels::ready) << why;
  ASSERT_EQ(out.size(), 1000u);
  EXPECT_EQ(column_of(out.back()), 1000 % arena::kCols);
  put(app, "doc.lv.1001.rows", "");
  EXPECT_EQ(ra::read_arena_levels(app, "doc", spec, out, &why), ra::arena_levels::refused);
  EXPECT_EQ(why, "arena.levels.rows: lv holds 1001 levels, more than 1000");
  EXPECT_TRUE(out.empty());
}

// A document's dataset is a link to the store's node, which a worker writes: its first level may be
// whole before its second is begun, and only the status says that all are there.
TEST(ArenaLevels, ADatasetsLevelsAreReadOnceItIsReady) {
  cvc::app app;
  app.root()("doc.data.lv").linkTo("__store.k", cvc::state::link_mode::transparent);
  const ra::arena_spec spec = spec_with_levels("data.lv.json");
  std::vector<arena::level> out;
  std::string why;
  const auto read = [&] { return ra::read_arena_levels(app, "doc", spec, out, &why); };
  EXPECT_EQ(read(), ra::arena_levels::waiting) << "not asked for yet";
  put(app, "__store.k.status", "decoding");
  put_items(app, "__store.k.json.0.rows", 5);
  put(app, "__store.k.json.0.rows", "8");
  EXPECT_EQ(read(), ra::arena_levels::waiting);
  put_items(app, "__store.k.json.1.rows", 7);
  put(app, "__store.k.json.1.rows", "8");
  put(app, "__store.k.json", "2");
  EXPECT_EQ(read(), ra::arena_levels::waiting);
  put(app, "__store.k.status", "ready");
  ASSERT_EQ(read(), ra::arena_levels::ready) << why;
  EXPECT_EQ(columns_of(out), (std::vector<int>{5, 7}));
  EXPECT_EQ(why, "");
}

// `load: lazy`: the dataset loads when somebody asks for it, which reading its levels does, by the
// document's own name for it.
TEST(ArenaLevels, ALazyDatasetIsAskedFor) {
  for (const char *at : {"", "doc", "doc.mounts.b"}) {
    SCOPED_TRACE(at);
    const std::string scope = at;
    cvc::app app;
    const std::string dataset = scope.empty() ? "data.walls" : scope + ".data.walls";
    ra::DataSpec walls;
    walls.name = "walls";
    walls.generate = "bricks_levels";
    walls.lazy = true;
    const std::shared_ptr<ra::DataStore> store = ra::DataStore::of(app);
    store->bind(scope, walls);
    ASSERT_EQ(ra::data_status(app, dataset), "idle");
    std::vector<arena::level> out;
    std::string why;
    const ra::arena_spec spec = spec_with_levels("data.walls");
    EXPECT_EQ(ra::read_arena_levels(app, scope, spec, out, &why), ra::arena_levels::waiting);
    ASSERT_NE(ra::data_status(app, dataset), "idle") << "nobody else asks for it";
    ASSERT_TRUE(store->wait(dataset, 30));
    ASSERT_EQ(ra::read_arena_levels(app, scope, spec, out, &why), ra::arena_levels::ready) << why;
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(out[0].digest, "6eba073629c378b2d14bbe79e03a996a869ced28081738c517a63f0df7f3b5a7");
  }
}

// A generator's outputs are the dataset's own children, beside its status and the rest.
TEST(ArenaLevels, ADatasetMayBeTheListItself) {
  cvc::app app;
  app.root()("doc.data.lv").linkTo("__store.k", cvc::state::link_mode::transparent);
  put(app, "__store.k", "ready");
  put(app, "__store.k.status", "ready");
  put(app, "__store.k.rev", "1");
  put(app, "__store.k.1.rows", rows_text(3));
  put(app, "__store.k.1.digest", "not a level's rows");
  std::vector<arena::level> out;
  ASSERT_EQ(ra::read_arena_levels(app, "doc", spec_with_levels("data.lv"), out),
            ra::arena_levels::ready);
  EXPECT_EQ(columns_of(out), std::vector<int>{3});
}

// Nothing more comes of a dataset that failed, nor of one that is ready: its reader is told.
TEST(ArenaLevels, ADatasetWithoutThemIsRefused) {
  cvc::app app;
  const ra::arena_spec spec = spec_with_levels("data.lv.json");
  std::vector<arena::level> out;
  std::string why;
  const auto read = [&] { return ra::read_arena_levels(app, "doc", spec, out, &why); };
  put(app, "doc.data.lv.error", "404");
  put(app, "doc.data.lv.status", "error");
  EXPECT_EQ(read(), ra::arena_levels::refused);
  EXPECT_EQ(why, "arena.levels.rows: data.lv.json: its dataset failed: 404");
  put(app, "doc.data.lv.status", "ready");
  EXPECT_EQ(read(), ra::arena_levels::refused);
  EXPECT_EQ(why, "arena.levels.rows: data.lv.json is not in its dataset");
  put(app, "doc.data.lv.json.name", "no levels");
  EXPECT_EQ(read(), ra::arena_levels::refused);
  EXPECT_EQ(why, "arena.levels.rows: data.lv.json holds no levels (data.lv.json.1.rows and on)");
  put(app, "doc.data.lv.json.3.rows", rows_text(3));
  EXPECT_EQ(read(), ra::arena_levels::refused);
  EXPECT_EQ(why, "arena.levels.rows: data.lv.json: its levels are not numbered from 1, or from 0, "
                 "without a gap");
}

// ── the message ─────────────────────────────────────────────────────────────────────────────────

namespace {
// As it crosses the pipe to the application's process.
se::value_t across(const se::value_t &message) { return se::decode_cbor(se::encode_cbor(message)); }

arena::level level_at(int c) {
  arena::level l;
  std::vector<std::string> rows(7, std::string(12, '.'));
  rows.push_back(brick_row(c));
  std::string why;
  EXPECT_TRUE(arena::parse_level_rows({rows.begin(), rows.end()}, l, &why)) << why;
  return l;
}
} // namespace

TEST(ArenaMessage, CarriesTheBlockAndTheLevelsAsTheyAre) {
  const Value block = map({{"levels", map({{"seed", t("18446744073709551615")}})},
                           {"rules", map({{"ball_speed", t("11.10")}, {"lives", t("")}})},
                           {"bots", list({"1", "2"})},
                           {"hz", t("60")},
                           {"hz", t("240")}}); // twice, in this order: the first one counts
  ra::arena_order out;
  std::string why;
  ASSERT_TRUE(ra::read_arena_message(
      across(ra::arena_message("ui.includes.g", &block, {level_at(2), level_at(8)})), out, &why))
      << why;
  EXPECT_EQ(out.scope, "ui.includes.g");
  EXPECT_TRUE(out.play);
  EXPECT_TRUE(same(out.block, block)) << "every scalar its own text, in order";
  EXPECT_EQ(columns_of(out.levels), (std::vector<int>{2, 8}));
  EXPECT_EQ(out.levels[1].digest, level_at(8).digest);
  ra::arena_spec s;
  lines warnings;
  ASSERT_TRUE(ra::parse_arena_spec(out.block, s, warnings));
  EXPECT_EQ(s.game.rules.seed, 18446744073709551615ull);
  EXPECT_EQ(s.game.rules.hz, 60);
}

TEST(ArenaMessage, WithoutABlockTheScopeHasNoArenaAnyMore) {
  ra::arena_order out;
  out.play = true;
  out.levels.push_back(level_at(1));
  ASSERT_TRUE(ra::read_arena_message(across(ra::arena_message("a.b", nullptr, {})), out));
  EXPECT_EQ(out.scope, "a.b");
  EXPECT_FALSE(out.play);
  EXPECT_TRUE(out.levels.empty());
}

// A key the block has not may hold anything, and the encoder refuses what nests 64 deep: that key
// does not cost a document its arena, nor does one longer than a message may be.
TEST(ArenaMessage, WhatTheBlockDoesNotHaveStaysBehind) {
  Value deep = t("bottom");
  for (int i = 0; i < 100; ++i) {
    Value outer;
    outer.kind = Value::Kind::Sequence;
    outer.items.push_back(std::move(deep));
    deep = std::move(outer);
  }
  const Value huge = t(std::string(std::size_t{5} << 20, '.'));
  Value block = map({{"mystery", deep},
                     {"x-note", huge},
                     {"hz", t("60")},
                     {"rules", map({{"gravity", huge}, {"lives", t("2")}})}});
  for (int i = 0; i < 1000; ++i)
    block.entries.emplace_back("hz", t("240"));
  ra::arena_spec s;
  lines warnings;
  ASSERT_TRUE(ra::parse_arena_spec(block, s, warnings));
  const se::value_t message = ra::arena_message("a", &s.block, {});
  EXPECT_LT(se::encode_cbor(message).size(), 256u);
  ra::arena_order out;
  std::string why;
  ASSERT_TRUE(ra::read_arena_message(across(message), out, &why)) << why;
  EXPECT_TRUE(same(out.block, map({{"hz", t("60")}, {"rules", map({{"lives", t("2")}})}})));
}

// The longest block there is, and as many levels as a game has, are far below a frame of the
// process's pipe, which nothing longer crosses (kSandboxFrameMax, 4 MiB).
TEST(ArenaMessage, TheLongestGameFitsAFrameOfThePipe) {
  const Value text = t(std::string(1024, 'a'));
  Value shapes = map({}), rules = map({});
  const arena::rules own;
  for (const char *name : {"balls", "paddles", "goalie", "bricks", "lanes", "tags", "score",
                           "lives", "level", "banner"})
    shapes.entries.emplace_back(name, text);
  for (const auto &[name, value] : std::vector<std::pair<const char *, double>>{
           {"paddle_w", own.paddle_w},
           {"goalie_scale", own.goalie_scale},
           {"ball_r", own.ball_r},
           {"brick_w", own.brick_w},
           {"brick_h", own.brick_h},
           {"ball_speed", own.ball_speed},
           {"ball_min", own.ball_min},
           {"ball_max", own.ball_max},
           {"paddle_speed", own.paddle_speed},
           {"angle_k", own.angle_k},
           {"min_vy_share", own.min_vy_share},
           {"autolaunch_s", own.autolaunch_s},
           {"hold_s", own.hold_s},
           {"stall_s", own.stall_s},
           {"unstick_s", own.unstick_s},
           {"unstick_cos", own.unstick_cos},
           {"unstick_sin", own.unstick_sin},
           {"split_cos", own.split_cos},
           {"split_sin", own.split_sin}}) {
    std::string digits = std::to_string(value); // with six decimals, then zeros
    digits.resize(1024, '0');
    rules.entries.emplace_back(name, t(digits));
  }
  const Value block = map({{"controls", map({{"group", text}})},
                           {"rules", rules},
                           {"levels", map({{"rows", text}})},
                           {"draw", map({{"bind", text}, {"shapes", shapes}})}});
  ra::arena_spec s;
  lines warnings;
  ASSERT_TRUE(ra::parse_arena_spec(block, s, warnings)) << (warnings.empty() ? "" : warnings[0]);
  const std::vector<arena::level> levels(1000, level_at(3));
  EXPECT_LT(se::encode_cbor(ra::arena_message("a", &s.block, levels)).size(), std::size_t{1} << 20);
}

TEST(ArenaMessage, WhatIsNoneOfOursIsRefused) {
  const auto with = [&](const char *key, se::value_t value) {
    std::vector<std::pair<std::string, se::value_t>> m = {{"k", se::value_t("arena")},
                                                          {"scope", se::value_t("a")},
                                                          {"block", se::make_dict()},
                                                          {"levels", se::make_list()}};
    for (auto &[k, v] : m)
      if (k == key)
        v = value;
    return se::make_dict(std::move(m));
  };
  ra::arena_order out;
  ASSERT_TRUE(ra::read_arena_message(with("", se::value_t()), out)) << "whole, it is one";
  out.scope = "from before";
  const std::vector<std::pair<se::value_t, std::string>> refused = {
      {se::value_t(), "not an arena message"},
      {with("k", se::value_t("tick")), "not an arena message"},
      {with("scope", se::value_t("")), "an arena message without a scope"},
      {with("scope", se::value_t(3)), "an arena message without a scope"},
      {with("block", se::value_t(120)),
       "an arena message whose block holds more than text, lists and maps"},
      {with("levels", se::value_t("none")), "an arena message whose levels are not a list"},
      {with("levels", se::make_list({se::make_list({se::value_t("....")})})),
       "an arena message whose level 1 is refused: level rows: 1 rows, want 8"}};
  for (const auto &[message, reason] : refused) {
    std::string why;
    EXPECT_FALSE(ra::read_arena_message(message, out, &why)) << reason;
    EXPECT_EQ(why, reason);
    EXPECT_EQ(out.scope, "from before");
  }
}

// ── bindings in state ───────────────────────────────────────────────────────────────────────────

TEST(ControlBindings, HeldKeysAreCanonicalNames) {
  using names = std::set<std::string>;
  // The texts stand outside the macros: MSVC's cannot hold a raw string with an escape in it.
  const std::vector<std::pair<std::string, names>> leaves = {
      {R"(["A","Left Shift","\\","\"","space"])",
       {"a", "leftshift", "backslash", "quotedbl", "space"}},
      {R"( [ "Shift_L" , "\u0041" ] )", {"leftshift", "a"}},
      {R"(["\u00e9"])", {"\xC3\xA9"}},
      {"[]", {}}};
  for (const auto &[json, held] : leaves)
    EXPECT_EQ(ra::held_keys_of(json), held) << json;
  // Anything but a whole list of names is none held, not the names before the fault.
  const lines bad = {"",
                     "A",
                     "{}",
                     "[",
                     R"(["A")",
                     R"(["A",])",
                     R"(["A"] ["D"])",
                     R"([1])",
                     R"(["A",1])",
                     R"(["A)",
                     R"(["\x"])",
                     R"(["\u00"])",
                     R"(["\ud800"])"};
  for (const std::string &json : bad)
    EXPECT_EQ(ra::held_keys_of(json), names()) << json;
}

TEST(ControlBindings, PadInputsAreNumbersByName) {
  using readings = std::map<std::string, double>;
  EXPECT_EQ(ra::pad_inputs_of(R"({"A":1,"LeftX":-0.575,"RT":0.02})"),
            (readings{{"A", 1.0}, {"LeftX", -0.575}, {"RT", 0.02}}));
  EXPECT_EQ(ra::pad_inputs_of("{}"), readings());
  for (const char *bad : {"", "[]", "{", R"({"A"})", R"({"A":})", R"({"A":1)", R"({"A":1,})",
                          R"({"A":"1"})", R"({"A":1,"B":true})", R"({"A":1} 2)"})
    EXPECT_EQ(ra::pad_inputs_of(bad), readings()) << bad;
}

namespace {
struct comma_numpunct : std::numpunct<char> {
  char do_decimal_point() const override { return ','; }
};
} // namespace

// A stick's fraction survives a process whose decimal point is a comma (a GUI toolkit sets it): a
// stream's, on every host...
TEST(ControlBindings, PadInputsDoNotFollowTheGlobalCppLocale) {
  const std::locale was =
      std::locale::global(std::locale(std::locale::classic(), new comma_numpunct));
  const std::map<std::string, double> read = ra::pad_inputs_of(R"({"LeftX":-0.575})");
  std::locale::global(was);
  EXPECT_EQ(read, (std::map<std::string, double>{{"LeftX", -0.575}}));
}

// ... and the C library's, where a locale that writes one is installed. Emscripten has none.
#ifndef __EMSCRIPTEN__
TEST(ControlBindings, PadInputsDoNotFollowTheCLocale) {
  bool comma = false;
  for (const char *name :
       {"de_DE.UTF-8", "de_DE.utf8", "de_DE", "de-DE", "German", "fr_FR.UTF-8"}) {
    char half[16] = {0};
    if (std::setlocale(LC_NUMERIC, name))
      std::snprintf(half, sizeof half, "%.1f", 0.5);
    if ((comma = std::string(half) == "0,5"))
      break;
  }
  const std::map<std::string, double> read = ra::pad_inputs_of(R"({"LeftX":-0.575})");
  std::setlocale(LC_NUMERIC, "C");
  if (!comma)
    GTEST_SKIP() << "no locale with a decimal comma is installed";
  EXPECT_EQ(read, (std::map<std::string, double>{{"LeftX", -0.575}}));
}
#endif

TEST(ControlBindings, AnAbsentOrEmptyLeafIsTheDefault) {
  cvc::app app;
  const ra::control_scheme paddle = ra::default_control_scheme("paddle");
  ra::control_resolver r(paddle);
  const ra::binding_paths at = {"doc.k.", "doc.p."};
  put(app, "doc.k.left", "J, Comma");
  put(app, "doc.p.right", "RT");
  put(app, "doc.k.pause", "");
  ra::load_bindings(app, paddle, at, r);
  EXPECT_EQ(r.scheme().find("left")->binding.keys, (lines{"J", "Comma"}));
  EXPECT_EQ(r.scheme().find("left")->binding.pad, (lines{"LeftX-", "DPadLeft"}));
  EXPECT_EQ(r.scheme().find("right")->binding.keys, (lines{"D", "Right"}));
  EXPECT_EQ(r.scheme().find("right")->binding.pad, lines{"RT"});
  EXPECT_EQ(r.scheme().find("right")->binding.ramp, 0.1) << "the rest of a binding stays";
  EXPECT_EQ(r.scheme().find("pause")->binding.keys, lines{"P"});
  put(app, "doc.k.left", "");
  put(app, "doc.p.right", "");
  ra::load_bindings(app, paddle, at, r);
  EXPECT_EQ(r.scheme(), paddle);
  EXPECT_EQ(app.root().findDescendant("doc.k.launch"), nullptr) << "reading makes no leaf";
}

// ── the player ──────────────────────────────────────────────────────────────────────────────────

TEST(ArenaPlayer, WithoutTheGateLeafTheScopeTakesNoInput) {
  seat s;
  s.keys(R"(["A","Space","P"])");
  ra::arena_player::input in = s.frame(1.0);
  EXPECT_FALSE(in.on);
  EXPECT_EQ(in.intent.steer, 0.0);
  EXPECT_FALSE(in.intent.jump);
  EXPECT_FALSE(in.launch);
  EXPECT_FALSE(in.pause);
  EXPECT_TRUE(in.propose) << "the first one, whatever the room holds";
  EXPECT_FALSE(s.frame(1.0).propose);
}

// A key ramps up to the paddle's full speed over 0.1 s, in whole 64ths, positive to the left, and
// lets go at once.
TEST(ArenaPlayer, AKeyNudgesThenRunsAndStopsAtOnce) {
  seat s;
  s.open();
  s.keys(R"(["A"])");
  EXPECT_EQ(s.frame().intent.steer, 11.0 / 64.0); // 1/6 of 64 is 10.67
  EXPECT_EQ(s.frame().intent.steer, 21.0 / 64.0); // 21.33
  EXPECT_EQ(s.frame(0.1).intent.steer, 1.0);
  s.keys("[]");
  EXPECT_EQ(s.frame().intent.steer, 0.0);
  s.keys(R"(["Right"])");
  EXPECT_EQ(s.frame(0.1).intent.steer, -1.0);
  s.keys(R"(["Right","A"])");
  EXPECT_EQ(s.frame(0.1).intent.steer, 0.0) << "both";
}

// Left let go and right pressed in one frame: the paddle never goes on to the left.
TEST(ArenaPlayer, AReversalNeverKeepsGoingTheOldWay) {
  seat s;
  s.open();
  s.keys(R"(["A"])");
  ASSERT_EQ(s.frame(0.1).intent.steer, 1.0);
  s.keys(R"(["D"])");
  EXPECT_EQ(s.frame().intent.steer, -11.0 / 64.0);
  EXPECT_EQ(s.frame().intent.steer, -21.0 / 64.0);
  EXPECT_EQ(s.frame(0.1).intent.steer, -1.0);
}

// What is down as the gate opens was pressed for something else. Each action waits for its own.
TEST(ArenaPlayer, WhatIsDownAsTheGateOpensCountsOnceLetGo) {
  seat s;
  s.on(true);
  s.keys(R"(["A","Space","P"])");
  ra::arena_player::input in = s.frame(0.1);
  EXPECT_TRUE(in.on);
  EXPECT_EQ(in.intent.steer, 0.0);
  EXPECT_FALSE(in.launch || in.pause || in.intent.jump);
  s.keys(R"(["A","Space","P","D"])");
  EXPECT_EQ(s.frame(0.1).intent.steer, -1.0) << "right was not down: it counts";
  s.keys(R"(["A","D"])");
  in = s.frame(0.1);
  EXPECT_EQ(in.intent.steer, -1.0);
  EXPECT_FALSE(in.launch || in.pause || in.intent.jump) << "letting go is no press";
  s.keys(R"(["A","D","Space","P"])");
  in = s.frame(0.1);
  EXPECT_TRUE(in.launch);
  EXPECT_TRUE(in.intent.jump);
  EXPECT_TRUE(in.pause);
  EXPECT_EQ(in.intent.steer, -1.0) << "left is held still";
  s.keys("[]");
  s.frame(0.1);
  s.keys(R"(["A"])");
  EXPECT_EQ(s.frame(0.1).intent.steer, 1.0);
}

// A stick at rest drifts: 0.02 is not down, and must not hold the stick back when it is pushed.
TEST(ArenaPlayer, AStickAtRestAsTheGateOpensIsNotDown) {
  seat s;
  s.on(true);
  s.pad(R"({"LeftX":-0.02})");
  EXPECT_EQ(s.frame().intent.steer, 0.0);
  s.pad(R"({"LeftX":-0.8})");
  EXPECT_EQ(s.frame().intent.steer, 49.0 / 64.0); // (0.8 - 0.15) / 0.85 of 64 is 48.94
}

TEST(ArenaPlayer, AStickPushedAsTheGateOpensCountsOnceItWasLetGo) {
  seat s;
  s.on(true);
  s.pad(R"({"LeftX":-0.8})");
  EXPECT_EQ(s.frame().intent.steer, 0.0);
  s.pad(R"({"LeftX":-0.5})");
  EXPECT_EQ(s.frame().intent.steer, 0.0) << "less, but not let go";
  s.pad(R"({"LeftX":0.8})");
  EXPECT_EQ(s.frame().intent.steer, -49.0 / 64.0) << "the other way is another action";
  s.pad(R"({"LeftX":-0.8})");
  EXPECT_EQ(s.frame().intent.steer, 49.0 / 64.0);
}

TEST(ArenaPlayer, AShutGateGivesZeroInTheSameFrame) {
  seat s;
  s.open();
  s.keys(R"(["A","Space"])");
  ra::arena_player::input in = s.frame(0.1);
  ASSERT_EQ(in.intent.steer, 1.0);
  ASSERT_TRUE(in.intent.jump);
  s.on(false);
  in = s.frame();
  EXPECT_FALSE(in.on);
  EXPECT_EQ(in.intent.steer, 0.0);
  EXPECT_FALSE(in.intent.jump) << "nor the rest of a press's 0.1 s";
  EXPECT_TRUE(in.propose);
  EXPECT_FALSE(s.frame().propose);
  s.on(true);
  in = s.frame(0.1);
  EXPECT_EQ(in.intent.steer, 0.0) << "held all along: not a press";
  EXPECT_FALSE(in.launch || in.intent.jump);
  // Its ramp starts again as well.
  s.keys("[]");
  s.frame();
  s.on(false);
  s.frame();
  s.on(true);
  s.frame();
  s.keys(R"(["A"])");
  EXPECT_EQ(s.frame().intent.steer, 11.0 / 64.0);
}

// A press and its release between two pumps of a room would be lost.
TEST(ArenaPlayer, ALaunchIsProposedHeldForATenthOfASecond) {
  seat s;
  s.open();
  s.keys(R"(["Space"])");
  ra::arena_player::input in = s.frame(0.03);
  EXPECT_TRUE(in.launch);
  EXPECT_TRUE(in.intent.jump);
  EXPECT_TRUE(in.propose);
  s.keys("[]");
  for (int i = 0; i < 3; ++i) { // 0.03, 0.06 and 0.09 s after the press
    in = s.frame(0.03);
    EXPECT_FALSE(in.launch);
    EXPECT_TRUE(in.intent.jump) << i;
    EXPECT_FALSE(in.propose) << i;
  }
  in = s.frame(0.03);
  EXPECT_FALSE(in.intent.jump);
  EXPECT_TRUE(in.propose);
  // Held longer it is held as long.
  s.keys(R"(["W"])");
  s.frame(0.03);
  for (int i = 0; i < 10; ++i)
    EXPECT_TRUE(s.frame(0.03).intent.jump) << i;
  s.keys("[]");
  EXPECT_FALSE(s.frame(0.03).intent.jump);
}

TEST(ArenaPlayer, ThePressThatStartsAGameLaunchesNothing) {
  seat s;
  s.open();
  s.keys(R"(["Space"])");
  ra::arena_player::input in = s.frame(kFrame, true);
  EXPECT_TRUE(in.launch) << "the host starts the game on it";
  EXPECT_FALSE(in.intent.jump);
  for (int i = 0; i < 10; ++i) { // the game runs, and the key is still down
    in = s.frame();
    EXPECT_FALSE(in.launch) << i;
    EXPECT_FALSE(in.intent.jump) << i;
  }
  s.keys("[]");
  EXPECT_FALSE(s.frame().intent.jump);
  s.keys(R"(["Space"])");
  in = s.frame();
  EXPECT_TRUE(in.launch);
  EXPECT_TRUE(in.intent.jump) << "the next press is the ball's";
}

// The game ends with launch held, or within a press's 0.1 s: neither starts the next one, nor
// launches in it.
TEST(ArenaPlayer, ALaunchHeldFromBeforeStartsNothing) {
  seat s;
  s.open();
  s.keys(R"(["Space"])");
  ASSERT_TRUE(s.frame().intent.jump);
  ra::arena_player::input in = s.frame(kFrame, true);
  EXPECT_FALSE(in.launch);
  EXPECT_FALSE(in.intent.jump);
  EXPECT_TRUE(in.propose);
  EXPECT_FALSE(s.frame().intent.jump) << "a new game began";
  s.keys("[]");
  s.frame();
  s.keys(R"(["Space"])");
  ASSERT_TRUE(s.frame().intent.jump);
  s.keys("[]");
  EXPECT_FALSE(s.frame(kFrame, true).intent.jump);
  EXPECT_FALSE(s.frame().intent.jump) << "the press is over, not put off";
}

// A pause is the press, however long it is held.
TEST(ArenaPlayer, PauseIsAnEdge) {
  seat s;
  s.open();
  s.keys(R"(["P"])");
  EXPECT_TRUE(s.frame().pause);
  EXPECT_FALSE(s.frame().pause);
  s.keys("[]");
  EXPECT_FALSE(s.frame().pause);
  s.pad(R"({"Start":1})");
  EXPECT_TRUE(s.frame().pause);
  EXPECT_FALSE(s.frame().pause);
}

TEST(ArenaPlayer, AStickPushedPartWayIsThatShare) {
  seat s;
  s.open();
  s.pad(R"({"LeftX":-0.575})");
  EXPECT_EQ(s.frame().intent.steer, 0.5) << "no ramp";
  s.pad(R"({"LeftX":0.575})");
  EXPECT_EQ(s.frame().intent.steer, -0.5);
  s.pad(R"({"LeftX":0.15})");
  EXPECT_EQ(s.frame().intent.steer, 0.0);
  s.pad(R"({"DPadLeft":1,"A":1})");
  const ra::arena_player::input in = s.frame();
  EXPECT_EQ(in.intent.steer, 1.0);
  EXPECT_TRUE(in.launch);
}

// Alone nothing repeats; in a room on a relay an unchanged intent goes again every heartbeat, or
// the relay takes a still player for a stalled one.
TEST(ArenaPlayer, AnIntentIsProposedWhenItChangesOrAtTheHeartbeat) {
  seat alone, room(1, 0.5);
  for (seat *s : {&alone, &room}) {
    s->on(true);
    EXPECT_TRUE(s->frame(0.0).propose);
  }
  std::vector<int> alone_at, room_at;
  for (int i = 1; i <= 20; ++i) { // an eighth of a second each; the stick moves at the 6th
    if (i == 6)
      for (seat *s : {&alone, &room})
        s->pad(R"({"LeftX":-1})");
    if (alone.frame(0.125).propose)
      alone_at.push_back(i);
    if (room.frame(0.125).propose)
      room_at.push_back(i);
  }
  EXPECT_EQ(alone_at, std::vector<int>{6});
  EXPECT_EQ(room_at, (std::vector<int>{4, 6, 10, 14, 18})) << "0.5 s from the last one, whichever";
}

TEST(ArenaPlayer, ABindingChangedInTheControlsWindowCountsFromTheNextFrame) {
  seat s;
  s.open();
  s.keys(R"(["A"])");
  ASSERT_EQ(s.frame(0.1).intent.steer, 1.0);
  put(s.app, "doc.arena.controls.l1.keys.left", "J");
  EXPECT_EQ(s.frame(0.1).intent.steer, 0.0) << "A is nobody's";
  s.keys(R"(["j"])");
  EXPECT_EQ(s.frame(0.1).intent.steer, 1.0);
  put(s.app, "doc.arena.controls.l1.keys.left", "");
  EXPECT_EQ(s.frame(0.1).intent.steer, 0.0) << "emptied: A again";
  // A trigger as a button is down past half its way: at rest it may read a little.
  put(s.app, "doc.arena.controls.l1.pad.launch", "RT");
  s.pad(R"({"RT":0.4})");
  EXPECT_FALSE(s.frame().launch);
  s.pad(R"({"RT":0.6})");
  EXPECT_TRUE(s.frame().launch);
}

// Each local player has its bindings and its gamepad's slot; the keyboard's defaults are the first
// one's alone.
TEST(ArenaPlayer, TwoPlayersReadTheirOwn) {
  seat s;
  ra::arena_player second(s.app, {"doc", 2, 0.0});
  s.open();
  second.update(0.0);
  s.keys(R"(["A"])");
  s.pad(R"({"LeftX":1})", 1);
  EXPECT_EQ(s.frame(0.1).intent.steer, 1.0);
  EXPECT_EQ(second.update(0.1).intent.steer, -1.0);
  s.pad("{}", 1);
  EXPECT_EQ(second.update(0.1).intent.steer, 0.0) << "A is the first player's";
  put(s.app, "doc.arena.controls.l2.keys.left", "J");
  s.keys(R"(["J"])");
  EXPECT_EQ(s.frame(0.1).intent.steer, 0.0);
  EXPECT_EQ(second.update(0.1).intent.steer, 1.0);
}

// A document at the app's root, and two in one app.
TEST(ArenaPlayer, ReadsItsOwnScope) {
  cvc::app app;
  ra::arena_player root(app, {"", 1, 0.0}), mounted(app, {"includes.g", 1, 0.0});
  put(app, "ariadne.input.on", "1");
  put(app, "includes.g.ariadne.input.on", "1");
  root.update(0.0);
  mounted.update(0.0);
  put(app, "ariadne.input.keys", R"(["A"])");
  put(app, "includes.g.ariadne.input.keys", R"(["D"])");
  EXPECT_EQ(root.update(0.1).intent.steer, 1.0);
  EXPECT_EQ(mounted.update(0.1).intent.steer, -1.0);
}

TEST(ArenaKeyBindings, AreTheFourRowsOfAPlayer) {
  const std::vector<ra::KeyBinding> rows = ra::arena_key_bindings(1, "Tierwall");
  ASSERT_EQ(rows.size(), 4u);
  const std::vector<lines> want = {
      // id, label, action, keys, gamepad
      {"arena_l1_left", "Move left", "left", "A, Left", "LeftX-, DPadLeft"},
      {"arena_l1_right", "Move right", "right", "D, Right", "LeftX+, DPadRight"},
      {"arena_l1_launch", "Launch", "launch", "Space, W, Up", "A"},
      {"arena_l1_pause", "Pause", "pause", "P", "Start"}};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const ra::KeyBinding &r = rows[i];
    EXPECT_EQ(r.id, want[i][0]);
    EXPECT_EQ(r.label, want[i][1]);
    EXPECT_EQ(r.path, "arena.controls.l1.keys." + want[i][2]);
    EXPECT_EQ(r.pad_path, "arena.controls.l1.pad." + want[i][2]);
    EXPECT_EQ(ra::join_keys(r.keys), want[i][3]);
    EXPECT_EQ(ra::join_keys(r.pad), want[i][4]);
    EXPECT_EQ(r.group, "Tierwall");
    EXPECT_EQ(r.on, "") << "the arena reads them";
    EXPECT_TRUE(r.in_focus) << "an application with the focus keeps its own A and D";
  }
  const std::vector<ra::KeyBinding> second = ra::arena_key_bindings(2, "");
  ASSERT_EQ(second.size(), 4u);
  EXPECT_EQ(second[0].id, "arena_l2_left");
  EXPECT_EQ(second[0].path, "arena.controls.l2.keys.left");
  EXPECT_EQ(second[0].pad_path, "arena.controls.l2.pad.left");
  EXPECT_TRUE(second[0].keys.empty());
  EXPECT_EQ(ra::join_keys(second[0].pad), "LeftX-, DPadLeft");
}

// What the window writes at a row's paths is what the player obeys, row by row.
TEST(ArenaKeyBindings, ARowsPathsAreWhereThePlayerReads) {
  const std::vector<ra::KeyBinding> rows = ra::arena_key_bindings(1, "");
  for (std::size_t i = 0; i < rows.size(); ++i)
    for (const bool pad : {false, true}) {
      seat s;
      s.open();
      put(s.app, "doc." + (pad ? rows[i].pad_path : rows[i].path), pad ? "Back" : "F9");
      if (pad)
        s.pad(R"({"Back":1})");
      else
        s.keys(R"(["F9"])");
      const ra::arena_player::input in = s.frame(0.1);
      EXPECT_EQ(in.intent.steer, i == 0 ? 1.0 : i == 1 ? -1.0 : 0.0) << rows[i].id << pad;
      EXPECT_EQ(in.launch, i == 2) << rows[i].id << pad;
      EXPECT_EQ(in.pause, i == 3) << rows[i].id << pad;
    }
}
