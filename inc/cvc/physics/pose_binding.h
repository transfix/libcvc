/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::pose_binding — draws a cvc::physics world's bodies with whatever stands for them in
// a view, between the world's last two states, with no renderer of its own.
//
//   cvc::physics::world w(cfg);
//   cvc::physics::pose_binding view(w);           // per world and view; no globals
//   view.bind(crate, std::make_shared<my_target>(...));
//   view.bind_group(swarm_ids, [&](const auto &poses) { pack_instances(poses); });
//   // every frame, before drawing:
//   const auto s = app.world_clock().advance(wall_dt);
//   view.follow(app.world_clock());               // steps the world
//   view.present(app.world_clock(), s.alpha);     // poses the targets
//
// A target is what a view draws a body with: a scene node (cvcGL's physics_scene_binding binds
// GraphicsNodes through this), a mirror node (scene_mirror.h), an Unreal actor. present() gives
// each bound target its world matrix: the body's pose (between the last two captured states,
// pose_tracker) times the body_from_visual offset it was bound with. A target that has expired()
// is unbound at the next present(); a body removed from the world unbinds its target, which keeps
// its last pose.
//
// One writer per actor: bind a body here when physics decides where it is (a dynamic body, a
// vehicle on Jolt). A kinematic actor driven by its own source is drawn by that source.
//
// Threads: thread-safe. present() poses the targets on the thread that calls it, without the
// binding's lock (a target may bind or unbind); one present() at a time. The world must outlive the
// binding.

#ifndef __CVC_PHYSICS_POSE_BINDING_H__
#define __CVC_PHYSICS_POSE_BINDING_H__

#include <cstdint>
#include <cvc/physics/pose_tracker.h>
#include <functional>
#include <memory>
#include <vector>

namespace cvc {

class world_clock;

namespace physics {

class world;

class pose_binding {
public:
  // What a body is drawn with.
  struct target {
    virtual ~target() = default;
    // Gone (its node destroyed, its view torn down): unbound at the next present().
    virtual bool expired() const = 0;
    // The body's world matrix (row-major 4x4) this frame, its offset applied.
    virtual void pose(const double world[16]) = 0;
  };

  explicit pose_binding(world &w);
  ~pose_binding();
  pose_binding(const pose_binding &) = delete;
  pose_binding &operator=(const pose_binding &) = delete;

  // Draw body `id` with `t`: each present() gives it the body's pose times `body_from_visual`
  // (row-major 4x4; null for geometry modelled about the body's origin). Binding a bound body
  // again replaces its target and offset. Throws cvc::physics_error for a body the world does not
  // hold.
  void bind(body_id id, std::shared_ptr<target> t, const double body_from_visual[16] = nullptr);
  void unbind(body_id id);
  bool bound(body_id id) const;

  // A swarm: many bodies drawn as one. Each present() calls `sink` once with the poses of these
  // bodies, in this order (a body not captured yet, or removed from the world, is left out). A
  // body may be in a group and bound to a target at once. Throws like bind().
  using pose_sink = std::function<void(const std::vector<pose_tracker::sample> &)>;
  using group_id = std::uint32_t;
  group_id bind_group(const std::vector<body_id> &ids, pose_sink sink);
  void unbind_group(group_id g);

  // The tracker behind the binding: snap() a teleported body here, or capture() after stepping
  // the world yourself instead of calling follow().
  pose_tracker &tracker();

  // Step the world by the steps due on `clock` (pose_tracker::follow). Use this instead of
  // world::follow, never both.
  std::uint64_t follow(const cvc::world_clock &clock);

  // Pose every bound target and call every group's sink, at alpha in [0, 1) between the last two
  // captured states. With `pose_targets` false the targets are left where they are (their frame
  // is gone) and only the groups get their poses. The clock overload takes the alpha that
  // clock.advance() returned and converts it (pose_tracker::alpha).
  void present(double alpha, bool pose_targets = true);
  void present(const cvc::world_clock &clock, double clock_alpha, bool pose_targets = true);

  // How many bodies are bound to targets, how many groups there are, and how many targets the last
  // present() posed.
  std::size_t node_count() const;
  std::size_t group_count() const;
  std::size_t last_posed() const;

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

// a x b, row-major 4x4.
void multiply_pose(const double a[16], const double b[16], double out[16]);

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_POSE_BINDING_H__
