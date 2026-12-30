/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The G1 getting up after a fall: a network trained in MuJoCo (cy-pca/mujoco-characters
// training/g1train/getup.py) that takes a fallen G1 (on its back, front or side, sitting,
// kneeling) to standing, on the walking policy's servos (g1_walk_policy::servo()). g1_walker runs
// it when its robot has fallen and its options name a get-up network (g1_walker_options::getup),
// and hands back to the walking controller, standing, once the robot is up.
//
// Like the walking policy it has no MuJoCo in it: it reads a walk_observation and gives joint
// targets.

#ifndef __CVC_PHYSICS_GETUP_POLICY_H__
#define __CVC_PHYSICS_GETUP_POLICY_H__

#include <array>
#include <cstdint>
#include <cvc/physics/walk_policy.h>
#include <vector>

namespace cvc {
namespace physics {

// The get-up network trained over flat ground of any friction from ice (0.1) to rubber (1.25),
// from falls of every kind, on the G1 at 35 kg (docs/MUJOCO.md, "Getting up"). An LSTM over 75
// inputs, then an ELU layer, driving 23 joints; its sizes are in the g1_network.
const g1_network &g1_network_getup();

// Each control period it observes (75 numbers) the pelvis's spin x 0.25, gravity in pelvis axes,
// its 23 joints' angles less the stand pose, their speeds x 0.05, and its own last action; its
// action (23) x 0.5 plus the stand pose is those joints' targets. The wrists hold the stand pose.
class g1_getup_policy {
public:
  static constexpr int inputs = 75;
  static constexpr int outputs = 23;
  static constexpr double action_scale = 0.5;
  // The joints it drives (indices in g1 order): the 12 leg joints, the waist's 3, and each arm's
  // shoulder pitch, roll and yaw and its elbow (left, then right).
  static const std::array<int, outputs> &joints();
  // Whether this build has the weights (CVC_WITH_MUJOCO).
  static bool available();

  // Throws cvc::unsupported_exception without the weights, cvc::physics_error for a network that
  // does not take 75 inputs to 23 outputs or lacks weights. The network is held by reference.
  explicit g1_getup_policy(const g1_network &network = g1_network_getup());
  // Restart for a robot whose joints are at Q: its memory cleared and its last action Q's (the
  // action that would hold the joints where they are), as each of its training's episodes began,
  // with the servos holding the robot where it lay.
  void reset(const g1_joints &q);
  // One control period: all 29 joints' targets (rad, g1 order) for the robot observed in `o`.
  g1_joints act(const walk_observation &o);
  const std::array<double, outputs> &last_action() const { return _last; }
  const g1_network &network() const { return *_net; }
  // A 64-bit FNV-1a digest of its memory (the LSTM's state and the last action) and its network's
  // name, continuing from `seed`.
  std::uint64_t digest(std::uint64_t seed = 14695981039346656037ull) const;

private:
  const g1_network *_net;
  std::vector<double> _h, _c;
  std::array<double, outputs> _last{};
};

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_GETUP_POLICY_H__
