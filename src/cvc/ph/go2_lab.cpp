/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph's Go2 lab (inc/cvc/ph/go2_lab.h): the push in MuJoCo, the estimate, every candidate's
// forecasts, cards and ranking, every branch executed in MuJoCo, and the checks.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cvc/core/exception.h>
#include <cvc/ph/go2_lab.h>
#include <cvc/ph/rng.h>
#include <cvc/physics/legged_robot.h>
#include <exception>
#include <functional>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace cvc {
namespace ph {

namespace {

using cvc::physics::go2_gait_controller;
using cvc::physics::legged_controller;
using cvc::physics::legged_observation;
using cvc::physics::legged_robot;
using cvc::physics::mujoco_books;
using cvc::physics::quat;
using cvc::physics::vec3;
using clock_type = std::chrono::steady_clock;

constexpr int kJoints = 12, kLegs = 4;
const char *const kLegNames[kLegs] = {"FL", "FR", "RL", "RR"};
// The card's readout channels, per control step.
enum { kHeight, kTilt, kGrowth, kSideways, kChannels };

double seconds_since(clock_type::time_point t0) {
  return std::chrono::duration<double>(clock_type::now() - t0).count();
}

bool finite(const vec3 &v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// q's roll and pitch (rad), as the failure predicate reads them.
void attitude(const std::array<double, 4> &q, double &roll, double &pitch) {
  const double w = q[0], x = q[1], y = q[2], z = q[3];
  roll = std::atan2(2 * (w * x + y * z), 1 - 2 * (x * x + y * y));
  pitch = std::asin(std::max(-1.0, std::min(1.0, 2 * (w * y - z * x))));
}

std::array<double, 4> unit(double w, double x, double y, double z) {
  const double n = std::sqrt(w * w + x * x + y * y + z * z);
  return {w / n, x / n, y / n, z / n};
}

// v turned by the unit quaternion q (w, x, y, z).
vec3 turned(const std::array<double, 4> &q, const vec3 &v) {
  const vec3 u{q[1], q[2], q[3]};
  const vec3 a{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
  const vec3 t = a * 2.0;
  const vec3 b{u.y * t.z - u.z * t.y, u.z * t.x - u.x * t.z, u.x * t.y - u.y * t.x};
  return v + t * q[0] + b;
}

bool failed(const go2_lab_frame &f, const go2_lab_scenario &s) {
  return f.base_position[2] < s.fail_height || std::fabs(f.roll) > s.fail_tilt ||
         std::fabs(f.pitch) > s.fail_tilt;
}

go2_push_books books_between(const mujoco_books &a, const mujoco_books &b) {
  go2_push_books k;
  k.energy = b.energy_now - a.energy_now;
  k.actuators = b.actuators - a.actuators;
  k.contacts = b.contacts - a.contacts;
  k.damping = b.joint_damping - a.joint_damping;
  k.friction = b.joint_friction - a.joint_friction;
  k.other = (b.joint_limits - a.joint_limits) + (b.other - a.other) + (b.external - a.external);
  k.residual = k.energy - (k.actuators + k.contacts + k.damping + k.friction + k.other);
  return k;
}

void add(go2_push_books &a, const go2_push_books &b) {
  a.energy += b.energy;
  a.actuators += b.actuators;
  a.contacts += b.contacts;
  a.damping += b.damping;
  a.friction += b.friction;
  a.other += b.other;
  a.residual += b.residual;
}

// The base's sideways speed in its heading frame.
double sideways(const go2_lab_frame &f) {
  legged_observation o;
  o.base_rotation = {f.base_rotation[0], f.base_rotation[1], f.base_rotation[2],
                     f.base_rotation[3]};
  o.base_velocity = {f.base_velocity[0], f.base_velocity[1], f.base_velocity[2]};
  return cvc::physics::legged_heading_velocity(o).y;
}

// The consequences of a trajectory's control steps, frames[1 .. steps], for make_card.
std::vector<consequence> consequences_of(const std::vector<go2_lab_frame> &frames, int steps) {
  std::vector<consequence> c;
  const double e0 = frames.at(0).energy;
  for (int k = 1; k <= steps && k < static_cast<int>(frames.size()); ++k) {
    const go2_lab_frame &f = frames[k];
    consequence q;
    q.readout.assign(kChannels, 0.0);
    q.readout[kHeight] = f.base_position[2];
    q.readout[kTilt] = std::max(std::fabs(f.roll), std::fabs(f.pitch));
    q.readout[kGrowth] = f.energy - e0;
    q.readout[kSideways] = sideways(f);
    q.stored = f.energy;
    q.work = f.books.actuators;
    q.loss = -(f.books.contacts + f.books.damping + f.books.friction);
    q.residual = f.books.residual;
    c.push_back(q);
  }
  return c;
}

// Where each leg's drawn points are in MuJoCo: its hip, thigh and calf bodies (each body's frame
// is its joint's: go2.xml puts every joint at its body's origin) and its foot geom.
struct mujoco_layout {
  std::array<int, 3 * kLegs> bodies{};
  std::array<int, kLegs> feet{};
};

go2_lab_frame truth_frame(const legged_robot &g, const mujoco_layout &m, int step, double dt) {
  const cvc::physics::mujoco_robot &r = g.robot();
  go2_lab_frame f;
  f.step = step;
  f.time = step * dt;
  const vec3 p = r.base_position(), v = r.base_velocity();
  const quat q = r.base_rotation();
  f.base_position = {p.x, p.y, p.z};
  f.base_rotation = unit(q.w, q.x, q.y, q.z);
  f.base_velocity = {v.x, v.y, v.z};
  attitude(f.base_rotation, f.roll, f.pitch);
  const std::vector<double> a = g.joint_angles();
  std::copy(a.begin(), a.end(), f.joints.begin());
  for (int l = 0; l < kLegs; ++l) {
    for (int j = 0; j < 3; ++j) {
      const vec3 b = r.body_position(m.bodies[3 * l + j]);
      f.legs[4 * l + j] = {b.x, b.y, b.z};
    }
    const vec3 c = r.geom_position(m.feet[l]);
    f.legs[4 * l + 3] = {c.x, c.y, c.z};
  }
  f.energy = r.energy().total();
  return f;
}

// What every forecast shares, read only: the model and its contacts, the servos, the steps.
struct forecast_setup {
  std::shared_ptr<const floating_law> L;
  std::vector<foot_contact_options> contacts; // the feet, then the body points
  transition_opts t;
  int substeps = 4, per_control = 10, decision_step = 0, hold_steps = 0, settle_steps = 0;
  double h = 0.002, control_dt = 0.02, foot_radius = 0.022;
  std::array<double, kJoints> kp{}, kd{}, fmin{}, fmax{}, jmin{}, jmax{}, C{}, F{};
  bool clamp_targets = true;
  std::vector<double> pose;
  const go2_lab_scenario *scenario = nullptr;
};

go2_lab_frame model_frame(const forecast_setup &S, const double *x, int step) {
  const floating_law &L = *S.L;
  go2_lab_frame f;
  f.step = step;
  f.time = step * S.control_dt;
  f.base_position = {x[0], x[1], x[2]};
  const double *q = x + floating_law::rotation;
  f.base_rotation = unit(q[0], q[1], q[2], q[3]);
  attitude(f.base_rotation, f.roll, f.pitch);
  for (int j = 0; j < kJoints; ++j)
    f.joints[j] = x[floating_law::angles + j];
  vecd qpos, qvel;
  floating_coordinates(L, x, qpos, qvel);
  f.base_velocity = {qvel[0], qvel[1], qvel[2]};
  const std::vector<std::array<double, 3>> joints = L.joint_positions(x);
  for (int l = 0; l < kLegs; ++l) {
    for (int j = 0; j < 3; ++j)
      f.legs[4 * l + j] = joints[3 * l + j];
    std::array<double, 3> c = L.point(x, l); // the foot's lowest point; its centre is above it
    c[2] += S.foot_radius;
    f.legs[4 * l + 3] = c;
  }
  f.energy = L.energy(x);
  return f;
}

// What a forecast's controller reads from the predicted state: as legged_robot::observe reads
// MuJoCo's (the base's velocity in world axes, its spin turned into them), the feet down where
// their contacts push.
legged_observation observe(const forecast_setup &S, const composite &s,
                           const std::vector<int> &contacts, const vecd &x, double time) {
  vecd qpos, qvel;
  floating_coordinates(*S.L, x.data(), qpos, qvel);
  legged_observation o;
  o.base_position = {qpos[0], qpos[1], qpos[2]};
  const std::array<double, 4> q = unit(qpos[3], qpos[4], qpos[5], qpos[6]);
  o.base_rotation = {q[0], q[1], q[2], q[3]};
  o.base_velocity = {qvel[0], qvel[1], qvel[2]};
  o.base_spin = turned(q, {qvel[3], qvel[4], qvel[5]});
  o.q.assign(qpos.begin() + 7, qpos.end());
  o.dq.assign(qvel.begin() + 6, qvel.end());
  for (int l = 0; l < kLegs; ++l) {
    double e = 0;
    s.law(contacts[l]).effort(x.data() + s.state_offset(contacts[l]), &e);
    o.feet_down.push_back(e > 0 ? 1 : 0);
  }
  o.time = time;
  return o;
}

// One candidate's forecast from a start (qpos, qvel): the controller as it was at the decision,
// on the candidate's command (or the stand pose held), over the hold.
go2_lab_forecast run_forecast(const forecast_setup &S, const go2_lab_command &cmd,
                              const legged_controller &at_decision, const vecd &qpos0,
                              const vecd &qvel0) {
  const auto t0 = clock_type::now();
  const floating_law &L = *S.L;
  composite s;
  const int body = s.add_block(S.L, "go2");
  std::vector<int> contacts;
  for (int l = 0; l < kLegs; ++l)
    contacts.push_back(attach_foot(s, body, 3 * l, S.contacts[l], kLegNames[l]));
  for (size_t k = kLegs; k < S.contacts.size(); ++k) {
    const int p = static_cast<int>(k) - kLegs;
    contacts.push_back(
        attach_foot(s, body, L.point_port(p), S.contacts[k], L.spec().points[p].name));
  }
  vecd x(s.state_dim(), 0.0);
  {
    const vecd xb = floating_state(L, qpos0, qvel0);
    std::copy(xb.begin(), xb.end(), x.begin());
    // Each contact's compression: the floor (z = 0) less its point's height.
    for (int l = 0; l < kLegs; ++l)
      x[s.state_offset(contacts[l])] = -L.point(xb.data(), l)[2];
    for (size_t k = kLegs; k < contacts.size(); ++k)
      x[s.state_offset(contacts[k])] =
          -L.body_point_position(xb.data(), static_cast<int>(k) - kLegs)[2];
  }
  auto contact_energy = [&](const vecd &at) {
    double e = 0;
    for (int c : contacts)
      e += s.law(c).energy(at.data() + s.state_offset(c));
    return e;
  };
  std::unique_ptr<legged_controller> ctl = at_decision.clone();
  if (!cmd.stance)
    ctl->set_command(cmd.vx, cmd.vy, cmd.wz);

  go2_lab_forecast f;
  f.frames.push_back(model_frame(S, x.data(), S.decision_step));
  vecd u(s.input_dim(), 0.0), v0(L.dofs()), v1(L.dofs());
  double supplied = 0, joint_loss = 0, port_loss = 0, dry_loss = 0;
  // One model step and its books; a step that did not converge is taken again as two of half its
  // length, down to an eighth (go2_push_study's retakes).
  std::function<void(double, int)> advance = [&](double dt, int halvings) {
    const vecd start = x;
    transition_opts th = S.t;
    th.dt = dt;
    step_ledger g;
    const bool solved = step(s, th, u.data(), x.data(), &g).converged;
    if (!solved && halvings > 0) {
      ++f.retaken;
      x = start;
      advance(0.5 * dt, halvings - 1);
      advance(0.5 * dt, halvings - 1);
      return;
    }
    if (!solved)
      ++f.unsolved;
    supplied += g.supplied;
    joint_loss += g.block_loss;
    port_loss += g.port_loss;
    // The dry friction's share of the joints' loss, at the step's mean rate.
    L.velocity(start.data(), v0.data());
    L.velocity(x.data(), v1.data());
    for (int a = 0; a < kJoints; ++a) {
      const double w = 0.5 * (v0[6 + a] + v1[6 + a]);
      dry_loss += dt * std::min(S.C[a] * std::fabs(w), S.F[a]) * std::fabs(w);
    }
  };
  std::vector<double> target(kJoints);
  for (int k = 0; k < S.hold_steps; ++k) {
    const int at = S.decision_step + k;
    // The controller on the predicted observation, at the start of the control step (as
    // legged_robot runs it), or the stand pose held.
    if (cmd.stance)
      target = S.pose;
    else
      target =
          ctl->control(observe(S, s, contacts, x, static_cast<double>(at) * S.per_control * S.h));
    if (S.clamp_targets)
      for (int a = 0; a < kJoints; ++a)
        target[a] = std::max(S.jmin[a], std::min(S.jmax[a], target[a]));
    const double robot0 = L.energy(x.data()), contacts0 = contact_energy(x);
    supplied = joint_loss = port_loss = dry_loss = 0;
    for (int m = 0; m < S.per_control; ++m) {
      // MuJoCo's position servo on the predicted state, held over its step.
      L.velocity(x.data(), v0.data());
      for (int a = 0; a < kJoints; ++a)
        u[a] = std::max(S.fmin[a],
                        std::min(S.fmax[a], S.kp[a] * (target[a] - x[floating_law::angles + a]) -
                                                S.kd[a] * v0[6 + a]));
      for (int sub = 0; sub < S.substeps; ++sub)
        advance(S.t.dt, 3);
    }
    go2_lab_frame fr = model_frame(S, x.data(), at + 1);
    // The step's books: the inputs' work is the servos'; the joints' loss splits into the dry
    // friction's and the viscous damping's; the contacts took what their storage and their dampers
    // and friction did not keep.
    go2_push_books &b = fr.books;
    b.energy = fr.energy - robot0;
    b.actuators = supplied;
    b.friction = -std::min(dry_loss, joint_loss);
    b.damping = -(joint_loss + b.friction);
    b.contacts = -((contact_energy(x) - contacts0) + port_loss);
    b.residual = b.energy - (b.actuators + b.contacts + b.damping + b.friction);
    if (f.failure_step < 0 && at >= S.settle_steps && failed(fr, *S.scenario))
      f.failure_step = at;
    f.frames.push_back(fr);
  }
  f.seconds = seconds_since(t0);
  return f;
}

// What every branch shares, read only.
struct branch_setup {
  cvc::physics::legged_robot_options options;
  mujoco_layout layout;
  std::vector<double> pose;
  const go2_lab_scenario *scenario = nullptr;
  int runup_failure = -1;
};

// A candidate executed from the decision's snapshot, on `robot` (or a robot of its own built
// from the same options, which steps to the same bits): its command held, then the nominal one.
go2_lab_branch run_branch(const branch_setup &B, const go2_lab_command &cmd,
                          const legged_robot::snapshot &at_decision, legged_robot *robot) {
  const auto t0 = clock_type::now();
  const go2_lab_scenario &sc = *B.scenario;
  std::unique_ptr<legged_robot> own;
  if (!robot) {
    own = std::make_unique<legged_robot>(B.options);
    robot = own.get();
  }
  legged_robot &g = *robot;
  g.restore(at_decision);
  go2_lab_branch b;
  b.frames.push_back(truth_frame(g, B.layout, sc.decision_step, sc.control_dt));
  if (cmd.stance)
    g.set_joint_targets(B.pose);
  else
    g.set_command(cmd.vx, cmd.vy, cmd.wz);
  for (int k = sc.decision_step; k < sc.episode_steps; ++k) {
    if (k == sc.decision_step + sc.hold_steps)
      g.set_command(sc.nominal.x, sc.nominal.y, sc.nominal.z);
    const mujoco_books b0 = g.robot().books();
    g.step();
    go2_lab_frame f = truth_frame(g, B.layout, k + 1, sc.control_dt);
    f.books = books_between(b0, g.robot().books());
    if (b.failure_step < 0 && k >= sc.settle_steps && failed(f, sc))
      b.failure_step = k;
    b.frames.push_back(f);
  }
  if (B.runup_failure >= 0)
    b.failure_step = B.runup_failure;
  b.survival = b.failure_step < 0 ? sc.episode_steps : b.failure_step;
  b.recovered = b.failure_step < 0;
  b.digest = g.digest();
  b.seconds = seconds_since(t0);
  return b;
}

// Sensor noise, `scale` standard deviations of `n`, on a Go2's qpos and qvel (MuJoCo's free-joint
// coordinates: the base's rotation turned in its own axes, its angular velocity in them).
void add_noise(vecd &qpos, vecd &qvel, const go2_lab_noise &n, double scale, rng &g) {
  for (int j = 0; j < kJoints; ++j)
    qpos[7 + j] += scale * n.encoder * g.normal();
  for (int j = 0; j < kJoints; ++j)
    qvel[6 + j] += scale * n.joint_rate * g.normal();
  const double d[3] = {scale * n.orientation * g.normal(), scale * n.orientation * g.normal(),
                       scale * n.orientation * g.normal()};
  const double a = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  if (a > 0) {
    const double c = std::cos(0.5 * a), s = std::sin(0.5 * a) / a;
    const double w = qpos[3], x = qpos[4], y = qpos[5], z = qpos[6];
    const double dw = c, dx = s * d[0], dy = s * d[1], dz = s * d[2];
    const std::array<double, 4> q =
        unit(w * dw - x * dx - y * dy - z * dz, w * dx + x * dw + y * dz - z * dy,
             w * dy - x * dz + y * dw + z * dx, w * dz + x * dy - y * dx + z * dw);
    std::copy(q.begin(), q.end(), qpos.begin() + 3);
  }
  for (int k = 0; k < 3; ++k)
    qvel[3 + k] += scale * n.spin * g.normal();
  for (int k = 0; k < 3; ++k)
    qvel[k] += scale * n.velocity * g.normal();
  qpos[2] += scale * n.height * g.normal();
}

// Runs every task, on `threads` workers taking the next one in turn; each writes only its own
// slot, so the results do not depend on the count. The first task's exception is rethrown.
void run_tasks(const std::vector<std::function<void()>> &tasks, int threads) {
  std::atomic<size_t> next{0};
  std::vector<std::exception_ptr> errors(tasks.size());
  auto work = [&]() {
    for (size_t i = next++; i < tasks.size(); i = next++) {
      try {
        tasks[i]();
      } catch (...) {
        errors[i] = std::current_exception();
      }
    }
  };
  if (threads <= 1) {
    work();
  } else {
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t)
      pool.emplace_back(work);
    for (std::thread &t : pool)
      t.join();
  }
  for (const std::exception_ptr &e : errors)
    if (e)
      std::rethrow_exception(e);
}

std::string num(double v, const char *fmt = "%.6g") {
  char b[48];
  std::snprintf(b, sizeof b, fmt, v);
  return b;
}

std::string json_num(double v, const char *fmt = "%.7g") {
  return std::isfinite(v) ? num(v, fmt) : "null";
}

std::string json_string(const std::string &s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\')
      o += '\\';
    o += c;
  }
  return o + "\"";
}

} // namespace

std::vector<go2_lab_command> go2_lab_library(const vec3 &nominal) {
  return {{"nominal", false, nominal.x, nominal.y, nominal.z},
          {"hold", false, 0.0, 0.0, 0.0},
          {"forward", false, 0.5, 0.0, 0.0},
          {"backward", false, -0.4, 0.0, 0.0},
          {"left", false, 0.0, 0.3, 0.0},
          {"right", false, 0.0, -0.3, 0.0},
          {"turn-left", false, 0.0, 0.0, 0.75},
          {"turn-right", false, 0.0, 0.0, -0.75},
          {"default-stance", true, 0.0, 0.0, 0.0}};
}

std::vector<std::string> go2_lab_presets() {
  return {"lateral", "lateral-mild", "opposite", "frontal", "hard"};
}

go2_lab_scenario go2_lab_preset(const std::string &name, const std::string &model) {
  go2_lab_scenario s;
  s.model = model;
  if (name == "lateral")
    return s;
  if (name == "lateral-mild") {
    s.push = 1.75;
    return s;
  }
  if (name == "opposite") {
    s.push = 1.75;
    s.sign = -1;
    return s;
  }
  if (name == "frontal") {
    s.push = 2.0;
    s.axis = 0;
    s.sign = -1;
    return s;
  }
  if (name == "hard") {
    s.push = 2.5;
    return s;
  }
  throw std::invalid_argument("cvc::ph: no Go2 lab preset '" + name + "'");
}

std::vector<card_entry> go2_lab_card_spec() {
  return {{"min_height", summary::min, {kHeight}},
          {"max_tilt", summary::max, {kTilt}},
          {"energy_growth", summary::max, {kGrowth}},
          {"end_speed", summary::final_value, {kSideways}},
          {"actuator_work", summary::total_work, {}},
          {"dissipation", summary::total_loss, {}},
          {"ledger_residual", summary::max_residual, {}}};
}

void go2_lab_check(const go2_lab_scenario &s) {
  auto bad = [](const std::string &what) {
    throw std::invalid_argument("cvc::ph: a Go2 lab scenario " + what);
  };
  if (s.model.empty())
    bad("needs the Go2's model (the Menagerie's unitree_go2/scene.xml)");
  try {
    go2_gait_controller check(s.gait);
  } catch (const std::exception &e) {
    bad(std::string("has gait options the controller refuses: ") + e.what());
  }
  if (!finite(s.nominal))
    bad("needs a finite nominal command");
  if (!std::isfinite(s.push) || s.push < 0 || (s.axis != 0 && s.axis != 1) ||
      (s.sign != 1 && s.sign != -1))
    bad("pushes by a finite push >= 0 along x (axis 0) or y (1), with sign +1 or -1");
  if (s.push_step < 0 || s.decision_step < s.push_step || s.hold_steps < 1 ||
      s.decision_step + s.hold_steps > s.episode_steps || s.settle_steps < 0)
    bad("needs 0 <= push_step <= decision_step, hold_steps >= 1, decision_step + hold_steps <= "
        "episode_steps and settle_steps >= 0");
  if (!(s.control_dt > 0) || !std::isfinite(s.control_dt) ||
      std::fabs(s.control_dt - s.gait.control_period) > 1e-12)
    bad("needs control_dt > 0, the controller's period");
  std::set<std::string> names;
  for (const go2_lab_command &c : s.commands.empty() ? go2_lab_library(s.nominal) : s.commands) {
    if (c.name.empty() || !names.insert(c.name).second)
      bad("needs every command named, each name once");
    if (!std::isfinite(c.vx) || !std::isfinite(c.vy) || !std::isfinite(c.wz))
      bad("needs finite commands ('" + c.name + "')");
  }
  if (!s.fixed.empty() && !names.count(s.fixed))
    bad("compares against a fixed command '" + s.fixed + "' that is not a candidate");
  const go2_lab_noise &n = s.noise;
  for (double v : {n.encoder, n.joint_rate, n.orientation, n.spin, n.velocity, n.height})
    if (!std::isfinite(v) || v < 0)
      bad("needs finite noise >= 0");
  if (s.draws < 0 || s.fast_draws < 0 || !std::isfinite(s.draw_sigmas) || s.draw_sigmas < 0)
    bad("needs draws >= 0 and finite draw_sigmas >= 0");
  if (s.substeps < 1)
    bad("needs substeps >= 1");
  if (!std::isfinite(s.fail_height) || !(s.fail_tilt > 0) || !std::isfinite(s.fail_tilt))
    bad("needs a finite fail_height and fail_tilt > 0");
  if (s.threads < 0)
    bad("needs threads >= 0");
}

go2_lab_result run_go2_lab(const go2_lab_scenario &scenario) {
  go2_lab_check(scenario);
  if (!legged_robot::available())
    throw cvc::unsupported_exception("run_go2_lab needs a libcvc built with MuJoCo "
                                     "(CVC_WITH_MUJOCO)");
  const auto t_start = clock_type::now();
  go2_lab_result r;
  r.scenario = scenario;
  go2_lab_scenario &sc = r.scenario;
  if (sc.commands.empty())
    sc.commands = go2_lab_library(sc.nominal);
  if (sc.fast) {
    sc.body_contacts = false;
    sc.draws = std::min(sc.draws, sc.fast_draws);
  }
  const int nc = static_cast<int>(sc.commands.size());
  for (int c = 0; c < nc; ++c) {
    if (sc.commands[c].name == "nominal")
      r.nominal = c;
    if (sc.commands[c].name == sc.fixed)
      r.fixed = c;
  }

  // ── the truth's run-up ──────────────────────────────────────────────────────────────────────
  branch_setup B;
  B.scenario = &sc;
  B.options.model = sc.model;
  B.options.controller = std::make_shared<go2_gait_controller>(sc.gait);
  B.options.energy = true;
  legged_robot go2(B.options);
  const cvc::physics::mujoco_robot &mj = go2.robot();
  if (go2.joints() != kJoints || mj.nq() != 7 + kJoints || mj.nv() != 6 + kJoints)
    throw std::invalid_argument("cvc::ph: the Go2 lab's model is not the Menagerie's Go2");
  for (int l = 0; l < kLegs; ++l) {
    const char *part[3] = {"_hip", "_thigh", "_calf"};
    for (int j = 0; j < 3; ++j) {
      B.layout.bodies[3 * l + j] = mj.body(std::string(kLegNames[l]) + part[j]);
      if (B.layout.bodies[3 * l + j] < 0)
        throw std::invalid_argument("cvc::ph: the Go2 lab's model has no body " +
                                    std::string(kLegNames[l]) + part[j]);
    }
    B.layout.feet[l] = mj.geom(kLegNames[l]);
    if (B.layout.feet[l] < 0)
      throw std::invalid_argument("cvc::ph: the Go2 lab's model has no foot geom " +
                                  std::string(kLegNames[l]));
  }
  B.pose = go2.controller().servo().pose;
  go2.set_command(sc.nominal.x, sc.nominal.y, sc.nominal.z);
  auto push = [&]() {
    std::vector<double> qpos = mj.qpos(), qvel = mj.qvel();
    qvel[sc.axis] += sc.sign * sc.push;
    go2.robot().set_state(qpos, qvel); // the books begin again from the pushed state
  };
  r.runup.push_back(truth_frame(go2, B.layout, 0, sc.control_dt));
  for (int k = 0; k < sc.decision_step; ++k) {
    if (k == sc.push_step)
      push();
    const mujoco_books b0 = mj.books();
    go2.step();
    go2_lab_frame f = truth_frame(go2, B.layout, k + 1, sc.control_dt);
    f.books = books_between(b0, mj.books());
    if (r.runup_failure < 0 && k >= sc.settle_steps && failed(f, sc))
      r.runup_failure = k;
    r.runup.push_back(f);
  }
  if (sc.push_step == sc.decision_step)
    push();
  B.runup_failure = r.runup_failure;
  const legged_robot::snapshot decision = go2.save();
  const vecd qpos_true = mj.qpos(), qvel_true = mj.qvel();

  // ── the estimate and the draws ──────────────────────────────────────────────────────────────
  vecd qpos_est = qpos_true, qvel_est = qvel_true;
  {
    rng g = rng::derive(sc.seed, 1);
    add_noise(qpos_est, qvel_est, sc.noise, 1.0, g);
  }
  std::vector<vecd> starts_qpos{qpos_est}, starts_qvel{qvel_est};
  for (int d = 0; d < sc.draws; ++d) {
    rng g = rng::derive(sc.seed, 2 + static_cast<std::uint64_t>(d));
    vecd qp = qpos_est, qv = qvel_est;
    add_noise(qp, qv, sc.noise, sc.draw_sigmas, g);
    starts_qpos.push_back(qp);
    starts_qvel.push_back(qv);
  }
  for (int j = 0; j < kJoints; ++j) {
    r.estimate_joint_error =
        std::max(r.estimate_joint_error, std::fabs(qpos_est[7 + j] - qpos_true[7 + j]));
    r.estimate_rate_error =
        std::max(r.estimate_rate_error, std::fabs(qvel_est[6 + j] - qvel_true[6 + j]));
  }
  {
    double dot = 0;
    for (int k = 3; k < 7; ++k)
      dot += qpos_est[k] * qpos_true[k];
    r.estimate_orientation_error = 2 * std::acos(std::min(1.0, std::fabs(dot)));
    r.estimate_velocity_error =
        std::sqrt((qvel_est[0] - qvel_true[0]) * (qvel_est[0] - qvel_true[0]) +
                  (qvel_est[1] - qvel_true[1]) * (qvel_est[1] - qvel_true[1]) +
                  (qvel_est[2] - qvel_true[2]) * (qvel_est[2] - qvel_true[2]));
    r.estimate_height_error = std::fabs(qpos_est[2] - qpos_true[2]);
  }

  // ── the model ───────────────────────────────────────────────────────────────────────────────
  forecast_setup S;
  S.scenario = &sc;
  go2_body_options model_options;
  model_options.damping = std::isnan(sc.gait.joint_damping) ? 2.0 : sc.gait.joint_damping;
  model_options.dry_friction = sc.dry_friction;
  model_options.body_contacts = sc.body_contacts;
  S.L = go2_body_law(model_options);
  S.foot_radius = model_options.foot_radius;
  for (int l = 0; l < kLegs; ++l)
    S.contacts.push_back(go2_foot_contact(static_cast<go2_leg>(l)));
  for (int k = 0; k < S.L->points(); ++k)
    S.contacts.push_back(go2_body_contact(*S.L, k));
  S.h = mj.timestep();
  S.per_control = static_cast<int>(std::lround(sc.control_dt / S.h));
  S.substeps = sc.substeps;
  S.decision_step = sc.decision_step;
  S.hold_steps = sc.hold_steps;
  S.settle_steps = sc.settle_steps;
  S.control_dt = sc.control_dt;
  S.t.dt = S.h / sc.substeps;
  S.t.substeps = 1;
  S.t.coupling = coupling_scheme::cayley;
  S.t.order = split_order::inputs_with_coupling;
  S.t.solve.tol = 1e-10;
  S.t.solve.max_iter = 40;
  S.t.frozen_coupling = sc.frozen_coupling;
  const cvc::physics::legged_servo &servo = go2.controller().servo();
  S.clamp_targets = servo.clamp_targets;
  S.pose = B.pose;
  for (int j = 0; j < kJoints; ++j) {
    const int mj_joint = mj.joint(go2.joint_names()[j]);
    int a = -1;
    for (int i = 0; i < mj.actuators(); ++i)
      if (mj.actuator_joint(i) == mj_joint)
        a = i;
    if (a < 0 || mj.actuator_qpos(a) != 7 + j)
      throw std::invalid_argument("cvc::ph: the Go2 lab's model is not the Menagerie's Go2");
    S.kp[j] = mj.kp(a);
    S.kd[j] = mj.kd(a);
    S.fmin[j] = mj.force_min(a);
    S.fmax[j] = mj.force_max(a);
    S.jmin[j] = mj.joint_min(a);
    S.jmax[j] = mj.joint_max(a);
  }
  for (int l = 0; l < S.L->limbs(); ++l)
    for (size_t i = 0; i < S.L->spec().limbs[l].frictionloss.size(); ++i) {
      S.C[S.L->joint_offset(l) + i] = S.L->spec().limbs[l].friction_damping[i];
      S.F[S.L->joint_offset(l) + i] = S.L->spec().limbs[l].frictionloss[i];
    }
  {
    const std::array<double, 3> corner = go2_body_points().at(7).point; // the box's (+, +, +)
    r.base_half_extents = corner;
  }

  // ── the forecasts and the branches, in parallel ─────────────────────────────────────────────
  r.spec = go2_lab_card_spec();
  const int ns = 1 + sc.draws;
  std::vector<go2_lab_forecast> forecasts(static_cast<size_t>(nc) * ns);
  std::vector<action_card> cards(forecasts.size());
  std::vector<go2_lab_branch> branches(nc);
  std::vector<std::function<void()>> tasks;
  for (int c = 0; c < nc; ++c)
    for (int d = 0; d < ns; ++d)
      tasks.push_back([&, c, d]() {
        const size_t i = static_cast<size_t>(c) * ns + d;
        go2_lab_forecast f =
            run_forecast(S, sc.commands[c], *decision.controller, starts_qpos[d], starts_qvel[d]);
        cards[i] = make_card(sc.commands[c].name, consequences_of(f.frames, sc.hold_steps), r.spec);
        if (d > 0) // a draw keeps its card, not its trajectory
          f.frames.clear();
        forecasts[i] = std::move(f);
      });
  for (int c = 0; c < nc; ++c)
    tasks.push_back([&, c]() { branches[c] = run_branch(B, sc.commands[c], decision, nullptr); });
  r.threads = sc.threads > 0 ? sc.threads
                             : std::max(1, static_cast<int>(std::thread::hardware_concurrency()));
  r.threads = std::min<int>(r.threads, static_cast<int>(tasks.size()));
  {
    const auto t0 = clock_type::now();
    run_tasks(tasks, r.threads);
    r.parallel_seconds = seconds_since(t0);
  }

  // ── cards, bounds, ranking ──────────────────────────────────────────────────────────────────
  r.limits = {{"min_height", sc.fail_height, false}, {"max_tilt", sc.fail_tilt, true}};
  r.objective = card_objective{{"max_tilt"}, {1.0}, {}};
  std::vector<action_card> predicted, actual;
  std::vector<card_bounds> bounds, zero;
  for (int c = 0; c < nc; ++c) {
    go2_lab_candidate k;
    k.command = sc.commands[c];
    const size_t i0 = static_cast<size_t>(c) * ns;
    k.predicted = cards[i0];
    k.forecast = std::move(forecasts[i0]);
    k.bounds.delta.assign(r.spec.size(), 0.0);
    for (int d = 1; d < ns; ++d) {
      k.draws.push_back(cards[i0 + d]);
      for (size_t j = 0; j < r.spec.size(); ++j)
        k.bounds.delta[j] =
            std::max(k.bounds.delta[j], std::fabs(cards[i0 + d].values[j] - k.predicted.values[j]));
    }
    for (int d = 0; d < ns; ++d)
      r.forecast_seconds += forecasts[i0 + d].seconds;
    for (int d = 1; d < ns; ++d) {
      k.draws_retaken += forecasts[i0 + d].retaken;
      k.draws_unsolved += forecasts[i0 + d].unsolved;
    }
    k.branch = std::move(branches[c]);
    r.branch_seconds += k.branch.seconds;
    k.actual = make_card(k.command.name, consequences_of(k.branch.frames, sc.hold_steps), r.spec);
    // The forecast against the branch over the hold.
    double sum_j = 0, sum_h = 0, sum_t = 0;
    for (int s = 1; s <= sc.hold_steps; ++s) {
      const go2_lab_frame &pf = k.forecast.frames[s], &tf = k.branch.frames[s];
      double e = 0;
      for (int j = 0; j < kJoints; ++j)
        e += (pf.joints[j] - tf.joints[j]) * (pf.joints[j] - tf.joints[j]);
      sum_j += e;
      k.joint_rmse_steps.push_back(std::sqrt(e / kJoints));
      const double dh = pf.base_position[2] - tf.base_position[2];
      const double dt = std::max(std::fabs(pf.roll), std::fabs(pf.pitch)) -
                        std::max(std::fabs(tf.roll), std::fabs(tf.pitch));
      sum_h += dh * dh;
      sum_t += dt * dt;
      add(k.forecast_books, pf.books);
      add(k.truth_books, tf.books);
    }
    k.joint_rmse = std::sqrt(sum_j / (double(kJoints) * sc.hold_steps));
    k.height_rmse = std::sqrt(sum_h / sc.hold_steps);
    k.tilt_rmse = std::sqrt(sum_t / sc.hold_steps);
    {
      const go2_lab_frame &pf = k.forecast.frames[sc.hold_steps],
                          &tf = k.branch.frames[sc.hold_steps];
      double e = 0;
      for (int a = 0; a < 3; ++a)
        e += (pf.base_position[a] - tf.base_position[a]) *
             (pf.base_position[a] - tf.base_position[a]);
      k.position_error = std::sqrt(e);
    }
    for (size_t j = 0; j < r.spec.size(); ++j)
      if (std::fabs(k.predicted.values[j] - k.actual.values[j]) > k.bounds.delta[j])
        k.covered = false;
    predicted.push_back(k.predicted);
    actual.push_back(k.actual);
    bounds.push_back(k.bounds);
    zero.push_back({vecd(r.spec.size(), 0.0)});
    r.candidates.push_back(std::move(k));
  }
  r.predicted = rank_candidates(predicted, bounds, r.limits, r.objective);
  r.actual = rank_candidates(actual, zero, r.limits, r.objective);
  r.chosen = r.predicted.best;
  r.executed = r.chosen;
  for (int c = 0; c < nc && r.chosen < 0; ++c) // abstained: the lowest score not rejected
    if (r.predicted.feasible[c] != feasibility::rejected &&
        (r.executed < 0 || r.predicted.score[c] < r.predicted.score[r.executed]))
      r.executed = c;
  if (r.executed < 0)
    r.executed = r.nominal;
  if (r.chosen >= 0) {
    r.chosen_breaks_limit = r.actual.feasible[r.chosen] == feasibility::rejected;
    if (!r.chosen_breaks_limit && r.actual.best >= 0)
      r.regret = r.actual.score[r.chosen] - r.actual.score[r.actual.best];
  }
  // Every certified statement against the truth (as the microgrid lab checks them).
  for (int a = 0; a < nc; ++a) {
    if (r.predicted.feasible[a] != feasibility::unresolved) {
      ++r.certified_feasibility;
      if (r.predicted.feasible[a] != r.actual.feasible[a])
        ++r.wrong_feasibility;
    }
    for (int b = 0; b < nc; ++b)
      if (a != b && r.predicted.order[a][b] == 1) {
        ++r.certified_orders;
        if (!(r.actual.score[a] < r.actual.score[b]))
          ++r.wrong_orders;
      }
  }

  // ── the choice executed, and Table 12's rows ────────────────────────────────────────────────
  if (r.executed >= 0) {
    const go2_lab_branch again = run_branch(B, sc.commands[r.executed], decision, &go2);
    const go2_lab_branch &forced = r.candidates[r.executed].branch;
    r.replayed = again.digest == forced.digest && again.survival == forced.survival;
    r.survival_executed = forced.survival;
  } else {
    r.survival_executed = -1;
  }
  for (int c = 0; c < nc; ++c) {
    const go2_lab_branch &b = r.candidates[c].branch;
    if (r.oracle < 0 || b.survival > r.candidates[r.oracle].branch.survival)
      r.oracle = c;
    r.recoveries += b.recovered ? 1 : 0;
  }
  r.survival_oracle = r.candidates[r.oracle].branch.survival;
  for (const go2_lab_candidate &c : r.candidates)
    r.longest += c.branch.survival == r.survival_oracle ? 1 : 0;
  if (r.nominal >= 0)
    r.survival_nominal = r.candidates[r.nominal].branch.survival;
  if (r.fixed >= 0)
    r.survival_fixed = r.candidates[r.fixed].branch.survival;
  r.executed_longest = r.executed >= 0 && r.survival_executed == r.survival_oracle;
  r.shortfall = r.executed >= 0 ? r.survival_oracle - r.survival_executed : r.survival_oracle;
  r.seconds = seconds_since(t_start);
  return r;
}

std::string go2_lab_report(const go2_lab_result &r) {
  std::ostringstream o;
  const go2_lab_scenario &s = r.scenario;
  auto name = [&](int c) { return c >= 0 ? r.candidates[c].command.name : std::string("none"); };
  auto failure = [](int step) {
    return step < 0 ? std::string("none") : "step " + std::to_string(step);
  };
  o << "ph lab go2: push " << (s.sign > 0 ? "+" : "-") << num(s.push) << " m/s along "
    << (s.axis == 0 ? "x" : "y") << " at control step " << s.push_step << ", decision at "
    << s.decision_step << ", held " << s.hold_steps << " steps ("
    << num(s.hold_steps * s.control_dt) << " s), episode " << s.episode_steps << " steps; nominal ("
    << num(s.nominal.x) << ", " << num(s.nominal.y) << ", " << num(s.nominal.z) << ")\n";
  o << "  model: the floating Go2 on its feet"
    << (s.body_contacts ? " and 42 body points" : " only")
    << (s.dry_friction ? ", dry friction" : "") << ", " << s.substeps
    << " model steps per MuJoCo step; " << s.draws << " draws at " << num(s.draw_sigmas)
    << " sigma (seed " << s.seed << ")" << (s.fast ? " [fast]" : "") << "\n";
  o << "  run-up: failure " << failure(r.runup_failure)
    << "; the estimate's error at the decision: " << "joints "
    << num(1e3 * r.estimate_joint_error, "%.2f") << " mrad, rates "
    << num(r.estimate_rate_error, "%.3f") << " rad/s, rotation "
    << num(1e3 * r.estimate_orientation_error, "%.1f") << " mrad, velocity "
    << num(r.estimate_velocity_error, "%.3f") << " m/s, height "
    << num(1e3 * r.estimate_height_error, "%.2f") << " mm\n";
  o << "  cards (predicted +- bound | actual):\n";
  for (const go2_lab_candidate &c : r.candidates) {
    o << "    " << c.command.name << (c.covered ? "" : "  (a bound missed the truth)") << "\n";
    for (size_t j = 0; j < c.predicted.names.size(); ++j)
      o << "      " << c.predicted.names[j]
        << std::string(17 - std::min<size_t>(16, c.predicted.names[j].size()), ' ')
        << num(c.predicted.values[j], "%10.4f") << " +- " << num(c.bounds.delta[j], "%.2e") << " | "
        << num(c.actual.values[j], "%10.4f") << "\n";
  }
  o << "  ranking (min_height >= " << num(s.fail_height) << " m, max_tilt <= " << num(s.fail_tilt)
    << " rad, then the lowest max_tilt): " << to_string(r.predicted.outcome);
  for (size_t a = 0; a < r.candidates.size(); ++a)
    o << "; " << r.candidates[a].command.name << " " << to_string(r.predicted.feasible[a]) << " "
      << num(r.predicted.score[a], "%.3f") << " +- " << num(r.predicted.score_bound[a], "%.3f");
  o << "\n";
  o << "  chosen: " << (r.chosen >= 0 ? name(r.chosen) : std::string("none (abstain)"))
    << "; executed: " << name(r.executed)
    << (r.chosen < 0 && r.executed >= 0
            ? (r.executed == r.nominal && r.predicted.feasible[r.executed] == feasibility::rejected
                   ? " (every candidate rejected: the nominal continuation)"
                   : " (uncertified: the lowest score not rejected)")
            : "")
    << (r.executed >= 0 ? (r.replayed ? ", its forced branch again to the bit"
                                      : ", NOT its forced branch's bits")
                        : "")
    << "; the truth's best: " << name(r.actual.best);
  if (r.chosen_breaks_limit)
    o << "; the choice BREAKS a limit in the truth";
  else if (std::isfinite(r.regret))
    o << "; regret " << num(r.regret, "%.4f") << " rad";
  o << "\n";
  o << "  certificates against the truth: " << r.certified_orders - r.wrong_orders << "/"
    << r.certified_orders << " orders, " << r.certified_feasibility - r.wrong_feasibility << "/"
    << r.certified_feasibility << " feasibility verdicts hold\n";
  o << "  branches in MuJoCo (survival of " << s.episode_steps
    << " control steps; failure predicted in the hold / MuJoCo's):\n";
  for (int c = 0; c < static_cast<int>(r.candidates.size()); ++c) {
    const go2_lab_candidate &k = r.candidates[c];
    o << "    " << k.command.name
      << std::string(16 - std::min<size_t>(15, k.command.name.size()), ' ')
      << (k.branch.recovered ? "recovers"
                             : "fails at step " + std::to_string(k.branch.failure_step))
      << ", survival " << k.branch.survival << "; forecast failure "
      << failure(k.forecast.failure_step) << (c == r.executed ? "  (executed)" : "") << "\n";
  }
  o << "  Table 12 here: executed " << r.survival_executed << ", nominal continuation "
    << r.survival_nominal << ", fixed (" << (r.fixed >= 0 ? s.fixed : std::string("none")) << ") "
    << r.survival_fixed << ", oracle " << r.survival_oracle << " (" << name(r.oracle) << "; "
    << r.longest << " of " << r.candidates.size() << " branches as long, " << r.recoveries
    << " recover); shortfall " << r.shortfall
    << (r.executed_longest ? " (the executed branch is a longest)" : "") << "\n";
  o << "  forecast vs MuJoCo over the hold (joints RMSE mrad, base height mm, tilt mrad, position "
       "at the end mm; books J, forecast / MuJoCo):\n";
  for (const go2_lab_candidate &k : r.candidates) {
    const go2_push_books &f = k.forecast_books, &t = k.truth_books;
    o << "    " << k.command.name
      << std::string(16 - std::min<size_t>(15, k.command.name.size()), ' ')
      << num(1e3 * k.joint_rmse, "%6.1f") << " " << num(1e3 * k.height_rmse, "%6.1f") << " "
      << num(1e3 * k.tilt_rmse, "%6.1f") << " " << num(1e3 * k.position_error, "%6.0f")
      << " | energy " << num(f.energy, "%.2f") << " / " << num(t.energy, "%.2f") << ", actuators "
      << num(f.actuators, "%.2f") << " / " << num(t.actuators, "%.2f") << ", contacts "
      << num(f.contacts, "%.2f") << " / " << num(t.contacts, "%.2f") << ", damping "
      << num(f.damping, "%.2f") << " / " << num(t.damping, "%.2f") << ", dry friction "
      << num(f.friction, "%.2f") << " / " << num(t.friction, "%.2f") << ", residual "
      << num(f.residual, "%.1e") << " / " << num(t.residual, "%.1e") << " (retaken "
      << k.forecast.retaken << ", unsolved " << k.forecast.unsolved << "; the draws "
      << k.draws_retaken << ", " << k.draws_unsolved << ")\n";
  }
  o << "  time: " << num(r.seconds, "%.1f") << " s (" << num(r.parallel_seconds, "%.1f") << " s on "
    << r.threads << " threads; forecasts " << num(r.forecast_seconds, "%.1f") << " s and branches "
    << num(r.branch_seconds, "%.1f") << " s, summed)\n";
  return o.str();
}

std::string go2_lab_json(const go2_lab_result &r) {
  std::ostringstream o;
  const go2_lab_scenario &s = r.scenario;
  auto list = [&](const double *v, size_t n, const char *fmt) {
    o << "[";
    for (size_t i = 0; i < n; ++i)
      o << (i ? "," : "") << json_num(v[i], fmt);
    o << "]";
  };
  auto books = [&](const go2_push_books &b) {
    o << "{\"energy\":" << json_num(b.energy) << ",\"actuators\":" << json_num(b.actuators)
      << ",\"contacts\":" << json_num(b.contacts) << ",\"damping\":" << json_num(b.damping)
      << ",\"friction\":" << json_num(b.friction) << ",\"other\":" << json_num(b.other)
      << ",\"residual\":" << json_num(b.residual) << "}";
  };
  // A trajectory, columnar.
  auto trajectory = [&](const std::vector<go2_lab_frame> &fs) {
    o << "{\"step0\":" << (fs.empty() ? 0 : fs.front().step) << ",\"time\":[";
    for (size_t i = 0; i < fs.size(); ++i)
      o << (i ? "," : "") << json_num(fs[i].time, "%.6g");
    o << "],\"base\":[";
    for (size_t i = 0; i < fs.size(); ++i) {
      const double b[7] = {fs[i].base_position[0], fs[i].base_position[1], fs[i].base_position[2],
                           fs[i].base_rotation[0], fs[i].base_rotation[1], fs[i].base_rotation[2],
                           fs[i].base_rotation[3]};
      o << (i ? "," : "");
      list(b, 7, "%.6g");
    }
    o << "],\"velocity\":[";
    for (size_t i = 0; i < fs.size(); ++i) {
      o << (i ? "," : "");
      list(fs[i].base_velocity.data(), 3, "%.5g");
    }
    o << "],\"roll\":[";
    for (size_t i = 0; i < fs.size(); ++i)
      o << (i ? "," : "") << json_num(fs[i].roll, "%.5g");
    o << "],\"pitch\":[";
    for (size_t i = 0; i < fs.size(); ++i)
      o << (i ? "," : "") << json_num(fs[i].pitch, "%.5g");
    o << "],\"joints\":[";
    for (size_t i = 0; i < fs.size(); ++i) {
      o << (i ? "," : "");
      list(fs[i].joints.data(), 12, "%.5g");
    }
    o << "],\"legs\":[";
    for (size_t i = 0; i < fs.size(); ++i) {
      o << (i ? "," : "");
      list(fs[i].legs[0].data(), 48, "%.5g");
    }
    o << "],\"energy\":[";
    for (size_t i = 0; i < fs.size(); ++i)
      o << (i ? "," : "") << json_num(fs[i].energy, "%.6g");
    o << "],\"books\":[";
    for (size_t i = 0; i < fs.size(); ++i) {
      const go2_push_books &b = fs[i].books;
      const double v[7] = {b.energy,   b.actuators, b.contacts, b.damping,
                           b.friction, b.other,     b.residual};
      o << (i ? "," : "");
      list(v, 7, "%.5g");
    }
    o << "]}";
  };
  auto label = [&](int c) {
    return c >= 0 ? json_string(r.candidates[c].command.name) : std::string("null");
  };
  const go2_lab_noise &n = s.noise;
  o << "{\"scenario\":{\"model\":" << json_string(s.model) << ",\"push\":" << json_num(s.push)
    << ",\"axis\":\"" << (s.axis == 0 ? "x" : "y") << "\",\"sign\":" << s.sign << ",\"nominal\":["
    << json_num(s.nominal.x) << "," << json_num(s.nominal.y) << "," << json_num(s.nominal.z)
    << "],\"push_step\":" << s.push_step << ",\"decision_step\":" << s.decision_step
    << ",\"hold_steps\":" << s.hold_steps << ",\"episode_steps\":" << s.episode_steps
    << ",\"settle_steps\":" << s.settle_steps << ",\"control_dt\":" << json_num(s.control_dt)
    << ",\"fixed\":" << json_string(s.fixed) << ",\"noise\":{\"encoder\":" << json_num(n.encoder)
    << ",\"joint_rate\":" << json_num(n.joint_rate)
    << ",\"orientation\":" << json_num(n.orientation) << ",\"spin\":" << json_num(n.spin)
    << ",\"velocity\":" << json_num(n.velocity) << ",\"height\":" << json_num(n.height)
    << "},\"seed\":" << s.seed << ",\"draws\":" << s.draws
    << ",\"draw_sigmas\":" << json_num(s.draw_sigmas) << ",\"substeps\":" << s.substeps
    << ",\"dry_friction\":" << (s.dry_friction ? "true" : "false")
    << ",\"body_contacts\":" << (s.body_contacts ? "true" : "false")
    << ",\"fast\":" << (s.fast ? "true" : "false") << ",\"fail_height\":" << json_num(s.fail_height)
    << ",\"fail_tilt\":" << json_num(s.fail_tilt) << "}";
  o << ",\"base_half_extents\":";
  list(r.base_half_extents.data(), 3, "%.6g");
  o << ",\"runup_failure\":" << r.runup_failure << ",\"runup\":";
  trajectory(r.runup);
  o << ",\"estimate\":{\"joint_error\":" << json_num(r.estimate_joint_error)
    << ",\"rate_error\":" << json_num(r.estimate_rate_error)
    << ",\"orientation_error\":" << json_num(r.estimate_orientation_error)
    << ",\"velocity_error\":" << json_num(r.estimate_velocity_error)
    << ",\"height_error\":" << json_num(r.estimate_height_error) << "}";
  o << ",\"spec\":[";
  for (size_t j = 0; j < r.spec.size(); ++j)
    o << (j ? "," : "") << json_string(r.spec[j].name);
  o << "],\"limits\":[";
  for (size_t j = 0; j < r.limits.size(); ++j)
    o << (j ? "," : "") << "{\"entry\":" << json_string(r.limits[j].entry)
      << ",\"bound\":" << json_num(r.limits[j].bound)
      << ",\"upper\":" << (r.limits[j].upper ? "true" : "false") << "}";
  o << "],\"objective\":{\"entries\":[";
  for (size_t j = 0; j < r.objective.entries.size(); ++j)
    o << (j ? "," : "") << json_string(r.objective.entries[j]);
  o << "],\"weights\":";
  list(r.objective.weights.data(), r.objective.weights.size(), "%.6g");
  o << "},\"candidates\":[";
  for (size_t a = 0; a < r.candidates.size(); ++a) {
    const go2_lab_candidate &c = r.candidates[a];
    o << (a ? "," : "") << "{\"name\":" << json_string(c.command.name)
      << ",\"stance\":" << (c.command.stance ? "true" : "false") << ",\"command\":["
      << json_num(c.command.vx) << "," << json_num(c.command.vy) << "," << json_num(c.command.wz)
      << "],\"feasible\":\"" << to_string(r.predicted.feasible[a])
      << "\",\"score\":" << json_num(r.predicted.score[a])
      << ",\"score_bound\":" << json_num(r.predicted.score_bound[a]) << ",\"true_feasible\":\""
      << to_string(r.actual.feasible[a]) << "\",\"true_score\":" << json_num(r.actual.score[a])
      << ",\"covered\":" << (c.covered ? "true" : "false") << ",\"card\":{";
    for (size_t j = 0; j < c.predicted.names.size(); ++j)
      o << (j ? "," : "") << json_string(c.predicted.names[j])
        << ":{\"predicted\":" << json_num(c.predicted.values[j])
        << ",\"bound\":" << json_num(c.bounds.delta[j])
        << ",\"actual\":" << json_num(c.actual.values[j]) << "}";
    o << "},\"draws\":[";
    for (size_t d = 0; d < c.draws.size(); ++d) {
      o << (d ? "," : "");
      list(c.draws[d].values.data(), c.draws[d].values.size(), "%.7g");
    }
    o << "],\"forecast\":{\"failure_step\":" << c.forecast.failure_step
      << ",\"retaken\":" << c.forecast.retaken << ",\"unsolved\":" << c.forecast.unsolved
      << ",\"draws_retaken\":" << c.draws_retaken << ",\"draws_unsolved\":" << c.draws_unsolved
      << ",\"seconds\":" << json_num(c.forecast.seconds, "%.4g") << ",\"trajectory\":";
    trajectory(c.forecast.frames);
    char digest[24];
    std::snprintf(digest, sizeof digest, "%016llx",
                  static_cast<unsigned long long>(c.branch.digest));
    o << "},\"branch\":{\"failure_step\":" << c.branch.failure_step
      << ",\"survival\":" << c.branch.survival
      << ",\"recovered\":" << (c.branch.recovered ? "true" : "false") << ",\"digest\":\"" << digest
      << "\",\"seconds\":" << json_num(c.branch.seconds, "%.4g") << ",\"trajectory\":";
    trajectory(c.branch.frames);
    o << "},\"errors\":{\"joint_rmse\":" << json_num(c.joint_rmse) << ",\"joint_rmse_steps\":";
    list(c.joint_rmse_steps.data(), c.joint_rmse_steps.size(), "%.5g");
    o << ",\"height_rmse\":" << json_num(c.height_rmse)
      << ",\"tilt_rmse\":" << json_num(c.tilt_rmse)
      << ",\"position_error\":" << json_num(c.position_error) << "},\"books\":{\"forecast\":";
    books(c.forecast_books);
    o << ",\"mujoco\":";
    books(c.truth_books);
    o << "}}";
  }
  o << "],\"order\":[";
  for (size_t a = 0; a < r.predicted.order.size(); ++a) {
    o << (a ? "," : "") << "[";
    for (size_t b = 0; b < r.predicted.order[a].size(); ++b)
      o << (b ? "," : "") << r.predicted.order[a][b];
    o << "]";
  }
  o << "],\"outcome\":\"" << to_string(r.predicted.outcome) << "\",\"true_outcome\":\""
    << to_string(r.actual.outcome) << "\",\"chosen\":" << label(r.chosen)
    << ",\"executed\":" << label(r.executed) << ",\"true_best\":" << label(r.actual.best)
    << ",\"replayed\":" << (r.replayed ? "true" : "false") << ",\"regret\":" << json_num(r.regret)
    << ",\"chosen_breaks_limit\":" << (r.chosen_breaks_limit ? "true" : "false")
    << ",\"certified_orders\":" << r.certified_orders << ",\"wrong_orders\":" << r.wrong_orders
    << ",\"certified_feasibility\":" << r.certified_feasibility
    << ",\"wrong_feasibility\":" << r.wrong_feasibility
    << ",\"survival\":{\"executed\":" << r.survival_executed
    << ",\"nominal\":" << r.survival_nominal << ",\"fixed\":" << r.survival_fixed
    << ",\"oracle\":" << r.survival_oracle << ",\"oracle_name\":" << label(r.oracle)
    << ",\"longest\":" << r.longest << ",\"recoveries\":" << r.recoveries
    << ",\"executed_longest\":" << (r.executed_longest ? "true" : "false")
    << ",\"shortfall\":" << r.shortfall << "},\"threads\":" << r.threads
    << ",\"seconds\":" << json_num(r.seconds, "%.4g")
    << ",\"parallel_seconds\":" << json_num(r.parallel_seconds, "%.4g")
    << ",\"forecast_seconds\":" << json_num(r.forecast_seconds, "%.4g")
    << ",\"branch_seconds\":" << json_num(r.branch_seconds, "%.4g") << "}";
  return o.str();
}

} // namespace ph
} // namespace cvc
