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

#ifndef CVC_ARIADNE_HEATMAP_DRAW_H
#define CVC_ARIADNE_HEATMAP_DRAW_H

// heatmap: drawn on the canvas's primitives (docs/roadmap/ARIADNE_CANVAS.md 13.2, CV8b): the core
// lays a heatmap out (in px where the backend has pixels, on whole cells in a terminal), builds
// its cells, texts, marks, outlines and legend as canvas primitives, and hit tests its cells;
// every backend draws the result as it draws a canvas (Backend::heatmap's default,
// heatmap_draw.cpp). What the core keeps for a heatmap between frames is a HeatmapDraw
// (HeatmapSpec::draw).

#include <cstdint>
#include <cvc/ariadne/backend.h>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

// A heatmap laid out in its box: px from the box's top left. Cell (r, c) is `cell_w` x `cell_h`
// px at (grid_x + c * pitch_x, grid_y + r * pitch_y); a gap between cells is no cell.
struct HeatmapLayout {
  bool terminal = false; // on whole cells of `col` x `row` px (a terminal's)
  float col = 8.0f, row = 16.0f;
  float grid_x = 0.0f, grid_y = 0.0f;
  float cell_w = 0.0f, cell_h = 0.0f, pitch_x = 0.0f, pitch_y = 0.0f;
  float box_w = 1.0f, box_h = 1.0f;
  int rows = 0, cols = 0;
  // A terminal's: a cell's columns, its pitch in columns, the row labels' columns (and the one
  // after them), the column labels' rows, and the legend's columns (0: no legend).
  int cell_cols = 2, pitch_cols = 2, lead = 0, head = 0, legend_cols = 0;
  // The cell at (x, y), px; false over a gap, a label or the legend.
  bool cell_at(float x, float y, int &r, int &c) const;
};

// What the core keeps for one heatmap between frames (HeatmapSpec::draw): one for each bind and
// label, so two heatmaps of the same subtree under the same label share it (their drawing and their
// keyboard's cell), as they share what was read.
struct HeatmapDraw {
  // Its bind's resolved path, pushed around its canvas (which pushes the label after it), so that
  // two heatmaps of different subtrees never share a backend's state, whatever their labels.
  std::string id;
  // The keyboard's cell, where the backend gives the canvas the keyboard's focus (a terminal's):
  // the arrows move it, Enter or Space clicks it, and while focused it shows and counts as hovered.
  int cur_row = 0, cur_col = 0;
  // The drawing as last built (all but the pointer's outline), and what it was built from.
  bool built = false;
  std::uint64_t data = 0; // HeatmapSpec::revision it was built at
  std::string key;        // everything else it depends on, joined
  std::vector<CanvasPrim> base;
  std::uint64_t base_rev = 0;
  std::vector<CanvasPrim> drawn; // base and the hovered cell's outline, while there is one
  std::uint64_t drawn_rev = 0;   // the revision drawn was made for
};

// The text form a backend shows where it draws no picture (the canvas's text form): the label, a
// line of column labels, a line a row and the legend's stops. Exactly what Backend::heatmap drew
// before CV8b.
void heatmap_text_form(Backend &b, const char *label, const HeatmapSpec &spec);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_HEATMAP_DRAW_H
