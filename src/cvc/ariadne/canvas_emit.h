/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The Runtime's half of Kind::Canvas (private to the Ariadne core; docs/roadmap/ARIADNE_CANVAS.md
// sections 3.7 and 4): read a canvas's display list from cvc::state, again only where it was
// written, build its geometry with a CanvasBuilder, hand the backend a CanvasSpec, and turn what
// the backend reports (the pointer over the box, in px) into canvas units, the shape under it, the
// handlers, `pick:`'s and `pointer:`'s writes and the tooltip. Kept out of ariadne.cpp so the walk
// stays a dispatcher.

#ifndef CVC_ARIADNE_CANVAS_EMIT_H
#define CVC_ARIADNE_CANVAS_EMIT_H

#include <cstdint>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/canvas.h>
#include <cvc/ariadne/widget.h>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

// One canvas instance's cache (keyed by its resolved bind and its instance), section 4.2: each
// shape as last read and the write generation it was read at, the builder that keeps each shape's
// geometry between builds, the geometry, and the gesture in progress. The state tree holds the
// only copy of the list; this is what was derived from it.
struct CanvasCache {
  bool built = false;
  bool live = false;          // a shape followed a link: those shapes are read every frame
  std::uint64_t gen = 0;      // <bind>'s write generation when it was last read
  std::uint64_t revision = 0; // canvas_geometry_hash of what was built
  std::uint64_t used = 0;     // the frame that last drew it (sweep_canvas_caches)
  struct Kept {
    CanvasShape shape;
    std::uint64_t gen = 0; // <bind>.shapes.<name>'s generation when it was read
    bool live = false;     // it followed a link
  };
  std::map<std::string, Kept> shapes; // by name; the build orders them (section 3.3)
  std::vector<std::string> names;     // the list's names, in the tree's order, within the cap
  CanvasBuilder builder;
  CanvasGeometry geo;
  double px_per_unit = 0.0; // what the geometry was flattened for
  float text_size = 0.0f;
  float text_probe = -1.0f; // canvas_text_probe when it was built: another font measures another
  float text_rgb[3] = {-1.0f, -1.0f, -1.0f};
  bool y_up = false;
  std::size_t shapes_read = 0;       // shapes read since the cache was made (a test's counter)
  std::vector<std::string> pictures; // the distinct pictures the geometry draws
  // The gesture: the hit a press landed on, kept until it ends (section 3.7).
  bool pressing = false;
  CanvasHit press;
  // What `pointer:` holds, so it is written only when it changes.
  bool pointer_set = false;
  std::string pointer_shape;
  double pointer_x = 0.0, pointer_y = 0.0;
  int pointer_index = -1;
  // The box the backend last drew it at (0: it reported none): fill's default view.
  float box_w = 0.0f, box_h = 0.0f;
};

// What a canvas's handler gets as `event` (section 3.7): spec §10.2's fields (px from the box's
// top left, the drag this gesture, the button from 1), then the canvas's.
struct CanvasPointerEvent {
  float x = 0, y = 0, dx = 0, dy = 0;
  int button = 0;
  double cx = 0, cy = 0;   // the pointer in canvas units
  double dcx = 0, dcy = 0; // the drag this gesture in canvas units
  double lx = 0, ly = 0;   // in the named shape's own units (cx, cy for none)
  std::string shape;       // the shape named ("" for none); for a drag, the one it began on
  std::vector<std::string> parents; // its groups, innermost first
  int index = -1;                   // a sprites batch's instance (-1 none)
  int link = -1;                    // a text's link (-1 none)
  std::string href;                 // that link's href
};

// A picture by `src` (a host-published name, or a URI the media cache fetches), resolved for this
// frame: the name it is published under ("" while it loads or when it failed), its status
// (loading, ready or failed) and the reason it failed.
struct CanvasPicture {
  std::string name;
  std::string status = "ready";
  std::string error;
};

struct CanvasContext {
  cvc::app &app;
  Backend &backend;
  std::function<std::string(const std::string &)> resolve;         // bind -> state path
  std::function<std::string(const std::string &)> eval_text;       // view:'s expression
  std::function<std::string(const std::string &)> eval_or_literal; // a computed tooltip's text
  std::function<std::uint64_t(const std::string &)> written;       // a subtree's write generation
  std::function<void(const std::string &, const CanvasPointerEvent &)> enqueue; // a handler
  // A shape's picture: its src and auth.
  std::function<CanvasPicture(const std::string &, const std::string &)> picture;
  std::function<void(const std::string &)> warn_once; // a de-duplicated diagnostic
  std::unordered_map<std::string, CanvasCache> &caches;
  std::uint64_t frame = 0;
  // §10.2 shows a tooltip with the widget's options (`tooltip:` as a map); empty: set_tooltip.
  std::function<void(const std::string &)> show_tooltip;
  std::string instance;  // this instance's place in the tree (its id:, or the walk's key)
  bool disabled = false; // fires nothing
  bool has_background = false;
  Backdrop background; // spec §10.2's background:, behind the shapes
  // The main window's canvas (docs/roadmap/ARIADNE_CANVAS.md 5.1): `draw` draws it in place of
  // Backend::canvas and gives what the pointer did over no window, and the box is the main
  // window, `box_w` x `box_h` px.
  std::function<CanvasEvent(const CanvasSpec &)> draw;
  float box_w = 0.0f, box_h = 0.0f;
};

// What a frame of a canvas did: whether a click on it was its own (a handler or a pick took it,
// so a clickable group around it does not get it), and what the pointer is over (a context menu
// opened now names it).
struct CanvasEmitted {
  bool took = false;
  bool over = false; // the pointer is over the box
  std::string shape; // the shape under it ("" for none)
  double cx = 0.0, cy = 0.0;
  // Its pictures this frame: ready, loading or failed, and why the first that failed did (what
  // `status:` is written, and the main window's ariadne.main_window.status).
  std::string status = "ready", error;
};

// Emit one Kind::Canvas widget.
CanvasEmitted emit_canvas(CanvasContext &ctx, const Widget &w);

// The font a backend measures text of `size_px` in, as one number: a sample's width in every style.
// What keeps a drawing with texts compares it, so a new `font:`, theme or UI size lays it out
// again.
float canvas_text_probe(const Backend &backend, float size_px);

// Forget the caches of canvases no frame drew for `max_age` frames.
void sweep_canvas_caches(std::unordered_map<std::string, CanvasCache> &caches, std::uint64_t frame,
                         std::uint64_t max_age = 300);

// A tooltip template with the pointer's tokens filled in: {shape}, {cx}, {cy} (six significant
// digits) and {tip} (the hovered shape's tip, else its group's).
std::string canvas_tooltip_tokens(const std::string &tmpl, const CanvasPointerEvent &e,
                                  const std::string &tip);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_CANVAS_EMIT_H
