/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The G1's walking policy and walker (physics/walk_policy.h, physics/g1_walker.h), and the
// mujoco_robot settings they rest on, on the Menagerie's unitree_g1 from cvcpkg.
//
// G1WalkPolicy.ReplaysMjcharsTrace is the parity check: tests/data/g1_rlgym_walk_trace.json holds
// mujoco-characters' numpy walker (mjchar 0.2.0) walking the G1 for 300 control periods through
// five commands (gen_g1_walk_trace.py); each period's recorded inputs go into the C++ controller,
// whose command and joint targets must match mjchar's. The G1Walker tests then walk the robot in
// libcvc's own MuJoCo (on a height field) and compare with mjchar's bench numbers
// (mujoco-characters docs/evidence/walk/bench_g1-rlgym.json). Lines starting "g1 " summarise them.
//
// Without CVC_WITH_MUJOCO the constructors refuse and everything else skips.

#include <algorithm>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/core/exception.h>
#include <cvc/geometry/height_field.h>
#include <cvc/physics/g1_walker.h>
#include <cvc/physics/mujoco_robot.h>
#include <cvc/physics/walk_policy.h>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

using namespace cvc::physics;
namespace pt = boost::property_tree;

namespace {

const double kPi = std::acos(-1.0);

std::string g1_scene() { return std::string(CVC_MUJOCO_MENAGERIE_DIR) + "/unitree_g1/scene.xml"; }

#define NEED_WALKER()                                                                              \
  do {                                                                                             \
    if (!g1_walker::available())                                                                   \
      GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";                                    \
  } while (0)

// Flat ground, as a height field (the walker on libcvc's terrain), centred on the origin.
std::shared_ptr<cvc::height_field> flat(double half = 40.0, double cell = 0.5) {
  const int n = static_cast<int>(std::lround(2.0 * half / cell)) + 1;
  std::vector<float> h(static_cast<std::size_t>(n) * n, 0.0f);
  return std::make_shared<cvc::height_field>(n, n, -half, -half, cell, cell, std::move(h));
}

g1_walker_options g1_on(std::shared_ptr<const cvc::height_field> field) {
  g1_walker_options o;
  o.model = g1_scene();
  o.terrain = std::move(field);
  return o;
}

// --- the trace ---------------------------------------------------------------------------------

std::filesystem::path trace_path() {
  return std::filesystem::path(__FILE__).parent_path() / "data" / "g1_rlgym_walk_trace.json";
}

// A JSON array of numbers, read with strtod (correctly rounded, so each reads back to the double
// Python wrote).
std::vector<double> numbers(const pt::ptree &row, const char *key) {
  std::vector<double> v;
  for (const auto &kv : row.get_child(key))
    v.push_back(std::strtod(kv.second.data().c_str(), nullptr));
  return v;
}

vec3 v3(const std::vector<double> &v) { return {v.at(0), v.at(1), v.at(2)}; }

// Walk 10 s at the command c from a reset at the origin: the heading-frame velocity averaged over
// the last 6 s, or nothing if it fell.
std::optional<vec3> track(g1_walker &g1, const vec3 &c, const char *ground) {
  g1.reset(0.0, 0.0, 0.0);
  g1.set_command(c.x, c.y, c.z);
  vec3 sum;
  int n = 0;
  for (int k = 0; k < 500; ++k) {
    g1.step();
    if (g1.fallen())
      return std::nullopt;
    if (k >= 200) {
      sum = sum + g1.velocity();
      ++n;
    }
  }
  const vec3 m = sum * (1.0 / n);
  std::printf("g1 track %s (%+.1f, %+.1f, %+.1f): measured (%+.3f, %+.3f, %+.3f)\n", ground, c.x,
              c.y, c.z, m.x, m.y, m.z);
  return m;
}

// mjchar's random-command bench: commands drawn from the policy's box (15 % of them zero), each
// held 1 to 5 s. The error is per command: the mean velocity over the second half of its hold less
// the command. A fall stands the robot up again where it fell and is counted.
struct random_result {
  int commands = 0, falls = 0;
  vec3 rms;
  double distance = 0.0;
};
random_result random_walk(g1_walker &g1, double minutes, std::uint64_t seed) {
  std::mt19937_64 rng(seed);
  std::uniform_real_distribution<double> u01(0.0, 1.0);
  const vec3 lo = g1_walk_policy::command_min(), hi = g1_walk_policy::command_max();
  const double dt = g1_walk_policy::control_period;
  const int periods = static_cast<int>(minutes * 60.0 / dt);
  random_result r;
  double next = 0.0, start = 0.0, hold = 0.0;
  vec3 sum, err2;
  int in_half = 0;
  bool fell_here = false;
  vec3 prev = g1.pelvis_position();
  for (int k = 0; k < periods; ++k) {
    const double t = k * dt;
    if (t >= next) {
      if (in_half > 0 && !fell_here) { // the last hold's second half, averaged
        const vec3 m = sum * (1.0 / in_half), e = m - g1.controller().target();
        err2 = err2 + vec3{e.x * e.x, e.y * e.y, e.z * e.z};
        ++r.commands;
      }
      vec3 c;
      if (u01(rng) >= 0.15)
        c = {lo.x + (hi.x - lo.x) * u01(rng), lo.y + (hi.y - lo.y) * u01(rng),
             lo.z + (hi.z - lo.z) * u01(rng)};
      g1.set_command(c.x, c.y, c.z);
      hold = 1.0 + 4.0 * u01(rng);
      start = t;
      next = t + hold;
      sum = vec3{};
      in_half = 0;
      fell_here = false;
    }
    g1.step();
    if (t - start > hold / 2) {
      sum = sum + g1.velocity();
      ++in_half;
    }
    const vec3 p = g1.pelvis_position();
    if (g1.fallen()) {
      ++r.falls;
      fell_here = true;
      const vec3 target = g1.controller().target();
      g1.reset(p.x, p.y, g1.heading());
      g1.set_command(target.x, target.y, target.z);
      prev = g1.pelvis_position();
      continue;
    }
    r.distance += std::hypot(p.x - prev.x, p.y - prev.y);
    prev = p;
  }
  const double n = std::max(1, r.commands);
  r.rms = {std::sqrt(err2.x / n), std::sqrt(err2.y / n), std::sqrt(err2.z / n)};
  return r;
}

// Pushes on the torso's centre of mass (10 N s over 0.1 s) from eight directions around the robot,
// after `settle` periods at (vx, 0, 0); each is a fall ('x') or not ('o') 4 s later.
std::string pushes(g1_walker &g1, double vx, int settle) {
  const int torso = g1.robot().body("torso_link");
  const double impulse = 10.0, duration = 0.1, f = impulse / duration;
  std::string marks;
  for (int i = 0; i < 8; ++i) {
    g1.reset(0.0, 0.0, 0.0);
    g1.set_command(vx, 0.0, 0.0);
    g1.step(settle);
    const double a = g1.heading() + 2.0 * kPi * i / 8;
    g1.robot().apply_wrench(torso, {f * std::cos(a), f * std::sin(a), 0.0});
    g1.step(static_cast<int>(std::lround(duration / g1_walk_policy::control_period)));
    g1.robot().clear_wrenches();
    bool fell = false;
    for (int k = 0; k < 200 && !fell; ++k) {
      g1.step();
      fell = g1.fallen();
    }
    marks += fell ? 'x' : 'o';
  }
  return marks;
}

} // namespace

// --- the policy ---------------------------------------------------------------------------------

TEST(G1WalkPolicy, AvailabilityMatchesTheBuild) {
  EXPECT_EQ(g1_walk_policy::available(), mujoco_robot::available());
  EXPECT_EQ(g1_walker::available(), mujoco_robot::available());
  if (g1_walk_policy::available()) {
    EXPECT_NO_THROW(g1_walk_controller());
  } else {
    EXPECT_THROW(g1_walk_policy(), cvc::unsupported_exception);
    EXPECT_THROW(g1_walk_controller(), cvc::unsupported_exception);
    EXPECT_THROW(g1_walker(g1_on(nullptr)), cvc::unsupported_exception);
  }
}

TEST(G1WalkPolicy, JointsServosAndObservationHelpers) {
  EXPECT_STREQ(g1_joint_name(0), "left_hip_pitch_joint");
  EXPECT_STREQ(g1_joint_name(3), "left_knee_joint");
  EXPECT_STREQ(g1_joint_name(11), "right_ankle_roll_joint");
  EXPECT_STREQ(g1_joint_name(12), "waist_yaw_joint");
  EXPECT_STREQ(g1_joint_name(28), "right_wrist_yaw_joint");
  EXPECT_EQ(g1_joint_name(29), nullptr);
  EXPECT_EQ(g1_joint_name(-1), nullptr);

  const walk_servo &s = g1_walk_policy::servo();
  EXPECT_EQ(s.kp[3], 150.0);
  EXPECT_EQ(s.kd[9], 4.0);
  EXPECT_EQ(s.pose[0], -0.1);
  EXPECT_EQ(s.pose[10], -0.2);
  EXPECT_EQ(s.kp[13], 200.0);
  EXPECT_EQ(s.kp[20], 40.0);
  EXPECT_EQ(s.armature, 0.01);
  EXPECT_FALSE(s.clamp_targets);

  // A pelvis turned 0.7 rad and pitched 0.2 rad nose down, walking 1 m/s along its heading and
  // turning at 0.5 rad/s about the world's z.
  const double yaw = 0.7, pitch = 0.2;
  // The yaw about z, then the pitch about the turned y: (cos y/2, 0, 0, sin y/2) (cos p/2, 0, sin
  // p/2, 0).
  const double cy = std::cos(yaw / 2), sy = std::sin(yaw / 2);
  const double cp = std::cos(pitch / 2), sp = std::sin(pitch / 2);
  const quat q{cy * cp, -sy * sp, cy * sp, sy * cp};
  walk_observation o;
  o.pelvis_rotation = walk_rotation(q);
  const auto &R = o.pelvis_rotation;
  o.pelvis_velocity = {std::cos(yaw), std::sin(yaw), 0.0};
  // 0.5 rad/s about the world's z, in pelvis axes: R^T (0, 0, 0.5).
  o.pelvis_spin = {R[6] * 0.5, R[7] * 0.5, R[8] * 0.5};
  EXPECT_NEAR(walk_heading(o), yaw, 1e-12);
  const vec3 v = walk_velocity(o);
  EXPECT_NEAR(v.x, 1.0, 1e-12);
  EXPECT_NEAR(v.y, 0.0, 1e-12);
  EXPECT_NEAR(v.z, 0.5, 1e-12);
  const vec3 g = walk_gravity(o);
  EXPECT_NEAR(g.x, std::sin(pitch), 1e-12); // nose down: gravity leans toward +x in the pelvis
  EXPECT_NEAR(g.y, 0.0, 1e-12);
  EXPECT_NEAR(g.z, -std::cos(pitch), 1e-12);
}

TEST(G1WalkPolicy, CommandsAreClippedAndRamped) {
  if (!g1_walk_policy::available())
    GTEST_SKIP() << "built without the policy's weights (CVC_WITH_MUJOCO)";
  walk_correction off;
  off.enabled = false;
  g1_walk_controller c({}, off);
  const vec3 kept = c.set_command(2.0, -0.9, 0.4);
  EXPECT_EQ(kept.x, 1.0);
  EXPECT_EQ(kept.y, -0.5);
  EXPECT_EQ(kept.z, 0.4);
  walk_observation o;
  for (int i = 0; i < g1_joint_count; ++i)
    o.q[i] = g1_walk_policy::servo().pose[i];
  c.control(o);
  // 1.5 m/s^2 and 3 rad/s^2 over one 20 ms period.
  EXPECT_NEAR(c.command().x, 0.03, 1e-15);
  EXPECT_NEAR(c.command().y, -0.03, 1e-15);
  EXPECT_NEAR(c.command().z, 0.06, 1e-15);
  EXPECT_EQ(c.policy_command().x, c.command().x); // no integral term
  for (int k = 0; k < 100; ++k)
    c.control(o);
  EXPECT_EQ(c.command().x, 1.0);
  EXPECT_EQ(c.command().z, 0.4);
  EXPECT_EQ(c.periods(), 101);
  c.reset();
  EXPECT_EQ(c.command().x, 0.0);
  EXPECT_EQ(c.periods(), 0);
  EXPECT_THROW(c.set_command(std::nan(""), 0.0, 0.0), cvc::physics_error);
}

// The parity check against mjchar's numpy walker.
TEST(G1WalkPolicy, ReplaysMjcharsTrace) {
  if (!g1_walk_policy::available())
    GTEST_SKIP() << "built without the policy's weights (CVC_WITH_MUJOCO)";
  pt::ptree trace;
  pt::read_json(trace_path().string(), trace);
  ASSERT_EQ(trace.get<std::string>("policy"), "g1-rlgym");
  ASSERT_DOUBLE_EQ(trace.get<double>("ctrl_dt"), g1_walk_policy::control_period);

  g1_walk_controller c; // the integral term on, as the trace's walker had it
  const walk_servo &servo = g1_walk_policy::servo();
  double max_measured = 0.0, max_command = 0.0, max_target = 0.0;
  int n = 0, walking = 0;
  for (const auto &kv : trace.get_child("steps")) {
    const pt::ptree &row = kv.second;
    ASSERT_EQ(row.get<int>("k"), n);
    const std::vector<double> R = numbers(row, "R"), q = numbers(row, "q"), dq = numbers(row, "dq");
    walk_observation o;
    std::copy(R.begin(), R.end(), o.pelvis_rotation.begin());
    o.pelvis_velocity = v3(numbers(row, "v"));
    o.pelvis_spin = v3(numbers(row, "w"));
    o.q = servo.pose; // the waist and arms: the policy does not read them
    for (int j = 0; j < g1_leg_joint_count; ++j) {
      o.q[j] = q.at(static_cast<std::size_t>(j));
      o.dq[j] = dq.at(static_cast<std::size_t>(j));
    }
    const vec3 target = v3(numbers(row, "target"));
    const vec3 kept = c.set_command(target.x, target.y, target.z);
    ASSERT_EQ(kept.x, target.x) << "period " << n; // already clipped by mjchar: unchanged
    ASSERT_EQ(kept.y, target.y) << "period " << n;
    ASSERT_EQ(kept.z, target.z) << "period " << n;

    const vec3 m = walk_velocity(o), want_m = v3(numbers(row, "measured"));
    const g1_joints t = c.control(o);
    const vec3 cmd = c.policy_command(), want_cmd = v3(numbers(row, "command"));
    const std::vector<double> want_t = numbers(row, "targets");

    max_measured = std::max({max_measured, std::abs(m.x - want_m.x), std::abs(m.y - want_m.y),
                             std::abs(m.z - want_m.z)});
    max_command = std::max({max_command, std::abs(cmd.x - want_cmd.x), std::abs(cmd.y - want_cmd.y),
                            std::abs(cmd.z - want_cmd.z)});
    for (int j = 0; j < g1_leg_joint_count; ++j)
      max_target = std::max(max_target, std::abs(t[j] - want_t.at(static_cast<std::size_t>(j))));
    for (int j = g1_leg_joint_count; j < g1_joint_count; ++j)
      ASSERT_EQ(t[j], servo.pose[j]) << "period " << n << ", joint " << j;
    if (std::abs(want_m.x) > 0.3)
      ++walking;
    ++n;
  }
  std::printf("g1 parity: %d periods (%d walking over 0.3 m/s), max |error| measured %.3e, "
              "command %.3e, targets %.3e rad\n",
              n, walking, max_measured, max_command, max_target);
  EXPECT_EQ(n, 300);
  EXPECT_GT(walking, 100); // the trace walks, it does not only stand
  EXPECT_LT(max_measured, 1e-12);
  EXPECT_LT(max_command, 1e-12);
  EXPECT_LT(max_target, 1e-9);
}

// --- mujoco_robot's settings, on the G1 --------------------------------------------------------

TEST(MujocoRobotSettings, JointSettingsTargetsAndRest) {
  NEED_WALKER();
  const auto ground = flat(3.0, 0.1);
  mujoco_robot_options o;
  o.model = g1_scene();
  o.terrain = ground;
  o.keyframe = "";
  o.timestep = 0.002;
  const int ankle_roll = 5; // left_ankle_roll_joint: range +-0.2618 rad, force range +-50 N m
  mujoco_joint_setting j;
  j.joint = g1_joint_name(ankle_roll);
  j.kp = 40.0;
  j.kd = 0.0;
  j.angle = 0.1;
  o.joints = {j};

  // Gains and the start angle take hold; the rest keep the options'.
  mujoco_robot r(o);
  const int a = r.actuator(g1_joint_name(ankle_roll));
  ASSERT_GE(a, 0);
  EXPECT_EQ(r.kp(a), 40.0);
  EXPECT_EQ(r.kd(a), 0.0);
  EXPECT_EQ(r.kp(r.actuator(g1_joint_name(0))), 60.0);
  EXPECT_DOUBLE_EQ(r.qpos()[static_cast<std::size_t>(r.actuator_qpos(a))], 0.1);
  EXPECT_DOUBLE_EQ(r.commands()[static_cast<std::size_t>(a)], 0.1); // the servo holds it there

  // A target past the joint's range: clamped to it by default, aimed at with clamp_targets off.
  const auto force_for = [&](bool clamp) {
    mujoco_robot_options oo = o;
    oo.clamp_targets = clamp;
    mujoco_robot rr(oo);
    const double q0 = rr.qpos()[static_cast<std::size_t>(rr.actuator_qpos(a))];
    rr.command(a, 0.6);
    rr.step();
    return std::make_pair(rr.actuator_forces()[static_cast<std::size_t>(a)], q0);
  };
  const auto clamped = force_for(true), free = force_for(false);
  EXPECT_NEAR(clamped.first, 40.0 * (0.2618 - clamped.second), 0.05);
  EXPECT_NEAR(free.first, 40.0 * (0.6 - free.second), 0.05);
  std::printf("g1 ankle roll aimed at 0.6 rad: %.3f N m clamped to the range, %.3f N m not\n",
              clamped.first, free.first);

  // rest_on_terrain: the stand pose (knees bent) starts with its feet on the ground, not above it.
  const auto settle = [&](bool rest) {
    mujoco_robot_options oo = o;
    oo.rest_on_terrain = rest;
    oo.joints.clear();
    for (int i = 0; i < g1_joint_count; ++i) {
      mujoco_joint_setting s;
      s.joint = g1_joint_name(i);
      s.angle = g1_walk_policy::servo().pose[i];
      oo.joints.push_back(s);
    }
    mujoco_robot rr(oo);
    const double z0 = rr.base_position().z;
    rr.step(5); // 10 ms: falling closes a 0.1 mm gap, not a centimetre's
    return std::make_pair(z0, rr.contacts().size());
  };
  const auto rested = settle(true), dropped = settle(false);
  std::printf("g1 start: pelvis at %.4f m resting on the ground (%zu contacts after 10 ms), "
              "%.4f m without (%zu)\n",
              rested.first, rested.second, dropped.first, dropped.second);
  EXPECT_GT(rested.second, 0u);
  EXPECT_EQ(dropped.second, 0u);
  EXPECT_LT(rested.first, dropped.first - 0.005);

  // reset(x, y, yaw): the same start, stood elsewhere.
  r.step(50);
  r.reset(1.0, -0.5, 1.2);
  const vec3 p = r.base_position();
  const quat rot = r.base_rotation();
  EXPECT_NEAR(p.x, 1.0, 1e-12);
  EXPECT_NEAR(p.y, -0.5, 1e-12);
  EXPECT_NEAR(2.0 * std::atan2(rot.z, rot.w), 1.2, 1e-9);
  EXPECT_EQ(r.time(), 0.0);
  EXPECT_THROW(r.reset(10.0, 0.0, 0.0), cvc::physics_error); // off the terrain
}

TEST(MujocoRobotSettings, RefusesBadSettings) {
  NEED_WALKER();
  mujoco_robot_options o;
  o.model = g1_scene();
  o.keyframe = "";
  const auto with = [&](mujoco_joint_setting s) {
    mujoco_robot_options oo = o;
    oo.joints = {s};
    return oo;
  };
  mujoco_joint_setting s;
  s.joint = "no_such_joint";
  EXPECT_THROW(mujoco_robot{with(s)}, cvc::physics_error);
  s.joint = "floating_base_joint"; // the free joint: six degrees of freedom
  EXPECT_THROW(mujoco_robot{with(s)}, cvc::physics_error);
  s.joint = "";
  EXPECT_THROW(mujoco_robot{with(s)}, cvc::physics_error);
  s.joint = g1_joint_name(0);
  s.frictionloss = -1.0;
  EXPECT_THROW(mujoco_robot{with(s)}, cvc::physics_error);
  s.frictionloss = std::nan("");
  s.angle = INFINITY;
  EXPECT_THROW(mujoco_robot{with(s)}, cvc::physics_error);
  s.angle = -0.3; // a negative angle is fine
  EXPECT_NO_THROW(mujoco_robot{with(s)});
}

// --- the walker ---------------------------------------------------------------------------------

// At a zero command for 3 s from the start. The integral term takes a gait cycle or two to take
// out g1-rlgym's forward drift, so it creeps at first: mjchar's numpy walker moves 0.144 m in the
// same 3 s (and turns to -0.063 rad).
TEST(G1Walker, StandsAtRest) {
  NEED_WALKER();
  g1_walker g1(g1_on(nullptr));
  const vec3 p0 = g1.pelvis_position();
  EXPECT_FALSE(g1.fallen());
  g1.step(150); // 3 s at a zero command
  const vec3 p1 = g1.pelvis_position();
  const double moved = std::hypot(p1.x - p0.x, p1.y - p0.y);
  const vec3 v = g1.velocity();
  std::printf("g1 stand: pelvis %.4f m -> %.4f m, moved %.4f m in 3 s, speed %.3f m/s, heading "
              "%.4f\n",
              p0.z, p1.z, moved, std::hypot(v.x, v.y), g1.heading());
  EXPECT_FALSE(g1.fallen());
  EXPECT_GT(p1.z, 0.70);
  EXPECT_LT(moved, 0.25);
  EXPECT_NEAR(g1.time(), 3.0, 1e-9);
  const g1_joints a = g1.joint_angles();
  for (int i = g1_leg_joint_count; i < g1_joint_count; ++i) // the waist and arms held
    EXPECT_NEAR(a[i], g1_walk_policy::servo().pose[i], 0.1) << g1_joint_name(i);
}

// mjchar's tracking grid: 10 s each, the heading-frame velocity averaged over the last 6 s.
TEST(G1Walker, TracksSteadyCommands) {
  NEED_WALKER();
  const vec3 grid[] = {{0.0, 0.0, 0.0}, {0.5, 0.0, 0.0},  {1.0, 0.0, 0.0}, {-0.5, 0.0, 0.0},
                       {0.0, 0.3, 0.0}, {0.0, -0.3, 0.0}, {0.0, 0.0, 0.5}, {0.0, 0.0, -0.5},
                       {0.0, 0.0, 1.0}, {0.5, 0.0, 0.5},  {0.8, 0.2, -0.4}};
  g1_walker g1(g1_on(nullptr));
  double worst_v = 0.0, worst_w = 0.0;
  for (const vec3 &c : grid) {
    const std::optional<vec3> m = track(g1, c, "plane");
    ASSERT_TRUE(m) << "fell under (" << c.x << ", " << c.y << ", " << c.z << ")";
    worst_v = std::max({worst_v, std::abs(m->x - c.x), std::abs(m->y - c.y)});
    worst_w = std::max(worst_w, std::abs(m->z - c.z));
  }
  std::printf("g1 track: worst error %.3f m/s, %.3f rad/s (mjchar's bench: 0.023 m/s, 0.014 "
              "rad/s)\n",
              worst_v, worst_w);
  EXPECT_LT(worst_v, 0.05);
  EXPECT_LT(worst_w, 0.05);
}

// mjchar's random-command bench for CVC_G1_RANDOM_MINUTES minutes (2 by default; mjchar's bench
// runs 10).
TEST(G1Walker, WalksRandomCommandsWithoutFalling) {
  NEED_WALKER();
  double minutes = 2.0;
  if (const char *e = std::getenv("CVC_G1_RANDOM_MINUTES"))
    minutes = std::max(0.1, std::atof(e));
  g1_walker g1(g1_on(nullptr));
  const random_result r = random_walk(g1, minutes, 0);
  std::printf("g1 random: %.1f min, %d commands, %d falls, per-command RMS error (%.3f, %.3f, "
              "%.3f), %.1f m walked (mjchar's bench: 10 min, 0 falls, RMS (0.175, 0.092, 0.074))\n",
              minutes, r.commands, r.falls, r.rms.x, r.rms.y, r.rms.z, r.distance);
  EXPECT_EQ(r.falls, 0);
  EXPECT_GT(r.distance, minutes * 15.0);
  EXPECT_LT(r.rms.x, 0.3);
  EXPECT_LT(r.rms.y, 0.2);
  EXPECT_LT(r.rms.z, 0.2);
}

// mjchar's "torso" push: a force on the torso's centre of mass for 0.1 s, from eight directions
// around the robot, after 3 s at the command; it must still stand 4 s later. 10 N s is what the
// numpy walker survives from every direction, standing and walking at 0.5 m/s.
TEST(G1Walker, SurvivesTorsoPushes) {
  NEED_WALKER();
  g1_walker g1(g1_on(nullptr));
  for (const double vx : {0.0, 0.5}) {
    const std::string marks = pushes(g1, vx, 150);
    std::printf("g1 push 10 N s on the torso at %.1f m/s, 8 directions: %s\n", vx, marks.c_str());
    EXPECT_EQ(marks, "oooooooo") << "at " << vx << " m/s";
  }
}

// The same walker on libcvc's terrain: a flat height field in place of the floor. MuJoCo collides
// the feet with the field cell by cell (each cell's two triangles as prisms), and near the cells'
// edges a foot's contact normal tilts a little off vertical (walking at 0.5 m/s, the mean |n.z| is
// 0.99879, against exactly 1 on the plane). It walks and tracks as on the plane but recovers from a
// little less: of 10 N s pushes at 0.5 m/s given at seven moments from 2.8 s to 3.4 s, 51 of 56
// were survived, against 56 of 56 on the plane. So a flat world is better given as the model's
// floor. Here: two commands tracked, a minute of random commands without a fall, and the pushes
// standing.
TEST(G1Walker, WalksOnAHeightField) {
  NEED_WALKER();
  g1_walker g1(g1_on(flat(60.0, 0.5)));
  for (const vec3 &c : {vec3{0.5, 0.0, 0.0}, vec3{0.0, 0.0, 0.5}}) {
    const std::optional<vec3> m = track(g1, c, "field");
    ASSERT_TRUE(m) << "fell under (" << c.x << ", " << c.y << ", " << c.z << ")";
    EXPECT_NEAR(m->x, c.x, 0.05);
    EXPECT_NEAR(m->y, c.y, 0.05);
    EXPECT_NEAR(m->z, c.z, 0.05);
  }
  const random_result r = random_walk(g1, 1.0, 1);
  std::printf("g1 random field: 1.0 min, %d commands, %d falls, per-command RMS error (%.3f, %.3f, "
              "%.3f), %.1f m walked\n",
              r.commands, r.falls, r.rms.x, r.rms.y, r.rms.z, r.distance);
  EXPECT_EQ(r.falls, 0);
  const std::string marks = pushes(g1, 0.0, 150);
  std::printf("g1 push field 10 N s on the torso standing, 8 directions: %s\n", marks.c_str());
  EXPECT_EQ(marks, "oooooooo");
}

TEST(G1Walker, SnapshotsAndResetsReplayToTheBit) {
  NEED_WALKER();
  g1_walker g1(g1_on(flat()));
  g1.set_command(0.6, 0.1, 0.3);
  g1.step(40);
  const g1_walker::snapshot s = g1.save();
  const std::uint64_t at_save = g1.digest();
  g1.step(60);
  const std::vector<double> a = g1.robot().qpos();
  const g1_joints ja = g1.joint_angles();
  const std::uint64_t da = g1.digest();
  EXPECT_NE(da, at_save);
  g1.restore(s);
  EXPECT_EQ(g1.digest(), at_save);
  g1.step(60);
  const std::vector<double> b = g1.robot().qpos();
  ASSERT_EQ(a.size(), b.size());
  EXPECT_EQ(std::memcmp(a.data(), b.data(), a.size() * sizeof(double)), 0);
  EXPECT_EQ(std::memcmp(ja.data(), g1.joint_angles().data(), sizeof(ja)), 0);
  EXPECT_EQ(g1.digest(), da);
  // The controller's state alone shows in the digest too.
  g1_walker::snapshot t = g1.save();
  t.controller.set_command(0.0, 0.0, 0.0);
  g1.restore(t);
  EXPECT_NE(g1.digest(), da);

  // Two resets to the same spot replay the same walk.
  const auto walk_from = [&](double x, double y, double yaw) {
    g1.reset(x, y, yaw);
    g1.set_command(0.5, 0.0, -0.2);
    g1.step(100);
    return g1.robot().qpos();
  };
  const std::vector<double> c = walk_from(2.0, 1.0, 0.5);
  g1.step(30); // anything in between
  const std::vector<double> d = walk_from(2.0, 1.0, 0.5);
  EXPECT_EQ(std::memcmp(c.data(), d.data(), c.size() * sizeof(double)), 0);
  // A reset walker stands where it was put, facing the way it was told, and walks off that way.
  g1.reset(-3.0, 4.0, 2.0);
  EXPECT_NEAR(g1.pelvis_position().x, -3.0, 1e-9);
  EXPECT_NEAR(g1.pelvis_position().y, 4.0, 1e-9);
  EXPECT_NEAR(g1.heading(), 2.0, 1e-9);
  g1.set_command(0.5, 0.0, 0.0);
  g1.step(150);
  const vec3 p = g1.pelvis_position();
  const double along = (p.x + 3.0) * std::cos(2.0) + (p.y - 4.0) * std::sin(2.0);
  EXPECT_GT(along, 0.8); // about 1.2 m in 3 s once the ramp is up
  EXPECT_FALSE(g1.fallen());
}

// move_to (a predicting client's reconcile): a walker carried mid-stride walks on as it was
// walking, only elsewhere. Moved 1.5 m and turned 0.4 rad, it keeps its joints to the bit; a second
// later its joints are still its unmoved twin's, and its pelvis has gone the twin's way, turned.
TEST(G1Walker, AWalkerCarriedMidStrideWalksOnAsItWas) {
  NEED_WALKER();
  g1_walker a(g1_on(flat())), b(g1_on(flat()));
  for (g1_walker *g : {&a, &b}) {
    g->set_command(0.5, 0.0, 0.0);
    g->step(100); // 2 s: in its stride
  }
  ASSERT_EQ(a.digest(), b.digest());
  const g1_joints j0 = a.joint_angles();
  const vec3 p0 = a.pelvis_position();
  const double turn = 0.4;
  const double x = p0.x + 1.0, y = p0.y - 1.1, yaw = a.heading() + turn;
  a.move_to(x, y, yaw);
  EXPECT_NEAR(a.pelvis_position().x, x, 1e-9);
  EXPECT_NEAR(a.pelvis_position().y, y, 1e-9);
  EXPECT_NEAR(a.pelvis_position().z, p0.z, 1e-9) << "the same height over the flat ground";
  EXPECT_NEAR(std::remainder(a.heading() - yaw, 2.0 * std::acos(-1.0)), 0.0, 1e-9);
  EXPECT_EQ(std::memcmp(j0.data(), a.joint_angles().data(), sizeof j0), 0) << "its joints kept";
  const vec3 va = a.velocity(), vb = b.velocity();
  EXPECT_NEAR(va.x, vb.x, 1e-9) << "its velocity turned with it: the same in its heading's frame";
  EXPECT_NEAR(va.y, vb.y, 1e-9);

  const vec3 pa = a.pelvis_position(), pb = b.pelvis_position();
  a.step(50);
  b.step(50); // a second on
  double worst = 0.0;
  const g1_joints ja = a.joint_angles(), jb = b.joint_angles();
  for (std::size_t i = 0; i < ja.size(); ++i)
    worst = std::max(worst, std::fabs(ja[i] - jb[i]));
  std::printf("G1 carried mid-stride: joints within %.2g rad of its twin's a second on\n", worst);
  EXPECT_LT(worst, 0.05);
  const vec3 db = b.pelvis_position() - pb, da = a.pelvis_position() - pa;
  const double c = std::cos(turn), s = std::sin(turn);
  EXPECT_NEAR(da.x, c * db.x - s * db.y, 0.03);
  EXPECT_NEAR(da.y, s * db.x + c * db.y, 0.03);
  EXPECT_GT(std::hypot(db.x, db.y), 0.3) << "the twin walked";
  EXPECT_FALSE(a.fallen());
}

// advance(): a host on another clock takes the MuJoCo steps its time reaches, in pieces that need
// not be whole control periods (a holon's 1/120 s is 4 or 5 of them). The controller still runs
// at each period's start, so the pieces replay whole periods' steps to the bit.
TEST(G1Walker, AdvanceInPiecesIsStepToTheBit) {
  NEED_WALKER();
  g1_walker a(g1_on(nullptr)), b(g1_on(nullptr));
  a.set_command(0.5, 0.0, 0.3);
  b.set_command(0.5, 0.0, 0.3);
  a.step(60);
  int taken = 0; // a 120 Hz holon's steps, 25 every 6 ticks, then the rest of the 1.2 s at once
  for (const int n : {4, 4, 4, 4, 4, 5, 4, 4, 4, 4, 4, 5, 4, 4, 4, 4, 4, 5, 3}) {
    b.advance(n);
    taken += n;
  }
  b.advance(600 - taken);
  EXPECT_EQ(a.steps(), 600);
  EXPECT_EQ(b.steps(), 600);
  EXPECT_EQ(a.digest(), b.digest());
  EXPECT_EQ(a.controller().periods(), 60);
  EXPECT_EQ(b.controller().periods(), 60);
  b.advance(3); // into a period: step() finishes it
  b.step();
  EXPECT_EQ(b.steps(), 610);
  a.step();
  EXPECT_EQ(a.digest(), b.digest());
  // A snapshot keeps the phase too.
  const g1_walker::snapshot s = b.save();
  b.advance(7);
  const std::uint64_t d = b.digest();
  b.restore(s);
  EXPECT_EQ(b.steps(), 610);
  b.advance(7);
  EXPECT_EQ(b.digest(), d);
}

// A robot built again from the MJCF, ground and options another was built from copies that one's
// compiled model rather than parsing the MJCF, loading the G1's meshes and compiling again (a
// room's join): it compiles nothing, and walks the same to the bit as one compiled afresh (once
// the last few models compiled have pushed its own out). The times are printed, not tested: a
// loaded runner makes any ratio flaky.
TEST(G1Walker, ARobotBuiltAgainCopiesItsCompiledModel) {
  NEED_WALKER();
  const auto build = [](double floor, double &ms) {
    g1_walker_options o = g1_on(nullptr);
    o.floor_height = floor; // a height no other test builds at: its own compiled model
    const auto t0 = std::chrono::steady_clock::now();
    auto g = std::make_unique<g1_walker>(o);
    ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return g;
  };
  const auto walk = [](g1_walker &g) {
    g.set_command(0.6, 0.0, 0.2);
    g.step(150); // 3 s
    return g.digest();
  };
  double first_ms = 0.0, again_ms = 0.0, fresh_ms = 0.0, other_ms = 0.0;
  const std::uint64_t before = mujoco_robot::models_compiled();
  std::unique_ptr<g1_walker> first = build(0.371, first_ms);
  EXPECT_EQ(mujoco_robot::models_compiled(), before + 1) << "the first is compiled";
  std::unique_ptr<g1_walker> again = build(0.371, again_ms);
  EXPECT_EQ(mujoco_robot::models_compiled(), before + 1) << "built again: a copy, no compile";
  EXPECT_EQ(walk(*first), walk(*again));
  for (const double other : {0.372, 0.373, 0.374, 0.375}) // four other models: 0.371's goes
    build(other, other_ms);
  EXPECT_EQ(mujoco_robot::models_compiled(), before + 5);
  std::unique_ptr<g1_walker> fresh = build(0.371, fresh_ms);
  EXPECT_EQ(mujoco_robot::models_compiled(), before + 6) << "pushed out: compiled afresh";
  EXPECT_EQ(walk(*fresh), first->digest()) << "a copy walks as a fresh compile does";
  EXPECT_NEAR(first->pelvis_position().z - 0.371, 0.75, 0.1) << "it stands on its raised floor";
  std::printf("G1: built in %.1f ms compiled, %.1f ms from the kept model, %.1f ms compiled "
              "afresh\n",
              first_ms, again_ms, fresh_ms);
}

// The G1's forward kinematics without MuJoCo (g1_body_poses) put every body where MuJoCo has it,
// walking and turning with the arms swinging: what a client draws from a joint block stands where
// the robot does.
TEST(G1Walker, ItsBodiesStandWhereTheKinematicTreeSays) {
  NEED_WALKER();
  g1_walker g(g1_on(nullptr));
  g.set_command(0.6, 0.2, 0.4);
  double worst_p = 0.0, worst_r = 0.0;
  for (int k = 0; k < 6; ++k) {
    g.step(25);
    const std::array<g1_body_pose, g1_body_count> fk =
        g1_body_poses(g.pelvis_position(), g.pelvis_rotation(), g.joint_angles());
    for (int b = 0; b < g1_body_count; ++b) {
      const int id = g.robot().body(g1_body_name(b));
      ASSERT_GE(id, 0) << g1_body_name(b);
      const vec3 p = g.robot().body_position(id);
      const quat r = g.robot().body_rotation(id);
      const g1_body_pose &f = fk[static_cast<std::size_t>(b)];
      worst_p = std::max(worst_p, std::hypot(std::hypot(p.x - f.position.x, p.y - f.position.y),
                                             p.z - f.position.z));
      const double dot =
          r.w * f.rotation.w + r.x * f.rotation.x + r.y * f.rotation.y + r.z * f.rotation.z;
      worst_r = std::max(worst_r, 1.0 - std::fabs(dot));
    }
  }
  std::printf("G1 kinematics: within %.2e m and %.2e (1 - |q.q'|) of MuJoCo's bodies\n", worst_p,
              worst_r);
  EXPECT_LT(worst_p, 1e-9);
  EXPECT_LT(worst_r, 1e-12);
  EXPECT_EQ(g1_body_parent(0), -1);
  EXPECT_EQ(g1_body_parent(4), 3);
  EXPECT_STREQ(g1_body_name(15), "torso_link");
  EXPECT_EQ(g1_body_name(g1_body_count), nullptr);
}
