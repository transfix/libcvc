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

#ifndef CVC_ARIADNE_TF_EDITOR_DRAW_H
#define CVC_ARIADNE_TF_EDITOR_DRAW_H

// tf_editor: drawn on the canvas's primitives (docs/roadmap/ARIADNE_CANVAS.md 13.2, CV8c): the
// core lays the transfer-function editor out (a zoom strip, the editor's canvas and an axis line),
// builds the ramp, histogram, overlays, bars, curve and handles as canvas primitives, routes the
// canvases' pointer through the cvc::tf gesture, and opens its right-click menu, dialogs and
// tooltips through the backend's calls (Backend::tf_editor's default, tf_editor_draw.cpp). What
// the core keeps for an editor between frames is a TfEditorDraw (TfEditorInput::draw).

#include <cstdint>
#include <cvc/ariadne/backend.h>
#include <cvc/tf/editor.h>
#include <cvc/tf/model.h>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

// What the core keeps for one transfer-function editor between frames: one for each place in the
// tree its key is drawn at (TfEditorCache), so two editors on one model keep their own drag,
// selection and menu.
struct TfEditorDraw {
  // Its number among the places its key is drawn at, fixed while the place keeps it: 0 the first.
  // The later ones push it as an id, so their canvases and menus are their own, and an editor
  // shown or hidden elsewhere changes no other's ids.
  int slot = 0;
  std::uint64_t used = 0; // the walk that last drew it (sweep_tf_editor_caches)

  cvc::tf::gesture gesture;
  bool grab_main = false;   // the gesture began on the editor's canvas (else on the zoom strip)
  cvc::tf::handle selected; // the node Delete and the context menu act on: the last one clicked
  // The bound model as this editor last saw or wrote (committed) it: what the handles it holds
  // across frames (selected, menu_handle, color_target) index into.
  cvc::tf::model expected;
  cvc::tf::model work;  // a delayed-update drag's in-flight model (interactive_updates: false)
  bool working = false; // `work` is live
  // Where the context menu was opened and what was under it, so its actions apply there and not
  // wherever the pointer is when an item is chosen.
  double menu_t = 0.0;
  float menu_a = 0.f;
  cvc::tf::handle menu_handle;
  // The handle under the pointer and since when (Backend::ui_seconds): a hover tooltip waits for
  // the pointer to settle, so sweeping across the canvas does not flash one per bar it crosses.
  cvc::tf::handle hot;
  double hot_since = 0.0;
  // Since when the pointer has been over empty canvas (-1: it is not), for the readout tooltip.
  double empty_since = -1.0;
  // The colour dialog: opened next, its target (a colour node by index, an isocontour by id), the
  // colour picked and the one it started from.
  bool open_color = false;
  cvc::tf::handle color_target;
  float color_rgb[3] = {1.f, 1.f, 1.f};
  float color_ref[3] = {1.f, 1.f, 1.f};
  // The .vinay import / export dialog.
  bool open_file = false;
  bool file_export = false;
  std::string file_path;
  std::string file_error;

  // A drawing as last built and what it was built from (a hash of everything it shows), for the
  // zoom strip, the canvas, the axis line and the legend: built again only when that changed.
  struct Kept {
    bool built = false;
    std::uint64_t from = 0;
    std::vector<CanvasPrim> prims;
    std::uint64_t rev = 0; // canvas_geometry_hash of prims
  };
  Kept strip, canvas, axis, legend;
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_TF_EDITOR_DRAW_H
