/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::go2_gait_controller (go2_gait.h): a PD stand and a Raibert trot for the
// Menagerie's Go2. The leg geometry is unitree_go2/go2.xml's (BSD-3-Clause, Unitree; the model is
// read from the cvcpkg Menagerie at run time, these few lengths are restated here).

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cvc/core/exception.h>
#include <cvc/physics/go2_gait.h>

namespace cvc {
namespace physics {

namespace {

constexpr double kPi = 3.14159265358979323846;
// go2.xml: each hip body's position in the base, the thigh body's lateral offset from its hip,
// the thigh link (the calf body's offset), and the foot sphere's centre in the calf body.
constexpr double kHipX = 0.1934, kHipY = 0.0465;
constexpr double kThighY = 0.0955;
constexpr double kL1 = 0.213;
constexpr double kFootX = -0.002, kFootZ = -0.213;
constexpr double kFootRadius = 0.022;
const double kL2 = std::sqrt(kFootX * kFootX + kFootZ * kFootZ);
const double kDelta = std::atan2(-kFootX, -kFootZ); // the calf's bend to its foot
// The legs: FL, FR, RL, RR. Left legs have their thigh at +y.
constexpr double kSide[go2_leg_count] = {1.0, -1.0, 1.0, -1.0};
constexpr double kFront[go2_leg_count] = {1.0, 1.0, -1.0, -1.0};
// The trot's pairs: FL and RR swing first, FR and RL second.
constexpr int kPair[go2_leg_count] = {0, 1, 1, 0};

const char *const kJoints[go2_joint_count] = {"FL_hip_joint", "FL_thigh_joint", "FL_calf_joint",
                                              "FR_hip_joint", "FR_thigh_joint", "FR_calf_joint",
                                              "RL_hip_joint", "RL_thigh_joint", "RL_calf_joint",
                                              "RR_hip_joint", "RR_thigh_joint", "RR_calf_joint"};
const char *const kFeet[go2_leg_count] = {"FL", "FR", "RL", "RR"};

double clamp(double v, double lo, double hi) { return std::min(hi, std::max(lo, v)); }
double smoothstep(double s) { return s * s * (3.0 - 2.0 * s); }
std::uint64_t mix(std::uint64_t h, const void *data, std::size_t n) {
  const unsigned char *p = static_cast<const unsigned char *>(data);
  for (std::size_t i = 0; i < n; ++i) {
    h ^= p[i];
    h *= 1099511628211ull;
  }
  return h;
}
bool finite(const vec3 &v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

} // namespace

const char *go2_joint_name(int i) { return i >= 0 && i < go2_joint_count ? kJoints[i] : nullptr; }
const char *go2_foot_name(int f) { return f >= 0 && f < go2_leg_count ? kFeet[f] : nullptr; }

vec3 go2_hip(int leg) {
  if (leg < 0 || leg >= go2_leg_count)
    throw cvc::physics_error("go2_hip: no leg " + std::to_string(leg));
  return {kFront[leg] * kHipX, kSide[leg] * kHipY, 0.0};
}

vec3 go2_leg_fk(int leg, const std::array<double, 3> &q) {
  const vec3 hip = go2_hip(leg);
  // The sagittal chain (thigh, then calf to the foot), then the abduction about x.
  const double x = -kL1 * std::sin(q[1]) - kL2 * std::sin(q[1] + q[2] + kDelta);
  const double zp = -kL1 * std::cos(q[1]) - kL2 * std::cos(q[1] + q[2] + kDelta);
  const double d = kSide[leg] * kThighY;
  const double c = std::cos(q[0]), s = std::sin(q[0]);
  return {hip.x + x, hip.y + d * c - zp * s, hip.z + d * s + zp * c};
}

std::array<double, 3> go2_leg_ik(int leg, const vec3 &p) {
  const vec3 hip = go2_hip(leg);
  const double x = p.x - hip.x, y = p.y - hip.y, z = p.z - hip.z;
  const double d = kSide[leg] * kThighY;
  const double zp = -std::sqrt(std::max(y * y + z * z - d * d, 1e-8));
  double q1 = std::atan2(z, y) - std::atan2(zp, d);
  q1 = std::remainder(q1, 2.0 * kPi);
  const double r2 = x * x + zp * zp;
  const double c = clamp((r2 - kL1 * kL1 - kL2 * kL2) / (2.0 * kL1 * kL2), -1.0, 1.0);
  const double q3p = -std::acos(c); // the knee bends backward
  const double phi = std::atan2(-x, -zp);
  const double alpha = std::atan2(kL2 * std::sin(q3p), kL1 + kL2 * std::cos(q3p));
  return {q1, phi - alpha, q3p - kDelta};
}

std::array<vec3, 3> go2_leg_jacobian(int leg, const std::array<double, 3> &q) {
  // Central differences of the closed form: the legs are smooth, and this stays in step with
  // go2_leg_fk by construction.
  std::array<vec3, 3> J{};
  constexpr double h = 1e-6;
  for (int k = 0; k < 3; ++k) {
    std::array<double, 3> a = q, b = q;
    a[static_cast<std::size_t>(k)] += h;
    b[static_cast<std::size_t>(k)] -= h;
    const vec3 fa = go2_leg_fk(leg, a), fb = go2_leg_fk(leg, b);
    J[static_cast<std::size_t>(k)] = {(fa.x - fb.x) / (2 * h), (fa.y - fb.y) / (2 * h),
                                      (fa.z - fb.z) / (2 * h)};
  }
  return J;
}

go2_gait_controller::go2_gait_controller(const go2_gait_options &o) : _o(o) {
  const double pos[] = {o.control_period, o.height, o.period, o.mass, o.gravity, o.tau};
  const double nonneg[] = {o.swing_height, o.kv,         o.reach,      o.kp,
                           o.kd,           o.error_clip, o.wake_speed, o.wake_spin,
                           o.calm_speed,   o.calm_spin,  o.stop_after, o.settle_radius};
  bool ok = finite(o.command_min) && finite(o.command_max) && finite(o.accel) && finite(o.ki) &&
            finite(o.bias_clamp);
  for (const double v : pos)
    ok = ok && std::isfinite(v) && v > 0.0;
  for (const double v : nonneg)
    ok = ok && std::isfinite(v) && v >= 0.0;
  ok = ok &&
       (std::isnan(o.joint_damping) || (std::isfinite(o.joint_damping) && o.joint_damping >= 0.0));
  ok = ok && o.height < kL1 + kL2 && o.period > 2.0 * o.control_period;
  if (!ok)
    throw cvc::physics_error("go2_gait_controller: an option is not finite, out of range, or the "
                             "stand height is past the legs' reach");
  for (int i = 0; i < go2_joint_count; ++i)
    _joints.emplace_back(kJoints[i]);
  for (int l = 0; l < go2_leg_count; ++l) {
    const vec3 hip = go2_hip(l);
    _nominal[static_cast<std::size_t>(l)] = {hip.x, hip.y + kSide[l] * kThighY,
                                             -o.height + kFootRadius};
  }
  _servo.mode = actuator_mode::position;
  _servo.kp.assign(go2_joint_count, o.kp);
  _servo.kd.assign(go2_joint_count, o.kd);
  if (!std::isnan(o.joint_damping))
    _servo.damping.assign(go2_joint_count, o.joint_damping);
  for (int l = 0; l < go2_leg_count; ++l) {
    const std::array<double, 3> q = go2_leg_ik(l, _nominal[static_cast<std::size_t>(l)]);
    _servo.pose.insert(_servo.pose.end(), q.begin(), q.end());
  }
  _servo.clamp_targets = true;
  reset();
}

std::unique_ptr<legged_controller> go2_gait_controller::clone() const {
  return std::make_unique<go2_gait_controller>(*this);
}

void go2_gait_controller::reset() {
  _foot = _lift = _nominal;
  _swinging = {};
  _target = _ramp = _bias = _vf = vec3{};
  _phase = _quiet = 0.0;
  _walking = false;
}

vec3 go2_gait_controller::set_command(double vx, double vy, double wz) {
  const auto c = [](double v, double lo, double hi) {
    return std::isfinite(v) ? clamp(v, lo, hi) : 0.0;
  };
  _target = {c(vx, _o.command_min.x, _o.command_max.x), c(vy, _o.command_min.y, _o.command_max.y),
             c(wz, _o.command_min.z, _o.command_max.z)};
  return _target;
}

double go2_gait_controller::stance_weight(int leg) const {
  if (!_walking)
    return 1.0;
  const double ph = std::fmod(_phase - 0.5 * kPair[leg] + 1.0, 1.0);
  if (ph >= 0.5)
    return 1.0;
  // A swinging foot hands its load over in the first tenth of its swing and takes it back in the
  // last tenth.
  const double s = ph / 0.5;
  if (s < 0.1)
    return 1.0 - s / 0.1;
  if (s > 0.9)
    return (s - 0.9) / 0.1;
  return 0.0;
}

std::vector<double> go2_gait_controller::control(const legged_observation &o) {
  if (o.q.size() != go2_joint_count)
    throw cvc::physics_error("go2_gait_controller: the observation needs the 12 Go2 joints");
  const double dt = _o.control_period;
  // The base's velocity in its heading frame, and its yaw rate.
  const vec3 v = legged_heading_velocity(o);
  const double wz = v.z;
  // Low-pass the velocity (the trot sways the body every step).
  const double a = dt / (_o.tau + dt);
  _vf = {(1 - a) * _vf.x + a * v.x, (1 - a) * _vf.y + a * v.y, (1 - a) * _vf.z + a * wz};
  // The command, ramped.
  const auto toward = [](double from, double to, double step) {
    return from + clamp(to - from, -step, step);
  };
  _ramp = {toward(_ramp.x, _target.x, _o.accel.x * dt), toward(_ramp.y, _target.y, _o.accel.y * dt),
           toward(_ramp.z, _target.z, _o.accel.z * dt)};
  const vec3 asked = _ramp;
  if (_walking) {
    const double e = _o.error_clip;
    _bias = {clamp(_bias.x + _o.ki.x * clamp(asked.x - _vf.x, -e, e) * dt, -_o.bias_clamp.x,
                   _o.bias_clamp.x),
             clamp(_bias.y + _o.ki.y * clamp(asked.y - _vf.y, -e, e) * dt, -_o.bias_clamp.y,
                   _o.bias_clamp.y),
             clamp(_bias.z + _o.ki.z * clamp(asked.z - _vf.z, -e, e) * dt, -_o.bias_clamp.z,
                   _o.bias_clamp.z)};
  }
  const vec3 cmd = asked + _bias;
  const bool moving = std::hypot(asked.x, asked.y) > 0.02 || std::fabs(asked.z) > 0.05;
  if (_walking) {
    const bool calm = std::hypot(_vf.x - asked.x, _vf.y - asked.y) < _o.calm_speed &&
                      std::fabs(_vf.z - asked.z) < _o.calm_spin;
    _quiet = moving || !calm ? 0.0 : _quiet + dt;
  } else {
    _bias = _bias * 0.9; // standing, the trim decays
    const bool pushed =
        _o.stepping && (std::hypot(v.x, v.y) > _o.wake_speed || std::fabs(wz) > _o.wake_spin);
    if (moving || pushed) {
      _walking = true;
      _phase = 0.0;
      _quiet = 0.0;
      _swinging = {};
    }
  }
  if (_walking) {
    const double prev = _phase;
    _phase += dt / _o.period;
    bool crossed = false;
    if (_phase >= 1.0) {
      _phase -= 1.0;
      crossed = true;
    }
    crossed = crossed || (prev < 0.5 && _phase >= 0.5);
    if (crossed && _quiet >= _o.stop_after) {
      bool settled = true;
      for (int l = 0; l < go2_leg_count; ++l) {
        const vec3 &f = _foot[static_cast<std::size_t>(l)];
        const vec3 &n = _nominal[static_cast<std::size_t>(l)];
        settled = settled && std::hypot(f.x - n.x, f.y - n.y) < _o.settle_radius;
      }
      if (settled) {
        _walking = false;
        _phase = 0.0;
      }
    }
  }
  const double swing = 0.5 * _o.period; // s
  for (int l = 0; l < go2_leg_count; ++l) {
    const std::size_t k = static_cast<std::size_t>(l);
    const vec3 &n = _nominal[k];
    // The ground's velocity under this foot's stand place, as the command asks it (base frame).
    const double ux = cmd.x - cmd.z * n.y, uy = cmd.y + cmd.z * n.x;
    if (!_walking) {
      _foot[k] = n;
      _swinging[k] = false;
      continue;
    }
    const double ph = std::fmod(_phase - 0.5 * kPair[l] + 1.0, 1.0);
    if (ph < 0.5) {
      const double s = ph / 0.5;
      if (!_swinging[k]) { // lift-off: swing from where the foot stood
        _lift[k] = _foot[k];
        _swinging[k] = true;
      }
      const double mx = v.x - wz * n.y, my = v.y + wz * n.x; // as measured
      double lx = n.x + mx * swing / 2.0 + _o.kv * (mx - ux);
      double ly = n.y + my * swing / 2.0 + _o.kv * (my - uy);
      lx = clamp(lx, n.x - _o.reach, n.x + _o.reach);
      ly = clamp(ly, n.y - _o.reach, n.y + _o.reach);
      const double sx = smoothstep(s);
      _foot[k] = {(1 - sx) * _lift[k].x + sx * lx, (1 - sx) * _lift[k].y + sx * ly,
                  n.z + _o.swing_height * std::sin(kPi * s)};
    } else {
      _swinging[k] = false;
      _foot[k] = {_foot[k].x - ux * dt, _foot[k].y - uy * dt, n.z};
    }
  }
  // The joints, with each stance leg's share of the weight in feed-forward.
  double total = 0.0;
  std::array<double, go2_leg_count> w{};
  for (int l = 0; l < go2_leg_count; ++l)
    total += (w[static_cast<std::size_t>(l)] = stance_weight(l));
  std::vector<double> out;
  out.reserve(go2_joint_count);
  for (int l = 0; l < go2_leg_count; ++l) {
    const std::size_t k = static_cast<std::size_t>(l);
    std::array<double, 3> q = go2_leg_ik(l, _foot[k]);
    if (_o.feed_forward && total > 1e-9 && w[k] > 0.0 && _o.kp > 0.0) {
      // The foot pushes down on the ground with its share: tau = J^T f.
      const double fz = -_o.mass * _o.gravity * w[k] / total;
      const std::array<vec3, 3> J = go2_leg_jacobian(l, q);
      for (std::size_t j = 0; j < 3; ++j)
        q[j] += J[j].z * fz / _o.kp;
    }
    out.insert(out.end(), q.begin(), q.end());
  }
  return out;
}

std::uint64_t go2_gait_controller::digest(std::uint64_t seed) const {
  std::uint64_t h = seed;
  h = mix(h, _foot.data(), sizeof _foot);
  h = mix(h, _lift.data(), sizeof _lift);
  for (const bool s : _swinging) {
    const unsigned char b = s ? 1 : 0;
    h = mix(h, &b, 1);
  }
  for (const vec3 *p : {&_target, &_ramp, &_bias, &_vf})
    h = mix(h, p, sizeof *p);
  h = mix(h, &_phase, sizeof _phase);
  h = mix(h, &_quiet, sizeof _quiet);
  const unsigned char wk = _walking ? 1 : 0;
  return mix(h, &wk, 1);
}

} // namespace physics
} // namespace cvc
