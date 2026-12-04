/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// plant_gate_test: the determinism gate for each vehicle plant as a client runs it
// (ARIADNE_WORLDS.md section 5's gate per kernel, section 18.7). A client predicts the vehicle it
// drives with the relay's plant (OW5b, OW5d, OW5e, OW5i), and the prediction is corrected when it
// drifts from the relay's samples, so how far the same steps go apart on two platforms is how
// often a client is corrected. This program says how far, for each kernel:
//
//   kinematic  nav's bicycle (kinematic_vehicle_step), as the relay's kinematic plant moves it;
//   dynamic    the single-track model (dyn_bike_plant), through dynamic_vehicle_model;
//   dynamic4w  four wheels on their suspension (dyn_4w_plant);
//   jolt       a Jolt vehicle in a world of its own, on a flat ground.
//
// Each is driven as the holon drives it: 1080 steps of 1/120 s (9 s), its navigator ticking every
// 7, a scripted driver's drive axes turned into its command after each step (holon::
// drive_command), a sample correction at step 540 (dynamic_vehicle_model::at, the reconcile
// path), and its state hashed after every step (FNV-1a over the IEEE bits). The trace
// (tests/data/plant_gate_trace.json) holds each kernel's hashes and, every 12 steps, where it was
// (17 significant digits), recorded once (`plant_gate_test --record <trace>`) and checked in.
//
// Replaying it (`plant_gate_test <trace>`), a kernel whose gate is `exact` must give every hash;
// one whose gate is `bounded` must stay within its bounds of the trace's positions and headings
// (1 um and 1 urad over the 9 s, open loop: some 50000 times under a client's reconcile
// tolerance), and says where its hashes first differ. Every kernel prints a line
//   [plant-gate] {"kernel":...,"platform":...,"exact":...,"first_diff":...,"max_pos_m":...,...}
// so CI records the drift on every platform it runs on. Each run also checks, in-process, that a
// copy of the vehicle from step 540 steps on to the same hashes (a restore).
//
// A plain main(), as physics_replay_test is: googletest has no wasm build. Exit codes: 0 when
// every kernel holds its gate, 1 when one does not (or a bad trace), 77 when no kernel can run.

#include <algorithm>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cvc/ariadne/avatar_physics.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/vehicle_drive.h>
#include <cvc/ariadne/vehicle_dynamics.h>
#include <cvc/ariadne/vehicle_kinematics.h>
#include <cvc/physics/backend.h>
#include <exception>
#include <functional>
#include <string>
#include <vector>

namespace ari = cvc::ariadne;

namespace {

constexpr const char *kFormat = "cvc.plant.gate/1";
constexpr double kDt = 1.0 / 120.0;
constexpr int kTickSteps = 7;
constexpr int kSteps = 1080;
constexpr int kSampleEvery = 12;
constexpr int kCorrectAt = 540;
constexpr double kBoundPos = 1e-6; // m
constexpr double kBoundYaw = 1e-6; // rad

const char *platform() {
#if defined(__EMSCRIPTEN__)
  return "wasm32 (emscripten)";
#elif defined(_MSC_VER) && defined(_M_X64)
  return "x86_64 (msvc)";
#elif defined(_MSC_VER) && defined(_M_ARM64)
  return "arm64 (msvc)";
#elif defined(__APPLE__) && defined(__aarch64__)
  return "arm64 (apple clang)";
#elif defined(__APPLE__) && defined(__x86_64__)
  return "x86_64 (apple clang)";
#elif defined(__clang__) && defined(__x86_64__)
  return "x86_64 (clang)";
#elif defined(__clang__) && defined(__aarch64__)
  return "arm64 (clang)";
#elif defined(__GNUC__) && defined(__x86_64__)
  return "x86_64 (gcc)";
#elif defined(__GNUC__) && defined(__aarch64__)
  return "arm64 (gcc)";
#else
  return "unknown";
#endif
}

// FNV-1a over the bits of a run of doubles.
struct hasher {
  std::uint64_t h = 1469598103934665603ull;
  void add(double d) {
    std::uint64_t u = 0;
    std::memcpy(&u, &d, sizeof u);
    for (int i = 0; i < 8; ++i) {
      h ^= (u >> (8 * i)) & 0xffu;
      h *= 1099511628211ull;
    }
  }
};

std::string hex(std::uint64_t h) {
  char b[24];
  std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(h));
  return b;
}

struct sample {
  double x = 0, y = 0, yaw = 0;
};

struct kernel_run {
  bool ran = false;
  std::string why; // not run: why (no Jolt)
  std::vector<std::uint64_t> hashes;
  std::vector<sample> samples; // every kSampleEvery steps
  bool restore_ok = true;      // a copy from kCorrectAt stepped on to the same hashes
};

// The scripted driver: its drive axes over the run, each a dyadic share (exact everywhere).
ari::avatar_intent driver(int step) {
  ari::avatar_intent in;
  const int phase = step / 120;
  in.steer = 0.0;
  in.throttle = 0.0;
  in.brake = 0.0;
  switch (phase) {
  case 0:
  case 1:
    in.throttle = 0.75; // away
    break;
  case 2:
    in.throttle = 0.5;
    in.steer = 0.5; // left
    break;
  case 3:
    in.throttle = 0.5;
    in.steer = -0.75; // right
    break;
  case 4:
    in.brake = 1.0; // stop
    break;
  case 5:
    in.throttle = -0.5; // reverse
    in.steer = 0.25;
    break;
  case 6:
    in.brake = 0.5;
    break;
  default:
    in.throttle = 0.25; // coast on
    break;
  }
  return in;
}

ari::holon::drive_envelope envelope() {
  ari::holon::drive_envelope env;
  env.max_steer = 0.5;
  env.max_accel = 3.0;
  env.max_decel = 7.0;
  return env;
}

// A Humvee-like vehicle, every number literal.
ari::dynamic_drive drive_of(const std::string &plant) {
  ari::dynamic_drive d;
  d.plant = plant;
  d.preset = "humvee";
  d.mass = 2400.0;
  d.max_speed = 20.0;
  d.max_accel = 3.0;
  d.max_decel = 7.0;
  d.max_steer = 0.5;
  d.lock = 0.5;
  d.vmax = 20.0;
  d.a_hold = 3.0;
  d.tick_steps = kTickSteps;
  d.phase = 0;
  d.ground = 0.0;
  return d;
}

cvc::physics::body_state start_pose(double z) {
  cvc::physics::body_state s;
  s.position = {0.0, 0.0, z};
  s.active = true;
  return s;
}

kernel_run run_kinematic() {
  kernel_run r;
  ari::kinematic_drive k;
  k.wheelbase = 3.25;
  k.lock = 0.5;
  k.vmax = 20.0;
  k.a_max = 3.0;
  k.allow_reverse = true;
  k.rear_x = -1.625;
  k.tick_steps = kTickSteps;
  k.nsub = 1;
  k.phase = 0;
  k.max_steer = 0.5;
  k.max_accel = 3.0;
  k.max_decel = 7.0;
  const ari::holon::drive_envelope env = envelope();
  const auto hash_of = [](const ari::kinematic_vehicle &v) {
    hasher h;
    for (double d : {v.rx, v.ry, v.heading, v.speed, v.box[0], v.box[1], v.box[2], v.box[3], v.vx,
                     v.vy, v.steer_cmd, v.accel_cmd})
      h.add(d);
    return h.h;
  };
  ari::kinematic_vehicle v = ari::kinematic_vehicle_at(k, start_pose(0.95), 0, kDt);
  ari::kinematic_vehicle copy;
  std::vector<std::uint64_t> tail;
  const auto step = [&](ari::kinematic_vehicle &w, int i) {
    ari::kinematic_vehicle_step(w, k, static_cast<std::uint64_t>(i + 1), kDt);
    const ari::holon::drive_cmd c =
        ari::holon::drive_command(driver(i), env, w.speed, kTickSteps * kDt);
    w.steer_cmd = c.steer;
    w.accel_cmd = c.accel;
  };
  for (int i = 0; i < kSteps; ++i) {
    if (i == kCorrectAt) {
      // The reconcile path: the vehicle again from its own chassis, as a sample gives it.
      const ari::kinematic_vehicle was = v;
      v = ari::kinematic_vehicle_at(k, ari::kinematic_vehicle_state(was),
                                    static_cast<std::uint64_t>(i), kDt);
      v.steer_cmd = was.steer_cmd;
      v.accel_cmd = was.accel_cmd;
      copy = v;
    }
    step(v, i);
    r.hashes.push_back(hash_of(v));
    if ((i + 1) % kSampleEvery == 0)
      r.samples.push_back({v.box[0], v.box[1], v.box[3]});
  }
  for (int i = kCorrectAt; i < kSteps; ++i) {
    step(copy, i);
    tail.push_back(hash_of(copy));
  }
  r.restore_ok = std::equal(tail.begin(), tail.end(), r.hashes.begin() + kCorrectAt);
  r.ran = true;
  return r;
}

kernel_run run_dynamic(const std::string &plant) {
  kernel_run r;
  const ari::dynamic_drive d = drive_of(plant);
  ari::jolt_vehicle_world jw;
  const bool jolt = plant == "jolt";
  if (jolt) {
    if (!cvc::physics::backend_available(cvc::physics::backend::jolt) ||
        !(cvc::physics::backend_capabilities(cvc::physics::backend::jolt) &
          cvc::physics::cap_determinism_cross_platform)) {
      r.why = "no cross-platform-deterministic Jolt in this build";
      return r;
    }
    ari::avatar_static ground;
    ground.type = ari::avatar_static::kind::box;
    ground.center = {0.0, 0.0, -0.5};
    ground.half_extents = {400.0, 400.0, 0.5};
    ground.ground = true;
    jw.statics.push_back(ground);
    jw.gravity = {0.0, 0.0, -9.81};
  }
  ari::dynamic_vehicle_model model(d, kDt, {}, jolt ? &jw : nullptr);
  const ari::holon::drive_envelope env = envelope();
  const auto hash_of = [](const ari::dynamic_vehicle &v) {
    hasher h;
    for (double x : {v.box[0], v.box[1], v.box[2], v.box[3], v.pitch, v.roll, v.vx, v.vy, v.wz,
                     v.steer_cmd, v.accel_cmd})
      h.add(x);
    return h.h;
  };
  ari::dynamic_vehicle v = model.at(start_pose(jolt ? 1.25 : 0.95), 0);
  ari::dynamic_vehicle copy;
  const auto step = [&](ari::dynamic_vehicle &w, int i) {
    model.step(w, static_cast<std::uint64_t>(i + 1));
    const ari::holon::drive_cmd c = ari::holon::drive_command(
        driver(i), env, ari::dynamic_vehicle_model::speed(w), kTickSteps * kDt);
    w.steer_cmd = c.steer;
    w.accel_cmd = c.accel;
  };
  for (int i = 0; i < kSteps; ++i) {
    if (i == kCorrectAt) {
      // The reconcile path: the vehicle again from its own chassis, like itself.
      const ari::dynamic_vehicle was = v;
      v = model.at(ari::dynamic_vehicle_state(was), static_cast<std::uint64_t>(i), &was);
      copy = v;
    }
    step(v, i);
    r.hashes.push_back(hash_of(v));
    if ((i + 1) % kSampleEvery == 0)
      r.samples.push_back({v.box[0], v.box[1], v.box[3]});
  }
  std::vector<std::uint64_t> tail;
  for (int i = kCorrectAt; i < kSteps; ++i) {
    step(copy, i);
    tail.push_back(hash_of(copy));
  }
  r.restore_ok = std::equal(tail.begin(), tail.end(), r.hashes.begin() + kCorrectAt);
  r.ran = true;
  return r;
}

struct kernel {
  const char *name;
  const char *gate; // "exact" or "bounded"
  std::function<kernel_run()> run;
};

const std::vector<kernel> &kernels() {
  static const std::vector<kernel> ks = {
      {"kinematic", "bounded", run_kinematic},
      {"dynamic", "bounded", [] { return run_dynamic("dynamic"); }},
      {"dynamic4w", "bounded", [] { return run_dynamic("dynamic4w"); }},
      {"jolt", "bounded", [] { return run_dynamic("jolt"); }},
  };
  return ks;
}

int record(const std::string &path) {
  std::FILE *f = std::fopen(path.c_str(), "w");
  if (!f) {
    std::fprintf(stderr, "plant_gate: cannot write %s\n", path.c_str());
    return 1;
  }
  std::fprintf(f, "{\n  \"format\": \"%s\",\n  \"recorded_on\": \"%s\",\n  \"kernels\": {", kFormat,
               platform());
  bool first = true;
  for (const kernel &k : kernels()) {
    const kernel_run a = k.run(), b = k.run();
    if (!a.ran) {
      std::printf("skipped %-10s %s\n", k.name, a.why.c_str());
      continue;
    }
    if (a.hashes != b.hashes || !a.restore_ok) {
      std::fprintf(stderr, "plant_gate: %s is not deterministic in-process%s\n", k.name,
                   a.restore_ok ? "" : " (a restored copy goes its own way)");
      std::fclose(f);
      return 1;
    }
    std::fprintf(f, "%s\n    \"%s\": {\n      \"gate\": \"%s\",\n      \"hashes\": [",
                 first ? "" : ",", k.name, k.gate);
    for (std::size_t i = 0; i < a.hashes.size(); ++i)
      std::fprintf(f, "%s\"%s\"", i == 0 ? "" : (i % 6 == 0 ? ",\n        " : ", "),
                   hex(a.hashes[i]).c_str());
    std::fprintf(f, "],\n      \"samples\": [");
    for (std::size_t i = 0; i < a.samples.size(); ++i)
      std::fprintf(f, "%s[%.17g, %.17g, %.17g]", i == 0 ? "" : ",\n        ", a.samples[i].x,
                   a.samples[i].y, a.samples[i].yaw);
    std::fprintf(f, "]\n    }");
    std::printf("recorded %-10s %4zu steps, last %s, at (%.3f, %.3f)\n", k.name, a.hashes.size(),
                hex(a.hashes.back()).c_str(), a.samples.back().x, a.samples.back().y);
    first = false;
  }
  std::fprintf(f, "\n  }\n}\n");
  std::fclose(f);
  std::printf("wrote %s on %s\n", path.c_str(), platform());
  return 0;
}

double angle_diff(double a, double b) {
  double d = std::fmod(a - b, 2.0 * 3.14159265358979323846);
  if (d > 3.14159265358979323846)
    d -= 2.0 * 3.14159265358979323846;
  if (d < -3.14159265358979323846)
    d += 2.0 * 3.14159265358979323846;
  return std::fabs(d);
}

int replay(const std::string &path) {
  boost::property_tree::ptree doc;
  try {
    boost::property_tree::read_json(path, doc);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "plant_gate: cannot read %s: %s\n", path.c_str(), e.what());
    return 1;
  }
  if (doc.get<std::string>("format", "") != kFormat) {
    std::fprintf(stderr, "plant_gate: %s is not a %s trace\n", path.c_str(), kFormat);
    return 1;
  }
  const boost::property_tree::ptree none;
  const boost::property_tree::ptree &all = doc.get_child("kernels", none);
  const std::string recorded = doc.get<std::string>("recorded_on", "?");
  std::printf("replaying %s (recorded on %s) on %s\n", path.c_str(), recorded.c_str(), platform());
  int failures = 0, ran = 0;
  for (const kernel &k : kernels()) {
    const kernel_run got = k.run();
    if (!got.ran) {
      std::printf("skip %-10s %s\n", k.name, got.why.c_str());
      continue;
    }
    ++ran;
    const auto it = all.find(k.name);
    if (it == all.not_found()) {
      std::printf("FAIL %-10s not in the trace: record it again\n", k.name);
      ++failures;
      continue;
    }
    const std::string gate = it->second.get<std::string>("gate", "bounded");
    std::vector<std::uint64_t> want;
    for (const auto &h : it->second.get_child("hashes", none))
      want.push_back(std::stoull(h.second.get_value<std::string>(), nullptr, 16));
    std::vector<sample> want_samples;
    for (const auto &s : it->second.get_child("samples", none)) {
      std::vector<double> xyz;
      for (const auto &c : s.second)
        xyz.push_back(c.second.get_value<double>());
      if (xyz.size() == 3)
        want_samples.push_back({xyz[0], xyz[1], xyz[2]});
    }
    std::size_t first_diff = 0; // 1-based; 0: none
    for (std::size_t i = 0; i < want.size() && i < got.hashes.size(); ++i)
      if (want[i] != got.hashes[i]) {
        first_diff = i + 1;
        break;
      }
    const bool same_length =
        want.size() == got.hashes.size() && want_samples.size() == got.samples.size();
    const bool exact = same_length && first_diff == 0;
    double max_pos = 0.0, max_yaw = 0.0;
    for (std::size_t i = 0; i < want_samples.size() && i < got.samples.size(); ++i) {
      max_pos = std::max(max_pos, std::hypot(got.samples[i].x - want_samples[i].x,
                                             got.samples[i].y - want_samples[i].y));
      max_yaw = std::max(max_yaw, angle_diff(got.samples[i].yaw, want_samples[i].yaw));
    }
    bool ok = same_length && got.restore_ok;
    if (gate == "exact")
      ok = ok && exact;
    else
      ok = ok && max_pos <= kBoundPos && max_yaw <= kBoundYaw;
    std::printf("[plant-gate] {\"kernel\":\"%s\",\"platform\":\"%s\",\"recorded_on\":\"%s\","
                "\"gate\":\"%s\",\"exact\":%s,\"first_diff\":%zu,\"steps\":%zu,\"max_pos_m\":%.3e,"
                "\"max_yaw_rad\":%.3e,\"restore\":%s}\n",
                k.name, platform(), recorded.c_str(), gate.c_str(), exact ? "true" : "false",
                first_diff, got.hashes.size(), max_pos, max_yaw, got.restore_ok ? "true" : "false");
    if (ok) {
      std::printf("ok   %-10s %s gate: %s\n", k.name, gate.c_str(),
                  exact ? "every step's hash matches"
                        : "within its bounds of the trace (its hashes part at a step)");
    } else {
      ++failures;
      if (!same_length)
        std::printf("FAIL %-10s %zu steps in the trace, %zu in this run\n", k.name, want.size(),
                    got.hashes.size());
      else if (!got.restore_ok)
        std::printf("FAIL %-10s a copy from step %d steps on differently in-process\n", k.name,
                    kCorrectAt);
      else
        std::printf("FAIL %-10s %s gate: step %zu of %zu differs (trace %s, this build %s); "
                    "drift %.3e m, %.3e rad\n",
                    k.name, gate.c_str(), first_diff, want.size(),
                    first_diff ? hex(want[first_diff - 1]).c_str() : "-",
                    first_diff ? hex(got.hashes[first_diff - 1]).c_str() : "-", max_pos, max_yaw);
    }
  }
  if (ran == 0) {
    std::printf("SKIP: no kernel could run in this build\n");
    return 77;
  }
  if (failures) {
    std::printf("%d kernel(s) do not hold their gate\n", failures);
    return 1;
  }
  std::printf("every kernel holds its gate\n");
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  const bool rec = argc == 3 && std::strcmp(argv[1], "--record") == 0;
  if (!(rec || argc == 2)) {
    std::fprintf(stderr, "usage: plant_gate_test [--record] <trace.json>\n");
    return 1;
  }
  try {
    return rec ? record(argv[2]) : replay(argv[1]);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "plant_gate: %s\n", e.what());
    return 1;
  }
}
