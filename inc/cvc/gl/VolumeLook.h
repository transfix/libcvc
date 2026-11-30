/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// VolumeLook -- how one view restyles a volume node: Ariadne's viewport `override:` on a volume
// (docs/ARIADNE.md 5.18, ARIADNE_SHELL.md 4.4 "Restyling volumes in views"). Three steps, in this
// order:
//
//   transfer function  the view's own (a cvc::tf::model, its `auto` domain over the node's data
//                      range), or the node's own when it sets none;
//   colour             every colour point replaced by this colour, the opacity kept: the volume in
//                      one hue;
//   opacity            every opacity point scaled (and clamped to [0, 1]).
//
// The three volume renderers take it in their view props: VolumeNode's view twin (scene_views),
// VolSliceNode::viewProp (a transfer-function texture of the view's own) and VolRenNode::viewProp
// (the view's raycast). The main view and every view without one keep the node's own look.

#ifndef CVC_GL_VOLUMELOOK_H
#define CVC_GL_VOLUMELOOK_H

#include <array>
#include <cvc/tf/model.h>
#include <vector>

namespace cvc {
namespace gl {

struct VolumeLook {
  bool has_tf = false;
  cvc::tf::model tf; // the view's transfer function, when has_tf
  bool has_color = false;
  std::array<double, 3> color{1.0, 1.0, 1.0};
  double opacity = -1.0; // every opacity point scaled by it; < 0 leaves them as they are

  bool empty() const { return !has_tf && !has_color && opacity < 0.0; }
  bool operator==(const VolumeLook &o) const;
  bool operator!=(const VolumeLook &o) const { return !(*this == o); }

  // The look applied to a node's flat tables (the VolumeNode / volren / volslice encodings, in data
  // units): colour value,r,g,b,... and opacity value,a,... `lo` and `hi` are the node's data range,
  // which an `auto` domain spans. With has_tf the view's transfer function replaces the node's
  // tables first (cvc::tf::color_table / opacity_table; a fully transparent model gives empty
  // tables, the renderers' "no transfer function" path).
  void apply(std::vector<double> &color_table, std::vector<double> &opacity_table, double lo,
             double hi) const;

  // The same on coupled points, value,r,g,b,a,... (volren's and volslice's transfer functions):
  // split into the two tables, the look applied, and merged back at the union of their values,
  // each table sampled piecewise-linearly there (held past its ends; an empty colour table samples
  // black, an empty opacity table 0). Two empty tables give no points.
  void apply_coupled(std::vector<double> &value_rgba, double lo, double hi) const;

  // The colour and opacity steps alone, on one RGBA sample (each channel 0..1).
  void restyle(float &r, float &g, float &b, float &a) const;
};

} // namespace gl
} // namespace cvc

#endif // CVC_GL_VOLUMELOOK_H
