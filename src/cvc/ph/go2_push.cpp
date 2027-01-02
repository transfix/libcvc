/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The Go2 push study (inc/cvc/ph/go2_push.h).

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cvc/core/exception.h>
#include <cvc/ph/go2_push.h>
#include <cvc/physics/mujoco_robot.h>
#include <functional>
#include <iomanip>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace cvc {
namespace ph {

namespace {

using cvc::physics::mujoco_robot;

// The base's height over the floor and its roll and pitch, from qpos (r, quat, ...).
struct base_pose {
  double height = 0.0, roll = 0.0, pitch = 0.0, tilt = 0.0;
};
base_pose pose_of(const double *qpos) {
  const double w = qpos[3], x = qpos[4], y = qpos[5], z = qpos[6];
  const double n = w * w + x * x + y * y + z * z;
  base_pose p;
  p.height = qpos[2];
  p.roll = std::atan2(2 * (w * x + y * z), n - 2 * (x * x + y * y));
  p.pitch = std::asin(std::max(-1.0, std::min(1.0, 2 * (w * y - z * x) / n)));
  // The body's up axis against the world's.
  p.tilt = std::acos(std::max(-1.0, std::min(1.0, 1 - 2 * (x * x + y * y) / n)));
  return p;
}

bool failed(const base_pose &p, const go2_push_options &o) {
  return p.height < o.fail_height || std::fabs(p.roll) > o.fail_tilt ||
         std::fabs(p.pitch) > o.fail_tilt;
}

go2_push_books books_between(const cvc::physics::mujoco_books &a,
                             const cvc::physics::mujoco_books &b) {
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

} // namespace

go2_push_result go2_push_study(const go2_push_options &o) {
  if (!mujoco_robot::available())
    throw cvc::unsupported_exception("go2_push_study needs a libcvc built with MuJoCo "
                                     "(CVC_WITH_MUJOCO)");
  if (o.axis != 0 && o.axis != 1)
    throw std::invalid_argument("cvc::ph: go2_push_study pushes along x (0) or y (1)");
  if (!(o.settle >= 0) || !(o.delay >= 0) || !(o.horizon > 0) || !(o.control_dt > 0) ||
      !(o.evaluate >= o.delay + o.horizon) || o.substeps < 1)
    throw std::invalid_argument("cvc::ph: go2_push_study needs settle, delay >= 0, horizon, "
                                "control_dt > 0, evaluate >= delay + horizon, substeps >= 1");
  cvc::physics::mujoco_robot_options mo;
  mo.model = o.model;
  mo.mode = cvc::physics::actuator_mode::position;
  mo.kp = o.kp;
  mo.kd = o.kd;
  mujoco_robot go2(mo);
  const double h = go2.timestep();
  auto steps_of = [&](double t) { return static_cast<int>(std::lround(t / h)); };
  // Whole numbers of MuJoCo steps: the control step, and the delay and horizon in control steps
  // (the failure checks and the per-control errors sample on that grid).
  auto whole = [&](double t, int n) { return n >= 1 && std::fabs(t / h - n) <= 1e-6 * n; };
  const int per_control = steps_of(o.control_dt);
  if (!whole(o.control_dt, per_control))
    throw std::invalid_argument("cvc::ph: go2_push_study's control_dt must be a whole number of "
                                "MuJoCo steps");
  if (o.delay > 0 && !(whole(o.delay, steps_of(o.delay)) && steps_of(o.delay) % per_control == 0))
    throw std::invalid_argument("cvc::ph: go2_push_study's delay must be a whole number of "
                                "control steps");
  go2_body_options model_options;
  model_options.dry_friction = o.dry_friction;
  model_options.body_contacts = o.body_contacts;
  const auto L = go2_body_law(model_options);
  go2_body_options replay_options; // MuJoCo's constraint forces carry its dry friction
  replay_options.generalized = true;
  const auto Lr = go2_body_law(replay_options);
  const int nj = L->joints();
  if (go2.nq() != 7 + nj || go2.nv() != L->dofs() || go2.actuators() != nj)
    throw std::invalid_argument("cvc::ph: go2_push_study's model is not the Menagerie's Go2");

  go2_push_result r;
  r.push = o.push;
  r.axis = o.axis;

  // Settle, push, and wait for the decision.
  go2.step(steps_of(o.settle));
  {
    std::vector<double> qpos = go2.qpos(), qvel = go2.qvel();
    qvel[o.axis] += o.push;
    go2.set_state(qpos, qvel);
  }
  r.min_height = 1e300;
  int since_push = 0;
  auto watch = [&]() { // after each MuJoCo step: the outcome, checked every control step
    ++since_push;
    const base_pose p = pose_of(go2.qpos().data());
    r.min_height = std::min(r.min_height, p.height);
    r.max_tilt = std::max({r.max_tilt, std::fabs(p.roll), std::fabs(p.pitch)});
    if (since_push % per_control == 0 && !r.fell && failed(p, o)) {
      r.fell = true;
      r.failure_step = since_push / per_control;
    }
  };
  for (int k = 0; k < steps_of(o.delay); ++k) {
    go2.step();
    watch();
  }
  const std::vector<double> qpos0 = go2.qpos(), qvel0 = go2.qvel(), target = go2.commands();
  const cvc::physics::mujoco_books b0 = go2.books();

  // MuJoCo's continuation over the horizon, and the forces it applied.
  const int H = steps_of(o.horizon);
  if (!whole(o.horizon, H) || H % per_control != 0)
    throw std::invalid_argument("cvc::ph: go2_push_study's horizon must be a whole number of "
                                "control steps");
  std::vector<std::vector<double>> truth(H), forces(H), constraint(H);
  int compared = H;
  for (int k = 0; k < H; ++k) {
    go2.step();
    watch();
    truth[k] = go2.qpos();
    forces[k] = go2.actuator_forces();
    constraint[k] = go2.constraint_forces();
    const base_pose p = pose_of(truth[k].data());
    if ((k + 1) % per_control == 0 && r.truth_failure < 0 && failed(p, o)) {
      r.truth_failure = (k + 1) / per_control;
      compared = k + 1;
    }
  }
  r.truth = books_between(b0, go2.books());
  r.compared = compared / per_control;
  while (since_push < steps_of(o.evaluate)) {
    go2.step();
    watch();
  }

  // The models, from the measured state. Each MuJoCo step is `substeps` model steps.
  transition_opts t;
  t.dt = h / o.substeps;
  t.substeps = 1;
  t.coupling = coupling_scheme::cayley;
  t.order = split_order::inputs_with_coupling;
  t.solve.tol = 1e-10;
  t.solve.max_iter = 40;
  t.frozen_coupling = o.frozen_coupling;
  composite s;
  const int body = s.add_block(L, "go2");
  std::vector<int> contacts;
  for (int l = 0; l < 4; ++l) {
    const go2_leg leg = static_cast<go2_leg>(l);
    contacts.push_back(attach_foot(s, body, 3 * l, go2_foot_contact(leg), to_string(leg)));
  }
  for (int k = 0; k < L->points(); ++k)
    contacts.push_back(
        attach_foot(s, body, L->point_port(k), go2_body_contact(*L, k), L->spec().points[k].name));
  vecd x(s.state_dim(), 0.0);
  {
    const vecd xb = floating_state(*L, qpos0, qvel0);
    std::copy(xb.begin(), xb.end(), x.begin());
    // Each contact's compression: the floor (z = 0) less its point's height.
    for (int l = 0; l < 4; ++l)
      x[s.state_offset(contacts[l])] = -L->point(xb.data(), l)[2];
    for (int k = 0; k < L->points(); ++k)
      x[s.state_offset(contacts[4 + k])] = -L->body_point_position(xb.data(), k)[2];
  }
  composite sr;
  sr.add_block(Lr, "go2");
  vecd xr = floating_state(*Lr, qpos0, qvel0);

  std::vector<double> fmin(nj), fmax(nj), C(nj, 0.0), F(nj, 0.0);
  for (int a = 0; a < nj; ++a) {
    fmin[a] = go2.force_min(a);
    fmax[a] = go2.force_max(a);
  }
  for (int l = 0; l < L->limbs(); ++l)
    for (size_t i = 0; i < L->spec().limbs[l].frictionloss.size(); ++i) {
      C[L->joint_offset(l) + i] = L->spec().limbs[l].friction_damping[i];
      F[L->joint_offset(l) + i] = L->spec().limbs[l].frictionloss[i];
    }
  auto contact_energy = [&](const vecd &at) {
    double e = 0;
    for (int c : contacts)
      e += s.law(c).energy(at.data() + s.state_offset(c));
    return e;
  };

  r.joint_error.assign(nj, 0.0);
  r.replay_error.assign(nj, 0.0);
  vecd u(s.input_dim(), 0.0), ur(sr.input_dim(), 0.0), v0(L->dofs()), v1(L->dofs());
  double sum_f = 0, sum_r = 0, sum_h = 0, sum_t = 0, sum_hr = 0, sum_failure = 0;
  const double contact_energy0 = contact_energy(x), robot_energy0 = L->energy(x.data());
  double supplied = 0, joint_loss = 0, port_loss = 0, dry_loss = 0;
  // One step of the forecast and its books. A step that did not converge (a coupling stage
  // unsolved at a hard impact) is taken again as two of half the length, down to an eighth;
  // r.unsolved counts the steps that did not converge even then.
  std::function<void(double, int)> advance = [&](double dt, int halvings) {
    const vecd start = x;
    transition_opts th = t;
    th.dt = dt;
    step_ledger g;
    const bool solved = step(s, th, u.data(), x.data(), &g).converged;
    if (!solved && halvings > 0) {
      ++r.retaken;
      x = start;
      advance(0.5 * dt, halvings - 1);
      advance(0.5 * dt, halvings - 1);
      return;
    }
    if (!solved)
      ++r.unsolved;
    supplied += g.supplied;
    joint_loss += g.block_loss;
    port_loss += g.port_loss;
    // The dry friction's share of the joints' loss, at the step's mean rate.
    L->velocity(start.data(), v0.data());
    L->velocity(x.data(), v1.data());
    for (int a = 0; a < nj; ++a) {
      const double w = 0.5 * (v0[6 + a] + v1[6 + a]);
      dry_loss += dt * std::min(C[a] * std::fabs(w), F[a]) * std::fabs(w);
    }
  };
  const auto t0 = std::chrono::steady_clock::now();
  for (int k = 0; k < H; ++k) {
    // The stance servo on the predicted state, held over the step (MuJoCo's position actuators).
    L->velocity(x.data(), v0.data());
    for (int a = 0; a < nj; ++a)
      u[a] = std::max(fmin[a], std::min(fmax[a], o.kp * (target[a] - x[floating_law::angles + a]) -
                                                     o.kd * v0[6 + a]));
    for (int sub = 0; sub < o.substeps; ++sub)
      advance(t.dt, 3);
    // The replay: MuJoCo's actuator and constraint forces over the same step.
    for (int a = 0; a < nj; ++a)
      ur[a] = forces[k][a];
    for (int i = 0; i < Lr->dofs(); ++i)
      ur[Lr->generalized_inputs() + i] = constraint[k][i];
    for (int sub = 0; sub < o.substeps; ++sub)
      step(sr, t, ur.data(), xr.data());

    double ef = 0;
    for (int a = 0; a < nj; ++a) {
      const double df = x[floating_law::angles + a] - truth[k][7 + a];
      const double dr = xr[floating_law::angles + a] - truth[k][7 + a];
      ef += df * df;
      r.joint_error[a] += df * df;
      r.replay_error[a] += dr * dr;
      sum_r += dr * dr;
    }
    sum_f += ef;
    if (k < compared)
      sum_failure += ef;
    const base_pose pt = pose_of(truth[k].data()), pf = pose_of(x.data()), pr = pose_of(xr.data());
    sum_h += (pf.height - pt.height) * (pf.height - pt.height);
    sum_t += (pf.tilt - pt.tilt) * (pf.tilt - pt.tilt);
    sum_hr += (pr.height - pt.height) * (pr.height - pt.height);
    if ((k + 1) % per_control == 0) {
      r.joint_rmse.push_back(std::sqrt(ef / nj));
      if (r.forecast_failure < 0 && failed(pf, o))
        r.forecast_failure = (k + 1) / per_control;
    }
  }
  r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  for (int a = 0; a < nj; ++a) {
    r.joint_error[a] = std::sqrt(r.joint_error[a] / H);
    r.replay_error[a] = std::sqrt(r.replay_error[a] / H);
  }
  r.forecast_rmse = std::sqrt(sum_f / (double(H) * nj));
  r.replay_rmse = std::sqrt(sum_r / (double(H) * nj));
  r.forecast_rmse_to_failure = std::sqrt(sum_failure / (double(compared) * nj));
  r.height_error = std::sqrt(sum_h / H);
  r.tilt_error = std::sqrt(sum_t / H);
  r.replay_height_error = std::sqrt(sum_hr / H);

  // The forecast's books: the inputs' work is the servos'; the joints' loss splits into the dry
  // friction's and the viscous damping's; the contacts took what their storage and their dampers
  // and friction did not keep.
  r.forecast.energy = L->energy(x.data()) - robot_energy0;
  r.forecast.actuators = supplied;
  r.forecast.friction = -std::min(dry_loss, joint_loss);
  r.forecast.damping = -(joint_loss + r.forecast.friction);
  r.forecast.contacts = -((contact_energy(x) - contact_energy0) + port_loss);
  r.forecast.residual = r.forecast.energy - (r.forecast.actuators + r.forecast.contacts +
                                             r.forecast.damping + r.forecast.friction);
  return r;
}

std::string to_json(const go2_push_result &r) {
  std::ostringstream o;
  o << std::setprecision(6);
  auto list = [&](const std::vector<double> &v) {
    o << "[";
    for (size_t i = 0; i < v.size(); ++i)
      o << (i ? ", " : "") << v[i];
    o << "]";
  };
  auto books = [&](const go2_push_books &b) {
    o << "{\"energy\": " << b.energy << ", \"actuators\": " << b.actuators
      << ", \"contacts\": " << b.contacts << ", \"damping\": " << b.damping
      << ", \"friction\": " << b.friction << ", \"other\": " << b.other
      << ", \"residual\": " << b.residual << "}";
  };
  o << "{\"push\": " << r.push << ", \"axis\": \"" << (r.axis == 0 ? "x" : "y")
    << "\", \"fell\": " << (r.fell ? "true" : "false") << ", \"failure_step\": " << r.failure_step
    << ", \"min_height\": " << r.min_height << ", \"max_tilt\": " << r.max_tilt
    << ", \"forecast_rmse\": " << r.forecast_rmse
    << ", \"forecast_rmse_to_failure\": " << r.forecast_rmse_to_failure
    << ", \"replay_rmse\": " << r.replay_rmse << ", \"height_error\": " << r.height_error
    << ", \"tilt_error\": " << r.tilt_error
    << ", \"replay_height_error\": " << r.replay_height_error << ", \"compared\": " << r.compared
    << ", \"truth_failure\": " << r.truth_failure
    << ", \"forecast_failure\": " << r.forecast_failure << ", \"joint_rmse\": ";
  list(r.joint_rmse);
  o << ", \"joint_error\": ";
  list(r.joint_error);
  o << ", \"replay_error\": ";
  list(r.replay_error);
  o << ", \"books\": {\"mujoco\": ";
  books(r.truth);
  o << ", \"forecast\": ";
  books(r.forecast);
  o << "}, \"retaken\": " << r.retaken << ", \"unsolved\": " << r.unsolved
    << ", \"seconds\": " << r.seconds << "}";
  return o.str();
}

} // namespace ph
} // namespace cvc
