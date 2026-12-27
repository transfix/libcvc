/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// g1_web: the G1 walking in a browser by itself (docs/MUJOCO.md, "In a browser"). The Menagerie's
// G1 in MuJoCo, driven by the walk policy humanoid@1 runs on the relay (cvc::physics::g1_walker,
// the same C++ and the same weights), compiled to WebAssembly with cvcpkg's wasm `mujoco`. The page
// (index.html, g1_web_page.js) loads the model into the module's file system, asks for velocity
// commands from the keys, steps the robot every 20 ms of real time and draws it as humanoid@1's
// boxes (cvc::ariadne::humanoid_bones), timing each step. It also replays humanoid_gate_test's
// trace and says how far this build's robot goes apart from the one the trace was recorded on.
//
// Everything is a C function the page calls (ccall/cwrap): one walker per module.

#include <array>
#include <cstdint>
#include <cstdio>
#include <cvc/ariadne/humanoid_pose.h>
#include <cvc/physics/g1_walker.h>
#include <cvc/physics/walk_policy.h>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#define G1W_EXPORT extern "C" EMSCRIPTEN_KEEPALIVE
#else
#define G1W_EXPORT extern "C"
#endif

namespace ph = cvc::physics;
namespace ari = cvc::ariadne;

namespace {
std::unique_ptr<ph::g1_walker> g_walker;
std::string g_model;
std::string g_error;
std::string g_text; // what the last string-returning call returned
std::optional<ph::g1_walker::snapshot> g_saved;
// [x, y, z, heading, w, x, y, z (the pelvis's rotation), vx, vy, vz (world), power W, time s,
//  then the 29 joints]
std::array<double, 13 + ph::g1_joint_count> g_state{};
// Per box: centre (3), rotation w x y z (4), size (3), accent (1).
std::vector<float> g_bones;
int g_push_periods = 0; // periods left of a push on the torso
} // namespace

// Builds the walker from MENAGERIE's unitree_g1/scene.xml, standing at the origin facing +x.
// 0 on success; else -1, and g1w_error() says why.
G1W_EXPORT int g1w_open(const char *menagerie) {
  try {
    if (!ph::g1_walker::available()) {
      g_error = "this build has no MuJoCo";
      return -1;
    }
    ph::g1_walker_options o;
    o.model = std::string(menagerie) + "/unitree_g1/scene.xml";
    g_walker = std::make_unique<ph::g1_walker>(o);
    g_model = o.model;
    g_saved.reset();
    g_error.clear();
    return 0;
  } catch (const std::exception &e) {
    g_walker.reset();
    g_error = e.what();
    return -1;
  }
}

G1W_EXPORT const char *g1w_error() { return g_error.c_str(); }

G1W_EXPORT const char *g1w_version() {
  g_text = ph::mujoco_robot::version();
  return g_text.c_str();
}

// Stands it again at (X, Y) facing YAW, as a fresh walker (its policy's memory and gait clock
// from the start): what humanoid_gate_test's run starts from when X = Y = YAW = 0.
G1W_EXPORT void g1w_reset(double x, double y, double yaw) {
  if (!g_walker)
    return;
  if (x == 0.0 && y == 0.0 && yaw == 0.0) {
    // Built again rather than reset: the gate's runs start from a walker just built.
    ph::g1_walker_options o;
    o.model = g_model;
    g_walker = std::make_unique<ph::g1_walker>(o);
  } else {
    g_walker->reset(x, y, yaw);
  }
  g_push_periods = 0;
}

// The command, in the heading frame: forward m/s, left m/s, yaw rate rad/s (clipped to the
// policy's range).
G1W_EXPORT void g1w_command(double vx, double vy, double wz) {
  if (g_walker)
    g_walker->set_command(vx, vy, wz);
}

// A push on the torso, FX and FY newtons in the world's plan, for N 20 ms periods.
G1W_EXPORT void g1w_push(double fx, double fy, int n) {
  if (!g_walker)
    return;
  ph::mujoco_robot &r = g_walker->robot();
  r.apply_wrench(r.body("torso_link"), {fx, fy, 0.0});
  g_push_periods = n;
}

// N control periods (20 ms each: the policy, then 10 MuJoCo steps of 2 ms). 1 when it has fallen.
G1W_EXPORT int g1w_step(int n) {
  if (!g_walker)
    return 0;
  for (int i = 0; i < n; ++i) {
    g_walker->step();
    if (g_push_periods > 0 && --g_push_periods == 0)
      g_walker->robot().clear_wrenches();
  }
  return g_walker->fallen() ? 1 : 0;
}

// The state, as g_state lays it out (13 + 29 doubles), in the module's heap.
G1W_EXPORT const double *g1w_state() {
  if (!g_walker)
    return g_state.data();
  const ph::vec3 p = g_walker->pelvis_position();
  const ph::quat q = g_walker->pelvis_rotation();
  const ph::vec3 v = g_walker->velocity();
  g_state[0] = p.x;
  g_state[1] = p.y;
  g_state[2] = p.z;
  g_state[3] = g_walker->heading();
  g_state[4] = q.w;
  g_state[5] = q.x;
  g_state[6] = q.y;
  g_state[7] = q.z;
  g_state[8] = v.x;
  g_state[9] = v.y;
  g_state[10] = v.z;
  g_state[11] = g_walker->power();
  g_state[12] = g_walker->time();
  const ph::g1_joints j = g_walker->joint_angles();
  for (int i = 0; i < ph::g1_joint_count; ++i)
    g_state[static_cast<std::size_t>(13 + i)] = j[static_cast<std::size_t>(i)];
  return g_state.data();
}

// The robot as humanoid@1's boxes (cvc::ariadne::humanoid_bones, as room_view draws a G1): 11
// floats a box, their count in g1w_bone_count().
G1W_EXPORT const float *g1w_bones() {
  g_bones.clear();
  if (!g_walker)
    return g_bones.data();
  ari::humanoid_pose pose;
  pose.skeleton = "g1";
  pose.pelvis = g_walker->pelvis_position(); // over feet at the origin: the world's pelvis
  pose.pelvis_rotation = g_walker->pelvis_rotation();
  const ph::g1_joints j = g_walker->joint_angles();
  pose.joints.assign(j.begin(), j.end());
  for (const ari::humanoid_bone &b : ari::humanoid_bones(pose, ph::vec3{0.0, 0.0, 0.0})) {
    for (double d : {b.center.x, b.center.y, b.center.z, b.rotation.w, b.rotation.x, b.rotation.y,
                     b.rotation.z, b.size.x, b.size.y, b.size.z, b.accent ? 1.0 : 0.0})
      g_bones.push_back(static_cast<float>(d));
  }
  return g_bones.data();
}

G1W_EXPORT int g1w_bone_count() { return static_cast<int>(g_bones.size() / 11); }

// The walker's digest (g1_walker::digest, as humanoid_gate_test records it), in hex.
G1W_EXPORT const char *g1w_digest() {
  char b[24];
  std::snprintf(b, sizeof(b), "%016llx",
                static_cast<unsigned long long>(g_walker ? g_walker->digest() : 0));
  g_text = b;
  return g_text.c_str();
}

G1W_EXPORT int g1w_standing() { return g_walker && g_walker->standing() ? 1 : 0; }

G1W_EXPORT void g1w_save() {
  if (g_walker)
    g_saved = g_walker->save();
}

G1W_EXPORT int g1w_restore() {
  if (!g_walker || !g_saved)
    return 0;
  g_walker->restore(*g_saved);
  return 1;
}
