/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A room's wakes (ARIADNE_WORLDS.md section 18.10, C6): what a client needs to run the relay's
// wake itself. A wake is the bodies that made it (OCEAN-AND-WEATHER-ROADMAP.md R2): the relay's
// world steps its water's waves from its floating bodies (field::wake), and a client regenerates
// them from the same bodies' streamed poses (cvc::physics::wake_replica) rather than receiving the
// waves. The relay publishes, for each water whose wake is on, a small record that changes only
// when its window moves or its wave-makers change:
//
//   conf.rooms.<room>.wakes.w<i>.{ node, cells, cell, depth, period, damping_k2, damping,
//                                  sponge_cells, sponge_rate, samples, max_sources, shore,
//                                  placed, ci, cj, moved_at, phase, period_steps, sources }
//   conf.rooms.<room>.wakes.{ n, epoch, at, rev }
//
// `phase` is a tick of the room's clock at which the waves stepped (they step every period_steps
// after it), `moved_at` the wave tick the window last moved at, and `sources` the bodies making
// waves now, in the relay's body-id order, each with the pid it rides the pose stream under
// (entity_pid for a vehicle or boat, a participant's pid for its avatar, world_person_pid for one
// of the world's people; empty for a body no client is sent: a scene's boat node, a crate).

#ifndef __CVC_ARIADNE_CONFERENCE_ROOM_WAKES_H__
#define __CVC_ARIADNE_CONFERENCE_ROOM_WAKES_H__

#include <cstdint>
#include <cvc/ariadne/section.h>
#include <cvc/physics/field.h> // field_wake
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {
class holon;
class SceneWorld;
namespace conference {

struct room_wake_source {
  std::uint32_t body = 0; // the relay's body id
  std::string pid;        // what it rides the pose stream as ("" none)
  bool operator==(const room_wake_source &) const = default;
};

struct room_wake {
  std::string node; // the water node
  // Its parameters, the relay's field::wake (the shore by its digest: a client takes its own water
  // node's shore when the digests agree).
  int cells = 0;
  double cell = 1.0, depth = 0.0, period = 1.0 / 30.0, damping_k2 = 2e-3, damping = 0.02;
  double sponge_cells = 8.0, sponge_rate = 2.0;
  int samples = 2, max_sources = 8;
  std::uint64_t shore = 0;
  // Its window (wake_info), the wave tick it last moved at, its phase and its period.
  bool placed = false;
  std::int64_t ci = 0, cj = 0;
  std::uint64_t moved_at = 0;
  std::uint64_t phase = 0;
  std::uint64_t period_steps = 1;
  std::vector<room_wake_source> sources; // in body-id order
  bool operator==(const room_wake &) const = default;
  // Its field::wake, the shore SHORE given (null: none).
  physics::field_wake params(std::shared_ptr<const physics::wake_shore> shore = nullptr) const;
};

// conf.rooms.<room>.wakes.
std::string room_wakes_path(const std::string &room);
section_stamp write_room_wakes(cvc::app &app, const std::string &room,
                               const std::vector<room_wake> &wakes, std::uint64_t at = 0);
std::vector<room_wake> read_room_wakes(cvc::app &app, const std::string &room);
section_stamp read_room_wakes_stamp(cvc::app &app, const std::string &room);

// The relay's half: each step, the wakes of WORLD (a server document's, run by SERVER:
// holon::attach_world) as their record has them, written when they changed. `moved_at` is the
// wave tick the window was first seen at its cell.
class room_wake_relay {
public:
  // WORLD null, or one SERVER does not run: the section empties once.
  void step(cvc::app &app, const std::string &room, const SceneWorld *world, const holon &server);
  const std::vector<room_wake> &wakes() const { return _last; }
  std::uint64_t writes() const { return _writes; }

private:
  std::vector<room_wake> _last;
  bool _written = false;
  std::uint64_t _writes = 0;
};

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_CONFERENCE_ROOM_WAKES_H__
