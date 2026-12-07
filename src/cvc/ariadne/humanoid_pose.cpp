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

namespace {

namespace ph = cvc::physics;

// A block of the G1's figure, in body BODY's frame: its centre and size (m), the bounds of the
// Menagerie's meshes (pelvis.STL, torso_link_rev_1_0.STL, head_link.STL, the rubber hands,
// ankle_roll_link.STL) where g1.xml places them. Unitree Robotics' model, BSD-3-Clause: the notice
// is beside the G1's numbers in src/cvc/physics/walk_policy.cpp.
struct g1_block {
  int body;
  double center[3], size[3];
  bool accent;
};
constexpr g1_block kG1Blocks[] = {
    {0, {0.0, 0.0, -0.072}, {0.10, 0.13, 0.15}, false},          // pelvis
    {15, {0.0085, 0.0, 0.1515}, {0.151, 0.216, 0.321}, false},   // torso
    {15, {0.008, 0.0, 0.384}, {0.14, 0.156, 0.206}, true},       // head
    {22, {0.1075, -0.0115, 0.010}, {0.132, 0.067, 0.106}, true}, // left hand
    {29, {0.1075, 0.0115, 0.010}, {0.132, 0.067, 0.106}, true},  // right hand
    {6, {0.038, 0.0, -0.0055}, {0.208, 0.076, 0.059}, true},     // left foot
    {12, {0.038, 0.0, -0.0055}, {0.208, 0.076, 0.059}, true}};   // right foot
// A link shorter than this (m) is drawn by its neighbours' boxes, not a box of its own.
constexpr double kShortestLink = 0.04;

ph::quat qmul(const ph::quat &a, const ph::quat &b) {
  return {
      a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
      a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}
ph::vec3 qrotate(const ph::quat &q, const ph::vec3 &v) {
  const ph::vec3 u{q.x, q.y, q.z};
  const ph::vec3 t{2.0 * (u.y * v.z - u.z * v.y), 2.0 * (u.z * v.x - u.x * v.z),
                   2.0 * (u.x * v.y - u.y * v.x)};
  return {v.x + q.w * t.x + (u.y * t.z - u.z * t.y), v.y + q.w * t.y + (u.z * t.x - u.x * t.z),
          v.z + q.w * t.z + (u.x * t.y - u.y * t.x)};
}
ph::quat qconj(const ph::quat &q) { return {q.w, -q.x, -q.y, -q.z}; }
// The rotation taking +x to the unit vector D (the shortest one).
ph::quat from_x(const ph::vec3 &d) {
  const double c = d.x; // cos of the angle
  if (c < -1.0 + 1e-12)
    return {0.0, 0.0, 0.0, 1.0}; // half a turn about z
  const double w = std::sqrt(0.5 * (1.0 + c));
  const double k = 0.5 / w; // the axis x cross d = (0, -d.z, d.y), times sin(a / 2) / sin(a)
  return {w, 0.0, -d.z * k, d.y * k};
}

} // namespace

std::vector<humanoid_bone> humanoid_bones(const humanoid_pose &pose, const ph::vec3 &feet) {
  std::vector<humanoid_bone> out;
  if (pose.skeleton != "g1" || pose.joints.size() != static_cast<std::size_t>(ph::g1_joint_count))
    return out;
  ph::g1_joints q{};
  std::copy(pose.joints.begin(), pose.joints.end(), q.begin());
  const std::array<ph::g1_body_pose, ph::g1_body_count> b =
      ph::g1_body_poses(feet + pose.pelvis, pose.pelvis_rotation, q);
  // Each link from its parent's origin to its own, rigid in the parent's frame (its own hinge
  // turns the link after it).
  for (int i = 1; i < ph::g1_body_count; ++i) {
    const ph::g1_body_pose &p = b[static_cast<std::size_t>(ph::g1_body_parent(i))];
    const ph::vec3 w = b[static_cast<std::size_t>(i)].position - p.position;
    const ph::vec3 local = qrotate(qconj(p.rotation), w);
    const double len = std::sqrt(local.x * local.x + local.y * local.y + local.z * local.z);
    if (len < kShortestLink)
      continue;
    const double thick = i <= 12 ? 0.075 : i <= 15 ? 0.09 : 0.055; // legs, spine, arms
    humanoid_bone bone;
    bone.center = p.position + w * 0.5;
    bone.rotation = qmul(p.rotation, from_x(local * (1.0 / len)));
    bone.size = {len, thick, thick};
    out.push_back(bone);
  }
  for (const g1_block &k : kG1Blocks) {
    const ph::g1_body_pose &p = b[static_cast<std::size_t>(k.body)];
    humanoid_bone bone;
    bone.center = p.position + qrotate(p.rotation, {k.center[0], k.center[1], k.center[2]});
    bone.rotation = p.rotation;
    bone.size = {k.size[0], k.size[1], k.size[2]};
    bone.accent = k.accent;
    out.push_back(bone);
  }
  return out;
}

std::size_t humanoid_bone_count(const std::string &skeleton) {
  humanoid_pose rest;
  rest.skeleton = skeleton;
  rest.joints.assign(static_cast<std::size_t>(humanoid_joint_count(skeleton)), 0.0);
  return humanoid_bones(rest, ph::vec3{}).size();
}

} // namespace ariadne
} // namespace cvc
