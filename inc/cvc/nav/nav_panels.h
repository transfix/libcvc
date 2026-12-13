/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// What the arms' windows show (the shipped components nav_lab_stats.ari and nav_lab_ledger.ari),
// from a run log (cvc/nav/run_log.h) at a tick: a live run's log at its last tick, a replay's at
// the play head, so a replay shows at a tick what the live run showed there, cell for cell. Every
// host writes them through these functions (pycvc_gl.nav_lab, a C++ Ariadne host, the browser's),
// as pycvc's Host.set_table and set_plot lay them out in the state tree:
//
//   a table at `key`:  key = the row count, key.<i>.<column> = a cell's text, key_columns.<j>
//   a chart at `key`:  key.s.<i>.{label, x, y, style} (x and y comma-separated), key.m.<j>.{x,
//                      label, kind}, for a chart: widget with bind: key
//
// The keys (under the host's prefix):
//   arms.stats     a row per arm: arm, colour, clear_min, clear_mean, pen, path, elapsed, ms,
//   reached ledger.coef    a row per arm: arm, alpha, beta, gamma, lam_soft, lam_hard, mu
//   ledger.terms   a row per arm: arm, potential, u_goal, u_barrier, u_soft, u_hard, u_terrain
//   ledger.books   a row per arm: arm, dU, drive, projection, context, dKE, residual (summed)
//   ledger.tick    the same, this tick's
//   ledger.plant   the chosen arm's plant ledger: key, value ("n/a" where it does not apply), unit
//   ledger.plant_note
//   arms.clearance, ledger.cum, ledger.compare   the charts (every tick, a marker at each leg)
// The Ledger's rows and the plant ledger are for one agent of each arm (ledger.vehicle, 0..);
// with one agent per arm, the arm's vehicle.

#ifndef __CVC_NAV_NAV_PANELS_H__
#define __CVC_NAV_NAV_PANELS_H__

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace nav {

class run_log;

// A number as a cell shows it: `digits` after the point, "-" when it is not finite.
std::string panel_number(double v, int digits);
// Ariadne chart:'s colour slot c<slot>'s name (blue, orange, green, amber, pink, dark green,
// purple, red), cycling past 8.
const char *slot_colour(int slot);

struct panel_table {
  std::string key;
  std::vector<std::string> columns;
  std::vector<std::vector<std::string>> rows; // a cell per column
  // The cell at row r, column `name` ("" for none).
  std::string cell(std::size_t r, const std::string &name) const;
};

struct chart_series {
  std::string label, style;
  std::vector<double> x, y; // NaN is a gap
};

struct chart_marker {
  double x = 0;
  std::string label;
  std::string kind = "note"; // best, elbow, plateau or note
};

struct chart_plot {
  std::string key;
  std::vector<chart_series> series;
  std::vector<chart_marker> markers;
};

// The Stats and Ledger tables at tick k (arms.stats, ledger.coef, ledger.terms, ledger.books,
// ledger.tick), the Ledger's for agent `agent` of each arm. Before the first tick (k < 0, or an
// empty log) every number is "-".
std::vector<panel_table> arms_tables(const run_log &log, long k, int agent);
// Arm a's agent's plant ledger at tick k (ledger.plant), and its note.
panel_table plant_table(const run_log &log, long k, int a, int agent);
std::string plant_note(const run_log &log, long k, int a, int agent);
// The charts over the whole run: every arm's clearance (m) for `agent`, arm a's agent's books
// summed over the ticks, and `book`'s for every arm; a marker where each leg after the first
// starts.
std::vector<chart_plot> arms_charts(const run_log &log, int a, int agent, const std::string &book);

// ── the state tree ─────────────────────────────────────────────────────────────────────────────

// `prefix`.`key`, or `key` with no prefix.
std::string panel_path(const std::string &prefix, const std::string &key);
// Read a key's text ("" or `dflt` when it is not there), and write one.
std::string panel_get(cvc::app &app, const std::string &path, const std::string &dflt = "");
void panel_set(cvc::app &app, const std::string &path, const std::string &value);
// A table or chart at its key under `prefix`. A chart's series longer than `max_points` keep their
// ends and each bucket's lowest and highest point and first gap, as Host.set_plot does.
void write_table(cvc::app &app, const std::string &prefix, const panel_table &t);
void write_chart(cvc::app &app, const std::string &prefix, const chart_plot &c,
                 int max_points = 2000);

// Which arm and agent the Ledger, the plant ledger and the charts show, read from the document:
// ledger.agent (an arm's name; the first when it names none), ledger.vehicle (an agent index),
// ledger.book (a book's name; dU by default). The arms' names go to arms.names (one a line) and
// the agents' count to arms.agents, for the combos.
struct panel_choice {
  int arm = 0, agent = 0;
  std::string book = "dU";
  bool operator==(const panel_choice &o) const {
    return arm == o.arm && agent == o.agent && book == o.book;
  }
};
panel_choice read_choice(cvc::app &app, const std::string &prefix, const run_log &log);
// The index of the arm `name` names in the log, or `dflt`.
int arm_index(const run_log &log, const std::string &name, int dflt = 0);

// Every table, the plant ledger and its note at tick k, for `c` (and arms.names, arms.agents).
void publish_tables(cvc::app &app, const std::string &prefix, const run_log &log, long k,
                    const panel_choice &c);
void publish_charts(cvc::app &app, const std::string &prefix, const run_log &log,
                    const panel_choice &c);

// ── the play head ──────────────────────────────────────────────────────────────────────────────

// The play head over a run of `duration` s with ticks of `dt` s, driven by the document's
// transport (the shipped sim_transport component): sim.paused and sim.speed; step() moves it a
// tick on and restart() back to the start (a host calls them on sim.step and sim.restart);
// play.pos (0..1) follows it, and moves it when dragged; play.loop wraps it at the end, else it
// stops there; seek() puts it at play.seek (a chart's click). update() writes play.pos, play.t
// (s, the charts' cursor) and play.time each frame, and returns the time.
class play_head {
public:
  play_head(double duration, double dt, double at = 0.0);
  void step();
  void restart(cvc::app &app, const std::string &prefix);
  void seek(cvc::app &app, const std::string &prefix);
  void set(double t);
  double update(cvc::app &app, const std::string &prefix, double frame_dt);
  double time() const { return t_; }
  double duration() const { return duration_; }

private:
  double clamp(double t) const;
  double duration_, dt_, t_;
  bool wrote_ = false;
  double pos_ = 0.0; // the position this play head last wrote
};

// A pose to draw an arm's agent at: rear axle (m), heading, and its size (m).
struct ghost_pose {
  double x = 0, y = 0, heading = 0;
  double length = 0, width = 0, wheelbase = 0;
};
// Every arm's agents' poses at time t ([arms][agents]), between the ticks either side of it.
std::vector<std::vector<ghost_pose>> poses_at(const run_log &log, double t);

// ── a log's pairs and events at the play head ─────────────────────────────────────────────────

// A colour ramp's stop: a value and its colour (0..1).
struct ramp_stop {
  double at = 0;
  std::array<double, 3> rgb{};
};
// A ramp from text: "v colour, v colour, ..." (each colour "#rrggbb", "#rgb" or a chart slot
// c0..c7, "v:colour" too), or a heatmap's list, [[v, "colour"], ...]; sorted by value. Empty for
// text that is none of these.
std::vector<ramp_stop> parse_ramp(const std::string &text);
// Red, amber and green from lo to hi (the replay's default for a pair column).
std::vector<ramp_stop> default_ramp(double lo, double hi);
// The colour at v, mixed between the stops either side, the end stop's beyond them (grey for no
// stop), as "#rrggbb"; `rgb` gets it as 0..1.
std::string ramp_colour(const std::vector<ramp_stop> &ramp, double v,
                        std::array<double, 3> *rgb = nullptr);

// One direction of a pair at the play head: its value, drawn as the half of the line between the
// two agents' centres at `from`'s end, so each direction shows (a link heard one way only is half
// a line).
struct replay_link {
  int from = 0, to = 0;
  double value = 0;
  double x0 = 0, y0 = 0, x1 = 0, y1 = 0; // m: from's centre to the midpoint
  std::string colour;                    // "#rrggbb"
  std::array<double, 3> rgb{};
};
// Arm a's links in pair column c at tick k, from the last tick at or before k that carries pair
// values (*from gets it, -1 for none), at `poses` (that arm's agents, poses_at's); a pair without
// a finite value has none.
std::vector<replay_link> links_at(const run_log &log, long k, int a, int c,
                                  const std::vector<ramp_stop> &ramp,
                                  const std::vector<ghost_pose> &poses, long *from = nullptr);

// An event at the play head with a place on the map.
struct replay_zone {
  std::size_t event = 0;      // its index in the log's events()
  double x = 0, y = 0, r = 0; // m; r 0 when it gave none
  std::string kind, label;
  int slot = 0; // its kind's colour slot (event_slot), as on the timeline
};
// An event kind's colour slot: after the arms' (arms + its index in event_kinds()).
int event_slot(const run_log &log, const std::string &kind);
// The events that show at tick k concerning arm a (a < 0: any): those covering it, and a marker
// for `hold_s` s after its tick (indices into events()).
std::vector<std::size_t> events_showing(const run_log &log, long k, int a, double hold_s);
// Those of them with a place.
std::vector<replay_zone> zones_at(const run_log &log, long k, int a, double hold_s);
// The timeline (replay.timeline): a lane per event kind (y 1, 2, ...), each interval a line over
// the times the play head shows its ticks (a tick shows from its end until the next one's), each
// marker a point at its tick's, in its kind's slot; a marker where each leg after the first starts.
chart_plot events_chart(const run_log &log);
// Every event (replay.events: tick, end, t0, t1 (s, as the timeline draws it), kind, label, arm,
// agent, x, y, r), and those showing at tick k (replay.now: kind, label, tick, end, arm, agent).
panel_table events_table(const run_log &log);
panel_table events_now_table(const run_log &log, long k, int a, double hold_s);

// A recorded run played back: each frame, the play head moves, the tables show the tick at the
// play head and the charts the whole run (rewritten only when the choice changes). The host draws
// the ghosts from frame::poses and wires sim.step, sim.restart and the charts' seek to head().
//
// A log's pairs and events (run_log.h) show too, the drawing left to the host:
//   replay.pair.column   the document's: the pair column drawn as links ("none", "" or a name the
//                        log lacks: none); replay.pair.choices lists "none" and the log's, one a
//                        line, and replay.pair.count how many it has
//   replay.pair.ramp     the document's: the links' colours (parse_ramp), else red to green over
//                        the column's range in the run
//   replay.links         a row per link of the chosen arm (ledger.agent) at the play head: from,
//                        to, value, colour; replay.pair.text says which tick's they are
//   replay.hold          the document's: how long (s, default 2) a marker shows after its tick
//   replay.now           the events showing at the play head (events_now_table)
//   replay.events        every event (events_table), written once
//   replay.timeline      the timeline chart (events_chart), written with the charts
//   replay.extras        1 when the log has pair columns or events (the Timeline window shows)
// frame::links and frame::zones are what to draw: the links between the chosen arm's agents, and a
// circle at each showing event's place.
class replay_view {
public:
  explicit replay_view(std::shared_ptr<const run_log> log, double at = 0.0);
  struct frame {
    long k = 0; // the tick showing
    double t = 0;
    int leg = 0;
    std::vector<std::vector<ghost_pose>> poses;
    panel_choice choice;
    int pair_column = -1; // the pair column drawn, or -1
    long pair_tick = -1;  // the tick its values are from, or -1
    std::vector<replay_link> links;
    std::vector<replay_zone> zones;
  };
  frame update(cvc::app &app, const std::string &prefix, double dt, bool charts = true);
  play_head &head() { return head_; }
  const run_log &log() const { return *log_; }
  // Forget the charts written, so the next update writes them again.
  void redraw() { charted_ = false; }

private:
  std::shared_ptr<const run_log> log_;
  play_head head_;
  bool charted_ = false, listed_ = false;
  panel_choice shown_;
  int ramp_column_ = -2;
  std::string ramp_text_;
  std::vector<ramp_stop> ramp_;
};

} // namespace nav
} // namespace cvc

#endif // __CVC_NAV_NAV_PANELS_H__
