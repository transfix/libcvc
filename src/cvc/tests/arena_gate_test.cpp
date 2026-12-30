/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// arena_gate_test: the Tierwall kernel's determinism gate (docs/roadmap/ARIADNE_CANVAS_CV10.md
// 7.8, BK1 test 17), as plant_gate_test is the vehicle plants': natively on every lane, and as
// wasm in ci.yml's physics-wasm job. A plain main(), since googletest has no wasm build there.
//
// At 60, 120 and 240 Hz it plays 36,000 ticks of bricks@1 with seed 7301 (levels 1 and 2 are the
// pinned Terraces and Keep): seats 1 to 3 are `bots:` seats, and seat 4 is a scripted participant
// who joins the attract game, pauses, resumes, leaves and rejoins within the hold, stalls and
// rejoins, and watches and joins again (a restart from attract), while two other pids join a full
// room, ask to watch, pause without a seat and leave the waiting list. The script is a table in
// whole milliseconds, turned into ticks with integers; between its sweeps the participant's hands
// follow the ball as a bot would (detail::bot_drive on the state it sees), with a 100 ms launch
// press every 5 s, and some ticks carry a decoy entry before the seat's own (the last wins, A44)
// or an input for a `bots:` seat (ignored).
//
// The state is hashed after every step, and each rate's hashes are folded, in order, into one
// chain (FNV-1a over each hash's 8 little-endian bytes). The trace (tests/data/
// arena_gate_trace.json, format cvc.arena.gate/1) pins that chain every 120 ticks: for each rate
// it holds the chain at the end of every 120-tick window (300 checkpoints) and the final chain, as
// 16 lowercase hex digits, recorded once and checked in, never re-baselined for a platform. That
// is spec_infra A8's alternative to pinning every step's hash: about 20 KB rather than 2.1 MB, and
// a failure names the window, not the step (below: how to find the step). Each rate also restores
// three copies, encoded and decoded mid-run (in the resume countdown; while seat 4 is held, the
// arena paused and a pid waiting; at tick 18,000), and steps each to the end: every hash must equal
// the run's own. And each rate must cover what the gate claims: level 2 reached, a held seat, a
// pause and a countdown, a full answer, every kind of control event applied, attract entered again,
// and no ball ever stopped by the K limit.
//
//   arena_gate_test <trace.json>               check this build against the trace
//   arena_gate_test --record <trace.json>      record the trace
//   arena_gate_test --window <hz> <last_tick>  print this build's step hashes for one window
//
// Checking, every rate prints a line
//   [arena-gate] {"hz":...,"platform":...,"exact":...,"first_diff":...,"restore":...,...}
// so CI records the result on every platform it runs on, then `ok` or `FAIL` lines. first_diff is
// the last tick of the first window whose chain differs from the trace's (0: none), and for that
// window this build's step hashes follow, one `[arena-gate] tick N hash H` line a tick. The trace
// holds no step hashes and a build that passes prints none, so to find the first step at which a
// failing build parts from the trace: its log names the window (the rate and first_diff) and
// lists its hashes; run the build of the platform that recorded the trace (recorded_on) with
// `--window <hz> <first_diff>`, which prints its own step hashes for those 120 ticks in the same
// lines, and diff the two lists. --window takes a rate of 60, 120 or 240 and a last tick that is a
// positive multiple of 120, at most 36,000. Recording runs each rate twice in-process,
// and writes the trace only when the two runs agree, every restored copy steps the same and every
// rate covers what the gate claims. Exit 0 when every rate holds (or the trace is written), 1
// otherwise, including a missing, unreadable or malformed trace (and for --window, 0 when the run
// is made, 1 for a bad argument or a run that cannot be made).
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/arena.h>
#include <exception>
#include <string>
#include <vector>

namespace arena = cvc::ariadne::arena;

namespace {

constexpr const char *kFormat = "cvc.arena.gate/1";
constexpr int kRateCount = 3;
constexpr int kRates[kRateCount] = {60, 120, 240};
constexpr std::uint64_t kTicks = 36000;
constexpr std::uint64_t kEvery = 120; // ticks a checkpoint
constexpr std::size_t kWindows = kTicks / kEvery;
constexpr std::uint64_t kMidTick = kTicks / 2;
static_assert(kTicks % kEvery == 0, "the windows tile the run");

const char *platform() {
#if defined(__EMSCRIPTEN__)
  return "wasm32 (emscripten)";
#elif defined(__clang__) && defined(_MSC_VER) && defined(_M_X64)
  return "x86_64 (clang-cl)";
#elif defined(_MSC_VER) && defined(_M_X64)
  return "x86_64 (msvc)";
#elif defined(_MSC_VER) && defined(_M_ARM64)
  return "arm64 (msvc)";
#elif defined(__APPLE__) && defined(__aarch64__)
  return "arm64 (apple clang)";
#elif defined(__APPLE__) && defined(__x86_64__)
  return "x86_64 (apple clang)";
#elif defined(__clang__) && defined(__x86_64__)
  return "x86_64 (clang)";
#elif defined(__clang__) && defined(__aarch64__)
  return "arm64 (clang)";
#elif defined(__GNUC__) && defined(__x86_64__)
  return "x86_64 (gcc)";
#elif defined(__GNUC__) && defined(__aarch64__)
  return "arm64 (gcc)";
#else
  return "unknown";
#endif
}

constexpr std::uint64_t kFnvBasis = 1469598103934665603ull;

// FNV-1a 64 over a hash's 8 bytes, little-endian.
std::uint64_t fold(std::uint64_t chain, std::uint64_t h) {
  for (int i = 0; i < 8; ++i) {
    chain ^= (h >> (8 * i)) & 0xffu;
    chain *= 1099511628211ull;
  }
  return chain;
}

std::string hex(std::uint64_t h) {
  char b[24];
  std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(h));
  return b;
}

// 16 lowercase hex digits, as hex() writes them.
bool parse_hex(const std::string &text, std::uint64_t &out) {
  if (text.size() != 16)
    return false;
  std::uint64_t v = 0;
  for (char c : text) {
    unsigned d;
    if (c >= '0' && c <= '9')
      d = static_cast<unsigned>(c - '0');
    else if (c >= 'a' && c <= 'f')
      d = static_cast<unsigned>(c - 'a' + 10);
    else
      return false;
    v = (v << 4) | d;
  }
  out = v;
  return true;
}

// ── the script ──────────────────────────────────────────────────────────────────────────────────

using kind = arena::control_event::kind;

// A script time in whole milliseconds as a tick at hz, in integers alone. Every time below is a
// multiple of 50 ms, a whole tick at every rate.
constexpr std::uint64_t at_ms(std::uint64_t ms, int hz) {
  return ms * static_cast<std::uint64_t>(hz) / 1000;
}

struct scripted_event {
  std::uint64_t ms;
  kind k;
  const char *pid;
};

// Seat 4 is the scripted participant "p4" (the fill rule seats a lone joiner in 4).
constexpr scripted_event kEvents[] = {
    {1000, kind::join, "p4"},    // attract: a restart at level 1, p4 in seat 4
    {6000, kind::pause, "p4"},   // paused by seat 4
    {7500, kind::resume, "p4"},  // the countdown ...
    {7800, kind::pause, "p4"},   // ... cancelled by a pause
    {8500, kind::resume, "p4"},  // the countdown again, run out
    {15000, kind::join, "p9"},   // the room is full: waiting
    {16000, kind::watch, "p9"},  // off the waiting list
    {18000, kind::join, "p8"},   // full: waiting
    {20000, kind::leave, "p4"},  // seat 4 held for hold_s, a bot drives it; no player: paused
    {23000, kind::pause, "p8"},  // from a pid with no seat: no change
    {26000, kind::join, "p4"},   // a rejoin within the hold: the countdown
    {30000, kind::leave, "p8"},  // off the waiting list
    {45000, kind::stall, "p4"},  // as a leave
    {47000, kind::join, "p4"},   // a rejoin by proposal after the stall
    {145000, kind::watch, "p4"}, // seat 4 empties at once: attract, a restart
    {146000, kind::join, "p4"},  // and a join restarts it again
};

// Where the participant's hands override the bot-like follow: an axis held over [from, to).
struct sweep {
  std::uint64_t from_ms;
  std::uint64_t to_ms;
  std::int8_t axis64;
};

constexpr sweep kSweeps[] = {
    {2000, 3000, -64},    // hard left while holding the serve
    {3000, 3500, 100},    // right, past the range (the kernel clamps it to 64)
    {3500, 4000, 0},      // still
    {6500, 9500, 40},     // through the pause and the countdowns: paddles move only counting down
    {33000, 34000, -128}, // left, past the range
    {52000, 52600, 32},   // a slow drift right
    {90000, 91000, -16},  // and left
};

// Restores: in the first resume countdown, while seat 4 is held, and mid-run.
constexpr std::uint64_t kRestoreMs[] = {7700, 22000};

bool script_pid(const char *text, arena::pid_text &out) { return arena::make_pid(text, out); }

// The inputs for the tick after s, a pure function of the rules and the state.
arena::inputs script(const arena::rules &r, const arena::state &s) {
  arena::inputs in;
  in.tick = s.tick + 1;
  for (const scripted_event &e : kEvents)
    if (at_ms(e.ms, r.hz) == in.tick) {
      arena::control_event ce;
      ce.k = e.k;
      script_pid(e.pid, ce.pid);
      ce.stamp = in.tick;
      in.events.push_back(ce);
    }
  const arena::detail::bot_input follow = arena::detail::bot_drive(r, s, 4);
  std::int8_t axis = follow.axis64;
  bool launch = follow.launch;
  for (const sweep &w : kSweeps)
    if (in.tick >= at_ms(w.from_ms, r.hz) && in.tick < at_ms(w.to_ms, r.hz))
      axis = w.axis64;
  // A 100 ms press every 5 s: it launches what the seat holds, spends a rescue charge, and
  // restarts after game over.
  if (in.tick % at_ms(5000, r.hz) < at_ms(100, r.hz))
    launch = true;
  const std::uint64_t stamp = in.tick - in.tick % 3; // the host's intent stamp, a little behind
  if (in.tick % 7 == 0) {                            // a decoy the seat's own entry overrides
    arena::player_input decoy;
    decoy.player = 4;
    decoy.axis64 = axis == 0 ? 64 : 0;
    decoy.launch = !launch;
    decoy.stamp = stamp + 1;
    in.players.push_back(decoy);
  }
  arena::player_input own;
  own.player = 4;
  own.axis64 = axis;
  own.launch = launch;
  own.stamp = stamp;
  in.players.push_back(own);
  if (in.tick % 11 == 0) { // seat 1 is a `bots:` seat: ignored
    arena::player_input stray;
    stray.player = 1;
    stray.axis64 = 64;
    stray.launch = true;
    stray.stamp = in.tick;
    in.players.push_back(stray);
  }
  return in;
}

// ── a run ───────────────────────────────────────────────────────────────────────────────────────

struct rate_run {
  int hz = 0;
  std::string why; // set when the run could not be made at all
  std::uint64_t chain = kFnvBasis;
  std::vector<std::uint64_t> checkpoints; // the chain after ticks kEvery, 2 * kEvery, ... kTicks
  std::vector<std::uint64_t> hashes;      // after ticks 1..kTicks
  bool restore_ok = true;
  std::string restore_why;
  // What the run covered.
  std::uint32_t max_level = 0;
  std::uint32_t k_limit = 0;
  bool held = false, paused = false, countdown = false, full = false, attract_again = false;
  unsigned kinds_logged = 0; // bit k: a control event of kind k was applied
};

bool make_rules(int hz, arena::rules &r, std::string &why) {
  r = arena::rules();
  r.hz = hz;
  r.bots = 0x07; // seats 1, 2 and 3
  r.serve_balls = 2;
  r.seed = arena::kExampleSeed;
  return arena::build_rules(r, &why);
}

// Steps c from its tick to kTicks with the script, each hash against the run's own.
bool restore_from(const arena::rules &r, const std::string &text, std::uint64_t tick,
                  const std::vector<std::uint64_t> &hashes, std::string &why) {
  arena::state c{};
  std::string reason;
  char where[64];
  std::snprintf(where, sizeof where, "the copy at tick %llu",
                static_cast<unsigned long long>(tick));
  if (!arena::decode(text, c, &reason)) {
    why = std::string(where) + " does not decode: " + reason;
    return false;
  }
  if (!arena::validate_state(r, c, &reason)) {
    why = std::string(where) + " is refused by validate_state: " + reason;
    return false;
  }
  if (arena::encode(c) != text || c.tick != tick || arena::hash(c) != hashes[tick - 1]) {
    why = std::string(where) + " does not encode back to its snapshot, or hashes otherwise";
    return false;
  }
  arena::events ev;
  while (c.tick < kTicks) {
    arena::step(r, c, script(r, c), ev);
    ev.clear();
    if (arena::hash(c) != hashes[c.tick - 1]) {
      why = std::string(where) + " steps apart at tick " + std::to_string(c.tick) + " (run " +
            hex(hashes[c.tick - 1]) + ", copy " + hex(arena::hash(c)) + ")";
      return false;
    }
  }
  return true;
}

rate_run run_rate(int hz) {
  rate_run out;
  out.hz = hz;
  arena::rules r;
  if (!make_rules(hz, r, out.why))
    return out;
  for (const scripted_event &e : kEvents) {
    arena::pid_text p;
    if (!script_pid(e.pid, p)) {
      out.why = std::string("make_pid refuses the script's pid ") + e.pid;
      return out;
    }
  }
  std::vector<std::uint64_t> restore_ticks;
  for (std::uint64_t ms : kRestoreMs)
    restore_ticks.push_back(at_ms(ms, hz));
  restore_ticks.push_back(kMidTick);
  std::vector<std::string> snapshots(restore_ticks.size());

  arena::state s = arena::initial_state(r, 0);
  arena::events ev;
  out.hashes.reserve(kTicks);
  out.checkpoints.reserve(kWindows);
  bool joined = false;
  std::uint32_t logged = s.log_count;
  while (s.tick < kTicks) {
    arena::step(r, s, script(r, s), ev);
    ev.clear();
    const std::uint64_t h = arena::hash(s);
    out.hashes.push_back(h);
    out.chain = fold(out.chain, h);
    if (s.tick % kEvery == 0)
      out.checkpoints.push_back(out.chain);
    for (std::size_t i = 0; i < restore_ticks.size(); ++i)
      if (s.tick == restore_ticks[i])
        snapshots[i] = arena::encode(s);
    // Coverage.
    out.max_level = s.level > out.max_level ? s.level : out.max_level;
    for (const arena::seat &t : s.seats)
      out.held = out.held || t.mode == arena::seat_mode::held;
    out.paused = out.paused || s.pause == arena::pause_mode::paused;
    out.countdown = out.countdown || s.pause == arena::pause_mode::countdown;
    joined = joined || !s.attract;
    out.attract_again = out.attract_again || (joined && s.attract);
    for (; logged < s.log_count; ++logged) {
      const arena::log_entry &e = s.log[logged % arena::kLogSize];
      if (static_cast<unsigned>(e.k) < 32)
        out.kinds_logged |= 1u << static_cast<unsigned>(e.k);
      out.full = out.full || e.result == arena::kResultFull;
    }
  }
  out.k_limit = s.k_limit_count;
  for (std::size_t i = 0; i < restore_ticks.size() && out.restore_ok; ++i)
    out.restore_ok = restore_from(r, snapshots[i], restore_ticks[i], out.hashes, out.restore_why);
  return out;
}

// What the run failed to cover, or "".
std::string uncovered(const rate_run &g) {
  std::string miss;
  const auto add = [&](const char *what) {
    miss += (miss.empty() ? "" : ", ") + std::string(what);
  };
  if (g.max_level < 2)
    add("level 2 never reached");
  if (!g.held)
    add("no seat held");
  if (!g.paused)
    add("never paused");
  if (!g.countdown)
    add("no countdown");
  if (!g.full)
    add("no full answer");
  if (!g.attract_again)
    add("attract never entered again");
  if (g.kinds_logged != (1u << arena::enum_count(kind{})) - 1)
    add("not every kind of control event applied");
  if (g.k_limit != 0)
    add("a ball stopped by the K limit");
  return miss;
}

// ── the trace ───────────────────────────────────────────────────────────────────────────────────

struct recorded_rate {
  std::uint64_t chain = 0;
  std::vector<std::uint64_t> checkpoints; // kWindows of them
};

// Reads the trace at path into want (one per kRates entry), or says why it cannot.
bool read_trace(const std::string &path, recorded_rate (&want)[kRateCount],
                std::string &recorded_on, std::string &why) {
  namespace pt = boost::property_tree;
  pt::ptree doc;
  try {
    pt::read_json(path, doc);
  } catch (const std::exception &e) {
    why = "cannot read " + path + ": " + e.what();
    return false;
  }
  if (doc.get<std::string>("format", "") != kFormat) {
    why = path + " is not a " + kFormat + " trace";
    return false;
  }
  if (doc.get<std::string>("every", "") != std::to_string(kEvery)) {
    why = path + " does not keep a checkpoint every " + std::to_string(kEvery) + " ticks";
    return false;
  }
  recorded_on = doc.get<std::string>("recorded_on", "?");
  for (int i = 0; i < kRateCount; ++i) {
    const std::string hz = std::to_string(kRates[i]);
    const auto rate = doc.get_child_optional("rates." + hz);
    if (!rate) {
      why = path + " has no " + hz + " Hz rate: record it again";
      return false;
    }
    if (!parse_hex(rate->get<std::string>("chain", ""), want[i].chain)) {
      why = path + ": the " + hz + " Hz chain is not 16 lowercase hex digits";
      return false;
    }
    want[i].checkpoints.clear();
    const auto list = rate->get_child_optional("checkpoints");
    if (list)
      for (const auto &c : *list) {
        std::uint64_t v = 0;
        if (!parse_hex(c.second.get_value<std::string>(), v)) {
          why = path + ": a " + hz + " Hz checkpoint is not 16 lowercase hex digits";
          return false;
        }
        want[i].checkpoints.push_back(v);
      }
    if (want[i].checkpoints.size() != kWindows) {
      why = path + " holds " + std::to_string(want[i].checkpoints.size()) + " checkpoints at " +
            hz + " Hz, not " + std::to_string(kWindows) + ": record it again";
      return false;
    }
  }
  return true;
}

// The trace's text: the checkpoints four a line, so it stays readable.
std::string trace_text(const rate_run (&runs)[kRateCount]) {
  std::string t = std::string("{\n  \"format\": \"") + kFormat + "\",\n  \"recorded_on\": \"" +
                  platform() + "\",\n  \"every\": " + std::to_string(kEvery) + ",\n  \"rates\": {";
  for (int i = 0; i < kRateCount; ++i) {
    const rate_run &g = runs[i];
    t += std::string(i == 0 ? "" : ",") + "\n    \"" + std::to_string(g.hz) +
         "\": {\n      \"chain\": \"" + hex(g.chain) + "\",\n      \"checkpoints\": [";
    for (std::size_t k = 0; k < g.checkpoints.size(); ++k)
      t += std::string(k == 0 ? "\n        " : (k % 4 == 0 ? ",\n        " : ", ")) + "\"" +
           hex(g.checkpoints[k]) + "\"";
    t += "\n      ]\n    }";
  }
  t += "\n  }\n}\n";
  return t;
}

// ── recording and checking ──────────────────────────────────────────────────────────────────────

// This build's step hashes for the window of g ending at last (a multiple of kEvery within the
// run), one `[arena-gate] tick N hash H` line a tick.
void print_window(const rate_run &g, std::uint64_t last) {
  for (std::uint64_t t = last - kEvery + 1; t <= last; ++t)
    std::printf("[arena-gate] tick %llu hash %s\n", static_cast<unsigned long long>(t),
                hex(g.hashes[t - 1]).c_str());
}

int record(const std::string &path) {
  rate_run runs[kRateCount];
  int failures = 0;
  for (int i = 0; i < kRateCount; ++i) {
    rate_run &g = runs[i];
    g = run_rate(kRates[i]);
    if (!g.why.empty()) {
      std::printf("FAIL %3d Hz: %s\n", g.hz, g.why.c_str());
      ++failures;
      continue;
    }
    const rate_run again = run_rate(kRates[i]);
    bool ok = true;
    if (!again.why.empty() || again.hashes != g.hashes || again.checkpoints != g.checkpoints) {
      std::printf("FAIL %3d Hz: two runs in one process step apart\n", g.hz);
      ok = false;
    }
    if (!g.restore_ok || !again.restore_ok) {
      std::printf("FAIL %3d Hz: %s\n", g.hz,
                  (g.restore_ok ? again.restore_why : g.restore_why).c_str());
      ok = false;
    }
    const std::string miss = uncovered(g);
    if (!miss.empty()) {
      std::printf("FAIL %3d Hz: the run does not cover what the gate claims: %s\n", g.hz,
                  miss.c_str());
      ok = false;
    }
    if (g.checkpoints.size() != kWindows) {
      std::printf("FAIL %3d Hz: %zu checkpoints, not %zu\n", g.hz, g.checkpoints.size(), kWindows);
      ok = false;
    }
    if (ok)
      std::printf("recorded %3d Hz: chain %s, %u levels reached, every restored copy steps the "
                  "same\n",
                  g.hz, hex(g.chain).c_str(), g.max_level);
    else
      ++failures;
  }
  if (failures) {
    std::printf("%d rate(s) cannot be recorded: %s not written\n", failures, path.c_str());
    return 1;
  }
  const std::string text = trace_text(runs);
  std::FILE *f = std::fopen(path.c_str(), "wb"); // binary: LF endings on every platform
  if (!f) {
    std::fprintf(stderr, "arena_gate: cannot write %s\n", path.c_str());
    return 1;
  }
  const bool written = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  if (std::fclose(f) != 0 || !written) {
    std::fprintf(stderr, "arena_gate: cannot write %s\n", path.c_str());
    return 1;
  }
  std::printf("wrote %s on %s\n", path.c_str(), platform());
  return 0;
}

int check(const std::string &path) {
  recorded_rate want[kRateCount];
  std::string recorded_on, why;
  if (!read_trace(path, want, recorded_on, why)) {
    std::printf("FAIL: %s\n", why.c_str());
    return 1;
  }
  std::printf("checking %s (recorded on %s) on %s\n", path.c_str(), recorded_on.c_str(),
              platform());
  int failures = 0;
  for (int i = 0; i < kRateCount; ++i) {
    const rate_run g = run_rate(kRates[i]);
    if (!g.why.empty() || g.checkpoints.size() != kWindows) {
      std::printf("FAIL %3d Hz: %s\n", g.hz,
                  g.why.empty() ? "the run stopped short" : g.why.c_str());
      ++failures;
      continue;
    }
    const recorded_rate &w = want[i];
    std::size_t window = 0; // 1-based: the first window whose chain differs; 0: none
    for (std::size_t k = 0; k < kWindows && window == 0; ++k)
      if (g.checkpoints[k] != w.checkpoints[k])
        window = k + 1;
    const std::uint64_t first_diff = window * kEvery;
    const bool exact = window == 0 && g.chain == w.chain;
    const std::string miss = uncovered(g);
    std::printf("[arena-gate] {\"hz\":%d,\"platform\":\"%s\",\"recorded_on\":\"%s\","
                "\"exact\":%s,\"first_diff\":%llu,\"steps\":%zu,\"restore\":%s,\"levels\":%u,"
                "\"k_hits\":%u,\"chain\":\"%s\"}\n",
                g.hz, platform(), recorded_on.c_str(), exact ? "true" : "false",
                static_cast<unsigned long long>(first_diff), g.hashes.size(),
                g.restore_ok ? "true" : "false", g.max_level, g.k_limit, hex(g.chain).c_str());
    bool ok = true;
    if (!g.restore_ok) {
      std::printf("FAIL %3d Hz: %s\n", g.hz, g.restore_why.c_str());
      ok = false;
    }
    if (!miss.empty()) {
      std::printf("FAIL %3d Hz: the run does not cover what the gate claims: %s\n", g.hz,
                  miss.c_str());
      ok = false;
    }
    if (window) {
      std::printf("FAIL %3d Hz: the chain at tick %llu differs (recorded %s, this build %s)\n",
                  g.hz, static_cast<unsigned long long>(first_diff),
                  hex(w.checkpoints[window - 1]).c_str(), hex(g.checkpoints[window - 1]).c_str());
      const std::uint64_t from = first_diff - kEvery + 1;
      std::printf("this build's step hashes at %d Hz, ticks %llu to %llu, the window where its "
                  "chain first parts from the trace's:\n",
                  g.hz, static_cast<unsigned long long>(from),
                  static_cast<unsigned long long>(first_diff));
      print_window(g, first_diff);
      ok = false;
    } else if (!exact) {
      std::printf("FAIL %3d Hz: the chain differs (recorded %s, this build %s) though every "
                  "checkpoint matches\n",
                  g.hz, hex(w.chain).c_str(), hex(g.chain).c_str());
      ok = false;
    }
    if (ok)
      std::printf("ok   %3d Hz: every step's hash matches, %u levels reached, every restored copy "
                  "steps the same\n",
                  g.hz, g.max_level);
    else
      ++failures;
  }
  if (failures) {
    std::printf("%d rate(s) do not hold the gate\n", failures);
    return 1;
  }
  std::printf("every rate holds the gate\n");
  return 0;
}

// A whole decimal number, digits alone, at most max.
bool parse_count(const char *text, std::uint64_t max, std::uint64_t &out) {
  const std::size_t n = std::strlen(text);
  if (n == 0 || n > 9)
    return false;
  std::uint64_t v = 0;
  for (std::size_t i = 0; i < n; ++i) {
    if (text[i] < '0' || text[i] > '9')
      return false;
    v = v * 10 + static_cast<std::uint64_t>(text[i] - '0');
  }
  if (v > max)
    return false;
  out = v;
  return true;
}

// Runs hz as check() does and prints this build's step hashes for the window ending at last, for
// a diff against a failing build's: see the header.
int window_mode(int hz, std::uint64_t last) {
  const rate_run g = run_rate(hz);
  if (!g.why.empty() || g.hashes.size() != kTicks) {
    std::printf("FAIL %3d Hz: %s\n", g.hz, g.why.empty() ? "the run stopped short" : g.why.c_str());
    return 1;
  }
  std::printf("this build's step hashes at %d Hz on %s, ticks %llu to %llu:\n", g.hz, platform(),
              static_cast<unsigned long long>(last - kEvery + 1),
              static_cast<unsigned long long>(last));
  print_window(g, last);
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  const bool rec = argc == 3 && std::string(argv[1]) == "--record";
  const bool win = argc == 4 && std::string(argv[1]) == "--window";
  const bool chk = argc == 2 && argv[1][0] != '-';
  std::uint64_t hz = 0, last = 0;
  const bool win_ok = win && parse_count(argv[2], 240, hz) &&
                      (hz == 60 || hz == 120 || hz == 240) && parse_count(argv[3], kTicks, last) &&
                      last > 0 && last % kEvery == 0;
  if (!rec && !chk && !win_ok) {
    std::fprintf(stderr,
                 "usage: arena_gate_test [--record] <trace.json>\n"
                 "       arena_gate_test --window <60|120|240> <last_tick>\n"
                 "  (last_tick a positive multiple of %llu, at most %llu)\n",
                 static_cast<unsigned long long>(kEvery), static_cast<unsigned long long>(kTicks));
    return 1;
  }
  try {
    if (win_ok)
      return window_mode(static_cast<int>(hz), last);
    return rec ? record(argv[2]) : check(argv[1]);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "arena_gate: %s\n", e.what());
    return 1;
  }
}
