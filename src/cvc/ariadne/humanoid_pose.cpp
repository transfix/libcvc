/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cvc/ariadne/humanoid_pose.h>
#include <cvc/ariadne/term_graphics.h> // base64
#include <cvc/physics/walk_policy.h>   // the G1's joints
#include <stdexcept>
#include <utility>

namespace cvc {
namespace ariadne {

namespace {

constexpr int kHeader = 7; // the pelvis: 3 offsets, 4 rotation components

std::int16_t clamp16(double v) {
  if (!std::isfinite(v))
    return 0;
  return static_cast<std::int16_t>(std::lround(std::clamp(v, -32767.0, 32767.0)));
}

} // namespace

int humanoid_joint_count(const std::string &skeleton) {
  return skeleton == "g1" ? cvc::physics::g1_joint_count : 0;
}

bool humanoid_joint_range(const std::string &skeleton, int i, double &lo, double &hi) {
  if (i < 0 || i >= humanoid_joint_count(skeleton))
    return false;
  const cvc::physics::joint_range r = cvc::physics::g1_joint_range(i);
  lo = r.lo;
  hi = r.hi;
  return true;
}

std::string encode_humanoid_pose(const humanoid_pose &p) {
  const int n = humanoid_joint_count(p.skeleton);
  if (n == 0)
    throw std::invalid_argument("encode_humanoid_pose: no skeleton '" + p.skeleton + "'");
  if (static_cast<int>(p.joints.size()) != n)
    throw std::invalid_argument("encode_humanoid_pose: " + p.skeleton + " has " +
                                std::to_string(n) + " joints, not " +
                                std::to_string(p.joints.size()));
  std::vector<std::int16_t> v;
  v.reserve(static_cast<std::size_t>(kHeader + n));
  v.push_back(clamp16(p.pelvis.x * 1000.0));
  v.push_back(clamp16(p.pelvis.y * 1000.0));
  v.push_back(clamp16(p.pelvis.z * 1000.0));
  const cvc::physics::quat &q = p.pelvis_rotation;
  for (double c : {q.w, q.x, q.y, q.z})
    v.push_back(clamp16(c * 32767.0));
  for (int i = 0; i < n; ++i) {
    double lo = 0.0, hi = 0.0;
    humanoid_joint_range(p.skeleton, i, lo, hi);
    const double a = std::clamp(p.joints[static_cast<std::size_t>(i)], lo, hi);
    v.push_back(clamp16((a - lo) / (hi - lo) * 65534.0 - 32767.0));
  }
  std::vector<unsigned char> bytes;
  bytes.reserve(2 * v.size());
  for (std::int16_t x : v) {
    const auto u = static_cast<std::uint16_t>(x);
    bytes.push_back(static_cast<unsigned char>(u & 0xff));
    bytes.push_back(static_cast<unsigned char>(u >> 8));
  }
  return p.skeleton + " " + std::to_string(p.tick) + " " +
         gfx::base64_encode(bytes.data(), bytes.size());
}

bool decode_humanoid_pose(const std::string &text, humanoid_pose &out) {
  const std::size_t a = text.find(' ');
  const std::size_t b = a == std::string::npos ? a : text.find(' ', a + 1);
  if (b == std::string::npos)
    return false;
  humanoid_pose p;
  p.skeleton = text.substr(0, a);
  const int n = humanoid_joint_count(p.skeleton);
  if (n == 0)
    return false;
  const std::string tick = text.substr(a + 1, b - a - 1);
  if (tick.empty() || tick.find_first_not_of("0123456789") != std::string::npos)
    return false;
  p.tick = std::strtoull(tick.c_str(), nullptr, 10);
  std::string bytes;
  if (!gfx::base64_decode(text.substr(b + 1), bytes) ||
      bytes.size() != 2 * static_cast<std::size_t>(kHeader + n))
    return false;
  const auto at = [&bytes](int k) {
    const auto lo = static_cast<unsigned char>(bytes[2 * static_cast<std::size_t>(k)]);
    const auto hi = static_cast<unsigned char>(bytes[2 * static_cast<std::size_t>(k) + 1]);
    return static_cast<double>(static_cast<std::int16_t>(static_cast<std::uint16_t>(lo | hi << 8)));
  };
  p.pelvis = {at(0) / 1000.0, at(1) / 1000.0, at(2) / 1000.0};
  cvc::physics::quat q{at(3) / 32767.0, at(4) / 32767.0, at(5) / 32767.0, at(6) / 32767.0};
  const double norm = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
  p.pelvis_rotation = norm > 0.0
                          ? cvc::physics::quat{q.w / norm, q.x / norm, q.y / norm, q.z / norm}
                          : cvc::physics::quat{};
  p.joints.resize(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) {
    double lo = 0.0, hi = 0.0;
    humanoid_joint_range(p.skeleton, i, lo, hi);
    p.joints[static_cast<std::size_t>(i)] = lo + (at(kHeader + i) + 32767.0) / 65534.0 * (hi - lo);
  }
  out = std::move(p);
  return true;
}

} // namespace ariadne
} // namespace cvc
