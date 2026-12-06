/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// wake_replica.cpp — a mirror of a relay's wake: the field step's own fluid_wake, its window pinned
// and its wave steps phased from outside, and the frames its follows give a client's worlds (see
// wake_replica.h). On the physics exact-math list (no FMA contraction), as field_wake.cpp is: it
// boxes the bodies and steps the waves with the field step's arithmetic.

#include "field_step.h"
#include "field_wake.h"

#include <algorithm>
#include <cmath>
#include <cvc/core/exception.h>
#include <cvc/physics/wake_replica.h>
#include <cvc/volume/volume.h>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <variant>

namespace cvc {
namespace physics {

namespace {

void need(bool ok, const std::string &what) {
  if (!ok)
    throw cvc::physics_error("wake_replica: " + what);
}

// How far outside a convex hull's face a cell's centre may lie and still count as inside it: the
// faces' own rounding.
constexpr double kOnFace = 1e-9;

} // namespace

std::shared_ptr<const wake_shape> wake_shape::of(const body_desc &d) {
  // A convex hull's cells are those inside every face (n . p <= offset, immersion_body's planes),
  // where the field step asks the engine.
  std::function<bool(const vec3 &)> inside;
  if (std::holds_alternative<convex_hull>(d.shape)) {
    std::shared_ptr<const immersion_body> faces;
    try {
      faces = std::make_shared<const immersion_body>(d.shape);
    } catch (const std::invalid_argument &) {
      return nullptr; // no volume: the fields never record it
    }
    inside = [faces](const vec3 &p) {
      for (const auto &q : faces->planes())
        if (q[0] * p.x + q[1] * p.y + q[2] * p.z > q[3] + kOnFace)
          return false;
      return true;
    };
  }
  auto s = std::make_shared<wake_shape>();
  if (!detail::cells_extent(d, inside, s->lo, s->hi, s->cell))
    return nullptr;
  // Its outline as the field step cuts it (outline_of): its hull, else its shape; none where the
  // columns cannot cut it.
  try {
    s->outline = std::make_shared<const immersion_body>(immersion_body::of(d));
  } catch (const std::invalid_argument &) {
    s->outline.reset();
  }
  s->hull = d.hull != nullptr;
  return s;
}

// The mirror's state, shared with its follows.
struct wake_replica::core {
  struct placement {
    bool placed = false;
    std::int64_t ci = 0, cj = 0;
  };
  // A frame a follow gave, and the wave step of the mirror's it was made from.
  struct kept {
    std::uint64_t base = 0;
    std::shared_ptr<const wake_frame> frame;
  };
  // One own body's frames, by wave tick, and the others' waves stepped on from the mirror's last
  // wave step (`cursor`, at wave tick cursor_tick), so each ask further on steps them once more.
  struct own_frames {
    std::map<std::uint64_t, kept> frames;
    bool cursor_on = false;
    std::uint64_t cursor_base = 0, cursor_tick = 0;
    detail::fluid_wake::ahead cursor;
  };

  core(const field_wake &p, double dt, double g);

  // The latest wave tick at or before `tick` (false: none, the first being later).
  bool wave_at_or_before(std::uint64_t tick, std::uint64_t &w) const;
  // One wave step at wave tick w (field time tw): the pin that holds then, then the relay's step.
  void advance(std::uint64_t w, double tw, std::vector<detail::wake_body> &bodies,
               const fluid_surface &sea, const vec3 &lo, const vec3 &hi);
  void restart();
  void prune();
  void prune_frames(own_frames &of) const;
  // follow(own).at(t) (wake_replica.h).
  std::shared_ptr<const wake_frame> frame_at(std::uint32_t own, double t);

  mutable std::mutex m;
  field_wake params;
  double fixed_dt = 0.0, gravity = 0.0;
  std::uint64_t k = 1; // the physics steps between two wave steps
  double T = 0.0;      // and the wave step, s
  std::unique_ptr<detail::fluid_wake> wake;
  bool phased = false;
  std::uint64_t phase = 0;
  bool stepped = false;
  std::uint64_t last = 0;                  // its last wave step's tick
  std::map<std::uint64_t, placement> pins; // by the tick each holds from
  std::map<std::uint32_t, own_frames> owns;
};

wake_replica::core::core(const field_wake &p, double dt, double g)
    : params(p), fixed_dt(dt), gravity(g) {
  need(std::isfinite(dt) && dt > 0.0, "fixed_dt must be finite and > 0");
  need(std::isfinite(g), "gravity must be finite");
  wake = std::make_unique<detail::fluid_wake>(p, g); // throws for parameters a wake refuses
  wake->pin(false, 0, 0);                            // never placed by its bodies
  k = wake->period_steps(dt);
  T = static_cast<double>(k) * dt; // as begin_step works it out
}

bool wake_replica::core::wave_at_or_before(std::uint64_t tick, std::uint64_t &w) const {
  const std::uint64_t back = (tick % k + k - phase % k) % k;
  if (back > tick)
    return false;
  w = tick - back;
  return true;
}

void wake_replica::core::advance(std::uint64_t w, double tw, std::vector<detail::wake_body> &bodies,
                                 const fluid_surface &sea, const vec3 &lo, const vec3 &hi) {
  // The relay's window at w: the latest pin from w or before (none: not placed).
  placement p;
  const auto it = pins.upper_bound(w);
  if (it != pins.begin())
    p = std::prev(it)->second;
  wake->pin(p.placed, p.ci, p.cj);
  // Then as advance_wakes steps a world's wake: the wave step readied, the world's gravity, the
  // surface held at the field time when the step asks for it (the same values as the surface's own,
  // fluid_surface::at), every body out of the water until the step finds it in.
  wake->ready_step(T);
  wake->set_gravity(gravity);
  std::shared_ptr<const fluid_surface> held;
  bool asked = false;
  const std::function<const fluid_surface *()> at = [&]() -> const fluid_surface * {
    if (!asked) {
      asked = true;
      held = sea.at(tw, {});
    }
    return held ? held.get() : &sea;
  };
  for (detail::wake_body &b : bodies)
    b.in_water = false;
  std::vector<std::uint32_t> wake_up; // the relay wakes these sleepers; a mirror wakes nothing
  wake->advance(bodies, lo, hi, at, tw, T, wake_up);
}

void wake_replica::core::restart() {
  wake = std::make_unique<detail::fluid_wake>(params, gravity);
  wake->pin(false, 0, 0);
  stepped = false;
  last = 0;
  owns.clear();
}

void wake_replica::core::prune_frames(own_frames &of) const {
  while (of.frames.size() > std::size_t(kKept))
    of.frames.erase(of.frames.begin());
}

void wake_replica::core::prune() {
  // The pin that holds at the last wave step, and those after it.
  const auto it = pins.upper_bound(last);
  if (it != pins.begin())
    pins.erase(pins.begin(), std::prev(it));
  for (auto &e : owns)
    prune_frames(e.second);
}

std::shared_ptr<const wake_frame> wake_replica::core::frame_at(std::uint32_t own, double t) {
  std::lock_guard<std::mutex> lock(m);
  const double f = t / fixed_dt;
  if (!(f > -0.5 && f < 9.0e15))
    return nullptr;
  const std::uint64_t tick = static_cast<std::uint64_t>(std::llround(f));
  std::uint64_t w = 0;
  if (!stepped || !wake->placed() || !wave_at_or_before(tick, w))
    return nullptr;
  own_frames &of = owns[own];
  if (w < last) { // the frame it gave then, else its waves now: it cannot step back
    const auto it = of.frames.find(w);
    if (it != of.frames.end())
      return it->second.frame;
    w = last;
  }
  if ((w - last) / k > std::uint64_t(kAheadMost))
    return nullptr;
  const auto it = of.frames.find(w);
  if (it != of.frames.end() && it->second.base == last)
    return it->second.frame;
  std::shared_ptr<const wake_frame> fr;
  if (w == last) {
    fr = wake->others_ahead(own, 0, T); // its waves less own's, to the bit
  } else {
    if (!of.cursor_on || of.cursor_base != last || of.cursor_tick > w) {
      of.cursor = wake->others(own);
      of.cursor_on = true;
      of.cursor_base = last;
      of.cursor_tick = last;
    }
    wake->step_ahead(of.cursor, static_cast<int>((w - of.cursor_tick) / k), T);
    of.cursor_tick = w;
    fr = wake->frame(of.cursor);
  }
  of.frames[w] = kept{last, fr};
  prune_frames(of);
  return fr;
}

// A follow of the mirror for one own body.
class wake_replica::follower final : public wake_follow {
public:
  follower(std::shared_ptr<core> c, std::uint32_t own) : _c(std::move(c)), _own(own) {}
  std::shared_ptr<const wake_frame> at(double t) const override { return _c->frame_at(_own, t); }

private:
  std::shared_ptr<core> _c;
  std::uint32_t _own;
};

wake_replica::wake_replica(const field_wake &p, double fixed_dt, double gravity)
    : _core(std::make_shared<core>(p, fixed_dt, gravity)) {}

wake_replica::~wake_replica() = default;

const field_wake &wake_replica::params() const { return _core->params; }

double wake_replica::fixed_dt() const { return _core->fixed_dt; }

std::uint64_t wake_replica::period_steps() const { return _core->k; }

void wake_replica::set_phase(std::uint64_t tick) {
  std::lock_guard<std::mutex> lock(_core->m);
  _core->phased = true;
  _core->phase = tick;
}

void wake_replica::pin(bool placed, std::int64_t ci, std::int64_t cj, std::uint64_t from) {
  core &c = *_core;
  std::lock_guard<std::mutex> lock(c.m);
  c.wake->pin(placed, ci, cj); // checked here; each wave step pins the one that holds then
  core::placement p;
  p.placed = placed;
  p.ci = placed ? ci : 0;
  p.cj = placed ? cj : 0;
  c.pins[from] = p;
}

int wake_replica::step(std::uint64_t tick, double t, const std::vector<wake_source> &sources,
                       const fluid_surface &sea, const vec3 &lo, const vec3 &hi) {
  core &c = *_core;
  std::lock_guard<std::mutex> lock(c.m);
  // The bodies heard, in id order, boxed as the field step boxes them (body_box, overlaps).
  std::vector<const wake_source *> heard;
  heard.reserve(sources.size());
  for (const wake_source &s : sources)
    if (s.shape)
      heard.push_back(&s);
  std::sort(heard.begin(), heard.end(),
            [](const wake_source *a, const wake_source *b) { return a->id < b->id; });
  for (std::size_t i = 1; i < heard.size(); ++i)
    need(heard[i - 1]->id != heard[i]->id,
         "body " + std::to_string(heard[i]->id) + " is given twice");
  const double flo[3] = {lo.x, lo.y, lo.z}, fhi[3] = {hi.x, hi.y, hi.z};
  std::vector<detail::wake_body> bodies(heard.size());
  for (std::size_t i = 0; i < heard.size(); ++i) {
    const wake_source &s = *heard[i];
    const wake_shape &sh = *s.shape;
    detail::wake_body &b = bodies[i];
    b.id = s.id;
    b.position = s.position;
    b.rotation = s.rotation;
    detail::cells_box(sh.lo, sh.hi, sh.cell, s.position, s.rotation, b.lo, b.hi);
    b.hull = sh.hull;
    b.active = s.active;
    b.over = true;
    for (int a = 0; a < 3; ++a)
      if (b.hi[a] <= flo[a] || b.lo[a] >= fhi[a])
        b.over = false;
    b.in_water = false;
    b.outline = b.over ? sh.outline.get() : nullptr;
  }
  // The relay's wave ticks after the last, up to `tick`.
  if (!c.phased)
    return 0;
  std::uint64_t to = 0;
  if (!c.wave_at_or_before(tick, to))
    return 0;
  std::uint64_t from = to;
  if (c.stepped) {
    if (to <= c.last)
      return 0;
    c.wave_at_or_before(c.last + c.k, from); // the first after the last
    if ((to - from) / c.k >= std::uint64_t(kAheadMost)) {
      c.restart(); // too far behind to catch up: afresh
      from = to;
    }
  }
  int steps = 0;
  for (std::uint64_t w = from;; w += c.k) {
    // The field time at w: t itself at `tick`, else back from it (a late call's catching up).
    const double tw = w == tick ? t : t - static_cast<double>(tick - w) * c.fixed_dt;
    c.advance(w, tw, bodies, sea, lo, hi);
    ++steps;
    if (w >= to)
      break;
  }
  c.stepped = true;
  c.last = to;
  c.prune();
  return steps;
}

int wake_replica::step(std::uint64_t tick, double t, const std::vector<wake_source> &sources,
                       const field &water) {
  need(water.surface != nullptr, "the water has no free surface");
  need(water.volume != nullptr, "the water has no volume");
  const cvc::bounding_box &b = water.volume->boundingBox();
  return step(tick, t, sources, *water.surface, {b.minx, b.miny, b.minz}, {b.maxx, b.maxy, b.maxz});
}

void wake_replica::restart() {
  std::lock_guard<std::mutex> lock(_core->m);
  _core->restart();
}

bool wake_replica::stepped() const {
  std::lock_guard<std::mutex> lock(_core->m);
  return _core->stepped;
}

std::uint64_t wake_replica::last_step() const {
  std::lock_guard<std::mutex> lock(_core->m);
  return _core->last;
}

wake_info wake_replica::info() const {
  std::lock_guard<std::mutex> lock(_core->m);
  return _core->wake->info(_core->fixed_dt);
}

double wake_replica::height(double x, double y) const {
  std::lock_guard<std::mutex> lock(_core->m);
  detail::wake_sample ws;
  _core->wake->sample(-1, x, y, ws);
  return ws.h;
}

std::shared_ptr<const wake_frame> wake_replica::ahead(std::uint32_t own, int m) const {
  core &c = *_core;
  std::lock_guard<std::mutex> lock(c.m);
  if (!c.stepped || m > kAheadMost)
    return nullptr;
  return c.wake->others_ahead(own, std::max(m, 0), c.T);
}

std::shared_ptr<const wake_follow> wake_replica::follow(std::uint32_t own) const {
  return std::make_shared<follower>(_core, own);
}

} // namespace physics
} // namespace cvc
