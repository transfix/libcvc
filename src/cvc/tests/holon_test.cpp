/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Tests for cvc::ariadne::holon (H1 slice 3): the server-authoritative,
// client-replicable clock + avatar-pose bundle. The properties worth pinning:
// each holon owns its OWN clock (two never share the app clock); a server holon
// and a client holon stepped in-process reproduce slice 2's prediction /
// reconciliation through the holon API (perfect prediction converges bit-for-bit;
// a server override snaps the client); a client never drives a peer; and a peer is
// interpolated through the holon's frame alpha, never overshooting.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cvc/ariadne/avatar_sim.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/humanoid_pose.h>
#include <cvc/ariadne/humanoid_skin.h>
#include <cvc/ariadne/section.h> // section_stamp: the rules tests
#include <cvc/ariadne/vehicle_dynamics.h>
#include <cvc/ariadne/vehicle_kinematics.h>
#include <cvc/ariadne/world_rules.h>    // world_rules: the rules tests
#include <cvc/ariadne/world_vehicles.h> // vehicle_desc_of: a boat's numbers
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>     // a mesh wall
#include <cvc/geometry/height_field.h> // a sloped terrain for the G1
#include <cvc/physics/backend.h>
#include <cvc/physics/body.h>
#include <cvc/physics/g1_walker.h>
#include <cvc/physics/types.h>
#include <cvc/physics/walk_policy.h> // g1_body_poses: a skin's bodies
#include <cvc/physics/world.h>
#include <cvc/volume/volume.h> // a lake for the boat
#include <deque>
#include <gtest/gtest.h>
#include <limits>
#include <map>
#include <optional>
#include <type_traits>
#include <vector>

using cvc::ariadne::avatar_intent;
using cvc::ariadne::avatar_sim;
using cvc::ariadne::holon;
using cvc::ariadne::holon_config;
using cvc::ariadne::holon_role;
using cvc::physics::body_state;
using cvc::physics::vec3;

namespace {
std::uint64_t bits(double d) {
  std::uint64_t u = 0;
  std::memcpy(&u, &d, sizeof(u));
  return u;
}
void expect_pos_bit_eq(const vec3 &a, const vec3 &b) {
  EXPECT_EQ(bits(a.x), bits(b.x));
  EXPECT_EQ(bits(a.y), bits(b.y));
  EXPECT_EQ(bits(a.z), bits(b.z));
}
} // namespace

// ── each holon owns its own clock ───────────────────────────────────────────

TEST(HolonTest, OwnsItsOwnClockNotTheAppClock) {
  holon a(holon_role::server);
  holon b(holon_role::server);
  EXPECT_NE(&a.clock(), &b.clock()) << "each holon must own a distinct world_clock";
  const double dt = a.clock().fixed_dt();
  a.advance(dt); // advance a by one quantum
  EXPECT_EQ(a.tick(), 1u);
  EXPECT_EQ(b.tick(), 0u) << "advancing one holon must not tick another";
}

// ── server + client: perfect prediction converges bit-for-bit ───────────────

TEST(HolonTest, ServerClientPerfectPredictionConverges) {
  holon server(holon_role::server);
  holon client(holon_role::client);
  server.add_participant("A");                 // authoritative on the server
  client.add_participant("A", /*local=*/true); // the client controls A, predicted
  const double dt = server.clock().fixed_dt();
  const avatar_intent mv{vec3{2.0, 0.0, 0.0}};

  for (int frame = 1; frame <= 10; ++frame) {
    server.set_intent("A", mv);
    client.set_intent("A", mv); // the client predicts the same input it sends
    server.advance(dt);
    client.advance(dt);
    // Replicate the authoritative state to the client and reconcile.
    client.apply_authoritative("A", server.state("A"), server.tick());
    // A matching prediction holds (no snap) and is bit-identical to authoritative.
    expect_pos_bit_eq(client.state("A").position, server.state("A").position);
  }
  EXPECT_GT(server.state("A").position.x, 0.0); // actually moved
}

// ── server override snaps the client onto the authoritative trajectory ──────

TEST(HolonTest, ServerOverrideReconcilesOnClient) {
  holon server(holon_role::server);
  holon client(holon_role::client);
  server.add_participant("A");
  client.add_participant("A", /*local=*/true);
  const double dt = server.clock().fixed_dt();
  const avatar_intent mv_client{vec3{2.0, 0.0, 0.0}}; // client thinks A moves +x
  const avatar_intent mv_server{vec3{0.0, 2.0, 0.0}}; // server says A moves +y

  for (int frame = 1; frame <= 10; ++frame) {
    client.set_intent("A", mv_client);
    server.set_intent("A", mv_server);
    client.advance(dt);
    server.advance(dt);
  }
  // The client predicted +x; the authoritative state is +y. Reconcile snaps it.
  client.apply_authoritative("A", server.state("A"), server.tick());
  expect_pos_bit_eq(client.state("A").position, server.state("A").position);
  EXPECT_GT(client.state("A").position.y, 0.1) << "client adopted the server's +y motion";
  EXPECT_NEAR(client.state("A").position.x, 0.0, 1e-12)
      << "the client's wrong +x was corrected away";
}

// A server correction for a PAST tick snaps the client and replays the inputs it
// issued after that tick (slice 2's replay, driven through the holon). This also
// validates on_step's tick numbering: an off-by-one would replay the wrong suffix
// and the result would not match the reference.
TEST(HolonTest, ClientReplaysInFlightInputsOnServerCorrection) {
  holon client(holon_role::client);
  client.add_participant("A", /*local=*/true);
  const double dt = client.clock().fixed_dt();
  const avatar_intent mv{vec3{1.0, 0.0, 0.0}}; // client predicts A moving +x
  for (int frame = 1; frame <= 5; ++frame) {   // predicts ticks 1..5
    client.set_intent("A", mv);
    client.advance(dt);
  }
  // Authoritative state for tick 3 diverges (the server teleported A to +y). The
  // client snaps to it and replays its in-flight inputs for ticks 4 and 5.
  body_state auth3;
  auth3.position = vec3{0.0, 100.0, 0.0};
  auth3.linear_velocity = mv.move;
  client.apply_authoritative("A", auth3, /*server_tick=*/3);

  avatar_sim ref(auth3); // auth@3 + replay of the two post-tick-3 inputs
  ref.step(mv, dt);
  ref.step(mv, dt);
  expect_pos_bit_eq(client.state("A").position, ref.state().position);
  EXPECT_GT(client.state("A").position.y, 99.0) << "adopted the server's +y teleport";
  EXPECT_GT(client.state("A").position.x, 0.0) << "replayed the in-flight +x inputs on top";
}

// ── a peer is sample-driven, not intent-driven ──────────────────────────────

TEST(HolonTest, PeerIsSampleDrivenNotIntentDriven) {
  holon client(holon_role::client);
  client.add_participant("peer", /*local=*/false);
  // set_intent on a non-local avatar is ignored (a client cannot drive a peer);
  // a peer only moves via authoritative samples, so with none it stays at origin.
  client.set_intent("peer", avatar_intent{vec3{9.0, 9.0, 9.0}});
  const double dt = client.clock().fixed_dt();
  for (int i = 0; i < 5; ++i)
    client.advance(dt);
  EXPECT_DOUBLE_EQ(client.state("peer").position.x, 0.0);
}

// A stale / duplicate / reordered peer sample (server_tick at or below the newest
// applied) is ignored -- the path must not rewind.
TEST(HolonTest, PeerIgnoresStaleOrDuplicateSample) {
  holon client(holon_role::client);
  client.add_participant("B", /*local=*/false);
  const double dt = client.clock().fixed_dt();
  body_state s4, s5;
  s4.position = vec3{4.0, 0.0, 0.0};
  s5.position = vec3{5.0, 0.0, 0.0};
  client.apply_authoritative("B", s4, 4);
  client.apply_authoritative("B", s5, 10);
  // A reordered older sample (tick 4 again, different value) must be dropped.
  body_state stale;
  stale.position = vec3{-100.0, 0.0, 0.0};
  client.apply_authoritative("B", stale, 4);
  client.apply_authoritative("B", stale, 10);
  double last = 4.0;
  for (int i = 0; i < 30; ++i) {
    client.advance(dt);
    const double x = client.display_pose("B").position.x;
    EXPECT_GE(x, last - 1e-12) << "frame " << i << ": a stale sample must not rewind the path";
    EXPECT_LE(x, 5.0 + 1e-12);
    last = x;
  }
  EXPECT_NEAR(last, 5.0, 1e-9) << "it walked to the newest sample and holds there";
}

namespace {
// A peer's samples as a relay sends them: the true path at every `every` ticks, each with its
// velocity, arriving `latency` ticks later plus `jitter` ticks drawn uniformly (a seeded LCG, so
// the run is the same every time), one in `drop` lost (0: none). The client runs frames of
// `frame_ticks` of wall time, applies the samples that have arrived, and records the peer.
struct peer_run {
  std::vector<double> t;     // the wall tick of each frame
  std::vector<vec3> shown;   // where the peer was shown
  std::vector<double> delay; // the server tick shown, behind the newest truth
};
template <class Path>
peer_run run_peer(holon &client, Path path, int every, double latency, double jitter, int drop,
                  double frame_ticks, int frames, std::uint32_t seed = 12345u) {
  struct pending {
    double arrive;
    std::uint64_t tick;
  };
  std::vector<pending> inflight;
  std::uint32_t lcg = seed;
  const auto rnd = [&lcg] {
    lcg = lcg * 1664525u + 1013904223u;
    return static_cast<double>(lcg >> 8) / static_cast<double>(1u << 24);
  };
  const double dt = client.clock().fixed_dt();
  peer_run out;
  double wall = 0.0;
  std::uint64_t next_sample = 100;
  const double t0 = 100.0; // the server's tick when the wall clock reads 0
  for (int f = 0; f < frames; ++f) {
    wall += frame_ticks;
    // The server's samples made by now, in flight; those that have arrived are applied in the
    // order they arrive (a late one after a newer is stale, and dropped by the holon).
    while (static_cast<double>(next_sample) <= t0 + wall) {
      const bool lost = drop > 0 && static_cast<int>(rnd() * drop) == 0;
      if (!lost)
        inflight.push_back(
            pending{static_cast<double>(next_sample) - t0 + latency + jitter * rnd(), next_sample});
      next_sample += static_cast<std::uint64_t>(every);
    }
    std::sort(inflight.begin(), inflight.end(),
              [](const pending &a, const pending &b) { return a.arrive < b.arrive; });
    while (!inflight.empty() && inflight.front().arrive <= wall) {
      const std::uint64_t tick = inflight.front().tick;
      inflight.erase(inflight.begin());
      client.apply_authoritative("B", path(static_cast<double>(tick) * dt), tick);
    }
    client.advance(frame_ticks * dt);
    out.t.push_back(wall);
    out.shown.push_back(client.display_pose("B").position);
  }
  return out;
}

// Walking a 4 m circle at 3 m/s, starting at rest and accelerating at 6 m/s^2.
body_state circle(double t) {
  constexpr double r = 4.0, top = 3.0, accel = 6.0;
  const double t_up = top / accel;
  const double arc = t < t_up ? 0.5 * accel * t * t : 0.5 * accel * t_up * t_up + top * (t - t_up);
  const double speed = t < t_up ? accel * t : top;
  const double a = arc / r;
  body_state s;
  s.position = vec3{r * std::cos(a), r * std::sin(a), 0.0};
  s.linear_velocity = vec3{-speed * std::sin(a), speed * std::cos(a), 0.0};
  s.rotation = cvc::physics::quat{std::cos(0.5 * (a + 1.5707963)), 0.0, 0.0,
                                  std::sin(0.5 * (a + 1.5707963))};
  return s;
}
} // namespace

// On time, every 6 ticks, at 60 fps: the peer is shown a fixed delay behind, exactly on its path,
// and it moves the same distance every frame. The delay is one interval and a tick (7) from the
// frame that took the sample in, which here is that frame's start, 2 ticks after the sample was
// made: 5 behind the server.
TEST(HolonTest, APeerOnTimeIsShownAFixedDelayBehindOnItsPath) {
  holon client(holon_role::client);
  client.add_participant("B", /*local=*/false);
  const auto line = [](double t) {
    body_state s;
    s.position = vec3{3.0 * t, 0.0, 0.0};
    s.linear_velocity = vec3{3.0, 0.0, 0.0};
    return s;
  };
  const peer_run r = run_peer(client, line, 6, 0.0, 0.0, 0, 2.0, 240);
  const double dt = client.clock().fixed_dt();
  for (std::size_t f = 60; f < r.shown.size(); ++f) {
    const double shown_tick = r.shown[f].x / (3.0 * dt);
    EXPECT_NEAR(100.0 + r.t[f] - shown_tick, 5.0, 1e-6) << "frame " << f;
    EXPECT_NEAR(r.shown[f].x - r.shown[f - 1].x, 3.0 * 2.0 * dt, 1e-9) << "frame " << f;
  }
}

// The live case the old walk stuttered in: samples every 6 ticks (the relay's ~20 Hz room step)
// arriving up to 40 ms late at random, one in twenty lost, a peer walking a circle, at 60 fps. The
// peer never stalls or lurches: every frame it moves close to its true speed, stays on its circle,
// and its shown acceleration is that of the walk, not of a stop and go.
TEST(HolonTest, APeerMovesSmoothlyThroughJitterAndLoss) {
  holon client(holon_role::client);
  client.add_participant("B", /*local=*/false);
  const double dt = client.clock().fixed_dt();
  const double frame_ticks = 2.0; // 60 fps
  const peer_run r =
      run_peer(client, circle, 6, 4.0, 0.040 / dt, 20, frame_ticks, 60 * 12, /*seed=*/777u);
  const double frame_s = frame_ticks * dt;
  int stalls = 0, off_speed = 0, n = 0;
  double max_radius_err = 0.0, accel2 = 0.0;
  for (std::size_t f = 120; f + 1 < r.shown.size(); ++f) { // after 2 s (at speed by then)
    const double d =
        std::sqrt(cvc::physics::dot(r.shown[f] - r.shown[f - 1], r.shown[f] - r.shown[f - 1]));
    const double speed = d / frame_s;
    if (speed < 0.3)
      ++stalls;
    if (speed < 0.75 * 3.0 || speed > 1.25 * 3.0)
      ++off_speed;
    const double radius = std::sqrt(r.shown[f].x * r.shown[f].x + r.shown[f].y * r.shown[f].y);
    max_radius_err = std::max(max_radius_err, std::fabs(radius - 4.0));
    const vec3 acc =
        (r.shown[f + 1] - r.shown[f] * 2.0 + r.shown[f - 1]) * (1.0 / (frame_s * frame_s));
    accel2 += cvc::physics::dot(acc, acc);
    ++n;
  }
  const double accel_rms = std::sqrt(accel2 / n);
  std::printf("jittered peer: %d stalls, %d of %d frames off speed, radius error %.3f m, "
              "acceleration rms %.2f m/s^2 (the walk's own: 2.25)\n",
              stalls, off_speed, n, max_radius_err, accel_rms);
  EXPECT_EQ(stalls, 0);
  EXPECT_LE(off_speed, n / 100) << "within 25% of its speed on 99% of frames";
  EXPECT_LT(max_radius_err, 0.05);
  EXPECT_LT(accel_rms, 6.0);
}

// A G1's joint blocks come about 30 times a second (every 4 ticks), arriving unevenly. Drawn as
// they come (humanoid_pose, the newest), its limbs hold for a frame or two and then jump; played
// out (shown_humanoid_pose) they move every frame. A peer's and the local avatar's own G1, walking
// a line with its joints swinging at 1.5 Hz, root samples every 2 ticks and blocks every 4, up to
// 40 ms late at random, one snapshot in twenty lost, at 60 fps: every frame's joints move close to
// the swing's own rate, and they are the true joints at a tick a little behind where the peer's
// root is shown (its blocks come half as often as its samples, so they are played out later).
TEST(HolonTest, AHumanoidsLimbsMoveEveryFrameBetweenItsJointBlocks) {
  holon client(holon_role::client);
  client.add_participant("me", /*local=*/true);
  client.add_participant("B", /*local=*/false);
  const double dt = client.clock().fixed_dt();
  constexpr double kSwingHz = 1.5, kAmp = 0.5;
  const auto truth_joint = [&](double tick, int k) {
    return kAmp * std::sin(2.0 * 3.14159265358979 * kSwingHz * tick * dt + 0.1 * k);
  };
  const auto block_at = [&](std::uint64_t tick) {
    cvc::ariadne::humanoid_pose b;
    b.tick = tick;
    b.pelvis = vec3{0.0, 0.0, 0.75 + 0.02 * truth_joint(static_cast<double>(tick), 0)};
    b.joints.resize(29);
    for (int k = 0; k < 29; ++k)
      b.joints[static_cast<std::size_t>(k)] = truth_joint(static_cast<double>(tick), k);
    return b;
  };
  const auto line = [&](std::uint64_t tick) {
    body_state s;
    s.position = vec3{0.6 * static_cast<double>(tick) * dt, 0.0, 0.0};
    s.linear_velocity = vec3{0.6, 0.0, 0.0};
    return s;
  };
  struct pending {
    double arrive;
    std::uint64_t tick;
  };
  std::vector<pending> inflight;
  std::uint32_t lcg = 4242u;
  const auto rnd = [&lcg] {
    lcg = lcg * 1664525u + 1013904223u;
    return static_cast<double>(lcg >> 8) / static_cast<double>(1u << 24);
  };
  const double frame_ticks = 2.0, latency = 4.0, jitter = 0.040 / dt;
  const double t0 = 100.0;
  std::uint64_t next = 100;
  double wall = 0.0;
  const double frame_s = frame_ticks * dt;
  // The swing's largest move in a frame, and what each way of drawing it moved.
  const double most = kAmp * 2.0 * 3.14159265358979 * kSwingHz * frame_s;
  struct seen {
    double last_shown = 0.0, last_newest = 0.0;
    bool have = false;
    int held_shown = 0, held_newest = 0, frames = 0;
    double biggest_shown = 0.0, biggest_newest = 0.0;
  };
  std::map<std::string, seen> by;
  double worst_off = 0.0;
  for (int f = 0; f < 60 * 8; ++f) {
    wall += frame_ticks;
    while (static_cast<double>(next) <= t0 + wall) {
      if (static_cast<int>(rnd() * 20) != 0)
        inflight.push_back(
            pending{static_cast<double>(next) - t0 + latency + jitter * rnd(), next});
      next += 2;
    }
    std::sort(inflight.begin(), inflight.end(),
              [](const pending &a, const pending &b) { return a.arrive < b.arrive; });
    while (!inflight.empty() && inflight.front().arrive <= wall) {
      const std::uint64_t tick = inflight.front().tick;
      inflight.erase(inflight.begin());
      client.apply_authoritative("B", line(tick), tick);
      if (tick % 4 == 0) { // the blocks ride every other snapshot
        client.apply_humanoid_pose("B", block_at(tick));
        client.apply_humanoid_pose("me", block_at(tick));
      }
    }
    client.advance(frame_ticks * dt);
    for (const char *pid : {"B", "me"}) {
      cvc::ariadne::humanoid_pose shown, newest;
      if (!client.shown_humanoid_pose(pid, shown) || !client.humanoid_pose(pid, newest))
        continue;
      ASSERT_EQ(shown.joints.size(), 29u);
      EXPECT_EQ(shown.tick, newest.tick) << "the tick says how fresh: the newest block's";
      seen &s = by[pid];
      if (s.have && f >= 120) { // after 2 s
        const double ds = std::fabs(shown.joints[3] - s.last_shown);
        const double dn = std::fabs(newest.joints[3] - s.last_newest);
        s.held_shown += ds < 0.1 * most ? 1 : 0;
        s.held_newest += dn < 0.1 * most ? 1 : 0;
        s.biggest_shown = std::max(s.biggest_shown, ds);
        s.biggest_newest = std::max(s.biggest_newest, dn);
        ++s.frames;
        if (std::string(pid) == "B") {
          // On the swing, at a tick no more than a block's interval (and a tick) behind the root.
          double root = 0.0;
          ASSERT_TRUE(client.shown_tick("B", root));
          double off = 1e9;
          for (double back = 0.0; back <= 10.0; back += 0.05)
            off = std::min(off, std::fabs(shown.joints[3] - truth_joint(root - back, 3)));
          worst_off = std::max(worst_off, off);
        }
      }
      s.last_shown = shown.joints[3];
      s.last_newest = newest.joints[3];
      s.have = true;
    }
  }
  for (const auto &[pid, s] : by) {
    std::printf("%s's joints over %d frames: played out, %d held and the biggest move %.4f rad; "
                "drawn as they came, %d held and %.4f (the swing's most in a frame: %.4f)\n",
                pid.c_str(), s.frames, s.held_shown, s.biggest_shown, s.held_newest,
                s.biggest_newest, most);
    ASSERT_GT(s.frames, 300) << pid;
    // The swing is slow only near its turns (|cos| < 0.1 of a frame's most: about 6% of frames).
    EXPECT_LE(s.held_shown, s.frames / 8) << pid << ": its limbs move every frame";
    EXPECT_GE(s.held_newest, s.frames / 3) << pid << ": drawn as they came, they step";
    EXPECT_LE(s.biggest_shown, 1.8 * most) << pid << ": no jump";
  }
  EXPECT_LT(worst_off, 0.01) << "B's joints are its true ones at a tick its root was at";
}

// A teleport (a respawn, an override) is no walk: the peer is shown there, not slid across.
TEST(HolonTest, APeerTeleportIsShownAtOnce) {
  holon client(holon_role::client);
  client.add_participant("B", /*local=*/false);
  const double dt = client.clock().fixed_dt();
  for (int k = 0; k < 10; ++k) {
    body_state s;
    s.position = vec3{0.01 * k, 0.0, 0.0};
    client.apply_authoritative("B", s, 10 + 6 * static_cast<std::uint64_t>(k));
    for (int f = 0; f < 6; ++f)
      client.advance(dt);
  }
  body_state away;
  away.position = vec3{50.0, 0.0, 0.0};
  client.apply_authoritative("B", away, 70);
  client.advance(dt);
  EXPECT_NEAR(client.display_pose("B").position.x, 50.0, 1e-9);
}

// ── a client replica counts the server's ticks ──────────────────────────────

TEST(HolonTest, ClientRealignsItsClockWhenSkewed) {
  holon_config cfg;
  cfg.max_skew_ticks = 60;
  holon client(holon_role::client, cfg);
  client.add_participant("A", /*local=*/true);
  client.add_participant("B", /*local=*/false);
  const double dt = client.clock().fixed_dt();
  for (int i = 0; i < 500; ++i) // the replica has run on its own for a while
    client.advance(dt);
  ASSERT_EQ(client.tick(), 500u);

  // Joining a server whose clock is elsewhere: the first sample aligns to its tick.
  body_state s;
  s.position = vec3{3.0, 0.0, 0.0};
  client.apply_authoritative("A", s, 12);
  EXPECT_EQ(client.tick(), 12u);
  EXPECT_DOUBLE_EQ(client.state("A").position.x, 3.0) << "the local avatar adopts the sample";

  // Within max_skew_ticks the clocks are left alone (they run at the same rate). B walks at
  // 1 m/s, a sample every 6 ticks.
  const auto b_at = [](std::uint64_t tick) {
    body_state b;
    b.position = vec3{(static_cast<double>(tick) - 12.0) / 120.0, 0.0, 0.0};
    b.linear_velocity = vec3{1.0, 0.0, 0.0};
    return b;
  };
  for (std::uint64_t t = 12; t <= 36; t += 6) {
    client.apply_authoritative("B", b_at(t), t);
    for (int i = 0; i < 6; ++i)
      client.advance(dt);
  }
  client.apply_authoritative("A", s, 40); // 2 ticks away: no re-alignment
  EXPECT_EQ(client.tick(), 42u);
  const double b_mid = client.display_pose("B").position.x;
  EXPECT_GT(b_mid, 0.05);
  EXPECT_LT(b_mid, 0.25);

  // Past it (a stalled frame loop), the clock re-aligns -- and the peer, played out on wall time,
  // is neither moved by the seek nor thrown off its walk after it.
  client.apply_authoritative("A", s, 400);
  EXPECT_EQ(client.tick(), 400u);
  EXPECT_NEAR(client.display_pose("B").position.x, b_mid, 1e-12);
  client.apply_authoritative("B", b_at(42), 42);
  client.advance(dt);
  EXPECT_NEAR(client.display_pose("B").position.x - b_mid, 1.0 / 120.0, 1e-6)
      << "a tick on at 1 m/s";
}

// ── a reconcile jump is reported once, for the renderer to ease out ─────────

TEST(HolonTest, TakeCorrectionReportsReconcileJumpsOnce) {
  holon client(holon_role::client);
  client.add_participant("A", /*local=*/true);
  client.add_participant("B", /*local=*/false);
  const double dt = client.clock().fixed_dt();
  for (int i = 0; i < 3; ++i) {
    client.set_intent("A", avatar_intent{vec3{1.0, 0.0, 0.0}});
    client.advance(dt);
  }
  const vec3 before = client.state("A").position;

  // The prediction holds: no correction.
  body_state held;
  held.position = vec3{2.0 * dt, 0.0, 0.0}; // what A predicted at tick 2
  held.linear_velocity = vec3{1.0, 0.0, 0.0};
  client.apply_authoritative("A", held, 2);
  const vec3 none = client.take_correction("A");
  EXPECT_DOUBLE_EQ(none.x, 0.0);
  EXPECT_DOUBLE_EQ(none.y, 0.0);

  // The server overrides: the jump is reported, exactly, once.
  body_state moved;
  moved.position = vec3{0.0, 5.0, 0.0};
  client.apply_authoritative("A", moved, 3);
  const vec3 after = client.state("A").position;
  const vec3 c = client.take_correction("A");
  EXPECT_DOUBLE_EQ(c.x, after.x - before.x);
  EXPECT_DOUBLE_EQ(c.y, after.y - before.y);
  EXPECT_DOUBLE_EQ(client.take_correction("A").y, 0.0) << "taken, so cleared";
  EXPECT_DOUBLE_EQ(client.take_correction("B").y, 0.0) << "a peer has no corrections";
  EXPECT_DOUBLE_EQ(client.take_correction("nobody").y, 0.0);
}

// ── stamped intents: the server applies each at the tick the client did ─────

TEST(HolonTest, ServerAppliesAStampedIntentAtItsTick) {
  holon server(holon_role::server);
  server.add_participant("A");
  const double dt = server.clock().fixed_dt();
  const auto frames = [&](int n) {
    for (int i = 0; i < n; ++i)
      server.advance(dt);
  };
  frames(10);
  ASSERT_EQ(server.tick(), 10u);

  // Stamped for tick 15: ticks 11-14 still stand, 15-20 walk at 2 m/s.
  server.queue_intent("A", avatar_intent{vec3{2.0, 0.0, 0.0}}, 15);
  server.queue_intent("A", avatar_intent{vec3{2.0, 0.0, 0.0}}, 15); // re-read: a no-op
  frames(10);
  ASSERT_EQ(server.tick(), 20u);
  avatar_sim ref;
  for (int i = 0; i < 6; ++i)
    ref.step(avatar_intent{vec3{2.0, 0.0, 0.0}}, dt);
  expect_pos_bit_eq(server.state("A").position, ref.state().position);

  // A late stamp (its tick already integrated) takes effect at the next tick.
  server.queue_intent("A", avatar_intent{vec3{0.0, 0.0, 0.0}}, 12);
  server.advance(dt);
  expect_pos_bit_eq(server.state("A").position, ref.state().position);

  // A stamp far beyond the allowed lead (a client whose clock is off) also applies at once.
  server.queue_intent("A", avatar_intent{vec3{0.0, 3.0, 0.0}}, 1'000'000);
  server.advance(dt);
  EXPECT_DOUBLE_EQ(server.state("A").position.y, 3.0 * dt);

  // set_intent (untimed) drops anything still queued.
  server.queue_intent("A", avatar_intent{vec3{9.0, 0.0, 0.0}}, server.tick() + 5);
  server.set_intent("A", avatar_intent{vec3{0.0, 0.0, 0.0}});
  const vec3 before = server.state("A").position;
  frames(10);
  expect_pos_bit_eq(server.state("A").position, before);
}

// A client that runs AHEAD of the server by the round trip has its stamped intents reach the
// server before their tick, so the server's poses agree with its prediction exactly: across a
// walk with several key changes, reconcile corrects nothing. The same exchange with no lead (the
// intents arrive late) needs corrections -- the latency the lead removes.
namespace {
// The walk below over a link of kDelay frames each way, the client leading by `lead`. With
// `stepped_lead` the host raises the lead mid-walk (frame 120, walking), as arigl does when the
// round trip grows; `slew` is holon_config::lead_slew.
double total_correction(std::uint64_t lead, std::uint64_t stepped_lead = 0, double slew = 0.05) {
  constexpr int kDelay = 6; // frames (= ticks) each way
  holon server(holon_role::server);
  holon_config cfg;
  cfg.lead_slew = slew;
  holon client(holon_role::client, cfg);
  server.add_participant("A");
  client.add_participant("A", /*local=*/true);
  client.set_lead_ticks(lead);
  const double dt = server.clock().fixed_dt();
  struct intent_msg {
    int at;
    avatar_intent in;
    std::uint64_t stamp;
  };
  struct sample_msg {
    int at;
    body_state s;
    std::uint64_t tick;
  };
  std::vector<intent_msg> up;
  std::vector<sample_msg> down;
  double corrected = 0.0;
  avatar_intent cur;
  for (int f = 0; f < 400; ++f) {
    if (f == 120 && stepped_lead != 0)
      client.set_lead_ticks(stepped_lead);
    // Keys: walk +x, strafe, stop, walk -y, stop.
    avatar_intent want = cur;
    if (f == 60)
      want.move = vec3{2.0, 0.0, 0.0};
    if (f == 110)
      want.move = vec3{0.0, 2.0, 0.0};
    if (f == 150)
      want.move = vec3{0.0, 0.0, 0.0};
    if (f == 200)
      want.move = vec3{0.0, -2.0, 0.0};
    if (f == 260)
      want.move = vec3{0.0, 0.0, 0.0};
    if (want.move.x != cur.move.x || want.move.y != cur.move.y) {
      cur = want;
      client.set_intent("A", cur);
      up.push_back({f + kDelay, cur, client.tick() + 1});
    }
    client.advance(dt);
    for (auto it = up.begin(); it != up.end();)
      if (it->at <= f) {
        server.queue_intent("A", it->in, it->stamp);
        it = up.erase(it);
      } else {
        ++it;
      }
    server.advance(dt);
    down.push_back({f + kDelay, server.state("A"), server.tick()});
    for (auto it = down.begin(); it != down.end();)
      if (it->at <= f) {
        client.apply_authoritative("A", it->s, it->tick);
        it = down.erase(it);
      } else {
        ++it;
      }
    const vec3 c = client.take_correction("A");
    if (f >= 60) // after the first sample aligned the clocks
      corrected += std::fabs(c.x) + std::fabs(c.y) + std::fabs(c.z);
  }
  return corrected;
}
} // namespace

TEST(HolonTest, ALeadingClientNeedsNoCorrections) {
  EXPECT_EQ(total_correction(/*lead=*/2 * 6 + 2), 0.0);
  EXPECT_GT(total_correction(/*lead=*/0), 0.1) << "without the lead the intents land late";
}

// The round trip grows mid-walk and the host raises the lead by more than the slack (arigl does
// this from the measured RTT). Slewing the clock into the new lead keeps every logged input, so
// the walk still needs no correction; seeking to it drops them, and the next sample snaps the
// avatar back -- the jump a client saw of its own avatar whenever its ping moved.
TEST(HolonTest, ALongerLeadIsSlewedIntoWithoutACorrection) {
  EXPECT_EQ(total_correction(/*lead=*/14, /*stepped_lead=*/24, /*slew=*/0.05), 0.0);
  EXPECT_GT(total_correction(/*lead=*/14, /*stepped_lead=*/24, /*slew=*/0.0), 0.01)
      << "seeking instead drops the inputs in flight";
}

// A drift past the slack but within max_skew_ticks slews the clock: it runs fast until it is
// within a tick of the target, then at its scale again -- no seek, no dropped inputs.
TEST(HolonTest, ClientSlewsTowardANewLead) {
  holon client(holon_role::client);
  client.add_participant("A", /*local=*/true);
  client.set_lead_ticks(14);
  body_state s;
  client.apply_authoritative("A", s, 100); // join: seeks to 114
  ASSERT_EQ(client.tick(), 114u);
  ASSERT_EQ(client.clock_realigns(), 1u);
  client.set_lead_ticks(24); // the round trip grew
  std::uint64_t server = 100;
  client.apply_authoritative("A", s, ++server); // target 125, 11 behind
  EXPECT_EQ(client.tick(), 114u) << "no seek";
  EXPECT_TRUE(client.clock_slewing());
  EXPECT_EQ(client.clock_slews(), 1u);
  const double dt = client.clock().fixed_dt();
  int frames = 0;
  while (client.clock_slewing() && frames < 2000) {
    client.advance(dt); // the server advances one tick a frame, the client a little more
    client.apply_authoritative("A", s, ++server);
    ++frames;
  }
  EXPECT_FALSE(client.clock_slewing()) << "converged after " << frames << " frames";
  const std::uint64_t target = server + 24;
  EXPECT_LE(client.tick() > target ? client.tick() - target : target - client.tick(), 1u);
  EXPECT_EQ(client.clock_realigns(), 1u) << "only the join seeked";
  EXPECT_DOUBLE_EQ(client.clock().scale(), 1.0) << "and the clock runs at its scale again";
}

// A client whose first sample finds its clock already in step (it started with the server, as a
// client of a fresh relay can) never seeks to join; a later drift past the slack still slews, as
// it does after a joining seek. Gated on a past seek instead, that first drift seeked and dropped
// the logged inputs: the relay loopback test StillOuterPeerReentryNoRealignNoFreeze saw a realign
// on a slow runner.
TEST(HolonTest, AClientInStepFromItsFirstSampleStillSlews) {
  holon client(holon_role::client);
  client.add_participant("A", /*local=*/true);
  client.set_lead_ticks(14);
  const double dt = client.clock().fixed_dt();
  for (int i = 0; i < 1000 && client.tick() < 114; ++i)
    client.advance(dt);
  ASSERT_EQ(client.tick(), 114u);
  body_state s;
  client.apply_authoritative("A", s, 100); // target 114: already there
  EXPECT_EQ(client.clock_realigns(), 0u) << "nothing to seek";
  client.set_lead_ticks(24);               // the round trip grew
  client.apply_authoritative("A", s, 101); // target 125, 11 behind
  EXPECT_EQ(client.clock_realigns(), 0u) << "a drift after the first sample slews, never seeks";
  EXPECT_TRUE(client.clock_slewing());
  EXPECT_EQ(client.clock_slews(), 1u);
}

// The client's own avatar is shown between its last two quanta by the frame's alpha, as a peer is:
// frames that fall between quanta still move it, instead of a stair-step of still frames and
// whole-quantum jumps (which the camera following it spread to the whole view).
TEST(HolonTest, TheLocalAvatarIsShownBetweenQuanta) {
  holon client(holon_role::client);
  client.add_participant("A", /*local=*/true);
  client.set_intent("A", avatar_intent{vec3{2.0, 0.0, 0.0}});
  const double dt = client.clock().fixed_dt();
  client.advance(1.5 * dt); // one quantum, alpha 0.5
  const double a = client.display_pose("A").position.x;
  client.advance(0.25 * dt); // no quantum, alpha 0.75
  const double b = client.display_pose("A").position.x;
  client.advance(0.5 * dt); // a quantum, alpha 0.25
  const double c = client.display_pose("A").position.x;
  EXPECT_NEAR(a, 0.5 * 2.0 * dt, 1e-9);
  EXPECT_NEAR(b, 0.75 * 2.0 * dt, 1e-9) << "a frame between quanta still moves it";
  EXPECT_NEAR(c, 1.25 * 2.0 * dt, 1e-9);
  EXPECT_NEAR(client.state("A").position.x, 2.0 * 2.0 * dt, 1e-9) << "the state is still exact";
}

TEST(HolonTest, ClientAlignsAheadOfTheServerByItsLead) {
  holon_config cfg;
  cfg.lead_slew = 0.0; // seek, to see the alignment at once (ClientSlewsTowardANewLead slews)
  holon client(holon_role::client, cfg);
  client.add_participant("A", /*local=*/true);
  client.set_lead_ticks(14);
  body_state s;
  client.apply_authoritative("A", s, 100);
  EXPECT_EQ(client.tick(), 114u);
  // Within the slack it is left alone; falling further behind its target re-aligns.
  client.apply_authoritative("A", s, 104); // target 118, 4 behind
  EXPECT_EQ(client.tick(), 114u);
  client.apply_authoritative("A", s, 120); // target 134, 20 behind
  EXPECT_EQ(client.tick(), 134u);
}

// Every clock seek drops the local avatar's unacknowledged inputs, so after the one at join a
// client should see none; clock_realigns counts them, so a host can tell when it does.
TEST(HolonTest, RealignCounterCountsSeeks) {
  holon_config cfg;
  cfg.lead_slew = 0.0; // every drift past the slack seeks
  holon client(holon_role::client, cfg);
  client.add_participant("A", /*local=*/true);
  client.add_participant("B", /*local=*/false);
  client.set_lead_ticks(14);
  EXPECT_EQ(client.clock_realigns(), 0u);
  body_state s;
  client.apply_authoritative("A", s, 100); // joining: the clock seeks to 114
  ASSERT_EQ(client.tick(), 114u);
  EXPECT_EQ(client.clock_realigns(), 1u) << "the alignment at join counts";
  const double dt = client.clock().fixed_dt();
  for (int i = 0; i < 30; ++i)
    client.advance(dt);
  ASSERT_EQ(client.tick(), 144u);

  // Target 112 + 14 = 126, 18 ticks behind the replica: within the slack, no seek.
  client.apply_authoritative("A", s, 112);
  EXPECT_EQ(client.tick(), 144u);
  EXPECT_EQ(client.clock_realigns(), 1u) << "an in-tolerance sample is not a re-alignment";

  // A sample from far ahead -- the replica's frame loop stalled -- seeks forward, and counts.
  client.apply_authoritative("B", s, 300); // target 314, 170 ahead of the replica
  EXPECT_EQ(client.tick(), 314u);
  EXPECT_EQ(client.clock_realigns(), 2u);
  client.apply_authoritative("B", s, 300); // already seen: not a sample, not a seek
  EXPECT_EQ(client.clock_realigns(), 2u);
}

// Only the newest tick applied, from any participant, is a clock reading: a still peer's pose in
// the room tree is stamped at its last heartbeat while the pose stream's samples are current, and
// taking it would seek the clock back and then forward again, dropping the local avatar's logged
// inputs twice. Far older is a restarted relay, whose ticks start again near zero: a reading.
TEST(HolonTest, AStaleSampleIsNoClockReading) {
  holon_config cfg;
  cfg.lead_slew = 0.0; // every drift past the slack seeks
  holon client(holon_role::client, cfg);
  client.add_participant("A", /*local=*/true);
  client.add_participant("B", /*local=*/false, body_state{}, /*pose_known=*/false);
  client.set_lead_ticks(14);
  body_state s;
  client.apply_authoritative("A", s, 5000); // joining: the clock seeks to 5014
  ASSERT_EQ(client.tick(), 5014u);
  ASSERT_EQ(client.clock_realigns(), 1u);

  // B's first sample, 600 ticks (5 s) older than A's: B's pose, not the clock's.
  body_state b;
  b.position = vec3{2.0, 0.0, 0.0};
  client.apply_authoritative("B", b, 4400);
  EXPECT_TRUE(client.pose_known("B")) << "the sample still places B";
  EXPECT_EQ(client.tick(), 5014u) << "no seek back to 4414";
  EXPECT_EQ(client.clock_realigns(), 1u);
  // B's next, current one is a reading as usual (in step: no seek).
  client.apply_authoritative("B", b, 5001);
  EXPECT_EQ(client.tick(), 5014u);
  EXPECT_EQ(client.clock_realigns(), 1u);

  // A restarted relay: a newcomer's sample far below everything seen (more than
  // stale_reading_ticks) is a reading, and the clock follows it.
  client.add_participant("C", /*local=*/false, body_state{}, /*pose_known=*/false);
  client.apply_authoritative("C", s, 20);
  EXPECT_EQ(client.tick(), 34u);
  EXPECT_EQ(client.clock_realigns(), 2u);
  // ...and from there the new relay's ticks are the newest.
  client.add_participant("D", /*local=*/false, body_state{}, /*pose_known=*/false);
  client.apply_authoritative("D", s, 25);
  EXPECT_EQ(client.tick(), 34u) << "in step with the new relay";
  EXPECT_EQ(client.clock_realigns(), 2u);
}

TEST(HolonTest, PeerSampleSpanIsCapped) {
  holon_config cfg;
  cfg.max_peer_span_ticks = 30;
  holon client(holon_role::client, cfg);
  client.add_participant("B", /*local=*/false);
  const double dt = client.clock().fixed_dt();
  body_state s0, s1;
  s1.position = vec3{1.0, 0.0, 0.0};
  client.apply_authoritative("B", s0, 10);
  client.apply_authoritative("B", s1, 250); // after a long still spell (a heartbeat gap)
  for (int i = 0; i < 31; ++i)
    client.advance(dt);
  EXPECT_GT(client.display_pose("B").position.x, 0.99) << "walked in over an interval, not 240";
}

// ── physics: rigid-body avatars in a Jolt world ─────────────────────────────

namespace {
holon_config physics_config() {
  holon_config cfg;
  cfg.physics = true;
  return cfg;
}
// A 20 m floor (a slab whose top is z = 0) and a 1 m cube at the origin, as the default room.
std::vector<cvc::ariadne::avatar_static> room_statics() {
  cvc::ariadne::avatar_static ground;
  ground.center = vec3{0.0, 0.0, -0.1};
  ground.half_extents = vec3{10.0, 10.0, 0.1};
  cvc::ariadne::avatar_static cube;
  cube.center = vec3{0.0, 0.0, 0.5};
  cube.half_extents = vec3{0.5, 0.5, 0.5};
  return {ground, cube};
}
body_state at(double x, double y, double z = 0.0) {
  body_state s;
  s.position = vec3{x, y, z};
  return s;
}
void run(holon &h, int frames) {
  for (int i = 0; i < frames; ++i)
    h.advance(h.clock().fixed_dt());
}
} // namespace

TEST(HolonPhysicsTest, AnAvatarStandsOnTheFloorAndFallsOntoIt) {
  holon server(holon_role::server, physics_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(room_statics(), 1);
  server.add_participant("A", false, at(4.0, 0.0, 1.0)); // a metre up
  run(server, 240);                                      // 2 s
  EXPECT_NEAR(server.state("A").position.z, 0.0, 0.02) << "gravity brought it down onto the floor";
  EXPECT_NEAR(server.state("A").position.x, 4.0, 1e-3) << "and it stayed where it landed";
}

// The walker's jump (section 18.6): held, an avatar standing on the floor leaves it at its
// controller's jump_speed (4 m/s: about 0.8 m up), comes down, and jumps again while it is held;
// never again in the air, so held the whole time it never climbs higher than one jump. The reserve
// pays the jump's kinetic energy. Let go, it stays on the floor; a controller's jump_speed: 0 is no
// jumping.
TEST(HolonPhysicsTest, AnAvatarJumpsFromTheFloorAndNotInTheAir) {
  holon server(holon_role::server, physics_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(room_statics(), 1);
  server.add_participant("A", false, at(4.0, 0.0));
  run(server, 60);
  cvc::ariadne::avatar_energy before;
  ASSERT_TRUE(server.energy("A", before));
  avatar_intent jump;
  jump.jump = true;
  server.set_intent("A", jump);
  double peak = 0.0;
  int landings = 0;
  bool up = false;
  for (int i = 0; i < 360; ++i) { // 3 s held
    run(server, 1);
    const double z = server.state("A").position.z;
    peak = std::max(peak, z);
    if (z > 0.1)
      up = true;
    else if (up && z < 0.05) {
      up = false;
      ++landings;
    }
  }
  std::printf("  jump: peak %.3f m, %d landings in 3 s\n", peak, landings);
  EXPECT_NEAR(peak, 4.0 * 4.0 / (2.0 * 9.80665), 0.1) << "one jump's height, never two";
  EXPECT_GE(landings, 2) << "held, it jumps again once down";
  cvc::ariadne::avatar_energy after;
  ASSERT_TRUE(server.energy("A", after));
  EXPECT_GT(after.ledger.work - before.ledger.work, 2.0 * 0.5 * 70.0 * 16.0 * 0.9)
      << "each jump paid its kinetic energy";

  server.set_intent("A", avatar_intent{});
  run(server, 120);
  EXPECT_NEAR(server.state("A").position.z, 0.0, 0.02) << "let go, it stays down";
  std::vector<cvc::ariadne::avatar_controller> none{cvc::ariadne::avatar_controller{}};
  none[0].params["jump_speed"] = 0.0;
  server.set_controllers(none);
  server.set_intent("A", jump);
  run(server, 60);
  EXPECT_NEAR(server.state("A").position.z, 0.0, 0.02) << "jump_speed: 0 is no jumping";
}

TEST(HolonPhysicsTest, AnAvatarAcceleratesWithInertia) {
  holon server(holon_role::server, physics_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(room_statics(), 1);
  server.add_participant("A", false, at(4.0, 0.0));
  run(server, 12);
  server.set_intent("A", avatar_intent{vec3{0.0, 2.0, 0.0}});
  run(server, 6); // 50 ms at max_accel 12: ~0.6 m/s, not 2
  const double v = server.state("A").linear_velocity.y;
  EXPECT_GT(v, 0.3);
  EXPECT_LT(v, 1.0) << "mass and a finite drive: no instant top speed";
  run(server, 60);
  EXPECT_NEAR(server.state("A").linear_velocity.y, 2.0, 0.05) << "then it reaches the intent's";
}

TEST(HolonPhysicsTest, AnAvatarStopsAtTheCube) {
  holon server(holon_role::server, physics_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(room_statics(), 1);
  server.add_participant("A", false, at(-3.0, 0.0));
  server.set_intent("A", avatar_intent{vec3{2.0, 0.0, 0.0}});
  run(server, 360); // 3 s: far enough to have walked through it
  const vec3 p = server.state("A").position;
  EXPECT_LT(p.x, -0.5 - 0.25 + 0.02) << "its front face stops at the cube's";
  EXPECT_GT(p.x, -0.85);
  EXPECT_NEAR(p.y, 0.0, 0.05);
  EXPECT_NEAR(p.z, 0.0, 0.02) << "upright on the floor, not climbing or tipping";
}

TEST(HolonPhysicsTest, AvatarsCollideAndPushEachOther) {
  holon server(holon_role::server, physics_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(room_statics(), 1);
  server.add_participant("A", false, at(-6.0, 5.0));
  server.add_participant("B", false, at(-4.0, 5.0)); // standing still, in A's way
  server.set_intent("A", avatar_intent{vec3{2.0, 0.0, 0.0}});
  run(server, 240); // 2 s
  const vec3 a = server.state("A").position, b = server.state("B").position;
  EXPECT_GE(b.x - a.x, 0.5 - 0.02) << "they never pass through each other";
  EXPECT_GT(b.x, -4.0 + 0.5) << "A shoved B out of its way";
  EXPECT_NEAR(a.z, 0.0, 0.02);
  EXPECT_NEAR(b.z, 0.0, 0.02);
}

TEST(HolonPhysicsTest, AnAvatarThatFallsOffTheWorldRespawns) {
  holon server(holon_role::server, physics_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(room_statics(), 1);
  server.add_participant("A", false, at(9.0, 0.0));
  server.set_intent("A", avatar_intent{vec3{3.0, 0.0, 0.0}});
  run(server, 120); // walks off the edge at x = 10
  EXPECT_LT(server.state("A").position.z, -0.5) << "it fell";
  server.set_intent("A", avatar_intent{});
  run(server, 360);
  const vec3 p = server.state("A").position;
  EXPECT_NEAR(p.x, 9.0, 0.05) << "and came back where it joined";
  EXPECT_GT(p.z, -0.05);
}

// Avatar spawns (ARISRV_SCENES SC1): a point tagged for avatars (or untagged) is where a joiner
// starts, by the policy, with its feet on the ground there -- here on top of a 5 m block -- and a
// point tagged with a vehicle is not an avatar's. With no points, the ring round the origin, on
// the floor.
TEST(HolonPhysicsTest, AnAvatarStartsAtASpawnPointOnTheGround) {
  holon server(holon_role::server, physics_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  std::vector<cvc::ariadne::avatar_static> statics = room_statics();
  cvc::ariadne::avatar_static block; // its top at z = 5
  block.center = vec3{6.0, 6.0, 2.5};
  block.half_extents = vec3{2.0, 2.0, 2.5};
  statics.push_back(block);
  server.set_statics(statics, 1);

  const body_state ring = server.spawn_for("B");
  EXPECT_NEAR(std::hypot(ring.position.x, ring.position.y), 4.0, 1e-9) << "no points: the ring";
  EXPECT_NEAR(ring.position.z, 0.05, 1e-3) << "on the floor";

  cvc::ariadne::spawn_rules spawns;
  spawns.policy = "round_robin";
  spawns.points.push_back({6.0, 6.0, 90.0, -1, "avatar", ""});
  spawns.points.push_back({-6.0, -6.0, 0.0, -1, "humvee", ""}); // a vehicle's: never an avatar's
  server.set_avatar_spawns(spawns);
  for (int i = 0; i < 3; ++i) {
    const body_state s = server.spawn_for("A");
    EXPECT_NEAR(s.position.x, 6.0, 1e-9);
    EXPECT_NEAR(s.position.y, 6.0, 1e-9);
    EXPECT_NEAR(s.position.z, 5.05, 1e-3) << "on top of the block";
    EXPECT_NEAR(s.rotation.z, std::sin(0.25 * 3.14159265358979323846), 1e-9) << "facing +y";
  }
  server.add_participant("A", false, server.spawn_for("A"));
  run(server, 240); // 2 s
  EXPECT_NEAR(server.state("A").position.z, 5.0, 0.03) << "standing on the block, not inside it";
}

// Respawn is relative to the ground (SC1): an avatar standing in a valley far below z = -10 stays
// there (the old rule took it away at -10), and one that walks off a slab 50 m up comes back
// after falling respawn_depth (10 m), not after falling all the way to -10.
TEST(HolonPhysicsTest, RespawnIsRelativeToTheGround) {
  {
    holon server(holon_role::server, physics_config());
    if (!server.physics())
      GTEST_SKIP() << "no Jolt backend in this build";
    cvc::ariadne::avatar_static valley; // its top at z = -30
    valley.center = vec3{0.0, 0.0, -30.5};
    valley.half_extents = vec3{20.0, 20.0, 0.5};
    server.set_statics({valley}, 1);
    server.add_participant("A", false, at(2.0, 0.0, -30.0));
    run(server, 240);
    EXPECT_NEAR(server.state("A").position.z, -30.0, 0.03) << "it stays in the valley";
    EXPECT_NEAR(server.state("A").position.x, 2.0, 0.03);
  }
  holon server(holon_role::server, physics_config());
  cvc::ariadne::avatar_static slab; // its top at z = 50, x in [-5, 5]; nothing under it
  slab.center = vec3{0.0, 0.0, 49.5};
  slab.half_extents = vec3{5.0, 5.0, 0.5};
  server.set_statics({slab}, 1);
  server.add_participant("A", false, at(4.0, 0.0, 50.0));
  server.set_intent("A", avatar_intent{vec3{3.0, 0.0, 0.0}});
  run(server, 120); // walks off the edge at x = 5
  server.set_intent("A", avatar_intent{});
  double lowest = 1e9;
  for (int i = 0; i < 480; ++i) {
    run(server, 1);
    lowest = std::min(lowest, server.state("A").position.z);
  }
  const vec3 p = server.state("A").position;
  EXPECT_NEAR(p.x, 4.0, 0.1) << "back where it joined (the world has no avatar spawns)";
  EXPECT_NEAR(p.z, 50.0, 0.05) << "on the slab";
  EXPECT_GT(lowest, 50.0 - 12.0) << "after a short fall, not all the way down to z = -10";
}

// The leading client again, now with Jolt on both sides and the cube in the walk: the client's
// world predicts the stop at the cube exactly as the server simulates it, so reconcile has nothing
// to correct.
TEST(HolonPhysicsTest, ClientPredictionMatchesTheServersPhysics) {
  holon server(holon_role::server, physics_config());
  holon client(holon_role::client, physics_config());
  if (!server.physics() || !client.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(room_statics(), 1);
  client.set_statics(room_statics(), 1);
  server.add_participant("A", false, at(-3.0, 0.2));
  client.add_participant("A", true, at(-3.0, 0.2));
  constexpr int kDelay = 6;
  client.set_lead_ticks(2 * kDelay + 2);
  const double dt = server.clock().fixed_dt();
  struct msg {
    int at;
    avatar_intent in;
    std::uint64_t tick;
    body_state s;
  };
  std::vector<msg> up, down;
  avatar_intent cur;
  double corrected = 0.0;
  for (int f = 0; f < 600; ++f) {
    avatar_intent want = cur;
    if (f == 60)
      want.move = vec3{2.0, 0.0, 0.0}; // into the cube
    if (f == 300)
      want.move = vec3{0.0, 2.0, 0.0}; // then along its face
    if (f == 420)
      want.move = vec3{0.0, 0.0, 0.0};
    if (want.move.x != cur.move.x || want.move.y != cur.move.y) {
      cur = want;
      client.set_intent("A", cur);
      up.push_back({f + kDelay, cur, client.tick() + 1, {}});
    }
    client.advance(dt);
    for (auto it = up.begin(); it != up.end();)
      if (it->at <= f) {
        server.queue_intent("A", it->in, it->tick);
        it = up.erase(it);
      } else {
        ++it;
      }
    server.advance(dt);
    down.push_back({f + kDelay, {}, server.tick(), server.state("A")});
    for (auto it = down.begin(); it != down.end();)
      if (it->at <= f) {
        client.apply_authoritative("A", it->s, it->tick);
        it = down.erase(it);
      } else {
        ++it;
      }
    const vec3 c = client.take_correction("A");
    if (f >= 60)
      corrected += std::fabs(c.x) + std::fabs(c.y) + std::fabs(c.z);
  }
  EXPECT_LT(server.state("A").position.x, -0.5) << "the server stopped it at the cube";
  EXPECT_LT(corrected, 1e-3) << "and the client predicted the same";
  EXPECT_NEAR(client.state("A").position.x, server.state("A").position.x, 0.05);
}

// The room's water in the client's avatar world (OW9a, ARIADNE_WORLDS.md section 18.10): a
// client walks its avatar from a dry floor into a lake 3 m deep beside the server, as the relay's
// world has it (1000 kg/m^3, C_d 1, damping 1e4, inertial: a sea's numbers). With the water in
// both, the client floats where the server does and is never corrected. Without it in the client
// (as before OW9a) the client sinks toward the lake's bed and is corrected up to the server's
// floating avatar again and again (20 m of corrections in the run). The water rising half a metre,
// which the client hears a link's delay late, costs at most a small correction (the steps it
// predicted in the old water), then the client floats where the server does again. The avatar
// floats head-out (OW9b), so the risen water covers it and only 1.5% of its weight is left to lift
// it: that run is 60 s, long enough for it to come back up.
namespace {
struct lake_run {
  double corrected = 0.0; // m, summed over the run
  double client_z = 0.0, server_z = 0.0, client_x = 0.0, server_x = 0.0;
};
cvc::physics::field lake_water(cvc::app &app, double level) {
  auto v = std::make_shared<cvc::volume>(app, cvc::dimension(2, 2, 2), cvc::Float,
                                         cvc::bounding_box(5.0, -50.0, -4.0, 105.0, 50.0, level));
  v->fill(1000.0);
  cvc::physics::field f;
  f.kind = cvc::physics::field_kind::fluid;
  f.volume = v;
  f.drag_coefficient = 1.0;
  f.damping = 1.0e4;
  f.inertial = true;
  return f;
}
lake_run walk_into_the_lake(bool client_water, bool rise, bool dive = false) {
  cvc::app app;
  // A dry floor to x = 5 (its top z = 0), then the lake's bed 3 m down.
  std::vector<cvc::ariadne::avatar_static> st(2);
  st[0].center = vec3{-45.0, 0.0, -0.5};
  st[0].half_extents = vec3{50.0, 50.0, 0.5};
  st[1].center = vec3{55.0, 0.0, -3.5};
  st[1].half_extents = vec3{50.0, 50.0, 0.5};
  const std::vector<cvc::physics::field> water{lake_water(app, 0.0)};
  const std::vector<cvc::physics::field> risen{lake_water(app, 0.5)};
  holon server(holon_role::server, physics_config());
  holon client(holon_role::client, physics_config());
  lake_run r;
  if (!server.physics() || !client.physics())
    return r;
  server.set_statics(st, 1, water);
  client.set_statics(st, 1, client_water ? water : std::vector<cvc::physics::field>{});
  server.add_participant("A", false, at(0.0, 0.0));
  client.add_participant("A", true, at(0.0, 0.0));
  constexpr int kDelay = 6;
  client.set_lead_ticks(2 * kDelay + 2);
  const double dt = server.clock().fixed_dt();
  struct msg {
    int at;
    avatar_intent in;
    std::uint64_t tick;
    body_state s;
  };
  std::vector<msg> up, down;
  std::uint64_t rose = 0; // the server tick the water rose at
  const int frames = rise ? 7200 : 1800;
  for (int f = 0; f < frames; ++f) {
    if (f == 30) {
      avatar_intent in;
      in.move = vec3{2.0, 0.0, 0.0}; // into the lake, 9 m in when it stops
      client.set_intent("A", in);
      up.push_back({f + kDelay, in, client.tick() + 1, {}});
    }
    if (f == 30 + 840) { // 7 s on
      avatar_intent in;  // stop, floating
      client.set_intent("A", in);
      up.push_back({f + kDelay, in, client.tick() + 1, {}});
    }
    if (dive && (f == 900 || f == 1100 || f == 1400)) { // dive, a stroke up, let go (walker@2)
      avatar_intent in;
      in.move.z = f == 900 ? -1.0 : 0.0;
      in.jump = f == 1100;
      client.set_intent("A", in);
      up.push_back({f + kDelay, in, client.tick() + 1, {}});
    }
    if (rise && f == 1200) {
      rose = server.tick();
      server.set_water(risen, rose, 2);
    }
    if (rise && client_water && f == 1200 + kDelay) // heard a link's delay late
      client.set_water(risen, rose, 2);
    client.advance(dt);
    for (auto it = up.begin(); it != up.end();)
      if (it->at <= f) {
        server.queue_intent("A", it->in, it->tick);
        it = up.erase(it);
      } else {
        ++it;
      }
    server.advance(dt);
    down.push_back({f + kDelay, {}, server.tick(), server.state("A")});
    for (auto it = down.begin(); it != down.end();)
      if (it->at <= f) {
        client.apply_authoritative("A", it->s, it->tick);
        it = down.erase(it);
      } else {
        ++it;
      }
    const vec3 c = client.take_correction("A");
    r.corrected += std::fabs(c.x) + std::fabs(c.y) + std::fabs(c.z);
  }
  r.client_z = client.state("A").position.z;
  r.server_z = server.state("A").position.z;
  r.client_x = client.state("A").position.x;
  r.server_x = server.state("A").position.x;
  return r;
}
} // namespace

TEST(HolonPhysicsTest, AClientPredictsItsAvatarInTheRoomsWater) {
  {
    holon probe(holon_role::client, physics_config());
    if (!probe.physics())
      GTEST_SKIP() << "no Jolt backend in this build";
  }
  const lake_run both = walk_into_the_lake(true, false);
  const lake_run server_only = walk_into_the_lake(false, false);
  const lake_run rising = walk_into_the_lake(true, true);
  const lake_run diving = walk_into_the_lake(true, false, true);
  for (const auto &[name, r] : {std::pair<const char *, const lake_run &>{"water in both", both},
                                {"water in the server's only", server_only},
                                {"the water rising, heard late", rising},
                                {"swimming, diving and surfacing (walker@2)", diving}})
    std::printf("  OW9A %s: corrected %.3f m in all; the client at x %.2f z %.3f, the server at "
                "x %.2f z %.3f\n",
                name, r.corrected, r.client_x, r.client_z, r.server_x, r.server_z);
  EXPECT_GT(both.server_x, 8.0) << "it walked into the lake (and swam on at 1 m/s, OW9c)";
  EXPECT_NEAR(both.server_z, -1.675, 0.05) << "and floats there, head-out (OW9b's 985 kg/m^3)";
  EXPECT_LT(both.corrected, 1e-3) << "the client predicted it in the same water";
  EXPECT_NEAR(both.client_z, both.server_z, 1e-3);
  EXPECT_GT(server_only.corrected, 5.0) << "without the water the client sinks and is corrected";
  EXPECT_GT(std::fabs(server_only.client_z - server_only.server_z), 0.05) << "never where it is";
  EXPECT_NEAR(rising.server_z, both.server_z + 0.5, 0.05) << "the server's avatar rose with it";
  EXPECT_LT(rising.corrected, 0.5) << "at most a small correction when the client heard";
  EXPECT_NEAR(rising.client_z, rising.server_z, 1e-3) << "and the client's, replayed from the rise";
  EXPECT_LT(diving.corrected, 1e-3) << "a client predicts its swimmer's dive and stroke up";
  EXPECT_NEAR(diving.client_z, diving.server_z, 5e-3) << "the client a lead ahead, still rising";
  EXPECT_NEAR(diving.server_z, both.server_z, 0.05) << "floating head-out again after";
}

// A person floats head-out (OW9b, ARIADNE_WORLDS.md section 18.10): the box displaces its mass
// over avatar_body::density (985 kg/m^3), not its own volume, so 98.5% of it is under a still
// surface and its top 2.5 cm out. The depth is the density's, whatever the mass: a 140 kg avatar
// (set_mass) floats as deep. A body denser than water (1100 kg/m^3) sinks to the bed, and one
// given the box's own density (70 kg in 0.425 m^3, 165 kg/m^3: how it was before) floats like a
// cork, 0.28 m in.
namespace {
double floating_top(double density, double mass) {
  cvc::app app;
  cvc::ariadne::avatar_body body;
  body.density = density;
  cvc::ariadne::avatar_world w(1.0 / 120.0, body);
  std::vector<cvc::ariadne::avatar_static> bed(1);
  bed[0].center = vec3{55.0, 0.0, -3.5};
  bed[0].half_extents = vec3{50.0, 50.0, 0.5};
  w.set_statics(bed);
  w.set_water({lake_water(app, 0.0)});
  body_state feet;
  feet.position = vec3{20.0, 0.0, -1.0};
  w.add_avatar("A", feet, true);
  if (mass != body.mass)
    w.set_mass("A", mass);
  for (int i = 0; i < 3600; ++i) { // 30 s: the dense body sinks at 0.1 m/s
    w.drive("A", avatar_intent{});
    w.step();
  }
  return w.state("A").position.z + body.height;
}
} // namespace

TEST(HolonPhysicsTest, APersonFloatsHeadOut) {
  {
    holon probe(holon_role::client, physics_config());
    if (!probe.physics())
      GTEST_SKIP() << "no Jolt backend in this build";
  }
  const cvc::ariadne::avatar_body person;
  EXPECT_DOUBLE_EQ(person.density, 985.0);
  EXPECT_NEAR(cvc::ariadne::avatar_displacement(person, person.mass), 0.167, 0.001);
  const double head = floating_top(985.0, 70.0);
  const double heavy = floating_top(985.0, 140.0);
  const double dense = floating_top(1100.0, 70.0);
  const double cork = floating_top(70.0 / 0.425, 70.0);
  std::printf("  OW9B the top above the surface: a person %.3f m, at 140 kg %.3f m, at 1100 "
              "kg/m^3 %.3f m, at the box's own density %.3f m\n",
              head, heavy, dense, cork);
  EXPECT_NEAR(head, 0.0255, 0.01) << "head-out: 1.5% of 1.7 m above the surface";
  EXPECT_NEAR(heavy, head, 0.01) << "a heavier person floats as deep";
  EXPECT_NEAR(dense, -3.0 + 1.7, 0.02) << "a denser body sinks to the bed";
  EXPECT_NEAR(cork, 1.7 - 0.28, 0.03) << "the box's own density floats like a cork";
}

// walker@2 (OW9c, ARIADNE_WORLDS.md section 18.10.2) in an avatar world of its own: a pool of
// still water (1000 kg/m^3, C_d 1, damping 1e4, inertial: the lake's numbers), its surface at
// z = 0, over statics the tests lay, and walker@2's default knobs.
namespace {
cvc::physics::field pool_water(cvc::app &app, double current = 0.0) {
  const cvc::bounding_box box(-60.0, -50.0, -10.0, 160.0, 50.0, 0.0);
  const auto filled = [&](double v) {
    auto vol = std::make_shared<cvc::volume>(app, cvc::dimension(2, 2, 2), cvc::Float, box);
    vol->fill(v);
    return vol;
  };
  cvc::physics::field f;
  f.kind = cvc::physics::field_kind::fluid;
  f.volume = filled(1000.0);
  if (current != 0.0)
    f.velocity = {filled(current), filled(0.0), filled(0.0)};
  f.drag_coefficient = 1.0;
  f.damping = 1.0e4;
  f.inertial = true;
  return f;
}
cvc::ariadne::avatar_static box_static(vec3 center, vec3 half,
                                       cvc::physics::quat rotation = cvc::physics::quat{}) {
  cvc::ariadne::avatar_static s;
  s.center = center;
  s.half_extents = half;
  s.rotation = rotation;
  return s;
}
// A flat bed whose top is at TOP.
cvc::ariadne::avatar_static flat_bed(double top) {
  return box_static(vec3{50.0, 0.0, top - 0.5}, vec3{110.0, 50.0, 0.5});
}
struct pool {
  cvc::app app;
  cvc::ariadne::avatar_world w;
  explicit pool(const std::vector<cvc::ariadne::avatar_static> &statics, double current = 0.0)
      : w(1.0 / 120.0, cvc::ariadne::avatar_body{}) {
    w.set_swim(cvc::ariadne::avatar_swim_of({}));
    w.set_statics(statics);
    w.set_water({pool_water(app, current)});
  }
  void add(double x, double feet_z) {
    body_state feet;
    feet.position = vec3{x, 0.0, feet_z};
    w.add_avatar("A", feet, true);
  }
  void run(const avatar_intent &in, int steps) {
    for (int i = 0; i < steps; ++i) {
      w.drive("A", in);
      w.step();
    }
  }
  body_state at() const { return w.state("A"); }
  cvc::ariadne::avatar_motion motion() const { return w.motion("A"); }
  double top() const { return at().position.z + w.body().height; }
};
avatar_intent moving(double x, double z = 0.0, bool jump = false) {
  avatar_intent in;
  in.move = vec3{x, 0.0, z};
  in.jump = jump;
  return in;
}
bool have_jolt() {
  holon probe(holon_role::client, physics_config());
  return probe.physics();
}
} // namespace

// Wading: on the bed, the walk's pace cut by the depth, to 1 - wade_slow (0.4) at swim_depth;
// walking below wade_depth; no jump above half swim_depth.
TEST(HolonPhysicsTest, AWaderIsSlowerTheDeeperTheWater) {
  if (!have_jolt())
    GTEST_SKIP() << "no Jolt backend in this build";
  using cvc::ariadne::avatar_motion;
  const struct {
    double depth, share;
    avatar_motion motion;
  } cases[] = {{0.2, 1.0, avatar_motion::walking},
               {0.75, 1.0 - 0.6 * (0.45 / 0.9), avatar_motion::wading},
               {1.1, 1.0 - 0.6 * (0.8 / 0.9), avatar_motion::wading}};
  for (const auto &c : cases) {
    pool p({flat_bed(-c.depth)});
    p.add(0.0, -c.depth);
    p.run(moving(2.0), 720);
    std::printf("  OW9C wading in %.2f m: %s at %.3f m/s (the walk's %.3f)\n", c.depth,
                cvc::ariadne::avatar_motion_name(p.motion()), p.at().linear_velocity.x,
                2.0 * c.share);
    EXPECT_EQ(p.motion(), c.motion) << c.depth;
    EXPECT_NEAR(p.at().linear_velocity.x, 2.0 * c.share, 0.05) << c.depth;
    // A jump: in the shallows it leaves the bed; chest-deep it does not.
    double highest = -100.0;
    for (int i = 0; i < 60; ++i) {
      p.run(moving(0.0, 0.0, true), 1);
      highest = std::max(highest, p.at().position.z);
    }
    if (c.depth <= 0.6)
      EXPECT_GT(highest, -c.depth + 0.1) << "a jump in " << c.depth << " m";
    else
      EXPECT_LT(highest, -c.depth + 0.05) << "no jump in " << c.depth << " m";
  }
}

// Swimming: out of its depth a person swims at swim_speed (1 m/s) for a walk's intent and up to
// swim_sprint for a run, paying swim_cost m g |v| for carrying itself through the water and the
// work against the water's drag; the ledger books it as swimming. With no move it coasts to rest
// and pays nothing.
TEST(HolonPhysicsTest, ASwimmerSwimsAtASwimmersPaceAndCost) {
  if (!have_jolt())
    GTEST_SKIP() << "no Jolt backend in this build";
  pool p({flat_bed(-6.0)});
  p.add(0.0, -1.675);
  p.run(moving(2.0), 1200);
  const double pace = p.at().linear_velocity.x;
  const cvc::ariadne::avatar_ledger swum = p.w.energy("A").ledger;
  EXPECT_EQ(p.motion(), cvc::ariadne::avatar_motion::swimming);
  p.run(moving(0.0), 1200);
  const double coasting = p.at().linear_velocity.x;
  const cvc::ariadne::avatar_ledger rested = p.w.energy("A").ledger;
  p.run(moving(4.0), 360);
  const double sprint = p.at().linear_velocity.x;
  const cvc::ariadne::avatar_energy e = p.w.energy("A");
  const double carry = 0.8 * 70.0 * 9.80665 * swum.swam_distance;
  std::printf("  OW9C swimming: %.3f m/s for a walk, %.3f m/s for a run, %.3f m/s coasting; "
              "%.1f m swum for %.0f J (carrying %.0f J)\n",
              pace, sprint, coasting, swum.swam_distance, swum.swam, carry);
  EXPECT_NEAR(pace, 1.0, 0.03) << "a swimmer's pace";
  EXPECT_GT(sprint, 1.4) << "a run swims faster";
  EXPECT_LE(sprint, 1.8 + 1e-6) << "never past swim_sprint";
  EXPECT_LT(std::fabs(coasting), 0.2) << "the water's drag stops it";
  EXPECT_NEAR(swum.swam_distance, swum.distance, 1e-9) << "every metre of it swum";
  EXPECT_GT(swum.swam, carry) << "carrying it, and the work against the drag";
  EXPECT_LT(swum.swam, 1.5 * carry);
  EXPECT_NEAR(rested.swam, swum.swam, 1.0) << "floating still is free";
  EXPECT_NEAR(e.ledger.residual(e.reserve), 0.0, 1e-6) << "the books balance";
  EXPECT_NEAR(p.top(), 0.026, 0.05) << "head-out all the while";
}

// Up and down: move.z below 0 dives at up to dive_speed with swim_force (the water's damping holds
// it to about half that); a stroke up (jump) surfaces, and once let go it floats head-out again.
TEST(HolonPhysicsTest, ASwimmerDivesAndComesUp) {
  if (!have_jolt())
    GTEST_SKIP() << "no Jolt backend in this build";
  pool p({flat_bed(-8.0)});
  p.add(0.0, -1.675);
  p.run(moving(0.0, -1.0), 600);
  const double dived = p.top();
  const cvc::ariadne::avatar_ledger before = p.w.energy("A").ledger;
  int steps = 0;
  while (p.top() < 0.0 && steps < 2400) {
    p.run(moving(0.0, 0.0, true), 1);
    ++steps;
  }
  const cvc::ariadne::avatar_ledger up = p.w.energy("A").ledger;
  p.run(moving(0.0), 600);
  std::printf("  OW9C diving 5 s: the top %.2f m under; a stroke up surfaces in %.1f s for %.0f J; "
              "let go, the top at %.3f m\n",
              -dived, steps / 120.0, up.work - before.work, p.top());
  EXPECT_LT(dived, -1.5) << "it dove";
  EXPECT_LT(steps, 2400) << "and came up";
  EXPECT_GT(up.work, before.work) << "paying for the stroke";
  EXPECT_NEAR(p.top(), 0.026, 0.03) << "then floats head-out";
  EXPECT_EQ(p.motion(), cvc::ariadne::avatar_motion::swimming);
}

// The water carries a swimmer: one floating still in a 0.5 m/s current drifts with it, and one
// swimming against it at its pace makes 0.5 m/s over the bed.
TEST(HolonPhysicsTest, ACurrentCarriesASwimmer) {
  if (!have_jolt())
    GTEST_SKIP() << "no Jolt backend in this build";
  pool p({flat_bed(-6.0)}, 0.5);
  p.add(0.0, -1.675);
  p.run(moving(0.0), 3600);
  const double drift = p.at().linear_velocity.x, carried = p.at().position.x;
  p.run(moving(-2.0), 1800);
  const double upstream = p.at().linear_velocity.x;
  std::printf("  OW9C a 0.5 m/s current: floating, %.3f m/s (%.1f m in 30 s); swimming against "
              "it, %.3f m/s\n",
              drift, carried, upstream);
  EXPECT_GT(drift, 0.4) << "carried at nearly the current's speed";
  EXPECT_GT(carried, 9.0);
  EXPECT_NEAR(upstream, -0.5, 0.05) << "its pace through the water, less the current";
}

// Getting out. Where the bed rises a swimmer finds its feet, wades, and walks out up a beach; at
// a quay 0.4 m above the water a stroke up toward it lifts it on (paying m g for the height),
// while a quay 1 m up, over climb_height, needs a ladder.
TEST(HolonPhysicsTest, ASwimmerGetsOutAtABeachAndAQuay) {
  if (!have_jolt())
    GTEST_SKIP() << "no Jolt backend in this build";
  using cvc::ariadne::avatar_motion;
  {
    // A beach: the bed 3 m down to x = 0, then rising 1 in 10 to 1 m up at x = 40.
    const double theta = std::atan(0.1), hz = 0.5;
    const cvc::physics::quat tilt{std::cos(-0.5 * theta), 0.0, std::sin(-0.5 * theta), 0.0};
    const vec3 n{std::sin(theta), 0.0, std::cos(theta)};
    pool p({box_static(vec3{-50.0, 0.0, -3.5}, vec3{50.0, 50.0, 0.5}),
            box_static(vec3{20.0 - n.x * hz, 0.0, -1.0 - n.z * hz},
                       vec3{20.0 / std::cos(theta) + 0.2, 50.0, hz}, tilt),
            box_static(vec3{90.0, 0.0, 0.5}, vec3{50.0, 50.0, 0.5})});
    p.add(-5.0, -1.675);
    std::vector<std::pair<avatar_motion, double>> seen; // each motion and where it began
    for (int i = 0; i < 7200 && p.at().position.x < 34.0; ++i) {
      p.run(moving(2.0), 1);
      if (seen.empty() || seen.back().first != p.motion())
        seen.emplace_back(p.motion(), p.at().position.x);
    }
    std::printf("  OW9C up a beach:");
    for (const auto &[m, x] : seen)
      std::printf(" %s from x %.1f;", cvc::ariadne::avatar_motion_name(m), x);
    std::printf(" out at x %.1f z %.2f\n", p.at().position.x, p.at().position.z);
    ASSERT_EQ(seen.size(), 3u) << "swimming, wading, walking";
    EXPECT_EQ(seen[0].first, avatar_motion::swimming);
    EXPECT_EQ(seen[1].first, avatar_motion::wading);
    EXPECT_EQ(seen[2].first, avatar_motion::walking);
    EXPECT_GE(p.at().position.x, 34.0) << "it walked out";
    EXPECT_GT(p.at().position.z, 0.3) << "above the water";
  }
  for (const double quay : {0.4, 1.0}) {
    // A quay wall at x = 2, its top QUAY above the water, the bed 3 m down.
    pool p({flat_bed(-3.0),
            box_static(vec3{26.0, 0.0, 0.5 * (quay - 3.0)}, vec3{24.0, 50.0, 0.5 * (quay + 3.0)})});
    p.add(0.0, -1.675);
    const double work = p.w.energy("A").ledger.work;
    for (int i = 0; i < 600; ++i) { // toward the quay, stroking up, until it is out
      p.run(moving(2.0, 0.0, true), 1);
      if (p.motion() == avatar_motion::walking)
        break;
    }
    p.run(moving(0.0), 120);
    const double paid = p.w.energy("A").ledger.work - work;
    std::printf("  OW9C a quay %.1f m up: %s at x %.2f, feet at z %.2f, %.0f J of work\n", quay,
                cvc::ariadne::avatar_motion_name(p.motion()), p.at().position.x, p.at().position.z,
                paid);
    if (quay < 0.6) {
      EXPECT_EQ(p.motion(), avatar_motion::walking) << "it climbed out";
      EXPECT_NEAR(p.at().position.z, quay, 0.02) << "onto the quay";
      EXPECT_GE(p.at().position.x, 2.0 + 0.25) << "wholly on it";
      EXPECT_GT(paid, 70.0 * 9.80665 * quay) << "paying for the height";
    } else {
      EXPECT_EQ(p.motion(), avatar_motion::swimming) << "too high to climb";
      EXPECT_LT(p.at().position.x, 2.0);
    }
  }
}

// walker@1 ignores the water: a walker@1 avatar in the pool walks at the walk's pace, its motion
// always walking, as before OW9c.
TEST(HolonPhysicsTest, Walker1IgnoresTheWater) {
  if (!have_jolt())
    GTEST_SKIP() << "no Jolt backend in this build";
  pool p({flat_bed(-1.0)});
  p.w.set_swim(cvc::ariadne::avatar_swim{});
  p.add(0.0, -1.0);
  p.run(moving(2.0), 720);
  EXPECT_EQ(p.motion(), cvc::ariadne::avatar_motion::walking);
  EXPECT_NEAR(p.at().linear_velocity.x, 2.0, 0.05) << "no wading";
}

// A peer the host registered before its pose arrived (client_pump does, from the roster) is a
// member with nowhere to be yet: no kinematic body at its placeholder -- at the origin that would
// be an invisible obstacle inside the reference cube -- until its first sample puts one there.
// The placeholder here stands in the local avatar's path, so its absence is visible.
TEST(HolonPhysicsTest, PoseLessPeerHasNoBodyUntilFirstSample) {
  holon client(holon_role::client, physics_config());
  client.add_participant("A", /*local=*/true, at(-3.0, 5.0));
  client.add_participant("B", /*local=*/false, at(0.0, 5.0), /*pose_known=*/false);
  EXPECT_TRUE(client.has_participant("B")) << "a member like any other";
  EXPECT_TRUE(client.pose_known("A"));
  EXPECT_FALSE(client.pose_known("B"));
  EXPECT_FALSE(client.pose_known("nobody"));
  if (!client.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  client.set_statics(room_statics(), 1);
  EXPECT_TRUE(client.has_body("A")) << "the local avatar is predicted from the start";
  EXPECT_FALSE(client.has_body("B")) << "no body at the placeholder";
  EXPECT_FALSE(client.has_body("nobody"));

  // A walks through where the placeholder is: nothing there to stop it.
  client.set_intent("A", avatar_intent{vec3{2.0, 0.0, 0.0}});
  run(client, 300); // 2.5 s: about 4.8 m
  const double walked = client.state("A").position.x;
  EXPECT_GT(walked, 1.0) << "on past the placeholder";

  // B's first sample, 1.5 m ahead of A: a kinematic body at the sample, which A walks into.
  const double bx = walked + 1.5;
  client.apply_authoritative("B", at(bx, 5.0), client.tick());
  EXPECT_TRUE(client.pose_known("B"));
  EXPECT_TRUE(client.has_body("B"));
  run(client, 240);
  const vec3 a = client.state("A").position;
  EXPECT_LT(a.x, bx - 0.5 + 0.02) << "A's front face stops at B's";
  EXPECT_GT(a.x, bx - 0.6);
  EXPECT_NEAR(a.y, 5.0, 0.05);
}

// ── energy: what an avatar's controller may spend (ARIADNE_CONFERENCE_ROADMAP.md §5k) ──

namespace {
// Every state's refill set to W (the one refill before ARIADNE_WORLDS.md section 18.13).
void refill_all(cvc::ariadne::avatar_energy_policy &e, double w) {
  e.refill_rest = e.refill_walk = e.refill_run = e.refill_exhausted = w;
}
holon_config energy_config(double reserve_max, double power_rest = 300.0,
                           cvc::ariadne::avatar_energy_policy::when_empty empty =
                               cvc::ariadne::avatar_energy_policy::when_empty::rest) {
  holon_config cfg = physics_config();
  cfg.rules.policy.energy.reserve_max = reserve_max;
  refill_all(cfg.rules.policy.energy, power_rest);
  cfg.rules.policy.energy.empty = empty;
  return cfg;
}
// A 400 m floor and nothing on it: room for the long walks an energy budget takes to run down
// (the room's 20 m floor would see them walk off its edge and respawn).
std::vector<cvc::ariadne::avatar_static> open_floor() {
  cvc::ariadne::avatar_static ground;
  ground.center = vec3{0.0, 0.0, -0.1};
  ground.half_extents = vec3{200.0, 200.0, 0.1};
  return {ground};
}
double speed(const holon &h, const char *pid) {
  const vec3 v = h.state(pid).linear_velocity;
  return std::sqrt(v.x * v.x + v.y * v.y);
}
double reserve(const holon &h, const char *pid) {
  cvc::ariadne::avatar_energy e;
  EXPECT_TRUE(h.energy(pid, e));
  return e.reserve;
}
} // namespace

// The same push for every avatar: twice the mass speeds up at half the rate.
TEST(HolonEnergyTest, AHeavierAvatarAcceleratesMoreSlowly) {
  holon server(holon_role::server, physics_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(open_floor(), 1);
  server.add_participant("A", false, at(-6.0, -5.0));
  server.add_participant("B", false, at(-6.0, 5.0));
  ASSERT_TRUE(server.set_mass("B", 140.0));
  run(server, 12);
  server.set_intent("A", avatar_intent{vec3{3.0, 0.0, 0.0}});
  server.set_intent("B", avatar_intent{vec3{3.0, 0.0, 0.0}});
  run(server, 12); // 100 ms at 840 N: 1.2 m/s for 70 kg, 0.6 m/s for 140
  const double a = speed(server, "A"), b = speed(server, "B");
  EXPECT_NEAR(a, 1.2, 0.1);
  EXPECT_NEAR(b, 0.5 * a, 0.05) << "the push is the same; the mass is not";
}

// Running costs more than its refill, so the battery drains; standing refills it, faster.
TEST(HolonEnergyTest, RunningSpendsTheReserveAndRestingRefillsIt) {
  holon server(holon_role::server, physics_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(open_floor(), 1);
  server.add_participant("A", false, at(-8.0, 5.0));
  run(server, 12);
  const double full = server.energy_policy().reserve_max;
  EXPECT_DOUBLE_EQ(reserve(server, "A"), full) << "it joins rested";
  server.set_intent("A", avatar_intent{vec3{4.0, 0.0, 0.0}});
  run(server, 240); // 2 s
  cvc::ariadne::avatar_energy e;
  ASSERT_TRUE(server.energy("A", e));
  // Carrying 70 kg at 4 m/s, its run_speed (twice its walk): running's price, 0.4 x 70 x 9.81 x 4
  // = 1098 W, more than the 100 W that refills it running.
  EXPECT_NEAR(e.power, 1098.3, 15.0);
  EXPECT_EQ(e.state, cvc::ariadne::avatar_refill_state::run);
  EXPECT_DOUBLE_EQ(e.refill, 100.0);
  const double walked = e.reserve;
  EXPECT_LT(walked, full - 300.0) << "the walk drains it";
  server.set_intent("A", avatar_intent{});
  run(server, 240);
  EXPECT_GT(reserve(server, "A"), walked + 400.0) << "standing refills it";
  const double stood = reserve(server, "A");
  run(server, 120);
  EXPECT_NEAR(reserve(server, "A") - stood, 400.0, 1e-6) << "standing still, at 400 W";
  // The books: every joule in and out is a line, and they balance.
  ASSERT_TRUE(server.energy("A", e));
  const cvc::ariadne::avatar_ledger &b = e.ledger;
  EXPECT_DOUBLE_EQ(b.start, full);
  EXPECT_GT(b.refilled, 100.0 * b.time) << "its refills, by state, over every drive";
  EXPECT_LT(b.refilled, 400.0 * b.time);
  EXPECT_GT(b.work, 500.0) << "getting 70 kg up to 4 m/s: 560 J";
  EXPECT_GT(b.carried, 1000.0);
  EXPECT_GT(b.distance, 7.0);
  EXPECT_GT(b.peak_power, 1000.0);
  EXPECT_NEAR(b.residual(e.reserve), 0.0, 1e-6) << "now = start + refilled - spent - overflow";
}

// An empty reserve under the `rest` policy leaves resting power: it slows to the speed that
// carries the body for 300 W and keeps going at that. Past its 2 m/s walk, carrying costs more
// (rising to running's price at 4), so that is 2.09 m/s, not walking's 300 / (0.2 m g), 2.18.
TEST(HolonEnergyTest, AnEmptyReserveSlowsToWhatRestingPowerSustains) {
  holon server(holon_role::server, energy_config(/*reserve_max=*/2000.0));
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(open_floor(), 1);
  server.add_participant("A", false, at(-9.0, 5.0));
  run(server, 12);
  server.set_intent("A", avatar_intent{vec3{4.0, 0.0, 0.0}});
  // Up to 4 m/s in a second and a half: the push gives 12 m/s^2 until 1.2 kW caps it, near
  // 1.2 m/s, and carrying it costs more the faster it goes.
  run(server, 180);
  EXPECT_GT(speed(server, "A"), 3.9) << "the reserve pays for the run while it lasts";
  run(server, 960); // 8 s: the ~0.8 kJ left at 800 W net runs out in about 1
  EXPECT_LT(reserve(server, "A"), 1.0);
  const double mg = 70.0 * -server.rules().physics.gravity.z;
  const double sustained =
      cvc::ariadne::avatar_foot_price(server.energy_policy(), 2.0, 4.0).speed_for(300.0 / mg);
  EXPECT_NEAR(sustained, 2.09, 0.005);
  EXPECT_NEAR(speed(server, "A"), sustained, 0.05);
}

// Under `stop` an empty avatar speeds up no more -- it comes to a halt -- until a quarter of the
// reserve has refilled. (Walking off again then spends that quarter in a fraction of a second, so
// it is checked standing still until then, and setting off at once.)
TEST(HolonEnergyTest, AStopPolicyHoldsAnEmptyAvatarUntilAQuarterRefills) {
  holon server(holon_role::server,
               energy_config(/*reserve_max=*/1000.0, /*power_rest=*/50.0,
                             cvc::ariadne::avatar_energy_policy::when_empty::stop));
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(open_floor(), 1);
  server.add_participant("A", false, at(-9.0, 5.0));
  run(server, 12);
  server.set_intent("A", avatar_intent{vec3{4.0, 0.0, 0.0}});
  run(server, 300); // 1000 J at some 800 W net is gone in about 1.3 s
  cvc::ariadne::avatar_energy e;
  ASSERT_TRUE(server.energy("A", e));
  EXPECT_TRUE(e.exhausted);
  EXPECT_LT(speed(server, "A"), 0.05) << "out of energy, it stopped";
  run(server, 240); // 2 s at 50 W: 100 J, short of the 250 J it waits for
  ASSERT_TRUE(server.energy("A", e));
  EXPECT_TRUE(e.exhausted);
  EXPECT_LT(speed(server, "A"), 0.05) << "and stays stopped while it refills";
  server.set_intent("A", avatar_intent{});
  run(server, 480); // 4 s more standing: past a quarter (250 J at 50 W is 5 s in all)
  ASSERT_TRUE(server.energy("A", e));
  EXPECT_FALSE(e.exhausted);
  EXPECT_GE(e.reserve, 250.0);
  server.set_intent("A", avatar_intent{vec3{4.0, 0.0, 0.0}});
  run(server, 24);
  EXPECT_GT(speed(server, "A"), 1.0) << "then it walks again";
}

// With the budget off, only the push is limited, and the reserve stays full.
TEST(HolonEnergyTest, WithoutABudgetOnlyThePushIsLimited) {
  holon_config cfg = energy_config(/*reserve_max=*/100.0);
  cfg.rules.policy.energy.enabled = false;
  holon server(holon_role::server, cfg);
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(open_floor(), 1);
  server.add_participant("A", false, at(-9.0, 5.0));
  run(server, 12);
  server.set_intent("A", avatar_intent{vec3{4.0, 0.0, 0.0}});
  run(server, 480);
  EXPECT_NEAR(speed(server, "A"), 4.0, 0.01) << "no reserve to run out of";
  EXPECT_DOUBLE_EQ(reserve(server, "A"), 100.0);
}

// The run key asks walker@2 for its run_speed (4 m/s) in place of its walk_speed (2). Above a walk,
// carrying the body costs more, rising to run_cost (0.4: a running human's 1 kcal/kg/km) at
// 4 m/s, twice walking's per metre, and what it pays running is a line of its own. The default
// policy pays for the run from its reserve: 1.1 kW against 300 W of resting power runs a full
// 30 kJ out in some 37 s (about 150 m), and then it slows to what resting power carries.
TEST(HolonEnergyTest, RunningCostsTwiceWalkingPerMetreOnALineOfItsOwn) {
  holon server(holon_role::server, physics_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  using cvc::ariadne::avatar_energy;
  server.set_statics(open_floor(), 1);
  server.add_participant("A", false, at(-190.0, 5.0));
  run(server, 12);
  const cvc::ariadne::avatar_controller &ctl = server.controller_of("A");
  const double walk_v = cvc::ariadne::controller_walk_speed(ctl);
  const double run_v = cvc::ariadne::controller_run_speed(ctl);
  EXPECT_DOUBLE_EQ(walk_v, 2.0);
  EXPECT_DOUBLE_EQ(run_v, 4.0) << "walker@2's default: twice its walk";
  const double mg = 70.0 * -server.rules().physics.gravity.z;
  const auto paid = [](const avatar_energy &x) { return x.ledger.work + x.ledger.carried; };
  struct pace {
    double watts, per_metre, metres;
  };
  // At SPEED: 2 s to settle into it, then 5 s measured (A0 and A1 the books either side).
  const auto measure = [&](double v, avatar_energy &a0, avatar_energy &a1) {
    server.set_intent("A", avatar_intent{vec3{v, 0.0, 0.0}});
    run(server, 240);
    EXPECT_TRUE(server.energy("A", a0));
    run(server, 600);
    EXPECT_TRUE(server.energy("A", a1));
    const double j = paid(a1) - paid(a0), d = a1.ledger.distance - a0.ledger.distance;
    return pace{j / (a1.ledger.time - a0.ledger.time), d > 0.0 ? j / d : 0.0, d};
  };
  avatar_energy w0, w1, r0, r1;
  const pace walking = measure(walk_v, w0, w1);
  EXPECT_NEAR(walking.per_metre, 0.2 * mg, 0.5) << "walking's price, 137 J a metre";
  EXPECT_NEAR(walking.watts, 0.2 * mg * walk_v, 1.0);
  EXPECT_EQ(w1.ledger.ran, 0.0) << "a walk is not a run";
  EXPECT_EQ(w1.ledger.ran_distance, 0.0);
  const double ran_from = paid(w1), ran_at = w1.ledger.distance;
  const pace running = measure(run_v, r0, r1);
  EXPECT_NEAR(running.per_metre, 0.4 * mg, 1.0) << "running's, 275 J a metre";
  EXPECT_NEAR(running.watts, 0.4 * mg * run_v, 15.0);
  EXPECT_NEAR(running.per_metre / walking.per_metre, 2.0, 0.01);
  EXPECT_NEAR(running.metres, 5.0 * run_v, 0.05);
  // The run line: every joule it paid and every metre it went since it asked to run.
  EXPECT_NEAR(r1.ledger.ran, paid(r1) - ran_from, 1e-6);
  EXPECT_NEAR(r1.ledger.ran_distance, r1.ledger.distance - ran_at, 1e-9);
  EXPECT_NEAR(r1.ledger.residual(r1.reserve), 0.0, 1e-6) << "a share of the lines, not one more";

  // On until the reserve is gone, then 5 s more: it slows to what 300 W carries.
  const double run_start = w1.ledger.time;
  avatar_energy e = r1;
  while (e.reserve > 0.0 && e.ledger.time - run_start < 60.0) {
    run(server, 12);
    ASSERT_TRUE(server.energy("A", e));
  }
  ASSERT_LE(e.reserve, 0.0) << "1.1 kW against running's 100 W refill runs it out";
  const double lasted = e.ledger.time - run_start, covered = e.ledger.distance - ran_at;
  EXPECT_NEAR(lasted, 30.0, 1.0) << "30 kJ at about 1 kW net";
  EXPECT_NEAR(covered, 119.0, 5.0);
  run(server, 600);
  ASSERT_TRUE(server.energy("A", e));
  const double sustained = cvc::ariadne::avatar_foot_price(server.energy_policy(), walk_v, run_v)
                               .speed_for(server.energy_policy().refill_exhausted / mg);
  EXPECT_NEAR(speed(server, "A"), sustained, 0.02) << "what the exhausted refill carries, 2.09 m/s";
  EXPECT_NEAR(e.ledger.ran, paid(e) - ran_from, 1e-6);
  EXPECT_NEAR(e.ledger.residual(e.reserve), 0.0, 1e-6);
  std::printf("person (70 kg): walking %.1f m/s %.1f W, %.1f J/m; running %.1f m/s %.1f W, %.1f "
              "J/m; a full reserve runs %.1f s (%.0f m), then %.2f m/s on its exhausted refill\n",
              walk_v, walking.watts, walking.per_metre, run_v, running.watts, running.per_metre,
              lasted, covered, sustained);
}

// The client predicts its avatar's spending as the server does, and a server reserve corrects the
// prediction by how far it was off at that tick (once: the same tick again is a no-op).
TEST(HolonEnergyTest, ThePredictionSpendsLikeTheServerAndTakesItsCorrection) {
  holon server(holon_role::server, physics_config());
  holon client(holon_role::client, physics_config());
  if (!server.physics() || !client.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(open_floor(), 1);
  client.set_statics(open_floor(), 1);
  server.add_participant("A", false, at(-8.0, 5.0));
  client.add_participant("A", true, at(-8.0, 5.0));
  run(server, 12);
  run(client, 12);
  server.set_intent("A", avatar_intent{vec3{4.0, 0.0, 0.0}});
  client.set_intent("A", avatar_intent{vec3{4.0, 0.0, 0.0}});
  run(server, 120);
  run(client, 120);
  const double predicted = reserve(client, "A");
  EXPECT_NEAR(predicted, reserve(server, "A"), 1e-6) << "the same rule, the same spending";

  const std::uint64_t t = client.tick() - 30; // a tick still in the prediction's log
  client.apply_authoritative_reserve("A", t, 20000.0);
  const double corrected = reserve(client, "A");
  EXPECT_LT(corrected, predicted - 5000.0) << "corrected by how far it was off at that tick";
  client.apply_authoritative_reserve("A", t, 20000.0);
  EXPECT_DOUBLE_EQ(reserve(client, "A"), corrected) << "the same tick again is a no-op";
  cvc::ariadne::avatar_energy ce;
  ASSERT_TRUE(client.energy("A", ce));
  EXPECT_NEAR(ce.ledger.corrections, corrected - predicted, 1e-6) << "the correction is a line";
  EXPECT_NEAR(ce.ledger.residual(ce.reserve), 0.0, 1e-6) << "and the books still balance";
  server.apply_authoritative_reserve("A", t, 0.0);
  EXPECT_GT(reserve(server, "A"), 20000.0) << "the server takes no correction";
}

// ── the refill by state and the room's shared reserve (ARIADNE_WORLDS.md section 18.13) ──

namespace {
using cvc::ariadne::avatar_refill_state;
using cvc::ariadne::avatar_shared_policy;
using cvc::ariadne::avatar_world;
// One tick of a bare world: the refills, each avatar's drive, the step.
void tick(avatar_world &w, const std::vector<std::pair<std::string, avatar_intent>> &in) {
  w.refill();
  for (const auto &[pid, intent] : in)
    w.drive(pid, intent);
  w.step();
}
avatar_intent toward_x(double v) { return avatar_intent{vec3{v, 0.0, 0.0}}; }
bool jolt_runs() {
  holon probe(holon_role::server, physics_config());
  return probe.physics();
}
} // namespace

// Each battery asks for its state's refill: resting 400 W, walking 300, running 100, exhausted
// 300 (the defaults), the state read from how fast the avatar moves before its drive.
TEST(AvatarWorldSharedReserve, TheRefillFollowsWhatTheAvatarIsDoing) {
  if (!jolt_runs())
    GTEST_SKIP() << "no Jolt backend in this build";
  avatar_world w(1.0 / 120.0, cvc::ariadne::avatar_body{});
  w.set_statics(open_floor());
  w.set_shared_policy(avatar_shared_policy{});
  w.add_avatar("A", at(0.0, 0.0), true);
  for (int i = 0; i < 12; ++i)
    tick(w, {{"A", avatar_intent{}}});
  w.set_reserve("A", 10000.0);
  const double before = w.energy("A").reserve;
  tick(w, {{"A", avatar_intent{}}});
  cvc::ariadne::avatar_energy e = w.energy("A");
  EXPECT_EQ(e.state, avatar_refill_state::rest);
  EXPECT_DOUBLE_EQ(e.refill, 400.0);
  EXPECT_NEAR(e.reserve - before, 400.0 / 120.0, 1e-9) << "standing still: its refill, all of it";
  for (int i = 0; i < 120; ++i)
    tick(w, {{"A", toward_x(2.0)}});
  e = w.energy("A");
  EXPECT_EQ(e.state, avatar_refill_state::walk) << "at its 2 m/s walk";
  EXPECT_DOUBLE_EQ(e.refill, 300.0);
  for (int i = 0; i < 120; ++i)
    tick(w, {{"A", toward_x(4.0)}});
  e = w.energy("A");
  EXPECT_EQ(e.state, avatar_refill_state::run) << "past 1.05 times its walk";
  EXPECT_DOUBLE_EQ(e.refill, 100.0);
  w.set_reserve("A", 0.0);
  tick(w, {{"A", toward_x(4.0)}}); // it spends its refill and is out
  ASSERT_TRUE(w.energy("A").exhausted);
  tick(w, {{"A", toward_x(4.0)}});
  e = w.energy("A");
  EXPECT_EQ(e.state, avatar_refill_state::exhausted) << "however fast it still goes";
  EXPECT_DOUBLE_EQ(e.refill, 300.0);
  EXPECT_NEAR(e.ledger.residual(e.reserve), 0.0, 1e-6);
  EXPECT_NEAR(w.shared_reserve().residual(), 0.0, 1e-6);
  EXPECT_STREQ(cvc::ariadne::avatar_refill_state_name(e.state), "exhausted");
}

// A full battery takes nothing: what it is granted goes straight back, so a room standing about
// draws nothing from its shared reserve. A full shared reserve spills what it regains.
TEST(AvatarWorldSharedReserve, AFullBatteryGivesItsGrantBack) {
  if (!jolt_runs())
    GTEST_SKIP() << "no Jolt backend in this build";
  avatar_world w(1.0 / 120.0, cvc::ariadne::avatar_body{});
  w.set_statics(open_floor());
  avatar_shared_policy p;
  p.capacity = p.start = 1000.0;
  p.regen = 60.0;
  w.set_shared_policy(p);
  w.add_avatar("A", at(0.0, 0.0), true);
  w.add_avatar("B", at(3.0, 0.0), true);
  for (int i = 0; i < 240; ++i)
    tick(w, {{"A", avatar_intent{}}, {"B", avatar_intent{}}});
  const cvc::ariadne::avatar_shared_reserve &sr = w.shared_reserve();
  EXPECT_NEAR(sr.level, 1000.0, 1e-9);
  EXPECT_NEAR(sr.ledger.given, 0.0, 1e-9);
  EXPECT_NEAR(sr.ledger.spilled, 120.0, 1e-9) << "2 s of 60 W it could not hold";
  EXPECT_NEAR(sr.asked, 800.0, 1e-9) << "each still asks its 400 W";
  EXPECT_EQ(sr.share, 1.0);
  EXPECT_NEAR(sr.residual(), 0.0, 1e-9);
  EXPECT_EQ(w.energy("A").reserve, w.energy_policy().reserve_max);
}

// When the shared reserve holds less than the batteries ask, each gets the same share of what it
// asked: what it regains, split by their asks.
TEST(AvatarWorldSharedReserve, AShortReserveIsSharedEvenly) {
  if (!jolt_runs())
    GTEST_SKIP() << "no Jolt backend in this build";
  avatar_world w(1.0 / 120.0, cvc::ariadne::avatar_body{});
  w.set_statics(open_floor());
  avatar_shared_policy p;
  p.capacity = 100000.0;
  p.start = 0.0;
  p.regen = 300.0;
  w.set_shared_policy(p);
  w.add_avatar("A", at(0.0, 0.0), true);
  w.add_avatar("B", at(0.0, 5.0), true);
  w.set_reserve("A", 5000.0);
  w.set_reserve("B", 5000.0);
  tick(w, {{"A", avatar_intent{}}, {"B", avatar_intent{}}});
  EXPECT_NEAR(w.shared_reserve().share, 300.0 / 800.0, 1e-12) << "300 W for two 400 W asks";
  EXPECT_NEAR(w.energy("A").refill, 150.0, 1e-9);
  EXPECT_NEAR(w.energy("B").refill, 150.0, 1e-9);
  EXPECT_NEAR(w.shared_reserve().level, 0.0, 1e-12) << "it gives all it holds";
  // A walks (asking 300 W), B stands (400 W): 300 W split 3:4.
  for (int i = 0; i < 120; ++i)
    tick(w, {{"A", toward_x(2.0)}, {"B", avatar_intent{}}});
  EXPECT_NEAR(w.shared_reserve().share, 300.0 / 700.0, 1e-12);
  EXPECT_NEAR(w.energy("A").refill, 300.0 * 300.0 / 700.0, 1e-9);
  EXPECT_NEAR(w.energy("B").refill, 400.0 * 300.0 / 700.0, 1e-9);
  EXPECT_NEAR(w.shared_reserve().residual(), 0.0, 1e-6);
}

// The books balance to the joule, the shared reserve's and each battery's, through refills that
// overflow, a short reserve, an avatar removed holding a grant, and a policy changed.
TEST(AvatarWorldSharedReserve, TheBooksBalanceToTheJoule) {
  if (!jolt_runs())
    GTEST_SKIP() << "no Jolt backend in this build";
  avatar_world w(1.0 / 120.0, cvc::ariadne::avatar_body{});
  w.set_statics(open_floor());
  avatar_shared_policy p;
  p.capacity = 20000.0;
  p.start = 4000.0;
  p.regen = 500.0;
  w.set_shared_policy(p);
  w.add_avatar("A", at(0.0, 0.0), true);
  w.add_avatar("B", at(0.0, 5.0), true);
  w.add_avatar("C", at(0.0, -5.0), true);
  const auto kept = [&w](const char *pid) {
    const cvc::ariadne::avatar_ledger &b = w.energy(pid).ledger;
    return b.refilled - b.overflow;
  };
  for (int i = 0; i < 1200; ++i) // 10 s: A runs, B walks then stops, C stands
    tick(w, {{"A", toward_x(4.0)}, {"B", toward_x(i < 600 ? 2.0 : 0.0)}, {"C", avatar_intent{}}});
  const double c_kept = kept("C");
  w.refill();
  w.remove_avatar("C"); // holding its grant for this tick
  w.drive("A", toward_x(4.0));
  w.drive("B", avatar_intent{});
  w.step();
  p.capacity = 300.0; // cut below its level, and regaining less than the two ask
  p.regen = 100.0;
  w.set_shared_policy(p);
  for (int i = 0; i < 600; ++i)
    tick(w, {{"A", avatar_intent{}}, {"B", toward_x(4.0)}});
  const cvc::ariadne::avatar_shared_reserve &sr = w.shared_reserve();
  EXPECT_NEAR(sr.residual(), 0.0, 1e-6);
  EXPECT_NEAR(sr.lent, 0.0, 1e-9) << "every grant taken or given back";
  EXPECT_NEAR(sr.ledger.given, kept("A") + kept("B") + c_kept, 1e-6)
      << "what it gave is what the batteries kept";
  EXPECT_LT(sr.share, 1.0) << "it runs short";
  for (const char *pid : {"A", "B"})
    EXPECT_NEAR(w.energy(pid).ledger.residual(w.energy(pid).reserve), 0.0, 1e-6) << pid;
}

// A client predicting its own avatar refills as the relay's shared reserve does: with the relay's
// share each tick, its battery stays with the relay's to the micro-joule; one never told the
// share refills faster than the relay lets it.
TEST(HolonEnergyTest, TheClientRefillsAsTheRelaysSharedReserveDoes) {
  holon_config cfg = physics_config();
  cfg.rules.shared_reserve.capacity = 2000.0;
  cfg.rules.shared_reserve.start = 0.0;
  cfg.rules.shared_reserve.regen = 150.0; // less than one battery asks standing or walking
  holon server(holon_role::server, cfg), client(holon_role::client, cfg),
      untold(holon_role::client, cfg);
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  for (holon *h : {&server, &client, &untold}) {
    h->set_statics(open_floor(), 1);
    h->add_participant("A", h != &server, at(-8.0, 5.0));
  }
  const double dt = server.clock().fixed_dt();
  const auto frame = [&](const avatar_intent &in) {
    for (holon *h : {&server, &client, &untold})
      h->set_intent("A", in);
    server.advance(dt);
    cvc::ariadne::avatar_shared_reserve sr;
    ASSERT_TRUE(server.shared_reserve(sr));
    client.apply_shared_reserve(server.tick(), sr.level, sr.share);
    client.advance(dt);
    untold.advance(dt);
  };
  for (int i = 0; i < 240; ++i) // 2 s running, then 2 s standing
    frame(avatar_intent{vec3{4.0, 0.0, 0.0}});
  for (int i = 0; i < 240; ++i)
    frame(avatar_intent{});
  cvc::ariadne::avatar_shared_reserve sr;
  ASSERT_TRUE(server.shared_reserve(sr));
  EXPECT_LT(sr.share, 1.0) << "the relay's reserve ran short";
  EXPECT_NEAR(reserve(client, "A"), reserve(server, "A"), 1e-6) << "the relay's share, its refill";
  EXPECT_GT(reserve(untold, "A"), reserve(server, "A") + 100.0) << "all it asked, unshared";
  cvc::ariadne::avatar_energy ce;
  ASSERT_TRUE(client.energy("A", ce));
  EXPECT_NEAR(ce.refill, 400.0 * sr.share, 1e-9);
  cvc::ariadne::avatar_shared_reserve csr;
  ASSERT_TRUE(client.shared_reserve(csr));
  EXPECT_NEAR(csr.level, sr.level, 1e-9) << "the relay's level, for its window";
  server.apply_shared_reserve(server.tick() + 5, 0.0, 0.0);
  ASSERT_TRUE(server.shared_reserve(csr));
  EXPECT_NEAR(csr.share, sr.share, 1e-12) << "a server takes none";
}

// ── authority: the server's veto and overrides (§5h propose -> veto -> override) ──

TEST(HolonAuthorityTest, TheVetoCapsSpeedDropsTheVerticalAndRejectsNonFinite) {
  holon_config cfg;
  cfg.rules.policy.max_speed = 3.0;
  holon server(holon_role::server, cfg);
  const double nan = std::nan("");
  avatar_intent fast{vec3{30.0, 40.0, 5.0}};
  fast.yaw = 7.0; // more than a turn
  const avatar_intent a = server.sanitize_intent(fast);
  EXPECT_NEAR(a.move.x, 1.8, 1e-12) << "scaled down to max_speed, direction kept";
  EXPECT_NEAR(a.move.y, 2.4, 1e-12);
  EXPECT_EQ(a.move.z, 0.0) << "avatars walk; gravity owns z";
  EXPECT_NEAR(a.yaw, 7.0 - 2.0 * 3.14159265358979323846, 1e-12) << "wrapped to [-pi, pi]";
  avatar_intent bad{vec3{nan, 1.0, 0.0}};
  bad.yaw = std::numeric_limits<double>::infinity();
  const avatar_intent b = server.sanitize_intent(bad);
  EXPECT_EQ(b.move.x, 0.0);
  EXPECT_EQ(b.move.y, 0.0) << "a non-finite move is no move at all";
  EXPECT_EQ(b.yaw, 0.0);
  const avatar_intent ok{vec3{1.0, 1.0, 0.0}};
  const avatar_intent c = server.sanitize_intent(ok);
  EXPECT_TRUE(c.move.x == 1.0 && c.move.y == 1.0 && c.yaw == 0.0)
      << "an honest intent passes as is";

  // The server integrates the vetoed intent, and counts the veto.
  server.add_participant("A");
  const double dt = server.clock().fixed_dt();
  server.set_intent("A", avatar_intent{vec3{100.0, 0.0, 0.0}});
  for (int i = 0; i < 120; ++i)
    server.advance(dt);
  EXPECT_NEAR(server.state("A").position.x, 3.0, 1e-6) << "1 s at the 3 m/s cap, not 100";
  server.queue_intent("A", bad, server.tick() + 1);
  EXPECT_EQ(server.vetoes(), 2u);
}

// A client that asks for more than the cap predicts with the vetoed intent too, so it still agrees
// with the server: the veto costs an honest client nothing, and a client running a modified
// prediction is simply overruled on reconcile.
TEST(HolonAuthorityTest, AClientPredictsTheVetoedIntent) {
  holon server(holon_role::server);
  holon client(holon_role::client);
  server.add_participant("A");
  client.add_participant("A", true);
  const double dt = server.clock().fixed_dt();
  const avatar_intent greedy{vec3{50.0, 0.0, 0.0}};
  server.set_intent("A", greedy);
  client.set_intent("A", greedy);
  for (int f = 1; f <= 60; ++f) {
    server.advance(dt);
    client.advance(dt);
    client.apply_authoritative("A", server.state("A"), server.tick());
  }
  const vec3 c = client.take_correction("A");
  EXPECT_EQ(c.x, 0.0);
  EXPECT_DOUBLE_EQ(client.state("A").position.x, server.state("A").position.x);
  EXPECT_NEAR(server.state("A").position.x, 0.5 * 4.0, 1e-6) << "0.5 s at the default 4 m/s cap";
}

TEST(HolonAuthorityTest, TheServerTeleportsAnAvatarAndTheClientFollows) {
  holon server(holon_role::server);
  holon client(holon_role::client);
  server.add_participant("A");
  client.add_participant("A", true);
  const double dt = server.clock().fixed_dt();
  server.advance(dt);
  client.advance(dt);
  EXPECT_FALSE(client.override_state("A", at(9.0, 9.0))) << "only the authority overrides";
  ASSERT_TRUE(server.override_state("A", at(6.0, -2.0)));
  EXPECT_FALSE(server.override_state("nobody", at(0.0, 0.0)));
  server.advance(dt);
  client.advance(dt);
  client.apply_authoritative("A", server.state("A"), server.tick());
  EXPECT_DOUBLE_EQ(client.state("A").position.x, 6.0) << "the owner reconciles to the override";
  EXPECT_DOUBLE_EQ(client.state("A").position.y, -2.0);
}

TEST(HolonAuthorityTest, AReMassedAvatarIsHarderToPush) {
  // How far a 70 kg walker shoves a still avatar of mass `kg` in 2 s.
  const auto shove = [](double kg) {
    holon server(holon_role::server, physics_config());
    if (!server.physics())
      return -1.0;
    server.set_statics(room_statics(), 1);
    server.add_participant("A", false, at(-6.0, 5.0));
    server.add_participant("B", false, at(-4.0, 5.0));
    EXPECT_TRUE(server.set_mass("B", kg));
    server.set_intent("A", avatar_intent{vec3{2.0, 0.0, 0.0}});
    run(server, 240);
    return server.state("B").position.x - (-4.0);
  };
  const double light = shove(70.0), heavy = shove(2000.0);
  if (light < 0.0)
    GTEST_SKIP() << "no Jolt backend in this build";
  EXPECT_GT(light, 0.5) << "an equal mass is shoved aside";
  EXPECT_LT(heavy, 0.5 * light) << "a heavy one barely gives way";
  holon client(holon_role::client, physics_config());
  client.add_participant("A", true);
  EXPECT_FALSE(client.set_mass("A", 10.0)) << "only the authority re-masses";
}

// ---- The world's rules, each from its activation tick (ARIADNE_WORLDS.md §3, WD2)

namespace {
cvc::ariadne::section_stamp stamp(std::uint64_t epoch, std::uint64_t rev, std::uint64_t at) {
  cvc::ariadne::section_stamp s;
  s.epoch = epoch, s.rev = rev, s.at = at;
  return s;
}
cvc::ariadne::avatar_policy capped(double max_speed) {
  cvc::ariadne::avatar_policy p;
  p.max_speed = max_speed;
  p.energy.enabled = false; // the push limit only: what the tests below compare is the veto
  return p;
}
} // namespace

// The relay switches on the tick a section names, and an intent sent before the change is held to
// the policy in force at each step: an 8 m/s ask moves at the old 4 m/s cap until the tick, and at
// the new 6 m/s one from it.
TEST(HolonRulesTest, TheServerSwitchesOnTheActivationTick) {
  holon server(holon_role::server);
  server.add_participant("A");
  const double dt = server.clock().fixed_dt();
  server.set_policy(capped(4.0), stamp(1, 1, 0));
  server.set_intent("A", avatar_intent{vec3{8.0, 0.0, 0.0}});
  const std::uint64_t t = server.tick() + 30;
  server.set_policy(capped(6.0), stamp(1, 2, t));
  EXPECT_EQ(server.rules_at(t - 1).policy.max_speed, 4.0);
  EXPECT_EQ(server.rules_at(t).policy.max_speed, 6.0);
  EXPECT_EQ(server.rules().policy.max_speed, 4.0) << "not yet";
  for (int i = 0; i < 59; ++i)
    server.advance(dt);
  // 29 steps at 4 m/s, then 30 at 6 (the tick it names is the 30th step's).
  EXPECT_NEAR(server.state("A").position.x, (29.0 * 4.0 + 30.0 * 6.0) * dt, 1e-9);
  EXPECT_EQ(server.rules().policy.max_speed, 6.0);

  // A tick already passed: from the next one (the authority does not rewind).
  const double before = server.state("A").position.x;
  server.set_policy(capped(1.0), stamp(1, 3, server.tick() - 10));
  server.advance(dt);
  EXPECT_NEAR(server.state("A").position.x - before, 1.0 * dt, 1e-9);
  EXPECT_EQ(server.rules_stamp(cvc::ariadne::rules_section::policy).rev, 3u);
}

// The first version of a section a holon sees, and the first of a new epoch, is in force from the
// start; a later one of the same epoch from its tick.
TEST(HolonRulesTest, AFirstVersionOrANewEpochIsInForceFromTheStart) {
  holon server(holon_role::server);
  const double dt = server.clock().fixed_dt();
  for (int i = 0; i < 500; ++i)
    server.advance(dt);
  server.set_policy(capped(3.0), stamp(11, 5, 400));
  EXPECT_EQ(server.rules_at(0).policy.max_speed, 3.0) << "what came before it is unknown";
  server.set_policy(capped(5.0), stamp(11, 6, 600));
  EXPECT_EQ(server.rules_at(599).policy.max_speed, 3.0);
  EXPECT_EQ(server.rules_at(600).policy.max_speed, 5.0);
  // A restarted relay: its schedule replaces the old one's.
  server.set_policy(capped(2.0), stamp(12, 1, 0));
  EXPECT_EQ(server.rules_at(0).policy.max_speed, 2.0);
  EXPECT_EQ(server.rules_at(700).policy.max_speed, 2.0) << "the old run's change at 600 is gone";
  // Each section is its own: the physics section's first version leaves the policy alone.
  cvc::ariadne::world_physics moon;
  moon.gravity = vec3{0.0, 0.0, -1.62};
  server.set_physics(moon, stamp(12, 1, 0));
  EXPECT_EQ(server.rules().policy.max_speed, 2.0);
  EXPECT_EQ(server.rules().physics.gravity.z, -1.62);
}

namespace {
// A relay and a client six frames apart each way, the client leading by its round trip, walking
// one avatar at 4 m/s under a 4 m/s cap until frame 400. At frame 120 the relay lowers the cap to
// 1.5 m/s from half a second ahead; the client hears of it LEARN frames later. Returns the
// corrections the client took between the change and hearing of it, and after, and how far apart
// the two have the avatar once it stands.
struct policy_change_run {
  double before = -1.0, after = -1.0, apart = -1.0;
  bool skipped = false;
};
policy_change_run run_policy_change(int learn) {
  policy_change_run out;
  holon server(holon_role::server, physics_config());
  holon client(holon_role::client, physics_config());
  if (!server.physics() || !client.physics()) {
    out.skipped = true;
    return out;
  }
  server.set_statics(open_floor(), 1);
  client.set_statics(open_floor(), 1);
  server.add_participant("A", false, at(-80.0, 0.0));
  client.add_participant("A", true, at(-80.0, 0.0));
  server.set_policy(capped(4.0), stamp(7, 1, 0));
  client.set_policy(capped(4.0), stamp(7, 1, 0));
  constexpr int kDelay = 6;
  client.set_lead_ticks(2 * kDelay + 2);
  const double dt = server.clock().fixed_dt();
  struct msg {
    int at;
    avatar_intent in;
    std::uint64_t tick;
    body_state s;
  };
  std::vector<msg> up, down;
  cvc::ariadne::section_stamp slow;
  out.before = out.after = 0.0;
  for (int f = 0; f < 480; ++f) {
    if (f == 10 || f == 400) { // walk, then stand (so the two are compared standing still)
      const avatar_intent walk{vec3{f == 10 ? 4.0 : 0.0, 0.0, 0.0}};
      client.set_intent("A", walk);
      up.push_back({f + kDelay, walk, client.tick() + 1, {}});
    }
    if (f == 120) {
      slow = stamp(7, 2, server.tick() + 60);
      server.set_policy(capped(1.5), slow);
    }
    if (f == 120 + learn)
      client.set_policy(capped(1.5), slow);
    client.advance(dt);
    for (auto it = up.begin(); it != up.end();)
      if (it->at <= f) {
        server.queue_intent("A", it->in, it->tick);
        it = up.erase(it);
      } else {
        ++it;
      }
    server.advance(dt);
    down.push_back({f + kDelay, {}, server.tick(), server.state("A")});
    for (auto it = down.begin(); it != down.end();)
      if (it->at <= f) {
        client.apply_authoritative("A", it->s, it->tick);
        it = down.erase(it);
      } else {
        ++it;
      }
    const vec3 c = client.take_correction("A");
    const double jump = std::fabs(c.x) + std::fabs(c.y) + std::fabs(c.z);
    if (f >= 120 && f < 120 + learn)
      out.before += jump;
    else if (f > 120 + learn + 2 * kDelay)
      out.after += jump;
  }
  out.apart = std::fabs(client.state("A").position.x - server.state("A").position.x);
  return out;
}
} // namespace

// A client that hears of the change before its tick switches on the same tick as the relay: no
// correction at all.
TEST(HolonRulesTest, AClientThatHearsInTimeSwitchesWithTheRelay) {
  const policy_change_run r = run_policy_change(/*learn=*/12);
  if (r.skipped)
    GTEST_SKIP() << "no Jolt backend in this build";
  EXPECT_LT(r.before + r.after, 1e-3) << "it predicted the switch";
  EXPECT_LT(r.apart, 0.05);
}

// One that hears after its tick has been corrected by every sample since (it predicted the old
// cap); hearing of it, it re-runs its prediction from the tick, and agrees from then on.
TEST(HolonRulesTest, AClientThatHearsLateReplaysFromTheActivationTick) {
  const policy_change_run r = run_policy_change(/*learn=*/120);
  if (r.skipped)
    GTEST_SKIP() << "no Jolt backend in this build";
  EXPECT_GT(r.before, 0.1) << "until then the relay's samples kept correcting it";
  EXPECT_LT(r.after, 1e-3) << "after, it predicts what the relay does";
  EXPECT_LT(r.apart, 0.05);
}

// A new archetype body: every avatar's is re-created where it stands, heavier and taller.
TEST(HolonRulesTest, ANewBodyIsMadeWhereTheAvatarStands) {
  holon server(holon_role::server, physics_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(open_floor(), 1);
  server.add_participant("A", false, at(2.0, 3.0));
  run(server, 12);
  cvc::ariadne::avatar_archetype big;
  big.id = "big";
  big.body = cvc::ariadne::avatar_body{140.0, 0.6, 2.0};
  server.set_archetypes({big}, stamp(1, 1, 0));
  EXPECT_EQ(server.body().height, 2.0);
  run(server, 12);
  const body_state s = server.state("A");
  EXPECT_NEAR(s.position.x, 2.0, 1e-3);
  EXPECT_NEAR(s.position.y, 3.0, 1e-3);
  EXPECT_NEAR(s.position.z, 0.0, 0.02) << "it still stands on the floor";
  server.set_intent("A", avatar_intent{vec3{3.0, 0.0, 0.0}});
  run(server, 12); // 100 ms at 840 N: 0.6 m/s for 140 kg
  EXPECT_NEAR(speed(server, "A"), 0.6, 0.06) << "the new body's mass";
}

// Gravity is the physics section's: an avatar dropped from 5 m falls a moon's 0.2 m in half a
// second, not the earth's 1.2.
TEST(HolonRulesTest, GravityIsThePhysicsSections) {
  holon server(holon_role::server, physics_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(open_floor(), 1);
  cvc::ariadne::world_physics moon;
  moon.gravity = vec3{0.0, 0.0, -1.62};
  server.set_physics(moon, stamp(1, 1, 0));
  server.add_participant("A", false, at(0.0, 0.0, 5.0));
  run(server, 60);
  EXPECT_NEAR(server.state("A").position.z, 5.0 - 0.5 * 1.62 * 0.25, 0.02);
}

// ── the room's wind (world_physics' wind, O14) ─────────────────────────────────────────────

// Without physics an avatar is kinematic: it holds its ground in a breeze (its drag under what its
// controller pushes with) and slides downwind in a hurricane, the server and the client's
// prediction alike. (The default person's middle is 0.85 m up, where the wind is 0.70 of its 10 m
// speed; an 840 N walker holds to about 40 m/s there, about 57 m/s at 10 m.)
TEST(HolonTest, KinematicAvatarsHoldInABreezeAndDriftInAGale) {
  auto run = [](double speed) {
    holon_config cfg;
    cfg.rules.physics.wind_speed = speed;
    cfg.rules.physics.wind_dir = 0.0;
    holon server(holon_role::server, cfg);
    holon client(holon_role::client, cfg);
    server.add_participant("A");
    client.add_participant("A", /*local=*/true);
    const double dt = server.clock().fixed_dt();
    for (int i = 0; i < 120; ++i) { // 1 s, standing still
      server.set_intent("A", avatar_intent{});
      client.set_intent("A", avatar_intent{});
      server.advance(dt);
      client.advance(dt);
      client.apply_authoritative("A", server.state("A"), server.tick());
    }
    expect_pos_bit_eq(client.state("A").position, server.state("A").position);
    return server.state("A").position;
  };
  const vec3 breeze = run(9.0), gale = run(90.0);
  std::printf("  standing 1 s: %.3f m in a 9 m/s wind, %.2f m in a 90 m/s one\n", breeze.x, gale.x);
  EXPECT_EQ(breeze.x, 0.0) << "a person holds against a breeze";
  EXPECT_GT(gale.x, 10.0) << "and slides downwind in a hurricane (63 m/s at its middle)";
  EXPECT_NEAR(gale.y, 0.0, 1e-9);
  const cvc::physics::wind_flow w(cvc::algo::wind_state{90.0, 0.0, 0.0});
  const vec3 d = cvc::ariadne::avatar_wind_drift(w, cvc::ariadne::avatar_body{}, 840.0,
                                                 vec3{0.0, 0.0, 0.0}, 0.0);
  EXPECT_GT(d.x, 10.0);
  EXPECT_EQ(cvc::ariadne::avatar_wind_drift(w, cvc::ariadne::avatar_body{}, 1.0e6,
                                            vec3{0.0, 0.0, 0.0}, 0.0)
                .x,
            0.0)
      << "a grip stronger than the wind holds";
}

// With physics the wind is a flow field in the avatars' world: a dynamic avatar standing in a
// gale is pushed past what its walker holds; in a breeze it leans into it and stays put.
TEST(HolonPhysicsTest, TheWindPushesADynamicAvatar) {
  auto stand = [](double speed) -> double {
    holon_config cfg = physics_config();
    cfg.rules.physics.wind_speed = speed;
    holon server(holon_role::server, cfg);
    if (!server.physics())
      return std::nan("");
    server.set_statics(room_statics(), 1);
    server.add_participant("A", false, at(-8.0, 3.0, 0.0)); // clear of the cube
    run(server, 60);                                        // settle
    const double x0 = server.state("A").position.x;
    run(server, 240); // 2 s
    return server.state("A").position.x - x0;
  };
  const double breeze = stand(9.0), gale = stand(75.0); // 53 m/s at its middle: 1450 N > 840 N
  if (std::isnan(breeze))
    GTEST_SKIP() << "no Jolt backend in this build";
  std::printf("  a dynamic avatar standing 2 s: %.3f m in 9 m/s, %.2f m in 75 m/s\n", breeze, gale);
  EXPECT_LT(std::fabs(breeze), 0.05) << "the walker holds against a breeze";
  EXPECT_GT(gale, 1.0) << "a gale pushes it past what the walker holds";
}

// The same world on a client (ARIADNE_WORLDS.md section 18.5, OW5): a vehicle the client shows,
// held in its world as a kinematic box (holon::hold_entity), stops the walk it predicts at the
// box, as the relay's world stops it at the car; a client that does not hold it walks through.
// Only a client with physics holds one, and only a box with a size.
TEST(HolonPhysicsTest, AHeldEntityStopsTheWalkWePredict) {
  holon client(holon_role::client, physics_config());
  holon without(holon_role::client, physics_config());
  if (!client.physics() || !without.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  const std::array<double, 3> humvee{4.5, 2.0, 1.5};
  body_state car;
  car.position = vec3{0.0, 5.0, 0.75}; // across the walk, 5 m off the cube
  holon server(holon_role::server, physics_config());
  EXPECT_FALSE(server.hold_entity(7, humvee, car)) << "the server's vehicles are its world's";
  holon kinematic(holon_role::client);
  EXPECT_FALSE(kinematic.hold_entity(7, humvee, car)) << "no world to hold it in";
  EXPECT_FALSE(client.hold_entity(7, {4.5, 0.0, 1.5}, car)) << "no size";

  for (holon *h : {&client, &without}) {
    h->set_statics(room_statics(), 1);
    h->add_participant("A", true, at(-6.0, 5.0));
  }
  avatar_intent walk;
  walk.move = vec3{2.0, 0.0, 0.0};
  client.set_intent("A", walk);
  without.set_intent("A", walk);
  for (int f = 0; f < 720; ++f) { // 6 s at 2 m/s: 12 m, through where the car stands
    ASSERT_TRUE(client.hold_entity(7, humvee, car)); // the host holds it every frame
    run(client, 1);
    run(without, 1);
  }
  EXPECT_EQ(client.held_entities(), std::vector<std::uint64_t>{7});
  const double face = -0.5 * humvee[0] - 0.5 * client.body().width;
  std::printf("  walked into a held car: stopped at x %.2f (its face at %.2f); unheld, at %.2f\n",
              client.state("A").position.x, face, without.state("A").position.x);
  EXPECT_LT(client.state("A").position.x, face + 0.05) << "stopped at the car";
  EXPECT_GT(client.state("A").position.x, face - 0.5) << "against it";
  EXPECT_GT(without.state("A").position.x, 4.0) << "a client that does not hold it walks through";
  body_state box;
  ASSERT_TRUE(client.held_entity_state(7, box));
  EXPECT_NEAR(box.position.x, 0.0, 1e-6) << "the car is where it was held, not pushed";

  client.release_entity(7);
  EXPECT_TRUE(client.held_entities().empty());
  EXPECT_FALSE(client.held_entity_state(7, box));
  run(client, 720);
  EXPECT_GT(client.state("A").position.x, 4.0) << "released, nothing in the way";
}

// A held vehicle on the move carries on along its velocity through the frame's steps and pushes
// the avatar we predict out of its way, as the relay's car shoves the avatar.
TEST(HolonPhysicsTest, AHeldEntityOnTheMovePushesTheAvatar) {
  holon client(holon_role::client, physics_config());
  if (!client.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  std::vector<cvc::ariadne::avatar_static> floor = room_statics();
  floor.resize(1); // the floor alone, and wider: nothing to pin the avatar against, no edge
  floor[0].half_extents = vec3{50.0, 50.0, 0.1};
  client.set_statics(floor, 1);
  client.add_participant("A", true, at(0.0, 5.0));
  run(client, 30);
  const std::array<double, 3> humvee{4.5, 2.0, 1.5};
  body_state car;
  car.position = vec3{-6.0, 5.0, 0.75};
  car.linear_velocity = vec3{3.0, 0.0, 0.0};
  const double dt = client.clock().fixed_dt();
  // The host holds it each frame where its playout shows it; frames of 2 steps (60 Hz), so the
  // steps between holds carry it on along its velocity.
  for (int f = 0; f < 360; ++f) { // 6 s at 3 m/s: 18 m
    body_state shown = car;
    shown.position = car.position + car.linear_velocity * (2.0 * dt * f);
    ASSERT_TRUE(client.hold_entity(3, humvee, shown));
    client.advance(2.0 * dt);
  }
  body_state box;
  ASSERT_TRUE(client.held_entity_state(3, box));
  std::printf("  a held car at 3 m/s: at x %.2f, the avatar pushed to x %.2f\n", box.position.x,
              client.state("A").position.x);
  EXPECT_GT(box.position.x, 10.0) << "it drove on";
  EXPECT_GT(client.state("A").position.x, 5.0) << "and pushed the avatar along";
  EXPECT_NEAR(client.state("A").position.z, 0.0, 0.1) << "on its feet";
}

namespace {
// A Humvee on the kinematic plant as the relay's world reports it (WorldVehicles::kinematics).
cvc::ariadne::kinematic_drive humvee_drive() {
  cvc::ariadne::kinematic_drive k;
  k.wheelbase = 3.3;
  k.lock = 0.45;
  k.vmax = 9.0;
  k.a_max = 2.4;
  k.rear_x = -1.65;
  k.tick_steps = 7;
  k.nsub = 5;
  k.phase = 3;
  k.max_steer = 0.6;
  k.max_accel = 3.0;
  k.max_decel = 7.0;
  return k;
}

// The relay's vehicle one step on IN (the step, then the driver's command for the next tick).
void relay_step(cvc::ariadne::kinematic_vehicle &v, const cvc::ariadne::kinematic_drive &k,
                const avatar_intent &in, std::uint64_t tick, double dt) {
  cvc::ariadne::kinematic_vehicle_step(v, k, tick, dt);
  holon::drive_envelope env;
  env.max_steer = k.max_steer;
  env.max_accel = k.max_accel;
  env.max_decel = k.max_decel;
  const double speed = v.vx * std::cos(v.box[3]) + v.vy * std::sin(v.box[3]);
  const holon::drive_cmd c =
      holon::drive_command(in, env, speed, static_cast<double>(k.tick_steps) * dt);
  v.steer_cmd = c.steer;
  v.accel_cmd = c.accel;
}
} // namespace

// The vehicle the client drives, predicted (ARIADNE_WORLDS.md section 18.5, OW5b): with its
// numbers (holon::predict_vehicle) the client runs it on its own drive axes as the relay does,
// so the relay's samples agree with what it predicted for their ticks and nothing is corrected.
// When the relay's vehicle is moved by what the client cannot know (another vehicle's push), its
// next sample corrects the prediction, and it agrees again from there.
TEST(HolonVehicleTest, TheVehicleWeDriveIsPredictedAndReconciled) {
  const cvc::ariadne::kinematic_drive k = humvee_drive();
  holon server(holon_role::server);
  server.add_participant("A");
  EXPECT_FALSE(server.predict_vehicle("A", k)) << "the server runs the world's vehicle";
  holon client(holon_role::client);
  client.add_participant("A", true);
  client.add_participant("B", false);
  EXPECT_FALSE(client.predict_vehicle("B", k)) << "a peer";
  EXPECT_FALSE(client.predict_vehicle("A", cvc::ariadne::kinematic_drive{})) << "no numbers";
  EXPECT_FALSE(client.predicts_vehicle("A"));
  ASSERT_TRUE(client.predict_vehicle("A", k));
  EXPECT_TRUE(client.predicts_vehicle("A"));
  EXPECT_TRUE(client.predict_vehicle("A", k)) << "again: a no-op";

  const double dt = client.clock().fixed_dt();
  body_state start;
  start.position = vec3{-40.0, 0.0, 1.2};
  cvc::ariadne::kinematic_vehicle relay = cvc::ariadne::kinematic_vehicle_at(k, start, 1000, dt);
  client.apply_authoritative("A", cvc::ariadne::kinematic_vehicle_state(relay), 1000);
  ASSERT_EQ(client.tick(), 1000u) << "the first sample sets the clock";
  client.take_correction("A");

  const auto axes = [](int step) {
    avatar_intent in;
    in.steer = step >= 200 && step < 400 ? 0.7 : 0.0;
    in.throttle = step < 500 ? 1.0 : 0.0;
    in.brake = step >= 500 ? 0.6 : 0.0;
    return in;
  };
  double corrected = 0.0, worst = 0.0;
  for (int step = 0; step < 600; ++step) {
    const avatar_intent in = axes(step);
    client.set_intent("A", in);
    const std::uint64_t before = client.tick();
    client.advance(dt);
    for (std::uint64_t t = before + 1; t <= client.tick(); ++t)
      relay_step(relay, k, in, t, dt);
    if (client.tick() % 4 == 0) // the relay's samples, every 4 ticks
      client.apply_authoritative("A", cvc::ariadne::kinematic_vehicle_state(relay), client.tick());
    const vec3 c = client.take_correction("A");
    corrected += std::sqrt(cvc::physics::dot(c, c));
    const body_state s = client.state("A");
    worst = std::max(worst, std::hypot(s.position.x - relay.box[0], s.position.y - relay.box[1]));
  }
  std::printf("  predicted: %.6f m from the relay's at worst, %.6f m corrected in all\n", worst,
              corrected);
  EXPECT_LT(worst, 1e-9) << "the same steps";
  EXPECT_EQ(corrected, 0.0) << "nothing to correct";
  EXPECT_GT(std::hypot(relay.box[0] + 40.0, relay.box[1]), 20.0) << "it drove";

  // A push the client cannot know: the relay's vehicle 1.5 m to its left.
  for (double *y : {&relay.ry, &relay.from[1], &relay.to[1], &relay.box[1]})
    *y += 1.5;
  double after = 0.0;
  for (int step = 0; step < 120; ++step) {
    avatar_intent in;
    in.steer = 0.0;
    in.throttle = 0.5;
    in.brake = 0.0;
    client.set_intent("A", in);
    const std::uint64_t before = client.tick();
    client.advance(dt);
    for (std::uint64_t t = before + 1; t <= client.tick(); ++t)
      relay_step(relay, k, in, t, dt);
    if (client.tick() % 4 == 0)
      client.apply_authoritative("A", cvc::ariadne::kinematic_vehicle_state(relay), client.tick());
    const vec3 c = client.take_correction("A");
    after += std::sqrt(cvc::physics::dot(c, c));
    if (step >= 60) {
      const body_state s = client.state("A");
      worst = std::hypot(s.position.x - relay.box[0], s.position.y - relay.box[1]);
    }
  }
  std::printf("  pushed 1.5 m: corrected %.3f m; then %.4f m from the relay's\n", after, worst);
  EXPECT_NEAR(after, 1.5, 0.3) << "the sample corrected it";
  EXPECT_LT(worst, 0.05) << "and it agrees again";
}

namespace {
// A Humvee on the dynamic plant as the relay's world gives a client its numbers.
cvc::ariadne::dynamic_drive humvee_dynamics() {
  const cvc::physics::vehicle_desc d = cvc::physics::vehicle_desc::humvee();
  cvc::ariadne::dynamic_drive k;
  k.preset = "humvee";
  k.mass = d.mass;
  k.max_speed = d.max_speed;
  k.max_accel = d.max_accel;
  k.max_decel = d.max_decel;
  k.max_steer = d.max_steer;
  k.lock = d.max_steer;
  k.vmax = d.max_speed;
  k.a_hold = d.max_decel;
  k.tick_steps = 12;
  k.phase = 3;
  return k;
}

// The relay's vehicle one step at TICK on IN: its step, then the command the relay's drive sets.
void relay_step(cvc::ariadne::dynamic_vehicle &v, cvc::ariadne::dynamic_vehicle_model &m,
                const avatar_intent &in, std::uint64_t tick) {
  m.step(v, tick);
  holon::drive_envelope env;
  env.max_steer = m.drive().max_steer;
  env.max_accel = m.drive().max_accel;
  env.max_decel = m.drive().max_decel;
  const double speed = v.vx * std::cos(v.box[3]) + v.vy * std::sin(v.box[3]);
  const holon::drive_cmd c = holon::drive_command(
      in, env, speed, static_cast<double>(m.drive().tick_steps) * m.fixed_dt());
  v.steer_cmd = c.steer;
  v.accel_cmd = c.accel;
}
} // namespace

// The vehicle the client drives on a dynamic plant, predicted (section 18.5, OW5d): with its
// numbers the client runs the relay's model on its own drive axes, so the relay's samples agree
// with it and nothing is corrected, the yaw rate and steering the samples do not carry included.
// A push it cannot know is corrected at the next sample, and it agrees again from there.
namespace {
// WORLD: the statics and water the client's holon has, and the relay's model runs on (a boat's);
// START_Z: the vehicle's height where it starts; DROVE: how far it goes at least (m).
void predicted_and_reconciled(const cvc::ariadne::dynamic_drive &k,
                              const cvc::ariadne::jolt_vehicle_world *world = nullptr,
                              double start_z = 1.2, double drove = 20.0) {
  holon server(holon_role::server);
  server.add_participant("A");
  EXPECT_FALSE(server.predict_vehicle("A", k)) << "the server runs the world's vehicle";
  holon client(holon_role::client);
  client.add_participant("A", true);
  if (world)
    client.set_statics(world->statics, 1, world->water);
  EXPECT_FALSE(client.predict_vehicle("A", cvc::ariadne::dynamic_drive{})) << "no numbers";
  cvc::ariadne::dynamic_drive unknown = k;
  unknown.preset = "zeppelin";
  EXPECT_FALSE(client.predict_vehicle("A", unknown)) << "a preset this build does not know";
  ASSERT_TRUE(client.predict_vehicle("A", k));
  EXPECT_TRUE(client.predicts_vehicle("A"));
  EXPECT_TRUE(client.predict_vehicle("A", k)) << "again: a no-op";
  cvc::ariadne::kinematic_vehicle not_kinematic;
  EXPECT_FALSE(client.predicted_vehicle("A", not_kinematic));

  const double dt = client.clock().fixed_dt();
  cvc::ariadne::dynamic_vehicle_model truth(k, dt, {}, world);
  body_state start;
  start.position = vec3{-40.0, 0.0, start_z};
  cvc::ariadne::dynamic_vehicle relay = truth.at(start, 1000);
  client.apply_authoritative("A", cvc::ariadne::dynamic_vehicle_state(relay), 1000);
  ASSERT_EQ(client.tick(), 1000u) << "the first sample sets the clock";
  client.take_correction("A");

  const auto axes = [](int step) {
    avatar_intent in;
    in.steer = step >= 200 && step < 400 ? 0.7 : 0.0;
    in.throttle = step < 500 ? 1.0 : 0.0;
    in.brake = step >= 500 ? 0.6 : 0.0;
    return in;
  };
  double corrected = 0.0, worst = 0.0, spin = 0.0;
  for (int step = 0; step < 600; ++step) {
    const avatar_intent in = axes(step);
    client.set_intent("A", in);
    const std::uint64_t before = client.tick();
    client.advance(dt);
    for (std::uint64_t t = before + 1; t <= client.tick(); ++t)
      relay_step(relay, truth, in, t);
    spin = std::max(spin, std::fabs(relay.wz));
    if (client.tick() % 4 == 0) // the relay's samples, every 4 ticks, with no yaw rate
      client.apply_authoritative("A", cvc::ariadne::dynamic_vehicle_state(relay), client.tick());
    const vec3 c = client.take_correction("A");
    corrected += std::sqrt(cvc::physics::dot(c, c));
    const body_state s = client.state("A");
    worst = std::max(worst, std::hypot(s.position.x - relay.box[0], s.position.y - relay.box[1]));
  }
  cvc::ariadne::dynamic_vehicle now;
  ASSERT_TRUE(client.predicted_vehicle("A", now));
  std::printf("  %s predicted: %.6f m from the relay's at worst, %.6f m corrected in all (yaw rate "
              "up to %.2f rad/s)\n",
              k.plant.c_str(), worst, corrected, spin);
  EXPECT_LT(worst, 1e-9) << "the same steps";
  EXPECT_EQ(corrected, 0.0) << "nothing to correct";
  EXPECT_GT(spin, 0.1) << "it turned";
  EXPECT_GT(std::hypot(relay.box[0] + 40.0, relay.box[1]), drove) << "it drove";

  // A push the client cannot know: the relay's vehicle 1.5 m to its left.
  if (std::holds_alternative<cvc::ariadne::jolt_vehicle_saved>(relay.model)) {
    body_state pushed = cvc::ariadne::dynamic_vehicle_state(relay);
    pushed.position.y += 1.5;
    relay = truth.at(pushed, client.tick(), &relay); // its chassis moved, its world kept
  } else {
    std::visit(
        [](auto &m) {
          if constexpr (!std::is_same_v<std::decay_t<decltype(m)>,
                                        cvc::ariadne::jolt_vehicle_saved>)
            m.body.y += 1.5;
        },
        relay.model);
    relay.box[1] += 1.5;
  }
  double after = 0.0;
  for (int step = 0; step < 120; ++step) {
    avatar_intent in;
    in.steer = 0.3;
    in.throttle = 0.5;
    in.brake = 0.0;
    client.set_intent("A", in);
    const std::uint64_t before = client.tick();
    client.advance(dt);
    for (std::uint64_t t = before + 1; t <= client.tick(); ++t)
      relay_step(relay, truth, in, t);
    if (client.tick() % 4 == 0)
      client.apply_authoritative("A", cvc::ariadne::dynamic_vehicle_state(relay), client.tick());
    const vec3 c = client.take_correction("A");
    after += std::sqrt(cvc::physics::dot(c, c));
    if (step >= 60) {
      const body_state s = client.state("A");
      worst = std::hypot(s.position.x - relay.box[0], s.position.y - relay.box[1]);
    }
  }
  std::printf("  %s pushed 1.5 m: corrected %.3f m; then %.4f m from the relay's\n",
              k.plant.c_str(), after, worst);
  EXPECT_NEAR(after, 1.5, 0.3) << "the sample corrected it";
  EXPECT_LT(worst, 0.05) << "and it agrees again";
}
} // namespace

TEST(HolonVehicleTest, TheDynamicVehicleWeDriveIsPredictedAndReconciled) {
  predicted_and_reconciled(humvee_dynamics());
}

// The same on the dynamic4w plant (OW5e): its model carries the suspension (heave, roll, pitch)
// the samples do not, from what was predicted for the sample's tick.
TEST(HolonVehicleTest, TheFourWheelVehicleWeDriveIsPredictedAndReconciled) {
  cvc::ariadne::dynamic_drive k = humvee_dynamics();
  k.plant = "dynamic4w";
  k.ground = 0.0;
  {
    cvc::ariadne::dynamic_vehicle_model m(k, 1.0 / 120.0);
    ASSERT_NE(m.four(), nullptr);
    EXPECT_EQ(m.bike(), nullptr);
    body_state start;
    start.position = vec3{0.0, 0.0, 1.2};
    cvc::ariadne::dynamic_vehicle v = m.at(start, 0);
    EXPECT_TRUE(std::holds_alternative<cvc::physics::dyn_4w_saved>(v.model));
    cvc::ariadne::dynamic_vehicle_model bike(humvee_dynamics(), 1.0 / 120.0);
    EXPECT_THROW(bike.step(v, 1), std::invalid_argument) << "a vehicle of the other plant";
  }
  cvc::ariadne::dynamic_drive other = k;
  other.plant = "dynamicraft";
  EXPECT_FALSE(other.valid()) << "not a plant a client runs";
  predicted_and_reconciled(k);
}

// A sample that carries its vehicle's angular velocity and steering angle (pose_sample::steer,
// OW5n) places the model with them: a client that gets into a vehicle already turning starts with
// its front wheels and yaw rate, not straight and still. One from a relay before it (no steering)
// places it straight.
TEST(HolonVehicleTest, ASampleCarriesTheSteeringToTheModel) {
  for (const char *plant : {"dynamic", "dynamic4w"}) {
    SCOPED_TRACE(plant);
    cvc::ariadne::dynamic_drive k = humvee_dynamics();
    k.plant = plant;
    k.ground = 0.0;
    body_state s;
    s.position = vec3{-40.0, 0.0, 1.2};
    s.linear_velocity = vec3{6.0, 0.0, 0.0};
    s.angular_velocity = vec3{0.0, 0.0, 0.3};
    const auto placed = [&](std::optional<double> steer, double &delta, double &r) {
      holon client(holon_role::client);
      client.add_participant("A", true);
      ASSERT_TRUE(client.predict_vehicle("A", k));
      client.apply_authoritative("A", s, 1000, steer);
      ASSERT_EQ(client.tick(), 1000u) << "placed at the sample's tick, no steps since";
      cvc::ariadne::dynamic_vehicle now;
      ASSERT_TRUE(client.predicted_vehicle("A", now));
      std::visit(
          [&](const auto &m) {
            if constexpr (!std::is_same_v<std::decay_t<decltype(m)>,
                                          cvc::ariadne::jolt_vehicle_saved>) {
              delta = m.body.delta;
              r = m.body.r;
            }
          },
          now.model);
    };
    double delta = -1.0, r = -1.0;
    placed(0.15, delta, r);
    EXPECT_NEAR(delta, 0.15, 1e-12) << "the relay's steering";
    EXPECT_NEAR(r, 0.3, 1e-12) << "and yaw rate";
    placed(std::nullopt, delta, r);
    EXPECT_EQ(delta, 0.0) << "an older relay's: straight";
    EXPECT_EQ(r, 0.0);
  }
}

// A sample that puts the vehicle where it was predicted but turned (OW5r): its place is within
// reconcile_tol, its heading off by more than reconcile_yaw_tol, so the holon places it again
// from the sample, heading and all; before, it kept its own heading, and the vehicle drove off the
// relay's line until its place was off by reconcile_tol. A heading within the tolerance, or a
// tolerance set wide, leaves it as predicted. The same for the speed.
TEST(HolonVehicleTest, AVehicleTurnedOrSpedUpInPlaceIsPlacedAgain) {
  const cvc::ariadne::kinematic_drive k = humvee_drive();
  const double dt = 1.0 / 120.0;
  struct run {
    double yaw_off, speed_off, yaw_tol, speed_tol;
    double heading_after, speed_after; // the predicted vehicle's, right after the sample
  };
  const auto sampled = [&](run &r) {
    cvc::ariadne::holon_config cfg;
    cfg.reconcile_yaw_tol = r.yaw_tol;
    cfg.reconcile_speed_tol = r.speed_tol;
    holon client(holon_role::client, cfg);
    client.add_participant("A", true);
    ASSERT_TRUE(client.predict_vehicle("A", k));
    body_state start;
    start.position = vec3{-40.0, 0.0, 1.2};
    start.linear_velocity = vec3{8.0, 0.0, 0.0};
    cvc::ariadne::kinematic_vehicle relay = cvc::ariadne::kinematic_vehicle_at(k, start, 1000, dt);
    client.apply_authoritative("A", cvc::ariadne::kinematic_vehicle_state(relay), 1000);
    avatar_intent in;
    in.steer = 0.0;
    in.throttle = 0.0;
    in.brake = 0.0;
    client.set_intent("A", in);
    for (int i = 0; i < 8; ++i) {
      const std::uint64_t before = client.tick();
      client.advance(dt);
      for (std::uint64_t t = before + 1; t <= client.tick(); ++t)
        relay_step(relay, k, in, t, dt);
    }
    // The relay's vehicle where the client has it, turned by YAW_OFF and faster by SPEED_OFF.
    body_state s = cvc::ariadne::kinematic_vehicle_state(relay);
    const double yaw = relay.box[3] + r.yaw_off;
    s.rotation = {std::cos(0.5 * yaw), 0.0, 0.0, std::sin(0.5 * yaw)};
    const double v = std::hypot(s.linear_velocity.x, s.linear_velocity.y) + r.speed_off;
    s.linear_velocity = vec3{v * std::cos(yaw), v * std::sin(yaw), 0.0};
    client.apply_authoritative("A", s, client.tick());
    cvc::ariadne::kinematic_vehicle now;
    ASSERT_TRUE(client.predicted_vehicle("A", now));
    r.heading_after = now.box[3];
    r.speed_after = std::hypot(now.vx, now.vy);
  };
  // A turned sample's velocity is turned too (0.4 m/s off at 8 m/s), so the wide run widens both.
  run turned{0.05, 0.0, 0.01, 0.05}, slight{0.005, 0.0, 0.01, 0.05}, wide{0.05, 0.0, 1.0, 10.0};
  run faster{0.0, 0.5, 0.01, 0.05}, barely{0.0, 0.02, 0.01, 0.05};
  for (run *r : {&turned, &slight, &wide, &faster, &barely})
    sampled(*r);
  std::printf("  turned 0.05 rad in place: heading after %.4f (placed again); 0.005: %.4f; with a "
              "1 rad and 10 m/s tolerance: %.4f; 0.5 m/s faster: %.3f m/s\n",
              turned.heading_after, slight.heading_after, wide.heading_after, faster.speed_after);
  EXPECT_NEAR(turned.heading_after, 0.05, 0.002) << "placed again, at the sample's heading";
  EXPECT_NEAR(slight.heading_after, 0.0, 1e-9) << "within the tolerance: as predicted";
  EXPECT_NEAR(wide.heading_after, 0.0, 1e-9) << "a wide tolerance: as before OW5r";
  EXPECT_GT(faster.speed_after, 8.3) << "placed again at the sample's speed";
  EXPECT_LT(barely.speed_after, 8.01) << "within the tolerance: as predicted";
}

// The same on the jolt plant (OW5i): its model is a Jolt vehicle in a world of the client's own
// (here flat ground, as the holon has no statics), and the whole of that world is what a sample
// takes from the prediction for its tick: the wheels, the powertrain, the driver.
// The room's vehicles in the jolt car we drive (OW5o): the client holds one parked 15 m ahead
// (hold_entity), and the car it predicts at full throttle stops at it, as the relay's would; a
// client that does not hold it drives through. The model had no room for a box when it was made
// (nothing was held), so it is made again once, with room; then it keeps the box.
TEST(HolonVehicleTest, TheJoltCarWeDriveMeetsTheRoomsVehicles) {
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt in this build";
  // A dynamic plant's car too (OW5p): its model meets the held vehicle in a world of its own.
  for (const char *plant : {"jolt", "dynamic", "dynamic4w"}) {
    SCOPED_TRACE(plant);
    cvc::ariadne::dynamic_drive k = humvee_dynamics();
    k.plant = plant;
    k.ground = 0.0;
    const std::array<double, 3> humvee{4.5, 2.0, 1.5};
    body_state parked;
    parked.position = vec3{-25.0, 0.0, 0.75};
    double reached[2] = {0.0, 0.0};
    std::uint64_t rebuilds[2] = {0, 0};
    for (int hold = 0; hold < 2; ++hold) {
      holon client(holon_role::client, physics_config());
      if (!client.physics())
        GTEST_SKIP() << "no Jolt backend in this build";
      cvc::ariadne::avatar_static floor; // a 200 m floor, its top at z = 0
      floor.center = vec3{0.0, 0.0, -0.1};
      floor.half_extents = vec3{100.0, 100.0, 0.1};
      floor.ground = true; // a dynamic plant's chassis on it has not hit anything (OW5p)
      client.set_statics({floor}, 1);
      client.add_participant("A", true, at(-40.0, 3.0));
      ASSERT_TRUE(client.predict_vehicle("A", k));
      const double dt = client.clock().fixed_dt();
      cvc::ariadne::dynamic_vehicle_model truth(k, dt);
      body_state start;
      start.position = vec3{-40.0, 0.0, 1.2};
      client.apply_authoritative("A", cvc::ariadne::dynamic_vehicle_state(truth.at(start, 1000)),
                                 1000);
      avatar_intent in;
      in.throttle = 1.0;
      in.steer = 0.0;
      in.brake = 0.0;
      double x = -1e9;
      for (int step = 0; step < 480; ++step) {
        if (hold)
          ASSERT_TRUE(client.hold_entity(9, humvee, parked)); // the host holds it every frame
        client.set_intent("A", in);
        client.advance(dt);
        x = std::max(x, client.state("A").position.x);
      }
      if (hold) {
        const std::vector<cvc::ariadne::vehicle_obstacle> held = client.held_obstacles();
        ASSERT_EQ(held.size(), 1u);
        EXPECT_EQ(held[0].key, 9u);
        EXPECT_NEAR(held[0].half_extents.x, 2.25, 1e-12);
      }
      reached[hold] = x;
      rebuilds[hold] = client.vehicle_rebuilds();
    }
    std::printf("  the %s car we drive got to x %.2f holding the parked one at -25, %.2f without\n",
                plant, reached[1], reached[0]);
    EXPECT_LT(reached[1], -25.0 - 2.25) << "stopped at the parked vehicle's box";
    EXPECT_GT(reached[0], -25.0 + 2.25) << "without it, on through where it stands";
    EXPECT_EQ(rebuilds[1], 1u) << "made again once, with room for it";
    EXPECT_EQ(rebuilds[0], 0u);
  }
}

// The room's avatars in the jolt car we drive (OW5p): a peer stands 15 m ahead, and the car the
// client predicts at full throttle knocks it aside, slowed a little by its 70 kg, as the relay's
// car would be. Aboard a vehicle (set_aboard) its pose is the vehicle's, so the car does not meet
// it; nor does it with no peer there. The peer was there when the model was made, so it has room.
TEST(HolonVehicleTest, TheJoltCarWeDriveMeetsTheRoomsAvatars) {
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt in this build";
  cvc::ariadne::dynamic_drive k = humvee_dynamics();
  k.plant = "jolt";
  k.ground = 0.0;
  body_state stands;
  stands.position = vec3{-25.0, 0.0, 0.0};
  enum { none, peer, aboard };
  double reached[3] = {0.0, 0.0, 0.0};
  std::uint64_t rebuilds[3] = {0, 0, 0};
  for (int run : {none, peer, aboard}) {
    holon client(holon_role::client, physics_config());
    if (!client.physics())
      GTEST_SKIP() << "no Jolt backend in this build";
    cvc::ariadne::avatar_static floor; // a 200 m floor, its top at z = 0
    floor.center = vec3{0.0, 0.0, -0.1};
    floor.half_extents = vec3{100.0, 100.0, 0.1};
    client.set_statics({floor}, 1);
    client.add_participant("A", true);
    if (run != none)
      client.add_participant("B", false, stands);
    if (run == aboard)
      client.set_aboard("B", true);
    ASSERT_TRUE(client.predict_vehicle("A", k));
    const double dt = client.clock().fixed_dt();
    cvc::ariadne::dynamic_vehicle_model truth(k, dt);
    body_state start;
    start.position = vec3{-40.0, 0.0, 1.2};
    client.apply_authoritative("A", cvc::ariadne::dynamic_vehicle_state(truth.at(start, 1000)),
                               1000);
    const std::vector<cvc::ariadne::vehicle_obstacle> held = client.held_obstacles();
    if (run == peer) {
      ASSERT_EQ(held.size(), 1u);
      EXPECT_NEAR(held[0].mass, 70.0, 1e-9);
      EXPECT_NEAR(held[0].half_extents.x, 0.25, 1e-9);
      EXPECT_NEAR(held[0].half_extents.z, 0.85, 1e-9);
      EXPECT_NEAR(held[0].at.position.z, 0.85, 1e-9) << "its box over its feet";
    } else {
      EXPECT_TRUE(held.empty());
    }
    avatar_intent in;
    in.throttle = 1.0;
    in.steer = 0.0;
    in.brake = 0.0;
    for (int step = 0; step < 480; ++step) {
      client.set_intent("A", in);
      client.advance(dt);
    }
    reached[run] = client.state("A").position.x;
    rebuilds[run] = client.vehicle_rebuilds();
  }
  std::printf("  the jolt car we drive got to x %.3f past a peer at -25, %.3f with none, %.3f with "
              "it aboard\n",
              reached[peer], reached[none], reached[aboard]);
  EXPECT_GT(reached[peer], -25.0 + 2.0) << "on past it: 70 kg does not stop a Humvee";
  EXPECT_LT(reached[peer], reached[none] - 0.01) << "but slowed by it";
  EXPECT_EQ(reached[aboard], reached[none]) << "aboard, the car meets the vehicle, not it";
  EXPECT_EQ(rebuilds[peer], 0u) << "it had room";
}

TEST(HolonVehicleTest, TheJoltVehicleWeDriveIsPredictedAndReconciled) {
  cvc::ariadne::dynamic_drive k = humvee_dynamics();
  k.plant = "jolt";
  ASSERT_TRUE(k.valid());
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt in this build";
  {
    cvc::ariadne::dynamic_vehicle_model m(k, 1.0 / 120.0);
    ASSERT_NE(m.jolt(), nullptr);
    EXPECT_EQ(m.bike(), nullptr);
    EXPECT_EQ(m.four(), nullptr);
    EXPECT_FALSE(m.on_ground()) << "flat ground, no statics";
    body_state start;
    start.position = vec3{0.0, 0.0, 1.2};
    cvc::ariadne::dynamic_vehicle v = m.at(start, 0);
    EXPECT_TRUE(std::holds_alternative<cvc::ariadne::jolt_vehicle_saved>(v.model));
    cvc::ariadne::dynamic_vehicle_model bike(humvee_dynamics(), 1.0 / 120.0);
    EXPECT_THROW(bike.step(v, 1), std::invalid_argument) << "a vehicle of the other plant";
    cvc::ariadne::dynamic_vehicle other = bike.at(start, 0);
    EXPECT_THROW(m.step(other, 1), std::invalid_argument) << "and the other way";
  }
  predicted_and_reconciled(k);
}

// The same on the dynamicboat plant (OW5j): its model is the relay's boat plant in a world of the
// client's own with the water (here a still lake 20 m deep over everything), and a sample takes
// the whole of that world as predicted for its tick, the driver's memory with it. Without water
// it is not predicted.
TEST(HolonVehicleTest, TheBoatWeDriveIsPredictedAndReconciled) {
  cvc::ariadne::vehicle_archetype a;
  a.id = "launch";
  a.plant = "dynamicboat";
  a.preset = "launch";
  const cvc::physics::vehicle_desc d = cvc::ariadne::vehicle_desc_of(a);
  cvc::ariadne::dynamic_drive k;
  k.plant = "dynamicboat";
  k.preset = "launch";
  k.mass = d.mass;
  k.max_speed = d.max_speed;
  k.max_accel = d.max_accel;
  k.max_decel = d.max_decel;
  k.max_steer = d.max_steer;
  k.lock = d.max_steer;
  k.vmax = d.max_speed;
  k.a_hold = d.max_decel;
  k.tick_steps = 12;
  k.phase = 3;
  ASSERT_TRUE(k.valid());
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt in this build";
  EXPECT_THROW(cvc::ariadne::dynamic_vehicle_model(k, 1.0 / 120.0), std::invalid_argument)
      << "a boat needs water";
  {
    holon client(holon_role::client);
    client.add_participant("A", true);
    EXPECT_FALSE(client.predict_vehicle("A", k)) << "no water yet";
  }
  cvc::app app;
  auto lake =
      std::make_shared<cvc::volume>(app, cvc::dimension(2, 2, 2), cvc::Float,
                                    cvc::bounding_box(-500.0, -500.0, -20.0, 500.0, 500.0, 0.0));
  lake->fill(1000.0);
  cvc::physics::field water;
  water.kind = cvc::physics::field_kind::fluid;
  water.volume = lake;
  water.drag_coefficient = 1.0;
  water.damping = 1.0e4;
  cvc::ariadne::jolt_vehicle_world world;
  world.water.push_back(water);
  {
    cvc::ariadne::dynamic_vehicle_model m(k, 1.0 / 120.0, {}, &world);
    EXPECT_TRUE(m.is_boat());
    EXPECT_EQ(m.boat(), nullptr) << "on the water at its first sample";
    body_state dry;
    dry.position = vec3{900.0, 0.0, 0.0}; // past the lake
    const cvc::ariadne::dynamic_vehicle off = m.at(dry, 0);
    EXPECT_EQ(m.boat(), nullptr) << "no water there";
    cvc::ariadne::dynamic_vehicle still = off;
    m.step(still, 1);
    EXPECT_EQ(still.box, off.box) << "it waits for a sample on the water";
    body_state afloat;
    cvc::ariadne::dynamic_vehicle v = m.at(afloat, 0);
    ASSERT_NE(m.boat(), nullptr);
    const auto *saved = std::get_if<cvc::ariadne::jolt_vehicle_saved>(&v.model);
    ASSERT_NE(saved, nullptr);
    EXPECT_NE(saved->world, nullptr);
    // A sample's attitude (OW5m: the relay's hull's) puts the hull at it; a sample with a heading
    // alone (a turn about z, an older relay's) keeps the predicted pitch and roll.
    body_state rolled = afloat;
    rolled.rotation = {std::cos(0.05), std::sin(0.05), 0.0, 0.0}; // 0.1 rad about x
    const cvc::ariadne::dynamic_vehicle r = m.at(rolled, 0, &v);
    EXPECT_NEAR(r.roll, 0.1, 1e-6) << "the sample's roll";
    EXPECT_NEAR(r.pitch, 0.0, 1e-6);
    body_state turned = afloat;
    turned.rotation = {std::cos(0.2), 0.0, 0.0, std::sin(0.2)}; // a heading of 0.4 rad alone
    const cvc::ariadne::dynamic_vehicle h = m.at(turned, 0, &r);
    EXPECT_NEAR(h.box[3], 0.4, 1e-6) << "the sample's heading";
    EXPECT_NEAR(h.roll, 0.1, 1e-5) << "the predicted roll";
    cvc::ariadne::dynamic_vehicle_model bike(humvee_dynamics(), 1.0 / 120.0);
    EXPECT_THROW(bike.step(v, 1), std::invalid_argument) << "a vehicle of the other plant";
    cvc::ariadne::dynamic_vehicle wheeled = bike.at(afloat, 0);
    EXPECT_THROW(m.step(wheeled, 1), std::invalid_argument) << "and the other way";
  }
  predicted_and_reconciled(k, &world, 0.0, 8.0); // a launch: 10 m in the 5 s
}

// ── humanoid@1: a G1 in MuJoCo as the avatar (ARIADNE_WORLDS.md section 18.12) ──

namespace {
// The room's rules with humanoid@1 as the person's controller: the G1's box (about its 1.32 m and
// 35 kg), a walk key's 0.8 m/s, and the Menagerie the build's tests read.
holon_config humanoid_config() {
  holon_config cfg = physics_config();
  cfg.mujoco_menagerie = CVC_MUJOCO_MENAGERIE_DIR;
  cvc::ariadne::world_rules &r = cfg.rules;
  r.controllers.push_back(cvc::ariadne::avatar_controller{
      "humanoid@1", "humanoid", 1, {{"max_vx", 1.0}, {"walk_speed", 0.8}}});
  r.archetypes.front().controllers = {"humanoid@1"};
  r.archetypes.front().body = cvc::ariadne::avatar_body{35.0, 0.45, 1.32};
  return cfg;
}
bool humanoid_runs() {
  return cvc::physics::g1_walker::available() && std::string(CVC_MUJOCO_MENAGERIE_DIR) != "";
}
double heading_of(const cvc::physics::quat &q) {
  return std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z));
}
} // namespace

TEST(HolonHumanoidTest, TheRulesTakeHumanoid1WithinThePolicysRange) {
  holon_config cfg = humanoid_config();
  EXPECT_EQ(cvc::ariadne::check_world_rules(cfg.rules), "");
  EXPECT_TRUE(cvc::ariadne::controller_kernel_known("humanoid", 1));
  EXPECT_FALSE(cvc::ariadne::controller_kernel_known("humanoid", 2));
  cfg.rules.controllers.back().params["max_vx"] = 1.5;
  EXPECT_NE(cfg.rules.controllers.back().param("max_vx", 0.0), 1.0);
  EXPECT_NE(cvc::ariadne::check_world_rules(cfg.rules).find("max_vx"), std::string::npos);
  cfg.rules.controllers.back().params["max_vx"] = 0.8;
  cfg.rules.controllers.back().params["k_yaw"] = 0.0;
  EXPECT_NE(cvc::ariadne::check_world_rules(cfg.rules).find("k_yaw"), std::string::npos);
  // walk_policy: 0, unitree_rl_gym's network (the default), or 1, the rough-ground one.
  cfg.rules.controllers.back().params["k_yaw"] = 2.0;
  EXPECT_EQ(cvc::ariadne::avatar_humanoid_of(cfg.rules.controllers.back().params).walk_policy, 0);
  cfg.rules.controllers.back().params["walk_policy"] = 1.0;
  EXPECT_EQ(cvc::ariadne::check_world_rules(cfg.rules), "");
  EXPECT_EQ(cvc::ariadne::avatar_humanoid_of(cfg.rules.controllers.back().params).walk_policy, 1);
  cfg.rules.controllers.back().params["walk_policy"] = 2.0;
  EXPECT_EQ(cvc::ariadne::check_world_rules(cfg.rules), "");
  EXPECT_EQ(cvc::ariadne::avatar_humanoid_of(cfg.rules.controllers.back().params).walk_policy, 2);
  for (const double bad : {3.0, 0.5, -1.0}) {
    cfg.rules.controllers.back().params["walk_policy"] = bad;
    EXPECT_NE(cvc::ariadne::check_world_rules(cfg.rules).find("walk_policy"), std::string::npos)
        << bad;
  }
  // get_up: the seconds a fallen robot tries to get up, 0 to 600.
  cfg.rules.controllers.back().params["walk_policy"] = 0.0;
  EXPECT_EQ(cvc::ariadne::avatar_humanoid_of(cfg.rules.controllers.back().params).get_up, 0.0);
  cfg.rules.controllers.back().params["get_up"] = 20.0;
  EXPECT_EQ(cvc::ariadne::check_world_rules(cfg.rules), "");
  EXPECT_EQ(cvc::ariadne::avatar_humanoid_of(cfg.rules.controllers.back().params).get_up, 20.0);
  cfg.rules.controllers.back().params["get_up"] = -1.0;
  EXPECT_NE(cvc::ariadne::check_world_rules(cfg.rules).find("get_up"), std::string::npos);
}

// mjchar's from_intent: the world's move turned into the robot's heading frame and cut to its
// limits; the turn twice the wrapped error to the intent's facing, cut to max_wz.
TEST(HolonHumanoidTest, AnIntentIsTheWalkersCommand) {
  cvc::ariadne::avatar_humanoid h;
  h.max_vx = 1.0;
  h.max_vy = 0.5;
  avatar_intent in;
  in.move = vec3{0.0, 0.6, 0.0}; // north, for a robot facing north: straight ahead
  in.yaw = 1.5707963267948966;
  vec3 c = cvc::ariadne::humanoid_command(in, 1.5707963267948966, h);
  EXPECT_NEAR(c.x, 0.6, 1e-12);
  EXPECT_NEAR(c.y, 0.0, 1e-12);
  EXPECT_NEAR(c.z, 0.0, 1e-12);
  c = cvc::ariadne::humanoid_command(in, 0.0, h); // facing east: the move is to its left
  EXPECT_NEAR(c.x, 0.0, 1e-12);
  EXPECT_NEAR(c.y, 0.5, 1e-12); // cut to max_vy
  EXPECT_NEAR(c.z, 1.0, 1e-12); // 2 x 1.57, cut to max_wz
  in.yaw = 3.0;
  c = cvc::ariadne::humanoid_command(in, -3.0, h); // 6 rad apart, 0.28 the short way round
  EXPECT_NEAR(c.z, 2.0 * (6.0 - 2.0 * 3.14159265358979323846), 1e-12);
}

TEST(HolonHumanoidTest, AG1WalksWhereItsIntentSays) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  holon server(holon_role::server, humanoid_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(room_statics(), 1);
  const auto t0 = std::chrono::steady_clock::now();
  server.add_participant("A", false, at(4.0, 0.0));
  const double join_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  const cvc::physics::g1_walker *g = server.walker("A");
  ASSERT_NE(g, nullptr) << "humanoid@1's avatar is a robot";
  std::printf("humanoid: the robot joined in %.0f ms (its MJCF parsed and compiled)\n", join_ms);
  run(server, 120); // a second standing
  const body_state s0 = server.state("A");
  EXPECT_NEAR(s0.position.x, 4.0, 0.15);
  EXPECT_NEAR(s0.position.z, 0.0, 1e-5) << "its feet on the robot's floor (Jolt's floats)";
  EXPECT_NEAR(g->time(), 1.0, 0.002) << "the robot's time is the holon's, in 2 ms steps";

  avatar_intent walk;
  walk.move = vec3{0.6, 0.0, 0.0};
  walk.yaw = 0.0;
  server.set_intent("A", walk);
  run(server, 600); // 5 s east
  const body_state s1 = server.state("A");
  const vec3 pelvis = g->pelvis_position();
  std::printf("humanoid: 5 s at 0.6 m/s east: %.3f m east, %.3f m across; box %.4f m from the "
              "pelvis\n",
              s1.position.x - s0.position.x, s1.position.y - s0.position.y,
              std::hypot(s1.position.x - pelvis.x, s1.position.y - pelvis.y));
  EXPECT_GT(s1.position.x - s0.position.x, 2.3); // 3 m less the ramp and the first steps
  EXPECT_LT(s1.position.x - s0.position.x, 3.3);
  EXPECT_LT(std::abs(s1.position.y - s0.position.y), 0.3);
  EXPECT_LT(std::hypot(s1.position.x - pelvis.x, s1.position.y - pelvis.y), 0.05)
      << "the box follows the pelvis";

  walk.move = vec3{0.0, 0.5, 0.0}; // north, facing north
  walk.yaw = 1.5707963267948966;
  server.set_intent("A", walk);
  run(server, 600);
  const body_state s2 = server.state("A");
  std::printf("humanoid: then 5 s at 0.5 m/s north: %.3f m north, heading %.3f rad\n",
              s2.position.y - s1.position.y, g->heading());
  EXPECT_NEAR(g->heading(), 1.5707963267948966, 0.15);
  EXPECT_NEAR(heading_of(s2.rotation), g->heading(), 1e-5) << "the box faces as the robot";
  EXPECT_GT(s2.position.y - s1.position.y, 1.5);
  EXPECT_FALSE(g->fallen());

  // Its joint block: the pelvis over the feet, 29 angles, at the holon's tick; and on the wire.
  cvc::ariadne::humanoid_pose p;
  ASSERT_TRUE(server.humanoid_pose("A", p));
  EXPECT_EQ(p.skeleton, "g1");
  EXPECT_EQ(p.tick, server.tick());
  ASSERT_EQ(p.joints.size(), 29u);
  EXPECT_GT(p.pelvis.z, 0.6);
  EXPECT_LT(p.pelvis.z, 0.85);
  cvc::ariadne::humanoid_pose back;
  const std::string wire = cvc::ariadne::encode_humanoid_pose(p);
  ASSERT_TRUE(cvc::ariadne::decode_humanoid_pose(wire, back));
  for (int i = 0; i < 29; ++i)
    EXPECT_NEAR(back.joints[i], p.joints[i], 1e-4) << cvc::physics::g1_joint_name(i);
  EXPECT_NEAR(back.pelvis.z, p.pelvis.z, 6e-4);
  std::printf("humanoid: joint block %zu bytes\n", wire.size());
}

// The same inputs, the same bits: two server holons walking a G1 the same way end on the same
// robot state (its digest) and the same box.
TEST(HolonHumanoidTest, TwoServersWalkTheSameG1ToTheBit) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  const auto walk = [](holon &h) {
    h.set_statics(room_statics(), 1);
    h.add_participant("A", false, at(4.0, 1.0));
    run(h, 30);
    avatar_intent in;
    in.move = vec3{0.4, 0.3, 0.0};
    in.yaw = 0.6;
    h.set_intent("A", in);
    run(h, 333); // not a whole number of the robot's control periods
  };
  holon a(holon_role::server, humanoid_config()), b(holon_role::server, humanoid_config());
  if (!a.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  walk(a);
  walk(b);
  ASSERT_NE(a.walker("A"), nullptr);
  EXPECT_EQ(a.walker("A")->digest(), b.walker("A")->digest());
  const body_state sa = a.state("A"), sb = b.state("A");
  EXPECT_EQ(std::memcmp(&sa.position, &sb.position, sizeof sa.position), 0);
}

// What a G1's motors draw is its avatar's energy (docs/MUJOCO.md "Energy"): its own ledger lines,
// its power that draw and its distance the pelvis's. Its battery pays the draw, refilled from the
// room's shared reserve at its state's rate (standing, 400 W: more than it draws, so a full
// battery stays full; walking, 300 W: less, so it runs down), and the books balance; with the
// controller's `charge: 0` it is only shown. A robot whose battery runs out stands. A client whose
// box stands in for the robot books nothing.
TEST(HolonHumanoidTest, AG1sMotorsDrawIntoItsLedger) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  using cvc::ariadne::avatar_energy;
  const auto drawn = [](const avatar_energy &e) {
    return e.ledger.robot_motors + e.ledger.robot_copper + e.ledger.robot_idle;
  };
  holon server(holon_role::server, humanoid_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(room_statics(), 1);
  server.add_participant("A", false, at(4.0, 0.0));
  avatar_energy e0, e1, e2;
  ASSERT_TRUE(server.energy("A", e0));
  run(server, 240); // 2 s standing
  ASSERT_TRUE(server.energy("A", e1));
  EXPECT_NEAR(e1.ledger.time, 2.0, 1e-9);
  EXPECT_NEAR(drawn(e1) / e1.ledger.time, 135.0, 5.0) << "a G1 standing";
  EXPECT_NEAR(e1.power, 135.0, 5.0);
  EXPECT_NEAR(e1.robot_mass, server.walker("A")->robot().mass(), 1e-12);
  EXPECT_EQ(e1.reserve, e0.reserve) << "standing, its 400 W refill covers its 135 W draw";
  EXPECT_NEAR(e1.ledger.robot_charged, drawn(e1), 1e-9) << "its battery pays the draw";
  EXPECT_EQ(e1.state, cvc::ariadne::avatar_refill_state::rest);
  EXPECT_NEAR(e1.ledger.residual(e1.reserve), 0.0, 1e-6);
  avatar_intent walk;
  walk.move = vec3{0.8, 0.0, 0.0};
  walk.yaw = 0.0;
  server.set_intent("A", walk);
  run(server, 600); // 5 s at 0.8 m/s
  ASSERT_TRUE(server.energy("A", e2));
  const double t = e2.ledger.time - e1.ledger.time, d = e2.ledger.distance - e1.ledger.distance;
  const double w = (drawn(e2) - drawn(e1)) / t;
  std::printf("humanoid: standing %.1f W; walking 0.8 m/s %.1f W (motors %.1f, copper %.1f, idle "
              "%.1f), %.2f m in 5 s, peak %.0f W, cost of transport %.2f (%.1f kg)\n",
              drawn(e1) / e1.ledger.time, w, (e2.ledger.robot_motors - e1.ledger.robot_motors) / t,
              (e2.ledger.robot_copper - e1.ledger.robot_copper) / t,
              (e2.ledger.robot_idle - e1.ledger.robot_idle) / t, d, e2.ledger.peak_power,
              (drawn(e2) - drawn(e1)) / (e2.robot_mass * 9.80665 * d), e2.robot_mass);
  EXPECT_GT(w, 250.0);
  EXPECT_GT(d, 3.0);
  EXPECT_GE(e2.ledger.peak_power, w);
  EXPECT_EQ(e2.state, cvc::ariadne::avatar_refill_state::walk);
  EXPECT_LT(e2.reserve, e0.reserve) << "walking, it draws more than its 300 W refill";
  EXPECT_NEAR(e2.ledger.residual(e2.reserve), 0.0, 1e-6);
  cvc::ariadne::avatar_shared_reserve room;
  ASSERT_TRUE(server.shared_reserve(room));
  EXPECT_GT(room.ledger.given, 0.0) << "its battery drew on the room's shared reserve";
  EXPECT_NEAR(room.residual(), 0.0, 1e-6);
  // Its state is what it is told: its pelvis surges past 1.05 x its 0.8 m/s within each stride,
  // but it walks on every tick; told 1.0 m/s, it runs.
  for (int i = 0; i < 60; ++i) {
    run(server, 1);
    ASSERT_TRUE(server.energy("A", e2));
    ASSERT_EQ(e2.state, cvc::ariadne::avatar_refill_state::walk) << "tick " << i;
  }
  avatar_intent fast = walk;
  fast.move = vec3{1.0, 0.0, 0.0};
  server.set_intent("A", fast);
  run(server, 2);
  ASSERT_TRUE(server.energy("A", e2));
  EXPECT_EQ(e2.state, cvc::ariadne::avatar_refill_state::run);

  // charge: 0 only shows the draw: the battery is not spent.
  holon_config shown = humanoid_config();
  shown.rules.controllers.back().params["charge"] = 0.0;
  holon free_(holon_role::server, shown);
  free_.set_statics(room_statics(), 1);
  free_.add_participant("A", false, at(4.0, 0.0));
  free_.set_intent("A", walk);
  run(free_, 240);
  avatar_energy f;
  ASSERT_TRUE(free_.energy("A", f));
  EXPECT_EQ(f.reserve, e0.reserve) << "shown, not charged";
  EXPECT_EQ(f.ledger.robot_charged, 0.0);
  EXPECT_GT(drawn(f), 0.0);
  EXPECT_NEAR(f.ledger.residual(f.reserve), 0.0, 1e-6);

  // Charged: the reserve pays the draw, and resting power refills it.
  holon_config cfg = humanoid_config();
  cfg.rules.controllers.back().params["charge"] = 1.0;
  cfg.rules.policy.energy.reserve_max = 1000.0;
  refill_all(cfg.rules.policy.energy, 50.0); // less than it draws standing: it runs down
  holon paid(holon_role::server, cfg);
  paid.set_statics(room_statics(), 1);
  paid.add_participant("A", false, at(4.0, 0.0));
  paid.set_intent("A", walk);
  run(paid, 120);
  avatar_energy c;
  ASSERT_TRUE(paid.energy("A", c));
  EXPECT_NEAR(c.ledger.robot_charged, drawn(c), 1e-9);
  EXPECT_NEAR(c.reserve, 1000.0 + c.ledger.refilled - drawn(c), 1e-6);
  EXPECT_NEAR(c.ledger.residual(c.reserve), 0.0, 1e-6);
  EXPECT_FALSE(paid.walker("A")->standing()) << "walking on its reserve";
  // Its reserve runs out about 3 s on (1000 J at some 270 W net), and a stop finds a calm moment
  // to stand within 5 s: 10 s on it stands, and stays standing (it draws more than the refill).
  run(paid, 1200);
  ASSERT_TRUE(paid.energy("A", c));
  EXPECT_TRUE(c.exhausted);
  EXPECT_EQ(c.reserve, 0.0);
  EXPECT_GT(c.ledger.unpaid, 0.0);
  EXPECT_NEAR(c.ledger.residual(c.reserve), 0.0, 1e-6);
  EXPECT_TRUE(paid.walker("A")->standing()) << "out of reserve, a robot stands";
  EXPECT_FALSE(paid.walker("A")->fallen());

  // A client whose box stands in for the robot: no draw, no spending, the reserve as it was.
  holon client(holon_role::client, humanoid_config());
  client.set_statics(room_statics(), 1);
  client.add_participant("A", true, at(4.0, 0.0));
  ASSERT_EQ(client.walker("A"), nullptr);
  avatar_energy b0, b1;
  ASSERT_TRUE(client.energy("A", b0));
  client.set_intent("A", walk);
  run(client, 360);
  ASSERT_TRUE(client.energy("A", b1));
  EXPECT_EQ(b1.reserve, b0.reserve);
  EXPECT_EQ(b1.power, 0.0);
  EXPECT_EQ(b1.robot_mass, 0.0);
  EXPECT_EQ(b1.ledger.work + b1.ledger.carried, 0.0);
  EXPECT_GT(b1.ledger.distance, 1.0) << "the box still walks";
}

// The run key asks humanoid@1 for its max_vx (1 m/s) in place of its walk_speed (0.8): the G1's
// policy was trained to walk (vx up to 1), so its run is its fastest walk, not a run. What its
// motors draw while it is asked to is its run line, with the metres it went.
TEST(HolonHumanoidTest, AG1sRunIsItsFastestWalkOnTheRunLine) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  using cvc::ariadne::avatar_energy;
  const auto drawn = [](const avatar_energy &e) {
    return e.ledger.robot_motors + e.ledger.robot_copper + e.ledger.robot_idle;
  };
  const holon_config cfg = humanoid_config();
  const cvc::ariadne::avatar_controller &ctl = cfg.rules.controllers.back();
  const double walk_v = cvc::ariadne::controller_walk_speed(ctl);
  const double run_v = cvc::ariadne::controller_run_speed(ctl);
  EXPECT_DOUBLE_EQ(walk_v, 0.8);
  EXPECT_DOUBLE_EQ(run_v, 1.0) << "its max_vx";
  holon server(holon_role::server, cfg);
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(open_floor(), 1);
  server.add_participant("A", false, at(-10.0, 0.0));
  run(server, 120);
  struct pace {
    double watts, per_metre, metres;
  };
  // At V: 2 s to settle into it, then 5 s measured (A0 and A1 the books either side).
  const auto measure = [&](double v, avatar_energy &a0, avatar_energy &a1) {
    avatar_intent in;
    in.move = vec3{v, 0.0, 0.0};
    in.yaw = 0.0;
    server.set_intent("A", in);
    run(server, 240);
    EXPECT_TRUE(server.energy("A", a0));
    run(server, 600);
    EXPECT_TRUE(server.energy("A", a1));
    const double j = drawn(a1) - drawn(a0), d = a1.ledger.distance - a0.ledger.distance;
    return pace{j / (a1.ledger.time - a0.ledger.time), d > 0.0 ? j / d : 0.0, d};
  };
  avatar_energy w0, w1, r0, r1;
  const pace walking = measure(walk_v, w0, w1);
  EXPECT_EQ(w1.ledger.ran, 0.0) << "a walk is not a run";
  EXPECT_EQ(w1.ledger.ran_distance, 0.0);
  const double ran_from = drawn(w1), ran_at = w1.ledger.distance;
  const pace running = measure(run_v, r0, r1);
  EXPECT_NEAR(r1.ledger.ran, drawn(r1) - ran_from, 1e-6) << "all it drew since it was asked to run";
  EXPECT_NEAR(r1.ledger.ran_distance, r1.ledger.distance - ran_at, 1e-9);
  EXPECT_EQ(r1.ledger.work + r1.ledger.carried, 0.0) << "a robot's run is its motors' draw";
  EXPECT_NEAR(r1.ledger.residual(r1.reserve), 0.0, 1e-6);
  EXPECT_FALSE(server.walker("A")->fallen());
  EXPECT_GT(running.metres, walking.metres + 0.5) << "faster";
  EXPECT_GT(running.watts, walking.watts) << "and it draws more";
  std::printf("humanoid (%.1f kg): walking %.1f m/s %.1f W, %.0f J/m (%.2f m in 5 s); its run, "
              "%.1f m/s %.1f W, %.0f J/m (%.2f m in 5 s)\n",
              r1.robot_mass, walk_v, walking.watts, walking.per_metre, walking.metres, run_v,
              running.watts, running.per_metre, running.metres);
}

// A client predicts its humanoid with the walker's box unless it asks for the full model.
TEST(HolonHumanoidTest, AClientPredictsWithTheWalkerUnlessAsked) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  holon_config cfg = humanoid_config();
  holon client(holon_role::client, cfg);
  if (!client.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  client.set_statics(room_statics(), 1);
  client.add_participant("A", true, at(4.0, 0.0));
  EXPECT_EQ(client.walker("A"), nullptr);
  cfg.humanoid_prediction = true;
  holon full(holon_role::client, cfg);
  full.set_statics(room_statics(), 1);
  full.add_participant("A", true, at(4.0, 0.0));
  EXPECT_NE(full.walker("A"), nullptr);
}

// A client predicting its G1 with the full model takes the server's root at a reconcile and keeps
// its gait: its robot is put back as predicted at the server's tick, carried to the server's root
// and replayed, not stood afresh from its keyframe (which would start its stride over).
TEST(HolonHumanoidTest, AReconcileKeepsThePredictedRobotsGait) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  holon_config cfg = humanoid_config();
  cfg.humanoid_prediction = true;
  holon client(holon_role::client, cfg);
  if (!client.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  client.set_statics(room_statics(), 1);
  client.add_participant("A", true, at(4.0, 0.0));
  const cvc::physics::g1_walker *g = client.walker("A");
  ASSERT_NE(g, nullptr);
  avatar_intent walk;
  walk.move = vec3{0.6, 0.0, 0.0};
  walk.yaw = 0.0;
  client.set_intent("A", walk);
  run(client, 240); // 2 s: in its stride
  const std::uint64_t t0 = client.tick();
  const body_state s0 = client.state("A"); // as predicted at t0
  run(client, 12);                         // 0.1 s more predicted, not yet acknowledged
  const std::int64_t steps = g->steps();
  const vec3 pelvis = g->pelvis_position();
  const cvc::physics::g1_joints joints = g->joint_angles();
  const body_state now = client.state("A");

  body_state auth = s0; // the server had it 0.25 m further north at t0
  auth.position.y += 0.25;
  client.apply_authoritative("A", auth, t0);
  g = client.walker("A");
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(g->steps(), steps) << "the robot replayed from t0, not stood afresh";
  EXPECT_NEAR(g->pelvis_position().x, pelvis.x, 0.02);
  EXPECT_NEAR(g->pelvis_position().y, pelvis.y + 0.25, 0.02) << "on the server's root";
  double worst = 0.0;
  const cvc::physics::g1_joints j = g->joint_angles();
  for (std::size_t i = 0; i < j.size(); ++i)
    worst = std::max(worst, std::fabs(j[i] - joints[i]));
  EXPECT_LT(worst, 0.05) << "its stride where it was";
  EXPECT_NEAR(client.state("A").position.y, now.position.y + 0.25, 0.02);

  const double x = client.state("A").position.x;
  run(client, 120);
  EXPECT_FALSE(client.walker("A")->fallen());
  EXPECT_GT(client.state("A").position.x - x, 0.3) << "and it walks on";
}

// A client's G1 against the relay's, over a link (ARIADNE_WORLDS.md section 18.12): 60 s of a
// walk through turns, stops and a fast stretch, the intents 50 ms up to the server and its samples
// 50 ms down (60 a second), the client leading by the round trip. Each sample is checked against
// what the client predicted for its tick (holon::prediction).
//  - Joining as a client does: both start at tick 0 and the first sample seeks the client's clock
//    forward to its lead. Its robot is not stepped through the ticks it skips, so from then on it
//    is that many ticks younger than the relay's at the same tick: another gait phase, which a
//    reconcile (the root only) never mends. So the full model is corrected about as often as the
//    walker's box.
//  - In step: the client runs its lead before the server starts, so no tick is skipped. In the
//    same build its robot is then the relay's step for step: nothing to correct. The box, in step
//    or not, does not sway or step as the robot does and is corrected again and again.
// A client of another build (a browser's wasm against a native relay) goes apart from the relay
// as the floating point does: humanoid_gate_test measures how fast.
namespace {
struct g1_link_run {
  holon::prediction_stats p;
  bool server_fell = false;
  std::uint64_t realigns = 0; // the client's clock seeks (clock_realigns)
};
avatar_intent walk_at(double t) {
  avatar_intent in;
  constexpr double kPi = 3.14159265358979323846;
  in.yaw = 0.0;
  if (t < 3.0) {
  } else if (t < 15.0) {
    in.move = vec3{0.6, 0.0, 0.0};
  } else if (t < 25.0) {
    in.move = vec3{0.0, 0.5, 0.0};
    in.yaw = kPi / 2;
  } else if (t < 30.0) {
    in.yaw = kPi / 2;
  } else if (t < 40.0) {
    in.move = vec3{0.8, 0.0, 0.0};
  } else if (t < 50.0) {
    in.move = vec3{-0.4, -0.4, 0.0};
    in.yaw = -3.0 * kPi / 4;
  } else {
    in.yaw = -3.0 * kPi / 4;
  }
  return in;
}
g1_link_run g1_over_a_link(bool full, bool in_step) {
  g1_link_run r;
  holon_config ccfg = humanoid_config();
  ccfg.humanoid_prediction = full;
  holon server(holon_role::server, humanoid_config());
  holon client(holon_role::client, ccfg);
  if (!server.physics() || !client.physics())
    return r;
  cvc::ariadne::avatar_static slab; // 160 m across, its top at z = 0
  slab.center = vec3{0.0, 0.0, -0.1};
  slab.half_extents = vec3{80.0, 80.0, 0.1};
  slab.ground = true;
  server.set_statics({slab}, 1);
  client.set_statics({slab}, 1);
  server.add_participant("A", false, at(0.0, 0.0));
  client.add_participant("A", true, at(0.0, 0.0));
  constexpr int kDelay = 6;             // ticks each way: 50 ms at 120 Hz
  constexpr int kLead = 2 * kDelay + 2; // the round trip and a tick each side
  client.set_lead_ticks(kLead);
  const double dt = server.clock().fixed_dt();
  struct up_msg {
    int at;
    avatar_intent in;
    std::uint64_t tick;
  };
  std::vector<up_msg> up;
  avatar_intent cur;
  bool first = true;
  const auto intend = [&](double t, int f) { // the client's intent at T, sent up at frame F
    const avatar_intent want = walk_at(t);
    if (first || want.move.x != cur.move.x || want.move.y != cur.move.y || want.yaw != cur.yaw) {
      first = false;
      cur = want;
      client.set_intent("A", cur);
      up.push_back({f + kDelay, cur, client.tick() + 1});
    }
  };
  struct down_msg {
    int at;
    std::uint64_t tick;
    body_state s;
  };
  std::vector<down_msg> down;
  if (in_step) // the client's lead first: its ticks are the server's ticks from the start
    for (int i = 0; i < kLead; ++i) {
      intend(0.0, 0);
      client.advance(dt);
    }
  const int frames = static_cast<int>(std::lround(60.0 / dt));
  for (int f = 0; f < frames; ++f) {
    intend(f * dt, f);
    client.advance(dt);
    for (auto it = up.begin(); it != up.end();)
      if (it->at <= f) {
        server.queue_intent("A", it->in, it->tick);
        it = up.erase(it);
      } else {
        ++it;
      }
    server.advance(dt);
    if (server.tick() % 2 == 0) // the room's 60 Hz pose stream
      down.push_back({f + kDelay, server.tick(), server.state("A")});
    for (auto it = down.begin(); it != down.end();)
      if (it->at <= f) {
        client.apply_authoritative("A", it->s, it->tick);
        it = down.erase(it);
      } else {
        ++it;
      }
    (void)client.take_correction("A");
    if (const cvc::physics::g1_walker *g = server.walker("A"); g && g->fallen())
      r.server_fell = true;
  }
  r.p = client.prediction("A");
  r.realigns = client.clock_realigns();
  return r;
}
double mean_error(const g1_link_run &r) {
  return r.p.checked ? r.p.sum_error / static_cast<double>(r.p.checked) : 0.0;
}
void print_link_run(const char *what, const g1_link_run &r) {
  const double n = static_cast<double>(std::max<std::uint64_t>(1, r.p.checked));
  std::printf("g1 over a 50 ms link, %s: %llu samples checked, %llu corrected (%.1f%%); error "
              "mean %.3f mm, rms %.3f mm, max %.3f mm; %llu clock seeks\n",
              what, static_cast<unsigned long long>(r.p.checked),
              static_cast<unsigned long long>(r.p.corrected), 100.0 * r.p.corrected / n,
              1e3 * mean_error(r), 1e3 * std::sqrt(r.p.sum_sq_error / n), 1e3 * r.p.max_error,
              static_cast<unsigned long long>(r.realigns));
}
} // namespace

TEST(HolonHumanoidTest, AClientsG1AgainstTheRelay) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  const g1_link_run box = g1_over_a_link(false, false);
  if (box.p.checked == 0)
    GTEST_SKIP() << "no Jolt backend in this build";
  const g1_link_run joined = g1_over_a_link(true, false);
  const g1_link_run box_in_step = g1_over_a_link(false, true);
  const g1_link_run in_step = g1_over_a_link(true, true);
  print_link_run("the walker's box, joined", box);
  print_link_run("the full model, joined", joined);
  print_link_run("the walker's box, in step", box_in_step);
  print_link_run("the full model, in step", in_step);
  EXPECT_FALSE(box.server_fell || joined.server_fell || box_in_step.server_fell ||
               in_step.server_fell);
  EXPECT_GT(box.p.checked, 3000u) << "60 s of samples at 60 a second";
  EXPECT_EQ(joined.realigns, 1u) << "joining seeks the client's clock once";
  EXPECT_EQ(in_step.realigns, 0u) << "in step from the start";
  EXPECT_EQ(in_step.p.corrected, 0u) << "the same build predicts its robot step for step";
  EXPECT_LT(in_step.p.max_error, 1e-9);
  EXPECT_GT(joined.p.max_error, 0.01) << "a robot stood up at join walks in another phase";
  EXPECT_GT(box_in_step.p.corrected, 10u) << "the box does not sway as the robot does";
}

// Without the robot's model the avatar walks as walker@1's box, and nothing throws.
TEST(HolonHumanoidTest, WithoutItsModelAHumanoidWalksAsABox) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  holon_config cfg = humanoid_config();
  cfg.mujoco_menagerie = "no-such-menagerie";
  holon server(holon_role::server, cfg);
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  server.set_statics(room_statics(), 1);
  EXPECT_NO_THROW(server.add_participant("A", false, at(4.0, 0.0)));
  EXPECT_EQ(server.walker("A"), nullptr);
  avatar_intent walk;
  walk.move = vec3{0.8, 0.0, 0.0};
  server.set_intent("A", walk);
  run(server, 240);
  EXPECT_GT(server.state("A").position.x, 5.0) << "the box walks";
}

namespace {
// humanoid@1's kernel in an avatar world of its own, and what the tests below put in it.
cvc::ariadne::avatar_humanoid g1_humanoid() {
  cvc::ariadne::avatar_humanoid h;
  h.on = true;
  h.model = std::string(CVC_MUJOCO_MENAGERIE_DIR) + "/unitree_g1/scene.xml";
  return h;
}
cvc::ariadne::avatar_body g1_body() { return cvc::ariadne::avatar_body{35.0, 0.45, 1.32}; }
// A 60 m slab whose top is at z.
cvc::ariadne::avatar_static floor_at(double z) {
  cvc::ariadne::avatar_static g;
  g.center = vec3{0.0, 0.0, z - 0.1};
  g.half_extents = vec3{30.0, 30.0, 0.1};
  g.ground = true;
  return g;
}
avatar_intent toward(double vx, double vy, double yaw) {
  avatar_intent in;
  in.move = vec3{vx, vy, 0.0};
  in.yaw = yaw;
  return in;
}
void drive_for(cvc::ariadne::avatar_world &w, const std::string &pid, const avatar_intent &in,
               int steps) {
  for (int i = 0; i < steps; ++i) {
    w.drive(pid, in);
    w.step();
  }
}
} // namespace

// A flat ground that is not at z = 0: the robot's MuJoCo floor is raised to the feet it is stood
// on, so it stands and walks there (not 1.5 m under the floor, nor over it).
TEST(HolonHumanoidTest, AG1StandsOnTheFloorItIsPlacedOn) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt backend in this build";
  cvc::ariadne::avatar_world w(1.0 / 120.0, g1_body());
  w.set_statics({floor_at(1.5)});
  w.set_humanoid(g1_humanoid());
  w.add_avatar("A", at(2.0, 0.0, 1.5), true);
  const cvc::physics::g1_walker *g = w.walker_of("A");
  ASSERT_NE(g, nullptr);
  EXPECT_DOUBLE_EQ(g->ground_at(2.0, 0.0), 1.5);
  drive_for(w, "A", toward(0.0, 0.0, 0.0), 120);
  EXPECT_FALSE(g->fallen());
  EXPECT_DOUBLE_EQ(w.state("A").position.z, 1.5);
  EXPECT_GT(g->pelvis_position().z - 1.5, 0.6);
  EXPECT_LT(g->pelvis_position().z - 1.5, 0.85);
  drive_for(w, "A", toward(0.5, 0.0, 0.0), 360);
  EXPECT_FALSE(g->fallen());
  EXPECT_GT(w.state("A").position.x, 2.8);
  EXPECT_DOUBLE_EQ(w.state("A").position.z, 1.5);
  // Stood on the floor again elsewhere: the same robot, reset there.
  w.place("A", at(-3.0, 1.0, 1.5));
  EXPECT_EQ(w.walker_of("A"), g);
  EXPECT_NEAR(w.state("A").position.x, -3.0, 0.02);
}

// The room's terrain is the robot's ground: a holon gives its statics' height field to MuJoCo, so
// the G1 walks up a slope with its feet on it.
TEST(HolonHumanoidTest, AG1WalksOnTheRoomsTerrain) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  holon server(holon_role::server, humanoid_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  constexpr int n = 81; // 40 m at 0.5 m, rising 1 in 25 to the east
  std::vector<float> heights(static_cast<std::size_t>(n) * n);
  for (int r = 0; r < n; ++r)
    for (int c = 0; c < n; ++c)
      heights[static_cast<std::size_t>(r) * n + c] = static_cast<float>((-20.0 + 0.5 * c) / 25.0);
  const auto field =
      std::make_shared<const cvc::height_field>(n, n, -20.0, -20.0, 0.5, 0.5, heights);
  auto body = std::make_shared<cvc::physics::body_desc>();
  body->shape = cvc::physics::terrain{field, {}, 0.005};
  body->motion = cvc::physics::motion_type::static_;
  cvc::ariadne::avatar_static terrain;
  terrain.type = cvc::ariadne::avatar_static::kind::body;
  terrain.body = body;
  terrain.ground = true;
  server.set_statics({terrain}, 1);
  server.add_participant("A", false, at(0.0, 0.0, 0.0));
  const cvc::physics::g1_walker *g = server.walker("A");
  ASSERT_NE(g, nullptr);
  EXPECT_NEAR(g->ground_at(3.0, 1.0), field->height(3.0, 1.0), 1e-12)
      << "the robot's ground is the room's terrain";
  run(server, 60);
  server.set_intent("A", toward(0.5, 0.0, 0.0));
  run(server, 720); // 6 s up the slope
  g = server.walker("A");
  const body_state s = server.state("A");
  std::printf("humanoid: 6 s up a 1 in 25 slope: %.3f m east, %.3f m up\n", s.position.x,
              s.position.z);
  EXPECT_FALSE(g->fallen());
  EXPECT_GT(s.position.x, 2.0);
  EXPECT_NEAR(s.position.z, field->height(s.position.x, s.position.y), 1e-9)
      << "its feet on the terrain";
  EXPECT_GT(s.position.z, 0.08);
}

// Two-way contact: a static wall stops a walking G1 (its contact slots carry the wall's box, which
// its own body meets in MuJoCo), where without the wall it walks on past. And what a world tick
// costs, with the wall near and without.
TEST(HolonHumanoidTest, AWallStopsAG1) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt backend in this build";
  const auto walk = [](bool wall) {
    cvc::ariadne::avatar_world w(1.0 / 120.0, g1_body());
    std::vector<cvc::ariadne::avatar_static> statics{floor_at(0.0)};
    if (wall) {
      cvc::ariadne::avatar_static s; // its face at x = 2
      s.center = vec3{2.2, 0.0, 1.0};
      s.half_extents = vec3{0.2, 3.0, 1.0};
      statics.push_back(s);
    }
    w.set_statics(statics);
    w.set_humanoid(g1_humanoid());
    w.add_avatar("A", at(0.0, 0.0, 0.0), true);
    double furthest = 0.0;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 960; ++i) { // 8 s east at 0.6 m/s
      w.drive("A", toward(0.6, 0.0, 0.0));
      w.step();
      furthest = std::max(furthest, w.walker_of("A")->pelvis_position().x);
    }
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return std::make_pair(furthest, ms / 960.0);
  };
  const auto [open, open_ms] = walk(false);
  const auto [walled, walled_ms] = walk(true);
  std::printf("humanoid: 8 s east: %.3f m in the open, %.3f m toward a wall at 2 m; %.3f ms a "
              "world tick in the open, %.3f by the wall\n",
              open, walled, open_ms, walled_ms);
  EXPECT_GT(open, 3.5);
  EXPECT_LT(walled, 2.0 - 0.1) << "the pelvis short of the wall: its body meets it";
}

// Two-way contact: a car (a 1200 kg block sliding on ice at 6 m/s) knocks a standing G1 over and
// goes on, where a kinematic box would have stopped it. It loses more than one robot's momentum
// (35 kg at 6 m/s: 0.18 m/s of its speed): a fallen robot stands again where it fell, at rest and
// still in the car's way, and is hit again.
TEST(HolonHumanoidTest, ACarKnocksAG1Over) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt backend in this build";
  struct outcome {
    double car_speed = 0.0, moved = 0.0;
    bool fell = false;
  };
  const auto hit = [](bool robot) {
    cvc::ariadne::avatar_world w(1.0 / 120.0, g1_body());
    w.set_statics({floor_at(0.0)});
    w.set_humanoid(g1_humanoid());
    w.add_avatar("A", at(0.0, 0.0, 0.0), true);
    if (!robot)
      w.remove_avatar("A");
    drive_for(w, "A", toward(0.0, 0.0, 0.0), robot ? 60 : 0);
    cvc::physics::material ice;
    ice.name = "ice";
    ice.friction = 0.0f;
    cvc::physics::body_desc car;
    car.shape = cvc::physics::box{vec3{1.0, 0.9, 0.6}};
    car.position = vec3{-4.0, 0.0, 0.6};
    car.linear_velocity = vec3{6.0, 0.0, 0.0};
    car.mass = 1200.0;
    car.material = w.world().add_material(ice);
    car.linear_damping = 0.0;
    car.allow_sleeping = false;
    const cvc::physics::body_id id = w.world().add_body(car);
    outcome o;
    double last_time = 0.0;
    for (int i = 0; i < 120; ++i) { // 1 s: the car reaches the robot at about 0.5 s
      if (robot) {
        w.drive("A", toward(0.0, 0.0, 0.0));
        const cvc::physics::g1_walker *g = w.walker_of("A");
        if (g->time() < last_time)
          o.fell = true; // it fell, and stood again where it fell
        last_time = g->time();
        o.moved = std::max(o.moved, g->pelvis_position().x);
      }
      w.step();
    }
    o.car_speed = w.world().state(id).linear_velocity.x;
    return o;
  };
  const outcome alone = hit(false), with = hit(true);
  std::printf("humanoid: the car %.3f m/s alone, %.3f m/s after the G1; the G1 thrown %.3f m%s\n",
              alone.car_speed, with.car_speed, with.moved, with.fell ? ", and fell" : "");
  EXPECT_NEAR(alone.car_speed, 6.0, 0.01);
  EXPECT_LT(with.car_speed, alone.car_speed - 0.05) << "the robot's mass slowed the car";
  EXPECT_GT(with.car_speed, 3.0) << "a 35 kg robot, not a wall";
  EXPECT_TRUE(with.fell || with.moved > 1.0) << "the car knocked it over";
}

// --- contact with the world through the robot's contact slots (docs/MUJOCO.md) -------------------

namespace {
double len3(const vec3 &v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
// What a robot's last drive gave BODY through its slots: the impulse summed into SUM, the largest
// force into PEAK; whether it touched it.
bool touched_body(const cvc::ariadne::avatar_world &w, const std::string &pid, std::uint32_t body,
                  vec3 &sum, double &peak) {
  bool any = false;
  for (const auto &t : w.robot_touches(pid))
    if (t.robot.empty() && t.body == body) {
      sum = sum + t.impulse;
      peak = std::max(peak, t.peak_force);
      any = true;
    }
  return any;
}
} // namespace

// A Jolt vehicle (the Humvee, 5 m/s, coasting in neutral) knocks a standing G1 over: the robot
// meets the chassis in MuJoCo, its own body against the chassis box, and what its contacts gave
// the chassis comes back to it in Jolt (world::add_outside_contact), so the vehicle is slowed by
// the robot's mass and its step reports the touch as a contact. Without the robot the vehicle
// coasts on. A fallen robot stands again where it fell, at rest in the vehicle's way, and is hit
// again (each time it takes up to 35 kg at the vehicle's speed: about 0.07 m/s of it); what it
// stood up inside of it does not meet until they part.
TEST(HolonHumanoidTest, AJoltVehicleKnocksAG1Over) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt backend in this build";
  namespace ph = cvc::physics;
  struct outcome {
    double speed = 0.0, thrown = 0.0, peak = 0.0, mass = 0.0;
    vec3 impulse;
    bool fell = false, reported = false;
  };
  const auto hit = [](bool robot) {
    cvc::ariadne::avatar_world w(1.0 / 120.0, g1_body());
    w.set_statics({floor_at(0.0)});
    w.set_humanoid(g1_humanoid());
    w.add_avatar("A", at(0.0, 0.0, 0.0), true);
    if (!robot)
      w.remove_avatar("A");
    const ph::vehicle_id v = w.world().add_vehicle(ph::vehicle_desc::humvee(), {-14.0, 0.0, 1.4});
    const ph::body_id chassis = w.world().vehicle_state(v).chassis;
    outcome o;
    o.mass = ph::vehicle_desc::humvee().mass;
    bool coasting = false;
    double last_time = 0.0;
    for (int i = 0; i < 720; ++i) { // 6 s: 5 m/s by about 2.5 s, the robot at about 3.6 s
      const double speed = w.world().vehicle_state(v).speed;
      coasting = coasting || speed >= 5.0;
      if (coasting) {
        ph::vehicle_controls c;
        c.neutral = true;
        w.world().set_controls(v, c);
      } else {
        w.world().drive(v, {0.0, 2.0});
      }
      if (robot) {
        w.drive("A", toward(0.0, 0.0, 0.0));
        const ph::g1_walker *g = w.walker_of("A");
        if (g->time() < last_time)
          o.fell = true; // it fell, and stood again where it fell
        last_time = g->time();
        o.thrown = std::max(o.thrown, g->pelvis_position().x);
        touched_body(w, "A", chassis.value, o.impulse, o.peak);
      }
      w.step();
      for (const ph::contact_event &e : w.world().contacts())
        if (e.outside && (e.body_a == chassis || e.body_b == chassis))
          o.reported = true;
    }
    o.speed = w.world().vehicle_state(v).speed;
    return o;
  };
  const outcome alone = hit(false), with = hit(true);
  std::printf(
      "humanoid: a Humvee coasting at 5 m/s: %.4f m/s alone, %.4f m/s after the G1 (%.1f N s "
      "on it, (%.1f, %.1f, %.1f), peak %.0f N); the G1 thrown %.2f m%s\n",
      alone.speed, with.speed, len3(with.impulse), with.impulse.x, with.impulse.y, with.impulse.z,
      with.peak, with.thrown, with.fell ? ", and fell" : "");
  EXPECT_TRUE(with.reported) << "the vehicle's step reports the robot's touch";
  EXPECT_FALSE(alone.reported);
  EXPECT_LT(with.impulse.x, -20.0) << "the robot pushed back on the chassis";
  EXPECT_LT(with.speed, alone.speed - 0.01) << "the robot's mass slowed the vehicle";
  EXPECT_GT(with.speed, 0.6 * alone.speed) << "a 35 kg robot, not a wall";
  EXPECT_TRUE(with.fell || with.thrown > 1.0) << "the vehicle knocked it over";
  EXPECT_GT(with.peak, 200.0);
}

// A walking G1 pushes an 8 kg crate along the floor with its own body: its contacts give the crate
// an impulse east, and the crate moves; the robot keeps its feet.
TEST(HolonHumanoidTest, AG1PushesACrate) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt backend in this build";
  namespace ph = cvc::physics;
  cvc::ariadne::avatar_world w(1.0 / 120.0, g1_body());
  w.set_statics({floor_at(0.0)});
  w.set_humanoid(g1_humanoid());
  w.add_avatar("A", at(0.0, 0.0, 0.0), true);
  drive_for(w, "A", toward(0.0, 0.0, 0.0), 60);
  ph::material wood;
  wood.name = "wood";
  wood.friction = 0.4f;
  ph::body_desc crate;
  crate.shape = ph::box{vec3{0.25, 0.3, 0.25}};
  crate.position = vec3{0.9, 0.0, 0.25};
  crate.mass = 8.0;
  crate.material = w.world().add_material(wood);
  crate.allow_sleeping = false;
  const ph::body_id id = w.world().add_body(crate);
  vec3 impulse;
  double peak = 0.0;
  int touching = 0;
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < 720; ++i) { // 6 s east at 0.4 m/s
    w.drive("A", toward(0.4, 0.0, 0.0));
    if (touched_body(w, "A", id.value, impulse, peak))
      ++touching;
    w.step();
  }
  const double ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() /
      720.0;
  const ph::body_state c = w.world().state(id);
  const ph::g1_walker *g = w.walker_of("A");
  std::printf("humanoid: a G1 pushing an 8 kg crate, 6 s: the crate %.2f m east, the robot %.2f m; "
              "touching %d ticks, %.1f N s east, peak %.0f N; %.3f ms a world tick\n",
              c.position.x - 0.9, g->pelvis_position().x, touching, impulse.x, peak, ms);
  EXPECT_GT(touching, 60);
  EXPECT_GT(impulse.x, 5.0);
  EXPECT_GT(c.position.x, 0.9 + 0.5) << "pushed along";
  EXPECT_GT(g->pelvis_position().x, 0.5);
}

// Two G1s walk into each other: each meets the other's links (their own geoms, with the links'
// apparent masses) and neither passes through; what one's contacts gave the other's links pushes
// those links over its next drive. The pair is resolved once a tick, by whichever drives first.
// Set 0.1 m apart side to side, they may glance off and walk on past each other: passing beside
// is not passing through.
TEST(HolonHumanoidTest, TwoG1sCollide) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt backend in this build";
  cvc::ariadne::avatar_world w(1.0 / 120.0, g1_body());
  w.set_statics({floor_at(0.0)});
  w.set_humanoid(g1_humanoid());
  w.add_avatar("A", at(-1.0, 0.05, 0.0), true);
  body_state west = at(1.0, -0.05, 0.0);
  west.rotation = cvc::physics::quat{0.0, 0.0, 0.0, 1.0}; // facing -x
  w.add_avatar("B", west, true);
  double nearest = 1e9, peak = 0.0;
  int a_touches_b = 0, b_touches_a = 0;
  vec3 on_b;
  bool through = false;
  double beside = -1.0; // how far apart side to side (m) they were when one first passed the other
  for (int i = 0; i < 720; ++i) { // 6 s, each walking at the other at 0.5 m/s
    w.drive("A", toward(0.5, 0.0, 0.0));
    for (const auto &t : w.robot_touches("A"))
      if (t.robot == "B") {
        ++a_touches_b;
        on_b = on_b + t.impulse;
        peak = std::max(peak, t.peak_force);
      }
    w.drive("B", toward(-0.5, 0.0, std::acos(-1.0)));
    for (const auto &t : w.robot_touches("B"))
      if (t.robot == "A")
        ++b_touches_a;
    w.step();
    const vec3 a = w.walker_of("A")->pelvis_position(), b = w.walker_of("B")->pelvis_position();
    nearest = std::min(nearest, std::hypot(b.x - a.x, b.y - a.y));
    if (b.x < a.x) {
      if (beside < 0.0)
        beside = std::abs(b.y - a.y);
      // A G1 is 0.45 m across (Unitree's figure): nearer than that side to side, they overlap.
      through = through || std::abs(b.y - a.y) < 0.45;
    }
  }
  std::printf(
      "humanoid: two G1s walking into each other, 6 s: the pelvises %.3f m apart at the "
      "nearest; A met B's links on %d drives (%.1f N s on B, peak %.0f N), B met A's on %d; "
      "%.3f m apart side to side as they passed (-1: they did not)\n",
      nearest, a_touches_b, len3(on_b), peak, b_touches_a, beside);
  EXPECT_GT(a_touches_b, 5) << "A drives first each tick, so A resolves the pair";
  EXPECT_EQ(b_touches_a, 0) << "once a tick";
  EXPECT_FALSE(through) << "neither walked through the other";
  EXPECT_GT(nearest, 0.2);
  EXPECT_GT(on_b.x, 1.0) << "A pushed B back east, the way B came";
}

namespace {
// Flat ground of two surfaces (1 west of x = 1, 2 from it on), as a terrain body.
std::shared_ptr<const cvc::height_field> asphalt_then_ice() {
  constexpr int n = 81; // 40 m at 0.5 m
  std::vector<float> h(static_cast<std::size_t>(n) * n, 0.0f);
  std::vector<cvc::face_material_t> cells(static_cast<std::size_t>(n - 1) * (n - 1));
  for (int r = 0; r < n - 1; ++r)
    for (int c = 0; c < n - 1; ++c)
      cells[static_cast<std::size_t>(r) * (n - 1) + c] = -20.0 + 0.5 * c >= 1.0 ? 2 : 1;
  return std::make_shared<const cvc::height_field>(n, n, -20.0, -20.0, 0.5, 0.5, std::move(h),
                                                   std::move(cells));
}
cvc::ariadne::avatar_static terrain_static(std::shared_ptr<const cvc::height_field> field) {
  auto body = std::make_shared<cvc::physics::body_desc>();
  body->shape = cvc::physics::terrain{std::move(field), {}, 0.005};
  body->motion = cvc::physics::motion_type::static_;
  cvc::ariadne::avatar_static t;
  t.type = cvc::ariadne::avatar_static::kind::body;
  t.body = body;
  t.ground = true;
  return t;
}
} // namespace

// A wall of the world's statics meets the G1's own body, not its proxy: a building's face (a mesh
// quad, one-sided, facing the robot) stops it with its hands and feet at the face. Its touches name
// the wall (a static's surfaces, `fixed`).
TEST(HolonHumanoidTest, AG1MeetsAMeshWallWithItsBody) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt backend in this build";
  cvc::ariadne::avatar_world w(1.0 / 120.0, g1_body());
  auto face = std::make_shared<cvc::geometry>(); // x = 2, facing -x, 6 m wide, 2.5 m high
  face->points() = {{{2.0, -3.0, 0.0}}, {{2.0, 3.0, 0.0}}, {{2.0, 3.0, 2.5}}, {{2.0, -3.0, 2.5}}};
  face->quads().push_back({{0, 3, 2, 1}});
  auto body = std::make_shared<cvc::physics::body_desc>();
  body->shape = cvc::physics::mesh{face};
  body->motion = cvc::physics::motion_type::static_;
  cvc::ariadne::avatar_static s;
  s.type = cvc::ariadne::avatar_static::kind::body;
  s.body = body;
  w.set_statics({floor_at(0.0), s});
  w.set_humanoid(g1_humanoid());
  w.add_avatar("A", at(0.0, 0.0, 0.0), true);
  double furthest = 0.0, front = -1e9, pressed = 0.0;
  int touching = 0;
  for (int i = 0; i < 960; ++i) { // 8 s east at 0.6 m/s
    w.drive("A", toward(0.6, 0.0, 0.0));
    w.step();
    const cvc::physics::g1_walker &g = *w.walker_of("A");
    furthest = std::max(furthest, g.pelvis_position().x);
    bool met = false;
    for (const auto &t : w.robot_touches("A"))
      if (t.fixed) {
        met = true;
        pressed += t.impulse.x;             // what the robot gave the wall, east
        front = std::max(front, t.point.x); // where it met it
      }
    touching += met ? 1 : 0;
  }
  std::printf("humanoid: 8 s east into a mesh wall at x = 2: the pelvis %.3f m at most; its "
              "contacts with the wall at x <= %.3f m; touching on %d ticks, %.1f N s on it\n",
              furthest, front, touching, pressed);
  EXPECT_GT(touching, 0) << "it met the wall in MuJoCo";
  EXPECT_GT(front, 1.9) << "where it met it";
  EXPECT_LT(front, 2.0 + 0.03) << "it meets the wall at its face";
  EXPECT_GT(pressed, 0.0) << "it pushed the wall east";
  EXPECT_LT(furthest, 2.0);
  EXPECT_GT(furthest, 1.6) << "it walked up to the wall";
}

// A client predicts its own G1 among peers it only follows (kinematic avatars, moved to the
// relay's poses): its robot meets a peer as the relay's does, a dynamic body of the avatar's
// mass, so its walk into the peer stays near the relay's. A kinematic box in the peer's place (how
// a client met its peers before) meets the robot as a wall, and the client's walk parts further
// from the relay's. (The person's own drive holds it where it stands, at the relay too.)
TEST(HolonHumanoidTest, AClientsG1MeetsAPeerAsTheRelayDoes) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt backend in this build";
  cvc::ariadne::avatar_kind person;
  person.body = cvc::ariadne::avatar_body{}; // 70 kg, 0.5 m, 1.7 m
  const int ticks = 600;                     // 5 s, east at 0.5 m/s into a person 1.2 m ahead
  // The relay: the robot and the person, both its own.
  std::vector<cvc::physics::body_state> peer;
  std::vector<vec3> relay;
  {
    cvc::ariadne::avatar_world r(1.0 / 120.0, g1_body());
    r.set_statics({floor_at(0.0)});
    r.set_humanoid(g1_humanoid());
    r.add_avatar("A", at(0.0, 0.0, 0.0), true);
    r.add_avatar("P", at(1.2, 0.0, 0.0), true);
    r.set_kind("P", person);
    for (int i = 0; i < ticks; ++i) {
      r.drive("A", toward(0.5, 0.0, 0.0));
      r.drive("P", toward(0.0, 0.0, 0.0));
      r.step();
      peer.push_back(r.state("P"));
      relay.push_back(r.walker_of("A")->pelvis_position());
    }
  }
  // A client: its robot, and the person where the relay had it each tick.
  const auto client = [&](bool as_avatar) {
    cvc::ariadne::avatar_world c(1.0 / 120.0, g1_body());
    c.set_statics({floor_at(0.0)});
    c.set_humanoid(g1_humanoid());
    c.add_avatar("A", at(0.0, 0.0, 0.0), true);
    const double up = 0.5 * person.body.height;
    if (as_avatar) {
      c.add_avatar("P", at(1.2, 0.0, 0.0), false);
      c.set_kind("P", person);
    }
    double apart = 0.0;
    for (int i = 0; i < ticks; ++i) {
      const cvc::physics::body_state &p = peer[static_cast<std::size_t>(i)];
      if (as_avatar) {
        c.move_kinematic("P", {p.position, p.rotation});
      } else {
        const vec3 half{0.5 * person.body.width, 0.5 * person.body.width, up};
        c.hold_obstacle(1, half, {p.position + vec3{0.0, 0.0, up}, p.rotation});
      }
      c.drive("A", toward(0.5, 0.0, 0.0));
      c.step();
      const vec3 d = c.walker_of("A")->pelvis_position() - relay[static_cast<std::size_t>(i)];
      apart = std::max(apart, std::hypot(d.x, d.y));
    }
    return apart;
  };
  const double followed = client(true), walled = client(false);
  std::printf("humanoid: a client's G1 into a person 5 s: the person %.3f m on at the relay; the "
              "robot %.4f m at most from the relay's (%.4f m meeting a kinematic box there)\n",
              peer.back().position.x - 1.2, followed, walled);
  EXPECT_LT(followed, 0.15) << "the client's robot walks as the relay's";
  EXPECT_LT(followed, 0.75 * walled) << "closer than meeting the person as a wall";
}

// A client's G1 walks into a peer's G1 (another robot, a kinematic avatar on the client, moved
// to the relay's poses) as the relay's does when it meets the peer by its links: the relay's
// joint blocks posed on a stand-in (set_peer_joints). Met as a box of the model's mass instead (as
// a client met a peer robot before), its walk parts further from the relay's. What is compared is
// the meeting, until a quarter second after the relay's robots last touched: after it the two
// walks part as any two walks a step apart do (a foot lands a little elsewhere, and the policy
// answers), by an amount the build's rounding sets (in 6 s, 0.12 m on Windows, 0.39 m on Linux).
// They glance off here; head on, held against each other for seconds, the stand-in does not give
// as the relay's robot does (docs/MUJOCO.md, Not here yet).
TEST(HolonHumanoidTest, AClientsG1MeetsAPeerRobotByItsLinks) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt backend in this build";
  const int ticks = 720; // 6 s, each walking at the other at 0.5 m/s
  body_state west = at(1.0, -0.05, 0.0);
  west.rotation = cvc::physics::quat{0.0, 0.0, 0.0, 1.0}; // facing -x
  // The relay: both robots. B's feet after each tick, and its joint block before it (what A met:
  // A drives first), and the last tick A touched B on.
  std::vector<cvc::physics::body_state> feet;
  std::vector<cvc::ariadne::humanoid_pose> blocks;
  std::vector<vec3> relay;
  int relay_met = 0, relay_last = -1;
  {
    cvc::ariadne::avatar_world r(1.0 / 120.0, g1_body());
    r.set_statics({floor_at(0.0)});
    r.set_humanoid(g1_humanoid());
    r.add_avatar("A", at(-1.0, 0.05, 0.0), true);
    r.add_avatar("B", west, true);
    for (int i = 0; i < ticks; ++i) {
      const cvc::physics::g1_walker &b = *r.walker_of("B");
      cvc::ariadne::humanoid_pose p;
      p.pelvis = b.pelvis_position() - r.state("B").position;
      p.pelvis_rotation = b.pelvis_rotation();
      const cvc::physics::g1_joints q = b.joint_angles();
      p.joints.assign(q.begin(), q.end());
      blocks.push_back(p);
      r.drive("A", toward(0.5, 0.0, 0.0));
      for (const auto &t : r.robot_touches("A"))
        if (t.robot == "B") {
          ++relay_met;
          relay_last = i;
        }
      r.drive("B", toward(-0.5, 0.0, std::acos(-1.0)));
      r.step();
      feet.push_back(r.state("B"));
      relay.push_back(r.walker_of("A")->pelvis_position());
    }
  }
  ASSERT_GE(relay_last, 0) << "the relay's robots met";
  const int meeting = relay_last + 30; // and a quarter second on
  // A client: its robot, and B where the relay had it, with its joints or without. How far its
  // robot was from the relay's at most through the meeting, and in all 6 s.
  struct parted {
    double meeting = 0.0, all = 0.0;
  };
  const auto client = [&](bool joints, int &met) {
    cvc::ariadne::avatar_world c(1.0 / 120.0, g1_body());
    c.set_statics({floor_at(0.0)});
    c.set_humanoid(g1_humanoid());
    c.add_avatar("A", at(-1.0, 0.05, 0.0), true);
    c.add_avatar("B", west, false);
    parted apart;
    met = 0;
    for (int i = 0; i < ticks; ++i) {
      const cvc::physics::body_state &b = feet[static_cast<std::size_t>(i)];
      c.move_kinematic("B", {b.position, b.rotation});
      if (joints)
        c.set_peer_joints("B", blocks[static_cast<std::size_t>(i)]);
      c.drive("A", toward(0.5, 0.0, 0.0));
      for (const auto &t : c.robot_touches("A"))
        met += t.robot == "B" ? 1 : 0;
      c.step();
      const vec3 d = c.walker_of("A")->pelvis_position() - relay[static_cast<std::size_t>(i)];
      const double off = std::hypot(d.x, d.y);
      if (i <= meeting)
        apart.meeting = std::max(apart.meeting, off);
      apart.all = std::max(apart.all, off);
    }
    return apart;
  };
  int linked_met = 0, boxed_met = 0;
  const parted linked = client(true, linked_met), boxed = client(false, boxed_met);
  std::printf("humanoid: a client's G1 into a peer's G1: the robot %.4f m at most from the "
              "relay's through the meeting (%.2f s) meeting its links (on %d drives; the relay's "
              "on %d), %.4f m meeting its box; in all 6 s, %.4f m and %.4f m\n",
              linked.meeting, (meeting + 1) / 120.0, linked_met, relay_met, boxed.meeting,
              linked.all, boxed.all);
  EXPECT_GT(linked_met, 0) << "it met the peer's links";
  EXPECT_LT(linked.meeting, 0.05) << "the client's robot meets the peer as the relay's does";
  EXPECT_LT(linked.meeting, 0.25 * boxed.meeting) << "nearer the relay's than meeting a box";
}

// The robot's ground friction is the world's materials: its terrain's surfaces named, each cell
// slides on the friction its material has now (a rain's wetness too), and a G1 walking from
// asphalt onto ice slips there.
TEST(HolonHumanoidTest, AG1SlipsOnTheIceItsWorldNames) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt backend in this build";
  namespace ph = cvc::physics;
  const auto field = asphalt_then_ice();
  struct outcome {
    double reached = 0.0;
    bool fell = false;
    std::vector<double> table, wet;
  };
  const auto walk = [&field](bool ice) {
    cvc::ariadne::avatar_world w(1.0 / 120.0, g1_body());
    ph::material asphalt, east;
    asphalt.name = "asphalt";
    asphalt.friction = 0.9f;
    east.name = ice ? "ice" : "asphalt east";
    east.friction = ice ? 0.08f : 0.9f;
    const ph::material_id a = w.world().add_material(asphalt);
    const ph::material_id e = w.world().add_material(east);
    cvc::ariadne::avatar_static t = terrain_static(field); // its cells' surfaces in this world
    auto body = std::make_shared<ph::body_desc>(*t.body);
    std::get<ph::terrain>(body->shape).materials = {0, a, e};
    t.body = body;
    w.set_statics({t});
    cvc::ariadne::avatar_humanoid h = g1_humanoid();
    h.terrain = field;
    h.terrain_surfaces = {"", "asphalt", east.name};
    w.set_humanoid(h);
    w.add_avatar("A", at(-0.5, 0.0, 0.0), true);
    outcome o;
    w.drive("A", toward(0.0, 0.0, 0.0));
    w.step();
    o.table = w.walker_of("A")->robot().ground_friction();
    ph::material wet = east;
    wet.friction = east.friction * 0.5f;
    w.world().set_material(e, wet);
    w.drive("A", toward(0.0, 0.0, 0.0));
    w.step();
    o.wet = w.walker_of("A")->robot().ground_friction();
    w.world().set_material(e, east);
    double last_time = 0.0;
    for (int i = 0; i < 840; ++i) { // 7 s east at 0.5 m/s
      w.drive("A", toward(0.5, 0.0, 0.0));
      const ph::g1_walker *g = w.walker_of("A");
      if (g->time() < last_time)
        o.fell = true;
      last_time = g->time();
      if (!o.fell)
        o.reached = std::max(o.reached, g->pelvis_position().x);
      w.step();
    }
    return o;
  };
  const outcome dry = walk(false), icy = walk(true);
  std::printf("humanoid: 7 s east from asphalt: %.2f m%s on asphalt all the way, %.2f m%s onto "
              "ice at x = 1\n",
              dry.reached, dry.fell ? " (fell)" : "", icy.reached, icy.fell ? " (fell)" : "");
  ASSERT_EQ(icy.table.size(), 3u);
  EXPECT_TRUE(std::isnan(icy.table[0])) << "surface 0, the default: the model's own";
  EXPECT_NEAR(icy.table[1], 0.9, 1e-6);
  EXPECT_NEAR(icy.table[2], 0.08, 1e-6);
  ASSERT_EQ(icy.wet.size(), 3u);
  EXPECT_NEAR(icy.wet[2], 0.04, 1e-6) << "the material's friction now";
  EXPECT_FALSE(dry.fell);
  EXPECT_GT(dry.reached, 2.5);
  EXPECT_TRUE(icy.fell || icy.reached < dry.reached - 0.3) << "it slipped on the ice";
}

// A holon gives its robots the terrain's surfaces: a terrain body of the room's statics whose
// material is ice slides the robot's feet on ice.
TEST(HolonHumanoidTest, AHolonGivesItsRobotsTheTerrainsMaterials) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  holon server(holon_role::server, humanoid_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  constexpr int n = 41;
  const auto field = std::make_shared<const cvc::height_field>(
      n, n, -10.0, -10.0, 0.5, 0.5, std::vector<float>(static_cast<std::size_t>(n) * n, 0.0f));
  cvc::ariadne::avatar_static t = terrain_static(field);
  auto ice = std::make_shared<cvc::physics::material>();
  ice->name = "ice";
  ice->friction = 0.08f;
  t.material = ice;
  server.set_statics({t}, 1);
  server.add_participant("A", false, at(0.0, 0.0, 0.0));
  run(server, 2);
  const cvc::physics::g1_walker *g = server.walker("A");
  ASSERT_NE(g, nullptr);
  const std::vector<double> &mu = g->robot().ground_friction();
  ASSERT_EQ(mu.size(), 1u) << "one surface, the body's own";
  EXPECT_NEAR(mu[0], 0.08, 1e-6);
  EXPECT_NEAR(g->robot().ground_friction_at(3.0, 2.0), 0.08, 1e-6);
}

// Where a host finds the robot's model: its own setting, else CVC_MUJOCO_MENAGERIE, else the
// Menagerie installed beside the program (none beside a test binary).
TEST(HolonHumanoidTest, AHostFindsTheMenagerie) {
  const char *e = std::getenv("CVC_MUJOCO_MENAGERIE");
  const std::string was = e ? e : "";
  const auto set = [](const char *v) {
#ifdef _WIN32
    _putenv_s("CVC_MUJOCO_MENAGERIE", v ? v : "");
#else
    if (v)
      setenv("CVC_MUJOCO_MENAGERIE", v, 1);
    else
      unsetenv("CVC_MUJOCO_MENAGERIE");
#endif
  };
  set("from-the-environment");
  EXPECT_EQ(cvc::ariadne::find_mujoco_menagerie("the-hosts-own"), "the-hosts-own");
  EXPECT_EQ(cvc::ariadne::find_mujoco_menagerie(), "from-the-environment");
  set(nullptr);
  EXPECT_EQ(cvc::ariadne::find_mujoco_menagerie(), "");
  set(e ? was.c_str() : nullptr);
}

// AN AVATAR OF ITS OWN KIND: one robot among boxes in an avatar world. Its kind is its own: the
// world's robot settings, on or off, leave it as it is, and back to the world's kind it is a box.
TEST(HolonHumanoidTest, AnAvatarWorldHasARobotAmongItsBoxes) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt backend in this build";
  cvc::ariadne::avatar_world w(1.0 / 120.0, cvc::ariadne::avatar_body{});
  w.set_statics({floor_at(0.0)});
  w.add_avatar("A", at(0.0, 0.0, 0.0), true);
  w.add_avatar("B", at(3.0, 0.0, 0.0), true);
  cvc::ariadne::avatar_kind g1;
  g1.body = g1_body();
  g1.humanoid = g1_humanoid();
  w.set_kind("B", g1);
  EXPECT_FALSE(w.has_own_kind("A"));
  EXPECT_TRUE(w.has_own_kind("B"));
  EXPECT_EQ(w.walker_of("A"), nullptr) << "A is the world's kind: a box";
  const cvc::physics::g1_walker *g = w.walker_of("B");
  ASSERT_NE(g, nullptr) << "B is a G1";
  EXPECT_DOUBLE_EQ(w.kind_of("B").body.height, 1.32);
  EXPECT_DOUBLE_EQ(w.kind_of("A").body.height, cvc::ariadne::avatar_body{}.height);
  EXPECT_NEAR(w.state("B").position.x, 3.0, 0.02) << "a robot where it stood";
  for (int i = 0; i < 240; ++i) { // 2 s, both walking east
    w.drive("A", toward(1.0, 0.0, 0.0));
    w.drive("B", toward(0.5, 0.0, 0.0));
    w.step();
  }
  EXPECT_GT(w.state("A").position.x, 1.5) << "the box walks";
  EXPECT_GT(w.state("B").position.x, 3.4) << "and so does the robot";
  EXPECT_FALSE(g->fallen());
  w.set_humanoid(g1_humanoid()); // the world's robot: A is one now, and B is as it was
  EXPECT_NE(w.walker_of("A"), nullptr);
  EXPECT_EQ(w.walker_of("B"), g);
  w.set_humanoid(cvc::ariadne::avatar_humanoid{});
  EXPECT_EQ(w.walker_of("A"), nullptr);
  EXPECT_EQ(w.walker_of("B"), g) << "the world's setting leaves B's own kind alone";
  w.set_body(cvc::ariadne::avatar_body{80.0, 0.5, 1.8});
  EXPECT_DOUBLE_EQ(w.kind_of("B").body.mass, 35.0);
  const double x = w.state("B").position.x;
  w.clear_kind("B");
  EXPECT_EQ(w.walker_of("B"), nullptr) << "the world's kind again: a box";
  EXPECT_DOUBLE_EQ(w.kind_of("B").body.height, 1.8);
  EXPECT_NEAR(w.state("B").position.x, x, 0.05) << "at the robot's feet";
  EXPECT_THROW(w.set_kind("nobody", g1), std::out_of_range);
}

namespace {
// The room's person, and a G1 beside it (section 18.12): every avatar is the person until its
// participant picks the G1.
holon_config people_and_g1_config() {
  holon_config cfg = physics_config();
  cfg.mujoco_menagerie = CVC_MUJOCO_MENAGERIE_DIR;
  cvc::ariadne::world_rules &r = cfg.rules;
  r.controllers.push_back(cvc::ariadne::avatar_controller{
      "humanoid@1", "humanoid", 1, {{"max_vx", 1.0}, {"walk_speed", 0.8}}});
  cvc::ariadne::avatar_archetype g1;
  g1.id = "g1";
  g1.body = cvc::ariadne::avatar_body{35.0, 0.45, 1.32};
  g1.controllers = {"humanoid@1"};
  r.archetypes.push_back(g1);
  return cfg;
}
} // namespace

// A participant picks the G1 (the Body picker): its avatar is a robot where it stands, with the
// G1's body and controller, while the others walk on as people; and the person again, a box.
TEST(HolonHumanoidTest, AParticipantPicksTheG1AmongPeople) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  holon server(holon_role::server, people_and_g1_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  ASSERT_EQ(cvc::ariadne::check_world_rules(server.rules()), "");
  server.set_statics(room_statics(), 1);
  server.add_participant("A", false, at(4.0, 0.0));
  server.add_participant("B", false, at(-4.0, 0.0));
  EXPECT_EQ(server.walker("A"), nullptr) << "the room's person is walker@2's box";
  EXPECT_EQ(server.walker("B"), nullptr);
  std::string why;
  EXPECT_FALSE(server.set_archetype("B", "dragon", &why));
  EXPECT_NE(why.find("no avatar archetype 'dragon'"), std::string::npos) << why;
  ASSERT_TRUE(server.set_archetype("B", "g1", &why)) << why;
  EXPECT_EQ(server.archetype_of("B"), "g1");
  EXPECT_EQ(server.walker("A"), nullptr) << "A is still a person";
  ASSERT_NE(server.walker("B"), nullptr) << "B is a G1";
  EXPECT_NEAR(server.state("B").position.x, -4.0, 0.02) << "where it stood";
  EXPECT_DOUBLE_EQ(server.avatar_body_of("B").mass, 35.0);
  EXPECT_DOUBLE_EQ(server.avatar_body_of("A").mass, server.body().mass);
  EXPECT_EQ(server.controller_of("B").id, "humanoid@1");
  EXPECT_EQ(server.controller_of("A").id, "walker@2");
  EXPECT_EQ(server.controller().id, "walker@2") << "the room's person is the person still";
  cvc::ariadne::humanoid_pose pose;
  EXPECT_TRUE(server.humanoid_pose("B", pose));
  EXPECT_FALSE(server.humanoid_pose("A", pose)) << "a person has no joints";
  run(server, 60);
  server.set_intent("A", toward(1.0, 0.0, 0.0));
  server.set_intent("B", toward(0.5, 0.0, 0.0));
  run(server, 240); // 2 s
  const body_state a = server.state("A"), b = server.state("B");
  std::printf("humanoid: a G1 among people, 2 s: the person %.3f m, the G1 %.3f m\n",
              a.position.x - 4.0, b.position.x + 4.0);
  EXPECT_GT(a.position.x, 5.5) << "A walks as a person";
  EXPECT_GT(b.position.x, -3.6) << "B walks as the G1";
  ASSERT_NE(server.walker("B"), nullptr);
  EXPECT_FALSE(server.walker("B")->fallen());
  // A change of the rules (each re-applies every avatar's kind): B stays the G1 it is.
  const cvc::physics::g1_walker *g = server.walker("B");
  cvc::ariadne::avatar_policy p = server.rules().policy;
  p.max_speed = 3.5;
  server.set_policy(p, cvc::ariadne::section_stamp{1, 1, 0});
  run(server, 1);
  EXPECT_EQ(server.rules().policy.max_speed, 3.5);
  EXPECT_EQ(server.walker("B"), g);
  // The person again: the box, at the robot's feet.
  ASSERT_TRUE(server.set_archetype("B", "", &why)) << why;
  EXPECT_EQ(server.walker("B"), nullptr);
  EXPECT_NEAR(server.state("B").position.x, b.position.x, 0.3);
  EXPECT_DOUBLE_EQ(server.avatar_body_of("B").mass, server.body().mass);
}

// A client takes its participants' persons as the server ruled (client_pump reads
// archetype_status): its prediction runs its own pick's body and controller, and a peer's box is
// its pick's.
TEST(HolonHumanoidTest, AClientTakesItsPickAsTheServerRuled) {
  holon client(holon_role::client, people_and_g1_config());
  if (!client.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  client.set_statics(room_statics(), 1);
  client.add_participant("A", true, at(4.0, 0.0));
  client.add_participant("B", false, at(-4.0, 0.0));
  std::string why;
  EXPECT_FALSE(client.set_archetype("A", "g1", &why)) << "the server's to set";
  EXPECT_TRUE(client.take_archetype("A", "g1"));
  EXPECT_TRUE(client.take_archetype("B", "g1"));
  EXPECT_FALSE(client.take_archetype("C", "g1")) << "no such participant";
  EXPECT_EQ(client.archetype_of("A"), "g1");
  EXPECT_DOUBLE_EQ(client.avatar_body_of("A").height, 1.32);
  EXPECT_DOUBLE_EQ(client.avatar_body_of("B").height, 1.32);
  EXPECT_EQ(client.controller_of("A").id, "humanoid@1");
  EXPECT_EQ(client.walker("A"), nullptr) << "predicted with the walker unless asked";
  // The walk keys ask for the G1's walk_speed; the local avatar walks at it.
  client.set_intent("A", toward(client.controller_of("A").param("walk_speed", 0.0), 0.0, 0.0));
  run(client, 240);
  EXPECT_GT(client.state("A").position.x, 5.0);
  EXPECT_TRUE(client.take_archetype("A", ""));
  EXPECT_DOUBLE_EQ(client.avatar_body_of("A").height, client.body().height) << "the person again";
  holon server(holon_role::server, people_and_g1_config());
  EXPECT_FALSE(server.take_archetype("A", "g1")) << "a server rules; it does not take";
}

// A client from before the per-person pick (it takes the rules, humanoid@1 and all, but never the
// relay's ruling) whose participant picks the G1 in its Body picker: the relay makes it a robot,
// and the client, predicting the person at the person's walk speed, is pulled back onto its robot
// at each authoritative pose. It runs ahead of its robot by a few centimetres and no further; a
// client of this build, which takes the ruling, predicts at the G1's walk speed.
TEST(HolonHumanoidTest, AnOlderClientThatPicksTheG1IsPulledOntoItsRobot) {
  if (!humanoid_runs())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  holon server(holon_role::server, people_and_g1_config());
  holon older(holon_role::client, people_and_g1_config());
  holon newer(holon_role::client, people_and_g1_config());
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  for (holon *h : {&server, &older, &newer})
    h->set_statics(room_statics(), 1);
  server.add_participant("O", false, at(4.0, 0.0));
  server.add_participant("N", false, at(-4.0, 0.0));
  older.add_participant("O", true, at(4.0, 0.0));
  older.add_participant("N", false, at(-4.0, 0.0));
  newer.add_participant("N", true, at(-4.0, 0.0));
  newer.add_participant("O", false, at(4.0, 0.0));
  std::string why;
  ASSERT_TRUE(server.set_archetype("O", "g1", &why)) << why;
  ASSERT_TRUE(server.set_archetype("N", "g1", &why)) << why;
  ASSERT_TRUE(newer.take_archetype("N", "g1"));
  ASSERT_TRUE(newer.take_archetype("O", "g1"));
  EXPECT_DOUBLE_EQ(older.avatar_body_of("O").height, older.body().height)
      << "to the older client it is the room's person, a box";
  // Each walks east at its walk keys' speed: the person's for the older client, the G1's for this
  // build's. Each client gets its own avatar's authoritative pose 50 ms late (6 ticks).
  const double dt = server.clock().fixed_dt();
  const avatar_intent o_walk = toward(older.controller_of("O").param("walk_speed", 2.0), 0.0, 0.0);
  const avatar_intent n_walk = toward(newer.controller_of("N").param("walk_speed", 2.0), 0.0, 0.0);
  constexpr std::size_t kLate = 6;
  std::deque<std::pair<std::uint64_t, std::pair<body_state, body_state>>> sent;
  double o_ahead = 0.0, n_ahead = 0.0, o_mid = 0.0, o_late = 0.0;
  for (int tick = 1; tick <= 360; ++tick) { // 3 s
    server.set_intent("O", o_walk);
    server.set_intent("N", n_walk);
    older.set_intent("O", o_walk);
    newer.set_intent("N", n_walk);
    server.advance(dt);
    older.advance(dt);
    newer.advance(dt);
    sent.push_back({server.tick(), {server.state("O"), server.state("N")}});
    if (sent.size() > kLate) {
      older.apply_authoritative("O", sent.front().second.first, sent.front().first);
      newer.apply_authoritative("N", sent.front().second.second, sent.front().first);
      sent.pop_front();
    }
    if (tick < 120) // the first second: both start from rest
      continue;
    const auto off = [](const body_state &a, const body_state &b) {
      return std::hypot(a.position.x - b.position.x, a.position.y - b.position.y);
    };
    o_ahead = std::max(o_ahead, off(older.state("O"), server.state("O")));
    n_ahead = std::max(n_ahead, off(newer.state("N"), server.state("N")));
    double &o_part = tick <= 240 ? o_mid : o_late;
    o_part = std::max(o_part, off(older.state("O"), server.state("O")));
  }
  const double o_walked = server.state("O").position.x - 4.0;
  std::printf("humanoid: an older client's G1, 3 s at 50 ms: the robot walked %.3f m, the client "
              "at most %.3f m off it (this build's: %.3f m)\n",
              o_walked, o_ahead, n_ahead);
  ASSERT_NE(server.walker("O"), nullptr) << "the relay runs the older client's G1";
  EXPECT_FALSE(server.walker("O")->fallen());
  EXPECT_GT(o_walked, 1.0) << "its robot walks";
  EXPECT_LT(o_ahead, 0.5) << "the older client stays on its robot";
  EXPECT_LT(o_late, o_mid + 0.1) << "and does not drift further off it";
  EXPECT_LT(n_ahead, 0.5);
}

// The G1 drawn as boxes: always the same 30 (23 links, 7 blocks), standing on its feet with its
// head at a G1's height, each link's box as long as the link, and a knee bend moving the shin and
// foot but not the thigh.
TEST(HumanoidPoseTest, TheG1IsDrawnAsBoxesOnItsLinks) {
  EXPECT_EQ(cvc::ariadne::humanoid_bone_count("g1"), 30u);
  EXPECT_EQ(cvc::ariadne::humanoid_bone_count("h1"), 0u);
  cvc::ariadne::humanoid_pose p;
  p.pelvis = vec3{0.0, 0.0, 0.793};
  p.joints.assign(29, 0.0);
  const vec3 feet{1.0, 2.0, 0.5};
  const std::vector<cvc::ariadne::humanoid_bone> b = cvc::ariadne::humanoid_bones(p, feet);
  ASSERT_EQ(b.size(), 30u);
  double low = 1e9, high = -1e9;
  for (const auto &x : b) {
    const double r =
        0.5 * std::sqrt(x.size.x * x.size.x + x.size.y * x.size.y + x.size.z * x.size.z);
    low = std::min(low, x.center.z - r);
    high = std::max(high, x.center.z + r);
  }
  EXPECT_NEAR(b[b.size() - 5].center.z - feet.z, 0.793 + 0.044 + 0.384, 1e-9) << "the head";
  EXPECT_TRUE(b[b.size() - 5].accent);
  EXPECT_GT(high - feet.z, 1.25);
  EXPECT_LT(high - feet.z, 1.45);
  EXPECT_LT(std::fabs(b[b.size() - 2].center.z - feet.z), 0.05) << "a foot on the ground";
  // The left knee bent: the boxes after it move, the thigh's does not, and none changes size.
  p.joints[3] = 1.0;
  const std::vector<cvc::ariadne::humanoid_bone> bent = cvc::ariadne::humanoid_bones(p, feet);
  ASSERT_EQ(bent.size(), b.size());
  int moved = 0;
  for (std::size_t i = 0; i < b.size(); ++i) {
    EXPECT_DOUBLE_EQ(bent[i].size.x, b[i].size.x);
    if (std::hypot(std::hypot(bent[i].center.x - b[i].center.x, bent[i].center.y - b[i].center.y),
                   bent[i].center.z - b[i].center.z) > 1e-6)
      ++moved;
  }
  EXPECT_EQ(moved, 2) << "the shin and the left foot";
  cvc::ariadne::humanoid_pose wrong = p;
  wrong.joints.pop_back();
  EXPECT_TRUE(cvc::ariadne::humanoid_bones(wrong, feet).empty());
}

TEST(HumanoidPoseTest, TheBlockKeepsThePoseToItsSteps) {
  cvc::ariadne::humanoid_pose p;
  p.tick = 123456789;
  p.pelvis = vec3{0.012, -0.034, 0.781};
  const double s = std::sqrt(0.5);
  p.pelvis_rotation = cvc::physics::quat{s, 0.0, 0.0, s};
  for (int i = 0; i < 29; ++i) {
    double lo = 0.0, hi = 0.0;
    ASSERT_TRUE(cvc::ariadne::humanoid_joint_range("g1", i, lo, hi));
    p.joints.push_back(lo + (hi - lo) * (0.1 + 0.8 * i / 28.0));
  }
  p.joints[3] = 10.0; // past the knee's range: sent as its end
  const std::string w = cvc::ariadne::encode_humanoid_pose(p);
  // Its skeleton's name and 36 int16s: 75 bytes, no tick (its snapshot's).
  ASSERT_EQ(w.size(), 1u + 2u + 2u * (7u + 29u));
  EXPECT_EQ(w.substr(0, 3), std::string("\x02g1", 3));
  cvc::ariadne::humanoid_pose q;
  q.tick = 77;
  ASSERT_TRUE(cvc::ariadne::decode_humanoid_pose(w, q));
  EXPECT_EQ(q.tick, 77u) << "the block's tick is the snapshot's: decoding keeps OUT's";
  EXPECT_NEAR(q.pelvis.x, 0.012, 5e-4);
  EXPECT_NEAR(q.pelvis.z, 0.781, 5e-4);
  EXPECT_NEAR(q.pelvis_rotation.w, s, 1e-4);
  EXPECT_NEAR(q.pelvis_rotation.z, s, 1e-4);
  for (int i = 0; i < 29; ++i) {
    double lo = 0.0, hi = 0.0;
    cvc::ariadne::humanoid_joint_range("g1", i, lo, hi);
    const double want = i == 3 ? hi : p.joints[i];
    EXPECT_NEAR(q.joints[i], want, 0.5 * (hi - lo) / 65534.0 + 1e-12) << i;
  }
  cvc::ariadne::humanoid_pose untouched = q;
  EXPECT_FALSE(cvc::ariadne::decode_humanoid_pose("", untouched));
  EXPECT_FALSE(
      cvc::ariadne::decode_humanoid_pose(std::string("\x02h2", 3) + w.substr(3), untouched));
  EXPECT_FALSE(cvc::ariadne::decode_humanoid_pose(std::string("\x09g1", 3), untouched));
  EXPECT_FALSE(cvc::ariadne::decode_humanoid_pose(w.substr(0, w.size() - 2), untouched));
  EXPECT_FALSE(cvc::ariadne::decode_humanoid_pose(w + "x", untouched));
  EXPECT_EQ(untouched.joints, q.joints);
  p.joints.pop_back();
  EXPECT_THROW(cvc::ariadne::encode_humanoid_pose(p), std::invalid_argument);
  p.skeleton = "h2";
  EXPECT_THROW(cvc::ariadne::encode_humanoid_pose(p), std::invalid_argument);
}

namespace {
namespace ph = cvc::physics;

// Q's rotation of V.
vec3 turned(const ph::quat &q, const vec3 &v) {
  const vec3 u{q.x, q.y, q.z};
  const vec3 t = 2.0 * vec3{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
  return v + q.w * t + vec3{u.y * t.z - u.z * t.y, u.z * t.x - u.x * t.z, u.x * t.y - u.y * t.x};
}

int g1_body(const char *name) {
  for (int b = 0; b < ph::g1_body_count; ++b)
    if (std::strcmp(ph::g1_body_name(b), name) == 0)
      return b;
  return -1;
}

// A skin bound to the G1 standing as POSE on FEET: two triangles carried by the pelvis, two by the
// left knee's link, the four vertices of each at LOCAL offsets in its body's frame; vertex 8 half
// on each.
const vec3 kLocal[4] = {{0.05, 0.0, 0.0}, {0.0, 0.05, 0.0}, {0.0, 0.0, 0.05}, {0.03, 0.03, 0.03}};

cvc::ariadne::humanoid_skin bound_skin(const cvc::ariadne::humanoid_pose &pose, const vec3 &feet) {
  ph::g1_joints q{};
  std::copy(pose.joints.begin(), pose.joints.end(), q.begin());
  const auto bodies = ph::g1_body_poses(feet + pose.pelvis, pose.pelvis_rotation, q);
  cvc::ariadne::humanoid_skin s;
  const char *names[2] = {"pelvis", "left_knee_link"};
  for (int k = 0; k < 2; ++k) {
    const ph::g1_body_pose &b = bodies[static_cast<std::size_t>(g1_body(names[k]))];
    cvc::ariadne::humanoid_skin::bone bone;
    bone.body = names[k];
    bone.bind_position = b.position;
    bone.bind_rotation = b.rotation;
    for (int v = 0; v < 4; ++v) {
      const vec3 w = b.position + turned(b.rotation, kLocal[v]);
      s.vertices.insert(s.vertices.end(), {float(w.x), float(w.y), float(w.z)});
      bone.vertices.push_back(4 * k + v);
      bone.weights.push_back(2.0f); // scaled to 1 on reading
      s.texcoords.insert(s.texcoords.end(), {0.25f * float(v), 0.5f * float(k)});
    }
    s.faces.insert(s.faces.end(), {4 * k, 4 * k + 1, 4 * k + 2, 4 * k, 4 * k + 2, 4 * k + 3});
    s.bones.push_back(bone);
  }
  // Vertex 8: the midpoint of the two bodies' origins, carried half by each.
  const vec3 mid = 0.5 * (s.bones[0].bind_position + s.bones[1].bind_position);
  s.vertices.insert(s.vertices.end(), {float(mid.x), float(mid.y), float(mid.z)});
  s.texcoords.insert(s.texcoords.end(), {1.0f, 1.0f});
  s.faces.insert(s.faces.end(), {0, 4, 8});
  for (auto &bone : s.bones) {
    bone.vertices.push_back(8);
    bone.weights.push_back(0.5f);
  }
  return s;
}

cvc::ariadne::humanoid_pose g1_at_rest() {
  cvc::ariadne::humanoid_pose p;
  p.pelvis = vec3{0.0, 0.0, 0.793};
  p.joints.assign(29, 0.0);
  return p;
}
} // namespace

// A skin travels as MuJoCo's SKN file: read back as written, each vertex's weights scaled to sum
// to 1, and anything that is not one refused with why.
TEST(HumanoidSkinTest, AnSknFileReadsBackAsWritten) {
  const cvc::ariadne::humanoid_skin s = bound_skin(g1_at_rest(), vec3{});
  const std::string bytes = cvc::ariadne::encode_skn(s);
  cvc::ariadne::humanoid_skin r;
  std::string why;
  ASSERT_TRUE(cvc::ariadne::read_skn(bytes, r, why)) << why;
  EXPECT_EQ(r.vertex_count(), 9u);
  EXPECT_EQ(r.vertices, s.vertices);
  EXPECT_EQ(r.texcoords, s.texcoords);
  EXPECT_EQ(r.faces, s.faces);
  ASSERT_EQ(r.bones.size(), 2u);
  EXPECT_EQ(r.bones[1].body, "left_knee_link");
  EXPECT_EQ(r.bones[1].vertices, s.bones[1].vertices);
  EXPECT_NEAR(r.bones[1].bind_position.z, s.bones[1].bind_position.z, 1e-6);
  EXPECT_FLOAT_EQ(r.bones[0].weights[0], 1.0f) << "a vertex on one bone: all its";
  EXPECT_FLOAT_EQ(r.bones[0].weights[4], 0.5f) << "vertex 8: half on each";
  EXPECT_FLOAT_EQ(r.bones[1].weights[4], 0.5f);

  const cvc::ariadne::humanoid_skin before = r;
  const auto refused = [&](const std::string &b, const std::string &says) {
    std::string w;
    EXPECT_FALSE(cvc::ariadne::read_skn(b, r, w)) << says;
    EXPECT_NE(w.find(says), std::string::npos) << w;
    EXPECT_EQ(r.vertices, before.vertices) << "OUT untouched";
  };
  refused(bytes.substr(0, 12), "starts with four counts");
  refused(bytes.substr(0, bytes.size() - 4), "bone 'left_knee_link' has 5 vertices, past the file");
  refused(bytes + "xxxx", "4 bytes past the last bone");
  std::string bad = bytes;
  const std::size_t face0 = 16 + 4 * (3 * 9 + 2 * 9);
  bad[face0] = 9; // a face naming vertex 9 of 9
  refused(bad, "a face names vertex 9 of 9");
  cvc::ariadne::humanoid_skin loose = s;
  loose.bones[0].vertices.pop_back(); // vertex 8 on the knee alone: fine
  loose.bones[0].weights.pop_back();
  loose.bones[1].vertices.pop_back(); // and now on no bone
  loose.bones[1].weights.pop_back();
  refused(cvc::ariadne::encode_skn(loose), "vertex 8 has no bone carrying it");
  cvc::ariadne::humanoid_skin long_name = s;
  long_name.bones[0].body = std::string(40, 'x');
  EXPECT_THROW(cvc::ariadne::encode_skn(long_name), std::invalid_argument);
}

// A skin is carried by the robot's bodies as MuJoCo carries it: posed as bound, every vertex where
// it was bound; with the knee bent, the pelvis turned and the robot elsewhere, a vertex on one body
// moves with that body, rigidly, and one half on two is halfway between where each would carry it.
TEST(HumanoidSkinTest, ASkinMovesWithTheBodiesCarryingIt) {
  const vec3 feet0{0.3, -0.2, 0.0};
  const cvc::ariadne::humanoid_pose rest = g1_at_rest();
  cvc::ariadne::humanoid_skin s;
  std::string why;
  ASSERT_TRUE(cvc::ariadne::read_skn(cvc::ariadne::encode_skn(bound_skin(rest, feet0)), s, why));
  std::vector<double> xyz, nrm;
  ASSERT_TRUE(cvc::ariadne::pose_humanoid_skin(s, rest, feet0, xyz, nrm, &why)) << why;
  ASSERT_EQ(xyz.size(), 27u);
  ASSERT_EQ(nrm.size(), 27u);
  for (std::size_t i = 0; i < 27; ++i)
    EXPECT_NEAR(xyz[i], s.vertices[i], 1e-5) << "as bound, vertex " << i / 3;
  for (std::size_t v = 0; v < 9; ++v)
    EXPECT_NEAR(std::sqrt(nrm[3 * v] * nrm[3 * v] + nrm[3 * v + 1] * nrm[3 * v + 1] +
                          nrm[3 * v + 2] * nrm[3 * v + 2]),
                1.0, 1e-9)
        << "a unit normal at vertex " << v;

  cvc::ariadne::humanoid_pose moved = rest;
  moved.joints[3] = 1.2;  // left knee
  moved.joints[0] = -0.4; // left hip pitch
  const double a = 0.6;   // the pelvis turned about +Z
  moved.pelvis_rotation = ph::quat{std::cos(0.5 * a), 0.0, 0.0, std::sin(0.5 * a)};
  const vec3 feet1{4.0, 1.0, 0.25};
  ASSERT_TRUE(cvc::ariadne::pose_humanoid_skin(s, moved, feet1, xyz, nrm, &why)) << why;
  ph::g1_joints q{};
  std::copy(moved.joints.begin(), moved.joints.end(), q.begin());
  const auto bodies = ph::g1_body_poses(feet1 + moved.pelvis, moved.pelvis_rotation, q);
  const char *names[2] = {"pelvis", "left_knee_link"};
  for (int k = 0; k < 2; ++k) {
    const ph::g1_body_pose &b = bodies[static_cast<std::size_t>(g1_body(names[k]))];
    for (int v = 0; v < 4; ++v) {
      const vec3 want = b.position + turned(b.rotation, kLocal[v]);
      const std::size_t i = static_cast<std::size_t>(4 * k + v);
      EXPECT_NEAR(xyz[3 * i], want.x, 1e-5) << names[k] << " vertex " << v;
      EXPECT_NEAR(xyz[3 * i + 1], want.y, 1e-5) << names[k] << " vertex " << v;
      EXPECT_NEAR(xyz[3 * i + 2], want.z, 1e-5) << names[k] << " vertex " << v;
    }
  }
  // Vertex 8 sat at the bodies' midpoint, at each body's origin offset by half the gap: each
  // carries it rigidly, and it is the mean of the two.
  const vec3 gap = s.bones[1].bind_position - s.bones[0].bind_position;
  const auto local_of = [&](int k, const vec3 &w) { // W in bone k's bind frame
    const ph::quat &r = s.bones[static_cast<std::size_t>(k)].bind_rotation;
    return turned(ph::quat{r.w, -r.x, -r.y, -r.z}, w);
  };
  vec3 want8{};
  for (int k = 0; k < 2; ++k) {
    const ph::g1_body_pose &b = bodies[static_cast<std::size_t>(g1_body(names[k]))];
    const vec3 off = local_of(k, (k == 0 ? 0.5 : -0.5) * gap);
    want8 = want8 + 0.5 * (b.position + turned(b.rotation, off));
  }
  EXPECT_NEAR(xyz[24], want8.x, 1e-5);
  EXPECT_NEAR(xyz[25], want8.y, 1e-5);
  EXPECT_NEAR(xyz[26], want8.z, 1e-5);

  // A bone on a body the G1 has not, or a block for another skeleton: refused, outputs untouched.
  const std::vector<double> kept = xyz;
  cvc::ariadne::humanoid_skin odd = s;
  odd.bones[1].body = "tail_link";
  EXPECT_FALSE(cvc::ariadne::pose_humanoid_skin(odd, moved, feet1, xyz, nrm, &why));
  EXPECT_NE(why.find("bone 'tail_link' is no body of the G1"), std::string::npos) << why;
  cvc::ariadne::humanoid_pose h2 = moved;
  h2.skeleton = "h2";
  EXPECT_FALSE(cvc::ariadne::pose_humanoid_skin(s, h2, feet1, xyz, nrm, &why));
  h2 = moved;
  h2.joints.pop_back();
  EXPECT_FALSE(cvc::ariadne::pose_humanoid_skin(s, h2, feet1, xyz, nrm, &why));
  EXPECT_EQ(xyz, kept);
}

// Each controller may have its own policy (world_rules::policy_of): an avatar on it moves no
// faster than its max_speed and spends from its own reserve, while one on the room's person
// moves and spends under the room's. A change to its policy, at once or at its tick, retunes its
// reserve: a full one stays full, any other is cut to the new reserve_max.
TEST(HolonEnergyTest, EachControllerMovesAndSpendsUnderItsOwnPolicy) {
  holon_config cfg = physics_config();
  cvc::ariadne::world_rules &r = cfg.rules;
  cvc::ariadne::avatar_controller jog{"jog@2", "walker", 2, {{"walk_speed", 1.0}}};
  jog.policy.max_speed = 1.0;
  jog.policy.reserve_max = 800.0;
  jog.policy.refill_rest = jog.policy.refill_walk = jog.policy.refill_run = 0.0;
  jog.policy.refill_exhausted = 0.0;
  r.controllers.push_back(jog);
  cvc::ariadne::avatar_archetype jogger;
  jogger.id = "jogger";
  jogger.controllers = {"jog@2"};
  r.archetypes.push_back(jogger);
  holon server(holon_role::server, cfg);
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  ASSERT_EQ(cvc::ariadne::check_world_rules(server.rules()), "");
  server.set_statics(open_floor(), 1);
  server.add_participant("A", false, at(-190.0, 5.0));
  server.add_participant("B", false, at(-190.0, -5.0));
  std::string why;
  ASSERT_TRUE(server.set_archetype("B", "jogger", &why)) << why;
  run(server, 12);
  EXPECT_EQ(server.policy_of("A").max_speed, server.rules().policy.max_speed);
  EXPECT_EQ(server.policy_of("B").max_speed, 1.0);
  EXPECT_EQ(server.energy_policy("A").reserve_max, server.rules().policy.energy.reserve_max);
  EXPECT_EQ(server.energy_policy("B").reserve_max, 800.0);
  EXPECT_DOUBLE_EQ(reserve(server, "A"), server.rules().policy.energy.reserve_max) << "rested";
  EXPECT_DOUBLE_EQ(reserve(server, "B"), 800.0) << "a full reserve, its controller's";

  const std::uint64_t vetoes = server.vetoes();
  server.set_intent("A", avatar_intent{vec3{3.0, 0.0, 0.0}});
  server.set_intent("B", avatar_intent{vec3{3.0, 0.0, 0.0}});
  EXPECT_EQ(server.vetoes(), vetoes + 1) << "B's 3 m/s is over its controller's max_speed";
  run(server, 240); // 2 s
  std::printf("policy: 2 s at 3 m/s asked: the room's person %.2f m/s, the jogger %.2f m/s, "
              "reserves %.0f J and %.0f J\n",
              speed(server, "A"), speed(server, "B"), reserve(server, "A"), reserve(server, "B"));
  EXPECT_GT(speed(server, "A"), 2.5) << "the room's 5 m/s lets A go 3";
  EXPECT_LT(speed(server, "B"), 1.1) << "B goes no faster than its 1 m/s";
  EXPECT_GT(speed(server, "B"), 0.8);
  cvc::ariadne::avatar_energy b;
  ASSERT_TRUE(server.energy("B", b));
  EXPECT_LT(b.reserve, 800.0) << "B spends from its own reserve, with no rest power";
  EXPECT_NEAR(b.ledger.residual(b.reserve), 0.0, 1e-6) << "and its books balance";

  // Its policy changed while it runs: the cut is booked.
  std::vector<cvc::ariadne::avatar_controller> cs = server.rules().controllers;
  for (cvc::ariadne::avatar_controller &c : cs)
    if (c.id == "jog@2")
      c.policy.reserve_max = 100.0;
  server.set_controllers(cs);
  run(server, 1);
  EXPECT_EQ(server.energy_policy("B").reserve_max, 100.0);
  ASSERT_TRUE(server.energy("B", b));
  EXPECT_LE(b.reserve, 100.0);
  EXPECT_NEAR(b.ledger.residual(b.reserve), 0.0, 1e-6) << "a cut is a correction";
  EXPECT_EQ(server.energy_policy("A").reserve_max, server.rules().policy.energy.reserve_max)
      << "A's is the room's still";
  // Its own policy dropped: B spends under the room's again, its reserve cut to it (no more than
  // the room's full one).
  for (cvc::ariadne::avatar_controller &c : cs)
    if (c.id == "jog@2")
      c.policy = {};
  server.set_controllers(cs);
  run(server, 1);
  EXPECT_EQ(server.energy_policy("B"), server.rules().policy.energy);
}
