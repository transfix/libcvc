/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// humanoid_gate_test: how far the G1 (humanoid@1's robot, ARIADNE_WORLDS.md section 18.12) goes
// apart from itself on two platforms, the measure section 5's gate per kernel asks for before a
// client runs the robot itself. MuJoCo is deterministic only within one build, so a browser that
// predicts its G1 (holon_config::humanoid_prediction) or simulates it outright drifts from the
// relay's, and this program says how fast.
//
// The run: the Menagerie's G1 (unitree_g1/scene.xml, its own floor) as cvc::physics::g1_walker
// walks it, 60 s of 20 ms control periods (3000 policy evaluations, 30000 MuJoCo steps) through a
// fixed schedule of commands: standing, walking, an arc, a side step, stopping, its 1 m/s run,
// backing up, turning in place. After every period its digest (g1_walker::digest: MuJoCo's whole
// state, the servo gains and the policy's) is kept, and every 25 periods (0.5 s) its pelvis and
// joints (17 significant digits). The trace (tests/data/humanoid_gate_trace.json) holds the
// schedule, the digests and the samples, recorded once (`humanoid_gate_test --record <trace>`)
// and checked in. The schedule is in the trace, so a page that replays it (src/g1_web) needs no
// copy of it.
//
// Replaying it (`humanoid_gate_test <trace> [menagerie]`) walks the same schedule and prints
//   [humanoid-gate] {"platform":...,"first_diff":...,"at":[{"t":1,"pos_m":...,...},...],...}
// with the first period whose digest differs from the trace's and, at 1, 5, 10, 30 and 60 s, how
// far apart the pelvis (in plan and in height), the heading and the joints are, and how long a
// period took. Nothing across platforms is required of it: that is what it measures. What is
// required, in-process: the same schedule walked twice gives every digest again, a walker restored
// from its snapshot at 30 s steps on to the same digests, and the robot walks the schedule without
// falling. Exit codes: 0, 1 when one of those does not hold (or a bad trace), 77 without MuJoCo or
// the Menagerie (the second argument, CVC_MUJOCO_MENAGERIE, or the one the build found).
//
// A plain main(), as plant_gate_test is: googletest has no wasm build, and node runs it there
// (ci.yml's physics-wasm job).

#include <algorithm>
#include <array>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/physics/g1_walker.h>
#include <cvc/physics/walk_policy.h>
#include <exception>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace ph = cvc::physics;

namespace {

constexpr const char *kFormat = "cvc.humanoid.gate/1";
constexpr int kPeriods = 3000;                             // 60 s of 20 ms
constexpr int kSampleEvery = 25;                           // 0.5 s
constexpr int kRestoreAt = 1500;                           // 30 s
constexpr double kPeriod = 0.02;                           // s, g1_walk_policy::control_period
constexpr int kCheckpoints[] = {50, 250, 500, 1500, 3000}; // 1, 5, 10, 30, 60 s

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

std::string hex(std::uint64_t h) {
  char b[24];
  std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(h));
  return b;
}

// A command held until period `until` (exclusive): forward m/s, left m/s, yaw rate rad/s.
struct segment {
  int until = 0;
  double vx = 0.0, vy = 0.0, wz = 0.0;
};

// The schedule the trace is recorded with: everything a G1 avatar is asked for in a room, within
// the policy's range (g1_walk_policy::command_min/max), and nothing it falls at.
std::vector<segment> recorded_schedule() {
  return {
      {150, 0.0, 0.0, 0.0},    //  3 s standing (its stand mode)
      {550, 0.6, 0.0, 0.0},    //  8 s walking
      {850, 0.4, 0.0, 0.5},    //  6 s an arc to the left
      {1050, 0.0, 0.3, 0.0},   //  4 s a side step
      {1250, 0.0, 0.0, 0.0},   //  4 s stopped
      {1650, 1.0, 0.0, 0.0},   //  8 s its run
      {1850, -0.3, 0.0, 0.0},  //  4 s backing up
      {2150, 0.5, -0.2, -0.4}, //  6 s an arc to the right, stepping out
      {2400, 0.0, 0.0, 0.8},   //  5 s turning in place
      {2800, 0.8, 0.0, 0.1},   //  8 s walking on
      {3000, 0.0, 0.0, 0.0},   //  4 s stopped
  };
}

struct sample {
  int period = 0;
  double x = 0, y = 0, z = 0, yaw = 0;
  ph::g1_joints q{};
};

struct run_result {
  std::vector<std::uint64_t> hashes; // after each period
  std::vector<sample> samples;       // at period 0 and every kSampleEvery
  int fell_at = -1;                  // the first period after which it had fallen; -1: never
  double seconds = 0.0;              // wall time of the periods
  std::optional<ph::g1_walker::snapshot> at_restore; // after period kRestoreAt
};

ph::g1_walker_options options(const std::string &menagerie) {
  ph::g1_walker_options o;
  o.model = menagerie + "/unitree_g1/scene.xml";
  return o;
}

sample sample_of(const ph::g1_walker &g, int period) {
  sample s;
  s.period = period;
  const ph::vec3 p = g.pelvis_position();
  s.x = p.x;
  s.y = p.y;
  s.z = p.z;
  s.yaw = g.heading();
  s.q = g.joint_angles();
  return s;
}

const segment &segment_at(const std::vector<segment> &schedule, int period) {
  for (const segment &s : schedule)
    if (period < s.until)
      return s;
  return schedule.back();
}

// Walk G through SCHEDULE from period FROM (its state then) to kPeriods.
void walk(ph::g1_walker &g, const std::vector<segment> &schedule, int from, run_result &r) {
  if (from == 0)
    r.samples.push_back(sample_of(g, 0));
  const auto t0 = std::chrono::steady_clock::now();
  for (int p = from; p < kPeriods; ++p) {
    const segment &s = segment_at(schedule, p);
    g.set_command(s.vx, s.vy, s.wz);
    g.step();
    r.hashes.push_back(g.digest());
    if (r.fell_at < 0 && g.fallen())
      r.fell_at = p + 1;
    if ((p + 1) % kSampleEvery == 0)
      r.samples.push_back(sample_of(g, p + 1));
    if (p + 1 == kRestoreAt)
      r.at_restore = g.save();
  }
  r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

run_result run(const std::string &menagerie, const std::vector<segment> &schedule) {
  ph::g1_walker g(options(menagerie));
  run_result r;
  walk(g, schedule, 0, r);
  return r;
}

// In-process: a second walk gives every digest again, and a walker restored at kRestoreAt steps
// on to the first's. Empty when both hold, else what does not.
std::string in_process(const std::string &menagerie, const std::vector<segment> &schedule,
                       const run_result &a) {
  const run_result b = run(menagerie, schedule);
  if (a.hashes != b.hashes) {
    std::size_t i = 0;
    while (i < a.hashes.size() && i < b.hashes.size() && a.hashes[i] == b.hashes[i])
      ++i;
    return "the same schedule walked twice parts at period " + std::to_string(i + 1);
  }
  if (!a.at_restore)
    return "no snapshot at period " + std::to_string(kRestoreAt);
  ph::g1_walker g(options(menagerie));
  g.restore(*a.at_restore);
  run_result c;
  walk(g, schedule, kRestoreAt, c);
  const std::vector<std::uint64_t> tail(a.hashes.begin() + kRestoreAt, a.hashes.end());
  if (c.hashes != tail)
    return "a walker restored at period " + std::to_string(kRestoreAt) + " steps on differently";
  return {};
}

std::string find_menagerie(int argc, char **argv) {
  if (argc >= 3)
    return argv[2];
  if (const char *e = std::getenv("CVC_MUJOCO_MENAGERIE"); e && *e)
    return e;
#ifdef CVC_MUJOCO_MENAGERIE_DIR
  return CVC_MUJOCO_MENAGERIE_DIR;
#else
  return {};
#endif
}

bool has_g1(const std::string &menagerie) {
  std::error_code ec;
  return !menagerie.empty() &&
         std::filesystem::exists(std::filesystem::path(menagerie) / "unitree_g1" / "scene.xml", ec);
}

int record(const std::string &path, const std::string &menagerie) {
  const std::vector<segment> schedule = recorded_schedule();
  const run_result a = run(menagerie, schedule);
  if (const std::string why = in_process(menagerie, schedule, a); !why.empty()) {
    std::fprintf(stderr, "humanoid_gate: not deterministic in-process: %s\n", why.c_str());
    return 1;
  }
  if (a.fell_at >= 0) {
    std::fprintf(stderr, "humanoid_gate: the G1 fell at period %d: not a schedule to record\n",
                 a.fell_at);
    return 1;
  }
  std::FILE *f = std::fopen(path.c_str(), "w");
  if (!f) {
    std::fprintf(stderr, "humanoid_gate: cannot write %s\n", path.c_str());
    return 1;
  }
  std::fprintf(f,
               "{\n  \"format\": \"%s\",\n  \"recorded_on\": \"%s\",\n  \"mujoco\": \"%s\",\n"
               "  \"model\": \"unitree_g1/scene.xml\",\n  \"period\": %.17g,\n  \"periods\": %d,\n"
               "  \"sample_every\": %d,\n  \"segments\": [",
               kFormat, platform(), ph::mujoco_robot::version().c_str(), kPeriod, kPeriods,
               kSampleEvery);
  for (std::size_t i = 0; i < schedule.size(); ++i)
    std::fprintf(f, "%s[%d, %.17g, %.17g, %.17g]", i == 0 ? "" : ",\n    ", schedule[i].until,
                 schedule[i].vx, schedule[i].vy, schedule[i].wz);
  std::fprintf(f, "],\n  \"hashes\": [");
  for (std::size_t i = 0; i < a.hashes.size(); ++i)
    std::fprintf(f, "%s\"%s\"", i == 0 ? "" : (i % 6 == 0 ? ",\n    " : ", "),
                 hex(a.hashes[i]).c_str());
  std::fprintf(f, "],\n  \"samples\": [");
  for (std::size_t i = 0; i < a.samples.size(); ++i) {
    const sample &s = a.samples[i];
    std::fprintf(f, "%s[%d, %.17g, %.17g, %.17g, %.17g", i == 0 ? "" : ",\n    ", s.period, s.x,
                 s.y, s.z, s.yaw);
    for (double q : s.q)
      std::fprintf(f, ", %.17g", q);
    std::fprintf(f, "]");
  }
  std::fprintf(f, "]\n}\n");
  std::fclose(f);
  const sample &end = a.samples.back();
  std::printf("recorded %d periods on %s (%.3f ms a period): last %s, the pelvis at (%.3f, %.3f), "
              "heading %.3f\nwrote %s\n",
              kPeriods, platform(), 1e3 * a.seconds / kPeriods, hex(a.hashes.back()).c_str(), end.x,
              end.y, end.yaw, path.c_str());
  return 0;
}

double angle_diff(double a, double b) {
  constexpr double kPi = 3.14159265358979323846;
  double d = std::fmod(a - b, 2.0 * kPi);
  if (d > kPi)
    d -= 2.0 * kPi;
  if (d < -kPi)
    d += 2.0 * kPi;
  return std::fabs(d);
}

int replay(const std::string &path, const std::string &menagerie) {
  boost::property_tree::ptree doc;
  try {
    boost::property_tree::read_json(path, doc);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "humanoid_gate: cannot read %s: %s\n", path.c_str(), e.what());
    return 1;
  }
  if (doc.get<std::string>("format", "") != kFormat || doc.get<int>("periods", 0) != kPeriods ||
      doc.get<int>("sample_every", 0) != kSampleEvery) {
    std::fprintf(stderr, "humanoid_gate: %s is not a %s trace of %d periods\n", path.c_str(),
                 kFormat, kPeriods);
    return 1;
  }
  const boost::property_tree::ptree none;
  const auto numbers = [](const boost::property_tree::ptree &row) {
    std::vector<double> v;
    for (const auto &c : row)
      v.push_back(c.second.get_value<double>());
    return v;
  };
  std::vector<segment> schedule;
  for (const auto &s : doc.get_child("segments", none)) {
    const std::vector<double> v = numbers(s.second);
    if (v.size() != 4)
      return std::fprintf(stderr, "humanoid_gate: a segment is not [until, vx, vy, wz]\n"), 1;
    schedule.push_back({static_cast<int>(v[0]), v[1], v[2], v[3]});
  }
  std::vector<std::uint64_t> want;
  for (const auto &h : doc.get_child("hashes", none))
    want.push_back(std::stoull(h.second.get_value<std::string>(), nullptr, 16));
  std::vector<sample> want_samples;
  for (const auto &s : doc.get_child("samples", none)) {
    const std::vector<double> v = numbers(s.second);
    if (v.size() != 5 + ph::g1_joint_count)
      return std::fprintf(stderr, "humanoid_gate: a sample is not [period, x, y, z, yaw, q...]\n"),
             1;
    sample w;
    w.period = static_cast<int>(v[0]);
    w.x = v[1];
    w.y = v[2];
    w.z = v[3];
    w.yaw = v[4];
    std::copy(v.begin() + 5, v.end(), w.q.begin());
    want_samples.push_back(w);
  }
  if (schedule.empty() || schedule.back().until != kPeriods || want.size() != kPeriods ||
      want_samples.size() != kPeriods / kSampleEvery + 1) {
    std::fprintf(stderr, "humanoid_gate: %s is incomplete\n", path.c_str());
    return 1;
  }
  const std::string recorded = doc.get<std::string>("recorded_on", "?");
  std::printf("replaying %s (recorded on %s, %s) on %s with %s\n", path.c_str(), recorded.c_str(),
              doc.get<std::string>("mujoco", "?").c_str(), platform(),
              ph::mujoco_robot::version().c_str());

  const run_result got = run(menagerie, schedule);
  const std::string in_proc = in_process(menagerie, schedule, got);
  std::size_t first_diff = 0; // 1-based; 0: none
  for (std::size_t i = 0; i < want.size() && i < got.hashes.size(); ++i)
    if (want[i] != got.hashes[i]) {
      first_diff = i + 1;
      break;
    }
  // Apart at each checkpoint: the pelvis in plan and in height, the heading, the joints (the
  // largest), each the most it has been up to then.
  std::string at;
  double pos = 0.0, dz = 0.0, yaw = 0.0, q = 0.0;
  std::size_t next = 0;
  for (std::size_t i = 0; i < want_samples.size(); ++i) {
    const sample &w = want_samples[i], &g = got.samples[i];
    pos = std::max(pos, std::hypot(g.x - w.x, g.y - w.y));
    dz = std::max(dz, std::fabs(g.z - w.z));
    yaw = std::max(yaw, angle_diff(g.yaw, w.yaw));
    for (int j = 0; j < ph::g1_joint_count; ++j)
      q = std::max(q,
                   std::fabs(g.q[static_cast<std::size_t>(j)] - w.q[static_cast<std::size_t>(j)]));
    if (next < std::size(kCheckpoints) && w.period == kCheckpoints[next]) {
      char b[200];
      std::snprintf(b, sizeof(b),
                    "%s{\"t\":%g,\"pos_m\":%.3e,\"dz_m\":%.3e,\"yaw_rad\":%.3e,\"joint_rad\":%.3e}",
                    next == 0 ? "" : ",", w.period * kPeriod, pos, dz, yaw, q);
      at += b;
      ++next;
    }
  }
  const double ms = 1e3 * got.seconds / kPeriods;
  std::printf("[humanoid-gate] {\"platform\":\"%s\",\"recorded_on\":\"%s\",\"mujoco\":\"%s\","
              "\"exact\":%s,\"first_diff\":%zu,\"periods\":%d,\"at\":[%s],\"fell_at\":%d,"
              "\"ms_per_period\":%.3f,\"in_process\":%s}\n",
              platform(), recorded.c_str(), ph::mujoco_robot::version().c_str(),
              first_diff == 0 ? "true" : "false", first_diff, kPeriods, at.c_str(), got.fell_at, ms,
              in_proc.empty() ? "true" : "false");
  if (first_diff == 0)
    std::printf("the same bits as the trace: every period's digest matches\n");
  else
    std::printf("parts from the trace at period %zu (%.2f s; trace %s, this build %s); 60 s on "
                "the pelvis is %.3e m from it in plan\n",
                first_diff, first_diff * kPeriod, hex(want[first_diff - 1]).c_str(),
                hex(got.hashes[first_diff - 1]).c_str(), pos);
  std::printf("%.3f ms a period (the policy and 10 MuJoCo steps of 2 ms), %.1fx real time\n", ms,
              kPeriod * 1e3 / ms);
  int failures = 0;
  if (!in_proc.empty()) {
    std::printf("FAIL in-process: %s\n", in_proc.c_str());
    ++failures;
  }
  if (got.fell_at >= 0) {
    std::printf("FAIL the G1 fell at period %d (%.2f s)\n", got.fell_at, got.fell_at * kPeriod);
    ++failures;
  }
  if (failures)
    return 1;
  std::printf("ok: deterministic in-process, and it walked the schedule without falling\n");
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  const bool rec = argc >= 3 && std::strcmp(argv[1], "--record") == 0;
  if (!(rec ? argc <= 4 : (argc == 2 || argc == 3))) {
    std::fprintf(stderr, "usage: humanoid_gate_test [--record] <trace.json> [menagerie]\n");
    return 1;
  }
  if (!ph::g1_walker::available()) {
    std::printf("SKIP: built without MuJoCo (CVC_WITH_MUJOCO)\n");
    return 77;
  }
  // The trace's path is argv[1], or argv[2] after --record; the Menagerie follows it.
  char **args = rec ? argv + 1 : argv;
  const int nargs = rec ? argc - 1 : argc;
  const std::string menagerie = find_menagerie(nargs, args);
  if (!has_g1(menagerie)) {
    std::printf("SKIP: no MuJoCo Menagerie with unitree_g1/scene.xml (give it as the last "
                "argument, or CVC_MUJOCO_MENAGERIE)\n");
    return 77;
  }
  try {
    return rec ? record(args[1], menagerie) : replay(args[1], menagerie);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "humanoid_gate: %s\n", e.what());
    return 1;
  }
}
