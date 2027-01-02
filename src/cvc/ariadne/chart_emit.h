/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The Runtime's half of Kind::Chart (private to the Ariadne core): read each series and marker of a
// chart from cvc::state, parse them (only when their text changes), hand the backend a ChartSpec,
// and write a pick back. Kept out of ariadne.cpp so the walk stays a dispatcher.

#ifndef CVC_ARIADNE_CHART_EMIT_H
#define CVC_ARIADNE_CHART_EMIT_H

#include "chart_draw.h"

#include <cstdint>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/widget.h>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

// An x window (x_span:, x_view:): [lo, hi] shown, whatever the data's extent.
struct ChartXWindow {
  bool on = false;
  double lo = 0.0, hi = 0.0;
  bool follow = false; // it ends at the newest x
  bool operator==(const ChartXWindow &o) const {
    return on == o.on && (!on || (lo == o.lo && hi == o.hi));
  }
  bool operator!=(const ChartXWindow &o) const { return !(*this == o); }
};

// The view x_zoom keeps for a chart with no x_view (the Runtime keeps it by the chart's key, as it
// does the series its legend hides): a span > 0, and a right edge unless it follows.
struct ChartView {
  double span = 0.0;
  bool follow = true;
  double hi = 0.0;
};

// One chart instance's parse cache (keyed by the instance: its resolved bind, label and series
// binds). A series is re-parsed only when the text it was parsed from changes, and the spec handed
// to the backend is rebuilt only when a series, a marker, the log axis or the x window changed.
struct ChartCache {
  struct Source {
    std::string text; // what the series was parsed from, its fields joined
    ChartSeries series;
  };
  std::vector<Source> sources;
  std::string markers_text;
  std::vector<ChartMarker> markers;
  bool log_y = false;
  bool built = false;
  bool has_newest = false; // the sources' x extent: where a following x window ends (newest)
  double newest_x = 0.0, oldest_x = 0.0;
  ChartXWindow window;    // the x window the spec's series were cut to
  ChartSpec spec;         // what the backend is handed
  ChartDraw draw;         // what its drawing keeps (spec.draw; CV8a)
  std::uint64_t used = 0; // the frame that last drew it (sweep_chart_caches)
};

struct ChartContext {
  cvc::app &app;
  Backend &backend;
  std::function<std::string(const std::string &)> resolve;   // bind -> state path (this scope)
  std::function<std::string(const std::string &)> eval_text; // a computed value's text
  // A title that is an expression: its text, or the title as written where it does not compute
  // (plain text that only starts with '('), as a menu item's label.
  std::function<std::string(const std::string &)> eval_title;
  std::function<void(const std::string &)> enqueue;          // fire the chart's `on:`
  std::function<void(const std::string &)> warn_once;        // a de-duplicated diagnostic
  std::unordered_map<std::string, ChartCache> &caches;
  // The series each chart's legend hides, by the chart's key: never swept, so a chart drawn again
  // after a while (its window closed and opened) still hides them (CV8a; ChartDraw::hidden).
  std::unordered_map<std::string, std::unordered_set<std::string>> &hidden;
  // The view x_zoom keeps for each chart with no x_view, by the chart's key; never swept either.
  std::unordered_map<std::string, ChartView> &views;
  std::uint64_t frame = 0;
};

// Emit one Kind::Chart widget.
void emit_chart(ChartContext &ctx, const Widget &w);

// Forget the caches of charts no frame drew for `max_age` frames (a closed window, a repeat's rows
// gone).
void sweep_chart_caches(std::unordered_map<std::string, ChartCache> &caches, std::uint64_t frame,
                        std::uint64_t max_age = 300);

// A series' `style:`: space- or comma-separated tokens, each a line (solid, dashed, dotted,
// points), a palette slot (c0..c7) or a colour (#rrggbb). Returns the tokens it did not know.
std::vector<std::string> parse_chart_style(const std::string &style, ChartSeries &s);

// Comma-separated numbers as doubles, oldest first: an empty or unreadable item is NaN, so a gap
// keeps its place. Locale-independent.
std::vector<double> parse_chart_numbers(const std::string &text);

// `s` cut to the x window [lo, hi]: its points in the window and, where the line between two
// finite points crosses an edge, a point there flagged in `edge` (its y and band interpolated on
// the axis: their logs on a log axis), with a gap after one where the line leaves. A points series
// keeps its points in the window, no more.
ChartSeries chart_cut_to_window(const ChartSeries &s, double lo, double hi, bool log_y);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_CHART_EMIT_H
