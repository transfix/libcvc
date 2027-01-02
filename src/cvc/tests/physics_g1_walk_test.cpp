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
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/core/exception.h>
#include <cvc/geometry/height_field.h>
#include <cvc/physics/g1_walker.h>
#include <cvc/physics/getup_policy.h>
#include <cvc/physics/mujoco_robot.h>
#include <cvc/physics/walk_policy.h>
#include <filesystem>
#include <gtest/gtest.h>
#include <iterator>
#include <limits>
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
    if (vx == 0.0 && settle >= 100)
      EXPECT_TRUE(g1.standing()) << "pushed while standing";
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

// --- rough ground ------------------------------------------------------------------------------

// Draw k of stream `seed`, uniform in [0, 1): SplitMix64, as mujoco-characters'
// training/g1train/evaluate.py draws its courses (splitmix), so these courses are its.
double splitmix(std::uint64_t seed, std::uint64_t k) {
  std::uint64_t z =
      seed * 0x9E3779B97F4A7C15ull + k * 0xBF58476D1CE4E5B9ull + 0x9E3779B97F4A7C15ull;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  z ^= z >> 31;
  return static_cast<double>(z >> 11) * (1.0 / 9007199254740992.0);
}

// evaluate.py's course: a strip along +x, 8 m wide, of `res` m cells: flat from x = -2 to 3, the
// feature for 10 m, then flat to 17; it is crossed at x = 14. The features: "bumps" (each sample
// +-size m), "waves" (crossed sines of amplitude size m), "hill" and "valley" (size degrees up or
// down for a third of it, level, back for a third), "steps" (size m every 0.5 m, up for half of it
// and down again), "blocks" (30 slabs, 0.3 to 1 m on a side, each raised or sunk up to size m).
struct course {
  std::string name;
  std::shared_ptr<cvc::height_field> field;
  double x_end = 14.0;
  std::vector<double> heights; // row-major, rows along y, as the field holds them
  int rows = 0, cols = 0;
};
course rough_course(const std::string &feature, double size, double res, std::uint64_t seed = 0) {
  const double length = 10.0, x0 = -2.0, y0 = -4.0;
  const int nx = static_cast<int>(std::lround((length + 9.0) / res)) + 1;
  const int ny = static_cast<int>(std::lround(8.0 / res)) + 1;
  std::vector<double> z(static_cast<std::size_t>(nx) * ny, 0.0);
  const double third = length / 3.0, t = std::tan(size * kPi / 180.0);
  const int half = static_cast<int>(length / 0.5 / 2);
  for (int r = 0; r < ny; ++r)
    for (int c = 0; c < nx; ++c) {
      const double X = x0 + c * res, Y = y0 + r * res;
      const double s = std::clamp(X - 3.0, 0.0, length);
      const bool inside = X > 3.0 && X < 3.0 + length;
      const std::size_t i = static_cast<std::size_t>(r) * nx + c;
      double &h = z[i];
      if (feature == "bumps")
        h = inside ? -size + 2.0 * size * splitmix(seed, i) : 0.0;
      else if (feature == "waves")
        h = inside ? 0.5 * size * (std::sin(1.3 * X) + std::sin(0.9 * Y + 1.0)) : 0.0;
      else if (feature == "hill" || feature == "valley")
        h = (feature == "hill" ? 1.0 : -1.0) *
            (t * std::min(s, third) - t * std::clamp(s - 2.0 * third, 0.0, third));
      else if (feature == "steps") {
        const double k = std::floor(s / 0.5);
        h = X < 3.0
                ? 0.0
                : size * std::min(k, double(half)) - size * std::clamp(k - half, 0.0, double(half));
      }
    }
  if (feature == "blocks") {
    std::uint64_t k = 0;
    const auto uniform = [&](double lo, double hi) { return lo + (hi - lo) * splitmix(seed, k++); };
    for (int b = 0; b < static_cast<int>(length * 3); ++b) {
      const double w = uniform(0.3, 1.0), l = uniform(0.3, 1.0);
      const double cx = uniform(3.0, 3.0 + length), cy = uniform(-3.0, 3.0);
      const double h = uniform(-size, size);
      for (int r = 0; r < ny; ++r)
        for (int c = 0; c < nx; ++c)
          if (std::abs(x0 + c * res - cx) < w / 2 && std::abs(y0 + r * res - cy) < l / 2)
            z[static_cast<std::size_t>(r) * nx + c] = h;
    }
  }
  std::vector<float> f(z.size());
  std::transform(z.begin(), z.end(), f.begin(), [](double v) { return static_cast<float>(v); });
  char name[64];
  std::snprintf(name, sizeof name, "%s(%g)", feature.c_str(), size);
  course out;
  out.name = name;
  out.field = std::make_shared<cvc::height_field>(ny, nx, x0, y0, res, res, std::move(f));
  out.heights = std::move(z);
  out.rows = ny;
  out.cols = nx;
  return out;
}

// One crossing: from standing at the origin, told to walk forward at vx (and to hold its heading
// not at all, as evaluate.py does not), until the pelvis passes the far side, it falls, or the time
// evaluate.py allows (4 s + 1.6 times the walk at vx) runs out. Its books are its own (energy()).
struct crossing {
  bool crossed = false, fell = false;
  double time = 0.0, distance = 0.0, joules = 0.0, watts = 0.0, cot = 0.0;
};
crossing cross(const course &c, const g1_network &net, double vx) {
  g1_walker_options o = g1_on(c.field);
  o.network = &net;
  g1_walker g1(o);
  g1.set_command(vx, 0.0, 0.0);
  const double x0 = g1.pelvis_position().x;
  const int periods = static_cast<int>((4.0 + c.x_end / vx * 1.6) / g1_walk_policy::control_period);
  crossing r;
  for (int k = 0; k < periods; ++k) {
    g1.step();
    if (g1.fallen()) {
      r.fell = true;
      break;
    }
    if (g1.pelvis_position().x >= c.x_end) {
      r.crossed = true;
      break;
    }
  }
  const g1_energy e = g1.energy();
  r.time = e.time;
  r.distance = g1.pelvis_position().x - x0;
  r.joules = e.total();
  r.watts = e.time > 0.0 ? e.total() / e.time : 0.0;
  r.cot = r.distance > 0.1 ? e.total() / (g1.robot().mass() * 9.81 * r.distance) : 0.0;
  return r;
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

// The walking networks (g1_network): unitree_rl_gym's, the default, and the rough-ground one
// trained on from it, by name; a policy takes only a network of their shape, and its digest names
// a network other than the default.
// The courses are evaluate.py's, to the numbers mujoco-characters' tests/test_training.py checks.
TEST(G1Walker, RoughCoursesAreEvaluatePys) {
  EXPECT_NEAR(splitmix(0, 0), 0.88331081, 1e-8);
  EXPECT_NEAR(splitmix(0, 1), 0.89347545, 1e-8);
  EXPECT_NEAR(splitmix(0, 2), 0.02127944, 1e-8);
  EXPECT_NEAR(splitmix(7, 5), 0.59312396, 1e-8);
  const auto sum = [](const course &c) {
    double t = 0.0;
    for (const double h : c.heights)
      t += h;
    return t;
  };
  const course b = rough_course("blocks", 0.06, 0.25);
  EXPECT_EQ(b.rows, 33);
  EXPECT_EQ(b.cols, 77);
  EXPECT_NEAR(*std::max_element(b.heights.begin(), b.heights.end()), 0.0580004, 1e-6);
  EXPECT_NEAR(sum(b), 0.51582, 1e-4);
  const course u = rough_course("bumps", 0.04, 0.25);
  EXPECT_NEAR(sum(u), 1.42049, 1e-4);
  EXPECT_NEAR(u.heights[16 * 77 + 30], -0.0276097, 1e-6);
}

TEST(G1WalkPolicy, NetworksByName) {
  EXPECT_STREQ(g1_network_rlgym().name, "g1-rlgym");
  EXPECT_STREQ(g1_network_rough().name, "g1-rough");
  EXPECT_EQ(g1_network_named("g1-rlgym"), &g1_network_rlgym());
  EXPECT_EQ(g1_network_named("g1-rough"), &g1_network_rough());
  EXPECT_EQ(g1_network_named("g1-arms"), &g1_network_arms());
  EXPECT_STREQ(g1_network_getup().name, "g1-getup");
  EXPECT_EQ(g1_network_named("g1-run"), nullptr);
  EXPECT_EQ(g1_network_named(nullptr), nullptr);
  EXPECT_NE(std::string(g1_network_rough().source).find("mujoco-characters"), std::string::npos);
  if (!g1_walk_policy::available()) {
    EXPECT_EQ(g1_network_rough().lstm_wi, nullptr);
    EXPECT_THROW(g1_walk_policy{g1_network_rough()}, cvc::unsupported_exception);
    return;
  }
  for (const g1_network *n : {&g1_network_rlgym(), &g1_network_rough()}) {
    EXPECT_EQ(n->inputs, 47);
    EXPECT_EQ(n->units, 64);
    EXPECT_EQ(n->hidden, 32);
    EXPECT_EQ(n->outputs, 12);
  }
  EXPECT_EQ(g1_network_arms().inputs, 65);
  EXPECT_EQ(g1_network_arms().outputs, 18);
  EXPECT_EQ(g1_network_getup().inputs, g1_getup_policy::inputs);
  EXPECT_EQ(g1_network_getup().outputs, g1_getup_policy::outputs);
  EXPECT_FALSE(g1_walk_policy().swings_arms());
  EXPECT_TRUE(g1_walk_policy(g1_network_arms()).swings_arms());
  EXPECT_THROW(g1_walk_policy{g1_network_getup()}, cvc::physics_error);
  EXPECT_THROW(g1_getup_policy{g1_network_rough()}, cvc::physics_error);
  EXPECT_NE(g1_network_rough().mlp1_b, g1_network_rlgym().mlp1_b);
  g1_network odd = g1_network_rough();
  odd.hidden = 48;
  EXPECT_THROW(g1_walk_policy{odd}, cvc::physics_error);
  odd = g1_network_rough();
  odd.lstm_wh = nullptr;
  EXPECT_THROW(g1_walk_controller({}, {}, {}, odd), cvc::physics_error);
  // The same observation, two networks: the same at reset, different once they act.
  g1_walk_policy a, b{g1_network_rough()};
  EXPECT_EQ(&a.network(), &g1_network_rlgym());
  EXPECT_EQ(&b.network(), &g1_network_rough());
  EXPECT_NE(a.digest(), b.digest()) << "the digest names the network";
  walk_observation o;
  o.pelvis_rotation = walk_rotation(quat{});
  o.q = g1_walk_policy::servo().pose;
  const g1_legs la = a.act(o, {0.5, 0.0, 0.0}, 0.02), lb = b.act(o, {0.5, 0.0, 0.0}, 0.02);
  EXPECT_NE(la, lb);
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

// The stand mode on its own (walk_stand): quiet for `after`, then it stands only in double
// support; standing, the policy and its clock rest and the legs ease to the stand pose; a command
// inside the hysteresis band neither wakes it nor counts as quiet; a command or a push past the
// wake thresholds starts the policy afresh, its clock at zero.
TEST(G1WalkPolicy, StandsWhenQuietAndWakesOnACommandOrAPush) {
  if (!g1_walk_policy::available())
    GTEST_SKIP() << "built without the policy's weights (CVC_WITH_MUJOCO)";
  const walk_servo &servo = g1_walk_policy::servo();
  walk_observation o;
  for (int i = 0; i < g1_joint_count; ++i)
    o.q[i] = servo.pose[i];
  g1_walk_controller c; // the integral term on, the stand mode on (after 0.4 s, ease 0.3 s)
  const walk_stand &k = c.stand_options();
  const int quiet_periods = static_cast<int>(std::ceil(k.after / g1_walk_policy::control_period));
  // It starts standing, settled, the legs at the stand pose, the policy not yet run.
  EXPECT_TRUE(c.standing());
  EXPECT_EQ(c.stand_blend(), 1.0);
  o.feet_down = {true, true};
  g1_joints t0 = c.control(o);
  EXPECT_TRUE(c.standing());
  EXPECT_EQ(c.gait_periods(), 0);
  for (int i = 0; i < g1_joint_count; ++i)
    EXPECT_EQ(t0[i], servo.pose[i]) << g1_joint_name(i);
  // A step asked for wakes it; asked to stop, it walks on until it has been quiet.
  c.reset();
  c.set_command(0.3, 0.0, 0.0);
  c.control(o);
  EXPECT_FALSE(c.standing());
  EXPECT_EQ(c.gait_periods(), 1);
  c.set_command(0.0, 0.0, 0.0);
  for (int i = 0; i < 15; ++i)
    c.control(o);
  ASSERT_FALSE(c.standing());
  // A foot in the air: quiet, but it never stands.
  o.feet_down = {true, false};
  for (int i = 0; i < 3 * quiet_periods; ++i)
    c.control(o);
  EXPECT_FALSE(c.standing());
  EXPECT_EQ(c.gait_periods(), c.periods()) << "the clock ran from the wake on";
  EXPECT_GE(c.quiet(), k.after);
  // Both feet down: it stands at once, quiet long enough already.
  o.feet_down = {true, true};
  const std::int64_t gait = c.gait_periods();
  const std::uint64_t walking = c.digest();
  g1_joints t = c.control(o);
  EXPECT_TRUE(c.standing());
  EXPECT_NE(c.digest(), walking);
  for (int i = 0; i < 40; ++i)
    t = c.control(o);
  EXPECT_EQ(c.gait_periods(), gait) << "the gait clock paused";
  EXPECT_EQ(c.periods(), gait + 41);
  for (int i = 0; i < g1_joint_count; ++i) // the stance it stopped in, its feet flat: the pose here
    EXPECT_NEAR(t[i], servo.pose[i], 1e-12) << "eased all the way: " << g1_joint_name(i);
  const vec3 held = c.correction();
  // Inside the hysteresis band (past `command`, short of `wake_command`): it keeps standing...
  c.set_command(0.07, 0.0, 0.0);
  for (int i = 0; i < 20; ++i)
    c.control(o);
  EXPECT_TRUE(c.standing());
  EXPECT_EQ(c.correction().x, held.x) << "standing, the integral term holds";
  // ...and back to zero it is still standing (it never left).
  c.set_command(0.0, 0.0, 0.0);
  for (int i = 0; i < 20; ++i)
    c.control(o);
  EXPECT_TRUE(c.standing());
  // A command wakes it: the policy starts afresh, its clock from zero.
  c.set_command(0.5, 0.0, 0.0);
  c.control(o);
  EXPECT_FALSE(c.standing());
  EXPECT_EQ(c.gait_periods(), 1);
  EXPECT_EQ(c.quiet(), 0.0);
  for (int i = 0; i < 30; ++i)
    c.control(o);
  // Told to stop, the ramp comes down first (1/3 s at 1.5 m/s^2), and only then is it quiet.
  c.set_command(0.0, 0.0, 0.0);
  for (int i = 0; i < quiet_periods; ++i)
    c.control(o);
  EXPECT_FALSE(c.standing());
  for (int i = 0; i < 2 * quiet_periods && !c.standing(); ++i)
    c.control(o);
  EXPECT_TRUE(c.standing());
  // Settled (past the ease and `settle`), a push wakes it: the pelvis moving faster than
  // wake_speed...
  const int settled =
      static_cast<int>(std::ceil((k.ease + k.settle) / g1_walk_policy::control_period));
  for (int i = 0; i < settled; ++i)
    c.control(o);
  ASSERT_TRUE(c.standing());
  o.pelvis_velocity = {k.wake_speed + 0.05, 0.0, 0.0};
  c.control(o);
  EXPECT_FALSE(c.standing());
  EXPECT_EQ(c.gait_periods(), 1);
  // ...and turning faster than wake_spin.
  o.pelvis_velocity = {};
  c.reset(); // standing, settled
  c.control(o);
  ASSERT_TRUE(c.standing());
  o.pelvis_spin = {0.0, k.wake_spin + 0.1, 0.0};
  c.control(o);
  EXPECT_FALSE(c.standing());
  // Just stood, the march's sway does not wake it: a push wakes it only once it has settled.
  o.pelvis_spin = {};
  c.reset();
  c.set_command(0.3, 0.0, 0.0);
  c.control(o);
  c.set_command(0.0, 0.0, 0.0);
  for (int i = 0; i < 6 * quiet_periods && !c.standing(); ++i)
    c.control(o);
  ASSERT_TRUE(c.standing());
  o.pelvis_spin = {0.0, 3.0, 0.0};
  const int settling = static_cast<int>((k.ease + k.settle) / g1_walk_policy::control_period) - 2;
  for (int i = 0; i < settling; ++i)
    c.control(o);
  EXPECT_TRUE(c.standing()) << "swaying while it settles";
  for (int i = 0; i < 4 && c.standing(); ++i)
    c.control(o);
  EXPECT_FALSE(c.standing()) << "settled, the sway wakes it";
  // Off, it never stands.
  walk_stand off;
  off.enabled = false;
  g1_walk_controller d({}, {}, off);
  EXPECT_FALSE(d.standing());
  o.pelvis_spin = {};
  for (int i = 0; i < 3 * quiet_periods; ++i)
    d.control(o);
  EXPECT_FALSE(d.standing());
  EXPECT_EQ(d.gait_periods(), d.periods());
  walk_stand bad;
  bad.after = -1.0;
  EXPECT_THROW(g1_walk_controller({}, {}, bad), cvc::physics_error);
  bad = {};
  bad.wake_speed = std::nan("");
  EXPECT_THROW(g1_walk_controller({}, {}, bad), cvc::physics_error);
}

// The parity check against mjchar's numpy walker.
TEST(G1WalkPolicy, ReplaysMjcharsTrace) {
  if (!g1_walk_policy::available())
    GTEST_SKIP() << "built without the policy's weights (CVC_WITH_MUJOCO)";
  pt::ptree trace;
  pt::read_json(trace_path().string(), trace);
  ASSERT_EQ(trace.get<std::string>("policy"), "g1-rlgym");
  ASSERT_DOUBLE_EQ(trace.get<double>("ctrl_dt"), g1_walk_policy::control_period);

  walk_stand no_stand; // mjchar's walker has no stand mode: at a zero command it marches
  no_stand.enabled = false;
  g1_walk_controller c({}, {}, no_stand); // the integral term on, as the trace's walker had it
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
  // A payload rides on a body the model has, under a name it doesn't, with a mass.
  const auto carrying = [&](mujoco_payload p) {
    mujoco_robot_options oo = o;
    oo.payloads = {p};
    return oo;
  };
  mujoco_payload p = g1_battery();
  p.body = "no_such_body";
  EXPECT_THROW(mujoco_robot{carrying(p)}, cvc::physics_error);
  p = g1_battery();
  p.name = "pelvis";
  EXPECT_THROW(mujoco_robot{carrying(p)}, cvc::physics_error);
  p = g1_battery();
  p.mass = 0.0;
  EXPECT_THROW(mujoco_robot{carrying(p)}, cvc::physics_error);
  p = g1_battery();
  p.half.y = -0.1;
  EXPECT_THROW(mujoco_robot{carrying(p)}, cvc::physics_error);
  p = g1_battery();
  p.half = {}; // a point mass is fine
  EXPECT_NO_THROW(mujoco_robot{carrying(p)});
}

// --- the walker ---------------------------------------------------------------------------------

// What the G1 draws from its battery (g1_power_model, docs/MUJOCO.md "Energy"): 5 s standing (the
// stand mode), marching in place at a zero command (without it, as before it), and walking at
// 0.8 m/s, each after 2 s to settle. Standing is the idle draw's fit to the 135 W Deniz et al.
// measured at a standing G1's battery; Unitree gives about 2 h on its 9000 mAh, 46.8 V battery
// (421 Wh), some 210 W on average. The books add up, line by line, and come back with a snapshot.
TEST(G1Walker, DrawsWhatAG1Draws) {
  NEED_WALKER();
  struct run {
    const char *what;
    bool stand;
    double vx;
    double watts = 0.0;
  };
  run runs[] = {{"standing", true, 0.0}, {"marching", false, 0.0}, {"walking 0.8 m/s", true, 0.8}};
  const double g = 9.81;
  for (run &r : runs) {
    g1_walker_options o = g1_on(nullptr);
    o.stand.enabled = r.stand;
    g1_walker g1(o);
    g1.set_command(r.vx, 0.0, 0.0);
    g1.step(100);
    ASSERT_FALSE(g1.fallen());
    const g1_energy a = g1.energy();
    const vec3 p0 = g1.pelvis_position();
    const g1_walker::snapshot mid = g1.save();
    double peak = 0.0;
    for (int k = 0; k < 250; ++k) {
      g1.step();
      peak = std::max(peak, g1.power());
    }
    ASSERT_FALSE(g1.fallen());
    const g1_energy b = g1.energy();
    const vec3 p1 = g1.pelvis_position();
    const double t = b.time - a.time, d = std::hypot(p1.x - p0.x, p1.y - p0.y);
    EXPECT_NEAR(t, 5.0, 1e-9);
    r.watts = (b.total() - a.total()) / t;
    const double motors = (b.motors - a.motors) / t, copper = (b.copper - a.copper) / t,
                 idle = (b.idle - a.idle) / t;
    EXPECT_NEAR(idle, g1.power_model().idle, 1e-9);
    EXPECT_NEAR(r.watts, motors + copper + idle, 1e-9);
    const double m = g1.robot().mass();
    std::printf("g1 power %-16s %6.1f W (motors %5.1f, copper %5.1f, idle %5.1f), peak %6.1f W, "
                "%.2f m in 5 s, %s%.2f h on 421 Wh\n",
                r.what, r.watts, motors, copper, idle, peak, d,
                d > 0.5
                    ? (std::string("cost of transport ") +
                       std::to_string((b.total() - a.total()) / (m * g * d)).substr(0, 4) + ", ")
                          .c_str()
                    : "",
                421.2 / r.watts);
    // The books are in the snapshot: back to the middle, the same 5 s books the same joules.
    g1.restore(mid);
    EXPECT_EQ(g1.energy().total(), a.total());
    g1.step(250);
    EXPECT_EQ(g1.energy().total(), b.total());
  }
  std::printf("g1 mass %.1f kg (the model's and its battery's)\n",
              g1_walker(g1_on(nullptr)).robot().mass());
  EXPECT_NEAR(runs[0].watts, 135.0, 5.0) << "the idle draw is fitted to 135 W standing";
  EXPECT_GT(runs[1].watts, runs[0].watts + 20.0) << "marching in place costs more than standing";
  EXPECT_GT(runs[2].watts, runs[1].watts) << "walking costs more than marching";
  // A reset begins the books again.
  g1_walker g1(g1_on(nullptr));
  g1.step(10);
  EXPECT_GT(g1.energy().total(), 0.0);
  g1.reset(0.0, 0.0, 0.0);
  EXPECT_EQ(g1.energy().total(), 0.0);
  EXPECT_EQ(g1.power(), 0.0);
  // A power model's numbers must be finite and >= 0.
  g1_walker_options bad = g1_on(nullptr);
  bad.power.idle = -1.0;
  EXPECT_THROW(g1_walker{bad}, cvc::physics_error);
  bad = g1_on(nullptr);
  bad.power.copper[3] = std::numeric_limits<double>::quiet_NaN();
  EXPECT_THROW(g1_walker{bad}, cvc::physics_error);
}

// At a zero command for 3 s from the start. It starts in the stand mode, so the policy never runs
// and its gait clock stays at zero: the servos hold the stand pose at the stand gains, and it
// settles within the first second and then stands still. (mjchar's numpy walker, which has no
// stand mode, marches in place and creeps 0.144 m in the same 3 s.)
TEST(G1Walker, StandsAtRest) {
  NEED_WALKER();
  g1_walker g1(g1_on(nullptr));
  const vec3 p0 = g1.pelvis_position();
  EXPECT_FALSE(g1.fallen());
  g1.step(100); // 2 s at a zero command
  EXPECT_TRUE(g1.standing());
  const std::int64_t gait = g1.controller().gait_periods();
  const vec3 p2 = g1.pelvis_position();
  g1.step(50); // and another second
  const vec3 p1 = g1.pelvis_position();
  const double moved = std::hypot(p1.x - p0.x, p1.y - p0.y);
  const double last = std::hypot(p1.x - p2.x, p1.y - p2.y);
  const vec3 v = g1.velocity();
  std::printf("g1 stand: pelvis %.4f m -> %.4f m, moved %.4f m in 3 s (%.4f m in the last 1 s), "
              "speed %.3f m/s, heading %.4f, stood after %lld periods\n",
              p0.z, p1.z, moved, last, std::hypot(v.x, v.y), g1.heading(),
              static_cast<long long>(gait));
  EXPECT_FALSE(g1.fallen());
  EXPECT_TRUE(g1.standing());
  EXPECT_EQ(g1.controller().gait_periods(), 0) << "the policy never ran";
  EXPECT_EQ(g1.controller().gait_periods(), gait);
  EXPECT_GT(p1.z, 0.70);
  EXPECT_LT(moved, 0.05);
  EXPECT_LT(last, 0.005);
  EXPECT_LT(std::abs(g1.heading()), 0.05);
  EXPECT_NEAR(g1.time(), 3.0, 1e-9);
  const g1_joints a = g1.joint_angles();
  for (int i = 0; i < g1_joint_count; ++i) // all held at the stand pose
    EXPECT_NEAR(a[i], g1_walk_policy::servo().pose[i], 0.1) << g1_joint_name(i);
  // At the stand gains.
  const walk_stand &st = g1.controller().stand_options();
  for (int i = 0; i < g1_leg_joint_count; ++i)
    EXPECT_EQ(g1.robot().kp(g1.robot().actuator(g1_joint_name(i))), st.kp[i % 6])
        << g1_joint_name(i);
}

// From standing it walks off when told, without falling, and stands again when told to stop:
// three times, forward, turning, and back and sideways. A stop waits for a calm moment in double
// support (the march chatters at 25 Hz), which comes within seconds; then it holds the stance, its
// feet flat.
TEST(G1Walker, WalksOffFromStandingAndStandsAgain) {
  NEED_WALKER();
  g1_walker g1(g1_on(nullptr));
  g1.step(150);
  ASSERT_TRUE(g1.standing());
  for (const vec3 &c : {vec3{0.5, 0.0, 0.0}, vec3{0.3, 0.0, 0.6}, vec3{-0.3, 0.2, 0.0}}) {
    const vec3 p0 = g1.pelvis_position();
    const double h0 = g1.heading();
    g1.set_command(c.x, c.y, c.z);
    g1.step(1);
    EXPECT_FALSE(g1.standing()) << "a command wakes it at the next period";
    g1.step(149); // 3 s
    ASSERT_FALSE(g1.fallen()) << "walking off at (" << c.x << ", " << c.y << ", " << c.z << ")";
    const vec3 p1 = g1.pelvis_position();
    const double went = std::hypot(p1.x - p0.x, p1.y - p0.y);
    const double turned = std::remainder(g1.heading() - h0, 2.0 * kPi);
    EXPECT_GT(went, 1.2 * std::hypot(c.x, c.y));
    if (c.z != 0.0)
      EXPECT_GT(turned * c.z, 0.0);
    g1.set_command(0.0, 0.0, 0.0);
    int periods = 0;
    while (!g1.standing() && periods < 300) {
      g1.step();
      ++periods;
      ASSERT_FALSE(g1.fallen()) << "stopping after (" << c.x << ", " << c.y << ", " << c.z << ")";
    }
    std::printf("g1 walk off (%+.1f, %+.1f, %+.1f): %.2f m and %+.2f rad in 3 s, standing again "
                "%.2f s after the stop\n",
                c.x, c.y, c.z, went, turned, periods * g1_walk_policy::control_period);
    EXPECT_TRUE(g1.standing()) << "within 6 s of the stop";
    for (int k = 0; k < 100; ++k) { // and 2 s on, still up
      g1.step();
      ASSERT_FALSE(g1.fallen());
    }
    // Its feet flat on the floor: each ankle's last link level within 3 degrees.
    for (const char *foot : {"left_ankle_roll_link", "right_ankle_roll_link"}) {
      const quat r = g1.robot().body_rotation(g1.robot().body(foot));
      EXPECT_GT(1.0 - 2.0 * (r.x * r.x + r.y * r.y), std::cos(3.0 * kPi / 180.0)) << foot;
    }
  }
}

// mjchar's tracking grid: 10 s each, the heading-frame velocity averaged over the last 6 s.
// The G1 weighs what Unitree gives (35 kg) with its battery in the torso (g1_battery), which the
// Menagerie's 33.341142 kg model leaves out; a battery of 0 kg leaves the model as it is. The
// battery rides with the torso (a body welded there) and touches nothing. The gait tests here
// (standing, walking, the 1 m/s run, turning, pushes, height fields, random commands) all carry it.
TEST(G1Walker, WeighsWhatAG1WithItsBatteryWeighs) {
  NEED_WALKER();
  g1_walker g1(g1_on(nullptr));
  EXPECT_NEAR(g1.robot().mass(), 35.0, 1e-9);
  const int battery = g1.robot().body("battery"), torso = g1.robot().body("torso_link");
  ASSERT_GE(battery, 0);
  ASSERT_GE(torso, 0);
  const vec3 d = g1.robot().body_position(battery) - g1.robot().body_position(torso);
  EXPECT_NEAR(std::sqrt(dot(d, d)), std::hypot(0.03, 0.15), 1e-6) << "where g1_battery() puts it";
  g1_walker_options bare = g1_on(nullptr);
  bare.battery.mass = 0.0;
  g1_walker plain(bare);
  EXPECT_NEAR(plain.robot().mass(), 35.0 - g1_battery().mass, 1e-9);
  EXPECT_LT(plain.robot().body("battery"), 0);
  // It stands on it: 5 s at rest, and the pelvis where the bare model's is (the policy's stance).
  g1.step(250);
  plain.step(250);
  ASSERT_FALSE(g1.fallen());
  EXPECT_TRUE(g1.standing());
  EXPECT_NEAR(g1.pelvis_position().z, plain.pelvis_position().z, 0.02);
}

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
// numpy walker survives from every direction, standing and walking at 0.5 m/s. At a zero command
// the walker is in its stand mode when pushed: the push wakes it, and the policy catches it.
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

// Rough ground (docs/MUJOCO.md, "Rough ground"): the rough-ground network (g1_network_rough())
// against unitree_rl_gym's on evaluate.py's courses, of 0.25 m cells (as it was trained on), at
// 0.6 m/s. The rough-ground one must cross each without a fall; unitree_rl_gym's, trained on flat
// ground, is shown beside it. Each crossing's energy comes from the walker's books
// (g1_power_unitree: motors, copper and idle) from the start to the far side, and its cost of
// transport is that over m g d.
TEST(G1Walker, CrossesRoughGroundWithTheRoughNetwork) {
  NEED_WALKER();
  struct item {
    const char *feature;
    double size;
  };
  const item items[] = {{"flat", 0.0},    {"bumps", 0.04}, {"waves", 0.1},  {"hill", 10.0},
                        {"valley", 10.0}, {"steps", 0.05}, {"blocks", 0.06}};
  const double vx = 0.6;
  int crossed[2] = {0, 0};
  for (const item &it : items) {
    const course c = rough_course(it.feature, it.size, 0.25);
    const g1_network *nets[2] = {&g1_network_rough(), &g1_network_rlgym()};
    crossing r[2];
    for (int n = 0; n < 2; ++n) {
      r[n] = cross(c, *nets[n], vx);
      crossed[n] += r[n].crossed;
      std::printf("g1 rough %-12s %-8s %s in %5.1f s, %5.2f m, %6.0f J, %5.1f W, cost of "
                  "transport %.2f\n",
                  c.name.c_str(), nets[n]->name,
                  r[n].crossed ? "crossed"
                  : r[n].fell  ? "FELL   "
                               : "stuck  ",
                  r[n].time, r[n].distance, r[n].joules, r[n].watts, r[n].cot);
    }
    EXPECT_TRUE(r[0].crossed) << "g1-rough on " << c.name;
    if (r[0].crossed)
      EXPECT_LT(r[0].cot, 2.0) << "g1-rough on " << c.name;
  }
  std::printf("g1 rough: g1-rough crossed %d of %zu courses, g1-rlgym %d\n", crossed[0],
              std::size(items), crossed[1]);
}

// Arm swing (g1_network_arms(); docs/MUJOCO.md, "Arm swing"): walking at 0.8 m/s on the floor,
// each arm swings against its own leg (the shoulder's pitch against the hip's, both about their
// means over 5 s, correlate below -0.5) by at least 0.05 rad (standard deviation), and the walk
// tracks as well as the rough-ground network's. What each draws and its cost of transport are
// printed. Stopped, it stands with its arms at their walking pose.
TEST(G1Walker, SwingsItsArmsWithTheArmsNetwork) {
  NEED_WALKER();
  struct run {
    const g1_network *net;
    double speed = 0.0, watts = 0.0, cot = 0.0, corr[2] = {0.0, 0.0}, swing[2] = {0.0, 0.0};
  };
  run runs[] = {{&g1_network_arms()}, {&g1_network_rough()}};
  const auto &arm = g1_walk_policy::arm_joints();
  for (run &r : runs) {
    g1_walker_options o = g1_on(nullptr);
    o.network = r.net;
    g1_walker g1(o);
    g1.set_command(0.8, 0.0, 0.0);
    g1.step(150);
    ASSERT_FALSE(g1.fallen()) << r.net->name;
    const g1_energy e0 = g1.energy();
    const vec3 p0 = g1.pelvis_position();
    std::vector<double> sp[2], hp[2];
    for (int k = 0; k < 250; ++k) {
      g1.step();
      ASSERT_FALSE(g1.fallen()) << r.net->name;
      const g1_joints q = g1.joint_angles();
      for (int f = 0; f < 2; ++f) {
        sp[f].push_back(q[arm[static_cast<std::size_t>(3 * f)]]);
        hp[f].push_back(q[6 * f]);
      }
    }
    const g1_energy e1 = g1.energy();
    const vec3 p1 = g1.pelvis_position();
    const double d = std::hypot(p1.x - p0.x, p1.y - p0.y), t = e1.time - e0.time;
    r.speed = d / t;
    r.watts = (e1.total() - e0.total()) / t;
    r.cot = (e1.total() - e0.total()) / (g1.robot().mass() * 9.81 * d);
    for (int f = 0; f < 2; ++f) {
      const std::size_t n = sp[f].size();
      double ms = 0.0, mh = 0.0;
      for (std::size_t i = 0; i < n; ++i) {
        ms += sp[f][i] / n;
        mh += hp[f][i] / n;
      }
      double ss = 0.0, hh = 0.0, sh = 0.0;
      for (std::size_t i = 0; i < n; ++i) {
        ss += (sp[f][i] - ms) * (sp[f][i] - ms);
        hh += (hp[f][i] - mh) * (hp[f][i] - mh);
        sh += (sp[f][i] - ms) * (hp[f][i] - mh);
      }
      r.swing[f] = std::sqrt(ss / n);
      r.corr[f] = ss > 0.0 && hh > 0.0 ? sh / std::sqrt(ss * hh) : 0.0;
    }
    std::printf("g1 arms %-8s 0.8 m/s: %.3f m/s, %5.1f W, cost of transport %.2f; shoulder pitch "
                "swing %.3f / %.3f rad, against the hip %+.2f / %+.2f\n",
                r.net->name, r.speed, r.watts, r.cot, r.swing[0], r.swing[1], r.corr[0], r.corr[1]);
    if (r.net == &g1_network_arms()) {
      // Stopped, it stands, its arms easing to their walking pose.
      g1.set_command(0.0, 0.0, 0.0);
      for (int k = 0; k < 400 && !(g1.standing() && g1.controller().stand_blend() >= 1.0); ++k)
        g1.step();
      EXPECT_TRUE(g1.standing());
      g1.step(50);
      const g1_joints q = g1.joint_angles();
      for (int k = 0; k < g1_walk_policy::arm_count; ++k)
        EXPECT_NEAR(q[arm[static_cast<std::size_t>(k)]],
                    g1_walk_policy::arm_pose()[static_cast<std::size_t>(k)], 0.1)
            << "arm joint " << k;
    }
  }
  for (int f = 0; f < 2; ++f) {
    EXPECT_LT(runs[0].corr[f], -0.5) << (f ? "right" : "left") << " arm against its leg";
    EXPECT_GT(runs[0].swing[f], 0.05) << (f ? "right" : "left") << " arm's swing";
  }
  EXPECT_NEAR(runs[0].speed, 0.8, 0.1);
  EXPECT_NEAR(runs[0].speed, runs[1].speed, 0.1);
}

// Getting up (getup_policy.h, g1_walker_options::getup; docs/MUJOCO.md, "Getting up"): a G1
// standing on the floor is knocked over by a 60 N s shove on the torso (0.1 s) from each of 8
// directions; with the get-up network it must be standing again (the walking controller back, in
// its stand mode) within 15 s of the shove, and then walk off at 0.5 m/s. The time from the fall to
// standing and what it drew getting up are printed. A snapshot taken while it gets up replays to
// the same bits, and a walker without the network lies where it fell.
TEST(G1Walker, GetsUpAfterAFall) {
  NEED_WALKER();
  g1_walker_options o = g1_on(nullptr);
  o.getup = &g1_network_getup();
  g1_walker g1(o);
  EXPECT_TRUE(g1.can_get_up());
  const int torso = g1.robot().body("torso_link");
  const double impulse = 60.0, duration = 0.1, f = impulse / duration;
  int up = 0;
  for (int i = 0; i < 8; ++i) {
    g1.reset(0.0, 0.0, 0.0);
    g1.step(100);
    ASSERT_TRUE(g1.standing());
    const double a = 2.0 * kPi * i / 8;
    g1.robot().apply_wrench(torso, {f * std::cos(a), f * std::sin(a), 0.0});
    g1.step(static_cast<int>(std::lround(duration / g1_walk_policy::control_period)));
    g1.robot().clear_wrenches();
    double fell_at = -1.0, stood_at = -1.0;
    g1_energy at_fall;
    for (int k = 0; k < 750 && stood_at < 0.0; ++k) {
      g1.step();
      if (fell_at < 0.0 && g1.getting_up()) {
        fell_at = g1.time();
        at_fall = g1.energy();
      }
      if (fell_at >= 0.0 && !g1.getting_up() && !g1.fallen())
        stood_at = g1.time();
    }
    const g1_energy e = g1.energy();
    const double t = stood_at - fell_at;
    std::printf("g1 getup shove %d (%3.0f deg): %s", i, 45.0 * i,
                fell_at < 0.0 ? "did not fall\n" : "");
    if (fell_at >= 0.0) {
      if (stood_at >= 0.0)
        std::printf("up %.2f s after the fall, %.0f J (%.0f W)\n", t, e.total() - at_fall.total(),
                    (e.total() - at_fall.total()) / t);
      else
        std::printf("still down after 15 s\n");
    }
    EXPECT_GE(fell_at, 0.0) << "a 60 N s shove knocks it over (" << i << ")";
    if (stood_at < 0.0)
      continue;
    ++up;
    // Standing again: the walking controller has it, and it walks off.
    g1.set_command(0.5, 0.0, 0.0);
    const vec3 p0 = g1.pelvis_position();
    bool fell = false;
    for (int k = 0; k < 150 && !fell; ++k) {
      g1.step();
      fell = g1.fallen();
    }
    const vec3 p1 = g1.pelvis_position();
    EXPECT_FALSE(fell) << "walking off after getting up (" << i << ")";
    EXPECT_GT(std::hypot(p1.x - p0.x, p1.y - p0.y), 0.8) << i;
  }
  std::printf("g1 getup: up again after %d of 8 shoves\n", up);
  EXPECT_EQ(up, 8);

  // A snapshot while it gets up replays to the bit.
  g1.reset(0.0, 0.0, 0.0);
  g1.step(100);
  g1.robot().apply_wrench(torso, {f, 0.0, 0.0});
  g1.step(5);
  g1.robot().clear_wrenches();
  for (int k = 0; k < 200 && !g1.getting_up(); ++k)
    g1.step();
  ASSERT_TRUE(g1.getting_up());
  g1.step(20);
  const g1_walker::snapshot mid = g1.save();
  const std::uint64_t d0 = g1.digest();
  g1.step(60);
  const std::uint64_t d1 = g1.digest();
  g1.restore(mid);
  EXPECT_EQ(g1.digest(), d0);
  g1.step(60);
  EXPECT_EQ(g1.digest(), d1);

  // Without the network it lies where it fell.
  g1_walker plain(g1_on(nullptr));
  EXPECT_FALSE(plain.can_get_up());
  plain.step(100);
  plain.robot().apply_wrench(plain.robot().body("torso_link"), {f, 0.0, 0.0});
  plain.step(5);
  plain.robot().clear_wrenches();
  plain.step(500);
  EXPECT_TRUE(plain.fallen());
  EXPECT_FALSE(plain.getting_up());
  // A bad settle time is refused.
  g1_walker_options bad = o;
  bad.getup_settle = -1.0;
  EXPECT_THROW(g1_walker{bad}, cvc::physics_error);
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

// The stand mode replays to the bit as walking does: a snapshot taken while standing, one taken
// mid-ease, and one taken walking just before a stop each give the same robot again, and a
// standing walker's snapshot restored into another walker stands on as it was.
TEST(G1Walker, StandingSnapshotsReplayToTheBit) {
  NEED_WALKER();
  g1_walker g1(g1_on(flat()));
  g1.set_command(0.4, 0.0, 0.0);
  g1.step(100);
  g1.set_command(0.0, 0.0, 0.0);
  std::vector<g1_walker::snapshot> saves;
  // Walking at the stop, quiet, easing, standing; then woken and walking.
  int k = 0;
  for (; k < 200 && !g1.standing(); ++k) {
    if (k % 7 == 0)
      saves.push_back(g1.save());
    g1.step();
  }
  ASSERT_TRUE(g1.standing());
  saves.push_back(g1.save()); // easing
  g1.step(5);
  saves.push_back(g1.save()); // easing still
  g1.step(40);
  saves.push_back(g1.save()); // standing
  const auto run = [&](g1_walker &g) {
    g.step(30);
    g.set_command(0.5, 0.0, 0.2);
    g.step(60);
    return g.digest();
  };
  for (std::size_t i = 0; i < saves.size(); ++i) {
    g1.restore(saves[i]);
    const std::uint64_t a = run(g1);
    g1.restore(saves[i]);
    EXPECT_EQ(run(g1), a) << "snapshot " << i;
    g1_walker other(g1_on(flat()));
    other.restore(saves[i]);
    EXPECT_EQ(run(other), a) << "snapshot " << i << " in another walker";
  }
}

// AdvanceInPieces through a stop, the stand and a wake: a 120 Hz holon's pieces take the walker
// through each to the bit.
TEST(G1Walker, AdvanceInPiecesThroughAStandIsStepToTheBit) {
  NEED_WALKER();
  g1_walker a(g1_on(nullptr)), b(g1_on(nullptr));
  const auto both = [&](double vx, double wz, int periods) {
    a.set_command(vx, 0.0, wz);
    b.set_command(vx, 0.0, wz);
    a.step(periods);
    for (int left = 10 * periods, i = 0; left > 0; ++i) {
      const int n = std::min(left, i % 6 == 5 ? 5 : 4);
      b.advance(n);
      left -= n;
    }
  };
  both(0.5, 0.0, 60);
  both(0.0, 0.0, 300); // it stops at a calm moment, within seconds
  EXPECT_TRUE(a.standing());
  EXPECT_TRUE(b.standing());
  EXPECT_EQ(a.digest(), b.digest());
  both(0.0, 0.5, 50);
  EXPECT_FALSE(b.standing());
  EXPECT_EQ(a.digest(), b.digest());
  EXPECT_EQ(a.steps(), b.steps());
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

// move_to on a standing walker (a reconcile while it stands): it stands on where it was put, as
// its unmoved twin does.
TEST(G1Walker, AStandingWalkerCarriedStandsOn) {
  NEED_WALKER();
  g1_walker a(g1_on(flat())), b(g1_on(flat()));
  for (g1_walker *g : {&a, &b})
    g->step(120);
  ASSERT_TRUE(a.standing());
  const vec3 p0 = a.pelvis_position();
  a.move_to(p0.x + 2.0, p0.y + 0.5, a.heading() + 1.0);
  EXPECT_TRUE(a.standing());
  const vec3 p1 = a.pelvis_position();
  a.step(100);
  b.step(100);
  EXPECT_TRUE(a.standing());
  EXPECT_TRUE(b.standing());
  const vec3 p2 = a.pelvis_position();
  EXPECT_LT(std::hypot(p2.x - p1.x, p2.y - p1.y), 0.01);
  double worst = 0.0;
  const g1_joints ja = a.joint_angles(), jb = b.joint_angles();
  for (std::size_t i = 0; i < ja.size(); ++i)
    worst = std::max(worst, std::fabs(ja[i] - jb[i]));
  EXPECT_LT(worst, 0.01);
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

// --- contact with the world (docs/MUJOCO.md, "Contact with the world", "Ground friction") ------

namespace {

double norm(const vec3 &v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
vec3 cross3(const vec3 &a, const vec3 &b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

// Flat ground of two surfaces: 1 west of x = edge, 2 from it on (each cell by its west side).
std::shared_ptr<cvc::height_field> two_surfaces(double edge, double half = 20.0,
                                                double cell = 0.5) {
  const int n = static_cast<int>(std::lround(2.0 * half / cell)) + 1;
  std::vector<float> h(static_cast<std::size_t>(n) * n, 0.0f);
  std::vector<cvc::face_material_t> cells(static_cast<std::size_t>(n - 1) * (n - 1));
  for (int r = 0; r < n - 1; ++r)
    for (int c = 0; c < n - 1; ++c)
      cells[static_cast<std::size_t>(r) * (n - 1) + c] = -half + cell * c >= edge - 1e-9 ? 2 : 1;
  return std::make_shared<cvc::height_field>(n, n, -half, -half, cell, cell, std::move(h),
                                             std::move(cells));
}

// A walker standing still for a second (the stand mode).
void settle(g1_walker &g1) {
  g1.set_command(0.0, 0.0, 0.0);
  g1.step(50);
}

// A box of SIZE half extents, weightless (nothing holds it up but its own flight), at P moving
// at V.
mujoco_slot flying_box(const vec3 &p, const vec3 &half, double mass, const vec3 &v) {
  mujoco_slot s;
  s.position = p;
  s.geoms[0].shape = mujoco_slot_shape::box;
  s.geoms[0].size = half;
  s.geoms[0].friction = 0.5;
  s.mass = mass;
  s.inertia = {mass * (half.y * half.y + half.z * half.z) / 3.0,
               mass * (half.x * half.x + half.z * half.z) / 3.0,
               mass * (half.x * half.x + half.y * half.y) / 3.0};
  s.velocity = v;
  s.weightless = true;
  return s;
}

} // namespace

// Slots left empty: the robot is the same robot (its nq, nv, mass and books are its own), and it
// walks as without them. Not to the bit: MuJoCo's solver scales its tolerance by the model's
// dofs and mean inertia, which the slots' parked bodies change, so the two runs part by
// rounding, and the policy keeps them together.
// A stand-in posed as a walking G1 is (g1_walker::pose, a client's for a peer's robot): every link
// where the robot's is, with the robot's apparent mass and inertia (they hang on the pose alone),
// and its velocity where the robot's moves with its pelvis alone (the stand-in's joints are at
// rest).
TEST(G1Contact, AStandInPosedAsAG1HasItsLinks) {
  NEED_WALKER();
  g1_walker g1(g1_on(nullptr));
  g1.set_command(0.5, 0.0, 0.3);
  for (int i = 0; i < 100; ++i) // 2 s, mid-stride
    g1.step();
  g1_walker stand_in(g1_on(nullptr));
  stand_in.pose(g1.pelvis_position(), g1.pelvis_rotation(), g1.joint_angles(),
                g1.robot().base_velocity());
  mujoco_robot &a = g1.robot(), &b = stand_in.robot();
  ASSERT_EQ(a.bodies(), b.bodies());
  const auto length = [](const vec3 &v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); };
  double where = 0.0, mass = 0.0, inertia = 0.0;
  int links = 0;
  for (int body = 1; body < a.bodies() - a.contact_slots(); ++body) {
    const mujoco_link x = a.link(body), y = b.link(body);
    where = std::max(where, length(x.position - y.position));
    mass = std::max(mass, std::fabs(x.mass - y.mass) / x.mass);
    if (x.inertia > 0.0)
      inertia = std::max(inertia, std::fabs(x.inertia - y.inertia) / x.inertia);
    EXPECT_EQ(x.geoms.size(), y.geoms.size());
    ++links;
  }
  std::printf("g1 stand-in: %d links, at most %.2e m from the robot's, apparent mass %.2e and "
              "inertia %.2e off (relative)\n",
              links, where, mass, inertia);
  EXPECT_LT(where, 1e-9);
  EXPECT_LT(mass, 1e-9);
  EXPECT_LT(inertia, 1e-9);
  EXPECT_LT(length(b.base_velocity() - a.base_velocity()), 1e-9) << "moving with the pelvis";
  EXPECT_LT(length(b.base_spin()), 1e-12) << "not turning";
  EXPECT_LT(length(stand_in.pelvis_position() - g1.pelvis_position()), 1e-12);
}

// Posed with the robot's spin and joint rates as well, the stand-in's links move as the robot's:
// each link's velocity and spin, its sweeping legs' too.
TEST(G1Contact, AStandInPosedWithItsRatesMovesAsTheRobot) {
  NEED_WALKER();
  g1_walker g1(g1_on(nullptr));
  g1.set_command(0.5, 0.0, 0.3);
  for (int i = 0; i < 100; ++i) // 2 s, mid-stride, turning
    g1.step();
  mujoco_robot &a = g1.robot();
  const std::vector<double> qv = a.qvel();
  g1_joints rates{};
  for (int i = 0; i < g1_joint_count; ++i)
    rates[i] = qv[static_cast<std::size_t>(a.actuator_qvel(a.actuator(g1_joint_name(i))))];
  g1_walker stand_in(g1_on(nullptr)), still(g1_on(nullptr));
  stand_in.pose(g1.pelvis_position(), g1.pelvis_rotation(), g1.joint_angles(), a.base_velocity(),
                a.base_spin(), &rates);
  still.pose(g1.pelvis_position(), g1.pelvis_rotation(), g1.joint_angles(), a.base_velocity());
  const auto length = [](const vec3 &v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); };
  double off = 0.0, still_off = 0.0, fastest = 0.0;
  for (int body = 1; body < a.bodies() - a.contact_slots(); ++body) {
    const mujoco_link x = a.link(body), y = stand_in.robot().link(body),
                      z = still.robot().link(body);
    off = std::max({off, length(x.velocity - y.velocity), length(x.spin - y.spin)});
    still_off = std::max(still_off, length(x.velocity - z.velocity));
    fastest = std::max(fastest, length(x.velocity));
  }
  std::printf("g1 stand-in with its rates: its links' velocities and spins at most %.2e off the "
              "robot's (%.3f m/s without the rates; the fastest link %.3f m/s)\n",
              off, still_off, fastest);
  EXPECT_LT(off, 1e-9);
  EXPECT_LT(length(stand_in.robot().base_spin() - a.base_spin()), 1e-9) << "turning as it turns";
  EXPECT_GT(still_off, 0.05) << "the rates matter mid-stride";
}

TEST(G1Contact, EmptySlotsLeaveTheWalkAsItWas) {
  NEED_WALKER();
  std::vector<vec3> path[2];
  double ms[2] = {0.0, 0.0};
  int nq[2], nv[2];
  double mass[2];
  for (int k = 0; k < 2; ++k) {
    g1_walker_options o = g1_on(nullptr);
    o.contact_slots = k ? 16 : 0;
    g1_walker g1(o);
    EXPECT_EQ(g1.robot().contact_slots(), o.contact_slots);
    nq[k] = g1.robot().nq();
    nv[k] = g1.robot().nv();
    mass[k] = g1.robot().mass();
    g1.set_command(0.5, 0.0, 0.2);
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 300; ++i) { // 6 s
      g1.step();
      path[k].push_back(g1.pelvis_position());
    }
    ms[k] =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() /
        3000.0;
    EXPECT_FALSE(g1.fallen());
  }
  double apart = 0.0;
  for (std::size_t i = 0; i < path[0].size(); ++i)
    apart = std::max(apart, norm(path[0][i] - path[1][i]));
  std::printf("g1 contact: 16 empty slots, 6 s walking: the pelvis %.2e m from the run without; "
              "%.4f ms a MuJoCo step without, %.4f with\n",
              apart, ms[0], ms[1]);
  EXPECT_EQ(nq[0], nq[1]);
  EXPECT_EQ(nv[0], nv[1]);
  EXPECT_DOUBLE_EQ(mass[0], mass[1]);
  EXPECT_LT(apart, 1e-3);
}

// A 5 kg box thrown at a standing G1's chest at 3 m/s: what the robot's contacts gave the box
// (slot_push) is the box's change of momentum (it is weightless and meets nothing else). Its
// restitution is 0, so its contacts give back the least the step leaves (mujoco_robot::
// least_restitution): it is stopped against the robot and goes on near the robot's speed, and the
// robot is pushed back.
TEST(G1Contact, ABoxThrownAtAG1IsStopped) {
  NEED_WALKER();
  g1_walker_options o = g1_on(nullptr);
  o.contact_slots = 4;
  g1_walker g1(o);
  settle(g1);
  mujoco_robot &r = g1.robot();
  const vec3 p0 = g1.pelvis_position();
  const double m = 5.0;
  const vec3 v0{-3.0, 0.0, 0.0};
  r.set_slot(2, flying_box({p0.x + 0.6, p0.y, p0.z + 0.35}, {0.1, 0.1, 0.1}, m, v0));
  EXPECT_TRUE(r.slot_active(2));
  EXPECT_FALSE(r.slot_active(0));
  g1.step(25); // 0.5 s
  const mujoco_slot_push push = r.slot_push(2);
  const mujoco_slot_state s = r.slot_state(2);
  const vec3 dp = (s.velocity - v0) * m;
  std::printf(
      "g1 contact: a 5 kg box at 3 m/s off the chest: %d contact steps, impulse (%.3f, %.3f, "
      "%.3f) N s, the box's momentum change (%.3f, %.3f, %.3f), peak %.0f N; the pelvis "
      "%.3f m back\n",
      push.contacts, push.impulse.x, push.impulse.y, push.impulse.z, dp.x, dp.y, dp.z,
      push.peak_force, p0.x - g1.pelvis_position().x);
  ASSERT_GT(push.contacts, 0);
  EXPECT_GT(push.impulse.x, 10.0) << "at least stopped: 15 N s";
  EXPECT_LT(norm(push.impulse - dp), 1e-6 * norm(dp) + 1e-9) << "its momentum is what it was given";
  EXPECT_LT(std::fabs(s.velocity.x), 0.5) << "stopped against the robot";
  EXPECT_GT(push.peak_force, 100.0);
  EXPECT_LT(g1.pelvis_position().x, p0.x - 0.01) << "and pushed the robot back";
  r.clear_slots();
  EXPECT_FALSE(r.slot_active(2));
}

// A frictionless car (1200 kg sliding at 6 m/s, its surface ice) into a standing G1: a slot geom
// under 0.02 friction slides without any (condim 1), as MuJoCo's pyramidal cone cannot be solved
// that narrow; the steps run, and the car gives the robot its momentum along its line only.
TEST(G1Contact, AFrictionlessCarHitsAG1) {
  NEED_WALKER();
  g1_walker_options o = g1_on(nullptr);
  o.contact_slots = 1;
  g1_walker g1(o);
  settle(g1);
  mujoco_robot &r = g1.robot();
  const vec3 p0 = g1.pelvis_position();
  mujoco_slot car = flying_box({p0.x - 1.4, p0.y, 0.6}, {1.0, 0.9, 0.6}, 1200.0, {6.0, 0.0, 0.0});
  car.geoms[0].friction = 0.0;
  car.ground = false; // sliding on ice: held up (weightless) rather than on MuJoCo's floor
  r.set_slot(0, car);
  ASSERT_NO_THROW(g1.step(15)); // 0.3 s
  const mujoco_slot_push push = r.slot_push(0);
  const mujoco_slot_state s = r.slot_state(0);
  std::printf("g1 contact: a frictionless 1200 kg car at 6 m/s: %.1f N s on it (%.1f across), peak "
              "%.0f N, now %.4f m/s; the pelvis thrown %.2f m\n",
              push.impulse.x, push.impulse.y, push.peak_force, s.velocity.x,
              g1.pelvis_position().x - p0.x);
  EXPECT_GT(push.contacts, 0);
  EXPECT_LT(push.impulse.x, -50.0) << "the robot's mass slowed it";
  EXPECT_GT(push.impulse.x, -2.0 * 35.0 * 6.0) << "no more than 35 kg bounced at 6 m/s";
  EXPECT_NEAR(s.velocity.x, 6.0 + push.impulse.x / 1200.0, 1e-6);
  EXPECT_GT(g1.pelvis_position().x - p0.x, 0.5) << "thrown ahead of it";
}

// A slot without mass is a kinematic body: it goes on at its velocity whatever it meets, and
// pushes the robot out of its way.
TEST(G1Contact, AKinematicSlotDoesNotGive) {
  NEED_WALKER();
  g1_walker_options o = g1_on(nullptr);
  o.contact_slots = 1;
  g1_walker g1(o);
  settle(g1);
  mujoco_robot &r = g1.robot();
  const vec3 p0 = g1.pelvis_position();
  mujoco_slot wall = flying_box({p0.x + 0.5, p0.y, 0.6}, {0.05, 1.0, 0.6}, 0.0, {-0.5, 0.0, 0.0});
  wall.ground = false; // its foot on the floor: through it, as a kinematic body goes
  r.set_slot(0, wall);
  g1.step(50); // 1 s
  const mujoco_slot_state s = r.slot_state(0);
  std::printf("g1 contact: a kinematic wall at 0.5 m/s: it went %.4f m at %.5f m/s; the pelvis "
              "%.3f m back, impulse %.1f N s\n",
              p0.x + 0.5 - s.position.x, -s.velocity.x, p0.x - g1.pelvis_position().x,
              r.slot_push(0).impulse.x);
  EXPECT_NEAR(s.position.x, p0.x + 0.5 - 0.5, 1e-3);
  EXPECT_NEAR(s.velocity.x, -0.5, 1e-4);
  EXPECT_GT(r.slot_push(0).contacts, 0);
  EXPECT_LT(g1.pelvis_position().x, p0.x - 0.1) << "the robot moved out of its way";
}

// The ground's friction is the cell's under each geom: a table by surface id, read where each
// collision geom's centre is; NaN (or a surface past the table) keeps the model's own.
TEST(G1Contact, TheGroundFrictionIsTheCellsUnderEachGeom) {
  NEED_WALKER();
  g1_walker g1(g1_on(two_surfaces(1.0)));
  mujoco_robot &r = g1.robot();
  EXPECT_TRUE(r.ground_friction().empty());
  EXPECT_TRUE(std::isnan(r.ground_friction_at(0.0, 0.0)));
  const double nan = std::numeric_limits<double>::quiet_NaN();
  r.set_ground_friction({nan, 0.9, 0.05});
  EXPECT_DOUBLE_EQ(r.ground_friction_at(0.2, 0.0), 0.9);
  EXPECT_DOUBLE_EQ(r.ground_friction_at(1.2, -3.0), 0.05);
  EXPECT_TRUE(std::isnan(r.ground_friction_at(100.0, 0.0))) << "off the grid: surface 0";
  r.set_ground_friction({nan, 0.9});
  EXPECT_TRUE(std::isnan(r.ground_friction_at(1.2, 0.0))) << "past the table: the model's";
  EXPECT_THROW(r.set_ground_friction({0.5, -0.1}), cvc::physics_error);
  EXPECT_THROW(r.set_ground_friction({std::numeric_limits<double>::infinity()}),
               cvc::physics_error);
  r.set_ground_friction({});
  EXPECT_TRUE(std::isnan(r.ground_friction_at(0.2, 0.0)));
}

// A G1 walks east at 0.5 m/s from a cell of friction 0.9 (asphalt) onto ones of 0.08 (ice), and
// the feet's contacts obey Coulomb's law on each: the friction force within mu times the normal
// force of the cell under the foot, sliding at the limit. On the ice the feet slide where on
// asphalt they hold, and the robot slips.
TEST(G1Contact, AG1SlipsWhereTheGroundIsIce) {
  NEED_WALKER();
  struct tally {
    int contacts = 0, at_limit = 0, sliding = 0;
    double worst = 0.0;         // the largest |F_t| / (mu F_n)
    double slip = 0.0;          // the mean sliding speed of a loaded contact (m/s)
    double sliding_ratio = 0.0; // the mean |F_t| / (mu F_n) of the sliding ones
  };
  struct outcome {
    tally grip, ice;
    bool fell = false;
    double reached = 0.0;
  };
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const auto walk = [&](double mu_east) {
    g1_walker g1(g1_on(two_surfaces(1.0)));
    mujoco_robot &r = g1.robot();
    r.set_ground_friction({nan, 0.9, mu_east});
    settle(g1);
    g1.set_command(0.5, 0.0, 0.0);
    const int feet[2] = {r.body("left_ankle_roll_link"), r.body("right_ankle_roll_link")};
    outcome out;
    for (int i = 0; i < 3500 && !out.fell; ++i) { // 7 s
      g1.advance(1);
      out.fell = g1.fallen();
      out.reached = std::max(out.reached, g1.pelvis_position().x);
      for (const mujoco_contact &c : r.contacts()) {
        const int side = c.body[0] == 0 ? 1 : c.body[1] == 0 ? 0 : -1;
        if (side < 0)
          continue;
        const int b = c.body[side];
        if (b != feet[0] && b != feet[1])
          continue;
        const double fn = c.force.x * c.normal.x + c.force.y * c.normal.y + c.force.z * c.normal.z;
        if (!(fn > 5.0) || std::fabs(c.position.x - 1.0) < 0.03)
          continue;
        const vec3 ft = c.force - c.normal * fn;
        const double mu = r.ground_friction_at(c.position.x, c.position.y);
        const double ratio = norm(ft) / (mu * std::fabs(fn));
        const mujoco_link l = r.link(b);
        vec3 v = l.velocity + cross3(l.spin, c.position - l.com);
        v = v - c.normal * (v.x * c.normal.x + v.y * c.normal.y + v.z * c.normal.z);
        tally &t = c.position.x < 1.0 ? out.grip : out.ice;
        ++t.contacts;
        t.worst = std::max(t.worst, ratio);
        if (ratio > 0.98)
          ++t.at_limit;
        t.slip += norm(v);
        if (norm(v) > 0.05) {
          ++t.sliding;
          t.sliding_ratio += ratio;
        }
      }
    }
    for (tally *t : {&out.grip, &out.ice}) {
      if (t->contacts)
        t->slip /= t->contacts;
      if (t->sliding)
        t->sliding_ratio /= t->sliding;
    }
    return out;
  };
  const outcome asphalt = walk(0.9), ice = walk(0.08);
  const auto say = [](const char *run, const char *where, const tally &t) {
    std::printf("g1 friction: %s, on %s: %d loaded foot contacts, %.1f%% at mu F_n, worst |F_t| = "
                "%.4f mu F_n, mean slip %.4f m/s, %d sliding over 5 cm/s at %.3f mu F_n\n",
                run, where, t.contacts, t.contacts ? 100.0 * t.at_limit / t.contacts : 0.0, t.worst,
                t.slip, t.sliding, t.sliding_ratio);
  };
  say("asphalt all the way", "asphalt", asphalt.grip);
  say("asphalt all the way", "asphalt east", asphalt.ice);
  say("onto ice", "asphalt", ice.grip);
  say("onto ice", "ice", ice.ice);
  std::printf("g1 friction: asphalt all the way: %.2f m%s; onto ice: %.2f m%s\n", asphalt.reached,
              asphalt.fell ? ", fell" : "", ice.reached, ice.fell ? ", fell" : "");
  EXPECT_FALSE(asphalt.fell);
  EXPECT_GT(asphalt.reached, 3.0);
  ASSERT_GT(ice.ice.contacts, 20) << "it got onto the ice";
  for (const tally *t : {&asphalt.grip, &asphalt.ice, &ice.grip, &ice.ice})
    EXPECT_LE(t->worst, 1.0 + 1e-6) << "Coulomb: |F_t| <= mu F_n";
  EXPECT_GT(ice.ice.sliding_ratio, 0.95) << "a sliding foot is at the limit";
  EXPECT_GT(ice.ice.slip, 3.0 * asphalt.ice.slip) << "it slips on the ice";
  const auto limit = [](const tally &t) {
    return t.contacts ? static_cast<double>(t.at_limit) / t.contacts : 0.0;
  };
  EXPECT_GT(limit(ice.ice), 2.0 * limit(asphalt.ice) + 0.05) << "its feet at the limit far more";
}

// What the slots cost a step: standing, with none, with 16 empty, and with 8 boxes about its
// feet in them (each resting on the ground, 4 touching a foot).
TEST(G1Contact, WhatTheSlotsCostAStep) {
  NEED_WALKER();
  const auto stand = [](int slots, int boxes) {
    g1_walker_options o = g1_on(nullptr);
    o.contact_slots = slots;
    g1_walker g1(o);
    settle(g1);
    mujoco_robot &r = g1.robot();
    const vec3 p = g1.pelvis_position();
    for (int k = 0; k < boxes; ++k) {
      const double a = 2.0 * kPi * k / boxes;
      const double d = k % 2 ? 0.6 : 0.25;
      mujoco_slot s = flying_box({p.x + d * std::cos(a), p.y + d * std::sin(a), 0.08},
                                 {0.08, 0.08, 0.08}, 3.0, {});
      s.weightless = false;
      r.set_slot(k, s);
    }
    const auto t0 = std::chrono::steady_clock::now();
    g1.step(100); // 2 s
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() /
        1000.0;
    return std::make_pair(ms, static_cast<int>(r.contacts().size()));
  };
  const auto none = stand(0, 0), empty = stand(16, 0), eight = stand(16, 8);
  std::printf("g1 contact cost, standing: %.4f ms a MuJoCo step without slots (%d contacts), "
              "%.4f with 16 empty, %.4f with 8 boxes about its feet (%d contacts)\n",
              none.first, none.second, empty.first, eight.first, eight.second);
  EXPECT_GT(eight.second, none.second) << "the boxes touch the ground and the feet";
}
