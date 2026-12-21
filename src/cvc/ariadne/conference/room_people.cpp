/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/conference/room_people.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/world_people.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <map>
#include <set>

namespace cvc {
namespace ariadne {
namespace conference {

namespace {

std::string triple(const std::array<float, 3> &v) {
  char buf[96];
  std::snprintf(buf, sizeof buf, "%.9g,%.9g,%.9g", v[0], v[1], v[2]);
  return buf;
}

void read_triple(const std::string &s, std::array<float, 3> &out) {
  const char *p = s.c_str();
  std::array<float, 3> v = out;
  for (int i = 0; i < 3; ++i) {
    char *end = nullptr;
    const double d = std::strtod(p, &end);
    if (end == p || !std::isfinite(d))
      return; // malformed: keep the default
    v[i] = static_cast<float>(d);
    p = end;
    if (i < 2) {
      if (*p != ',')
        return;
      ++p;
    }
  }
  out = v;
}

// The ids under BASE: its children named n<digits>.
std::vector<std::uint64_t> people_ids(cvc::app &app, const std::string &base) {
  std::vector<std::uint64_t> out;
  cvc::state *n = app.root().findDescendant(base);
  if (!n)
    return out;
  const std::string prefix = base + cvc::state::SEPARATOR;
  for (const std::string &full : n->children()) {
    if (full.rfind(prefix, 0) != 0)
      continue;
    const std::string rel = full.substr(prefix.size());
    if (rel.size() < 2 || rel[0] != 'n' || rel.find(cvc::state::SEPARATOR) != std::string::npos)
      continue;
    const std::string digits = rel.substr(1);
    if (!std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; }))
      continue;
    out.push_back(std::strtoull(digits.c_str(), nullptr, 10));
  }
  std::sort(out.begin(), out.end());
  return out;
}

} // namespace

std::string person_key(std::uint64_t id) { return "n" + std::to_string(id); }

std::string room_people_path(const std::string &room) {
  const std::string sep(cvc::state::SEPARATOR);
  return "conf" + sep + "rooms" + sep + room + sep + "people";
}

section_stamp write_room_people(cvc::app &app, const std::string &room,
                                const std::vector<room_person> &people, std::uint64_t epoch) {
  const std::string base = room_people_path(room);
  section_writer w(app, base);
  std::set<std::uint64_t> written;
  for (const room_person &p : people) {
    const std::string k = person_key(p.id);
    w.set({k, "name"}, p.name);
    w.set({k, "archetype"}, p.archetype);
    w.set({k, "team"}, std::to_string(p.team));
    w.set({k, "color"}, triple(p.color));
    w.set({k, "driver"}, p.driver);
    w.set({k, "policy"}, p.policy);
    w.set_flag({k, "present"}, true); // last: a reader that sees it present sees its fields
    written.insert(p.id);
  }
  for (std::uint64_t id : people_ids(app, base))
    if (!written.count(id))
      w.remove({person_key(id)});
  return w.commit(0, epoch);
}

std::vector<room_person> read_room_people(cvc::app &app, const std::string &room) {
  const std::string base = room_people_path(room);
  const section_reader r(app, base);
  std::vector<room_person> out;
  for (std::uint64_t id : people_ids(app, base)) {
    const std::string k = person_key(id);
    if (!r.flag({k, "present"}, false))
      continue;
    room_person p;
    p.id = id;
    p.name = r.text({k, "name"});
    p.archetype = r.text({k, "archetype"});
    p.team = static_cast<int>(r.number({k, "team"}, 0.0));
    read_triple(r.text({k, "color"}), p.color);
    p.driver = r.text({k, "driver"});
    p.policy = r.text({k, "policy"});
    out.push_back(std::move(p));
  }
  return out;
}

section_stamp read_room_people_stamp(cvc::app &app, const std::string &room) {
  return read_section_stamp(app, room_people_path(room));
}

std::vector<room_person> room_people_of(const WorldPeople &people, const holon &server) {
  std::vector<room_person> out;
  for (const person_info &pi : people.people()) {
    if (!pi.placed || !server.has_body(world_person_pid(pi.id)))
      continue;
    room_person p;
    p.id = pi.id;
    p.name = pi.name;
    p.archetype = pi.archetype;
    p.team = pi.team;
    p.color = pi.color;
    p.driver = pi.driver;
    p.policy = pi.policy;
    out.push_back(std::move(p));
  }
  return out; // people() is in id order
}

std::vector<pose_subject> people_pose_subjects(const holon &server) {
  std::vector<pose_subject> out;
  for (const std::string &pid : server.people()) {
    if (!server.has_body(pid))
      continue;
    pose_subject s;
    s.pid = pid;
    s.state = server.state(pid);
    out.push_back(std::move(s));
  }
  return out;
}

const std::vector<pose_subject> &room_people_relay::step(cvc::app &app, const std::string &room,
                                                         const WorldPeople *people,
                                                         const holon &server) {
  _subjects.clear();
  const std::vector<room_person> now =
      people ? room_people_of(*people, server) : std::vector<room_person>{};
  if (now != _last || (!_written && !now.empty())) {
    write_room_people(app, room, now);
    ++_writes;
    _last = now;
    _written = !now.empty();
  }
  if (people)
    _subjects = people_pose_subjects(server);
  return _subjects;
}

} // namespace conference
} // namespace ariadne
} // namespace cvc
