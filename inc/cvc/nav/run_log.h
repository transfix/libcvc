/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::nav's run log, cvc.nav.run_log/v1: what a run of one or more arms did, tick by tick (an
// arms_run writes it, cvc/nav/nav_arms.h), to replay and to analyse. Where an input trace
// (cvc/core/input_trace.h, docs/INPUT_TRACE.md) records a run's inputs so it can be run again, a
// run log records its outcomes: every arm's poses, drive telemetry, books, Stats and plant
// ledger, so a viewer shows them as they were without running anything.
//
// JSON lines (docs/NAV_LAB.md has the format):
//
//   {"schema":"cvc.nav.run_log/v1","libcvc":"3.7.15","dt":0.05,...,"columns":{...}}
//   {"leg":{"index":0,"tick":0,"goals":[[x,y],...]}}
//   {"tick":1,"t":0.05,"agent":[[[...],...],...],"arm":[[...],...]}
//   {"event":{"tick":20,"end":80,"kind":"<prefix>.<name>","arm":-1,"agent":-1,"at":[x,y,r],...}}
//   {"tick":2,"t":0.1,"agent":[...],"arm":[...],"pair":[[[null,[...]],[[...],null]],...]}
//   ...
//   {"leg_end":{"index":0,"tick":240,"nav_stats":[{...},...]}}
//   {"leg":{"index":1,"tick":240,"goals":[[x,y],...]}}
//   ...
//   {"end":{"ticks":600,"nav_stats":[{...},...]}}
//
// A tick's "agent" holds, per arm, per agent, a value per agent column; its "arm" a value per arm
// column; its "pair", when the header names pair columns, a value per pair column for each ordered
// pair of agents of each arm ([arm][i][j][column]: row i from agent i, column j to agent j). A
// tick may leave "pair" out (every pair value NaN that tick). An "event" line is an interval of
// ticks or a marker at one that a host put in the log (run_log_event). The header names the
// columns, so a reader finds a column by name and a later writer may add columns; a reader skips a
// line of a kind it does not know. A number is written in its shortest round-trip form, so it reads
// back as the same double; a value that is not applicable (a plant ledger item on the kinematic
// plant) or not measured is null, and reads back as NaN. A log whose writer stopped early (no end
// line, or a last line cut short) still reads, up to its last whole tick.

#ifndef __CVC_NAV_RUN_LOG_H__
#define __CVC_NAV_RUN_LOG_H__

#include <cstdint>
#include <iosfwd>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cvc {
namespace nav {

inline constexpr const char *kRunLogSchema = "cvc.nav.run_log/v1";

// A world's id (docs/roadmap/WORLD_IDENTITY.md): 64 lowercase hex characters. A header's `world`
// object names the world it ran on with "id" (and "family", "member", "split", "role", "digest",
// "spec" where the host knows them) beside the host's own keys (docs/NAV_LAB.md, "The run log").
bool is_world_id(std::string_view s);

// One arm as the log names it.
struct run_log_arm {
  std::string name;
  int slot = 0;            // its colour slot (Ariadne chart: c0..c7), the same everywhere
  std::string key;         // its policy's key in its world (sim_world::policy_key)
  std::string uri;         // its policy's file ("" for the built-in default)
  std::string sha256;      // that file's SHA-256 ("" for the default)
  std::string meta = "{}"; // JSON object: the host's own (a checkpoint's step, say)
};

struct run_log_header {
  std::string schema = kRunLogSchema;
  std::string libcvc;        // the version that wrote it
  double dt = 0.0;           // the tick (s)
  double scale = 1.0;        // the worlds' frame: normalized units per metre
  double cx = 0.0, cy = 0.0; // the worlds' centre (m)
  std::uint64_t seed = 0;
  std::string scene; // the host's name for the world
  std::string plant; // what the arms drive ("kinematic", "humvee", ...)
  int agents = 0;    // agents per arm
  std::vector<run_log_arm> arms;
  std::vector<double> start;              // [agents*3]: x, y (m), heading (rad) at the start
  std::string world = "{}";               // JSON object: what rebuilds the world (the host's keys)
  std::string settings = "{}";            // JSON object: the settings the run used
  std::string meta = "{}";                // JSON object: the host's own
  std::vector<std::string> agent_columns; // per arm, per agent, per tick
  std::vector<std::string> arm_columns;   // per arm, per tick
  // per arm, per ordered pair of agents, on the ticks that carry them (columns.pair; written only
  // when there are some, so a log without them is as before)
  std::vector<std::string> pair_columns;

  std::string to_json() const; // the header line (no newline)
  static run_log_header from_json(const std::string &json);
};

// An interval of ticks, or a marker at one, that a host put in the log: a zone, a window of time, a
// hop. The replay draws it on its timeline and, with a place, on the map. Its kind is
// "<prefix>.<name>", the host's own prefix (libcvc names none). Ticks are tick indices, as a leg's
// are: 0 is the log's first tick (its line's "tick" is 1).
//
//   {"event":{"tick":120,"end":480,"kind":"<prefix>.zone","arm":-1,"agent":-1,"at":[x,y,r],
//             "label":"...","data":{...}}}
struct run_log_event {
  long tick = 0;            // the first tick it covers
  long end = -1;            // its last tick (inclusive); -1 (null or left out): a marker at `tick`
  std::string kind;         // "<prefix>.<name>"
  int arm = -1, agent = -1; // the arm and agent it concerns; -1 (or left out): every one
  std::vector<double> at;   // a place on the map (m, the world frame): {}, {x, y} or {x, y, radius}
  std::string label;        // one line of text for the timeline and the map
  std::string data = "{}";  // JSON: the host's own, kept as given
  std::string extra = "{}"; // JSON object: the members a reader does not know, kept

  bool marker() const { return end < 0; }
  long last() const { return end < tick ? tick : end; }
  bool covers(long k) const { return k >= tick && k <= last(); }
  // The event line (no newline): end, at, label and data left out when there are none, extra's
  // members after the rest. And back, from a line or its "event" object: std::runtime_error for
  // text that is not an event or breaks the rules add_event checks.
  std::string to_json() const;
  static run_log_event from_json(const std::string &json);
};

// A leg: from tick index `tick` (the ticks recorded before it), every arm's agents to `goals`.
struct run_log_leg {
  long tick = 0;
  std::vector<double> goals; // [agents*2] (m)
  // Each arm's nav_stats record (episode_nav_stats::to_json) when the leg ended, [arms]; empty
  // for the leg that is still running.
  std::vector<std::string> nav_stats;
};

class run_log {
public:
  run_log() = default;
  explicit run_log(run_log_header h);

  const run_log_header &header() const { return h_; }
  int arms() const { return static_cast<int>(h_.arms.size()); }
  int agents() const { return h_.agents; }
  long ticks() const { return static_cast<long>(t_.size()); }
  bool empty() const { return t_.empty(); }
  double dt() const { return h_.dt; }
  double duration() const { return t_.empty() ? 0.0 : t_.back(); }
  const std::vector<double> &times() const { return t_; } // [ticks]: each tick's end (s)
  const std::vector<run_log_leg> &legs() const { return legs_; }
  bool finished() const { return finished_; } // it has its end line
  // Each arm's nav_stats record at the end ([arms]; empty before the end line).
  const std::vector<std::string> &end_nav_stats() const { return end_stats_; }
  // What the reader skipped (a last line cut short), one note each.
  const std::vector<std::string> &notes() const { return notes_; }

  // A column's index by name, or -1.
  int agent_column(std::string_view name) const;
  int arm_column(std::string_view name) const;
  // A value: tick k, arm a, agent i, column c (NaN for a column out of range).
  double at(long k, int a, int i, int c) const;
  double arm_at(long k, int a, int c) const;
  // By name (NaN for a column the log lacks).
  double at(long k, int a, int i, std::string_view column) const;
  double arm_at(long k, int a, std::string_view column) const;
  // A column over the ticks for arm a (and agent i), and its running sum, summed in tick order.
  std::vector<double> series(int a, int i, std::string_view column) const;
  std::vector<double> arm_series(int a, std::string_view column) const;
  std::vector<double> cumulative(int a, int i, std::string_view column) const;
  // The running sum to tick k inclusive (summed as cumulative() does).
  double sum_to(long k, int a, int i, std::string_view column) const;

  // ── pairs: a value per ordered pair of agents (i to j), on the ticks that carry them ──
  const std::vector<std::string> &pair_columns() const { return h_.pair_columns; }
  int pair_column(std::string_view name) const; // its index, or -1
  bool has_pair(long k) const;                  // tick k carries pair values
  // Tick k, arm a, from agent i to agent j, pair column c: NaN on a tick without pair values, on
  // the diagonal unless the log gave one, for a pair with no value, and out of range.
  double pair_at(long k, int a, int i, int j, int c) const;
  double pair_at(long k, int a, int i, int j, std::string_view column) const;
  // Over the ticks (NaN on those without).
  std::vector<double> pair_series(int a, int i, int j, std::string_view column) const;

  // ── events, in the order they were added or read ──
  const std::vector<run_log_event> &events() const { return events_; }
  // The events covering tick k (indices into events(), in order); with `arm` >= 0, only those
  // concerning that arm (theirs, or every arm's).
  std::vector<std::size_t> events_at(long k, int arm = -1) const;
  // Every kind, in the order each first appears.
  std::vector<std::string> event_kinds() const;

  // The tick showing at time t: the last one ending at or before it, to a microsecond (the first
  // before that).
  long index(double t) const;
  // The leg tick k is in (0, 1, ...).
  int leg_of(long k) const;

  // ── building one (what arms_run does) ──
  void begin_leg(long tick, std::vector<double> goals);
  // Close the running leg with each arm's nav_stats record.
  void end_leg(std::vector<std::string> nav_stats);
  // A tick: its end time, agent values [arms][agents][agent columns], arm values [arms][arm
  // columns]. Throws std::invalid_argument for the wrong sizes.
  void add_tick(double t, const std::vector<double> &agent_values,
                const std::vector<double> &arm_values);
  // The same with the tick's pair values, [arms][agents][agents][pair columns] (NaN for none);
  // empty: none this tick.
  void add_tick(double t, const std::vector<double> &agent_values,
                const std::vector<double> &arm_values, const std::vector<double> &pair_values);
  // An event, kept after the ticks recorded so far (write() puts its line there). Throws
  // std::invalid_argument for a negative tick, an end before its tick, an `at` that is not 2 or 3
  // numbers, or data or extra that is not JSON (extra an object).
  void add_event(run_log_event e);
  void finish(std::vector<std::string> nav_stats);

  // The lines: the header, a leg, a tick k, an event, a leg's end, the end (each without its
  // newline).
  std::string leg_json(std::size_t leg) const;
  std::string leg_end_json(std::size_t leg) const;
  std::string tick_json(long k) const;
  std::string event_json(std::size_t i) const;
  std::string end_json() const;

  // The whole log, and back. read() throws std::runtime_error for a file that is not a run log
  // (another schema, or a malformed line before the last).
  void write(std::ostream &out) const;
  void write(const std::string &path) const;
  static run_log read(std::istream &in);
  static run_log read(const std::string &path);

  // Several logs of the same ticks side by side, one arm of each (arm `arms[j]` of logs[j]),
  // renamed `names[j]` in slot j: a scrubber's checkpoint beside step 0. Pair values come along
  // when every log names the same pair columns; each log's events for its arm come along as arm
  // j's, and the first log's events for every arm as they are. Throws std::invalid_argument for
  // logs that differ in agents, columns or tick count.
  static run_log stack(const std::vector<const run_log *> &logs, const std::vector<int> &arms,
                       const std::vector<std::string> &names);

private:
  std::size_t agent_stride() const { return h_.agent_columns.size(); }
  std::size_t arm_stride() const { return h_.arm_columns.size(); }
  std::size_t pair_block() const {
    return h_.arms.size() * h_.agents * h_.agents * h_.pair_columns.size();
  }
  run_log_header h_;
  std::vector<double> t_;
  std::vector<double> agent_; // [ticks][arms][agents][agent columns]
  std::vector<double> arm_;   // [ticks][arms][arm columns]
  std::vector<double> pair_;  // a block per tick that carries them: [arms][agents][agents][columns]
  std::vector<long> pair_of_; // [ticks]: the tick's block, or -1
  std::vector<run_log_event> events_;
  std::vector<long> event_pos_; // [events]: the ticks recorded before it (where its line goes)
  std::vector<run_log_leg> legs_;
  std::vector<std::string> end_stats_;
  std::vector<std::string> notes_;
  bool finished_ = false;
};

// Streams a run log's lines to a file as a run makes them, so a run that stops early leaves a log
// that reads up to its last tick.
class run_log_writer {
public:
  // Throws std::runtime_error when the file can't be opened.
  explicit run_log_writer(const std::string &path);
  ~run_log_writer();
  run_log_writer(const run_log_writer &) = delete;
  run_log_writer &operator=(const run_log_writer &) = delete;
  void line(const std::string &json); // one line, flushed
  const std::string &path() const { return path_; }

private:
  std::string path_;
  std::unique_ptr<std::ofstream> out_;
};

} // namespace nav
} // namespace cvc

#endif // __CVC_NAV_RUN_LOG_H__
