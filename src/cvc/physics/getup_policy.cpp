/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::g1_getup_policy (getup_policy.h): mujoco-characters' training/g1train/getup.py
// actor, in double precision over its float32 weights, in the order of operations PyTorch's LSTM
// and Linear layers use (the gates x Wi + h Wh + b, then the cell, then the ELU layer, then the
// output layer).

#include "g1_getup_weights.h"

#include <algorithm>
#include <cmath>
#include <cvc/core/exception.h>
#include <cvc/physics/getup_policy.h>

namespace cvc {
namespace physics {

namespace {

#ifdef CVC_WITH_MUJOCO
double sigmoid(double x) { return 1.0 / (1.0 + std::exp(-x)); }
double elu(double x) { return x > 0.0 ? x : std::expm1(std::min(x, 0.0)); }
#endif

template <class T> std::uint64_t fnv(std::uint64_t h, const T &x) {
  const unsigned char *p = reinterpret_cast<const unsigned char *>(&x);
  for (std::size_t i = 0; i < sizeof(T); ++i) {
    h ^= p[i];
    h *= 1099511628211ull;
  }
  return h;
}

constexpr std::array<int, g1_getup_policy::outputs> kJoints = {
    0,  1,  2,  3,  4, 5, 6, 7, 8, 9, 10, 11, // the legs
    12, 13, 14,                               // the waist
    15, 16, 17, 18,                           // the left shoulder (pitch, roll, yaw) and elbow
    22, 23, 24, 25};                          // the right's

#ifdef CVC_WITH_MUJOCO
#define CVC_G1_NETWORK(prefix)                                                                     \
  detail::prefix##_lstm_wi, detail::prefix##_lstm_wh, detail::prefix##_lstm_b,                     \
      detail::prefix##_mlp0_w, detail::prefix##_mlp0_b, detail::prefix##_mlp1_w,                   \
      detail::prefix##_mlp1_b
#else
#define CVC_G1_NETWORK(prefix) nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr
#endif
const g1_network kGetup{"g1-getup",
                        detail::g1_getup_source,
                        detail::g1_getup_inputs,
                        detail::g1_getup_units,
                        detail::g1_getup_hidden,
                        detail::g1_getup_outputs,
                        CVC_G1_NETWORK(g1_getup)};
#undef CVC_G1_NETWORK

} // namespace

const g1_network &g1_network_getup() { return kGetup; }

const std::array<int, g1_getup_policy::outputs> &g1_getup_policy::joints() { return kJoints; }

bool g1_getup_policy::available() { return g1_walk_policy::available(); }

g1_getup_policy::g1_getup_policy(const g1_network &network) : _net(&network) {
  if (!available())
    throw cvc::unsupported_exception("cvc::physics::g1_getup_policy: this libcvc was built "
                                     "without the G1 policies' weights (CVC_WITH_MUJOCO)");
  if (network.inputs != inputs || network.outputs != outputs || network.units <= 0 ||
      network.hidden <= 0 || !network.lstm_wi || !network.lstm_wh || !network.lstm_b ||
      !network.mlp0_w || !network.mlp0_b || !network.mlp1_w || !network.mlp1_b)
    throw cvc::physics_error("g1_getup_policy: a network must take 75 inputs to 23 outputs, "
                             "with all its weights");
  _h.assign(static_cast<std::size_t>(network.units), 0.0);
  _c.assign(static_cast<std::size_t>(network.units), 0.0);
}

void g1_getup_policy::reset(const g1_joints &q) {
  std::fill(_h.begin(), _h.end(), 0.0);
  std::fill(_c.begin(), _c.end(), 0.0);
  const walk_servo &s = g1_walk_policy::servo();
  for (int k = 0; k < outputs; ++k) {
    const int j = kJoints[static_cast<std::size_t>(k)];
    _last[static_cast<std::size_t>(k)] = (q[j] - s.pose[j]) / action_scale;
  }
}

g1_joints g1_getup_policy::act(const walk_observation &o) {
  const walk_servo &s = g1_walk_policy::servo();
  g1_joints out = s.pose;
#ifdef CVC_WITH_MUJOCO
  const g1_network &n = *_net;
  const int U = n.units, H = n.hidden, G = 4 * U;
  const vec3 g = walk_gravity(o);
  std::array<double, inputs> x;
  x[0] = o.pelvis_spin.x * 0.25;
  x[1] = o.pelvis_spin.y * 0.25;
  x[2] = o.pelvis_spin.z * 0.25;
  x[3] = g.x;
  x[4] = g.y;
  x[5] = g.z;
  for (int k = 0; k < outputs; ++k) {
    const int j = kJoints[static_cast<std::size_t>(k)];
    x[6 + k] = o.q[j] - s.pose[j];
    x[6 + outputs + k] = o.dq[j] * 0.05;
    x[6 + 2 * outputs + k] = _last[static_cast<std::size_t>(k)];
  }
  // The LSTM: gates = x Wi + h Wh + b, in the order i, f, g, o.
  std::vector<double> a(static_cast<std::size_t>(G), 0.0), b(static_cast<std::size_t>(G), 0.0);
  for (int i = 0; i < inputs; ++i) {
    const float *w = n.lstm_wi + static_cast<std::size_t>(i) * G;
    for (int k = 0; k < G; ++k)
      a[k] += x[i] * static_cast<double>(w[k]);
  }
  for (int i = 0; i < U; ++i) {
    const float *w = n.lstm_wh + static_cast<std::size_t>(i) * G;
    for (int k = 0; k < G; ++k)
      b[k] += _h[i] * static_cast<double>(w[k]);
  }
  for (int k = 0; k < G; ++k)
    a[k] = a[k] + b[k] + static_cast<double>(n.lstm_b[k]);
  for (int u = 0; u < U; ++u) {
    const double ig = a[u], fg = a[U + u], gg = a[2 * U + u], og = a[3 * U + u];
    _c[u] = sigmoid(fg) * _c[u] + sigmoid(ig) * std::tanh(gg);
    _h[u] = sigmoid(og) * std::tanh(_c[u]);
  }
  // Linear(U, H), ELU, Linear(H, 23).
  std::vector<double> y(static_cast<std::size_t>(H), 0.0);
  for (int i = 0; i < U; ++i) {
    const float *w = n.mlp0_w + static_cast<std::size_t>(i) * H;
    for (int k = 0; k < H; ++k)
      y[k] += _h[i] * static_cast<double>(w[k]);
  }
  for (int k = 0; k < H; ++k)
    y[k] = elu(y[k] + static_cast<double>(n.mlp0_b[k]));
  std::array<double, outputs> z{};
  for (int i = 0; i < H; ++i) {
    const float *w = n.mlp1_w + static_cast<std::size_t>(i) * outputs;
    for (int k = 0; k < outputs; ++k)
      z[k] += y[i] * static_cast<double>(w[k]);
  }
  for (int k = 0; k < outputs; ++k) {
    const std::size_t kk = static_cast<std::size_t>(k);
    _last[kk] = z[kk] + static_cast<double>(n.mlp1_b[k]);
    const int j = kJoints[kk];
    out[j] = _last[kk] * action_scale + s.pose[j];
  }
#else
  (void)o;
#endif
  return out;
}

std::uint64_t g1_getup_policy::digest(std::uint64_t h) const {
  for (const char *c = _net->name; *c; ++c)
    h = fnv(h, *c);
  for (const double v : _h)
    h = fnv(h, v);
  for (const double v : _c)
    h = fnv(h, v);
  return fnv(h, _last);
}

} // namespace physics
} // namespace cvc
