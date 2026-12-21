/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A room's people (ARIADNE_WORLDS.md section 18.4, OW3): the people its relay's world runs
// (world: avatars: start:, WorldPeople), each a body in the relay's holon under
// world_person_pid(id) ("~n<id>"), which its navigator drives. Two halves, as the room's entities:
//
// - Who they are: the room tree's people section, conf.rooms.<room>.people (a revisioned section,
//   section.h), one subtree per person under person_key(id):
//
//     conf.rooms.<room>.people.n<id>.{ present, name, archetype, team, color, driver, policy }
//     conf.rooms.<room>.people.{ epoch, at, rev }
//
//   written when they change (one comes or goes). A person that went is removed from the tree;
//   a reader takes only the people with present 1, which a write sets last. Only the relay writes
//   it: a client writes no more than its own participant's subtree (room_write_gate).
// - Where they are: the pose stream, beside the participants and the entities, under their pids.
//   A client registers each one as a peer (client_pump): played out as a participant is, a body
//   its own walker and the car it drives meet, never predicted.

#ifndef __CVC_ARIADNE_CONFERENCE_ROOM_PEOPLE_H__
#define __CVC_ARIADNE_CONFERENCE_ROOM_PEOPLE_H__

#include <array>
#include <cstdint>
#include <cvc/ariadne/pose_stream.h> // pose_subject
#include <cvc/ariadne/section.h>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {
class holon;
class WorldPeople;
namespace conference {

// One of the room's people as a client shows it.
struct room_person {
  std::uint64_t id = 0;
  std::string name, archetype;
  int team = 0;
  std::array<float, 3> color{0.8f, 0.8f, 0.8f};
  std::string driver; // nav@1 or none
  std::string policy; // "" the built-in net
  bool operator==(const room_person &) const = default;
};

// "n<id>", its subtree's name.
std::string person_key(std::uint64_t id);
// conf.rooms.<room>.people.
std::string room_people_path(const std::string &room);

// Write PEOPLE as the room's people section: each one's fields, a removal for every person the
// section has that PEOPLE does not, then the revision. Returns the stamp.
section_stamp write_room_people(cvc::app &app, const std::string &room,
                                const std::vector<room_person> &people, std::uint64_t epoch = 0);
// The present people, by id; and the section's stamp, to tell when to read them again.
std::vector<room_person> read_room_people(cvc::app &app, const std::string &room);
section_stamp read_room_people_stamp(cvc::app &app, const std::string &room);

// The people PEOPLE runs that have a body in SERVER (placed on its ground), as the room carries
// them, in id order.
std::vector<room_person> room_people_of(const WorldPeople &people, const holon &server);
// Their poses now, as the pose stream's subjects (pid world_person_pid(id)): their feet.
std::vector<pose_subject> people_pose_subjects(const holon &server);

// The relay's half, one per room: each step(), the section rewritten when the people changed, and
// their poses for the pose stream (appended to the entities' subjects).
class room_people_relay {
public:
  // `people` null (no document, or a world without people): the section empties once.
  const std::vector<pose_subject> &step(cvc::app &app, const std::string &room,
                                        const WorldPeople *people, const holon &server);
  std::uint64_t writes() const { return _writes; }

private:
  std::vector<room_person> _last;
  bool _written = false;
  std::uint64_t _writes = 0;
  std::vector<pose_subject> _subjects;
};

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_CONFERENCE_ROOM_PEOPLE_H__
