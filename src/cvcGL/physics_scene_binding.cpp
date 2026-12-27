/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <cvc/gl/GraphicsNode.h>
#include <cvc/gl/physics_scene_binding.h>
#include <cvc/physics/pose_binding.h>
#include <cvc/physics/world.h>
#include <mutex>

namespace cvc {
namespace gl {

using physics::body_id;

// The binding is core's (cvc::physics::pose_binding: the tracker, the bound bodies and groups, and
// the poses between the last two states); this one's targets are scene nodes, posed in the frame
// node's world.
struct physics_scene_binding::impl {
  explicit impl(physics::world &w) : core(w) {}

  physics::pose_binding core;

  mutable std::mutex m;                    // the frame
  std::weak_ptr<const GraphicsNode> frame; // the physics frame's node (none: the root)
  bool has_frame = false;
  // The frame as present() found it, for the targets it poses; one present() at a time.
  std::mutex present_m;
  std::shared_ptr<const GraphicsNode> presenting;
};

namespace {

// A body drawn with a scene node: its world matrix put at frame-world x pose.
struct node_target : physics::pose_binding::target {
  node_target(std::weak_ptr<GraphicsNode> n, const std::shared_ptr<const GraphicsNode> *frame)
      : node(std::move(n)), frame(frame) {}
  bool expired() const override { return node.expired(); }
  void pose(const double world[16]) override {
    if (const std::shared_ptr<GraphicsNode> n = node.lock())
      n->setWorldPoseMatrix(world, *frame);
  }
  std::weak_ptr<GraphicsNode> node;
  const std::shared_ptr<const GraphicsNode> *frame; // the binding's `presenting`
};

} // namespace

physics_scene_binding::physics_scene_binding(physics::world &w)
    : _impl(std::make_unique<impl>(w)) {}
physics_scene_binding::~physics_scene_binding() = default;

void physics_scene_binding::bind(body_id id, const std::shared_ptr<GraphicsNode> &node,
                                 const double body_from_visual[16]) {
  _impl->core.bind(id, std::make_shared<node_target>(node, &_impl->presenting), body_from_visual);
}

void physics_scene_binding::unbind(body_id id) { _impl->core.unbind(id); }

bool physics_scene_binding::bound(body_id id) const { return _impl->core.bound(id); }

physics_scene_binding::group_id physics_scene_binding::bind_group(const std::vector<body_id> &ids,
                                                                  pose_sink sink) {
  return _impl->core.bind_group(ids, std::move(sink));
}

void physics_scene_binding::unbind_group(group_id g) { _impl->core.unbind_group(g); }

void physics_scene_binding::set_frame(const std::shared_ptr<const GraphicsNode> &frame) {
  std::lock_guard<std::mutex> lock(_impl->m);
  _impl->frame = frame;
  _impl->has_frame = static_cast<bool>(frame);
}

std::shared_ptr<const GraphicsNode> physics_scene_binding::frame() const {
  std::lock_guard<std::mutex> lock(_impl->m);
  return _impl->has_frame ? _impl->frame.lock() : nullptr;
}

physics::pose_tracker &physics_scene_binding::tracker() { return _impl->core.tracker(); }

std::uint64_t physics_scene_binding::follow(const cvc::world_clock &clock) {
  return _impl->core.follow(clock);
}

void physics_scene_binding::present(const cvc::world_clock &clock, double clock_alpha) {
  present(_impl->core.tracker().alpha(clock, clock_alpha));
}

void physics_scene_binding::present(double alpha) {
  std::lock_guard<std::mutex> plock(_impl->present_m);
  std::shared_ptr<const GraphicsNode> frame;
  bool frame_gone = false;
  {
    std::lock_guard<std::mutex> lock(_impl->m);
    if (_impl->has_frame) {
      frame = _impl->frame.lock();
      frame_gone = !frame;
    }
  }
  // No world to draw the bodies in when the frame is gone; groups still get their poses. The
  // targets read the frame from `presenting`.
  _impl->presenting = std::move(frame);
  _impl->core.present(alpha, !frame_gone);
  _impl->presenting.reset();
}

std::size_t physics_scene_binding::node_count() const { return _impl->core.node_count(); }

std::size_t physics_scene_binding::group_count() const { return _impl->core.group_count(); }

std::size_t physics_scene_binding::last_posed() const { return _impl->core.last_posed(); }

} // namespace gl
} // namespace cvc
