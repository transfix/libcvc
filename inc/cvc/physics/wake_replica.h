/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// wake_replica.h — a mirror of a relay's wake on a client (One World C6, ARIADNE_WORLDS.md 18.10;
// OCEAN-AND-WEATHER-ROADMAP.md R2): the relay's field::wake run again from the poses of the bodies
// that made it, and what a client's worlds read of it (field::followed_wake).
//
// A wake is the bodies that made it. A client does not run a wake of its own from its own
// predicted bodies (they are not the relay's, and a world reading its own waves would price them
// twice); it runs the relay's from the streamed poses of the relay's bodies, the relay telling it
// only where its window is and when its waves step (its record: wake_info::ci, cj, count and
// period_steps):
//
//   cvc::physics::wake_replica mirror(water.wake, fixed_dt);  // the relay's wake and physics step
//   mirror.set_phase(record_phase);                 // a tick the relay's waves stepped at
//   mirror.pin(true, record_ci, record_cj, record_moved_at);  // where the relay's window is
//   const auto hull = cvc::physics::wake_shape::of(boat.hull); // once per body
//   mirror.step(tick, tick * fixed_dt, {{relay_id, hull, pose.position, pose.rotation}}, water);
//   water.followed_wake = mirror.follow(my_relay_id); // what a client world reads, less its own
//   water.wake = {};                                  // and it runs none of its own
//
// It runs the relay's own code (the field step's fluid_wake, built without FMA contraction), its
// window pinned in place of the placement search. So with the relay's poses to the bit (and its
// field time, field box and sea) its waves are the relay's to the bit; with poses quantized as the
// pose stream sends them (mm, rotations to 1/32767) they are near them (PhysicsWakeReplica pins
// the gap). The bodies' sources it never heard (those the client sees late, or not at all) are
// missing from its waves.
//
// Time is the shared clock's: tick k at field time k fixed_dt (world_clock::t; a relay's world
// follows that clock, and a client's sets its field time so). The relay's waves step at its wave
// ticks, phase + j period_steps() for every whole j; a wave step at tick w is part of the physics
// step from w: it hears the bodies where they are at w, at the field time of w. step(tick) takes
// the mirror through each wave tick after its last, up to `tick`, with the poses given (the same
// poses for every one of them when it was called late).
//
// What a world reads: follow(own).at(t) is the frame for the latest wave tick w at or before t's
// tick, its waves less body `own`'s (a client's own body's, as the relay's body reads them). At the
// mirror's last wave step it is the waves less own's to the bit; at a later w it is the others'
// waves stepped on from there with no sources (the waves are linear, so that is what the relay's
// would be without new sources), made a step at a time as the asks move on; at an earlier w the
// frame it gave for w before (the last few it gave are kept), else its waves at its last step (it
// cannot step back). A world holds one frame per step.
//
// Threads: the calls take the mirror's lock, and so do its follows' at(), so a client may step the
// mirror on one thread while its worlds read on another. A follow holds the mirror's state: it
// reads on (from the last wave step) after the mirror is gone.
//
// Cost: as the relay's wake for the bodies it hears (a wave step about one cvc::ocean::ewave step
// per state, 0.16-0.22 ms at 64^2), and per follow one more step and one frame (6 cells^2 doubles
// at the top, 5 per depth kept) a wave step ahead.

#ifndef __CVC_PHYSICS_WAKE_REPLICA_H__
#define __CVC_PHYSICS_WAKE_REPLICA_H__

#include <cstdint>
#include <cvc/physics/body.h>
#include <cvc/physics/field.h>
#include <cvc/physics/fluid_surface.h>
#include <cvc/physics/immersion.h>
#include <cvc/physics/types.h>
#include <memory>
#include <vector>

namespace cvc {
namespace physics {

// A body as a wake hears it, made once from what it was added as: its outline (its hull where it
// has one, else its shape: immersion.h) and the box the field step keeps round its cells (their
// body-local bounds, with the hull's vertices, and a cell's size), from which it boxes the body at
// each pose as the field step does. A box's, a sphere's and a hull body's box are the field step's
// to the bit; a convex hull's cells without a hull are those inside its faces (the engine's test of
// them, which the field step asks, may differ for a cell on a face).
struct wake_shape {
  std::shared_ptr<const immersion_body> outline; // null: its outline does not cut (no waves)
  vec3 lo, hi;                                   // its cells' centres' bounds, body-local
  vec3 cell;                                     // a cell's size along the body's axes
  bool hull = false; // a boat (it has a hull): boats take free slots first
  // Null for a body no fluid pushes (not dynamic, a mesh or terrain).
  static std::shared_ptr<const wake_shape> of(const body_desc &d);
};

// One body as the mirror hears it at a tick.
struct wake_source {
  std::uint32_t id = 0;                    // the relay's body id (its record's slot table)
  std::shared_ptr<const wake_shape> shape; // null: not heard
  vec3 position;                           // its origin (the shape's), world metres
  quat rotation;
  bool active = true; // awake on the relay: it makes waves (the record: a source now)
};

class wake_replica {
public:
  // A body id no body has: follow(kNobody) reads every body's waves.
  static constexpr std::uint32_t kNobody = 0xffffffffu;
  // At most this many wave steps a frame is made ahead of the mirror's last (a later ask reads no
  // waves), and a step() this many or more behind lets its waves go and starts afresh.
  static constexpr int kAheadMost = 128;
  // The frames kept for each follow's own body, the latest by wave tick.
  static constexpr int kKept = 8;

  // A mirror of the wake with parameters `p` (the relay's field::wake, its shore included), for
  // physics steps of `fixed_dt` seconds under gravity of `gravity` m/s^2 (the relay world's |g|).
  // Throws cvc::physics_error for parameters a wake refuses, or a fixed_dt not finite and > 0.
  wake_replica(const field_wake &p, double fixed_dt, double gravity = 9.80665);
  ~wake_replica();
  wake_replica(const wake_replica &) = delete;
  wake_replica &operator=(const wake_replica &) = delete;

  const field_wake &params() const;
  double fixed_dt() const;
  // The physics steps between two of the waves' steps (wake_info::period_steps).
  std::uint64_t period_steps() const;

  // A tick at which the relay's waves stepped (its record's phase: a relay world at tick T whose
  // wake has seen `count` steps stepped them at T - count). Until it is given, step() steps
  // nothing.
  void set_phase(std::uint64_t tick);
  // The relay's window from its wave step at tick `from` on: `placed`, cell (0, 0) at world cell
  // (ci, cj) (wake_info::ci and cj). Before any pin holds the window is not placed, and the mirror
  // makes no waves. A pin from a tick the mirror has stepped past holds from its next wave step.
  // Throws cvc::physics_error for a cell out of range.
  void pin(bool placed, std::int64_t ci, std::int64_t cj, std::uint64_t from = 0);

  // Takes the mirror to `tick` (t: the field time there): through each of the relay's wave ticks
  // after its last up to `tick` (only the latest, the first time or after a restart), hearing
  // `sources` at each, in the fluid whose surface is `sea` and whose box is lo .. hi (the relay's
  // water field's: field_step's box is its volume's bounding box). Returns the wave steps taken.
  // Throws cvc::physics_error for a body id given twice.
  int step(std::uint64_t tick, double t, const std::vector<wake_source> &sources,
           const fluid_surface &sea, const vec3 &lo, const vec3 &hi);
  // The same in a fluid field's water (its surface and its volume's box), the relay's water as the
  // client's document has it. Throws cvc::physics_error for a field with no surface or no volume.
  int step(std::uint64_t tick, double t, const std::vector<wake_source> &sources,
           const field &water);
  // Lets every wave go (a mirror that fell behind, a relay that started its wake again): the next
  // step() starts afresh at its latest wave tick. The phase and the pins are kept.
  void restart();

  // Whether it has stepped, and the tick of its last wave step.
  bool stepped() const;
  std::uint64_t last_step() const;
  // Its window and sources now, as world::field_wake_info gives a world's (count is 0: the
  // relay's phase is its count).
  wake_info info() const;
  // The height (m) of all its waves at (x, y), as world::field_wake_height gives a world's.
  double height(double x, double y) const;
  // Its waves less body `own`'s, m wave steps on from its last with no sources, as a frame (null
  // before it has stepped or placed its window, or with no waves).
  std::shared_ptr<const wake_frame> ahead(std::uint32_t own, int m) const;
  // What a client world whose own body is the relay's `own` reads (field::followed_wake).
  std::shared_ptr<const wake_follow> follow(std::uint32_t own) const;

private:
  struct core;
  class follower;
  std::shared_ptr<core> _core;
};

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_WAKE_REPLICA_H__
