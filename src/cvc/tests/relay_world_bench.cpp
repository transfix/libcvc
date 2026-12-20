/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// relay_world_bench: what the relay's world costs at its rate (ARIADNE_WORLDS.md section 18.7,
// "the cost of 120 Hz with many vehicles"). Each room step runs what arisrv's does, in its order,
// with no network: the server document's step, the server pump (the holon, which steps the
// document's world at the rate: its physics, the navigators' tick), then the room step's entities
// and pose stream (room_entity_relay, publish_world_on, room_pose_relay) to every person in the
// room as a viewer, each snapshot encoded as the transports encode it (its bytes counted). The
// holon runs lockstep at the room's 60 Hz: two quanta a room step at 120 Hz, one at 60.
//
// Scenarios: a fleet of N Humvees on one plant (kinematic, dynamic, dynamic4w, jolt) driving
// between rally points on a flat square, with P people walking in it, at each rate. Per scenario
// one line: the room step's mean, p50, p95, p99 and max in ms (against 16.67, the room step) and
// its split (document, pump, room), the navigators' ticks (mean and longest), the process's CPU
// in cores, and the pose stream (bytes a snapshot, kb/s a viewer). --json FILE appends one JSON
// object a scenario.
//
//   relay_world_bench [--kinds kinematic,jolt] [--counts 50,200] [--people 0,16] [--hz 120,60]
//                     [--seconds 20] [--warmup 3] [--json FILE]
//   relay_world_bench --smoke      a few seconds: 20 kinematic, 2 people, 1 s; fails on nonsense
//
// Exit 77 (a skip) without yaml-cpp. Build it Release for numbers.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/conference/room_entities.h>
#include <cvc/ariadne/conference/room_intrinsics.h> // room_join
#include <cvc/ariadne/conference/room_lane.h>       // encode_lane_pose_snapshot: the wire bytes
#include <cvc/ariadne/conference/room_pose_relay.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/holon_sync.h>
#include <cvc/ariadne/loader.h> // LoadResult
#include <cvc/ariadne/scene_world.h>
#include <cvc/ariadne/server_document.h>
#include <cvc/ariadne/world_vehicles.h>
#include <cvc/core/app.h>
#include <cvc/physics/backend.h>
#include <cvc/state/state_transport.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#endif

namespace ari = cvc::ariadne;
namespace rc = cvc::ariadne::conference;
namespace fs = std::filesystem;

namespace {

constexpr const char *kRoom = "bench";

// The process's CPU time so far (user and system), in seconds.
double cpu_seconds() {
#ifdef _WIN32
  FILETIME created, exited, kernel, user;
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
    return 0.0;
  const auto s = [](const FILETIME &f) {
    ULARGE_INTEGER u;
    u.LowPart = f.dwLowDateTime;
    u.HighPart = f.dwHighDateTime;
    return static_cast<double>(u.QuadPart) * 1e-7;
  };
  return s(kernel) + s(user);
#else
  rusage r{};
  if (getrusage(RUSAGE_SELF, &r) != 0)
    return 0.0;
  return static_cast<double>(r.ru_utime.tv_sec + r.ru_stime.tv_sec) +
         1e-6 * static_cast<double>(r.ru_utime.tv_usec + r.ru_stime.tv_usec);
#endif
}

// Every viewer connected: each snapshot encoded as the transports send it, and its bytes counted.
class counting_transport : public cvc::state_transport {
public:
  std::uint64_t snapshots = 0, bytes = 0, entries = 0;
  std::size_t largest = 0;
  void register_shard(cvc::state_cluster_shard *) override {}
  void unregister_shard(cvc::state_cluster_shard *) override {}
  publish_stats publish(const cvc::state_mutation &) override { return {}; }
  std::size_t pump_shard(cvc::state_cluster_shard &) override { return 0; }
  std::size_t pump_all() override { return 0; }
  void flush() override {}
  std::size_t push_pose_snapshot_to(const std::string &, const cvc::pose_snapshot &s) override {
    const std::size_t n = rc::encode_lane_pose_snapshot(s).size();
    ++snapshots;
    bytes += n;
    entries += s.entries.size();
    largest = std::max(largest, n);
    return 1;
  }
};

struct scenario {
  std::string kind; // the fleet's plant
  int vehicles = 0, people = 0;
  double hz = 120.0;
};

struct result {
  bool ok = false;
  std::string why;
  std::size_t steps = 0;
  double mean = 0, p50 = 0, p95 = 0, p99 = 0, max = 0; // room step, ms
  double doc = 0, pump = 0, room = 0;                  // means, ms
  std::uint64_t nav_ticks = 0;
  double nav_mean_ms = 0, nav_max_ms = 0;
  double cores = 0;                       // CPU seconds over wall seconds
  double snap_bytes = 0, kbps_viewer = 0; // the pose stream
  std::size_t snap_largest = 0;
  double entries_per_snapshot = 0;
  int moved = 0; // vehicles that went 5 m or more over the measured steps
  // For the smoke's failure line: who the relay saw, and what its pose stream did with them.
  std::size_t roster = 0, participants = 0;
  std::uint64_t st_snapshots = 0, st_unsent = 0;
};

std::string document(const scenario &sc) {
  const double side = std::max(400.0, 25.0 * std::sqrt(static_cast<double>(sc.vehicles)) * 1.2);
  std::ostringstream d;
  d << "meta: { name: relay world bench, min_libcvc: 4.0.11 }\n"
    << "requires: [relay, scene.physics]\n"
    << "world:\n"
    << "  vehicles:\n"
    << "    archetypes:\n"
    << "      humvee: { vehicle: humvee, controllers: [nav@1, none] }\n"
    << "    start:\n"
    << "      - { fleet: f, archetype: humvee, plant: " << sc.kind << ", count: " << sc.vehicles
    << ", seed: 7, rally: { count: 4 }, policy: builtin, keys: summary }\n"
    << "scene:\n"
    << "  physics: {}\n"
    << "  world: { source: square, cell: 4 }\n"
    << "  nodes:\n"
    << "    - node: square\n"
    << "      world: square\n"
    << "      source: { box: { size: [" << side << ", " << side << ", 1] } }\n"
    << "      transform: { position: [0, 0, -0.5] }\n"
    << "      body: static\n";
  return d.str();
}

double percentile(std::vector<double> v, double q) {
  if (v.empty())
    return 0.0;
  std::sort(v.begin(), v.end());
  return v[std::min(v.size() - 1, static_cast<std::size_t>(q * static_cast<double>(v.size())))];
}

double mean_of(const std::vector<double> &v) {
  double s = 0.0;
  for (double x : v)
    s += x;
  return v.empty() ? 0.0 : s / static_cast<double>(v.size());
}

result run(const scenario &sc, double warmup_s, double seconds, const fs::path &dir) {
  result r;
  const fs::path path = dir / ("bench_" + sc.kind + "_" + std::to_string(sc.vehicles) + ".ari");
  std::ofstream(path, std::ios::binary) << document(sc);
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  // As arisrv: the world on the room's clock, at the rate.
  const double hz = sc.hz;
  doc.runtime().add_load_hook(
      [hz](ari::LoadResult &lr, const std::string &) { lr.scene.clock.hz = hz; });
  for (const std::string &w : doc.load(path.string()))
    std::fprintf(stderr, "relay_world_bench: the document warns: %s\n", w.c_str());
  ari::SceneWorld *world = doc.runtime().scene_world();
  ari::WorldVehicles *vehicles = world ? world->vehicles() : nullptr;
  if (!vehicles) {
    r.why = "no vehicles";
    return r;
  }
  ari::holon h(ari::holon_role::server, ari::room_holon_config(hz));
  std::string why;
  if (!h.attach_world(world, &why)) {
    r.why = why;
    return r;
  }
  doc.runtime().set_world_external(true);

  // The people: joined through the room tree, as clients join, each walking a line back and forth.
  struct walker {
    std::string pid;
    double vx, vy;
  };
  std::vector<walker> people;
  for (int i = 0; i < sc.people; ++i) {
    const double a = 2.0 * 3.14159265358979 * i / std::max(1, sc.people);
    people.push_back({"p" + std::to_string(i), 1.4 * std::cos(a), 1.4 * std::sin(a)});
    rc::room_join(app, kRoom, people.back().pid);
  }
  counting_transport tp;
  rc::room_pose_relay::config pc; // as arisrv's at this rate, with the conference AOI's radii
  const double dt = h.clock().fixed_dt();
  pc.heartbeat_ticks = static_cast<std::uint64_t>(std::llround(1.0 / dt));
  pc.push_interval_ticks = static_cast<std::uint64_t>(std::llround(0.2 / dt));
  pc.keyframe_ticks = 2 * pc.heartbeat_ticks;
  pc.entity_interval_ticks =
      static_cast<std::uint64_t>(std::max(1LL, std::llround(1.0 / (30.0 * dt))));
  pc.entity_near_m = 30.0;
  pc.entity_far_m = 40.0;
  rc::room_pose_relay poses(pc);
  poses.add_transport(&tp);
  rc::room_entity_relay entity_relay;

  using clk = std::chrono::steady_clock;
  const auto ms = [](clk::time_point a, clk::time_point b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
  };
  const int warm = static_cast<int>(std::llround(warmup_s * 60.0));
  const int measured = static_cast<int>(std::llround(seconds * 60.0));
  std::vector<double> total, tdoc, tpump, troom;
  total.reserve(measured);
  std::vector<ari::entity_info> start;
  ari::WorldVehicles::navigator_timing nav0;
  double cpu0 = 0.0;
  clk::time_point wall0;
  std::uint64_t snaps0 = 0, bytes0 = 0, entries0 = 0;
  std::uint64_t step = 0;
  for (int i = 0; i < warm + measured; ++i, ++step) {
    if (i == warm) {
      start = vehicles->entities();
      nav0 = vehicles->navigator_time();
      cpu0 = cpu_seconds();
      wall0 = clk::now();
      snaps0 = tp.snapshots;
      bytes0 = tp.bytes;
      entries0 = tp.entries;
      tp.largest = 0;
    }
    // The people's intents, written to the tree as their clients write them (outside the timer):
    // each turns back every 20 s.
    const double sign = (static_cast<std::uint64_t>(i) / (20 * 60)) % 2 == 0 ? 1.0 : -1.0;
    for (const walker &p : people) {
      ari::avatar_intent in;
      in.move = {sign * p.vx, sign * p.vy, 0.0};
      in.yaw = std::atan2(sign * p.vy, sign * p.vx);
      ari::write_intent(app, kRoom, p.pid, in);
    }
    for (const walker &p : people)
      poses.set_rtt(p.pid, 20.0); // every room step: 60 snapshots a second each
    const auto t0 = clk::now();
    doc.step(h.tick(), h.clock().t());
    const auto t1 = clk::now();
    ari::server_pump(h, app, kRoom, 1.0 / 60.0, step % 60 == 0, 5.0);
    const auto t2 = clk::now();
    const std::vector<ari::pose_subject> &ents = entity_relay.step(app, kRoom, vehicles);
    ari::publish_world_on(app, kRoom, *world);
    poses.step(h, step, nullptr, &ents);
    const auto t3 = clk::now();
    if (i >= warm) {
      total.push_back(ms(t0, t3));
      tdoc.push_back(ms(t0, t1));
      tpump.push_back(ms(t1, t2));
      troom.push_back(ms(t2, t3));
    }
  }
  const double wall = std::chrono::duration<double>(clk::now() - wall0).count();
  r.cores = wall > 0.0 ? (cpu_seconds() - cpu0) / wall : 0.0;
  r.steps = total.size();
  r.mean = mean_of(total);
  r.p50 = percentile(total, 0.50);
  r.p95 = percentile(total, 0.95);
  r.p99 = percentile(total, 0.99);
  r.max = percentile(total, 1.0);
  r.doc = mean_of(tdoc);
  r.pump = mean_of(tpump);
  r.room = mean_of(troom);
  const ari::WorldVehicles::navigator_timing nav = vehicles->navigator_time();
  r.nav_ticks = nav.ticks - nav0.ticks;
  r.nav_mean_ms = r.nav_ticks ? 1000.0 * (nav.seconds - nav0.seconds) / r.nav_ticks : 0.0;
  r.nav_max_ms = 1000.0 * nav.longest_s;
  const std::uint64_t snaps = tp.snapshots - snaps0;
  r.snap_bytes = snaps ? static_cast<double>(tp.bytes - bytes0) / snaps : 0.0;
  r.snap_largest = tp.largest;
  r.entries_per_snapshot = snaps ? static_cast<double>(tp.entries - entries0) / snaps : 0.0;
  r.kbps_viewer = sc.people > 0 && seconds > 0.0
                      ? 8.0 * static_cast<double>(tp.bytes - bytes0) / 1000.0 / seconds / sc.people
                      : 0.0;
  const std::vector<ari::entity_info> end = vehicles->entities();
  for (std::size_t i = 0; i < end.size() && i < start.size(); ++i)
    r.moved += std::hypot(end[i].x - start[i].x, end[i].y - start[i].y) >= 5.0 ? 1 : 0;
  r.roster = rc::room_roster(app, kRoom).size();
  r.participants = h.participants().size();
  const rc::room_pose_relay::stats st = poses.take_stats();
  r.st_snapshots = st.snapshots;
  r.st_unsent = st.unsent;
  r.ok = true;
  return r;
}

std::vector<std::string> split(const std::string &s) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == ',') {
      if (!cur.empty())
        out.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  if (!cur.empty())
    out.push_back(cur);
  return out;
}

std::vector<int> ints(const std::string &s) {
  std::vector<int> out;
  for (const std::string &x : split(s))
    out.push_back(std::atoi(x.c_str()));
  return out;
}

void print(const scenario &sc, const result &r) {
  std::printf("%-10s %5d veh %3d ppl %3.0f Hz | step %6.2f ms mean, p50 %6.2f p95 %6.2f p99 %6.2f "
              "max %7.2f (%3.0f%% of 16.67) | doc %5.2f pump %6.2f room %5.2f | nav %4llu x %5.2f "
              "ms (max %6.2f) | %4.2f cores | pose %6.0f B/snap (max %6zu) %7.1f kb/s/viewer | "
              "moved %d\n",
              sc.kind.c_str(), sc.vehicles, sc.people, sc.hz, r.mean, r.p50, r.p95, r.p99, r.max,
              100.0 * r.mean / 16.667, r.doc, r.pump, r.room,
              static_cast<unsigned long long>(r.nav_ticks), r.nav_mean_ms, r.nav_max_ms, r.cores,
              r.snap_bytes, r.snap_largest, r.kbps_viewer, r.moved);
  std::fflush(stdout);
}

void write_json(std::FILE *f, const scenario &sc, const result &r) {
  std::fprintf(f,
               "{\"kind\":\"%s\",\"vehicles\":%d,\"people\":%d,\"hz\":%.0f,\"steps\":%zu,"
               "\"mean_ms\":%.4f,\"p50_ms\":%.4f,\"p95_ms\":%.4f,\"p99_ms\":%.4f,\"max_ms\":%.4f,"
               "\"doc_ms\":%.4f,\"pump_ms\":%.4f,\"room_ms\":%.4f,\"nav_ticks\":%llu,"
               "\"nav_mean_ms\":%.4f,\"nav_max_ms\":%.4f,\"cores\":%.3f,\"snap_bytes\":%.1f,"
               "\"snap_largest\":%zu,\"entries_per_snapshot\":%.2f,\"kbps_viewer\":%.2f,"
               "\"moved\":%d,\"threads\":%u}\n",
               sc.kind.c_str(), sc.vehicles, sc.people, sc.hz, r.steps, r.mean, r.p50, r.p95, r.p99,
               r.max, r.doc, r.pump, r.room, static_cast<unsigned long long>(r.nav_ticks),
               r.nav_mean_ms, r.nav_max_ms, r.cores, r.snap_bytes, r.snap_largest,
               r.entries_per_snapshot, r.kbps_viewer, r.moved, std::thread::hardware_concurrency());
  std::fflush(f);
}

} // namespace

int main(int argc, char **argv) {
  if (!ari::AppRuntime::have_yaml()) {
    std::printf("relay_world_bench: built without yaml-cpp; skipped\n");
    return 77;
  }
  bool smoke = false;
  std::string kinds = "kinematic,dynamic,dynamic4w,jolt", counts, people = "0,16,64",
              rates = "120,60", json;
  double seconds = 20.0, warmup = 3.0;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
    if (a == "--smoke")
      smoke = true;
    else if (a == "--kinds")
      kinds = next();
    else if (a == "--counts")
      counts = next();
    else if (a == "--people")
      people = next();
    else if (a == "--hz")
      rates = next();
    else if (a == "--seconds")
      seconds = std::atof(next().c_str());
    else if (a == "--warmup")
      warmup = std::atof(next().c_str());
    else if (a == "--json")
      json = next();
    else {
      std::fprintf(stderr, "relay_world_bench: unknown argument %s\n", a.c_str());
      return 2;
    }
  }
  const fs::path dir =
      fs::temp_directory_path() /
      ("relay_world_bench-" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  const bool jolt = cvc::physics::backend_available(cvc::physics::backend::jolt);
#ifndef NDEBUG
  std::printf("relay_world_bench: a build without NDEBUG: the numbers are not a Release's\n");
#endif
  std::printf("relay_world_bench: %u hardware threads, Jolt %s\n",
              std::thread::hardware_concurrency(), jolt ? "on" : "off");
  if (smoke) {
    const scenario sc{"kinematic", 20, 2, 120.0};
    const result r = run(sc, 0.5, 1.0, dir);
    std::error_code ec;
    fs::remove_all(dir, ec);
    if (!r.ok) {
      std::printf("FAIL relay_world_bench --smoke: %s\n", r.why.c_str());
      return 1;
    }
    print(sc, r);
    // Nonsense would be: no steps timed, no snapshots, a vehicle-less stream, no navigator tick.
    // A build without the transports' protobuf (CVC_ENABLE_WS and CVC_ENABLE_GRPC off, as CI's
    // packages) encodes no snapshot (room_lane.h), so its bytes are 0 and only its entries count.
    const bool wire = !rc::encode_lane_pose_snapshot(cvc::pose_snapshot{}).empty();
    if (!wire)
      std::printf("relay_world_bench: no pose wire in this build: snapshot bytes not counted\n");
    if (r.steps != 60 || (wire && r.snap_bytes <= 0.0) || r.entries_per_snapshot < 1.0 ||
        r.nav_ticks == 0 || !(r.mean > 0.0)) {
      std::printf("FAIL relay_world_bench --smoke: implausible numbers (steps %zu, nav ticks %llu, "
                  "%zu in the roster, %zu participants, %llu snapshots sent, %llu unsent, %.2f "
                  "entries a snapshot)\n",
                  r.steps, static_cast<unsigned long long>(r.nav_ticks), r.roster, r.participants,
                  static_cast<unsigned long long>(r.st_snapshots),
                  static_cast<unsigned long long>(r.st_unsent), r.entries_per_snapshot);
      return 1;
    }
    std::printf("ok relay_world_bench --smoke\n");
    return 0;
  }
  std::FILE *jf = json.empty() ? nullptr : std::fopen(json.c_str(), "a");
  const std::map<std::string, std::string> default_counts = {{"kinematic", "50,200,500,1000"},
                                                             {"dynamic", "50,200,500"},
                                                             {"dynamic4w", "50,200,500"},
                                                             {"jolt", "50,120,240"}};
  int failures = 0;
  for (const std::string &kind : split(kinds)) {
    if (kind == "jolt" && !jolt) {
      std::printf("%-10s skipped: no Jolt in this build\n", kind.c_str());
      continue;
    }
    const auto dc = default_counts.find(kind);
    const std::string cs = !counts.empty()              ? counts
                           : dc != default_counts.end() ? dc->second
                                                        : "50";
    for (const int hzi : ints(rates))
      for (const int ppl : ints(people)) {
        bool over = false; // a series stops once its mean passes twice the room step
        for (const int n : ints(cs)) {
          if (over) {
            std::printf("%-10s %5d veh %3d ppl %3d Hz | skipped: the last count was over twice the "
                        "room step\n",
                        kind.c_str(), n, ppl, hzi);
            continue;
          }
          const scenario sc{kind, n, ppl, static_cast<double>(hzi)};
          const result r = run(sc, warmup, seconds, dir);
          if (!r.ok) {
            std::printf("%-10s %5d veh: FAILED: %s\n", kind.c_str(), n, r.why.c_str());
            ++failures;
            continue;
          }
          print(sc, r);
          if (jf)
            write_json(jf, sc, r);
          over = r.mean > 2.0 * 16.667;
        }
      }
  }
  if (jf)
    std::fclose(jf);
  std::error_code ec;
  fs::remove_all(dir, ec);
  return failures ? 1 : 0;
}
