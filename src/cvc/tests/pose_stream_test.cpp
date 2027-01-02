// The conference's pose stream: the per-connection snapshot codec (pose_stream.h), the relay that
// sends each viewer its snapshots at the rate its round trip allows (room_pose_relay.h), and a
// client applying them to its holon (holon_sync.h apply_pose_snapshot).

#include <cmath>
#include <cstdint>
#include <cvc/ariadne/arena_world.h>
#include <cvc/ariadne/conference/room_entities.h>
#include <cvc/ariadne/conference/room_pose_relay.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/holon_sync.h>
#include <cvc/ariadne/humanoid_pose.h> // humanoid@1's joint block
#include <cvc/ariadne/pose_stream.h>
#include <cvc/ariadne/world_rules.h>
#include <cvc/core/app.h>
#include <cvc/physics/g1_walker.h>
#include <cvc/state/pose_snapshot.h>
#include <cvc/state/state.h>
#include <cvc/state/state_transport.h>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

using cvc::ariadne::pose_stream_decoder;
using cvc::ariadne::pose_stream_encoder;
using cvc::ariadne::pose_subject;
using cvc::physics::body_state;
using cvc::physics::vec3;

namespace {

body_state walking(double x, double y, double vx, double vy, double yaw = 0.0) {
  body_state s;
  s.position = vec3{x, y, 0.9};
  s.linear_velocity = vec3{vx, vy, 0.0};
  s.rotation = cvc::physics::quat{std::cos(0.5 * yaw), 0.0, 0.0, std::sin(0.5 * yaw)};
  return s;
}

pose_subject subject(const std::string &pid, const body_state &s, bool due = true) {
  pose_subject p;
  p.pid = pid;
  p.state = s;
  p.due = due;
  return p;
}

double dist(const vec3 &a, const vec3 &b) {
  const vec3 d = a - b;
  return std::sqrt(cvc::physics::dot(d, d));
}

const cvc::ariadne::pose_sample *find(const std::vector<cvc::ariadne::pose_sample> &v,
                                      const std::string &pid) {
  for (const auto &s : v)
    if (s.pid == pid)
      return &s;
  return nullptr;
}

} // namespace

TEST(PoseStream, QuantizedPosesRoundTripWithinHalfAMillimetre) {
  const body_state s = walking(3.14159, -2.71828, 2.5, -1.25, 1.0);
  const body_state r = cvc::ariadne::dequantize_pose(cvc::ariadne::quantize_pose(s));
  EXPECT_LE(dist(r.position, s.position), 0.0009);
  EXPECT_LE(dist(r.linear_velocity, s.linear_velocity), 0.0009);
  const auto &q = r.rotation, &p = s.rotation;
  EXPECT_GT(std::fabs(q.w * p.w + q.x * p.x + q.y * p.y + q.z * p.z), 1.0 - 1e-8);
  // A quaternion and its negation are one rotation: they quantize the same, so a sign flip is no
  // change.
  body_state flipped = s;
  flipped.rotation = {-p.w, -p.x, -p.y, -p.z};
  EXPECT_EQ(cvc::ariadne::quantize_pose(flipped), cvc::ariadne::quantize_pose(s));
}

// The first snapshot names each participant with its absolute pose; after it, only a change is
// sent, as a difference, and the decoder rebuilds the pose from it.
TEST(PoseStream, ASlotIsNamedOnceThenSentAsDifferences) {
  pose_stream_encoder enc;
  pose_stream_decoder dec;
  std::vector<cvc::ariadne::pose_sample> out;

  cvc::pose_snapshot s1 = enc.encode(
      100, {subject("a", walking(1.0, 2.0, 4.0, 0.0)), subject("b", walking(-3.0, 0.5, 0.0, 0.0))},
      120);
  enc.commit();
  EXPECT_EQ(s1.base_seq, 0u) << "a stream starts afresh";
  ASSERT_EQ(s1.entries.size(), 2u);
  EXPECT_EQ(s1.entries[0].pid, "a");
  EXPECT_EQ(s1.entries[0].x, 1000);
  EXPECT_EQ(s1.entries[0].vx, 4000);
  ASSERT_TRUE(dec.decode(s1, out));
  ASSERT_EQ(out.size(), 2u);

  // a walked 67 mm (4 m/s for 2 ticks at 120 Hz); b stood still.
  cvc::pose_snapshot s2 = enc.encode(
      102,
      {subject("a", walking(1.067, 2.0, 4.0, 0.0)), subject("b", walking(-3.0, 0.5, 0.0, 0.0))},
      120);
  enc.commit();
  EXPECT_EQ(s2.base_seq, s1.seq);
  ASSERT_EQ(s2.entries.size(), 1u) << "b did not move and is not due a heartbeat";
  const cvc::pose_entry &e = s2.entries[0];
  EXPECT_TRUE(e.pid.empty()) << "named once";
  EXPECT_EQ(e.slot, s1.entries[0].slot);
  EXPECT_EQ(e.x, 67);
  EXPECT_EQ(e.y, 0);
  EXPECT_EQ(e.vx, 0);
  EXPECT_EQ(e.qw, 0);
  out.clear();
  ASSERT_TRUE(dec.decode(s2, out));
  ASSERT_EQ(out.size(), 1u);
  EXPECT_EQ(out[0].pid, "a");
  EXPECT_NEAR(out[0].state.position.x, 1.067, 1e-9);
  EXPECT_NEAR(out[0].state.linear_velocity.x, 4.0, 1e-9);
}

// A vehicle's angular velocity and steering angle ride the stream with its pose (OW5n): absolute
// in its first entry, then as differences like the rest, a change of steering alone an entry of
// its own. The snapshot says it carries them; one that does not (an older relay's) gives samples
// whose angular velocity is not known (zero) and steering unset.
TEST(PoseStream, AVehiclesSpinAndSteeringRideTheStream) {
  pose_stream_encoder enc;
  pose_stream_decoder dec;
  std::vector<cvc::ariadne::pose_sample> out;
  body_state car = walking(10.0, 5.0, 8.0, 0.5, 0.3);
  car.angular_velocity = {0.1, -0.2, 0.35};
  pose_subject s = subject("entity:7", car);
  s.steer = 0.123456;
  const cvc::pose_snapshot s1 = enc.encode(50, {s}, 120);
  enc.commit();
  EXPECT_NE(s1.carries & cvc::pose_snapshot::kCarriesMotion, 0u);
  ASSERT_EQ(s1.entries.size(), 1u);
  EXPECT_EQ(s1.entries[0].wx, 100) << "mrad/s";
  EXPECT_EQ(s1.entries[0].wy, -200);
  EXPECT_EQ(s1.entries[0].wz, 350);
  EXPECT_EQ(s1.entries[0].steer, 123456) << "microradians";
  ASSERT_TRUE(dec.decode(s1, out));
  ASSERT_EQ(out.size(), 1u);
  ASSERT_TRUE(out[0].steer.has_value());
  EXPECT_NEAR(*out[0].steer, 0.123456, 1e-9);
  EXPECT_NEAR(dist(out[0].state.angular_velocity, car.angular_velocity), 0.0, 1e-9);

  // The wheels turn a little further, nothing else changes: an entry with that alone.
  s.steer = 0.133456;
  const cvc::pose_snapshot s2 = enc.encode(52, {s}, 120);
  enc.commit();
  ASSERT_EQ(s2.entries.size(), 1u) << "a change of steering is a change";
  EXPECT_EQ(s2.entries[0].steer, 10000);
  EXPECT_EQ(s2.entries[0].x, 0);
  EXPECT_EQ(s2.entries[0].wz, 0);
  out.clear();
  ASSERT_TRUE(dec.decode(s2, out));
  ASSERT_EQ(out.size(), 1u);
  EXPECT_NEAR(*out[0].steer, 0.133456, 1e-9);
  EXPECT_NEAR(out[0].state.angular_velocity.z, 0.35, 1e-9);

  // From a relay before OW5n: no kCarriesMotion, so neither is known.
  car.position.x += 0.1;
  cvc::pose_snapshot old = enc.encode(54, {subject("entity:7", car)}, 120);
  old.carries = 0;
  out.clear();
  ASSERT_TRUE(dec.decode(old, out));
  ASSERT_EQ(out.size(), 1u);
  EXPECT_FALSE(out[0].steer.has_value());
  EXPECT_EQ(dist(out[0].state.angular_velocity, vec3{}), 0.0);
  EXPECT_NEAR(out[0].state.position.x, 10.1, 1e-9);
}

// A participant standing still is sent an empty entry once per heartbeat: still there, at this
// tick.
TEST(PoseStream, AStillParticipantGetsAHeartbeat) {
  pose_stream_encoder enc;
  const body_state still = walking(0.0, 0.0, 0.0, 0.0);
  enc.encode(10, {subject("s", still)}, 120);
  enc.commit();
  EXPECT_TRUE(enc.encode(100, {subject("s", still)}, 120).entries.empty());
  const cvc::pose_snapshot hb = enc.encode(130, {subject("s", still)}, 120);
  ASSERT_EQ(hb.entries.size(), 1u);
  EXPECT_TRUE(hb.entries[0].pid.empty());
  EXPECT_EQ(hb.entries[0].x, 0);
  EXPECT_EQ(enc.last_sent_tick("s"), 10u) << "not committed yet";
  enc.commit();
  EXPECT_EQ(enc.last_sent_tick("s"), 130u);
}

// A snapshot that was never written changes nothing: the next one carries its difference too.
TEST(PoseStream, AnUnwrittenSnapshotIsCarriedByTheNext) {
  pose_stream_encoder enc;
  pose_stream_decoder dec;
  std::vector<cvc::ariadne::pose_sample> out;
  ASSERT_TRUE(dec.decode(enc.encode(0, {subject("a", walking(0.0, 0.0, 1.0, 0.0))}, 120), out));
  enc.commit();
  const cvc::pose_snapshot lost = enc.encode(2, {subject("a", walking(0.5, 0.0, 1.0, 0.0))}, 120);
  const cvc::pose_snapshot next = enc.encode(4, {subject("a", walking(0.8, 0.0, 1.0, 0.0))}, 120);
  EXPECT_EQ(next.seq, lost.seq) << "the same place in the stream";
  ASSERT_EQ(next.entries.size(), 1u);
  EXPECT_EQ(next.entries[0].x, 800);
  enc.commit();
  out.clear();
  ASSERT_TRUE(dec.decode(next, out));
  EXPECT_NEAR(out[0].state.position.x, 0.8, 1e-9);
}

// One that leaves is sent as gone; a snapshot out of step is refused until the stream restarts.
TEST(PoseStream, GoneSlotsAndOutOfStepSnapshots) {
  pose_stream_encoder enc;
  pose_stream_decoder dec;
  std::vector<cvc::ariadne::pose_sample> out;
  const cvc::pose_snapshot s1 =
      enc.encode(1, {subject("a", walking(1, 0, 0, 0)), subject("b", walking(2, 0, 0, 0))}, 120);
  enc.commit();
  ASSERT_TRUE(dec.decode(s1, out));
  const cvc::pose_snapshot s2 = enc.encode(3, {subject("a", walking(1, 0, 0, 0))}, 120);
  enc.commit();
  ASSERT_EQ(s2.gone.size(), 1u);
  EXPECT_EQ(s2.gone[0], s1.entries[1].slot);
  ASSERT_TRUE(dec.decode(s2, out));
  EXPECT_EQ(enc.last_sent_tick("b"), 0u);

  // A snapshot the client never got (s3), then the one after it: out of step.
  enc.encode(5, {subject("a", walking(1.2, 0, 0, 0))}, 120);
  enc.commit();
  const cvc::pose_snapshot s4 = enc.encode(7, {subject("a", walking(1.4, 0, 0, 0))}, 120);
  enc.commit();
  out.clear();
  EXPECT_FALSE(dec.decode(s4, out));
  EXPECT_TRUE(out.empty());
  EXPECT_EQ(dec.gaps(), 1u);
  // A restart names everyone again, absolute, and puts the client back in step.
  enc.reset();
  const cvc::pose_snapshot s5 = enc.encode(9, {subject("a", walking(1.6, 0, 0, 0))}, 120);
  enc.commit();
  EXPECT_EQ(s5.base_seq, 0u);
  EXPECT_EQ(s5.entries[0].pid, "a");
  ASSERT_TRUE(dec.decode(s5, out));
  EXPECT_NEAR(out[0].state.position.x, 1.6, 1e-9);
}

// The decoder reports what the stream stopped carrying: a slot in a snapshot's gone, and one a
// keyframe leaves out, each as a gone sample with no state -- once, on the reliable stream and the
// acked one alike.
TEST(PoseStream, TheDecoderReportsWhatTheStreamNoLongerCarries) {
  const auto gone_of = [](const std::vector<cvc::ariadne::pose_sample> &out) {
    std::vector<std::string> g;
    for (const auto &smp : out)
      if (smp.gone)
        g.push_back(smp.pid);
    return g;
  };
  for (const bool acked : {false, true}) {
    pose_stream_encoder enc;
    pose_stream_decoder dec;
    enc.set_acked(acked);
    dec.set_bases(acked ? 8 : 1);
    const auto send = [&](std::uint64_t tick, const std::vector<pose_subject> &subjects) {
      const cvc::pose_snapshot snap = enc.encode(tick, subjects, 120);
      if (acked)
        enc.ack(snap.seq);
      else
        enc.commit();
      std::vector<cvc::ariadne::pose_sample> out;
      EXPECT_TRUE(dec.decode(snap, out));
      return out;
    };
    std::vector<cvc::ariadne::pose_sample> out =
        send(1, {subject("a", walking(1, 0, 0, 0)), subject("~e1", walking(2, 0, 1, 0)),
                 subject("~e2", walking(3, 0, 1, 0))});
    EXPECT_TRUE(gone_of(out).empty());
    out = send(3, {subject("a", walking(1, 0, 0, 0)), subject("~e2", walking(3.1, 0, 1, 0))});
    EXPECT_EQ(gone_of(out), (std::vector<std::string>{"~e1"})) << "acked " << acked;
    for (const auto &smp : out)
      if (smp.gone)
        EXPECT_EQ(smp.state.position.x, 0.0) << "a gone sample has no state";
    out = send(5, {subject("a", walking(1, 0, 0, 0)), subject("~e2", walking(3.2, 0, 1, 0))});
    EXPECT_TRUE(gone_of(out).empty()) << "once";
    // A keyframe that leaves one out.
    enc.reset();
    out = send(7, {subject("a", walking(1, 0, 0, 0))});
    EXPECT_EQ(gone_of(out), (std::vector<std::string>{"~e2"})) << "acked " << acked;
    // Back again: named, where it is.
    out = send(9, {subject("a", walking(1, 0, 0, 0)), subject("~e1", walking(40, 0, 1, 0))});
    EXPECT_TRUE(gone_of(out).empty());
    bool named = false;
    for (const auto &smp : out)
      if (smp.pid == "~e1") {
        named = true;
        EXPECT_NEAR(smp.state.position.x, 40.0, 1e-3);
      }
    EXPECT_TRUE(named);
  }
}

// A participant not due this step stays known (no gone), and gets no entry.
TEST(PoseStream, ANotDueParticipantStaysKnown) {
  pose_stream_encoder enc;
  enc.encode(1, {subject("a", walking(1, 0, 0, 0)), subject("far", walking(30, 0, 1, 0))}, 120);
  enc.commit();
  const cvc::pose_snapshot s = enc.encode(
      3, {subject("a", walking(1, 0, 0, 0)), subject("far", walking(31, 0, 1, 0), false)}, 120);
  EXPECT_TRUE(s.entries.empty());
  EXPECT_TRUE(s.gone.empty());
}

TEST(PoseStream, TheRateFollowsTheRoundTrip) {
  using cvc::ariadne::conference::pose_send_interval_steps;
  EXPECT_EQ(pose_send_interval_steps(-1.0), 2u) << "not measured yet: 30 Hz";
  EXPECT_EQ(pose_send_interval_steps(5.0), 1u) << "a LAN: every step, 60 Hz";
  EXPECT_EQ(pose_send_interval_steps(41.0), 1u) << "prod today";
  EXPECT_EQ(pose_send_interval_steps(120.0), 2u);
  EXPECT_EQ(pose_send_interval_steps(250.0), 3u);
  // Near a threshold the current rate holds.
  EXPECT_EQ(pose_send_interval_steps(84.0, 1), 1u);
  EXPECT_EQ(pose_send_interval_steps(84.0, 2), 2u);
  EXPECT_EQ(pose_send_interval_steps(75.0, 2), 2u);
  EXPECT_EQ(pose_send_interval_steps(70.0, 2), 1u);
  EXPECT_EQ(pose_send_interval_steps(170.0, 2), 2u);
  EXPECT_EQ(pose_send_interval_steps(180.0, 2), 3u);
  EXPECT_EQ(pose_send_interval_steps(150.0, 3), 3u);
  EXPECT_EQ(pose_send_interval_steps(140.0, 3), 2u);
}

namespace {
// A transport that records the pose snapshots written to its connected peers.
class capture_transport : public cvc::state_transport {
public:
  std::set<std::string> connected;
  std::vector<std::pair<std::string, cvc::pose_snapshot>> sent;
  void register_shard(cvc::state_cluster_shard *) override {}
  void unregister_shard(cvc::state_cluster_shard *) override {}
  publish_stats publish(const cvc::state_mutation &) override { return {}; }
  std::size_t pump_shard(cvc::state_cluster_shard &) override { return 0; }
  std::size_t pump_all() override { return 0; }
  void flush() override {}
  std::size_t push_pose_snapshot_to(const std::string &id, const cvc::pose_snapshot &s) override {
    if (!connected.count(id))
      return 0;
    sent.emplace_back(id, s);
    return 1;
  }
};
} // namespace

// Each viewer gets its snapshots at its own rate, and its client rebuilds every participant's
// pose from them; a viewer the relay cannot reach yet gets its stream from the start once it can.
TEST(PoseStream, TheRelaySendsEachViewerItsStreamAtItsRate) {
  using cvc::ariadne::holon;
  using cvc::ariadne::holon_role;
  holon server(holon_role::server);
  server.add_participant("fast", false, walking(0, 0, 0, 0));
  server.add_participant("slow", false, walking(2, 0, 0, 0));
  server.add_participant("late", false, walking(4, 0, 0, 0));
  server.set_intent("fast", cvc::ariadne::avatar_intent{vec3{3.0, 0.0, 0.0}});
  capture_transport tp;
  tp.connected = {"fast", "slow"}; // "late" has not connected yet
  cvc::ariadne::conference::room_pose_relay relay;
  relay.add_transport(&tp);
  relay.set_rtt("fast", 20.0);
  relay.set_rtt("slow", 250.0);
  const double dt = server.clock().fixed_dt();
  std::map<std::string, pose_stream_decoder> clients;
  std::map<std::string, int> got;
  for (std::uint64_t step = 0; step < 24; ++step) {
    if (step == 12)
      tp.connected.insert("late");
    server.advance(2 * dt);
    tp.sent.clear();
    relay.step(server, step, nullptr);
    for (const auto &[viewer, snap] : tp.sent) {
      ++got[viewer];
      std::vector<cvc::ariadne::pose_sample> out;
      ASSERT_TRUE(clients[viewer].decode(snap, out)) << viewer << " step " << step;
      // Whatever it is sent matches the server to the millimetre.
      for (const auto &s : out)
        EXPECT_LE(dist(s.state.position, server.state(s.pid).position), 0.001)
            << viewer << " sees " << s.pid << " at step " << step;
      if (viewer == "fast")
        EXPECT_NE(find(out, "fast"), nullptr) << "its own moving avatar, every snapshot";
    }
  }
  EXPECT_EQ(relay.interval_steps("fast"), 1u);
  EXPECT_EQ(relay.interval_steps("slow"), 3u);
  EXPECT_EQ(got["fast"], 24) << "60 Hz: every step (someone is always moving)";
  EXPECT_EQ(got["slow"], 8) << "20 Hz";
  EXPECT_GT(got["late"], 0) << "from when it connected";
  const auto st = relay.take_stats();
  EXPECT_GT(st.unsent, 0u) << "late was due before it connected";
}

// A client applies its snapshots through apply_pose_snapshot: its own avatar's sample and its
// peers' reach the holon; a participant it has not registered yet is skipped.
// A rate change (server.sim-hz, ARIADNE_WORLDS.md section 18.9) restarts every viewer's stream:
// each one's next snapshot is a keyframe, at the new cadence.
TEST(PoseStream, TheRelayRestartsEveryViewersStream) {
  using cvc::ariadne::holon;
  using cvc::ariadne::holon_role;
  holon server(holon_role::server);
  server.add_participant("a", false, walking(0, 0, 0, 0));
  server.add_participant("b", false, walking(2, 0, 0, 0));
  server.set_intent("a", cvc::ariadne::avatar_intent{vec3{1.0, 0.0, 0.0}}); // so each step sends
  server.set_intent("b", cvc::ariadne::avatar_intent{vec3{0.0, 1.0, 0.0}});
  capture_transport tp;
  tp.connected = {"a", "b"};
  cvc::ariadne::conference::room_pose_relay relay;
  relay.add_transport(&tp);
  relay.set_rtt("a", 20.0);
  relay.set_rtt("b", 20.0);
  const double dt = server.clock().fixed_dt();
  std::uint64_t step = 0;
  for (int i = 0; i < 10; ++i, ++step) {
    server.advance(2 * dt);
    tp.sent.clear();
    relay.step(server, step, nullptr);
  }
  ASSERT_FALSE(tp.sent.empty());
  for (const auto &[viewer, snap] : tp.sent)
    EXPECT_NE(snap.base_seq, 0u) << viewer << ": past its first keyframe";
  cvc::ariadne::conference::room_pose_relay::config c;
  c.heartbeat_ticks = 60;
  relay.restart(c);
  server.advance(2 * dt);
  tp.sent.clear();
  relay.step(server, step++, nullptr);
  ASSERT_EQ(tp.sent.size(), 2u);
  for (const auto &[viewer, snap] : tp.sent) {
    EXPECT_EQ(snap.base_seq, 0u) << viewer << ": a keyframe";
    EXPECT_EQ(snap.entries.size(), 2u) << viewer << ": everyone, named";
  }
}

// A holon that runs an arena (holon::attach_arena) has no poses to send: its players are where the
// game says (conference/room_arena.h). Once the arena is gone the stream is back.
TEST(PoseStream, NobodyIsSentAPoseWhileAnArenaRuns) {
  cvc::ariadne::holon server(cvc::ariadne::holon_role::server);
  server.add_participant("a", false, walking(0, 0, 0, 0));
  server.add_participant("b", false, walking(2, 0, 0, 0));
  std::string why;
  const std::unique_ptr<cvc::ariadne::arena_world> game = cvc::ariadne::arena_world::make({}, &why);
  ASSERT_NE(game, nullptr) << why;
  capture_transport tp;
  tp.connected = {"a", "b"};
  cvc::ariadne::conference::room_pose_relay relay;
  relay.add_transport(&tp);
  std::uint64_t step = 0;
  const auto sent = [&](int steps) {
    tp.sent.clear();
    for (int i = 0; i < steps; ++i) {
      server.advance(2 * server.clock().fixed_dt());
      relay.step(server, step++, nullptr);
    }
    return tp.sent.size();
  };
  ASSERT_TRUE(server.attach_arena(game.get(), &why)) << why;
  EXPECT_EQ(sent(30), 0u);
  ASSERT_TRUE(server.attach_arena(nullptr));
  EXPECT_GT(sent(30), 0u);
}

TEST(PoseStream, AClientAppliesItsSnapshotsToItsHolon) {
  using cvc::ariadne::holon;
  using cvc::ariadne::holon_role;
  holon client(holon_role::client);
  client.add_participant("me", true, walking(0, 0, 0, 0));
  client.add_participant("peer", false, walking(5, 0, 0, 0), /*pose_known=*/false);
  pose_stream_encoder enc;
  pose_stream_decoder dec;
  const cvc::pose_snapshot s =
      enc.encode(50,
                 {subject("me", walking(0.1, 0, 1, 0)), subject("peer", walking(5.2, 0, 1, 0)),
                  subject("stranger", walking(9, 9, 0, 0))},
                 120);
  EXPECT_EQ(cvc::ariadne::apply_pose_snapshot(client, dec, s), 2u);
  EXPECT_TRUE(client.pose_known("peer"));
  EXPECT_NEAR(client.state("peer").position.x, 5.2, 1e-9);
}

// ---------------------------------------------------------------------------------------------
// The room's entities (room_entities.h, WD3): who they are in the room tree's entities section,
// where they are on the pose stream beside the participants, played out by a client of its own.

namespace {
namespace rc = cvc::ariadne::conference;

rc::room_entity entity(std::uint64_t id, const std::string &name) {
  rc::room_entity e;
  e.id = id;
  e.name = name;
  e.archetype = "rover";
  e.plant = "kinematic";
  e.controller = "nav@1";
  e.team = 2;
  e.color = {0.1f, 0.2f, 0.3f};
  e.size = {4.6, 2.1, 1.8};
  e.fit_length = id == 3 ? 7.8 : 0.0; // a boat's overall length rides along
  e.look.kind = "file";
  e.look.path = "rover.glb";
  e.look.scale = 2.0;
  return e;
}
} // namespace

// With entity_near_m, an entity far from the viewer comes as often as a far participant, a near
// one at the entity rate.
TEST(RoomEntities, AFarEntityComesLessOften) {
  using cvc::ariadne::holon;
  using cvc::ariadne::holon_role;
  holon server(holon_role::server);
  server.add_participant("viewer", false, walking(0, 0, 0, 0));
  capture_transport tp;
  tp.connected = {"viewer"};
  rc::room_pose_relay::config cfg;
  cfg.entity_near_m = 30.0;
  cfg.entity_far_m = 40.0;
  cfg.push_interval_ticks = 24;
  cfg.keyframe_ticks = 1000000; // no keyframe after the first, to count the rates alone
  rc::room_pose_relay relay(cfg);
  relay.add_transport(&tp);
  relay.set_rtt("viewer", 20.0);
  pose_stream_decoder dec;
  const double dt = server.clock().fixed_dt();
  std::map<std::string, int> got;
  double x = 0.0;
  for (int i = 0; i < 120; ++i) {
    server.advance(2 * dt);
    x += 0.1;
    const std::vector<pose_subject> ents = {subject("~e1", walking(10.0 + x, 0, 3.0, 0)),
                                            subject("~e2", walking(35.0 + x, 0, 3.0, 0)),
                                            subject("~e3", walking(200.0 + x, 0, 3.0, 0))};
    tp.sent.clear();
    relay.step(server, static_cast<std::uint64_t>(i), nullptr, &ents);
    for (const auto &[viewer, snap] : tp.sent) {
      std::vector<cvc::ariadne::pose_sample> out;
      ASSERT_TRUE(dec.decode(snap, out));
      for (const auto &smp : out)
        ++got[smp.pid];
    }
  }
  // 240 ticks: near every 4, far every 24, beyond every 96, each from its last entry.
  EXPECT_GE(got["~e1"], 40) << "near";
  EXPECT_LT(3 * got["~e2"], got["~e1"]) << "far: far fewer than near (" << got["~e2"] << ")";
  EXPECT_GE(got["~e2"], 4) << "far, but still";
  EXPECT_LT(got["~e3"], got["~e2"]) << "beyond: fewer than far (" << got["~e3"] << ")";
  EXPECT_GE(got["~e3"], 1) << "beyond, but still";
}

// An entity comes into a viewer's interest at once within the enter radius, stays in while inside
// the exit radius, and goes out only after the dwell past it, a return inside restarting the count.
TEST(RoomEntities, EntityInterestEntersAtOnceAndLeavesAfterItsDwell) {
  rc::entity_interest s;
  EXPECT_FALSE(rc::step_entity_interest(s, 80.0, 50.0, 60.0, 0, 10)) << "outside: never was in";
  EXPECT_FALSE(rc::step_entity_interest(s, 55.0, 50.0, 60.0, 1, 10)) << "between: not in yet";
  EXPECT_TRUE(rc::step_entity_interest(s, 49.0, 50.0, 60.0, 2, 10)) << "inside: in at once";
  EXPECT_TRUE(rc::step_entity_interest(s, 58.0, 50.0, 60.0, 3, 10)) << "between: stays in";
  EXPECT_TRUE(rc::step_entity_interest(s, 70.0, 50.0, 60.0, 4, 10))
      << "past exit: the dwell starts";
  EXPECT_TRUE(rc::step_entity_interest(s, 70.0, 50.0, 60.0, 13, 10));
  EXPECT_TRUE(rc::step_entity_interest(s, 59.0, 50.0, 60.0, 14, 10)) << "back inside exit";
  EXPECT_TRUE(rc::step_entity_interest(s, 70.0, 50.0, 60.0, 20, 10)) << "the dwell starts again";
  EXPECT_TRUE(rc::step_entity_interest(s, 70.0, 50.0, 60.0, 29, 10));
  EXPECT_FALSE(rc::step_entity_interest(s, 70.0, 50.0, 60.0, 30, 10)) << "out after the dwell";
  EXPECT_FALSE(rc::step_entity_interest(s, 55.0, 50.0, 60.0, 31, 10)) << "between: stays out";
  rc::entity_interest t;
  EXPECT_TRUE(rc::step_entity_interest(t, 50.0, 50.0, 0.0, 0, 0)) << "exit below enter: enter";
  EXPECT_FALSE(rc::step_entity_interest(t, 50.5, 50.0, 0.0, 1, 0)) << "no dwell: out at once";
}

// With entity_enter_m, a viewer gets only the entities in its area of interest: a far one never
// comes; one that drives away goes into the viewer's gone after the dwell, and its client lets it
// go (not shown, not held); driving back, it comes again, named where it is.
TEST(RoomEntities, AViewerGetsOnlyTheEntitiesInItsInterest) {
  using cvc::ariadne::holon;
  using cvc::ariadne::holon_role;
  holon server(holon_role::server);
  server.add_participant("viewer", false, walking(0, 0, 0, 0));
  capture_transport tp;
  tp.connected = {"viewer"};
  rc::room_pose_relay::config cfg;
  cfg.entity_enter_m = 50.0;
  cfg.entity_exit_m = 60.0;
  cfg.entity_dwell_ticks = 24;
  rc::room_pose_relay relay(cfg);
  relay.add_transport(&tp);
  relay.set_rtt("viewer", 20.0); // a snapshot every step
  cvc::app app;
  rc::write_room_entities(app, "r", {entity(1, "lead"), entity(2, "far")});
  holon client(holon_role::client);
  cvc::ariadne::entity_playout playout;
  pose_stream_decoder dec;
  const double dt = server.clock().fixed_dt();
  std::map<std::string, int> got;
  int gone_lead = 0;
  double x1 = 10.0;
  std::uint64_t step = 0;
  const auto run = [&](int steps, double v1) {
    for (int i = 0; i < steps; ++i, ++step) {
      server.advance(2 * dt);
      x1 += 2 * dt * v1;
      const std::vector<pose_subject> ents = {subject("~e1", walking(x1, 0, v1, 0)),
                                              subject("~e2", walking(300.0, 0, 0, 0))};
      tp.sent.clear();
      relay.step(server, step, nullptr, &ents);
      for (const auto &[viewer, snap] : tp.sent) {
        std::vector<cvc::ariadne::pose_sample> out;
        ASSERT_TRUE(dec.decode(snap, out));
        for (const auto &smp : out) {
          if (smp.gone)
            gone_lead += smp.pid == "~e1" ? 1 : 0;
          else
            ++got[smp.pid];
        }
        cvc::ariadne::apply_pose_samples(client, out, snap.server_tick, &playout);
      }
      playout.pump(app, "r", 2 * dt);
    }
  };
  run(30, 0.0);
  EXPECT_GT(got["~e1"], 0);
  EXPECT_EQ(got["~e2"], 0) << "300 m away: never sent";
  EXPECT_EQ(playout.shown(), (std::vector<std::uint64_t>{1}));
  const rc::room_pose_relay::stats st = relay.take_stats();
  EXPECT_EQ(st.entity_in, 1u);
  // The lead drives away at 30 m/s: out past 60 m, then gone after the dwell.
  run(150, 30.0);
  EXPECT_GT(x1, 60.0);
  EXPECT_EQ(gone_lead, 1);
  EXPECT_TRUE(playout.shown().empty()) << "let go";
  EXPECT_EQ(relay.take_stats().entity_out, 1u);
  // It comes back fast, and is named again, where it is.
  got.clear();
  x1 = 30.0;
  run(20, 0.0);
  EXPECT_GT(got["~e1"], 0);
  EXPECT_EQ(playout.shown(), (std::vector<std::uint64_t>{1}));
  cvc::physics::pose p1;
  ASSERT_TRUE(playout.pose(1, p1));
  EXPECT_LT(std::fabs(p1.position.x - 30.0), 1.0) << "where it is, not where it left";
}

// A gone sample never moves a participant: the roster says who is in the room.
TEST(RoomEntities, AGoneSampleLeavesAParticipantBe) {
  using cvc::ariadne::holon;
  using cvc::ariadne::holon_role;
  holon client(holon_role::client);
  client.add_participant("peer", false, walking(5, 0, 0, 0), true);
  cvc::ariadne::pose_sample g;
  g.pid = "peer";
  g.gone = true;
  EXPECT_EQ(cvc::ariadne::apply_pose_samples(client, {g}, 10), 0u);
  EXPECT_TRUE(client.has_participant("peer"));
  EXPECT_NEAR(client.state("peer").position.x, 5.0, 1e-9);
}

TEST(RoomEntities, TheirPidsAreNoParticipants) {
  EXPECT_EQ(rc::entity_pid(7), "~e7");
  EXPECT_EQ(rc::entity_key(7), "e7");
  std::uint64_t id = 0;
  ASSERT_TRUE(rc::parse_entity_pid("~e42", id));
  EXPECT_EQ(id, 42u);
  EXPECT_FALSE(rc::is_entity_pid("e42"));
  EXPECT_FALSE(rc::is_entity_pid("~e"));
  EXPECT_FALSE(rc::is_entity_pid("~ex"));
  EXPECT_FALSE(rc::is_entity_pid("alice"));
}

TEST(RoomEntities, TheSectionCarriesThemAndRemovesTheOnesThatWent) {
  cvc::app app;
  EXPECT_FALSE(rc::read_room_entities_stamp(app, "r").written());
  const cvc::ariadne::section_stamp first =
      rc::write_room_entities(app, "r", {entity(1, "lead"), entity(3, "wing")});
  EXPECT_TRUE(first.written());
  const std::vector<rc::room_entity> got = rc::read_room_entities(app, "r");
  ASSERT_EQ(got.size(), 2u);
  EXPECT_EQ(got[0], entity(1, "lead"));
  EXPECT_EQ(got[1], entity(3, "wing"));
  // One goes: its subtree leaves the tree; the revision moves.
  rc::write_room_entities(app, "r", {entity(3, "wing")});
  const std::vector<rc::room_entity> after = rc::read_room_entities(app, "r");
  ASSERT_EQ(after.size(), 1u);
  EXPECT_EQ(after[0].id, 3u);
  EXPECT_FALSE(rc::read_room_entities_stamp(app, "r").same(first));
  EXPECT_EQ(app.root().findDescendant(rc::room_entities_path("r") + ".e1"), nullptr);
  // And it comes back with a later write, present again.
  rc::write_room_entities(app, "r", {entity(1, "lead"), entity(3, "wing")});
  EXPECT_EQ(rc::read_room_entities(app, "r").size(), 2u);
}

// The relay sends every viewer the entities with the participants, each at most every
// entity_interval_ticks; a client plays them out by the section, and drops the one that went.
TEST(RoomEntities, TheRelaySendsThemAndAClientPlaysThemOut) {
  using cvc::ariadne::holon;
  using cvc::ariadne::holon_role;
  holon server(holon_role::server);
  server.add_participant("viewer", false, walking(0, 0, 0, 0));
  capture_transport tp;
  tp.connected = {"viewer"};
  rc::room_pose_relay relay;
  relay.add_transport(&tp);
  relay.set_rtt("viewer", 20.0); // a snapshot every step
  cvc::app app;                  // the client's replica of the room tree
  rc::write_room_entities(app, "r", {entity(1, "lead"), entity(2, "wing")});
  holon client(holon_role::client);
  cvc::ariadne::entity_playout playout;
  pose_stream_decoder dec;
  const double dt = server.clock().fixed_dt();
  double x1 = 0.0, x2 = 10.0;
  int entity_entries = 0, snapshots = 0;
  const auto run = [&](int steps, bool with_wing) {
    for (int i = 0; i < steps; ++i) {
      server.advance(2 * dt); // a room step: two ticks
      x1 += 2 * dt * 3.0;
      x2 += 2 * dt * 1.0;
      std::vector<pose_subject> ents = {subject("~e1", walking(x1, 0, 3.0, 0))};
      if (with_wing)
        ents.push_back(subject("~e2", walking(x2, 5, 1.0, 0)));
      tp.sent.clear();
      relay.step(server, static_cast<std::uint64_t>(i), nullptr, &ents);
      for (const auto &[viewer, snap] : tp.sent) {
        ++snapshots;
        std::vector<cvc::ariadne::pose_sample> out;
        ASSERT_TRUE(dec.decode(snap, out));
        for (const auto &smp : out)
          entity_entries += rc::is_entity_pid(smp.pid) ? 1 : 0;
        cvc::ariadne::apply_pose_samples(client, out, snap.server_tick, &playout);
      }
      playout.pump(app, "r", 2 * dt);
    }
  };
  run(40, true);
  EXPECT_EQ(playout.shown(), (std::vector<std::uint64_t>{1, 2}));
  ASSERT_NE(playout.find(2), nullptr);
  EXPECT_EQ(playout.find(2)->name, "wing");
  // At most every 4 ticks (two room steps) an entity's entry, with the keyframe's.
  EXPECT_GT(snapshots, 0);
  EXPECT_LE(entity_entries, 2 * (40 / 2 + 2));
  EXPECT_GE(entity_entries, 2 * (40 / 2 - 2));
  cvc::physics::pose p1;
  ASSERT_TRUE(playout.pose(1, p1));
  EXPECT_GT(p1.position.x, 1.0) << "it moves";
  EXPECT_LT(std::fabs(p1.position.x - x1), 2.0) << "behind its newest by the playout's delay";
  // The wing goes: off the stream and out of the section; the client drops it.
  rc::write_room_entities(app, "r", {entity(1, "lead")});
  run(10, false);
  EXPECT_EQ(playout.shown(), (std::vector<std::uint64_t>{1}));
  EXPECT_EQ(playout.entities().size(), 1u);
}

// A watcher (room_pose_relay::set_watchers: a host drawing the room's entities without being in
// the room) is sent every entity, each as near -- no area of interest, no distance tiers -- and no
// participant, its stream starting with a keyframe. A participant beside it still gets only the
// entities in its own interest.
TEST(RoomEntities, AWatcherIsSentEveryEntityAndNoParticipant) {
  using cvc::ariadne::holon;
  using cvc::ariadne::holon_role;
  holon server(holon_role::server);
  server.add_participant("p", false, walking(0, 0, 0, 0));
  capture_transport tp;
  tp.connected = {"p", "w"};
  rc::room_pose_relay::config cfg;
  cfg.entity_enter_m = 50.0; // the participant's area of interest
  cfg.entity_near_m = 30.0;  // ... and its distance tiers
  cfg.entity_far_m = 40.0;
  cfg.keyframe_ticks = 1000000; // the first keyframe only, to count the rate alone
  rc::room_pose_relay relay(cfg);
  relay.add_transport(&tp);
  relay.set_watchers({"w"});
  relay.set_rtt("p", 20.0); // a snapshot every step
  relay.set_rtt("w", 20.0);
  std::map<std::string, pose_stream_decoder> dec;
  std::map<std::string, std::map<std::string, int>> got; // viewer -> pid -> entries
  std::vector<cvc::pose_snapshot> to_w;
  const double dt = server.clock().fixed_dt();
  double x = 0.0;
  for (int i = 0; i < 40; ++i) {
    server.advance(2 * dt); // a room step: two ticks
    x += 0.1;
    const std::vector<pose_subject> ents = {subject("~e1", walking(10.0 + x, 0, 3.0, 0)),
                                            subject("~e2", walking(200.0 + x, 0, 3.0, 0)),
                                            subject("~e3", walking(1000.0 + x, 0, 3.0, 0))};
    tp.sent.clear();
    relay.step(server, static_cast<std::uint64_t>(i), nullptr, &ents);
    for (const auto &[viewer, snap] : tp.sent) {
      if (viewer == "w")
        to_w.push_back(snap);
      std::vector<cvc::ariadne::pose_sample> out;
      ASSERT_TRUE(dec[viewer].decode(snap, out)) << viewer;
      for (const auto &smp : out)
        if (!smp.gone)
          ++got[viewer][smp.pid];
    }
  }
  ASSERT_FALSE(to_w.empty());
  EXPECT_EQ(to_w.front().base_seq, 0u) << "its stream starts with a keyframe";
  std::set<std::string> named;
  for (const cvc::pose_entry &e : to_w.front().entries)
    named.insert(e.pid);
  EXPECT_EQ(named, (std::set<std::string>{"~e1", "~e2", "~e3"})) << "every entity, named";
  // 80 ticks: every entity every 4, wherever it is.
  for (const char *e : {"~e1", "~e2", "~e3"}) {
    EXPECT_GE(got["w"][e], 18) << e;
    EXPECT_LE(got["w"][e], 22) << e;
  }
  EXPECT_EQ(got["w"].count("p"), 0u) << "no participant";
  EXPECT_EQ(got["w"].size(), 3u);
  // The participant: itself and the entity in its interest.
  EXPECT_GT(got["p"]["p"], 0);
  EXPECT_GT(got["p"]["~e1"], 0);
  EXPECT_EQ(got["p"].count("~e2"), 0u);
  EXPECT_EQ(got["p"].count("~e3"), 0u);
}

// A watcher is sent its stream with no participant in the room at all.
TEST(RoomEntities, AWatcherAloneIsSent) {
  using cvc::ariadne::holon;
  using cvc::ariadne::holon_role;
  holon server(holon_role::server);
  capture_transport tp;
  tp.connected = {"w"};
  rc::room_pose_relay relay;
  relay.add_transport(&tp);
  relay.set_watchers({"w"});
  relay.set_rtt("w", 20.0);
  pose_stream_decoder dec;
  std::map<std::string, int> got;
  const double dt = server.clock().fixed_dt();
  for (int i = 0; i < 10; ++i) {
    server.advance(2 * dt);
    const std::vector<pose_subject> ents = {subject("~e1", walking(0.1 * i, 0, 3.0, 0))};
    tp.sent.clear();
    relay.step(server, static_cast<std::uint64_t>(i), nullptr, &ents);
    for (const auto &[viewer, snap] : tp.sent) {
      EXPECT_EQ(viewer, "w");
      std::vector<cvc::ariadne::pose_sample> out;
      ASSERT_TRUE(dec.decode(snap, out));
      for (const auto &smp : out)
        ++got[smp.pid];
    }
  }
  EXPECT_GE(got["~e1"], 4);
  EXPECT_EQ(relay.interval_steps("w"), 1u);
}

// A watcher no longer listed is forgotten at the next step, and so is one whose connection
// closed (forget): listed again, its stream starts afresh with a keyframe naming every entity.
TEST(RoomEntities, AWatcherNoLongerListedIsForgotten) {
  using cvc::ariadne::holon;
  using cvc::ariadne::holon_role;
  holon server(holon_role::server);
  capture_transport tp;
  tp.connected = {"w"};
  rc::room_pose_relay relay;
  relay.add_transport(&tp);
  relay.set_rtt("w", 20.0);
  const double dt = server.clock().fixed_dt();
  std::uint64_t step = 0;
  double x = 0.0;
  const auto run = [&](int steps) {
    tp.sent.clear();
    for (int i = 0; i < steps; ++i, ++step) {
      server.advance(2 * dt);
      x += 0.1;
      const std::vector<pose_subject> ents = {subject("~e1", walking(x, 0, 3.0, 0)),
                                              subject("~e2", walking(-x, 5, -3.0, 0))};
      relay.step(server, step, nullptr, &ents);
    }
  };
  const auto starts_afresh = [&]() {
    ASSERT_FALSE(tp.sent.empty());
    const cvc::pose_snapshot &first = tp.sent.front().second;
    EXPECT_EQ(first.base_seq, 0u);
    std::set<std::string> named;
    for (const cvc::pose_entry &e : first.entries)
      named.insert(e.pid);
    EXPECT_EQ(named, (std::set<std::string>{"~e1", "~e2"}));
  };
  relay.set_watchers({"w"});
  run(10);
  starts_afresh();
  EXPECT_NE(tp.sent.back().second.base_seq, 0u) << "then differences";
  // Off the list: nothing more, and its viewer goes.
  relay.set_watchers({});
  run(5);
  EXPECT_TRUE(tp.sent.empty());
  EXPECT_EQ(relay.interval_steps("w"), 0u);
  relay.set_watchers({"w"});
  run(5);
  starts_afresh();
  // Its connection closed: forgotten at once, and no longer a watcher until listed again.
  relay.forget("w");
  EXPECT_EQ(relay.interval_steps("w"), 0u);
  run(5);
  EXPECT_TRUE(tp.sent.empty());
  relay.set_watchers({"w"});
  run(5);
  starts_afresh();
}

// A participant that is also listed as a watcher is sent as a participant, in one stream.
TEST(RoomEntities, AParticipantThatWatchesGetsOneStream) {
  using cvc::ariadne::holon;
  using cvc::ariadne::holon_role;
  holon server(holon_role::server);
  server.add_participant("p", false, walking(0, 0, 0, 0));
  capture_transport tp;
  tp.connected = {"p"};
  rc::room_pose_relay relay;
  relay.add_transport(&tp);
  relay.set_watchers({"p"});
  relay.set_rtt("p", 20.0);
  pose_stream_decoder dec;
  std::map<std::string, int> got;
  const double dt = server.clock().fixed_dt();
  for (int i = 0; i < 20; ++i) {
    server.advance(2 * dt);
    const std::vector<pose_subject> ents = {subject("~e1", walking(0.1 * i, 0, 3.0, 0))};
    tp.sent.clear();
    relay.step(server, static_cast<std::uint64_t>(i), nullptr, &ents);
    EXPECT_LE(tp.sent.size(), 1u) << "one snapshot a step";
    for (const auto &[viewer, snap] : tp.sent) {
      std::vector<cvc::ariadne::pose_sample> out;
      ASSERT_TRUE(dec.decode(snap, out)) << "one stream, in step";
      for (const auto &smp : out)
        ++got[smp.pid];
    }
  }
  EXPECT_GT(got["p"], 0) << "itself: a participant's stream";
  EXPECT_GT(got["~e1"], 0);
}

// ---------------------------------------------------------------------------------------------
// humanoid@1's joint block (humanoid_pose.h) in the stream: an optional block in a participant's
// entries (pose_entry::joints, the wire's PoseEntry.joints), absolute, at most every
// joints_interval ticks to each viewer.

namespace {
std::string g1_block(double knee) {
  cvc::ariadne::humanoid_pose p;
  p.pelvis = vec3{0.0, 0.0, 0.75};
  p.joints.assign(29, 0.0);
  p.joints[3] = knee;
  return cvc::ariadne::encode_humanoid_pose(p);
}
pose_subject g1_subject(const body_state &s, double knee) {
  pose_subject p = subject("g1", s);
  p.joints = g1_block(knee);
  return p;
}

// What a pose snapshot costs on the wire (the PoseSnapshot protobuf, which proto3 writes field by
// field: a tag, then a varint, a zigzag varint or a length and bytes; a zero is not written).
std::size_t varint_size(std::uint64_t v) {
  std::size_t n = 1;
  while (v >= 0x80) {
    v >>= 7;
    ++n;
  }
  return n;
}
std::size_t sint_field(std::uint32_t field, std::int32_t v) {
  if (v == 0)
    return 0;
  const auto z = static_cast<std::uint32_t>((static_cast<std::uint32_t>(v) << 1) ^
                                            static_cast<std::uint32_t>(v >> 31));
  return varint_size(field << 3) + varint_size(z);
}
std::size_t uint_field(std::uint32_t field, std::uint64_t v) {
  return v == 0 ? 0 : varint_size(field << 3) + varint_size(v);
}
std::size_t bytes_field(std::uint32_t field, const std::string &s) {
  return s.empty() ? 0 : varint_size(field << 3) + varint_size(s.size()) + s.size();
}
std::size_t wire_size(const cvc::pose_entry &e) {
  return uint_field(1, e.slot) + bytes_field(2, e.pid) + sint_field(3, e.x) + sint_field(4, e.y) +
         sint_field(5, e.z) + sint_field(6, e.vx) + sint_field(7, e.vy) + sint_field(8, e.vz) +
         sint_field(9, e.qw) + sint_field(10, e.qx) + sint_field(11, e.qy) + sint_field(12, e.qz) +
         sint_field(13, e.wx) + sint_field(14, e.wy) + sint_field(15, e.wz) +
         sint_field(16, e.steer) + bytes_field(17, e.joints);
}
} // namespace

// The block comes with a participant's first entry, then when it changed and joints_interval
// ticks have passed (in an entry of its own when the pose did not move), and with a keyframe; an
// entry carries none otherwise. The decoder hands each one back on its sample.
TEST(PoseStream, AHumanoidsJointsRideItsEntries) {
  pose_stream_encoder enc;
  enc.set_joints_interval(4);
  pose_stream_decoder dec;
  std::vector<cvc::ariadne::pose_sample> out;
  cvc::pose_snapshot s = enc.encode(10, {g1_subject(walking(0, 0, 0, 0), 0.3)}, 120);
  enc.commit();
  EXPECT_NE(s.carries & cvc::pose_snapshot::kCarriesJoints, 0u);
  ASSERT_EQ(s.entries.size(), 1u);
  EXPECT_EQ(s.entries[0].joints, g1_block(0.3)) << "named, with its block";
  ASSERT_TRUE(dec.decode(s, out));
  ASSERT_EQ(out.size(), 1u);
  EXPECT_EQ(out[0].joints, g1_block(0.3));

  s = enc.encode(12, {g1_subject(walking(0, 0, 0, 0), 0.4)}, 120);
  enc.commit(); // the relay sends no empty snapshot; here it is applied, to keep the seqs in step
  EXPECT_TRUE(s.entries.empty()) << "changed, but 2 ticks after the last: not yet";
  ASSERT_TRUE(dec.decode(s, out));
  s = enc.encode(14, {g1_subject(walking(0, 0, 0, 0), 0.4)}, 120);
  enc.commit();
  ASSERT_EQ(s.entries.size(), 1u) << "4 ticks: an entry for the block alone";
  EXPECT_EQ(s.entries[0].joints, g1_block(0.4));
  EXPECT_EQ(s.entries[0].x, 0) << "the pose did not move";
  out.clear();
  ASSERT_TRUE(dec.decode(s, out));
  ASSERT_EQ(out.size(), 1u);
  EXPECT_EQ(out[0].joints, g1_block(0.4));
  EXPECT_NEAR(out[0].state.position.x, 0.0, 1e-9);

  s = enc.encode(20, {g1_subject(walking(0, 0, 0, 0), 0.4)}, 120);
  enc.commit();
  EXPECT_TRUE(s.entries.empty()) << "the same block: nothing";
  ASSERT_TRUE(dec.decode(s, out));
  s = enc.encode(21, {g1_subject(walking(0.5, 0, 1, 0), 0.4)}, 120);
  enc.commit();
  ASSERT_EQ(s.entries.size(), 1u);
  EXPECT_TRUE(s.entries[0].joints.empty()) << "it moved; its block did not change";
  out.clear();
  ASSERT_TRUE(dec.decode(s, out));
  EXPECT_TRUE(out[0].joints.empty()) << "none in this entry: the last one holds";

  enc.reset();
  s = enc.encode(30, {g1_subject(walking(0.5, 0, 1, 0), 0.4)}, 120);
  ASSERT_EQ(s.entries.size(), 1u);
  EXPECT_EQ(s.entries[0].joints, g1_block(0.4)) << "a keyframe names it again, with its block";
}

// A reader that does not know the block (an older client: the wire field is unknown to it, and
// protobuf skips it) reads every pose exactly as from a stream without blocks; and a client of
// this build reading an older relay (no kCarriesJoints, no blocks) gets the poses and no joints.
TEST(PoseStream, AReaderWithoutTheBlockReadsThePoseAsBefore) {
  pose_stream_encoder with, without;
  with.set_joints_interval(4);
  pose_stream_decoder stripped_dec, plain_dec;
  std::map<std::string, body_state> stripped_seen, plain_seen;
  for (std::uint64_t tick = 1; tick <= 60; ++tick) {
    const double t = 0.01 * static_cast<double>(tick);
    const body_state g = walking(0.6 * t, 0.1 * t, 0.6, 0.1, 0.2 * t);
    const body_state w = walking(3.0 - t, 1.0, -1.0, 0.0);
    pose_subject plain_g1 = subject("g1", g);
    std::vector<pose_subject> joints_subjects{g1_subject(g, 0.3 + 0.5 * t), subject("w", w)};
    cvc::pose_snapshot a = with.encode(tick, joints_subjects, 120);
    with.commit();
    cvc::pose_snapshot b = without.encode(tick, {plain_g1, subject("w", w)}, 120);
    without.commit();
    for (cvc::pose_entry &e : a.entries)
      e.joints.clear(); // what a reader that skips the field has
    a.carries &= ~cvc::pose_snapshot::kCarriesJoints;
    std::vector<cvc::ariadne::pose_sample> sa, sb;
    ASSERT_TRUE(stripped_dec.decode(a, sa)) << tick;
    ASSERT_TRUE(plain_dec.decode(b, sb)) << tick;
    for (const auto &x : sa)
      stripped_seen[x.pid] = x.state;
    for (const auto &x : sb)
      plain_seen[x.pid] = x.state;
    ASSERT_EQ(stripped_seen.size(), plain_seen.size());
    for (const auto &[pid, st] : plain_seen) {
      EXPECT_EQ(stripped_seen[pid].position.x, st.position.x) << pid << " at " << tick;
      EXPECT_EQ(stripped_seen[pid].position.y, st.position.y) << pid << " at " << tick;
      EXPECT_EQ(stripped_seen[pid].rotation.z, st.rotation.z) << pid << " at " << tick;
    }
  }
  // An older relay's snapshot: poses, no blocks.
  cvc::ariadne::holon client(cvc::ariadne::holon_role::client);
  client.add_participant("me", true, walking(0, 0, 0, 0));
  client.add_participant("g1", false, walking(5, 0, 0, 0), /*pose_known=*/false);
  pose_stream_encoder old_relay;
  pose_stream_decoder dec;
  cvc::pose_snapshot old = old_relay.encode(50, {subject("g1", walking(5.2, 0, 1, 0))}, 120);
  old.carries = cvc::pose_snapshot::kCarriesMotion;
  EXPECT_EQ(cvc::ariadne::apply_pose_snapshot(client, dec, old), 1u);
  EXPECT_NEAR(client.state("g1").position.x, 5.2, 1e-9);
  cvc::ariadne::humanoid_pose none;
  EXPECT_FALSE(client.humanoid_pose("g1", none)) << "no block: drawn as its box";
}

// A client takes a peer's block from its stream into its holon (holon::humanoid_pose), at the
// snapshot's tick; an older one arriving late (the fast lane) does not replace a newer one.
TEST(PoseStream, AClientTakesAHumanoidsJointsFromItsStream) {
  cvc::ariadne::holon client(cvc::ariadne::holon_role::client);
  client.add_participant("me", true, walking(0, 0, 0, 0));
  client.add_participant("g1", false, walking(5, 0, 0, 0), /*pose_known=*/false);
  pose_stream_encoder enc;
  pose_stream_decoder dec;
  const cvc::pose_snapshot s = enc.encode(50, {g1_subject(walking(5.2, 0, 1, 0), 0.7)}, 120);
  EXPECT_EQ(cvc::ariadne::apply_pose_snapshot(client, dec, s), 1u);
  cvc::ariadne::humanoid_pose j;
  ASSERT_TRUE(client.humanoid_pose("g1", j));
  EXPECT_EQ(j.tick, 50u);
  ASSERT_EQ(j.joints.size(), 29u);
  EXPECT_NEAR(j.joints[3], 0.7, 1e-4);
  EXPECT_NEAR(j.pelvis.z, 0.75, 6e-4);
  cvc::ariadne::humanoid_pose older = j;
  older.tick = 40;
  older.joints[3] = 0.1;
  client.apply_humanoid_pose("g1", older);
  ASSERT_TRUE(client.humanoid_pose("g1", j));
  EXPECT_EQ(j.tick, 50u) << "a late, older block is ignored";
  client.apply_humanoid_pose("stranger", older); // not a participant here: ignored
}

// A G1 in the relay's server holon reaches a viewer's client through room_pose_relay: its block
// about 30 times a second (joints_interval_ticks 4 at 120 Hz, the room stepping every 2 ticks), the
// client's copy matching the robot to the block's steps. The wire cost of an entry with and
// without one, against the room-tree key the block used to be (a "g1 <tick> <base64>" leaf written
// to every client at 30 Hz, whatever it could see).
TEST(PoseStream, TheRelaySendsAG1sJointsToItsViewers) {
  if (!cvc::physics::g1_walker::available() || std::string(CVC_MUJOCO_MENAGERIE_DIR).empty())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  cvc::ariadne::holon_config cfg;
  cfg.physics = true;
  cfg.mujoco_menagerie = CVC_MUJOCO_MENAGERIE_DIR;
  cvc::ariadne::world_rules &r = cfg.rules;
  r.controllers.push_back(cvc::ariadne::avatar_controller{
      "humanoid@1", "humanoid", 1, {{"max_vx", 1.0}, {"walk_speed", 0.8}}});
  r.archetypes.front().controllers = {"humanoid@1"};
  r.archetypes.front().body = cvc::ariadne::avatar_body{35.0, 0.45, 1.32};
  cvc::ariadne::holon server(cvc::ariadne::holon_role::server, cfg);
  if (!server.physics())
    GTEST_SKIP() << "no Jolt backend in this build";
  cvc::ariadne::avatar_static ground;
  ground.center = vec3{0.0, 0.0, -0.1};
  ground.half_extents = vec3{20.0, 20.0, 0.1};
  ground.ground = true;
  server.set_statics({ground}, 1);
  body_state a, b;
  a.position = vec3{0.0, 0.0, 0.0};
  b.position = vec3{3.0, 3.0, 0.0};
  server.add_participant("A", false, a);
  server.add_participant("B", false, b);
  ASSERT_NE(server.walker("A"), nullptr);
  server.set_intent("A", cvc::ariadne::avatar_intent{vec3{0.6, 0.0, 0.0}});
  capture_transport tp;
  tp.connected = {"A", "B"};
  cvc::ariadne::conference::room_pose_relay relay;
  relay.add_transport(&tp);
  relay.set_rtt("B", 20.0); // every room step
  cvc::ariadne::holon viewer(cvc::ariadne::holon_role::client);
  viewer.add_participant("B", true, b);
  viewer.add_participant("A", false, a, /*pose_known=*/false);
  pose_stream_decoder dec;
  const double dt = server.clock().fixed_dt();
  int blocks = 0;
  std::size_t with_bytes = 0, without_bytes = 0;
  int with_n = 0, without_n = 0;
  for (std::uint64_t step = 0; step < 120; ++step) { // 2 s: the room steps every 2 ticks
    server.advance(2 * dt);
    tp.sent.clear();
    relay.step(server, step, nullptr);
    for (const auto &[to, snap] : tp.sent) {
      if (to != "B")
        continue;
      for (std::size_t i = 0; i < snap.entries.size(); ++i) {
        const cvc::pose_entry &e = snap.entries[i];
        if (!e.pid.empty())
          continue; // a slot's first, absolute entry: not what an update costs
        if (!e.joints.empty()) {
          with_bytes += wire_size(e);
          ++with_n;
        } else if (e.x != 0 || e.y != 0) {
          without_bytes += wire_size(e);
          ++without_n;
        }
      }
      for (const cvc::pose_entry &e : snap.entries)
        blocks += e.joints.empty() ? 0 : 1;
      ASSERT_GT(cvc::ariadne::apply_pose_snapshot(viewer, dec, snap), 0u);
    }
  }
  cvc::ariadne::humanoid_pose there, here;
  ASSERT_TRUE(server.humanoid_pose("A", there));
  ASSERT_TRUE(viewer.humanoid_pose("A", here));
  EXPECT_LE(there.tick - here.tick, 4u) << "B's copy is at most one block behind";
  ASSERT_EQ(here.joints.size(), 29u);
  // Blocks to B: A's and its own (B is a robot too, standing), each about 30 a second.
  std::printf("humanoid joints in the stream: %d blocks to one viewer in 2 s; an update entry %.1f "
              "bytes with a block, %.1f without; the block %zu bytes; the old tree leaf's value "
              "%zu characters\n",
              blocks, with_n ? static_cast<double>(with_bytes) / with_n : 0.0,
              without_n ? static_cast<double>(without_bytes) / without_n : 0.0,
              cvc::ariadne::encode_humanoid_pose(there).size(),
              std::string("g1 ").size() + std::to_string(there.tick).size() + 1 + 96);
  EXPECT_GE(blocks, 2 * 58);
  EXPECT_LE(blocks, 2 * 62);
  EXPECT_GT(with_n, 0);
}

// A snapshot as one transport Frame's bytes (pose_snapshot.h encode_pose_snapshot_frame): what a
// relay's WebSocket message carries and `cvc mujoco walk --record` writes, for readers that are
// not libcvc transports (CVC-DBG/unreal_simulator's CvcPose decodes these bytes itself).
TEST(PoseStream, ASnapshotIsOneTransportFrame) {
  pose_stream_encoder enc;
  enc.set_joints_interval(4);
  cvc::pose_snapshot s = enc.encode(10,
                                    {g1_subject(walking(1.25, -0.5, 0.3, -0.1, 0.7), 0.3),
                                     subject("b", walking(-2000.0, 3.0, 0.0, 0.0, -2.0))},
                                    120);
  s.gone = {7, 300, 70000};
  const std::string bytes = cvc::encode_pose_snapshot_frame(s);
  if (bytes.empty())
    GTEST_SKIP() << "a build without the transports' protobuf";
  cvc::pose_snapshot back;
  ASSERT_TRUE(cvc::decode_pose_snapshot_frame(bytes.data(), bytes.size(), back));
  EXPECT_EQ(back.server_tick, s.server_tick);
  EXPECT_EQ(back.seq, s.seq);
  EXPECT_EQ(back.base_seq, s.base_seq);
  EXPECT_EQ(back.carries, s.carries);
  EXPECT_EQ(back.gone, s.gone);
  ASSERT_EQ(back.entries.size(), s.entries.size());
  for (std::size_t i = 0; i < s.entries.size(); ++i) {
    const cvc::pose_entry &a = s.entries[i], &b = back.entries[i];
    EXPECT_EQ(b.slot, a.slot);
    EXPECT_EQ(b.pid, a.pid);
    EXPECT_EQ(std::vector<std::int32_t>({b.x, b.y, b.z, b.vx, b.vy, b.vz, b.qw, b.qx, b.qy, b.qz,
                                         b.wx, b.wy, b.wz, b.steer}),
              std::vector<std::int32_t>({a.x, a.y, a.z, a.vx, a.vy, a.vz, a.qw, a.qx, a.qy, a.qz,
                                         a.wx, a.wy, a.wz, a.steer}));
    EXPECT_EQ(b.joints, a.joints);
  }
  EXPECT_EQ(back.entries[0].joints, g1_block(0.3));
  EXPECT_EQ(back.entries[1].x, -2000000) << "a negative millimetre count, zigzagged";

  cvc::pose_snapshot untouched;
  untouched.seq = 99;
  EXPECT_FALSE(cvc::decode_pose_snapshot_frame(bytes.data(), 3, untouched)) << "cut short";
  const std::string not_a_frame = "\xff\xff\xff";
  EXPECT_FALSE(cvc::decode_pose_snapshot_frame(not_a_frame.data(), not_a_frame.size(), untouched));
  EXPECT_EQ(untouched.seq, 99u);
}
