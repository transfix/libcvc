/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::g1_walk_policy and g1_walk_controller (walk_policy.h): mujoco-characters'
// mjchar.locomotion (0.2.0) RlGymG1, Corrector and Walker.control, in the same order of operations,
// in double precision over the float32 weights, as mjchar's numpy runs them.

#include "g1_arms_weights.h"
#include "g1_rlgym_weights.h"
#include "g1_rough_weights.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cvc/core/exception.h>
#include <cvc/physics/walk_policy.h>

namespace cvc {
namespace physics {

namespace {

constexpr const char *kJointNames[g1_joint_count] = {
    "left_hip_pitch_joint",      "left_hip_roll_joint",        "left_hip_yaw_joint",
    "left_knee_joint",           "left_ankle_pitch_joint",     "left_ankle_roll_joint",
    "right_hip_pitch_joint",     "right_hip_roll_joint",       "right_hip_yaw_joint",
    "right_knee_joint",          "right_ankle_pitch_joint",    "right_ankle_roll_joint",
    "waist_yaw_joint",           "waist_roll_joint",           "waist_pitch_joint",
    "left_shoulder_pitch_joint", "left_shoulder_roll_joint",   "left_shoulder_yaw_joint",
    "left_elbow_joint",          "left_wrist_roll_joint",      "left_wrist_pitch_joint",
    "left_wrist_yaw_joint",      "right_shoulder_pitch_joint", "right_shoulder_roll_joint",
    "right_shoulder_yaw_joint",  "right_elbow_joint",          "right_wrist_roll_joint",
    "right_wrist_pitch_joint",   "right_wrist_yaw_joint"};

// The joints' ranges (rad), from mujoco_menagerie's unitree_g1/g1.xml, which carries this notice:
//
//   Copyright (c) 2016-2023 HangZhou YuShu TECHNOLOGY CO.,LTD. ("Unitree Robotics")
//   All rights reserved.
//
//   Redistribution and use in source and binary forms, with or without
//   modification, are permitted provided that the following conditions are met:
//
//   * Redistributions of source code must retain the above copyright notice, this
//     list of conditions and the following disclaimer.
//
//   * Redistributions in binary form must reproduce the above copyright notice,
//     this list of conditions and the following disclaimer in the documentation
//     and/or other materials provided with the distribution.
//
//   * Neither the name of the copyright holder nor the names of its
//     contributors may be used to endorse or promote products derived from
//     this software without specific prior written permission.
//
//   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
//   AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
//   IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
//   DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
//   FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
//   DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
//   SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
//   CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
//   OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
//   OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
constexpr joint_range kJointRanges[g1_joint_count] = {
    {-2.5307, 2.8798},   {-0.5236, 2.9671},   {-2.7576, 2.7576},   {-0.087267, 2.8798},
    {-0.87267, 0.5236},  {-0.2618, 0.2618},   {-2.5307, 2.8798},   {-2.9671, 0.5236},
    {-2.7576, 2.7576},   {-0.087267, 2.8798}, {-0.87267, 0.5236},  {-0.2618, 0.2618},
    {-2.618, 2.618},     {-0.52, 0.52},       {-0.52, 0.52},       {-3.0892, 2.6704},
    {-1.5882, 2.2515},   {-2.618, 2.618},     {-1.0472, 2.0944},   {-1.97222, 1.97222},
    {-1.61443, 1.61443}, {-1.61443, 1.61443}, {-3.0892, 2.6704},   {-2.2515, 1.5882},
    {-2.618, 2.618},     {-1.0472, 2.0944},   {-1.97222, 1.97222}, {-1.61443, 1.61443},
    {-1.61443, 1.61443}};

// Its kinematic tree, from the same g1.xml (under the notice above): each body's parent, its
// position and rotation in the parent's frame (w, x, y, z, normalized where it is used, as MuJoCo
// normalizes them), and the axis its hinge turns about (0 x, 1 y, 2 z).
struct g1_body_def {
  const char *name;
  int parent;
  double pos[3];
  double quat[4];
  int axis;
};
constexpr g1_body_def kBodies[g1_body_count] = {
    {"pelvis", -1, {0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0}, -1},
    {"left_hip_pitch_link", 0, {0.0, 0.064452, -0.1027}, {1.0, 0.0, 0.0, 0.0}, 1},
    {"left_hip_roll_link", 1, {0.0, 0.052, -0.030465}, {0.996179, 0.0, -0.0873386, 0.0}, 0},
    {"left_hip_yaw_link", 2, {0.025001, 0.0, -0.12412}, {1.0, 0.0, 0.0, 0.0}, 2},
    {"left_knee_link", 3, {-0.078273, 0.0021489, -0.17734}, {0.996179, 0.0, 0.0873386, 0.0}, 1},
    {"left_ankle_pitch_link", 4, {0.0, -9.4445e-05, -0.30001}, {1.0, 0.0, 0.0, 0.0}, 1},
    {"left_ankle_roll_link", 5, {0.0, 0.0, -0.017558}, {1.0, 0.0, 0.0, 0.0}, 0},
    {"right_hip_pitch_link", 0, {0.0, -0.064452, -0.1027}, {1.0, 0.0, 0.0, 0.0}, 1},
    {"right_hip_roll_link", 7, {0.0, -0.052, -0.030465}, {0.996179, 0.0, -0.0873386, 0.0}, 0},
    {"right_hip_yaw_link", 8, {0.025001, 0.0, -0.12412}, {1.0, 0.0, 0.0, 0.0}, 2},
    {"right_knee_link", 9, {-0.078273, -0.0021489, -0.17734}, {0.996179, 0.0, 0.0873386, 0.0}, 1},
    {"right_ankle_pitch_link", 10, {0.0, 9.4445e-05, -0.30001}, {1.0, 0.0, 0.0, 0.0}, 1},
    {"right_ankle_roll_link", 11, {0.0, 0.0, -0.017558}, {1.0, 0.0, 0.0, 0.0}, 0},
    {"waist_yaw_link", 0, {0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0}, 2},
    {"waist_roll_link", 13, {-0.0039635, 0.0, 0.044}, {1.0, 0.0, 0.0, 0.0}, 0},
    {"torso_link", 14, {0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0}, 1},
    {"left_shoulder_pitch_link",
     15,
     {0.0039563, 0.10022, 0.24778},
     {0.990264, 0.139201, 1.38722e-05, -9.86868e-05},
     1},
    {"left_shoulder_roll_link", 16, {0.0, 0.038, -0.013831}, {0.990268, -0.139172, 0.0, 0.0}, 0},
    {"left_shoulder_yaw_link", 17, {0.0, 0.00624, -0.1032}, {1.0, 0.0, 0.0, 0.0}, 2},
    {"left_elbow_link", 18, {0.015783, 0.0, -0.080518}, {1.0, 0.0, 0.0, 0.0}, 1},
    {"left_wrist_roll_link", 19, {0.1, 0.00188791, -0.01}, {1.0, 0.0, 0.0, 0.0}, 0},
    {"left_wrist_pitch_link", 20, {0.038, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0}, 1},
    {"left_wrist_yaw_link", 21, {0.046, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0}, 2},
    {"right_shoulder_pitch_link",
     15,
     {0.0039563, -0.10021, 0.24778},
     {0.990264, -0.139201, 1.38722e-05, 9.86868e-05},
     1},
    {"right_shoulder_roll_link", 23, {0.0, -0.038, -0.013831}, {0.990268, 0.139172, 0.0, 0.0}, 0},
    {"right_shoulder_yaw_link", 24, {0.0, -0.00624, -0.1032}, {1.0, 0.0, 0.0, 0.0}, 2},
    {"right_elbow_link", 25, {0.015783, 0.0, -0.080518}, {1.0, 0.0, 0.0, 0.0}, 1},
    {"right_wrist_roll_link", 26, {0.1, -0.00188791, -0.01}, {1.0, 0.0, 0.0, 0.0}, 0},
    {"right_wrist_pitch_link", 27, {0.038, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0}, 1},
    {"right_wrist_yaw_link", 28, {0.046, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0}, 2}};

quat qmul(const quat &a, const quat &b) {
  return {
      a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
      a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}

vec3 qrotate(const quat &q, const vec3 &v) {
  // v + 2 w (u x v) + 2 u x (u x v), u the vector part.
  const vec3 u{q.x, q.y, q.z};
  const vec3 t{2.0 * (u.y * v.z - u.z * v.y), 2.0 * (u.z * v.x - u.x * v.z),
               2.0 * (u.x * v.y - u.y * v.x)};
  return {v.x + q.w * t.x + (u.y * t.z - u.z * t.y), v.y + q.w * t.y + (u.z * t.x - u.x * t.z),
          v.z + q.w * t.z + (u.x * t.y - u.y * t.x)};
}

quat qnormal(const quat &q) {
  const double n = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
  return n > 0.0 ? quat{q.w / n, q.x / n, q.y / n, q.z / n} : quat{};
}

// unitree_rl_gym's G1: the legs' stand pose and gains, per leg.
constexpr double kLegPose[6] = {-0.1, 0.0, 0.0, 0.3, -0.2, 0.0};
constexpr double kLegKp[6] = {100.0, 100.0, 100.0, 150.0, 40.0, 40.0};
constexpr double kLegKd[6] = {2.0, 2.0, 2.0, 4.0, 2.0, 2.0};

constexpr walk_servo make_servo() {
  walk_servo s;
  for (int i = 0; i < g1_joint_count; ++i) {
    if (i < g1_leg_joint_count) {
      s.kp[i] = kLegKp[i % 6];
      s.kd[i] = kLegKd[i % 6];
      s.pose[i] = kLegPose[i % 6];
    } else if (i < 15) { // the waist: rigid in the policy's model
      s.kp[i] = 200.0;
      s.kd[i] = 5.0;
    } else { // the arms
      s.kp[i] = 40.0;
      s.kd[i] = 2.0;
    }
  }
  s.armature = 0.01;
  s.frictionloss = 0.0;
  s.clamp_targets = false;
  return s;
}

// constexpr, so read-only data rather than a dynamically initialised (writable) object.
constexpr walk_servo kServo = make_servo();

double clip(double x, double lo, double hi) { return std::min(std::max(x, lo), hi); }

#ifdef CVC_WITH_MUJOCO
constexpr double kPi = 3.14159265358979323846;
double sigmoid(double x) { return 1.0 / (1.0 + std::exp(-x)); }
double elu(double x) { return x > 0.0 ? x : std::expm1(std::min(x, 0.0)); }
#endif

// 64-bit FNV-1a over an object's bytes.
template <class T> std::uint64_t fnv(std::uint64_t h, const T &x) {
  const unsigned char *p = reinterpret_cast<const unsigned char *>(&x);
  for (std::size_t i = 0; i < sizeof(T); ++i) {
    h ^= p[i];
    h *= 1099511628211ull;
  }
  return h;
}

void require_weights() {
  if (!g1_walk_policy::available())
    throw cvc::unsupported_exception("cvc::physics::g1_walk_policy: this libcvc was built without "
                                     "the G1 walking policy's weights (CVC_WITH_MUJOCO)");
}

#ifdef CVC_WITH_MUJOCO
#define CVC_G1_NETWORK(prefix)                                                                     \
  detail::prefix##_lstm_wi, detail::prefix##_lstm_wh, detail::prefix##_lstm_b,                     \
      detail::prefix##_mlp0_w, detail::prefix##_mlp0_b, detail::prefix##_mlp1_w,                   \
      detail::prefix##_mlp1_b
#else
#define CVC_G1_NETWORK(prefix) nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr
#endif

const g1_network kRlgym{"g1-rlgym",
                        "unitreerobotics/unitree_rl_gym deploy/pre_train/g1/motion.pt @ 276801e4",
                        47,
                        64,
                        32,
                        12,
                        CVC_G1_NETWORK(g1_rlgym)};
const g1_network kRough{"g1-rough",
                        detail::g1_rough_source,
                        detail::g1_rough_inputs,
                        detail::g1_rough_units,
                        detail::g1_rough_hidden,
                        detail::g1_rough_outputs,
                        CVC_G1_NETWORK(g1_rough)};
const g1_network kArms{"g1-arms",
                       detail::g1_arms_source,
                       detail::g1_arms_inputs,
                       detail::g1_arms_units,
                       detail::g1_arms_hidden,
                       detail::g1_arms_outputs,
                       CVC_G1_NETWORK(g1_arms)};
#undef CVC_G1_NETWORK

constexpr std::array<int, g1_walk_policy::arm_count> kArmJoints = {15, 16, 18, 22, 23, 25};
constexpr std::array<double, g1_walk_policy::arm_count> kArmPose = {0.0, 0.1,  1.15,
                                                                    0.0, -0.1, 1.15};

} // namespace

const char *g1_joint_name(int i) { return i >= 0 && i < g1_joint_count ? kJointNames[i] : nullptr; }

joint_range g1_joint_range(int i) {
  return i >= 0 && i < g1_joint_count ? kJointRanges[i] : joint_range{};
}

int g1_body_parent(int b) { return b >= 0 && b < g1_body_count ? kBodies[b].parent : -1; }
const char *g1_body_name(int b) { return b >= 0 && b < g1_body_count ? kBodies[b].name : nullptr; }

std::array<g1_body_pose, g1_body_count>
g1_body_poses(const vec3 &pelvis, const quat &pelvis_rotation, const g1_joints &q) {
  std::array<g1_body_pose, g1_body_count> out;
  out[0] = {pelvis, qnormal(pelvis_rotation)};
  for (int b = 1; b < g1_body_count; ++b) {
    const g1_body_def &d = kBodies[b];
    const g1_body_pose &p = out[static_cast<std::size_t>(d.parent)];
    const quat local = qnormal(quat{d.quat[0], d.quat[1], d.quat[2], d.quat[3]});
    const double h = 0.5 * q[static_cast<std::size_t>(b - 1)];
    quat hinge{std::cos(h), 0.0, 0.0, 0.0};
    (d.axis == 0 ? hinge.x : d.axis == 1 ? hinge.y : hinge.z) = std::sin(h);
    out[static_cast<std::size_t>(b)] = {p.position +
                                            qrotate(p.rotation, {d.pos[0], d.pos[1], d.pos[2]}),
                                        qmul(qmul(p.rotation, local), hinge)};
  }
  return out;
}

double walk_heading(const walk_observation &o) {
  const auto &R = o.pelvis_rotation;
  return std::atan2(R[3], R[0]);
}

vec3 walk_velocity(const walk_observation &o) {
  const auto &R = o.pelvis_rotation;
  const double h = walk_heading(o);
  const double c = std::cos(h), s = std::sin(h);
  const vec3 &v = o.pelvis_velocity, &w = o.pelvis_spin;
  return {c * v.x + s * v.y, -s * v.x + c * v.y, R[6] * w.x + R[7] * w.y + R[8] * w.z};
}

vec3 walk_gravity(const walk_observation &o) {
  const auto &R = o.pelvis_rotation;
  return {-R[6], -R[7], -R[8]};
}

std::array<double, 9> walk_rotation(const quat &q) {
  const double w = q.w, x = q.x, y = q.y, z = q.z;
  return {1.0 - 2.0 * (y * y + z * z), 2.0 * (x * y - w * z),       2.0 * (x * z + w * y),
          2.0 * (x * y + w * z),       1.0 - 2.0 * (x * x + z * z), 2.0 * (y * z - w * x),
          2.0 * (x * z - w * y),       2.0 * (y * z + w * x),       1.0 - 2.0 * (x * x + y * y)};
}

// --- g1_walk_policy ------------------------------------------------------------------------------

bool g1_walk_policy::available() {
#ifdef CVC_WITH_MUJOCO
  return true;
#else
  return false;
#endif
}

const walk_servo &g1_walk_policy::servo() { return kServo; }
vec3 g1_walk_policy::command_min() { return {-0.8, -0.5, -1.0}; }
vec3 g1_walk_policy::command_max() { return {1.0, 0.5, 1.0}; }

const g1_network &g1_network_rlgym() { return kRlgym; }
const g1_network &g1_network_rough() { return kRough; }
const g1_network &g1_network_arms() { return kArms; }
const g1_network *g1_network_named(const char *name) {
  if (name == nullptr)
    return nullptr;
  for (const g1_network *n : {&kRlgym, &kRough, &kArms})
    if (std::strcmp(n->name, name) == 0)
      return n;
  return nullptr;
}

const std::array<int, g1_walk_policy::arm_count> &g1_walk_policy::arm_joints() {
  return kArmJoints;
}
const std::array<double, g1_walk_policy::arm_count> &g1_walk_policy::arm_pose() { return kArmPose; }

g1_walk_policy::g1_walk_policy(const g1_network &network) : _net(&network) {
  require_weights();
  const bool legs = network.inputs == inputs && network.outputs == g1_leg_joint_count;
  const bool arms =
      network.inputs == inputs + 3 * arm_count && network.outputs == g1_leg_joint_count + arm_count;
  if (!(legs || arms) || network.units != units || network.hidden != hidden || !network.lstm_wi ||
      !network.lstm_wh || !network.lstm_b || !network.mlp0_w || !network.mlp0_b ||
      !network.mlp1_w || !network.mlp1_b)
    throw cvc::physics_error("g1_walk_policy: a network must have 47 inputs, 64 units, 32 hidden "
                             "and 12 outputs (65 inputs and 18 outputs with the arms), and all "
                             "its weights");
  _arm_targets = kArmPose;
}

void g1_walk_policy::reset() {
  _h.fill(0.0);
  _c.fill(0.0);
  _last.fill(0.0);
  _last_arms.fill(0.0);
  _arm_targets = kArmPose;
}

g1_legs g1_walk_policy::act(const walk_observation &o, const vec3 &cmd, double t) {
  g1_legs out{};
#ifdef CVC_WITH_MUJOCO
  const g1_network &n = *_net;
  const double ph = 2.0 * kPi * (std::fmod(t, gait_period) / gait_period);
  const vec3 g = walk_gravity(o);
  const int n_in = n.inputs, n_out = n.outputs;
  std::array<double, inputs + 3 * arm_count> x;
  x[0] = o.pelvis_spin.x * 0.25;
  x[1] = o.pelvis_spin.y * 0.25;
  x[2] = o.pelvis_spin.z * 0.25;
  x[3] = g.x;
  x[4] = g.y;
  x[5] = g.z;
  x[6] = cmd.x * 2.0;
  x[7] = cmd.y * 2.0;
  x[8] = cmd.z * 0.25;
  for (int j = 0; j < g1_leg_joint_count; ++j) {
    x[9 + j] = o.q[j] - kServo.pose[j];
    x[21 + j] = o.dq[j] * 0.05;
    x[33 + j] = _last[j];
  }
  x[45] = std::sin(ph);
  x[46] = std::cos(ph);
  if (n_out > g1_leg_joint_count)
    for (int k = 0; k < arm_count; ++k) {
      const int j = kArmJoints[static_cast<std::size_t>(k)];
      x[47 + k] = o.q[j] - kArmPose[static_cast<std::size_t>(k)];
      x[47 + arm_count + k] = o.dq[j] * 0.05;
      x[47 + 2 * arm_count + k] = _last_arms[static_cast<std::size_t>(k)];
    }

  // The LSTM: gates = x Wi + h Wh + b, in the order i, f, g, o.
  constexpr int G = 4 * units;
  std::array<double, G> a{}, b{};
  for (int i = 0; i < n_in; ++i) {
    const float *w = n.lstm_wi + i * G;
    for (int k = 0; k < G; ++k)
      a[k] += x[i] * static_cast<double>(w[k]);
  }
  for (int i = 0; i < units; ++i) {
    const float *w = n.lstm_wh + i * G;
    for (int k = 0; k < G; ++k)
      b[k] += _h[i] * static_cast<double>(w[k]);
  }
  for (int k = 0; k < G; ++k)
    a[k] = a[k] + b[k] + static_cast<double>(n.lstm_b[k]);
  for (int u = 0; u < units; ++u) {
    const double ig = a[u], fg = a[units + u], gg = a[2 * units + u], og = a[3 * units + u];
    _c[u] = sigmoid(fg) * _c[u] + sigmoid(ig) * std::tanh(gg);
    _h[u] = sigmoid(og) * std::tanh(_c[u]);
  }

  // Linear(64, 32), ELU, Linear(32, 12).
  std::array<double, hidden> y{};
  for (int i = 0; i < units; ++i) {
    const float *w = n.mlp0_w + i * hidden;
    for (int k = 0; k < hidden; ++k)
      y[k] += _h[i] * static_cast<double>(w[k]);
  }
  for (int k = 0; k < hidden; ++k)
    y[k] = elu(y[k] + static_cast<double>(n.mlp0_b[k]));
  std::array<double, g1_leg_joint_count + arm_count> z{};
  for (int i = 0; i < hidden; ++i) {
    const float *w = n.mlp1_w + i * n_out;
    for (int k = 0; k < n_out; ++k)
      z[k] += y[i] * static_cast<double>(w[k]);
  }
  for (int k = 0; k < g1_leg_joint_count; ++k) {
    _last[k] = z[k] + static_cast<double>(n.mlp1_b[k]);
    out[k] = _last[k] * action_scale + kServo.pose[k];
  }
  for (int k = g1_leg_joint_count; k < n_out; ++k) {
    const std::size_t a = static_cast<std::size_t>(k - g1_leg_joint_count);
    _last_arms[a] = z[k] + static_cast<double>(n.mlp1_b[k]);
    _arm_targets[a] = _last_arms[a] * action_scale + kArmPose[a];
  }
#else
  (void)o;
  (void)cmd;
  (void)t;
#endif
  return out;
}

std::uint64_t g1_walk_policy::digest(std::uint64_t h) const {
  // The default network's digests are as they were before there was a choice of networks.
  if (_net != &kRlgym)
    for (const char *c = _net->name; *c; ++c)
      h = fnv(h, *c);
  h = fnv(h, _h);
  h = fnv(h, _c);
  if (swings_arms())
    h = fnv(h, _last_arms);
  return fnv(h, _last);
}

// --- g1_walk_controller --------------------------------------------------------------------------

g1_walk_controller::g1_walk_controller(const walk_limits &limits, const walk_correction &correction,
                                       const walk_stand &stand, const g1_network &network)
    : _policy(network), _limits(limits), _correction(correction), _stand(stand) {
  if (!std::isfinite(limits.accel.x) || !std::isfinite(limits.accel.y) ||
      !std::isfinite(limits.accel.z) || limits.accel.x < 0.0 || limits.accel.y < 0.0 ||
      limits.accel.z < 0.0)
    throw cvc::physics_error("g1_walk_controller: the command's rates must be finite and >= 0");
  if (correction.enabled && !(correction.tau > 0.0 && std::isfinite(correction.tau)))
    throw cvc::physics_error("g1_walk_controller: the correction's tau must be finite and > 0");
  for (const double v : {stand.after, stand.ease, stand.settle, stand.command, stand.turn,
                         stand.speed, stand.calm_speed, stand.calm_spin, stand.wake_command,
                         stand.wake_turn, stand.wake_speed, stand.wake_spin})
    if (!(v >= 0.0 && std::isfinite(v)))
      throw cvc::physics_error("g1_walk_controller: the stand mode's times and thresholds must be "
                               "finite and >= 0");
  for (int j = 0; j < 6; ++j)
    if (!(stand.kp[j] >= 0.0 && std::isfinite(stand.kp[j]) && stand.kd[j] >= 0.0 &&
          std::isfinite(stand.kd[j])))
      throw cvc::physics_error(
          "g1_walk_controller: the stand mode's gains must be finite and >= 0");
  reset();
}

void g1_walk_controller::reset() {
  _policy.reset();
  _target = _command = _fed = _bias = _filtered = vec3{};
  _have_filtered = false;
  _periods = 0;
  _gait = 0;
  // A robot starts still at the stand pose: standing, settled, when the stand mode is on.
  _standing = _stand.enabled;
  _quiet = 0.0;
  _stood = _standing ? _stand.ease + _stand.settle : 0.0;
  // The policy's last leg targets: the stand pose until it runs.
  std::copy(kServo.pose.begin(), kServo.pose.begin() + g1_leg_joint_count, _legs.begin());
  _hold = _legs;
  _lead = {};
  _last_v = _last_w = vec3{};
}

void g1_walk_controller::reset_standing(const walk_observation &o, const g1_legs &legs) {
  reset();
  if (!_stand.enabled)
    return;
  _stood = 0.0;
  _legs = legs;
  take_stance(o);
}

void g1_walk_controller::take_stance(const walk_observation &o) {
  // The stance it stopped in: the legs' angles now (not the policy's targets, nor the torques they
  // pushed with: mid-step those carry the step on, and the body with it), each foot turned flat on
  // the ground by its ankle (a foot caught on its edge rocks the body).
  for (int j = 0; j < g1_leg_joint_count; ++j) {
    _hold[j] = o.q[j];
    _lead[j] = _legs[j] - o.q[j];
  }
  const auto poses = g1_body_poses(vec3{}, quat{}, o.q); // the bodies in the pelvis's axes
  const vec3 up{o.pelvis_rotation[6], o.pelvis_rotation[7], o.pelvis_rotation[8]};
  for (int f = 0; f < 2; ++f) {
    const quat &r = poses[static_cast<std::size_t>(6 + 6 * f)].rotation; // ankle-roll link
    const vec3 u = qrotate(quat{r.w, -r.x, -r.y, -r.z}, up); // the world's up in the foot's axes
    _hold[6 * f + 4] += std::atan2(u.x, u.z);                // pitch, about the foot's y
    _hold[6 * f + 5] -= std::atan2(u.y, u.z);                // roll, about its x
  }
}

double g1_walk_controller::stand_blend() const {
  if (!_standing)
    return 0.0;
  const double u = _stand.ease > 0.0 ? std::min(_stood, _stand.ease) / _stand.ease : 1.0;
  return u * u * (3.0 - 2.0 * u); // smoothstep: no jolt at either end
}

vec3 g1_walk_controller::set_command(double vx, double vy, double wz) {
  if (!std::isfinite(vx) || !std::isfinite(vy) || !std::isfinite(wz))
    throw cvc::physics_error("g1_walk_controller: the command must be finite");
  const vec3 lo = g1_walk_policy::command_min(), hi = g1_walk_policy::command_max();
  _target = {clip(vx, lo.x, hi.x), clip(vy, lo.y, hi.y), clip(wz, lo.z, hi.z)};
  return _target;
}

std::uint64_t g1_walk_controller::digest(std::uint64_t h) const {
  h = _policy.digest(h);
  for (const vec3 *v : {&_target, &_command, &_fed, &_bias, &_filtered}) {
    h = fnv(h, v->x);
    h = fnv(h, v->y);
    h = fnv(h, v->z);
  }
  h = fnv(h, static_cast<std::uint8_t>(_have_filtered));
  h = fnv(h, _periods);
  h = fnv(h, _gait);
  h = fnv(h, static_cast<std::uint8_t>(_standing));
  h = fnv(h, _quiet);
  h = fnv(h, _stood);
  h = fnv(h, _lead);
  h = fnv(h, _hold);
  for (const vec3 *v : {&_last_v, &_last_w}) {
    h = fnv(h, v->x);
    h = fnv(h, v->y);
    h = fnv(h, v->z);
  }
  return fnv(h, _legs);
}

g1_joints g1_walk_controller::control(const walk_observation &o) {
  const double dt = g1_walk_policy::control_period;
  // The ramp toward the target.
  const vec3 &acc = _limits.accel;
  const double sx = acc.x * dt, sy = acc.y * dt, sz = acc.z * dt;
  _command.x += clip(_target.x - _command.x, -sx, sx);
  _command.y += clip(_target.y - _command.y, -sy, sy);
  _command.z += clip(_target.z - _command.z, -sz, sz);

  // The stand mode (walk_stand above): a standing robot wakes on a command, or on a push that
  // moves it.
  const walk_stand &st = _stand;
  const auto within = [](const vec3 &c, double v, double w) {
    return std::abs(c.x) <= v && std::abs(c.y) <= v && std::abs(c.z) <= w;
  };
  if (_standing) {
    const vec3 m = walk_velocity(o);
    const bool asked = !within(_target, st.wake_command, st.wake_turn) ||
                       !within(_command, st.wake_command, st.wake_turn);
    const bool settled = _stood >= st.ease + st.settle;
    const bool pushed = settled && (std::hypot(m.x, m.y) > st.wake_speed ||
                                    std::sqrt(dot(o.pelvis_spin, o.pelvis_spin)) > st.wake_spin);
    if (asked || pushed) { // awake: the policy starts afresh, as after reset()
      _standing = false;
      _quiet = _stood = 0.0;
      _policy.reset();
      _gait = 0;
    }
  }

  vec3 cmd = _command;
  if (_correction.enabled) {
    const walk_correction &k = _correction;
    const vec3 m = walk_velocity(o);
    const double a = std::min(1.0, dt / k.tau);
    if (!_have_filtered) {
      _filtered = m;
      _have_filtered = true;
    } else {
      _filtered = {_filtered.x + a * (m.x - _filtered.x), _filtered.y + a * (m.y - _filtered.y),
                   _filtered.z + a * (m.z - _filtered.z)};
    }
    if (!_standing) { // standing, the integral term holds what it had
      const vec3 e{clip(cmd.x - _filtered.x, -k.error_clip.x, k.error_clip.x),
                   clip(cmd.y - _filtered.y, -k.error_clip.y, k.error_clip.y),
                   clip(cmd.z - _filtered.z, -k.error_clip.z, k.error_clip.z)};
      _bias = {clip(_bias.x + k.ki.x * e.x * dt, -k.clamp.x, k.clamp.x),
               clip(_bias.y + k.ki.y * e.y * dt, -k.clamp.y, k.clamp.y),
               clip(_bias.z + k.ki.z * e.z * dt, -k.clamp.z, k.clamp.z)};
    }
    const vec3 lo = g1_walk_policy::command_min(), hi = g1_walk_policy::command_max();
    cmd = {clip(cmd.x + _bias.x, lo.x - k.clamp.x, hi.x + k.clamp.x),
           clip(cmd.y + _bias.y, lo.y - k.clamp.y, hi.y + k.clamp.y),
           clip(cmd.z + _bias.z, lo.z - k.clamp.z, hi.z + k.clamp.z)};
  }
  _fed = cmd;

  // The pelvis's speed and spin over this period and the last (the 25 Hz chatter cancelled).
  const vec3 now_v = walk_velocity(o), now_w = o.pelvis_spin;
  const vec3 pair_v = (now_v + _last_v) * 0.5, pair_w = (now_w + _last_w) * 0.5;
  _last_v = now_v;
  _last_w = now_w;
  if (st.enabled && !_standing) {
    // Quiet: nothing asked, the ramp at rest, and the robot slow (low-passed when the integral
    // term filters its speed, else as measured now). Past `after` of it, at a calm moment in
    // double support, it stands.
    const vec3 m = _have_filtered ? _filtered : now_v;
    const bool quiet = within(_target, st.command, st.turn) &&
                       within(_command, st.command, st.turn) && std::hypot(m.x, m.y) < st.speed;
    _quiet = quiet ? _quiet + dt : 0.0;
    const bool calm = std::hypot(pair_v.x, pair_v.y) < st.calm_speed &&
                      std::sqrt(dot(pair_w, pair_w)) < st.calm_spin;
    if (quiet && _quiet >= st.after && calm && o.feet_down[0] && o.feet_down[1]) {
      _standing = true;
      _quiet = _stood = 0.0;
      take_stance(o);
    }
  }
  if (_standing) { // the policy rests, and its clock with it; the legs ease to the stance
    _stood += dt;
    const double s = stand_blend();
    g1_joints targets = kServo.pose;
    // Each leg's torque goes from the policy's to the stance's (walk_stand: the ease).
    for (int j = 0; j < g1_leg_joint_count; ++j) {
      const double kp0 = kServo.kp[j], kp1 = st.kp[static_cast<std::size_t>(j % 6)];
      const double kp = (1.0 - s) * kp0 + s * kp1; // as g1_walker::stand_gains sets them
      targets[j] = _hold[j] + (kp > 0.0 ? (1.0 - s) * kp0 / kp : 0.0) * _lead[j];
    }
    if (_policy.swings_arms()) // the arms ease from where they swung to their walking pose
      for (int k = 0; k < g1_walk_policy::arm_count; ++k) {
        const std::size_t a = static_cast<std::size_t>(k);
        targets[kArmJoints[a]] = (1.0 - s) * _policy.arm_targets()[a] + s * kArmPose[a];
      }
    ++_periods;
    return targets;
  }

  g1_joints targets = kServo.pose;
  const double t = static_cast<double>(_gait + 1) * dt;
  const g1_legs legs = _policy.act(o, cmd, t);
  std::copy(legs.begin(), legs.end(), targets.begin());
  if (_policy.swings_arms())
    for (int k = 0; k < g1_walk_policy::arm_count; ++k)
      targets[kArmJoints[static_cast<std::size_t>(k)]] =
          _policy.arm_targets()[static_cast<std::size_t>(k)];
  _legs = legs;
  ++_gait;
  ++_periods;
  return targets;
}

} // namespace physics
} // namespace cvc
