/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The Go2 lab (docs/MUJOCO.md, "The Go2 lab"; docs/LEGGED_POLICY.md):
// - LeggedPolicy: the checkpoint format and its evaluator, against torch's outputs for the
//   converter's fixtures (tools/legged_policies, data/legged_policies): an MLP with a
//   normalizer, a 2-layer LSTM, a GRU. No MuJoCo needed.
// - Go2Leg: the leg kinematics the stand-in trot uses, round trip, and against MuJoCo's Go2.
// - Go2Lab: the Go2 in MuJoCo under the stand-in: it stands, it tracks velocity commands, it
//   recovers from pushes (N newtons for T ms), its energy books and cost of transport, snapshots,
//   driving the joints directly, and a converted policy driving it.
// - LeggedPlant: nav's agents on Go2s (plant_host "legged:go2").
//
// CVC_LEGGED_MEASURE=1 also runs Go2Lab.MeasurePushLimits: the push-recovery table (the largest
// push it recovers from, by direction and duration) and the timings docs/MUJOCO.md quotes.

#include <algorithm>
#include <array>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/exception.h>
#include <cvc/geometry/height_field.h>
#include <cvc/nav/coef_mlp.h>
#include <cvc/nav/sim_world.h>
#include <cvc/physics/go2_gait.h>
#include <cvc/physics/legged_plant.h>
#include <cvc/physics/legged_policy.h>
#include <cvc/physics/legged_robot.h>
#include <cvc/physics/plant_host.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace cvc::physics;

namespace {

std::filesystem::path data_dir() {
  return std::filesystem::path(__FILE__).parent_path() / "data" / "legged_policies";
}

std::string go2_scene() { return std::string(CVC_MUJOCO_MENAGERIE_DIR) + "/unitree_go2/scene.xml"; }

#define REQUIRE_MUJOCO()                                                                           \
  if (!legged_robot::available())                                                                  \
  GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)"

// expected.json: the inputs, and torch's actions per network.
struct expected_t {
  std::vector<std::vector<double>> inputs;
  std::map<std::string, std::vector<std::vector<double>>> outputs;
};

std::vector<std::vector<double>> rows_of(const boost::property_tree::ptree &t) {
  std::vector<std::vector<double>> out;
  for (const auto &r : t) {
    std::vector<double> row;
    for (const auto &v : r.second)
      row.push_back(v.second.get_value<double>());
    out.push_back(row);
  }
  return out;
}

expected_t read_expected() {
  boost::property_tree::ptree t;
  boost::property_tree::read_json((data_dir() / "expected.json").string(), t);
  expected_t e;
  e.inputs = rows_of(t.get_child("inputs"));
  for (const char *n : {"mlp", "lstm", "gru"})
    e.outputs[n] = rows_of(t.get_child(n));
  return e;
}

double max_error(const std::vector<double> &a, const std::vector<double> &b) {
  double m = 0.0;
  for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i)
    m = std::max(m, std::fabs(a[i] - b[i]));
  return a.size() == b.size() ? m : 1e9;
}

std::string slurp(const std::filesystem::path &p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream s;
  s << f.rdbuf();
  std::string t = s.str(); // as written, LF (a CRLF checkout too)
  t.erase(std::remove(t.begin(), t.end(), '\r'), t.end());
  return t;
}

legged_robot_options go2_options() {
  legged_robot_options o;
  o.model = go2_scene();
  return o;
}

std::shared_ptr<const legged_controller> gait(const go2_gait_options &g) {
  return std::make_shared<go2_gait_controller>(g);
}

// One push trial: stand 1 s, push the base with `force` for `ms`, watch 3 s.
struct push_result {
  bool fell = false;
  bool stumbled = false; // a thigh or shin touched the ground on the way
  double min_up = 1.0, up = 1.0, height = 0.0, drift = 0.0;
  bool recovered() const { return !fell && up > 0.9 && height > 0.2; }
};

push_result push_trial(const vec3 &force, double ms, bool stepping = true) {
  go2_gait_options g;
  g.stepping = stepping;
  legged_robot_options o = go2_options();
  o.controller = gait(g);
  legged_robot r(o);
  r.step(50);
  const vec3 p0 = r.base_position();
  r.push(r.base(), force, {}, ms / 1000.0);
  push_result out;
  for (int k = 0; k < 150; ++k) {
    r.step();
    out.min_up = std::min(out.min_up, r.up_z());
    if (r.fallen())
      out.fell = true;
    if (r.body_contacts() > 0)
      out.stumbled = true;
  }
  out.up = r.up_z();
  out.height = r.base_height();
  const vec3 p = r.base_position();
  out.drift = std::hypot(p.x - p0.x, p.y - p0.y);
  return out;
}

} // namespace

// --- the checkpoint format -----------------------------------------------------------------------

// The converter's three fixtures compute torch's actions: float32 weights, float64 sums; the
// recurrent ones carry their memory from step to step.
TEST(LeggedPolicy, MatchesTorch) {
  const expected_t e = read_expected();
  for (const char *n : {"mlp", "lstm", "gru"}) {
    const legged_policy_file f =
        read_legged_policy((data_dir() / (std::string(n) + ".json")).string());
    policy_net net(f.network);
    EXPECT_EQ(net.recurrent(), std::string(n) != "mlp") << n;
    double worst = 0.0;
    for (std::size_t s = 0; s < e.inputs.size(); ++s)
      worst = std::max(worst, max_error(net.forward(e.inputs[s]), e.outputs.at(n)[s]));
    std::printf("  %s: torch's actions over %zu steps, max error %.2e\n", n, e.inputs.size(),
                worst);
    EXPECT_LT(worst, 2e-5) << n;
    net.reset();
    EXPECT_LT(max_error(net.forward(e.inputs[0]), e.outputs.at(n)[0]), 2e-5)
        << n << ": reset() forgets the memory";
  }
}

// What legged_policy_json writes parses back to the same policy, bit for bit.
TEST(LeggedPolicy, RoundTrips) {
  const expected_t e = read_expected();
  for (const char *n : {"mlp", "lstm", "gru"}) {
    const legged_policy_file a =
        read_legged_policy((data_dir() / (std::string(n) + ".json")).string());
    const legged_policy_file b = parse_legged_policy(legged_policy_json(a));
    EXPECT_EQ(b.spec.joints, a.spec.joints);
    EXPECT_EQ(b.spec.default_pose, a.spec.default_pose);
    EXPECT_EQ(b.spec.observation_size(), a.spec.observation_size());
    EXPECT_EQ(b.spec.observation_size(), 48);
    policy_net x(a.network), y(b.network);
    EXPECT_EQ(x.digest(), y.digest()) << n;
    for (const std::vector<double> &in : e.inputs)
      EXPECT_EQ(x.forward(in), y.forward(in)) << n;
  }
}

// A file that does not fit together is refused with what is wrong.
TEST(LeggedPolicy, RefusesFilesThatDoNotFit) {
  const std::string good = slurp(data_dir() / "mlp.json");
  EXPECT_NO_THROW(parse_legged_policy(good));
  auto refused = [&](const std::string &from, const std::string &to, const std::string &why) {
    std::string s = good;
    const std::size_t at = s.find(from);
    ASSERT_NE(at, std::string::npos) << from;
    s.replace(at, from.size(), to);
    try {
      parse_legged_policy(s);
      ADD_FAILURE() << "accepted: " << why;
    } catch (const cvc::physics_error &x) {
      std::printf("  refused (%s): %s\n", why.c_str(), x.what());
    }
  };
  refused("cvc-legged-policy/1", "cvc-legged-policy/9", "an unknown format");
  refused("\"name\": \"joint_vel\"", "\"name\": \"joint_velocity\"", "an unknown term");
  refused("\"name\": \"last_action\"", "\"name\": \"base_height\"", "48 inputs, 37 terms");
  refused("\"inputs\": 48", "\"inputs\": 47", "a network of the wrong size");
  refused("\"kp\": [\n   20.0\n  ]", "\"kp\": [20.0, 20.0]", "two gains for twelve joints");
}

// The controller: the observation as the spec builds it, and targets = pose + scale x action.
TEST(LeggedPolicy, ControllerMapsTheSpec) {
  legged_policy_controller c(read_legged_policy((data_dir() / "mlp.json").string()));
  EXPECT_EQ(c.joints().size(), 12u);
  EXPECT_EQ(c.joints()[0], "FL_hip_joint");
  EXPECT_DOUBLE_EQ(c.control_period(), 0.02);
  EXPECT_EQ(c.set_command(3.0, 0.0, 0.5).x, 1.0) << "clipped to the spec's range";
  legged_observation o;
  o.base_position = {0, 0, 0.3};
  o.q = c.file().spec.default_pose;
  o.dq.assign(12, 0.0);
  o.feet_down.assign(4, 1);
  const std::vector<double> x = c.observe(o);
  ASSERT_EQ(x.size(), 48u);
  EXPECT_DOUBLE_EQ(x[6], 0.0);
  EXPECT_DOUBLE_EQ(x[8], -1.0) << "projected gravity, upright";
  EXPECT_DOUBLE_EQ(x[9], 2.0) << "the command, scaled by 2";
  EXPECT_DOUBLE_EQ(x[11], 0.125) << "the yaw command, scaled by 0.25";
  policy_net net(c.file().network);
  const std::vector<double> a = net.forward(x);
  const std::vector<double> u = c.control(o);
  ASSERT_EQ(u.size(), 12u);
  for (int i = 0; i < 12; ++i) {
    const double ai = std::min(100.0, std::max(-100.0, a[i]));
    EXPECT_NEAR(u[i], c.file().spec.default_pose[i] + 0.25 * ai, 1e-12) << i;
    EXPECT_NEAR(c.last_action()[i], ai, 1e-12);
  }
}

// --- the leg ---------------------------------------------------------------------------------

TEST(Go2Leg, InverseOfForward) {
  double worst = 0.0;
  for (int leg = 0; leg < go2_leg_count; ++leg)
    for (double h : {-0.4, 0.0, 0.3})
      for (double t : {0.3, 0.9, 1.6})
        for (double k : {-2.4, -1.8, -1.0}) {
          const std::array<double, 3> q{h, t, k};
          const std::array<double, 3> back = go2_leg_ik(leg, go2_leg_fk(leg, q));
          for (int j = 0; j < 3; ++j)
            worst = std::max(worst, std::fabs(back[j] - q[j]));
        }
  EXPECT_LT(worst, 1e-9);
}

// The kinematics put each foot where MuJoCo's Go2 has it.
TEST(Go2Leg, MatchesMuJoCo) {
  REQUIRE_MUJOCO();
  mujoco_robot_options o;
  o.model = go2_scene();
  o.keyframe = "home";
  mujoco_robot r(o);
  std::vector<double> q(12);
  for (int l = 0; l < 4; ++l) {
    q[3 * l] = 0.2 * (l % 2 ? -1 : 1);
    q[3 * l + 1] = 0.7 + 0.1 * l;
    q[3 * l + 2] = -1.6 - 0.05 * l;
  }
  // The angles into the snapshot's qpos (MuJoCo's integration state: time, then qpos).
  mujoco_snapshot s = r.save();
  for (int j = 0; j < 12; ++j) {
    std::string a = go2_joint_name(j);
    a.resize(a.size() - std::string("_joint").size());
    s.state[1 + static_cast<std::size_t>(r.actuator_qpos(r.actuator(a)))] = q[j];
  }
  r.restore(s);
  double worst = 0.0;
  const vec3 base = r.body_position(r.body("base"));
  const quat rot = r.body_rotation(r.body("base"));
  for (int l = 0; l < 4; ++l) {
    const vec3 want = go2_leg_fk(l, {q[3 * l], q[3 * l + 1], q[3 * l + 2]});
    const vec3 w = r.geom_position(r.geom(go2_foot_name(l)));
    // into the base frame
    const vec3 d = w - base;
    const quat c{rot.w, -rot.x, -rot.y, -rot.z};
    const vec3 u{c.x, c.y, c.z};
    const vec3 t{2 * (u.y * d.z - u.z * d.y), 2 * (u.z * d.x - u.x * d.z),
                 2 * (u.x * d.y - u.y * d.x)};
    const vec3 got{d.x + c.w * t.x + (u.y * t.z - u.z * t.y),
                   d.y + c.w * t.y + (u.z * t.x - u.x * t.z),
                   d.z + c.w * t.z + (u.x * t.y - u.y * t.x)};
    worst = std::max(
        {worst, std::fabs(got.x - want.x), std::fabs(got.y - want.y), std::fabs(got.z - want.z)});
  }
  std::printf("  feet vs MuJoCo: %.2e m\n", worst);
  EXPECT_LT(worst, 1e-6);
}

// --- the Go2 under the stand-in
// -------------------------------------------------------------------

TEST(Go2Lab, Stands) {
  REQUIRE_MUJOCO();
  legged_robot go2(go2_options());
  EXPECT_EQ(go2.joints(), 12);
  EXPECT_EQ(go2.controller().name(), "go2-gait");
  EXPECT_EQ(go2.controller().servo().damping, std::vector<double>(12, 0.0))
      << "Unitree's joint damping, not the Menagerie's 2 N m s/rad";
  EXPECT_NEAR(go2.mass(), 15.206, 0.01);
  go2.step(100);
  const std::vector<legged_foot> feet = go2.feet();
  double fz = 0.0;
  int down = 0;
  for (const legged_foot &f : feet) {
    fz += f.force.z;
    down += f.down ? 1 : 0;
  }
  std::printf("  standing 2 s: height %.3f m, up %.4f, feet down %d, ground force %.1f N "
              "(m g %.1f N)\n",
              go2.base_height(), go2.up_z(), down, fz, go2.mass() * 9.80665);
  EXPECT_NEAR(go2.base_height(), 0.26, 0.02);
  EXPECT_GT(go2.up_z(), 0.995);
  EXPECT_EQ(down, 4);
  EXPECT_NEAR(fz, go2.mass() * 9.80665, 0.05 * go2.mass() * 9.80665);
  EXPECT_FALSE(go2.fallen());
  EXPECT_TRUE(go2.controller().standing());
  const vec3 v = go2.heading_velocity();
  EXPECT_LT(std::hypot(v.x, v.y), 0.02);
}

// The trot tracks its commands: forward, backward, turning, and an arc.
TEST(Go2Lab, TracksVelocity) {
  REQUIRE_MUJOCO();
  struct cmd_t {
    double vx, vy, wz;
  };
  for (const cmd_t c : {cmd_t{0.4, 0, 0}, cmd_t{-0.3, 0, 0}, cmd_t{0, 0, 1.0}, cmd_t{0.3, 0, 0.5},
                        cmd_t{0, 0.2, 0}}) {
    legged_robot go2(go2_options());
    go2.step(25);
    go2.set_command(c.vx, c.vy, c.wz);
    go2.step(150); // the ramp and the settling
    vec3 mean;
    double min_up = 1.0;
    for (int k = 0; k < 100; ++k) {
      go2.step();
      const vec3 v = go2.heading_velocity();
      mean = mean + v * 0.01;
      min_up = std::min(min_up, go2.up_z());
    }
    std::printf("  command (%.1f, %.1f, %.1f): mean (%.3f, %.3f, %.3f) over 2 s, min up %.3f\n",
                c.vx, c.vy, c.wz, mean.x, mean.y, mean.z, min_up);
    EXPECT_NEAR(mean.x, c.vx, 0.08);
    EXPECT_NEAR(mean.y, c.vy, 0.08);
    EXPECT_NEAR(mean.z, c.wz, 0.12);
    EXPECT_GT(min_up, 0.9);
    EXPECT_FALSE(go2.fallen());
  }
}

// Push the standing Go2 with N newtons for T ms: it recovers (catching itself with steps), and a
// push past its limits fells it. The pushes are inside the table's limits (docs/MUJOCO.md); the
// 250 N backward one makes it stumble, a thigh or shin down, which is not a fall.
TEST(Go2Lab, RecoversFromPushes) {
  REQUIRE_MUJOCO();
  struct push_t {
    const char *what;
    vec3 force;
    double ms;
    bool stumbles;
  };
  for (const push_t &p : {push_t{"150 N left, 100 ms", {0, 150, 0}, 100, false},
                          push_t{"150 N right, 100 ms", {0, -150, 0}, 100, false},
                          push_t{"175 N forward, 100 ms", {175, 0, 0}, 100, false},
                          push_t{"250 N backward, 100 ms", {-250, 0, 0}, 100, true},
                          push_t{"60 N left, 500 ms", {0, 60, 0}, 500, false}}) {
    const push_result r = push_trial(p.force, p.ms);
    std::printf("  %-24s recovered %d: min up %.3f, up %.3f, height %.3f, drift %.2f m%s\n", p.what,
                r.recovered(), r.min_up, r.up, r.height, r.drift, r.stumbled ? ", stumbled" : "");
    EXPECT_TRUE(r.recovered()) << p.what;
    if (p.stumbles)
      EXPECT_TRUE(r.stumbled) << p.what << ": a leg touched down, and it still recovered";
  }
  const push_result over = push_trial({0, 600, 0}, 100);
  std::printf("  %-24s fell %d\n", "600 N left, 100 ms", over.fell);
  EXPECT_TRUE(over.fell) << "a push past the limit fells it";
}

// What the motors draw standing and trotting; the cost of transport.
TEST(Go2Lab, Energy) {
  REQUIRE_MUJOCO();
  legged_robot go2(go2_options());
  go2.step(50);
  const legged_energy e0 = go2.energy();
  go2.step(100);
  const legged_energy e1 = go2.energy();
  const double t = e1.time - e0.time;
  const double stand = (e1.total() - e0.total()) / t;
  const double stand_motor = (e1.motors + e1.copper - e0.motors - e0.copper) / t;
  go2.set_command(0.5, 0.0, 0.0);
  go2.step(150);
  const legged_energy e2 = go2.energy();
  const double d0 = go2.distance();
  go2.step(250);
  const legged_energy e3 = go2.energy();
  const double d = go2.distance() - d0, tt = e3.time - e2.time;
  const double trot = (e3.total() - e2.total()) / tt;
  const double trot_motor = (e3.motors + e3.copper - e2.motors - e2.copper) / tt;
  const double cot = (e3.total() - e2.total()) / (go2.mass() * 9.80665 * d);
  const double cot_motor =
      (e3.motors + e3.copper - e2.motors - e2.copper) / (go2.mass() * 9.80665 * d);
  std::printf("  standing: %.1f W (motors and copper %.1f W, idle %.1f W)\n", stand, stand_motor,
              go2.power_model().idle);
  std::printf("  trotting 0.5 m/s: %.1f W (motors and copper %.1f W: mechanical %.1f, copper "
              "%.1f), %.2f m in %.1f s, cost of transport %.2f (motors and copper %.2f)\n",
              trot, trot_motor, (e3.motors - e2.motors) / tt, (e3.copper - e2.copper) / tt, d, tt,
              cot, cot_motor);
  std::printf("  whole run: cost of transport %.2f\n", go2.cost_of_transport());
  EXPECT_NEAR(stand - stand_motor, go2.power_model().idle, 1e-6);
  const double hours = 236.8 / (0.5 * (stand + trot)); // the idle's fit (docs/MUJOCO.md)
  std::printf("  an hour half standing, half trotting: the 236.8 Wh battery lasts %.2f h\n", hours);
  EXPECT_NEAR(hours, 1.5, 0.1);
  EXPECT_GT(stand_motor, 1.0) << "holding its weight costs copper";
  EXPECT_LT(stand_motor, 60.0);
  EXPECT_GT(trot_motor, stand_motor);
  EXPECT_GT(d, 0.4 * tt);
  EXPECT_GT(cot, 0.2);
  EXPECT_LT(cot, 5.0);
  EXPECT_TRUE(std::isinf(legged_robot(go2_options()).cost_of_transport()));
}

// A snapshot restores the run bit for bit, pushes and controller included.
TEST(Go2Lab, SnapshotsReplay) {
  REQUIRE_MUJOCO();
  legged_robot go2(go2_options());
  go2.step(30);
  go2.set_command(0.3, 0.0, 0.2);
  go2.push_at(go2.base(), {0, 80, 0}, go2.base_position() + vec3{0.1, 0, 0.05}, 0.2);
  const legged_robot::snapshot s = go2.save();
  const std::uint64_t d0 = go2.digest();
  go2.step(60);
  const std::uint64_t a = go2.digest();
  const double e = go2.energy().total();
  go2.restore(s);
  EXPECT_EQ(go2.digest(), d0);
  go2.step(60);
  EXPECT_EQ(go2.digest(), a);
  EXPECT_EQ(go2.energy().total(), e);
  legged_robot other(go2_options());
  other.step(30);
  other.set_command(0.3, 0.0, 0.2);
  other.push_at(other.base(), {0, 80, 0}, other.base_position() + vec3{0.1, 0, 0.05}, 0.2);
  other.step(60);
  EXPECT_EQ(other.digest(), a) << "the same run, the same bits";
}

// The joints directly: the stand pose held by its targets; no torque at all and it drops.
TEST(Go2Lab, DrivesTheJointsDirectly) {
  REQUIRE_MUJOCO();
  legged_robot go2(go2_options());
  go2.step(25);
  const std::vector<double> pose = go2.controller().servo().pose;
  go2.set_joint_targets(pose);
  EXPECT_EQ(go2.driving(), legged_robot::drive::targets);
  go2.step(50);
  EXPECT_GT(go2.base_height(), 0.2) << "the stand pose's targets hold it up";
  EXPECT_EQ(go2.joint_commands(), pose);
  go2.set_joint_torques(std::vector<double>(12, 0.0));
  EXPECT_EQ(go2.driving(), legged_robot::drive::torques);
  go2.step(100);
  std::printf("  limp: height %.3f m after 2 s\n", go2.base_height());
  EXPECT_LT(go2.base_height(), 0.15) << "no torque: it folds";
  for (double t : go2.joint_torques())
    EXPECT_EQ(t, 0.0);
  go2.reset(0.0, 0.0, 0.0);
  EXPECT_EQ(go2.driving(), legged_robot::drive::controller);
  go2.step(50);
  EXPECT_GT(go2.base_height(), 0.24) << "reset: standing again";
  EXPECT_THROW(go2.set_joint_targets({0.0}), cvc::physics_error);
}

// A converted checkpoint drives the robot: its servos, its pose, its period. The fixture's
// weights are random, so it flails; what is checked is the mapping.
TEST(Go2Lab, RunsAConvertedPolicy) {
  REQUIRE_MUJOCO();
  auto policy = std::make_shared<legged_policy_controller>(
      read_legged_policy((data_dir() / "mlp.json").string()));
  legged_robot_options o = go2_options();
  o.controller = policy;
  legged_robot go2(o);
  EXPECT_EQ(go2.controller().joints()[0], "FL_hip_joint");
  const auto &c = dynamic_cast<const legged_policy_controller &>(go2.controller());
  const std::vector<double> x = c.observe(go2.observe());
  policy_net net(c.file().network);
  const std::vector<double> a = net.forward(x);
  go2.step();
  for (int i = 0; i < 12; ++i)
    EXPECT_NEAR(go2.joint_commands()[i], c.file().spec.default_pose[i] + 0.25 * a[i], 1e-9);
  EXPECT_NO_THROW(go2.step(24));
  EXPECT_EQ(go2.steps(), 25 * 10) << "0.02 s periods of 2 ms steps";
}

// The push-recovery table and timings (CVC_LEGGED_MEASURE=1).
TEST(Go2Lab, MeasurePushLimits) {
  REQUIRE_MUJOCO();
  if (!std::getenv("CVC_LEGGED_MEASURE"))
    GTEST_SKIP() << "CVC_LEGGED_MEASURE=1 measures the push-recovery table";
  {
    legged_robot go2(go2_options());
    go2.set_command(0.5, 0.0, 0.0);
    go2.step(50);
    const auto t0 = std::chrono::steady_clock::now();
    go2.step(500);
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  timing: %.1f us a control period (10 MuJoCo steps), %.0fx real time\n",
                1e6 * s / 500, 10.0 / s);
  }
  struct dir_t {
    const char *what;
    vec3 unit;
  };
  for (bool stepping : {true, false}) {
    std::printf("  %s: the largest push (N) it recovers from\n",
                stepping ? "stepping" : "standing only");
    std::printf("  %-10s %8s %8s %8s %8s\n", "direction", "50 ms", "100 ms", "200 ms", "400 ms");
    for (const dir_t &d :
         {dir_t{"left", {0, 1, 0}}, dir_t{"forward", {1, 0, 0}}, dir_t{"backward", {-1, 0, 0}}}) {
      std::printf("  %-10s", d.what);
      for (double ms : {50.0, 100.0, 200.0, 400.0}) {
        int best = 0;
        for (int n = 25; n <= 800; n += 25) {
          if (!push_trial(d.unit * n, ms, stepping).recovered())
            break;
          best = n;
        }
        std::printf(" %8d", best);
      }
      std::printf("\n");
    }
  }
}

// --- nav on Go2s ---------------------------------------------------------------------------------

TEST(LeggedPlant, DrivesNavAgents) {
  constexpr int R = 61, C = 61;
  constexpr double kS = 0.05;
  static const std::vector<std::uint8_t> occ(static_cast<std::size_t>(R) * C, 0);
  cvc::nav::sim_world::config c;
  c.rows = R;
  c.cols = C;
  c.min_x = c.min_y = -15.0;
  c.max_x = c.max_y = 15.0;
  c.scale = kS;
  c.veh.rr = 0.02f;
  c.veh.d_hat = 0.1f;
  c.veh.dt = 0.06f;
  c.veh.nsub = 6;
  c.freeze_sense = true;
  c.reach_tol = static_cast<float>(0.5 * kS);
  const float o[4] = {static_cast<float>(-3 * kS), static_cast<float>(-1 * kS),
                      static_cast<float>(-3 * kS), static_cast<float>(1 * kS)};
  const float g[4] = {static_cast<float>(6 * kS), static_cast<float>(-1 * kS),
                      static_cast<float>(6 * kS), static_cast<float>(1 * kS)};
  const float col[6] = {1, 1, 1, 1, 1, 1};
  cvc::nav::sim_world sim(c, occ.data(), occ.data(), cvc::nav::coef_mlp::default_biased(), o, g,
                          col, 2);
  EXPECT_TRUE(plant_host::is_legged("legged:go2"));
  EXPECT_THROW(plant_host::check("legged:spot"), cvc::physics_error);
  EXPECT_NO_THROW(plant_host::check("legged"));
  plant_host_options ho;
  ho.legged.robot.model = go2_scene();
  plant_host host(ho);
  const std::string got = host.use(sim, "legged:go2");
  if (!legged_robot::available()) {
    EXPECT_EQ(got, "kinematic") << "no MuJoCo: the bicycle";
    return;
  }
  ASSERT_EQ(got, "legged:go2");
  EXPECT_EQ(sim.plant_type(), cvc::nav::plant_kind::legged);
  ASSERT_NE(host.legged(), nullptr);
  ASSERT_EQ(host.legged()->size(), 2);
  if (plant_host::available()) { // with Jolt the robots are in a world of the host's own
    EXPECT_NE(host.physics(), nullptr);
    EXPECT_EQ(host.legged()->physics(), host.physics());
    EXPECT_EQ(host.legged()->reference_substeps(), 6) << "0.06 s of 0.01 s world steps";
  }
  std::vector<float> p(4);
  sim.snapshot(p.data(), nullptr, nullptr, nullptr, nullptr);
  const float x0 = p[0];
  EXPECT_NEAR(host.legged()->robot(0).base_position().x, -3.0, 1e-6);
  double energy = 0.0;
  const int ticks = 100; // 6 s
  for (int t = 0; t < ticks; ++t) {
    sim.step();
    energy += host.legged()->energy_step(0);
  }
  sim.snapshot(p.data(), nullptr, nullptr, nullptr, nullptr);
  const double east = p[0] - x0; // the snapshot is in world metres
  EXPECT_NEAR(p[0], host.legged()->robot(0).base_position().x, 1e-3)
      << "nav sees the robot where it is";
  const cvc::nav::plant_sample s = host.legged()->sample(0);
  std::printf("  on Go2s: agent 0 walked %.2f m east in %.1f s, drew %.0f J; command (%.2f, "
              "%.2f), feet down %d, righted %d\n",
              east, ticks * 0.06, energy, host.legged()->robot_command(0).x,
              host.legged()->robot_command(0).z, s.wheels_down, host.legged()->righted(0));
  EXPECT_GT(east, 1.0) << "the Go2 walked toward its goal";
  EXPECT_LT(east, 0.5 * ticks * 0.06 + 0.05) << "no faster than its 0.5 m/s";
  EXPECT_GT(energy, 0.0);
  EXPECT_EQ(s.wheels, 4);
  EXPECT_GT(s.up_z, 0.9);
  EXPECT_EQ(host.legged()->righted(0), 0);
  const cvc::nav::plant_limits l = host.legged()->limits(0);
  EXPECT_NEAR(l.vmax, 0.5 * kS, 1e-6) << "the stand-in's top speed, normalized";
  EXPECT_EQ(host.use(sim, "kinematic"), "kinematic");
  EXPECT_EQ(host.legged(), nullptr);
}

// --- Go2s that meet the world and each other (legged_plant_options::physics, robots_meet) --------

namespace {

#define REQUIRE_MUJOCO_AND_JOLT()                                                                  \
  if (!legged_robot::available() || !plant_host::available())                                      \
  GTEST_SKIP() << "needs MuJoCo (CVC_WITH_MUJOCO) and Jolt"

// A Jolt world at 0.01 s a step with a flat ground whose top is the Go2s' floor (z 0).
struct ground_world {
  world w;
  ground_world() : w(config()) {
    w.add_body(body_desc{box{vec3{20.0, 20.0, 0.5}}, motion_type::static_, {0.0, 0.0, -0.5}});
  }
  static world_config config() {
    world_config c;
    c.backend = backend::jolt;
    c.fixed_dt = 0.01;
    return c;
  }
};

// Go2s at (x, y) facing `heading`, in world W (null: none), nav's tick 0.05 s, in metres.
std::unique_ptr<legged_plant> go2s(world *w, const std::vector<std::array<float, 3>> &at,
                                   legged_plant_options o = {}) {
  o.robot.model = go2_scene();
  o.physics = w;
  auto p = std::make_unique<legged_plant>(o);
  std::vector<cvc::nav::plant_state> s(at.size());
  for (std::size_t i = 0; i < at.size(); ++i) {
    s[i].x = at[i][0];
    s[i].y = at[i][1];
    s[i].heading = at[i][2];
  }
  cvc::world_units::normalized_frame f;
  f.scale = 1.0;
  p->attach(static_cast<int>(at.size()), s.data(), f, 0.05);
  return p;
}

// Agent i walks straight ahead at the stand-in's top speed (0.5 m/s), its command ramped up.
void walk(legged_plant &p, int i) { p.command(i, 0.0f, 2.0f); }

// A flat terrain 10 m across of 0.5 m cells: surface 1 where y < 0, surface 2 where y >= 0.
std::shared_ptr<cvc::height_field> two_halves() {
  constexpr int n = 21;
  constexpr double half = 5.0, cell = 0.5;
  std::vector<float> h(static_cast<std::size_t>(n) * n, 0.0f);
  std::vector<cvc::face_material_t> cells(static_cast<std::size_t>(n - 1) * (n - 1));
  for (int r = 0; r < n - 1; ++r)
    for (int c = 0; c < n - 1; ++c)
      cells[static_cast<std::size_t>(r) * (n - 1) + c] = -half + cell * r >= 0.0 ? 2 : 1;
  return std::make_shared<cvc::height_field>(n, n, -half, -half, cell, cell, std::move(h),
                                             std::move(cells));
}

} // namespace

// A Go2 walking into a 4 kg box pushes it ahead of it: the box is in the robot's slots each world
// step, and the world's box is given what the robot did to it. Without the world in MuJoCo the
// robot walks through the box, which stays where it was.
TEST(LeggedPlant, AGo2WalksIntoABoxAndPushesIt) {
  REQUIRE_MUJOCO_AND_JOLT();
  struct result {
    double box_x = 0.0, base_x = 0.0, impulse = 0.0;
    int touched = 0, righted = 0;
  };
  const auto run = [](bool meet) {
    ground_world g;
    body_desc b{box{vec3{0.15, 0.3, 0.2}}, motion_type::dynamic, {1.0, 0.0, 0.2}};
    b.mass = 4.0;
    b.allow_sleeping = false;
    const body_id id = g.w.add_body(b);
    legged_plant_options o;
    o.contact_slots = meet ? 8 : 0;
    auto p = go2s(&g.w, {{0.0f, 0.0f, 0.0f}}, o);
    result r;
    for (int t = 0; t < 120; ++t) { // 6 s
      walk(*p, 0);
      p->advance();
      bool touched = false;
      for (const mujoco_world_touch &k : p->touches(0))
        if (k.body == id) {
          r.impulse += k.impulse.x;
          touched = true;
        }
      r.touched += touched ? 1 : 0;
    }
    r.box_x = g.w.state(id).position.x;
    r.base_x = p->robot(0).base_position().x;
    r.righted = p->righted(0);
    return r;
  };
  const result pushed = run(true), through = run(false);
  std::printf("  go2 into a 4 kg box: with contact the box from x 1.00 to %.2f (%.1f N s along "
              "x over %d ticks), the base at %.2f, righted %d; without, the box at %.2f and the "
              "base at %.2f\n",
              pushed.box_x, pushed.impulse, pushed.touched, pushed.base_x, pushed.righted,
              through.box_x, through.base_x);
  EXPECT_GT(pushed.touched, 0);
  EXPECT_GT(pushed.impulse, 0.0) << "pushed along +x";
  EXPECT_GT(pushed.box_x, 1.3) << "pushed ahead of it";
  EXPECT_LT(pushed.base_x, pushed.box_x) << "behind the box it pushes";
  EXPECT_EQ(pushed.righted, 0);
  EXPECT_NEAR(through.box_x, 1.0, 0.01) << "without contact the box stays";
  EXPECT_GT(through.base_x, 1.5) << "and the robot walks through it";
}

// A building's wall stops a Go2 walking into it: the wall's face is in its slots, a static
// surface. Without the world it walks on through.
TEST(LeggedPlant, AWallStopsAGo2) {
  REQUIRE_MUJOCO_AND_JOLT();
  struct result {
    double base_x = 0.0, front = -1e9;
    int began = 0, righted = 0;
  };
  const auto run = [](bool in_world) {
    ground_world g;
    // Its face at x = 1.0, 3 m wide, 1.5 m high.
    g.w.add_body(body_desc{box{vec3{0.2, 1.5, 0.75}}, motion_type::static_, {1.2, 0.0, 0.75}});
    auto p = go2s(in_world ? &g.w : nullptr, {{0.0f, 0.0f, 0.0f}});
    result r;
    for (int t = 0; t < 120; ++t) { // 6 s
      walk(*p, 0);
      p->advance();
      r.began += p->static_contacts_step(0);
      for (const mujoco_world_touch &k : p->touches(0))
        if (k.face)
          r.front = std::max(r.front, k.point.x);
    }
    r.base_x = p->robot(0).base_position().x;
    r.righted = p->righted(0);
    return r;
  };
  const result held = run(true), through = run(false);
  std::printf("  go2 into a wall whose face is at x 1.00: the base at %.2f, touching it at x <= "
              "%.3f, %d touches begun, righted %d; without the world the base at %.2f\n",
              held.base_x, held.front, held.began, held.righted, through.base_x);
  EXPECT_GT(held.began, 0);
  EXPECT_NEAR(held.front, 1.0, 0.03) << "held at the wall's face";
  EXPECT_LT(held.base_x, 1.0 - 0.15) << "its base short of the face";
  EXPECT_GT(through.base_x, 2.0) << "without the world it walks through";
}

// Two Go2s meet: one walks into the other standing ahead of it, by their links in each other's
// slots (no world needed). It is held off and pushes the other along; without robots_meet it
// walks through.
TEST(LeggedPlant, TwoGo2sMeet) {
  REQUIRE_MUJOCO();
  struct result {
    double a_x = 0.0, b_x = 0.0, closest = 1e9, impulse = 0.0;
    int touched = 0, righted = 0;
  };
  const auto run = [](bool meet) {
    legged_plant_options o;
    o.robots_meet = meet;
    auto p = go2s(nullptr, {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}}, o);
    const double b0 = p->robot(1).base_position().x;
    result r;
    for (int t = 0; t < 100; ++t) { // 5 s; agent 1 stands
      walk(*p, 0);
      p->command(1, 0.0f, 0.0f);
      p->advance();
      bool touched = false;
      for (const mujoco_world_touch &k : p->touches(0))
        if (k.tag == 1 && !k.body.valid()) {
          r.impulse += k.impulse.x;
          touched = true;
        }
      r.touched += touched ? 1 : 0;
      r.closest =
          std::min(r.closest, p->robot(1).base_position().x - p->robot(0).base_position().x);
    }
    r.a_x = p->robot(0).base_position().x;
    r.b_x = p->robot(1).base_position().x - b0;
    r.righted = p->righted(0) + p->righted(1);
    return r;
  };
  const result met = run(true), through = run(false);
  std::printf("  go2 into a standing go2 1 m ahead: the bases at least %.2f m apart, %d ticks "
              "touching, %.1f N s along x on the other, which moved %.2f m; righted %d; without "
              "robots_meet at least %.2f apart, the walker at x %.2f\n",
              met.closest, met.touched, met.impulse, met.b_x, met.righted, through.closest,
              through.a_x);
  EXPECT_GT(met.touched, 0);
  EXPECT_GT(met.closest, 0.3) << "held off by the other's body (a Go2 is 0.7 m long)";
  EXPECT_GT(met.impulse, 0.0) << "pushing it along +x";
  EXPECT_GT(met.b_x, 0.02) << "the other pushed along";
  EXPECT_LT(through.closest, 0.0) << "without robots_meet it walks through";
}

// A world the plant's host steps (step_world off: before_world_step, the world's step,
// after_world_step, reference_substeps() of them a tick) runs bit for bit as one the plant steps.
TEST(LeggedPlant, ABorrowedWorldStepsAsItsOwn) {
  REQUIRE_MUJOCO_AND_JOLT();
  const auto run = [](bool borrowed) {
    ground_world g;
    body_desc b{box{vec3{0.15, 0.3, 0.2}}, motion_type::dynamic, {0.8, 0.0, 0.2}};
    b.mass = 4.0;
    b.allow_sleeping = false;
    const body_id id = g.w.add_body(b);
    legged_plant_options o;
    o.step_world = !borrowed;
    auto p = go2s(&g.w, {{0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}}, o);
    EXPECT_EQ(p->reference_substeps(), 5);
    for (int t = 0; t < 60; ++t) { // 3 s
      walk(*p, 0);
      walk(*p, 1);
      p->advance();
      if (borrowed)
        for (int k = 0; k < p->reference_substeps(); ++k) {
          p->before_world_step();
          g.w.step();
          p->after_world_step();
        }
    }
    return std::array<double, 3>{g.w.state(id).position.x, p->robot(0).base_position().x,
                                 p->robot(1).base_position().y};
  };
  const std::array<double, 3> own = run(false), borrowed = run(true);
  std::printf("  borrowed world: box x %.6f / %.6f, bases %.6f / %.6f\n", own[0], borrowed[0],
              own[1], borrowed[1]);
  EXPECT_GT(own[0], 0.85) << "the box was pushed";
  EXPECT_EQ(own, borrowed) << "bit for bit";
}

// What contact costs a Go2 walking in the open (CVC_LEGGED_MEASURE=1): a tick of nav's (0.05 s,
// 25 MuJoCo steps) without slots, with options.contact_slots' 8 and nothing near, and with them in
// a Jolt world that the plant steps.
TEST(LeggedPlant, MeasureContactCost) {
  REQUIRE_MUJOCO_AND_JOLT();
  if (!std::getenv("CVC_LEGGED_MEASURE"))
    GTEST_SKIP() << "CVC_LEGGED_MEASURE=1 measures what contact costs";
  const auto per_tick = [](int slots, bool in_world) {
    ground_world g;
    legged_plant_options o;
    o.contact_slots = slots;
    auto p = go2s(in_world ? &g.w : nullptr, {{0.0f, 0.0f, 0.0f}}, o);
    for (int t = 0; t < 20; ++t) {
      walk(*p, 0);
      p->advance();
    }
    const auto t0 = std::chrono::steady_clock::now();
    for (int t = 0; t < 200; ++t) { // 10 s
      walk(*p, 0);
      p->advance();
    }
    return 1e6 * std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / 200;
  };
  const double none = per_tick(0, false), slots = per_tick(8, false), world = per_tick(8, true),
               more = per_tick(16, false), more_world = per_tick(16, true);
  std::printf("  contact cost: %.0f us a 0.05 s tick without slots; with 8, %.0f, %.0f in a Jolt "
              "world; with 16, %.0f, %.0f in a Jolt world\n",
              none, slots, world, more, more_world);
}

// The ground's friction by the terrain's cell, from the world's materials named for the terrain's
// surfaces: two Go2s walk side by side, one on ice (mu 0.05), one on rubber (1.2). A table given
// wins; a name the world lacks keeps the model's.
TEST(LeggedPlant, TakesItsGroundsFrictionFromTheWorldsMaterials) {
  REQUIRE_MUJOCO_AND_JOLT();
  ground_world g;
  g.w.add_material({"ice", 0.05f, 0.0f, 0.0f});
  g.w.add_material({"rubber", 1.2f, 0.0f, 0.0f});
  const double nan = std::numeric_limits<double>::quiet_NaN();
  struct result {
    double ice = 0.0, rubber = 0.0; // m walked in 4.2 s
    std::vector<double> table;
    double mu_ice = 0.0, mu_rubber = 0.0; // the friction under each
  };
  const auto run = [&](const std::vector<std::string> &surfaces, const std::vector<double> &mu) {
    legged_plant_options o;
    o.robot.terrain = two_halves();
    o.terrain_surfaces = surfaces;
    o.ground_friction = mu;
    auto p = go2s(&g.w, {{0.0f, -2.0f, 0.0f}, {0.0f, 2.0f, 0.0f}}, o);
    for (int t = 0; t < 84; ++t) { // 4.2 s
      walk(*p, 0);
      walk(*p, 1);
      p->advance();
    }
    result r;
    r.ice = p->robot(0).base_position().x;
    r.rubber = p->robot(1).base_position().x;
    r.table = p->robot(0).robot().ground_friction();
    r.mu_ice = p->robot(0).robot().ground_friction_at(r.ice, -2.0);
    r.mu_rubber = p->robot(1).robot().ground_friction_at(r.rubber, 2.0);
    return r;
  };
  const result named = run({"", "ice", "rubber"}, {});
  const result unknown = run({"", "no such material", "rubber"}, {});
  const result given = run({"", "ice", "rubber"}, {nan, 0.6, 0.6});
  std::printf("  4.2 s at 0.5 m/s: on ice (mu %.2f) %.2f m, on rubber (%.2f) %.2f m; a name the "
              "world lacks: %.2f m there; a table of 0.6: %.2f and %.2f m\n",
              named.mu_ice, named.ice, named.mu_rubber, named.rubber, unknown.ice, given.ice,
              given.rubber);
  ASSERT_EQ(named.table.size(), 3u);
  EXPECT_TRUE(std::isnan(named.table[0]));
  EXPECT_NEAR(named.table[1], 0.05, 1e-6);
  EXPECT_NEAR(named.table[2], 1.2, 1e-6);
  EXPECT_NEAR(named.mu_ice, 0.05, 1e-6) << "the cell under it";
  EXPECT_NEAR(named.mu_rubber, 1.2, 1e-6);
  ASSERT_EQ(unknown.table.size(), 3u);
  EXPECT_TRUE(std::isnan(unknown.table[1])) << "a name the world lacks keeps the model's";
  ASSERT_EQ(given.table.size(), 3u);
  EXPECT_NEAR(given.table[1], 0.6, 1e-12) << "a table given wins";
  EXPECT_LT(named.ice, named.rubber - 0.3) << "it slips on the ice";
  EXPECT_NEAR(given.ice, given.rubber, 0.1) << "alike on one friction";
}

// A Go2 made where a crate is (set into it, as a respawn may be) leaves it be until it is out of
// it, rather than throwing it out; two Go2s made into each other walk apart without a blow.
TEST(LeggedPlant, ARobotSetIntoSomethingMeetsItOnceOut) {
  REQUIRE_MUJOCO_AND_JOLT();
  ground_world g;
  // 1 kg, through the Go2's base where it stands.
  body_desc b{box{vec3{0.1, 0.1, 0.05}}, motion_type::dynamic, {0.0, 0.0, 0.3}};
  b.mass = 1.0;
  b.allow_sleeping = false;
  const body_id crate = g.w.add_body(b);
  auto p = go2s(&g.w, {{0.0f, 0.0f, 0.0f}, {0.0f, 3.0f, 0.0f}, {0.0f, 3.2f, 0.0f}});
  double fastest = 0.0, slowest_b = 0.0;
  for (int t = 0; t < 80; ++t) { // 4 s: 0 and 1 walk ahead, 2 stands
    walk(*p, 0);
    walk(*p, 1);
    p->command(2, 0.0f, 0.0f);
    p->advance();
    const vec3 v = g.w.state(crate).linear_velocity;
    fastest = std::max(fastest, std::hypot(v.x, v.y));
    const vec3 s = p->robot(2).base_velocity();
    slowest_b = std::max(slowest_b, std::hypot(s.x, s.y));
  }
  const vec3 c = g.w.state(crate).position;
  std::printf("  set into a crate: it ends %.3f m from where it was, at most %.2f m/s across, the "
              "robot at x %.2f; two Go2s 0.2 m apart: the standing one at most %.2f m/s, the "
              "walker at x %.2f; righted %d, %d, %d\n",
              std::hypot(c.x, c.y), fastest, p->robot(0).base_position().x, slowest_b,
              p->robot(1).base_position().x, p->righted(0), p->righted(1), p->righted(2));
  EXPECT_LT(std::hypot(c.x, c.y), 0.1) << "not thrown out";
  EXPECT_LT(fastest, 0.5);
  EXPECT_GT(p->robot(0).base_position().x, 1.2) << "it walked out of it";
  EXPECT_LT(slowest_b, 0.5) << "no blow between the two set into each other";
  EXPECT_GT(p->robot(1).base_position().x, 1.2);
  EXPECT_EQ(p->righted(0) + p->righted(1) + p->righted(2), 0);
}

// A Go2 walking over a step 4 cm high stands on it: its feet on the step (a static surface in its
// slots) are down, and its base rides 4 cm higher there.
TEST(LeggedPlant, ItsFeetAreDownOnAStep) {
  REQUIRE_MUJOCO_AND_JOLT();
  ground_world g;
  g.w.add_body(body_desc{box{vec3{1.0, 1.0, 0.02}}, motion_type::static_, {1.5, 0.0, 0.02}});
  auto p = go2s(&g.w, {{0.0f, 0.0f, 0.0f}});
  double z_floor = 0.0, z_step = 0.0, down = 0.0;
  int n_floor = 0, n_step = 0;
  for (int t = 0; t < 120; ++t) { // 6 s
    walk(*p, 0);
    p->advance();
    const vec3 b = p->robot(0).base_position();
    if (b.x > 0.1 && b.x < 0.3) {
      z_floor += b.z;
      ++n_floor;
    } else if (b.x > 1.0 && b.x < 2.0) {
      z_step += b.z;
      down += p->sample(0).wheels_down;
      ++n_step;
    }
  }
  ASSERT_GT(n_floor, 0);
  ASSERT_GT(n_step, 0);
  z_floor /= n_floor;
  z_step /= n_step;
  down /= n_step;
  std::printf("  over a 4 cm step: the base %.3f m up on the floor, %.3f on the step; %.2f feet "
              "down there on the mean; at x %.2f after 6 s, righted %d\n",
              z_floor, z_step, down, p->robot(0).base_position().x, p->righted(0));
  EXPECT_GT(z_step - z_floor, 0.03) << "it stands on the step";
  EXPECT_LT(z_step - z_floor, 0.07);
  EXPECT_GE(down, 1.5) << "its feet on the step are down";
  EXPECT_EQ(p->righted(0), 0);
}
