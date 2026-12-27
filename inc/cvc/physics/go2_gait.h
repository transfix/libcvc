/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::go2_gait_controller: the Unitree Go2's stand-in controller for the C-PHAST lab
// (docs/MUJOCO.md, "The Go2 lab"), until trained Go2 checkpoints replace it through
// legged_policy_controller (legged_policy.h). Nothing in it is learned:
//
// - A PD stand. Every leg holds its foot under its hip at the stand height, the servo target
//   shifted by the leg's share of the body's weight (J^T f / kp), so the servos hold the body up
//   instead of sagging under it.
// - A trot. Diagonal pairs (FL and RR, then FR and RL) swing in turn, period 0.36 s. A stance
//   foot slides back under the hip at the commanded velocity (vx, vy, and wz about the base); a
//   swing foot lands where Raibert's rule puts it, ahead by half the stance's travel plus kv
//   times the velocity's error, so a push is caught by stepping into it. An integral term on the
//   low-passed velocity error trims the tracking.
// - The stand mode. With nothing asked and the body calm, it stops stepping once a pair lands
//   with every foot back near its stand place, and holds the stand. A push that moves the base
//   faster than wake_speed (or turns it faster than wake_spin) wakes the trot to catch it.
//
// The legs' kinematics are the Menagerie's go2.xml (hip offsets, the thigh's 0.0955 m, the
// thigh and calf links' 0.213 m, the foot sphere's 0.022 m) in closed form (go2_leg_fk and
// go2_leg_ik). It drives the 12 joints in the Menagerie's order: FL, FR, RL, RR, each hip
// (abduction), thigh and calf.
//
// Pure arithmetic: it builds and runs without MuJoCo, and its state is plain members.

#ifndef __CVC_PHYSICS_GO2_GAIT_H__
#define __CVC_PHYSICS_GO2_GAIT_H__

#include <array>
#include <cvc/physics/legged_policy.h>

namespace cvc {
namespace physics {

constexpr int go2_leg_count = 4;
constexpr int go2_joint_count = 12;
// Joint i's MJCF name ("FL_hip_joint", "FL_thigh_joint", "FL_calf_joint", "FR_hip_joint", ...);
// its actuator is named without "_joint". Null out of range.
const char *go2_joint_name(int i);
// Foot f's geom ("FL", "FR", "RL", "RR"); null out of range.
const char *go2_foot_name(int f);
// Leg l's hip joint (its abduction axis) in the base frame (m).
vec3 go2_hip(int leg);
// Leg l's foot centre in the base frame for its joint angles q (hip, thigh, calf; rad): the
// forward kinematics of go2.xml's chain to the foot sphere's centre.
vec3 go2_leg_fk(int leg, const std::array<double, 3> &q);
// The joint angles that put leg l's foot centre at p (base frame), with the knee bent backward as
// the Go2's is; a point out of reach gives the nearest the leg reaches.
std::array<double, 3> go2_leg_ik(int leg, const vec3 &p);
// d foot / d q (base frame, column k for joint k).
std::array<vec3, 3> go2_leg_jacobian(int leg, const std::array<double, 3> &q);

struct go2_gait_options {
  double control_period = 0.02; // s, 50 Hz like the policies it stands in for
  double height = 0.27;         // m: the base's origin (the hips) over the soles at the stand
  double period = 0.36;         // s: one trot cycle, each pair swinging half of it
  double swing_height = 0.07;   // m: how high a swinging foot lifts
  double kv = 0.17;             // s: Raibert's gain on the velocity error, about sqrt(h / g)
  double reach = 0.15;          // m: how far from its stand place a foot may land
  double kp = 100.0, kd = 3.0;  // the servos, every joint
  // The joints' own viscous damping, N m s/rad. Unitree's Go2 URDF gives none, and its hips and
  // thighs turn at up to 30.1 rad/s, which the Menagerie's 2 N m s/rad would hold near 12; NaN
  // keeps the model's. The armature and dry friction stay the Menagerie's.
  double joint_damping = 0.0;
  // The legs carry the body's weight in feed-forward (J^T f / kp on the targets), shared among
  // the feet down; `mass` is the robot's (the Menagerie Go2's by default).
  bool feed_forward = true;
  double mass = 15.206; // kg
  double gravity = 9.80665;
  // The commands it tracks, and how fast the tracked command follows the one asked (per s).
  vec3 command_min{-0.4, -0.3, -1.2}, command_max{0.5, 0.3, 1.2};
  vec3 accel{1.0, 1.0, 2.0};
  // The integral term on the velocity error (low-passed over tau, clipped), added to the stance
  // feet's sweep.
  vec3 ki{1.5, 1.5, 1.5};
  vec3 bias_clamp{0.5, 0.3, 0.8};
  double tau = 0.3;        // s
  double error_clip = 0.3; // m/s (rad/s)
  // The stand mode. Off, it trots whenever asked to move, and stands only when it never was.
  bool stepping = true;        // a push past the wake thresholds wakes the trot to catch it
  double wake_speed = 0.4;     // m/s: the base pushed faster than this...
  double wake_spin = 1.0;      // rad/s: ...or turned faster wakes it
  double calm_speed = 0.15;    // m/s: within this of the command (low-passed)...
  double calm_spin = 0.3;      // rad/s: ...and this, the body is calm
  double stop_after = 0.3;     // s calm with nothing asked before it stops at a pair's landing
  double settle_radius = 0.04; // m: every foot this near its stand place to stop
};

class go2_gait_controller final : public legged_controller {
public:
  // Throws cvc::physics_error for options that are not finite or out of range.
  explicit go2_gait_controller(const go2_gait_options &o = {});

  std::unique_ptr<legged_controller> clone() const override;
  std::string name() const override { return "go2-gait"; }
  const std::vector<std::string> &joints() const override { return _joints; }
  const legged_servo &servo() const override { return _servo; }
  double control_period() const override { return _o.control_period; }
  vec3 command_min() const override { return _o.command_min; }
  vec3 command_max() const override { return _o.command_max; }
  void reset() override;
  vec3 set_command(double vx, double vy, double wz) override;
  vec3 command() const override { return _target; }
  std::vector<double> control(const legged_observation &o) override;
  bool standing() const override { return !_walking; }
  std::uint64_t digest(std::uint64_t seed = 14695981039346656037ull) const override;

  const go2_gait_options &options() const { return _o; }
  // The trot's phase (0 to 1; FL and RR swing in the first half), and the command the ramp has
  // reached, the integral term's bias, and the low-passed velocity (vx, vy, wz).
  double phase() const { return _phase; }
  vec3 ramp() const { return _ramp; }
  vec3 bias() const { return _bias; }
  vec3 filtered_velocity() const { return _vf; }
  // Each foot's target (base frame, its centre) after the last control().
  const std::array<vec3, go2_leg_count> &feet() const { return _foot; }
  // Each foot's stand place (base frame).
  const std::array<vec3, go2_leg_count> &stand_feet() const { return _nominal; }

private:
  go2_gait_options _o;
  std::vector<std::string> _joints;
  legged_servo _servo;
  std::array<vec3, go2_leg_count> _nominal{}, _foot{}, _lift{};
  std::array<bool, go2_leg_count> _swinging{};
  vec3 _target, _ramp, _bias, _vf;
  double _phase = 0.0, _quiet = 0.0;
  bool _walking = false;
  double stance_weight(int leg) const;
};

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_GO2_GAIT_H__
