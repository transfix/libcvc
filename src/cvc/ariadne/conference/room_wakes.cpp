/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cstdlib>
#include <cvc/ariadne/conference/room_entities.h> // entity_pid
#include <cvc/ariadne/conference/room_wakes.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/scene_world.h>
#include <cvc/ariadne/world_vehicles.h>
#include <cvc/core/app.h>
#include <cvc/physics/world.h>
#include <cvc/state/state.h>
#include <map>
#include <sstream>

namespace cvc {
namespace ariadne {
namespace conference {

namespace {

std::string wake_key(std::size_t i) { return "w" + std::to_string(i); }

// "body=pid body=pid ...", in order.
std::string sources_text(const std::vector<room_wake_source> &s) {
  std::string out;
  for (const room_wake_source &x : s)
    out += (out.empty() ? "" : " ") + std::to_string(x.body) + "=" + x.pid;
  return out;
}

std::vector<room_wake_source> sources_of(const std::string &text) {
  std::vector<room_wake_source> out;
  std::istringstream in(text);
  std::string item;
  while (in >> item) {
    const std::size_t eq = item.find('=');
    if (eq == std::string::npos || eq == 0)
      continue;
    room_wake_source s;
    s.body = static_cast<std::uint32_t>(std::strtoul(item.substr(0, eq).c_str(), nullptr, 10));
    s.pid = item.substr(eq + 1);
    out.push_back(std::move(s));
  }
  return out;
}

} // namespace

physics::field_wake room_wake::params(std::shared_ptr<const physics::wake_shore> s) const {
  physics::field_wake w;
  w.cells = cells;
  w.cell = cell;
  w.depth = depth;
  w.period = period;
  w.damping_k2 = damping_k2;
  w.damping = damping;
  w.sponge_cells = sponge_cells;
  w.sponge_rate = sponge_rate;
  w.samples = samples;
  w.sources = max_sources;
  w.shore = std::move(s);
  return w;
}

std::string room_wakes_path(const std::string &room) {
  const std::string sep(cvc::state::SEPARATOR);
  return "conf" + sep + "rooms" + sep + room + sep + "wakes";
}

section_stamp write_room_wakes(cvc::app &app, const std::string &room,
                               const std::vector<room_wake> &wakes, std::uint64_t at) {
  const std::string base = room_wakes_path(room);
  const std::uint64_t had = section_reader(app, base).uint({"n"}, 0);
  section_writer w(app, base);
  for (std::size_t i = 0; i < wakes.size(); ++i) {
    const room_wake &r = wakes[i];
    const std::string k = wake_key(i);
    w.set({k, "node"}, r.node);
    w.set({k, "cells"}, std::to_string(r.cells));
    w.set_double({k, "cell"}, r.cell);
    w.set_double({k, "depth"}, r.depth);
    w.set_double({k, "period"}, r.period);
    w.set_double({k, "damping_k2"}, r.damping_k2);
    w.set_double({k, "damping"}, r.damping);
    w.set_double({k, "sponge_cells"}, r.sponge_cells);
    w.set_double({k, "sponge_rate"}, r.sponge_rate);
    w.set({k, "samples"}, std::to_string(r.samples));
    w.set({k, "max_sources"}, std::to_string(r.max_sources));
    w.set_uint({k, "shore"}, r.shore);
    w.set_flag({k, "placed"}, r.placed);
    w.set({k, "ci"}, std::to_string(r.ci));
    w.set({k, "cj"}, std::to_string(r.cj));
    w.set_uint({k, "moved_at"}, r.moved_at);
    w.set_uint({k, "phase"}, r.phase);
    w.set_uint({k, "period_steps"}, r.period_steps);
    w.set({k, "sources"}, sources_text(r.sources));
  }
  for (std::size_t i = wakes.size(); i < had; ++i)
    w.remove({wake_key(i)});
  w.set_uint({"n"}, wakes.size()); // last: a reader that sees n sees the wakes it counts
  return w.commit(at);
}

std::vector<room_wake> read_room_wakes(cvc::app &app, const std::string &room) {
  const section_reader r(app, room_wakes_path(room));
  std::vector<room_wake> out;
  const std::uint64_t n = r.uint({"n"}, 0);
  for (std::uint64_t i = 0; i < n; ++i) {
    const std::string k = wake_key(static_cast<std::size_t>(i));
    room_wake w;
    w.node = r.text({k, "node"});
    w.cells = static_cast<int>(r.number({k, "cells"}, 0.0));
    w.cell = r.number({k, "cell"}, 1.0);
    w.depth = r.number({k, "depth"}, 0.0);
    w.period = r.number({k, "period"}, 1.0 / 30.0);
    w.damping_k2 = r.number({k, "damping_k2"}, 2e-3);
    w.damping = r.number({k, "damping"}, 0.02);
    w.sponge_cells = r.number({k, "sponge_cells"}, 8.0);
    w.sponge_rate = r.number({k, "sponge_rate"}, 2.0);
    w.samples = static_cast<int>(r.number({k, "samples"}, 2.0));
    w.max_sources = static_cast<int>(r.number({k, "max_sources"}, 8.0));
    w.shore = r.uint({k, "shore"}, 0);
    w.placed = r.flag({k, "placed"}, false);
    w.ci = std::strtoll(r.text({k, "ci"}, "0").c_str(), nullptr, 10);
    w.cj = std::strtoll(r.text({k, "cj"}, "0").c_str(), nullptr, 10);
    w.moved_at = r.uint({k, "moved_at"}, 0);
    w.phase = r.uint({k, "phase"}, 0);
    w.period_steps = std::max<std::uint64_t>(1, r.uint({k, "period_steps"}, 1));
    w.sources = sources_of(r.text({k, "sources"}));
    if (w.node.empty() || w.cells <= 0)
      continue; // half-replicated: the next frame has it
    out.push_back(std::move(w));
  }
  return out;
}

section_stamp read_room_wakes_stamp(cvc::app &app, const std::string &room) {
  return read_section_stamp(app, room_wakes_path(room));
}

void room_wake_relay::step(cvc::app &app, const std::string &room, const SceneWorld *world,
                           const holon &server) {
  std::vector<room_wake> now;
  if (world && server.attached_world() == world) {
    // Who each body is on the pose stream: the vehicles' and boats' chassis, the avatars' bodies.
    std::map<std::uint32_t, std::string> who;
    if (const WorldVehicles *v = world->vehicles())
      for (const entity_info &e : v->entities())
        if (e.placed && e.chassis.valid())
          who[e.chassis.value] = entity_pid(e.id);
    for (const std::vector<std::string> &pids : {server.participants(), server.people()})
      for (const std::string &pid : pids) // participants' avatars and the world's people (OW3)
        if (const physics::body_id b = server.body_of(pid); b.valid())
          who[b.value] = pid;
    const std::int64_t tick = static_cast<std::int64_t>(server.tick());
    for (const auto &[node, id] : world->node_fields()) {
      const physics::field f = world->world().get_field(id);
      if (f.kind != physics::field_kind::fluid || !f.wake.on())
        continue;
      const physics::wake_info info = world->world().field_wake_info(id);
      room_wake r;
      r.node = node;
      r.cells = f.wake.cells;
      r.cell = f.wake.cell;
      r.depth = f.wake.depth;
      r.period = f.wake.period;
      r.damping_k2 = f.wake.damping_k2;
      r.damping = f.wake.damping;
      r.sponge_cells = f.wake.sponge_cells;
      r.sponge_rate = f.wake.sponge_rate;
      r.samples = f.wake.samples;
      r.max_sources = f.wake.sources;
      r.shore = f.wake.shore_digest();
      r.placed = info.placed;
      r.ci = info.ci;
      r.cj = info.cj;
      r.period_steps = std::max<std::uint64_t>(1, info.period_steps);
      // The world's step from world tick tick() - count was a wave step: on the room's clock, the
      // tick its poses are at is the holon's now less count (the world steps on its clock).
      const std::int64_t p = static_cast<std::int64_t>(r.period_steps);
      const std::int64_t phase = ((tick - static_cast<std::int64_t>(info.count)) % p + p) % p;
      r.phase = static_cast<std::uint64_t>(phase);
      for (const physics::body_id b : info.sources) {
        const auto it = who.find(b.value);
        r.sources.push_back({b.value, it == who.end() ? std::string() : it->second});
      }
      // Where it moved: kept while it stays, else the latest wave tick (it moves at one).
      const auto was = std::find_if(_last.begin(), _last.end(),
                                    [&](const room_wake &o) { return o.node == node; });
      if (was != _last.end() && was->placed == r.placed && was->ci == r.ci && was->cj == r.cj)
        r.moved_at = was->moved_at;
      else
        r.moved_at = static_cast<std::uint64_t>(
            std::max<std::int64_t>(0, tick - ((tick - phase) % p + p) % p));
      now.push_back(std::move(r));
    }
  }
  if (now == _last && (_written || now.empty()))
    return;
  write_room_wakes(app, room, now, server.tick());
  ++_writes;
  _last = std::move(now);
  _written = !_last.empty();
}

} // namespace conference
} // namespace ariadne
} // namespace cvc
