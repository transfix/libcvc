/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::mujoco_robot (physics/mujoco_robot.h): the Unitree Go2 from cvcpkg's
// mujoco-menagerie, on cvc::height_field terrain, and the scene's wind on a robot (MujocoRobotWind,
// on a model of their own). Without CVC_WITH_MUJOCO only the first test runs (the constructor
// refuses); the rest skip.

#include "temp_path.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cvc/algo/wind_field.h>
#include <cvc/core/exception.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/height_field.h>
#include <cvc/physics/flow_velocity.h>
#include <cvc/physics/mujoco_contact.h>
#include <cvc/physics/mujoco_robot.h>
#include <cvc/physics/world.h>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

using namespace cvc::physics;

namespace {

const double kPi = std::acos(-1.0);

std::string go2_scene() { return std::string(CVC_MUJOCO_MENAGERIE_DIR) + "/unitree_go2/scene.xml"; }

#define NEED_MUJOCO()                                                                              \
  do {                                                                                             \
    if (!mujoco_robot::available())                                                                \
      GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";                                    \
  } while (0)

// A plane rising along +x at slope_deg, centred on the origin.
std::shared_ptr<cvc::height_field> plane(double slope_deg, double half = 3.0, double cell = 0.05) {
  const int n = static_cast<int>(std::lround(2.0 * half / cell)) + 1;
  const double rise = std::tan(slope_deg * kPi / 180.0);
  std::vector<float> h(static_cast<std::size_t>(n) * n);
  for (int r = 0; r < n; ++r)
    for (int c = 0; c < n; ++c)
      h[static_cast<std::size_t>(r) * n + c] = static_cast<float>(rise * (-half + c * cell));
  return std::make_shared<cvc::height_field>(n, n, -half, -half, cell, cell, std::move(h));
}

mujoco_robot_options go2_on(std::shared_ptr<const cvc::height_field> field) {
  mujoco_robot_options o;
  o.model = go2_scene();
  o.terrain = std::move(field);
  return o;
}

// Bitwise equality of two double vectors.
bool same_bits(const std::vector<double> &a, const std::vector<double> &b) {
  return a.size() == b.size() &&
         (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(double)) == 0);
}

// A scripted run: the servos swing the legs (a squat at 1.5 Hz), a push on the base from 0.4 s
// to 0.5 s, and `readout` reads the robot every step. Returns qpos and qvel at the end.
std::vector<double> scripted(mujoco_robot &r, int steps, bool readout) {
  const std::vector<double> stand = r.commands();
  const int base = r.body("base");
  for (int k = 0; k < steps; ++k) {
    const double t = r.time();
    std::vector<double> u = stand;
    for (int i = 0; i < r.actuators(); ++i)
      if (i % 3 != 0) // thighs and calves
        u[static_cast<std::size_t>(i)] +=
            0.25 * std::sin(2.0 * kPi * 1.5 * t) * (i % 3 == 1 ? 1 : -2);
    r.command(u);
    if (k == 200)
      r.apply_wrench(base, {0.0, 40.0, 0.0});
    if (k == 250)
      r.clear_wrenches();
    r.step();
    if (readout) {
      (void)r.energy();
      (void)r.books();
      (void)r.body_position(base);
      (void)r.contacts();
    }
  }
  std::vector<double> out = r.qpos();
  const std::vector<double> v = r.qvel();
  out.insert(out.end(), v.begin(), v.end());
  return out;
}

} // namespace

TEST(MujocoRobot, AvailabilityMatchesTheBuild) {
  mujoco_robot_options o = go2_on(plane(0.0));
  if (!mujoco_robot::available()) {
    EXPECT_EQ(mujoco_robot::version(), "");
    EXPECT_THROW(mujoco_robot r(o), cvc::unsupported_exception);
    return;
  }
  EXPECT_EQ(mujoco_robot::version().rfind("MuJoCo 4.", 0), 0u) << mujoco_robot::version();
}

TEST(MujocoRobot, LoadsTheGo2OnAHeightField) {
  NEED_MUJOCO();
  mujoco_robot r(go2_on(plane(0.0)));
  EXPECT_EQ(r.nq(), 19); // a free base (7) and 12 hinges
  EXPECT_EQ(r.nv(), 18);
  ASSERT_EQ(r.actuators(), 12);
  EXPECT_GE(r.terrain_geom(), 0);
  EXPECT_EQ(r.geom("floor"), -1); // replaced
  EXPECT_EQ(r.geom_body(r.terrain_geom()), 0);
  EXPECT_NEAR(r.mass(), 6.921 + 4 * (0.678 + 1.152 + 0.241352), 1e-9);
  EXPECT_DOUBLE_EQ(r.timestep(), 0.002);
  const char *names[] = {"FL_hip", "FL_thigh", "FL_calf", "FR_hip", "FR_thigh", "FR_calf",
                         "RL_hip", "RL_thigh", "RL_calf", "RR_hip", "RR_thigh", "RR_calf"};
  const std::vector<double> u = r.commands();
  for (int i = 0; i < 12; ++i) {
    EXPECT_EQ(r.actuator_name(i), names[i]);
    EXPECT_EQ(r.actuator(names[i]), i);
    EXPECT_EQ(r.mode(i), actuator_mode::position);
    const double limit = i % 3 == 2 ? 45.43 : 23.7; // the knees are stronger
    EXPECT_DOUBLE_EQ(r.force_min(i), -limit);
    EXPECT_DOUBLE_EQ(r.force_max(i), limit);
    // In position mode the servos start on the keyframe's joint angles.
    const double home = i % 3 == 0 ? 0.0 : (i % 3 == 1 ? 0.9 : -1.8);
    EXPECT_DOUBLE_EQ(u[static_cast<std::size_t>(i)], home);
    EXPECT_DOUBLE_EQ(r.qpos()[static_cast<std::size_t>(r.actuator_qpos(i))], home);
  }
  EXPECT_TRUE(r.contacts().empty()); // nothing has stepped
  EXPECT_DOUBLE_EQ(r.time(), 0.0);
  EXPECT_NEAR(r.base_up_z(), 1.0, 1e-12);
}

// MuJoCo's height field is the cvc::height_field's surface: a small ball placed over the middle
// of either triangle of bumpy cells touches the terrain at the distance the height field's own
// triangle gives. The other diagonal would be centimetres off on these cells.
TEST(MujocoRobot, TerrainIsTheHeightFieldsTriangles) {
  NEED_MUJOCO();
  cvc_test::TempFiles files;
  const std::string xml = files.add("cvc_mujoco_ball.xml").string();
  {
    std::ofstream f(xml);
    f << "<mujoco><option timestep='0.002'/><worldbody>"
         "<geom name='floor' type='plane' size='0 0 0.05' margin='0.01'/>"
         "<body name='ball' pos='0 0 0.01'><freejoint/>"
         "<geom name='ball' type='sphere' size='0.01' mass='0.1' margin='0.01'/></body>"
         "</worldbody><keyframe><key name='home' qpos='0 0 0.01 1 0 0 0'/></keyframe></mujoco>";
  }
  const int n = 9;
  const double cell = 0.5;
  std::vector<float> h(n * n);
  for (int r = 0; r < n; ++r)
    for (int c = 0; c < n; ++c)
      h[static_cast<std::size_t>(r * n + c)] = static_cast<float>(
          0.15 * std::sin(1.3 * c + 0.4) * std::cos(0.9 * r) + 0.05 * ((r * 7 + c * 3) % 5));
  auto field = std::make_shared<cvc::height_field>(n, n, -2.0, -2.0, cell, cell, std::move(h));
  int checked = 0;
  for (int r = 1; r < n - 2; r += 2)
    for (int c = 1; c < n - 2; c += 2)
      for (int lower = 0; lower < 2; ++lower) {
        // The centroid of the cell's lower-right (u > v) or upper-left triangle.
        const double u = lower ? 2.0 / 3.0 : 1.0 / 3.0, v = lower ? 1.0 / 3.0 : 2.0 / 3.0;
        mujoco_robot_options o;
        o.model = xml;
        o.terrain = field;
        o.x = -2.0 + (c + u) * cell;
        o.y = -2.0 + (r + v) * cell;
        mujoco_robot ball(o);
        const vec3 p = ball.base_position();
        ball.step();
        double dist = 1e9;
        for (const mujoco_contact &k : ball.contacts())
          if (k.geom[0] == ball.terrain_geom() || k.geom[1] == ball.terrain_geom())
            dist = std::min(dist, k.distance);
        const cvc::vector_t nn = field->normal(p.x, p.y);
        const vec3 nrm{nn[0], nn[1], nn[2]};
        const double ours = dot(p - vec3{o.x, o.y, field->height(o.x, o.y)}, nrm) - 0.01;
        EXPECT_NEAR(dist, ours, 1e-5) << "cell (" << r << ", " << c << ") lower " << lower;
        ++checked;
      }
  EXPECT_EQ(checked, 18);
  std::remove(xml.c_str());
}

// A robot built again copies the model compiled for the last one built from the same MJCF, ground
// and options; an MJCF rewritten under the same name is another model, compiled again.
TEST(MujocoRobot, AnMjcfRewrittenUnderItsNameIsCompiledAgain) {
  NEED_MUJOCO();
  cvc_test::TempFiles files;
  const std::string xml = files.add("cvc_mujoco_rewritten.xml").string();
  const auto write = [&xml](int balls) {
    std::ofstream f(xml, std::ios::binary | std::ios::trunc);
    f << "<mujoco><option timestep='0.002'/><worldbody>"
         "<geom name='floor' type='plane' size='0 0 0.05'/><body name='ball' pos='0 0 0.1'>"
         "<freejoint/>";
    for (int i = 0; i < balls; ++i)
      f << "<geom type='sphere' size='0.01' pos='" << 0.03 * i << " 0 0' mass='0.1'/>";
    f << "</body></worldbody></mujoco>";
  };
  mujoco_robot_options o;
  o.model = xml;
  o.keyframe.clear();
  write(1);
  const int one = mujoco_robot(o).geoms();
  EXPECT_EQ(mujoco_robot(o).geoms(), one) << "built again: the same model";
  write(3);
  EXPECT_EQ(mujoco_robot(o).geoms(), one + 2) << "rewritten: compiled again";
  std::remove(xml.c_str());
}

TEST(MujocoRobot, Go2StandsOnFlatGround) {
  NEED_MUJOCO();
  mujoco_trial_options t;
  t.model = go2_scene();
  t.duration = 3.0;
  const mujoco_trial_result res = run_mujoco_trial(t);
  std::printf("flat: height %.4f -> %.4f, up_z %.6f, speed %.2e, moved %.2e m, residual %.3e J\n",
              res.settled_height, res.end_height, res.end_up_z, res.end_speed, res.end_displacement,
              res.books.residual());
  EXPECT_FALSE(res.fell);
  EXPECT_TRUE(res.recovered);
  EXPECT_EQ(res.body_contact_steps, 0);
  EXPECT_GT(res.end_height, 0.22);
  EXPECT_LT(res.end_height, 0.32);
  EXPECT_GT(res.end_up_z, 0.999);
  EXPECT_LT(res.end_speed, 1e-3);
  EXPECT_LT(res.end_displacement, 5e-3);

  // At rest the terrain carries the robot's weight, through the feet only.
  mujoco_robot r(go2_on(plane(0.0)));
  r.step(1000);
  double up = 0.0;
  for (const mujoco_contact &c : r.contacts()) {
    const bool t0 = c.geom[0] == r.terrain_geom();
    ASSERT_TRUE(t0 || c.geom[1] == r.terrain_geom());
    const std::string foot = r.geom_name(t0 ? c.geom[1] : c.geom[0]);
    EXPECT_TRUE(foot == "FL" || foot == "FR" || foot == "RL" || foot == "RR") << foot;
    up += t0 ? c.force.z : -c.force.z; // the terrain's push on the robot
  }
  EXPECT_NEAR(up, r.mass() * 9.81, 0.01 * r.mass() * 9.81);
}

// Up and down a 10 degree slope and across it: the servos hold the stance and the feet hold the
// ground.
TEST(MujocoRobot, Go2StandsOnSlopes) {
  NEED_MUJOCO();
  struct pose {
    double slope, yaw;
  };
  for (const pose p : {pose{10.0, 0.0}, pose{-10.0, 0.0}, pose{10.0, kPi / 2}}) {
    mujoco_trial_options t;
    t.model = go2_scene();
    t.slope_deg = p.slope;
    t.yaw = p.yaw;
    t.settle = 1.0;
    t.duration = 3.0;
    const mujoco_trial_result res = run_mujoco_trial(t);
    std::printf("slope %+.0f yaw %.2f: height %.4f -> %.4f, up_z %.6f, speed %.2e, moved %.2e m\n",
                p.slope, p.yaw, res.settled_height, res.end_height, res.end_up_z, res.end_speed,
                res.end_displacement);
    EXPECT_FALSE(res.fell) << p.slope << " " << p.yaw;
    EXPECT_TRUE(res.recovered) << p.slope << " " << p.yaw;
    // The base keeps the slope's tilt (the servos give a little under the load).
    EXPECT_NEAR(res.end_up_z, std::cos(p.slope * kPi / 180.0), 0.015);
    EXPECT_LT(res.end_speed, 1e-3);
    EXPECT_LT(res.end_displacement, 5e-3); // over the last two seconds
  }
}

// A push perturbs the stance measurably, and the robot comes back; a hard one knocks it over. The
// pushes are sideways on the base for 0.1 s. Measured on Linux x86_64 (MuJoCo 4.0.0): it recovers
// from 150 N (15 N s) and falls at 200 N, so 60 N and 300 N sit well inside either side.
TEST(MujocoRobot, Go2RecoversFromAPushOrFalls) {
  NEED_MUJOCO();
  mujoco_trial_options t;
  t.model = go2_scene();
  t.settle = 1.0;
  t.push_duration = 0.1;
  t.duration = 4.0;
  auto pushed = [&](double f) {
    t.push = {0.0, f, 0.0};
    const mujoco_trial_result res = run_mujoco_trial(t);
    std::printf("push %.0f N: moved up to %.4f m (%.4f at the end), min up_z %.4f, min height "
                "%.4f, fell %d, recovered %d\n",
                f, res.max_displacement, res.end_displacement, res.min_up_z, res.min_height,
                res.fell, res.recovered);
    return res;
  };

  const mujoco_trial_result soft = pushed(60.0);
  EXPECT_FALSE(soft.fell);
  EXPECT_TRUE(soft.recovered);
  EXPECT_EQ(soft.body_contact_steps, 0);
  EXPECT_GT(soft.max_displacement, 0.01); // it moved
  EXPECT_LT(soft.min_up_z, 0.9995);       // and rocked
  EXPECT_LT(soft.end_displacement, soft.max_displacement);

  const mujoco_trial_result hard = pushed(300.0);
  EXPECT_TRUE(hard.fell);
  EXPECT_FALSE(hard.recovered);
  EXPECT_LT(hard.min_up_z, 0.5);
  EXPECT_GT(hard.body_contact_steps, 0);
  EXPECT_GT(hard.max_displacement, 0.2);
}

// With energy on, MuJoCo's energy change matches the work the books add up: the actuators', the
// push's, and the contacts' and joints' losses. What is left is the integrator's error, which
// halves with the step.
TEST(MujocoRobot, EnergyChangeMatchesTheWorkDone) {
  NEED_MUJOCO();
  double residual[2] = {0.0, 0.0};
  int k = 0;
  for (double dt : {0.002, 0.001}) {
    mujoco_trial_options t;
    t.model = go2_scene();
    t.timestep = dt;
    t.settle = 1.0;
    t.push = {0.0, 60.0, 0.0};
    t.duration = 3.0;
    const mujoco_trial_result res = run_mujoco_trial(t);
    const mujoco_books &b = res.books;
    const double gross = std::fabs(b.actuators) + std::fabs(b.external) + std::fabs(b.contacts) +
                         std::fabs(b.joint_friction) + std::fabs(b.joint_limits) +
                         std::fabs(b.joint_damping) + std::fabs(b.other);
    std::printf("dt %.4f: dE %.5f = actuators %.5f + push %.5f + contacts %.5f + joint friction "
                "%.5f + limits %.5f + damping %.5f + other %.5f, residual %.3e J (%.1e of %.3f J "
                "gross)\n",
                dt, b.energy_now - b.energy_start, b.actuators, b.external, b.contacts,
                b.joint_friction, b.joint_limits, b.joint_damping, b.other, b.residual(),
                std::fabs(b.residual()) / gross, gross);
    // The stated tolerance: the books close to 2e-5 of the gross work (measured: 5e-6 at 2 ms).
    EXPECT_LT(std::fabs(b.residual()), 2e-5 * gross) << dt;
    EXPECT_GT(gross, 1.0);
    EXPECT_GT(b.external, 0.0); // the push moved the robot its way
    EXPECT_LT(b.contacts, 0.0); // and the rest dissipated
    EXPECT_LT(b.joint_friction, 0.0);
    EXPECT_LT(b.joint_damping, 0.0);
    EXPECT_EQ(b.joint_limits, 0.0); // no joint reached its stop
    EXPECT_EQ(b.other, 0.0);        // the Go2 has no other passive force
    residual[k++] = b.residual();
  }
  // The residual is the Euler step's own error: first order, so it halves with the step.
  const double ratio = residual[1] / residual[0];
  EXPECT_GT(ratio, 0.3);
  EXPECT_LT(ratio, 0.7);
}

// MuJoCo's determinism within one binary: two robots built alike and given the same commands step
// to the same bits; reading one every step changes nothing; a restored snapshot replays exactly.
TEST(MujocoRobot, TwoRunsInOneBinaryAreIdentical) {
  NEED_MUJOCO();
  mujoco_robot a(go2_on(plane(5.0)));
  mujoco_robot b(go2_on(plane(5.0)));
  const std::vector<double> qa = scripted(a, 1500, false);
  const std::vector<double> qb = scripted(b, 1500, true);
  EXPECT_TRUE(same_bits(qa, qb));
  EXPECT_EQ(a.books().residual(), b.books().residual());

  mujoco_robot c(go2_on(plane(5.0)));
  scripted(c, 300, false);
  const mujoco_snapshot s = c.save();
  const std::vector<double> first = scripted(c, 700, false);
  const mujoco_books first_books = c.books();
  c.restore(s);
  EXPECT_TRUE(c.contacts().empty());
  const std::vector<double> again = scripted(c, 700, false);
  EXPECT_TRUE(same_bits(first, again));
  EXPECT_EQ(first_books.work(), c.books().work());
}

// reset() goes back to the robot as built: after a run with a push and a mode change, a reset
// robot replays a fresh one's run to the bit, books included.
TEST(MujocoRobot, ResetReplaysAFreshRobot) {
  NEED_MUJOCO();
  mujoco_robot fresh(go2_on(plane(5.0)));
  const std::vector<double> want = scripted(fresh, 600, false);

  mujoco_robot r(go2_on(plane(5.0)));
  scripted(r, 400, false);
  r.set_mode(actuator_mode::torque);
  r.set_gains(1, 10.0, 0.5);
  r.apply_wrench(r.body("base"), {30.0, 0.0, 0.0});
  r.step(10);
  r.reset();
  EXPECT_DOUBLE_EQ(r.time(), 0.0);
  EXPECT_TRUE(r.contacts().empty());
  EXPECT_EQ(r.mode(0), actuator_mode::position);
  EXPECT_EQ(r.kp(1), 60.0);
  EXPECT_EQ(r.books().work(), 0.0);
  const std::vector<double> got = scripted(r, 600, false);
  EXPECT_TRUE(same_bits(want, got));
  EXPECT_EQ(fresh.books().residual(), r.books().residual());
}

TEST(MujocoRobot, TorqueModeAndForceLimits) {
  NEED_MUJOCO();
  mujoco_robot r(go2_on(plane(0.0)));
  r.set_mode(actuator_mode::torque);
  for (int i = 0; i < r.actuators(); ++i) {
    EXPECT_EQ(r.mode(i), actuator_mode::torque);
    EXPECT_EQ(r.commands()[static_cast<std::size_t>(i)], 0.0);
  }
  std::vector<double> u(12, 100.0); // past every limit
  r.command(u);
  r.step();
  const std::vector<double> f = r.actuator_forces();
  ASSERT_EQ(f.size(), 12u);
  for (int i = 0; i < 12; ++i)
    EXPECT_DOUBLE_EQ(f[static_cast<std::size_t>(i)], r.force_max(i));

  // Back in position mode with a far target, the servo saturates at the same limit.
  r.set_mode(1, actuator_mode::position);
  r.set_mode(0, actuator_mode::torque);
  r.command(0, 0.0);
  r.command(1, r.qpos()[static_cast<std::size_t>(r.actuator_qpos(1))] + 2.0);
  r.step();
  EXPECT_DOUBLE_EQ(r.actuator_forces()[1], r.force_max(1));
  EXPECT_DOUBLE_EQ(r.actuator_forces()[0], 0.0);
}

TEST(MujocoRobot, RefusesWhatItCannotBuild) {
  NEED_MUJOCO();
  {
    mujoco_robot_options o = go2_on(plane(0.0));
    o.model = "/nonexistent/scene.xml";
    EXPECT_THROW(mujoco_robot r(o), cvc::physics_error);
  }
  {
    mujoco_robot_options o = go2_on(plane(0.0));
    o.floor = "no_such_geom";
    EXPECT_THROW(mujoco_robot r(o), cvc::physics_error);
  }
  {
    mujoco_robot_options o = go2_on(plane(0.0));
    o.keyframe = "no_such_key";
    EXPECT_THROW(mujoco_robot r(o), cvc::physics_error);
  }
  {
    mujoco_robot_options o = go2_on(plane(0.0));
    o.x = 50.0; // off the 6 m field
    EXPECT_THROW(mujoco_robot r(o), cvc::physics_error);
  }
  {
    auto f = std::make_shared<cvc::height_field>(*plane(0.0));
    f->set_height(3, 3, std::nanf(""));
    EXPECT_THROW(mujoco_robot r(go2_on(f)), cvc::physics_error);
  }
  mujoco_robot r(go2_on(plane(0.0)));
  EXPECT_THROW(r.command(12, 0.0), cvc::physics_error);
  EXPECT_THROW(r.command(std::vector<double>(11, 0.0)), cvc::physics_error);
  EXPECT_THROW(r.apply_wrench(0, {1.0, 0.0, 0.0}), cvc::physics_error);
  mujoco_robot_options off = go2_on(plane(0.0));
  off.energy = false;
  mujoco_robot quiet(off);
  EXPECT_THROW(quiet.energy(), std::logic_error);
}

// --- the wind (set_wind): the scene's air on a robot, as xfrc_applied
// ----------------------------- A model of our own, so these run without the Menagerie: a 0.5 m
// crate (1 kg) free on the floor, and a vane (0.04 x 0.6 x 0.8 m, its face across +x) hanging from
// a hinge along y at 1.5 m; and a post welded to the world and a mocap kite, which do not move and
// take no wind.

namespace {

// Written per test (named after it) and per process, so tests run in parallel (ctest -j), and two
// copies of the binary, never share the file.
std::string wind_model() {
  const ::testing::TestInfo *info = ::testing::UnitTest::GetInstance()->current_test_info();
  const std::string name = info ? info->name() : "model";
  const std::string p = cvc_test::process_temp_path("cvc_mujoco_wind_" + name + ".xml").string();
  {
    std::ofstream f(p, std::ios::binary);
    f << R"(<mujoco model="wind_test">
  <option timestep="0.002"/>
  <worldbody>
    <geom name="floor" type="plane" size="20 20 0.1" friction="0.3 0.005 0.0001"/>
    <body name="crate" pos="0 0 0.25">
      <freejoint name="crate_free"/>
      <geom name="crate_box" type="box" size="0.25 0.25 0.25" mass="1" friction="0.3 0.005 0.0001"/>
    </body>
    <body name="vane" pos="5 0 1.5">
      <joint name="swing" type="hinge" axis="0 1 0" damping="0.05"/>
      <geom name="vane_box" type="box" size="0.02 0.3 0.4" pos="0 0 -0.4" mass="0.5"/>
      <geom name="vane_look" type="sphere" size="0.05" contype="0" conaffinity="0" mass="0.01"/>
    </body>
    <body name="post" pos="-5 0 1.1">
      <geom name="post_box" type="box" size="0.2 0.2 1"/>
    </body>
    <body name="kite" mocap="true" pos="-5 3 2">
      <geom name="kite_box" type="box" size="0.3 0.3 0.3"/>
    </body>
  </worldbody>
</mujoco>
)";
  }
  return p;
}

mujoco_robot_options wind_robot() {
  mujoco_robot_options o;
  o.model = wind_model();
  o.keyframe = ""; // the model's own qpos0
  return o;
}

// A wind of `speed` m/s toward +x, steady unless gusty, over the floor.
std::shared_ptr<const flow_velocity> steady_wind(double speed, double gustiness = 0.0) {
  return std::make_shared<const wind_flow>(cvc::algo::wind_state{speed, 0.0, gustiness}, 0.0);
}

// Air that blows `speed` m/s toward +x from time `from` on, and is still before it.
class wind_from : public flow_velocity {
public:
  wind_from(double speed, double from) : _speed(speed), _from(from) {}
  vec3 velocity(const vec3 &p, double t) const override {
    (void)p;
    return t >= _from ? vec3{_speed, 0.0, 0.0} : vec3{};
  }
  std::uint64_t digest() const override { return 0x77696e64ull; }

private:
  double _speed, _from;
};

} // namespace

TEST(MujocoRobotWind, TheDragOnABoxIsTheDragFormula) {
  NEED_MUJOCO();
  mujoco_robot r(wind_robot());
  const int crate = r.body("crate");
  ASSERT_GE(crate, 0);
  const double z = r.body_position(crate).z; // the crate's centre, its box's
  r.set_wind(steady_wind(20.0));
  EXPECT_EQ(r.wind_force().x, 0.0); // nothing before the first step
  r.step();
  // At rest and square to the wind: 1/2 rho C_d A u^2 with A its 0.5 m face and u the wind at its
  // centre (the profile there). The vane, face on to the wind, takes its 0.6 x 0.8 m. The post and
  // the kite, welded to the world and mocap, take none.
  const double u = 20.0 * cvc::algo::wind_profile(z);
  const double crate_f = 0.5 * 1.225 * 1.0 * 0.25 * u * u;
  const double uv = 20.0 * cvc::algo::wind_profile(1.1); // the vane's centre, 0.4 m under 1.5
  const double vane_f = 0.5 * 1.225 * 1.0 * (0.6 * 0.8) * uv * uv;
  std::printf("drag: crate %.4f N (u %.3f m/s at %.3f m), vane %.4f N; robot %.4f N\n", crate_f, u,
              z, vane_f, r.wind_force().x);
  EXPECT_NEAR(r.wind_force().x, crate_f + vane_f, 1e-9 * (crate_f + vane_f));
  EXPECT_NEAR(r.wind_force().y, 0.0, 1e-12);
  EXPECT_NEAR(r.wind_force().z, 0.0, 1e-12);
  // A visual-only geom takes none, and drag needs a C_d: 0 makes none.
  r.set_wind(steady_wind(20.0), 0.0, 0.0);
  r.step();
  EXPECT_EQ(r.wind_force().x, 0.0);
  EXPECT_THROW(r.set_wind(steady_wind(20.0), 0.0, -1.0), cvc::physics_error);
  EXPECT_THROW(r.set_wind(steady_wind(20.0), 0.0, 1.0, 0.0), cvc::physics_error);
}

TEST(MujocoRobotWind, TheWindPushesTheRobotDownwind) {
  NEED_MUJOCO();
  mujoco_robot calm(wind_robot()), blown(wind_robot());
  blown.set_wind(steady_wind(12.0));
  const int crate = calm.body("crate");
  const int swing = 7; // the hinge's qpos, after the crate's free joint
  const vec3 start = calm.body_position(crate);
  calm.step(1000); // 2 s
  blown.step(1000);
  const vec3 c = calm.body_position(crate) - start, b = blown.body_position(crate) - start;
  const double swing_calm = calm.qpos()[swing], swing_blown = blown.qpos()[swing];
  std::printf("in 2 s: still air %.4f m, 12 m/s %.4f m downwind (across %.2e m); the vane %.4f vs "
              "%.4f rad\n",
              c.x, b.x, b.y, swing_calm, swing_blown);
  // The crate (7.7 N of wind on 2.9 N of friction, under the 9.8 N that would tip it) slides
  // downwind; in still air it stays.
  EXPECT_LT(std::fabs(c.x), 1e-3);
  EXPECT_GT(b.x, 1.0);
  EXPECT_LT(std::fabs(b.y), 1e-6);
  // The vane swings downwind (about -y: its face moves toward +x), in still air it hangs.
  EXPECT_LT(std::fabs(swing_calm), 1e-6);
  EXPECT_LT(swing_blown, -0.05);
  // Over the run the wind did work on the robot, booked as external work: the books still close.
  const mujoco_books books = blown.books();
  std::printf("books: external %.4f J, residual %.2e J\n", books.external, books.residual());
  EXPECT_GT(books.external, 1.0);
  EXPECT_LT(std::fabs(books.residual()), 0.02 * books.external);
}

TEST(MujocoRobotWind, StillAirAndNoDragStepAsWithoutWind) {
  NEED_MUJOCO();
  // Never set, set to null, and a wind with no drag (its forces all 0, the poses read every step):
  // the same bits.
  mujoco_robot a(wind_robot()), b(wind_robot()), c(wind_robot());
  b.set_wind(steady_wind(20.0));
  b.set_wind(nullptr);
  c.set_wind(steady_wind(20.0), 0.0, 0.0);
  const int crate = a.body("crate");
  for (mujoco_robot *r : {&a, &b, &c}) {
    r->apply_wrench(crate, {0.0, 3.0, 0.0}); // a push of its own, which the wind leaves alone
    r->step(500);
  }
  std::vector<double> qa = a.qpos(), qb = b.qpos(), qc = c.qpos();
  EXPECT_TRUE(same_bits(qa, qb));
  EXPECT_TRUE(same_bits(qa, qc));
  EXPECT_TRUE(same_bits(a.qvel(), c.qvel()));
}

TEST(MujocoRobotWind, GustsReachTheRobotAtItsTimeOffset) {
  NEED_MUJOCO();
  // The gusts: the wind's push on the resting crate rises and falls with them.
  {
    mujoco_robot r(wind_robot());
    r.set_wind(steady_wind(10.0, 0.5));
    double lo = 1e300, hi = 0.0;
    for (int k = 0; k < 2500; ++k) { // 5 s
      r.step();
      lo = std::min(lo, r.wind_force().x);
      hi = std::max(hi, r.wind_force().x);
    }
    std::printf("gusty 10 m/s: the push ran %.3f to %.3f N\n", lo, hi);
    EXPECT_GT(hi, 1.3 * lo);
  }
  // The time it reads is the robot's plus the offset: air that starts blowing at t = 5 pushes a
  // robot told the scene's clock read 5 when it started, and not one told 0.
  mujoco_robot late(wind_robot()), now(wind_robot());
  late.set_wind(std::make_shared<const wind_from>(15.0, 5.0));
  now.set_wind(std::make_shared<const wind_from>(15.0, 5.0), 5.0);
  late.step(100);
  now.step(100);
  EXPECT_LT(std::fabs(late.wind_force().x), 1e-9); // its own settling through still air
  EXPECT_GT(now.wind_force().x, 1.0);
}

// The wind's wrench acts for its step only: one step of a 20 m/s wind on the crate (21 N, over
// its 2.9 N of friction), then still air, leaves it where a robot never blown is, within the
// step's impulse. Were the wrench left in xfrc_applied it would push on, and add up, forever.
TEST(MujocoRobotWind, TheWindsPushEndsWithItsStep) {
  NEED_MUJOCO();
  mujoco_robot calm(wind_robot()), once(wind_robot());
  const int crate = calm.body("crate");
  const vec3 start = calm.body_position(crate);
  once.set_wind(steady_wind(20.0));
  once.step();
  EXPECT_GT(once.wind_force().x, 20.0);
  once.set_wind(nullptr);
  calm.step();
  calm.step(500); // 1 s
  once.step(500);
  const double moved = once.body_position(crate).x - start.x;
  const double still = calm.body_position(crate).x - start.x;
  std::printf("one step of 20 m/s, then 1 s of still air: %.5f m (never blown: %.5f m)\n", moved,
              still);
  EXPECT_LT(std::fabs(moved - still), 0.01);
  EXPECT_EQ(once.wind_force().x, 0.0);
}

// --- a robot in a Jolt world, both ways (mujoco_contact.h) -------------------------------------
//
// A Go2 standing under its servos in a cvc::physics::world: mujoco_world_contact fills its contact
// slots with the world's bodies near it before its steps and gives the world back what it did to
// them after, each world step (10 ms, five of the Go2's 2 ms steps). The world's floor is a static
// box whose top is the Go2's terrain, so the Go2 meets it in MuJoCo only.

namespace {

#define NEED_MUJOCO_AND_JOLT()                                                                     \
  do {                                                                                             \
    NEED_MUJOCO();                                                                                 \
    if (!backend_available(backend::jolt))                                                         \
      GTEST_SKIP() << "built without Jolt";                                                        \
  } while (0)

struct go2_world {
  world w;
  mujoco_robot r;
  std::vector<mujoco_world_touch> touches; // the last tick's
  explicit go2_world(const mujoco_robot_options &o) : w(config()), r(o) {
    body_desc floor{box{vec3{10.0, 10.0, 0.5}}, motion_type::static_, {0.0, 0.0, -0.5}};
    w.add_body(floor);
  }
  static world_config config() {
    world_config c;
    c.backend = backend::jolt;
    c.fixed_dt = 0.01;
    return c;
  }
  void tick() {
    mujoco_world_contact c(w, r);
    c.fill(5);
    r.step(5);
    touches = c.give_back();
    w.step();
  }
  body_id add(const body_desc &d) { return w.add_body(d); }
};

mujoco_robot_options go2_with_slots() {
  mujoco_robot_options o = go2_on(plane(0.0));
  o.contact_slots = 8;
  return o;
}

} // namespace

// A 3 kg crate dropped on the Go2's back rests there: what the Go2's back gives it each world
// step holds it up against the world's gravity, and the Go2's feet carry the crate's weight too.
TEST(MujocoWorldContact, ACrateDroppedOnAGo2RestsOnItsBack) {
  NEED_MUJOCO_AND_JOLT();
  go2_world g(go2_with_slots());
  for (int k = 0; k < 50; ++k) // settled under its servos
    g.tick();
  const int base = g.r.body("base");
  const vec3 back = g.r.body_position(base);
  body_desc crate{box{vec3{0.12, 0.08, 0.05}}, motion_type::dynamic, back + vec3{0.0, 0.0, 0.25}};
  crate.mass = 3.0;
  crate.allow_sleeping = false;
  const body_id id = g.add(crate);
  double lifted = 0.0; // N s up, over the last second
  double feet = 0.0;   // the terrain's push on the robot, its mean over the last second's steps
  for (int k = 0; k < 300; ++k) {
    if (k < 200) {
      g.tick();
      continue;
    }
    mujoco_world_contact c(g.w, g.r); // a tick, a step at a time
    c.fill(5);
    for (int n = 0; n < 5; ++n) {
      g.r.step(1);
      for (const mujoco_contact &m : g.r.contacts()) {
        if (m.geom[0] == g.r.terrain_geom())
          feet += m.force.z / 500.0;
        else if (m.geom[1] == g.r.terrain_geom())
          feet -= m.force.z / 500.0;
      }
    }
    g.touches = c.give_back();
    g.w.step();
    for (const mujoco_world_touch &t : g.touches)
      if (t.body == id)
        lifted += t.impulse.z;
  }
  const body_state s = g.w.state(id);
  const vec3 now = g.r.body_position(base);
  const double riding = s.linear_velocity.z - g.r.base_velocity().z; // against its back
  const double weight = 3.0 * 9.80665;
  std::printf("go2 + crate: the crate %.3f m over the base, at %.4f m/s up (%.4f against its "
              "back); %.2f N s up in 1 s (its weight %.2f N); the base %.4f m lower; the feet "
              "carry %.1f N (robot %.1f N)\n",
              s.position.z - now.z, s.linear_velocity.z, riding, lifted, weight, back.z - now.z,
              feet, g.r.mass() * 9.81);
  EXPECT_GT(s.position.z - now.z, 0.05) << "on its back, not through it";
  EXPECT_LT(std::fabs(riding), 0.05) << "at rest on its back";
  EXPECT_NEAR(lifted, weight * 1.0, 0.05 * weight) << "its back holds the crate's weight";
  EXPECT_NEAR(feet, g.r.mass() * 9.81 + weight, 0.03 * (g.r.mass() * 9.81 + weight))
      << "the feet carry both";
  EXPECT_GT(back.z - now.z, 0.0) << "the legs give a little under it";
}

// A slot's contacts give back the share of the closing speed its restitution says, down to what a
// step can damp (mujoco_robot::least_restitution): a weightless ball thrown at the floor at 2 m/s
// leaves it at e times that. MuJoCo's default contact (critically damped) gave back exp(-2).
TEST(MujocoRobot, ASlotBouncesAsItsRestitutionSays) {
  NEED_MUJOCO();
  EXPECT_NEAR(mujoco_contact_restitution(1.0), std::exp(-2.0), 1e-12);
  EXPECT_NEAR(mujoco_contact_restitution(0.0), 1.0, 1e-12);
  for (const double e : {0.01, 0.135, 0.3, 0.9})
    EXPECT_NEAR(mujoco_contact_restitution(mujoco_restitution_damping(e)), e, 1e-9);
  EXPECT_NEAR(mujoco_contact_restitution(1.0 - 1e-6), std::exp(-2.0), 1e-5) << "continuous at 1";
  EXPECT_NEAR(mujoco_contact_restitution(1.0 + 1e-6), std::exp(-2.0), 1e-5);

  mujoco_robot r(go2_with_slots());
  const double least = r.least_restitution();
  std::printf("slot bounce: least restitution at dt %.4f s: %.4f\n", r.timestep(), least);
  EXPECT_LT(least, 0.06) << "the Go2's step damps nearly all of it";
  for (const double e : {0.0, 0.3, 0.6, 0.9}) {
    r.reset();
    mujoco_slot s;
    s.position = {1.5, 0.0, 0.3}; // well away from the Go2
    s.geoms[0].shape = mujoco_slot_shape::sphere;
    s.geoms[0].size = {0.1, 0.0, 0.0};
    s.geoms[0].restitution = e;
    s.mass = 1.0;
    s.velocity = {0.0, 0.0, -2.0};
    s.weightless = true; // the floor alone acts on it
    r.set_slot(0, s);
    double out = 0.0;
    for (int i = 0; i < 500; ++i) { // 1 s
      r.step();
      out = std::max(out, r.slot_state(0).velocity.z);
    }
    std::printf("slot bounce: restitution %.2f: it left the floor at %.4f m/s (%.4f of 2)\n", e,
                out, out / 2.0);
    EXPECT_NEAR(out / 2.0, std::max(e, least), 0.03);
  }
}

// A 2 kg ball thrown at the Go2's side at 4 m/s is stopped: what the Go2 gave it is the ball's
// momentum change in the world, and the Go2 takes the rest of the ball's momentum.
TEST(MujocoWorldContact, ABallThrownAtAGo2IsStopped) {
  NEED_MUJOCO_AND_JOLT();
  go2_world g(go2_with_slots());
  for (int k = 0; k < 50; ++k)
    g.tick();
  const int base = g.r.body("base");
  const vec3 at = g.r.body_position(base);
  body_desc ball{sphere{0.08}, motion_type::dynamic, at + vec3{0.0, -0.45, 0.02}};
  ball.mass = 2.0;
  ball.linear_velocity = vec3{0.0, 4.0, 0.0};
  ball.linear_damping = 0.0;
  ball.allow_sleeping = false;
  const body_id id = g.add(ball);
  vec3 given;
  double changed = 0.0; // the ball's momentum change across, over the ticks the Go2 touched it
  int contact_steps = 0;
  double peak = 0.0;
  for (int k = 0; k < 40; ++k) { // 0.4 s
    const double before = g.w.state(id).linear_velocity.y;
    g.tick();
    bool touched = false;
    for (const mujoco_world_touch &t : g.touches)
      if (t.body == id) {
        given = given + t.impulse;
        contact_steps += t.contacts;
        peak = std::max(peak, t.peak_force);
        touched = true;
      }
    if (touched)
      changed += 2.0 * (g.w.state(id).linear_velocity.y - before);
  }
  const vec3 v = g.w.state(id).linear_velocity;
  const vec3 moved = g.r.body_position(base) - at;
  std::printf("go2 + ball: %d contact steps, %.3f N s across (the ball's change then %.3f), peak "
              "%.0f N; the ball at %.3f m/s across; the base %.4f m across\n",
              contact_steps, given.y, changed, peak, v.y, moved.y);
  EXPECT_GT(contact_steps, 0);
  EXPECT_LT(v.y, 1.0) << "stopped";
  EXPECT_NEAR(given.y, changed, 1e-3 * 8.0) << "what it was given is what it lost";
  EXPECT_GT(moved.y, 0.005) << "the Go2 pushed aside";
}

// A ball of a bouncy material (restitution 0.8) thrown at the Go2's side bounces back off it,
// where a ball of restitution 0 stays with the Go2's side. Its slot takes the material's
// restitution (against the robot's 0 by the world's rule, max); the world's ball takes the
// impulse. They part at less than 0.8 of the speed they met at: the Go2's body is not a rigid
// one, and its legs' servos act over the contact.
TEST(MujocoWorldContact, ABouncyBallBouncesOffAGo2) {
  NEED_MUJOCO_AND_JOLT();
  const auto run = [](float restitution) {
    go2_world g(go2_with_slots());
    const material_id m = g.w.add_material({"ball", 0.6f, restitution});
    for (int k = 0; k < 50; ++k)
      g.tick();
    const int base = g.r.body("base");
    const vec3 at = g.r.body_position(base);
    body_desc ball{sphere{0.08}, motion_type::dynamic, at + vec3{0.0, -0.45, 0.02}};
    ball.mass = 2.0;
    ball.linear_velocity = vec3{0.0, 4.0, 0.0};
    ball.linear_damping = 0.0;
    ball.allow_sleeping = false;
    ball.material = m;
    const body_id id = g.add(ball);
    double met = 0.0, parted = 0.0; // the closing speed across, then the parting speed
    bool touched = false;
    int ticks = 0; // touching
    for (int k = 0; k < 40; ++k) {
      const double closing = g.w.state(id).linear_velocity.y - g.r.base_velocity().y;
      g.tick();
      const bool now = std::any_of(g.touches.begin(), g.touches.end(),
                                   [id](const mujoco_world_touch &t) { return t.body == id; });
      if (now && !touched && met == 0.0)
        met = closing;
      if (touched && !now) {
        parted = g.r.base_velocity().y - g.w.state(id).linear_velocity.y;
        break;
      }
      touched = now;
      ticks += now ? 1 : 0;
    }
    return std::make_tuple(met, parted, ticks);
  };
  const auto [met0, parted0, ticks0] = run(0.0f);
  const auto [met8, parted8, ticks8] = run(0.8f);
  std::printf("go2 + ball, restitution 0: met at %.3f m/s, parted at %.3f (%.3f); restitution 0.8: "
              "met at %.3f, parted at %.3f (%.3f) after %d ticks of 10 ms touching\n",
              met0, parted0, parted0 / met0, met8, parted8, parted8 / met8, ticks8);
  (void)ticks0;
  EXPECT_GT(met8, 3.5);
  EXPECT_GT(parted8 / met8, 0.25) << "it bounced off";
  EXPECT_LT(parted0 / met0, 0.05) << "it did not";
}

// A static wall of the world holds a Go2 pushed into it on ice: its slots carry the wall (a box
// as itself; a mesh 4 cm thick by its near face, its far face left out), so the Go2's body meets
// it in MuJoCo at its face. Without the world's statics in its slots the Go2 slides on through.
TEST(MujocoWorldContact, AStaticWallHoldsAGo2PushedIntoIt) {
  NEED_MUJOCO_AND_JOLT();
  enum class wall_kind { box_wall, thin_mesh, none };
  struct result {
    double base = 0.0;  // the base's x at the end
    double front = 0.0; // the furthest point where it touched the wall
    int touching = 0;   // world steps
  };
  const auto run = [](wall_kind kind) {
    go2_world g(go2_with_slots());
    g.r.set_ground_friction({0.1}); // ice: 60 N slides it
    if (kind == wall_kind::thin_mesh) {
      // Faces at x = 0.45 (facing -x) and 0.49 (facing +x), 2 m wide, 1 m high.
      auto m = std::make_shared<cvc::geometry>();
      for (const double x : {0.45, 0.49})
        for (const double y : {-1.0, 1.0})
          for (const double z : {0.0, 1.0})
            m->points().push_back({{x, y, z}}); // point 4 (x is 0.49) + 2 (y is 1) + (z is 1)
      m->quads() = {{{0, 1, 3, 2}}, {{6, 7, 5, 4}}};
      g.add({mesh{m}, motion_type::static_});
    } else { // its face at 0.45
      g.add({box{vec3{0.1, 1.0, 0.5}}, motion_type::static_, {0.55, 0.0, 0.5}});
    }
    const int base = g.r.body("base");
    result out;
    out.front = -1e9;
    for (int k = 0; k < 150; ++k) { // 1.5 s, a 60 N push along +x from 0.2 s
      if (k == 20)
        g.r.apply_wrench(base, {60.0, 0.0, 0.0});
      mujoco_contact_options o;
      o.statics = kind != wall_kind::none;
      mujoco_world_contact c(g.w, g.r, o);
      c.fill(5);
      g.r.step(5);
      g.touches = c.give_back();
      g.w.step();
      bool touched = false;
      for (const mujoco_world_touch &t : g.touches)
        if (t.face) {
          out.front = std::max(out.front, t.point.x);
          touched = true;
        }
      out.touching += touched ? 1 : 0;
    }
    out.base = g.r.body_position(base).x;
    return out;
  };
  const result held = run(wall_kind::box_wall), thin = run(wall_kind::thin_mesh),
               through = run(wall_kind::none);
  std::printf("go2 + wall: pushed 1.3 s at 60 N on ice into a wall whose face is at x = 0.45: a "
              "box, the base at x = %.3f, touching it at x <= %.3f on %d steps; a mesh 4 cm "
              "thick, %.3f, at x <= %.3f on %d; without the statics the base at %.3f\n",
              held.base, held.front, held.touching, thin.base, thin.front, thin.touching,
              through.base);
  EXPECT_GT(held.touching, 0);
  EXPECT_NEAR(held.front, 0.45, 0.02) << "held at the wall's face";
  EXPECT_GT(thin.touching, 0);
  EXPECT_NEAR(thin.front, 0.45, 0.02) << "held at the thin wall's near face";
  EXPECT_NEAR(thin.base, held.base, 0.02) << "as the box holds it";
  EXPECT_GT(through.base, held.base + 0.2) << "without the wall in MuJoCo it goes on";
}
