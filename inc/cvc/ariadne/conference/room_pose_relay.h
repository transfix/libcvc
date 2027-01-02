/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_CONFERENCE_ROOM_POSE_RELAY_H__
#define __CVC_ARIADNE_CONFERENCE_ROOM_POSE_RELAY_H__

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
struct pose_snapshot;
class state_transport;
namespace ariadne {
class holon;
struct pose_subject;
namespace conference {
class aoi_snapshot;

// How many room steps apart a viewer is sent pose snapshots, from its link's round trip (ms; < 0
// before one is measured): every step (60 Hz at the relay's 60 Hz room step) under 80 ms, every
// second one under 160 ms, every third beyond (or not measured yet: 30 Hz). On a short round
// trip the time between snapshots is most of what a peer is shown behind, so a fast link gets them
// as often as the room steps; a long one says the path is slower or busier, and gets fewer.
// `current` (0 = none yet) holds within 10% of a threshold, so a round trip hovering at one does
// not flip the rate.
std::uint32_t pose_send_interval_steps(double rtt_ms, std::uint32_t current = 0) noexcept;

// Whether an entity is in a viewer's area of interest (room_pose_relay's entity_enter_m): it comes
// in at once within ENTER_M of the viewer, and goes out only once it has been past EXIT_M for
// DWELL_TICKS on end -- coming back inside EXIT_M meanwhile restarts the count -- so one that
// hovers at the edge does not flicker in and out. Advances S to TICK; whether it is in now.
struct entity_interest {
  bool in = false;
  bool beyond = false;            // past exit_m since beyond_since
  std::uint64_t beyond_since = 0; // the tick it went past exit_m
};
bool step_entity_interest(entity_interest &s, double d, double enter_m, double exit_m,
                          std::uint64_t tick, std::uint64_t dwell_ticks) noexcept;

// An unreliable path to some viewers: the fast lane's pose lanes (room_lane.h). A viewer it
// carries gets its snapshots there instead of on its connection, from an ACKED stream
// (pose_stream_encoder::set_acked): each one differs from the last the viewer acknowledged, so one
// that is lost is never waited for. Asked on the relay's main loop.
class pose_snapshot_lane {
public:
  virtual ~pose_snapshot_lane() = default;
  // Whether `pid` has a pose lane open now.
  virtual bool carries(const std::string &pid) const = 0;
  // Send `snap` on `pid`'s lane; false when the lane could not take it (closed, or full).
  virtual bool send(const std::string &pid, const cvc::pose_snapshot &snap) = 0;
};

// The relay's pose stream (pose_stream.h): every room step, each viewer that is due gets ONE
// pose_snapshot of the participants it sees, written to its own connection on whichever transport
// has it. Due: every pose_send_interval_steps(its round trip) steps. What it sees, by the area of
// interest's tier for the pair (none: all inner): an inner participant is in each of its
// snapshots that it moved for, and every one a second while still (a heartbeat); a middle or
// outer one only every `push_interval_ticks`, as the room tree pushes went. Itself is in its own
// snapshots too (its client reconciles its prediction to it). Every `keyframe_ticks` a viewer's
// snapshot restarts its stream with every participant it sees, absolute: a client that lost its
// place (a snapshot that went into a connection as it died) is back in step within that.
//
// The room's entities (room_entities.h: the vehicles the relay's document runs) ride the same
// snapshots, under their entity pids: all of those a viewer sees are in its keyframes, and one
// that is no longer given is in the next snapshot's gone. How often, by its distance from the
// viewer's avatar (XY): within `entity_near_m` at most every `entity_interval_ticks` (they move
// all the time, so a heartbeat never comes into it), within `entity_far_m` every
// `push_interval_ticks` (as a far participant), beyond it every `entity_beyond_factor` times that.
// entity_near_m 0 makes every entity near every viewer.
//
// Which ones a viewer sees (ARIADNE_WORLDS.md section 18.7, an area of interest for entities):
// with `entity_enter_m` 0 (the default) every one; else those in its area of interest
// (step_entity_interest, from where the viewer is: its vehicle's place while it drives one). One
// that goes out is in the viewer's next snapshot's gone, and its client lets it go (no body, no
// drawing); coming back, it is named again where it is. Always in: the entity the viewer drives
// or is, and, with `entity_ridden_for_all`, every entity any participant drives or is -- the
// participants themselves are never dropped, so neither is the car one sits in.
//
// Watchers (set_watchers) are viewers that are not participants: a connection that draws the
// room's entities without being in the room (a relay: document's host with entities: true, which
// marks itself with room_watch). A watcher is sent the entities alone, never a participant, and
// every one of them as near -- it stands nowhere, so it has no area of interest and no distance
// tiers -- at most every `entity_interval_ticks`, keyframed every `keyframe_ticks` as any viewer,
// at its round trip's rate, always on its connection (never a pose lane).
class room_pose_relay {
public:
  struct config {
    std::uint64_t heartbeat_ticks = 120;    // a still participant's entry, at least this often
    std::uint64_t push_interval_ticks = 24; // middle/outer pairs (aoi_pose_push_interval_ticks)
    std::uint64_t keyframe_ticks = 240;     // a restart of each viewer's stream, this often
    std::uint64_t entity_interval_ticks = 4; // an entity's entry, at most this often (30 Hz)
    // A humanoid's joint block (humanoid@1) in its entries, at most this often to each viewer (30
    // Hz at 120 Hz; pose_stream_encoder::set_joints_interval).
    std::uint64_t joints_interval_ticks = 4;
    double entity_near_m = 0.0;              // 0: every entity is near (aoi_params' inner)
    double entity_far_m = 0.0;               // aoi_params' middle
    std::uint64_t entity_beyond_factor = 4;
    double entity_enter_m = 0.0;          // 0: every entity to every viewer
    double entity_exit_m = 0.0;           // < entity_enter_m: entity_enter_m
    std::uint64_t entity_dwell_ticks = 0; // past entity_exit_m this long, an entity goes out
    bool entity_ridden_for_all = true;    // a driven or embodied entity is in every viewer's
  };
  explicit room_pose_relay(config c);
  room_pose_relay();
  ~room_pose_relay();
  room_pose_relay(const room_pose_relay &) = delete;
  room_pose_relay &operator=(const room_pose_relay &) = delete;

  // A new config (the world's rate changed: its cadences in the new ticks), and every viewer's
  // stream restarted: its next snapshot is a keyframe, everyone it sees named and absolute.
  void restart(config c);

  // A transport whose connections carry the snapshots. Null or a repeat: ignored.
  void add_transport(cvc::state_transport *tp);

  // The pose lane (null: none, the default). A viewer whose lane is open switches to an acked
  // stream there, with a keyframe; one whose lane closes switches back the same way. It must
  // outlive the relay, or be cleared first.
  void set_lane(pose_snapshot_lane *lane);
  // `pid` applied lane snapshot `seq` (its ack). Any thread: taken at the next step.
  void acknowledge(const std::string &pid, std::uint32_t seq);

  // The watchers from now on (see the class comment): pids sent the room's entities without being
  // participants. A pid that is also a participant of the server is sent as a participant, in one
  // stream. Replaces the last list; one no longer listed (and not a participant) is forgotten at
  // the next step, so a stream it is listed for again starts with a keyframe.
  void set_watchers(std::vector<std::string> pids);
  // PID's connection closed: its stream is dropped now, not at the next step, so a connection back
  // on the same pid starts with a keyframe rather than deltas against the old one's; and it is no
  // longer a watcher until set_watchers lists it again.
  void forget(const std::string &pid);

  // `pid`'s measured round trip, in ms (the transports' link reports): sets its rate.
  void set_rtt(const std::string &pid, double rtt_ms);
  // The steps between `pid`'s snapshots now (0 for a pid it has not seen).
  std::uint32_t interval_steps(const std::string &pid) const;

  // Room step number `step` (counting up by one), after server_pump: the due viewers' snapshots of
  // SERVER's participants, each tiered by `aoi` (null: all inner), and of `entities` (null: none;
  // their pids are entity pids, posed as of now). A viewer is any participant of SERVER, and any
  // watcher (set_watchers), which is sent the entities alone; one that is neither any more is
  // forgotten.
  void step(const holon &server, std::uint64_t step, const aoi_snapshot *aoi,
            const std::vector<pose_subject> *entities = nullptr);

  struct stats {
    std::uint64_t snapshots = 0; // written (one per viewer's connection)
    std::uint64_t entries = 0;   // in them
    std::uint64_t unsent = 0;    // due, but no transport could write it (carried by the next)
    std::uint64_t lane = 0;      // of the snapshots, those sent on a pose lane
    std::uint64_t acks = 0;      // lane acks that moved a viewer's base
    std::uint64_t entity_in = 0; // (viewer, entity) pairs that came into interest
    std::uint64_t entity_out = 0; // ... and went out of it
  };
  stats take_stats();

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_CONFERENCE_ROOM_POSE_RELAY_H__
