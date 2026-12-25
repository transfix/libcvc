/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.
*/

#include <algorithm>
#include <cvc/ariadne/conference/room_avatar.h> // room_avatars_path
#include <cvc/ariadne/conference/room_rules.h>
#include <cvc/core/app.h>
#include <cvc/core/sim_tick.h> // sim_rate_valid: the room's clock
#include <cvc/state/state.h>   // SEPARATOR
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {
namespace conference {

namespace {

std::string room_path(const std::string &room) {
  std::string s = "conf";
  for (const std::string &seg : {std::string("rooms"), room}) {
    s += cvc::state::SEPARATOR;
    s += seg;
  }
  return s;
}

std::string under(const std::string &base, const std::string &seg) {
  return base + cvc::state::SEPARATOR + seg;
}

std::string idx(std::size_t i) { return std::to_string(i); }

// A reader's count, bounded: a list longer than this is a corrupt or hostile tree, not a world.
constexpr std::uint64_t kMaxEntries = 256;

} // namespace

std::string room_physics_path(const std::string &room_id) {
  return under(room_path(room_id), "physics");
}
std::string avatar_archetypes_path(const std::string &room_id) {
  return under(room_avatars_path(room_id), "archetypes");
}
std::string avatar_policy_path(const std::string &room_id) {
  return under(room_avatars_path(room_id), "policy");
}
std::string room_controllers_path(const std::string &room_id) {
  return under(room_path(room_id), "controllers");
}

// ---- physics

section_stamp write_room_physics(cvc::app &app, const std::string &room_id, const world_physics &p,
                                 std::uint64_t at, std::uint64_t epoch) {
  section_writer w(app, room_physics_path(room_id));
  w.set_double({"gravity", "x"}, p.gravity.x);
  w.set_double({"gravity", "y"}, p.gravity.y);
  w.set_double({"gravity", "z"}, p.gravity.z);
  if (p.wind_speed > 0.0) { // a room without a wind writes what it always did
    w.set_double({"wind", "speed"}, p.wind_speed);
    w.set_double({"wind", "dir"}, p.wind_dir);
    w.set_double({"wind", "gustiness"}, p.wind_gustiness);
    w.set_double({"wind", "base"}, p.wind_base);
  }
  return w.commit(at, epoch);
}

section_stamp room_physics_stamp(cvc::app &app, const std::string &room_id) {
  return read_section_stamp(app, room_physics_path(room_id));
}

bool read_room_physics(cvc::app &app, const std::string &room_id, world_physics &out) {
  if (!room_physics_stamp(app, room_id).written())
    return false;
  const section_reader r(app, room_physics_path(room_id));
  world_physics p;
  p.gravity.x = r.number({"gravity", "x"}, p.gravity.x);
  p.gravity.y = r.number({"gravity", "y"}, p.gravity.y);
  p.gravity.z = r.number({"gravity", "z"}, p.gravity.z);
  p.wind_speed = r.number({"wind", "speed"}, p.wind_speed);
  p.wind_dir = r.number({"wind", "dir"}, p.wind_dir);
  p.wind_gustiness = r.number({"wind", "gustiness"}, p.wind_gustiness);
  p.wind_base = r.number({"wind", "base"}, p.wind_base);
  out = p;
  return true;
}

// ---- archetypes

section_stamp write_avatar_archetypes(cvc::app &app, const std::string &room_id,
                                      const std::vector<avatar_archetype> &list, std::uint64_t at,
                                      std::uint64_t epoch) {
  section_writer w(app, avatar_archetypes_path(room_id));
  for (std::size_t i = 0; i < list.size(); ++i) {
    const avatar_archetype &a = list[i];
    w.set({idx(i), "id"}, a.id);
    w.set_double({idx(i), "body", "mass"}, a.body.mass);
    w.set_double({idx(i), "body", "width"}, a.body.width);
    w.set_double({idx(i), "body", "height"}, a.body.height);
    w.set_double({idx(i), "body", "density"}, a.body.density);
    for (std::size_t j = 0; j < a.controllers.size(); ++j)
      w.set({idx(i), "controllers", idx(j)}, a.controllers[j]);
    w.set_uint({idx(i), "controllers", "count"}, a.controllers.size());
    w.set({idx(i), "vehicle"}, a.vehicle);
    // A reader from before skins skips them (it draws the robot); one the rules dropped goes.
    const auto put = [&](const char *key, const std::string &value) {
      if (!value.empty())
        w.set({idx(i), key}, value);
      else
        w.remove({idx(i), key});
    };
    put("skin", a.skin);
    put("skin_texture", a.skin_texture);
  }
  w.set_uint({"count"}, list.size());
  return w.commit(at, epoch);
}

section_stamp avatar_archetypes_stamp(cvc::app &app, const std::string &room_id) {
  return read_section_stamp(app, avatar_archetypes_path(room_id));
}

bool read_avatar_archetypes(cvc::app &app, const std::string &room_id,
                            std::vector<avatar_archetype> &out) {
  if (!avatar_archetypes_stamp(app, room_id).written())
    return false;
  const section_reader r(app, avatar_archetypes_path(room_id));
  std::vector<avatar_archetype> list;
  const std::uint64_t n = std::min(r.uint({"count"}, 0), kMaxEntries);
  for (std::uint64_t i = 0; i < n; ++i) {
    const std::string k = idx(i);
    avatar_archetype a;
    a.id = r.text({k, "id"}, a.id);
    a.body.mass = r.number({k, "body", "mass"}, a.body.mass);
    a.body.width = r.number({k, "body", "width"}, a.body.width);
    a.body.height = r.number({k, "body", "height"}, a.body.height);
    a.body.density = r.number({k, "body", "density"}, a.body.density);
    a.controllers.clear();
    const std::uint64_t m = std::min(r.uint({k, "controllers", "count"}, 0), kMaxEntries);
    for (std::uint64_t j = 0; j < m; ++j)
      a.controllers.push_back(r.text({k, "controllers", idx(j)}));
    a.vehicle = r.text({k, "vehicle"});
    a.skin = r.text({k, "skin"});
    a.skin_texture = r.text({k, "skin_texture"});
    list.push_back(std::move(a));
  }
  out = std::move(list);
  return true;
}

// ---- policy

section_stamp write_avatar_policy(cvc::app &app, const std::string &room_id, const avatar_policy &p,
                                  std::uint64_t at, std::uint64_t epoch,
                                  const avatar_shared_policy &shared) {
  section_writer w(app, avatar_policy_path(room_id));
  w.set_double({"max_speed"}, p.max_speed);
  w.set_flag({"allow_vertical"}, p.allow_vertical);
  const avatar_energy_policy &e = p.energy;
  w.set_flag({"energy", "enabled"}, e.enabled);
  w.set_double({"energy", "force_max"}, e.force_max);
  w.set_double({"energy", "power_max"}, e.power_max);
  w.set_double({"energy", "refill_rest"}, e.refill_rest);
  w.set_double({"energy", "refill_walk"}, e.refill_walk);
  w.set_double({"energy", "refill_run"}, e.refill_run);
  w.set_double({"energy", "refill_exhausted"}, e.refill_exhausted);
  w.set_double({"energy", "power_rest"}, e.refill_walk); // what a client from before them reads
  w.set_double({"energy", "reserve_max"}, e.reserve_max);
  w.set_double({"energy", "transport_cost"}, e.transport_cost);
  w.set_double({"energy", "run_cost"}, e.run_cost);
  w.set({"energy", "empty"}, e.empty == avatar_energy_policy::when_empty::stop ? "stop" : "rest");
  w.set_double({"energy", "recover_fraction"}, e.recover_fraction);
  w.set_flag({"shared_reserve", "enabled"}, shared.enabled);
  w.set_double({"shared_reserve", "capacity"}, shared.capacity);
  w.set_double({"shared_reserve", "regen"}, shared.regen);
  w.set_double({"shared_reserve", "start"}, shared.start);
  return w.commit(at, epoch);
}

section_stamp avatar_policy_stamp(cvc::app &app, const std::string &room_id) {
  return read_section_stamp(app, avatar_policy_path(room_id));
}

bool read_avatar_policy(cvc::app &app, const std::string &room_id, avatar_policy &out) {
  if (!avatar_policy_stamp(app, room_id).written())
    return false;
  const section_reader r(app, avatar_policy_path(room_id));
  avatar_policy p;
  p.max_speed = r.number({"max_speed"}, p.max_speed);
  p.allow_vertical = r.flag({"allow_vertical"}, p.allow_vertical);
  avatar_energy_policy &e = p.energy;
  e.enabled = r.flag({"energy", "enabled"}, e.enabled);
  e.force_max = r.number({"energy", "force_max"}, e.force_max);
  e.power_max = r.number({"energy", "power_max"}, e.power_max);
  // A relay from before the refill by state wrote one power_rest: each of them.
  if (r.has({"energy", "power_rest"}) && !r.has({"energy", "refill_walk"})) {
    const double all = r.number({"energy", "power_rest"}, e.refill_walk);
    e.refill_rest = e.refill_walk = e.refill_run = e.refill_exhausted = all;
  }
  e.refill_rest = r.number({"energy", "refill_rest"}, e.refill_rest);
  e.refill_walk = r.number({"energy", "refill_walk"}, e.refill_walk);
  e.refill_run = r.number({"energy", "refill_run"}, e.refill_run);
  e.refill_exhausted = r.number({"energy", "refill_exhausted"}, e.refill_exhausted);
  e.reserve_max = r.number({"energy", "reserve_max"}, e.reserve_max);
  e.transport_cost = r.number({"energy", "transport_cost"}, e.transport_cost);
  e.run_cost = r.number({"energy", "run_cost"}, e.run_cost); // an older relay's: the default
  e.empty = r.text({"energy", "empty"}) == "stop" ? avatar_energy_policy::when_empty::stop
                                                  : avatar_energy_policy::when_empty::rest;
  e.recover_fraction = r.number({"energy", "recover_fraction"}, e.recover_fraction);
  out = p;
  return true;
}

bool read_avatar_shared_policy(cvc::app &app, const std::string &room_id,
                               avatar_shared_policy &out) {
  if (!avatar_policy_stamp(app, room_id).written())
    return false;
  const section_reader r(app, avatar_policy_path(room_id));
  avatar_shared_policy s; // a relay from before it wrote none: the default
  s.enabled = r.flag({"shared_reserve", "enabled"}, s.enabled);
  s.capacity = r.number({"shared_reserve", "capacity"}, s.capacity);
  s.regen = r.number({"shared_reserve", "regen"}, s.regen);
  s.start = r.number({"shared_reserve", "start"}, s.start);
  out = s;
  return true;
}

// ---- controllers

section_stamp write_room_controllers(cvc::app &app, const std::string &room_id,
                                     const std::vector<avatar_controller> &list, std::uint64_t at,
                                     std::uint64_t epoch) {
  section_writer w(app, room_controllers_path(room_id));
  for (std::size_t i = 0; i < list.size(); ++i) {
    const avatar_controller &c = list[i];
    w.set({idx(i), "id"}, c.id);
    w.set({idx(i), "kernel"}, c.kernel);
    w.set_uint({idx(i), "version"}, static_cast<std::uint64_t>(c.version));
    std::string names;
    for (const auto &[name, v] : c.params) {
      w.set_double({idx(i), "params", name}, v);
      names += (names.empty() ? "" : ",") + name;
    }
    w.set({idx(i), "params", "names"}, names); // after the values: a reader takes only these
    // Its own policy (avatar_policy_override): only the keys it sets, each list after its values.
    const avatar_policy_override &o = c.policy;
    std::string top, energy;
    const auto put_num = [&](std::string &list, bool in_energy, const char *key,
                             const std::optional<double> &v) {
      if (!v)
        return;
      if (in_energy)
        w.set_double({idx(i), "policy", "energy", key}, *v);
      else
        w.set_double({idx(i), "policy", key}, *v);
      list += (list.empty() ? "" : ",") + std::string(key);
    };
    put_num(top, false, "max_speed", o.max_speed);
    if (o.allow_vertical) {
      w.set_flag({idx(i), "policy", "allow_vertical"}, *o.allow_vertical);
      top += (top.empty() ? "" : ",") + std::string("allow_vertical");
    }
    if (o.enabled) {
      w.set_flag({idx(i), "policy", "energy", "enabled"}, *o.enabled);
      energy += (energy.empty() ? "" : ",") + std::string("enabled");
    }
    put_num(energy, true, "force_max", o.force_max);
    put_num(energy, true, "power_max", o.power_max);
    put_num(energy, true, "refill_rest", o.refill_rest);
    put_num(energy, true, "refill_walk", o.refill_walk);
    put_num(energy, true, "refill_run", o.refill_run);
    put_num(energy, true, "refill_exhausted", o.refill_exhausted);
    put_num(energy, true, "power_rest", o.refill_walk); // what a client from before them reads
    put_num(energy, true, "reserve_max", o.reserve_max);
    put_num(energy, true, "transport_cost", o.transport_cost);
    put_num(energy, true, "run_cost", o.run_cost);
    put_num(energy, true, "recover_fraction", o.recover_fraction);
    if (o.empty) {
      w.set({idx(i), "policy", "energy", "empty"},
            *o.empty == avatar_energy_policy::when_empty::stop ? "stop" : "rest");
      energy += (energy.empty() ? "" : ",") + std::string("empty");
    }
    w.set({idx(i), "policy", "names"}, top);
    w.set({idx(i), "policy", "energy", "names"}, energy);
  }
  w.set_uint({"count"}, list.size());
  return w.commit(at, epoch);
}

section_stamp room_controllers_stamp(cvc::app &app, const std::string &room_id) {
  return read_section_stamp(app, room_controllers_path(room_id));
}

bool read_room_controllers(cvc::app &app, const std::string &room_id,
                           std::vector<avatar_controller> &out) {
  if (!room_controllers_stamp(app, room_id).written())
    return false;
  const section_reader r(app, room_controllers_path(room_id));
  std::vector<avatar_controller> list;
  const std::uint64_t n = std::min(r.uint({"count"}, 0), kMaxEntries);
  for (std::uint64_t i = 0; i < n; ++i) {
    const std::string k = idx(i);
    avatar_controller c;
    c.id = r.text({k, "id"});
    c.kernel = r.text({k, "kernel"});
    c.version = static_cast<int>(r.uint({k, "version"}, 0));
    c.params.clear();
    const std::string names = r.text({k, "params", "names"});
    for (std::size_t at = 0; at < names.size();) {
      const std::size_t comma = names.find(',', at);
      const std::string name = names.substr(at, comma == std::string::npos ? comma : comma - at);
      if (!name.empty() && r.has({k, "params", name}))
        c.params[name] = r.number({k, "params", name}, 0.0);
      if (comma == std::string::npos)
        break;
      at = comma + 1;
    }
    // Its own policy: the keys its lists name (none from a relay from before them).
    const auto listed = [](const std::string &names, const char *key) {
      const std::string k(key);
      for (std::size_t at = 0; at <= names.size();) {
        const std::size_t comma = names.find(',', at);
        const std::size_t end = comma == std::string::npos ? names.size() : comma;
        if (names.compare(at, end - at, k) == 0 && end - at == k.size())
          return true;
        if (comma == std::string::npos)
          break;
        at = comma + 1;
      }
      return false;
    };
    const std::string top = r.text({k, "policy", "names"});
    const std::string energy = r.text({k, "policy", "energy", "names"});
    avatar_policy_override &o = c.policy;
    if (listed(top, "max_speed"))
      o.max_speed = r.number({k, "policy", "max_speed"}, 0.0);
    if (listed(top, "allow_vertical"))
      o.allow_vertical = r.flag({k, "policy", "allow_vertical"}, false);
    if (listed(energy, "enabled"))
      o.enabled = r.flag({k, "policy", "energy", "enabled"}, true);
    const auto get = [&](const char *key, std::optional<double> &out) {
      if (listed(energy, key))
        out = r.number({k, "policy", "energy", key}, 0.0);
    };
    get("force_max", o.force_max);
    get("power_max", o.power_max);
    // A relay from before the refill by state listed one power_rest and no refill: every state's.
    if (listed(energy, "power_rest") && !listed(energy, "refill_rest") &&
        !listed(energy, "refill_walk") && !listed(energy, "refill_run") &&
        !listed(energy, "refill_exhausted"))
      for (const auto &[key, field] :
           {std::pair{"refill_rest", &o.refill_rest}, std::pair{"refill_walk", &o.refill_walk},
            std::pair{"refill_run", &o.refill_run},
            std::pair{"refill_exhausted", &o.refill_exhausted}})
        if (!listed(energy, key))
          *field = r.number({k, "policy", "energy", "power_rest"}, 0.0);
    get("refill_rest", o.refill_rest);
    get("refill_walk", o.refill_walk);
    get("refill_run", o.refill_run);
    get("refill_exhausted", o.refill_exhausted);
    get("reserve_max", o.reserve_max);
    get("transport_cost", o.transport_cost);
    get("run_cost", o.run_cost);
    get("recover_fraction", o.recover_fraction);
    if (listed(energy, "empty"))
      o.empty = r.text({k, "policy", "energy", "empty"}) == "stop"
                    ? avatar_energy_policy::when_empty::stop
                    : avatar_energy_policy::when_empty::rest;
    list.push_back(std::move(c));
  }
  out = std::move(list);
  return true;
}

// ---- all four

void write_room_rules(cvc::app &app, const std::string &room_id, const world_rules &r,
                      std::uint64_t at, std::uint64_t epoch) {
  write_room_physics(app, room_id, r.physics, at, epoch);
  write_room_controllers(app, room_id, r.controllers, at, epoch);
  write_avatar_archetypes(app, room_id, r.archetypes, at, epoch);
  write_avatar_policy(app, room_id, r.policy, at, epoch, r.shared_reserve);
}

// ---- the world's rate

std::string room_clock_path(const std::string &room_id) {
  return under(room_path(room_id), "clock");
}

section_stamp write_room_clock(cvc::app &app, const std::string &room_id, double hz,
                               std::uint64_t epoch) {
  section_writer w(app, room_clock_path(room_id));
  w.set_double({"hz"}, hz);
  return w.commit(0, epoch);
}

section_stamp room_clock_stamp(cvc::app &app, const std::string &room_id) {
  return read_section_stamp(app, room_clock_path(room_id));
}

double read_room_clock(cvc::app &app, const std::string &room_id) {
  if (!room_clock_stamp(app, room_id).written())
    return 0.0;
  const double hz = section_reader(app, room_clock_path(room_id)).number({"hz"}, 0.0);
  return cvc::sim_rate_valid(hz) ? hz : 0.0;
}

world_rules read_room_rules(cvc::app &app, const std::string &room_id) {
  world_rules r = default_world_rules();
  read_room_physics(app, room_id, r.physics);
  read_avatar_archetypes(app, room_id, r.archetypes);
  read_avatar_policy(app, room_id, r.policy);
  read_avatar_shared_policy(app, room_id, r.shared_reserve);
  read_room_controllers(app, room_id, r.controllers);
  return r;
}

} // namespace conference
} // namespace ariadne
} // namespace cvc
