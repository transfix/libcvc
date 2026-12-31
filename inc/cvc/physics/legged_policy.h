/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Legged locomotion controllers and the policy checkpoints they load (docs/LEGGED_POLICY.md).
//
// A legged controller turns a velocity command (vx, vy, wz: forward m/s, left m/s and yaw rate
// rad/s, in the robot's heading frame) and what the robot senses into its joints' commands, once
// a control period: servo targets (rad) for MuJoCo's position actuators, or torques (N m).
// cvc::physics::legged_robot (legged_robot.h) runs one on a mujoco_robot.
//
// Two kinds:
// - legged_policy_controller: a trained network, from a "cvc-legged-policy/1" file. The file
//   carries the network (a normaliser, linear layers and activations, and LSTM or GRU memory, as
//   rsl_rl's actor-critic exports it) and the conventions it was trained with: the observation's
//   terms and scales, the joints' order, the default pose, the action's scale and the servos.
//   tools/legged_policies/convert_policy.py writes one from a TorchScript policy.pt, an ONNX file
//   or an rsl_rl checkpoint, with numpy alone, so libcvc evaluates trained policies without torch
//   or onnxruntime.
// - go2_gait_controller (go2_gait.h): the Go2's stand-in, a PD stand and a trot, until trained
//   Go2 checkpoints come.
//
//   cvc::physics::legged_policy_file f = cvc::physics::read_legged_policy("go2_flat.json");
//   cvc::physics::legged_policy_controller c(f);
//   c.set_command(0.5, 0.0, 0.0);
//   every c.control_period(): robot.command(c.control(observation));
//
// Nothing here is MuJoCo's: it builds and runs without CVC_WITH_MUJOCO. State: a controller's
// memory (a policy's recurrent state and last action) is plain members, so a clone() is a
// snapshot, and two controllers share nothing.

#ifndef __CVC_PHYSICS_LEGGED_POLICY_H__
#define __CVC_PHYSICS_LEGGED_POLICY_H__

#include <cstdint>
#include <cvc/physics/mujoco_robot.h>
#include <cvc/physics/types.h>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
namespace physics {

// What a legged controller reads at the start of a control period.
struct legged_observation {
  vec3 base_position;                  // world, m
  quat base_rotation;                  // world from base (w, x, y, z)
  vec3 base_velocity;                  // world axes, m/s
  vec3 base_spin;                      // world axes, rad/s
  std::vector<double> q, dq;           // the controller's joints, in its order: rad, rad/s
  std::vector<std::uint8_t> feet_down; // per foot (the robot's foot order): touching the ground
  double time = 0.0;                   // s since the controller's reset, at this period's start
  // The ground's height under (x, y) (NaN off the terrain), for height scans. Empty: flat at 0.
  std::function<double(double, double)> ground;
};

// The base's state as policies read it, from an observation.
vec3 legged_base_velocity(const legged_observation &o); // base axes, m/s
vec3 legged_base_spin(const legged_observation &o);     // base axes, rad/s
vec3 legged_gravity(const legged_observation &o);       // gravity's unit direction, base axes
double legged_heading(const legged_observation &o);     // the base's x axis's yaw from +x (rad)
// The base's velocity in its heading frame: forward m/s, left m/s, and its yaw rate about the
// world's z (rad/s).
vec3 legged_heading_velocity(const legged_observation &o);

// How a controller's joints are servoed, per joint in its order. A NaN (or an empty vector)
// keeps the model's value.
struct legged_servo {
  actuator_mode mode = actuator_mode::position;        // what control() returns: targets or torques
  std::vector<double> kp, kd;                          // N m / rad, N m s / rad
  std::vector<double> pose;                            // the stand pose (rad): where it starts
  std::vector<double> armature, damping, frictionloss; // the joints, as the policy's model had them
  bool clamp_targets = false; // whether targets are held to the joints' ranges
};

class legged_controller {
public:
  virtual ~legged_controller() = default;
  // A copy with its state: a snapshot.
  virtual std::unique_ptr<legged_controller> clone() const = 0;
  // What it is ("go2-gait", or the policy file's name).
  virtual std::string name() const = 0;
  // The MJCF joints it drives, in its order, and how they are servoed.
  virtual const std::vector<std::string> &joints() const = 0;
  virtual const legged_servo &servo() const = 0;
  virtual double control_period() const = 0; // s
  // The commands it tracks (vx, vy, wz); set_command clips to them.
  virtual vec3 command_min() const = 0;
  virtual vec3 command_max() const = 0;
  // Back to the start: its memory, its command and its clock.
  virtual void reset() = 0;
  // The command to track (heading frame), clipped; returns what was kept.
  virtual vec3 set_command(double vx, double vy, double wz) = 0;
  virtual vec3 command() const = 0;
  // One control period: each joint's target (rad) or torque (N m), in its order.
  virtual std::vector<double> control(const legged_observation &o) = 0;
  // Standing still rather than stepping (a stand mode); false for a policy that always acts.
  virtual bool standing() const { return false; }
  // A 64-bit FNV-1a digest of its state, continuing from `seed`: equal for equal states.
  virtual std::uint64_t digest(std::uint64_t seed = 14695981039346656037ull) const = 0;
};

// --- the network ---------------------------------------------------------------------------

// One layer of a policy network, applied in order. Weights are float32, as trained; the
// evaluator computes in double.
struct policy_layer {
  enum class kind : std::uint8_t {
    linear, // y = W x + b; weight is out x in, row-major (torch's layout); bias may be empty
    elu,    // alpha
    relu,
    leaky_relu, // alpha: the negative slope
    selu,
    tanh,
    sigmoid,
    softplus, // alpha: beta (torch's default 1)
    identity,
    clip, // to [lo, hi]
    lstm, // memory: in -> hidden, `layers` stacked; torch's gate order i, f, g, o
    gru,  // memory: torch's gate order r, z, n
  };
  kind type = kind::identity;
  int in = 0, out = 0; // linear: sizes; lstm and gru: input size and hidden size
  int layers = 1;      // lstm and gru: stacked layers
  double alpha = 1.0;
  double lo = -std::numeric_limits<double>::infinity();
  double hi = std::numeric_limits<double>::infinity();
  std::vector<float> weight, bias;
  // lstm and gru, per stacked layer: weight_ih (G hidden x in), weight_hh (G hidden x hidden),
  // bias_ih and bias_hh (G hidden), G = 4 for an lstm and 3 for a gru. torch's names and layouts.
  std::vector<std::vector<float>> weight_ih, weight_hh, bias_ih, bias_hh;
};

struct policy_network {
  int inputs = 0, outputs = 0;
  // The observation normaliser, applied first when it is not empty: (x - mean) / denominator
  // (rsl_rl's EmpiricalNormalization: its running std plus its eps).
  std::vector<double> mean, denominator;
  std::vector<policy_layer> layers;
};

// Evaluates a policy_network, holding its memory (an lstm's hidden and cell states, a gru's
// hidden state), which reset() zeroes.
class policy_net {
public:
  // Throws cvc::physics_error for sizes that do not chain or weights of the wrong length.
  explicit policy_net(policy_network n = {});
  void reset();
  std::vector<double> forward(const std::vector<double> &x);
  const policy_network &network() const { return _n; }
  // How many recurrent layers it has, and their state (hidden, then cell, per layer and stack).
  bool recurrent() const;
  const std::vector<std::vector<double>> &memory() const { return _state; }
  std::uint64_t digest(std::uint64_t seed = 14695981039346656037ull) const;

private:
  policy_network _n;
  std::vector<std::vector<double>> _state; // per memory layer and stack: h (and c)
};

// --- the policy file --------------------------------------------------------------------------

// One term of a policy's observation, concatenated in order. After its scale (one number for all
// or one per element) and its clip (symmetric, after the scale), each element joins the vector.
//   base_lin_vel        3: the base's velocity, base axes (m/s)
//   base_ang_vel        3: its angular velocity, base axes (rad/s)
//   projected_gravity   3: gravity's unit direction, base axes
//   command             3: vx, vy, wz as the controller tracks them
//   joint_pos_rel       n: q - default pose, the policy's joint order
//   joint_pos           n: q
//   joint_vel           n: dq
//   last_action         n: the network's last output, after the action clip
//   gait_phase          2: sin and cos of 2 pi t / period (period, s), t since reset
//   height_scan  rows*cols: base z - ground - offset at a grid about the base, turned with its
//                       heading: x from -size_x/2 by resolution (fastest), then y from -size_y/2
//                       (IsaacLab's GridPatternCfg, ordering "xy")
//   base_height         1: base z - the ground under it
struct policy_obs_term {
  std::string name;
  std::vector<double> scale; // empty: 1
  double clip = std::numeric_limits<double>::infinity();
  double period = 0.0;                                 // gait_phase
  double size_x = 0.0, size_y = 0.0, resolution = 0.1; // height_scan
  double offset = 0.0;                                 // height_scan
  // How many elements it adds for n joints; 0 for an unknown name.
  int size(int joints) const;
};

struct legged_policy_spec {
  std::string name;                 // free text: what it is
  std::string robot;                // the model it was trained on ("go2")
  std::string source;               // where it came from: the converter writes the file's name
  std::vector<std::string> joints;  // MJCF joint names, in the policy's order
  std::vector<double> default_pose; // rad, per joint
  // The action: position, default_pose + scale * a; torque, scale * a. a is the network's output
  // clipped to +-action_clip.
  actuator_mode action = actuator_mode::position;
  std::vector<double> action_scale; // one for all, or one per joint
  double action_clip = std::numeric_limits<double>::infinity();
  std::vector<double> kp, kd; // one for all, or one per joint
  // The joints as its training model had them (empty: the robot model's): rotor inertia,
  // viscous damping and dry friction.
  std::vector<double> armature, damping, frictionloss;
  bool clamp_targets = false;
  double control_period = 0.02; // s
  double physics_step = 0.0;    // s: the step it was trained at (information; 0 not known)
  std::vector<policy_obs_term> observation;
  double observation_clip = std::numeric_limits<double>::infinity(); // after the terms, all
  vec3 command_min{-1.0, -1.0, -1.0}, command_max{1.0, 1.0, 1.0};
  // The observation's length: its terms' sizes summed.
  int observation_size() const;
};

// A policy checkpoint as libcvc reads it: "cvc-legged-policy/1" JSON (docs/LEGGED_POLICY.md).
struct legged_policy_file {
  legged_policy_spec spec;
  policy_network network;
};

// Parse and check one (throws cvc::physics_error naming what is wrong: an unknown format or
// term, sizes that disagree, a joint count that does not match).
legged_policy_file parse_legged_policy(const std::string &json);
legged_policy_file read_legged_policy(const std::string &path);
// Back to JSON (the weights as base64 float32, little-endian): parse_legged_policy reads it back
// to the same numbers.
std::string legged_policy_json(const legged_policy_file &f);

// A trained policy as a legged_controller.
class legged_policy_controller final : public legged_controller {
public:
  explicit legged_policy_controller(legged_policy_file f);

  std::unique_ptr<legged_controller> clone() const override;
  std::string name() const override;
  const std::vector<std::string> &joints() const override { return _f.spec.joints; }
  const legged_servo &servo() const override { return _servo; }
  double control_period() const override { return _f.spec.control_period; }
  vec3 command_min() const override { return _f.spec.command_min; }
  vec3 command_max() const override { return _f.spec.command_max; }
  void reset() override;
  vec3 set_command(double vx, double vy, double wz) override;
  vec3 command() const override { return _command; }
  std::vector<double> control(const legged_observation &o) override;
  std::uint64_t digest(std::uint64_t seed = 14695981039346656037ull) const override;

  // The observation vector the network gets for `o` now (what control() builds).
  std::vector<double> observe(const legged_observation &o) const;
  const std::vector<double> &last_action() const { return _last; }
  const legged_policy_file &file() const { return _f; }
  const policy_net &net() const { return _net; }

private:
  legged_policy_file _f;
  legged_servo _servo;
  policy_net _net;
  vec3 _command;
  std::vector<double> _last;
};

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_LEGGED_POLICY_H__
