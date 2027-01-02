/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

#ifndef CVC_ARIADNE_CHART_DRAW_H
#define CVC_ARIADNE_CHART_DRAW_H

// chart: and plot: drawn on the canvas's primitives (docs/roadmap/ARIADNE_CANVAS.md 13.2, CV8a):
// the core lays a chart out in the box a backend gives it, in px, builds its axes, curves, bands,
// markers, cursor and legend as canvas shapes, and hit tests them; every backend draws the result
// as it draws a canvas (Backend::chart's and Backend::plot_lines' defaults, chart_draw.cpp). What
// the core keeps for a chart between frames is a ChartDraw (ChartSpec::draw).

#include <cstdint>
#include <cvc/ariadne/backend.h>
#include <string>
#include <unordered_set>
#include <vector>

namespace cvc {
namespace ariadne {

// A chart laid out in its box: px from the box's top left, y down. The plot is the rectangle the
// curves fill; x and y map data (y in axis units, its log on a log axis) into it.
struct ChartLayout {
  float box_w = 0.0f, box_h = 0.0f;
  bool ok = false; // something to show (else "no series" or "no data")
  float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
  double xlo = 0.0, xhi = 1.0, ylo = 0.0, yhi = 1.0;
  float line_h = 0.0f; // a line of text, px
  // The legend's entries, where this canvas holds them (the top legend's canvas, or the column at
  // the right of the chart's): each one's series and its box, swatch and name together.
  struct Entry {
    std::size_t series = 0;
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
  };
  std::vector<Entry> entries;
  float X(double x) const;
  float Y(double axis_v) const;
  double x_at(float px) const;
  bool inside(float px, float py) const { return px >= x0 && px <= x1 && py >= y0 && py <= y1; }
  // The entry at (px, py), or -1.
  int entry_at(float px, float py) const;
};

// One of a chart's canvases as last drawn: what its drawing (all but the pointer's part) was
// built from, and what it became.
struct ChartCanvasKept {
  bool built = false;
  std::uint64_t data = 0; // ChartDraw::data it was built at
  std::string key;        // everything else it depends on, joined
  ChartLayout layout;
  std::vector<CanvasPrim> base; // without the pointer's crosshair and readout
  std::uint64_t base_rev = 0;
  std::vector<CanvasPrim> drawn; // base and this frame's pointer prims, while there are any
};

// What the core keeps for one chart between frames (ChartSpec::draw).
struct ChartDraw {
  // The chart's id, pushed around its canvases so that two charts never share a backend's state
  // (their labels may be the same).
  std::string id;
  // The series its legend hides, by key (the label, or "#<i>"): a set the Runtime keeps apart from
  // the chart's cache, so a chart not drawn for a while (a closed window) still hides them.
  std::unordered_set<std::string> *hidden = nullptr;
  std::unordered_set<std::string> own_hidden; // when no one gave `hidden`
  // Moves when the spec's series, markers or log axis changed (emit_chart's cache).
  std::uint64_t data = 0;
  ChartCanvasKept chart, legend;
  float legend_w = 0.0f; // the top legend's width as last laid out (its rows), 0 none yet
  // x_zoom: a pan under way, the window's right edge where it began and the plot's x a px then.
  bool pan = false;
  double pan_hi = 0.0, pan_x_per_px = 0.0;
  // overview: a brush drag under way (1 moves it, 2 its left edge, 3 its right edge), and the
  // brush where it began.
  int brush_drag = 0;
  double brush_lo = 0.0, brush_hi = 0.0;
  std::unordered_set<std::string> &hidden_set() { return hidden ? *hidden : own_hidden; }
};

// The text forms a backend shows where it draws no picture (the canvas's text form): a chart's
// heading, sparklines, markers and cursor, and a plot's sparkline. Exactly what Backend::chart and
// Backend::plot_lines drew before CV8a.
void chart_text_form(Backend &b, const char *label, const ChartSpec &spec);
void plot_text_form(Backend &b, const char *label, const std::vector<float> &values, double lo,
                    double hi, const std::string &overlay);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_CHART_DRAW_H
