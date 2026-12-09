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
#include <cvc/nav/coef_train_worlds.h>
#include <cvc/nav/world_grid.h>
#include <stdexcept>

namespace cvc {
namespace nav {

namespace w = cvc::world;

namespace {

constexpr const char *kWho = "cvc::nav::coef_trainer: ";

// The spec of `id` in the app's registry; std::invalid_argument naming it when it is not there.
w::world_spec registered(cvc::app &app, const std::string &id) {
  try {
    return w::resolve_world(app, id);
  } catch (const std::invalid_argument &e) {
    throw std::invalid_argument(std::string(kWho) + "world " + id +
                                " is not in the app's world registry (" + e.what() +
                                "): add its spec, or load a registry file");
  }
}

// splitmix64's output for state x (one step from x).
std::uint64_t mix(std::uint64_t x) {
  std::uint64_t z = x + 0x9e3779b97f4a7c15ull;
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
  return z ^ (z >> 31);
}

} // namespace

std::uint64_t world_draw(unsigned seed, std::uint64_t batch, std::uint64_t count) {
  if (count == 0 || count > (std::uint64_t{1} << 62))
    throw std::invalid_argument(std::string(kWho) + "a world draw needs 1 to 2^62 worlds, not " +
                                std::to_string(count));
  if (count == 1)
    return 0;
  const std::uint64_t pass = batch / count, pos = batch % count;
  // A balanced Feistel network on the least even number of bits b with 2^b >= count (so under four
  // steps of the walk below on average): a permutation of 0..2^b-1 for any round function.
  int b = 2;
  while ((std::uint64_t{1} << b) < count)
    b += 2;
  const int half = b / 2;
  const std::uint64_t mask = (std::uint64_t{1} << half) - 1u;
  const std::uint64_t key = mix((static_cast<std::uint64_t>(seed) << 32) ^ mix(pass));
  const auto permute = [&](std::uint64_t v) {
    std::uint64_t l = v >> half, r = v & mask;
    for (std::uint64_t round = 0; round < 4; ++round) {
      const std::uint64_t f = mix(key ^ (round << 58) ^ r) & mask;
      const std::uint64_t t = l ^ f;
      l = r;
      r = t;
    }
    return (l << half) | r;
  };
  // Cycle walking: permuting again until the value is below count keeps it a permutation of
  // 0..count-1.
  std::uint64_t v = permute(pos);
  while (v >= count)
    v = permute(v);
  return v;
}

training_scene world_scene(cvc::app &app, const w::world_spec &spec, const world_scene_options &o,
                           const w::world_input_resolver &resolve) {
  if (!(o.scale > 0.0) || !(o.rr_m >= 0.0) || !(o.d_hat_m > 0.0) || !(o.vmax_mps > 0.0) ||
      !(o.dt > 0.0f))
    throw std::invalid_argument(std::string(kWho) + "a world's scene needs a scale, d_hat, vmax "
                                                    "and dt above 0 and rr at least 0");
  const w::generated_world world = w::generate_world(app, spec, resolve);
  const world_grid g = make_grid(world.geometry(), o.cell_m, o.half_m, o.inflate);
  return grid_scene(g, o.scale, static_cast<float>(o.rr_m * o.scale),
                    static_cast<float>(o.d_hat_m * o.scale), o.dt,
                    static_cast<float>(o.vmax_mps * o.scale));
}

// ── world_scene_cache ──

std::shared_ptr<const training_scene>
world_scene_cache::get(cvc::app &app, const w::world_spec &spec,
                       const w::world_input_resolver &resolve) {
  const std::string id = w::world_id(spec);
  const auto it = _scenes.find(id);
  if (it != _scenes.end()) {
    _uses.splice(_uses.begin(), _uses, it->second.use);
    return it->second.scene;
  }
  auto scene = std::make_shared<const training_scene>(world_scene(app, spec, _o, resolve));
  ++_builds;
  _uses.push_front(id);
  _scenes.emplace(id, entry{scene, _uses.begin()});
  while (_keep > 0 && _scenes.size() > _keep) {
    _scenes.erase(_uses.back());
    _uses.pop_back();
  }
  return scene;
}

std::shared_ptr<const training_scene>
world_scene_cache::get(cvc::app &app, const std::string &id,
                       const w::world_input_resolver &resolve) {
  const auto it = _scenes.find(id);
  if (it != _scenes.end()) {
    _uses.splice(_uses.begin(), _uses, it->second.use);
    return it->second.scene;
  }
  return get(app, registered(app, id), resolve);
}

// ── world_list ──

world_list::world_list(cvc::app &app, const std::vector<std::string> &ids) {
  for (const std::string &id : ids) {
    w::world_spec s = registered(app, id);
    std::string full = w::world_id(s);
    if (std::find(_ids.begin(), _ids.end(), full) != _ids.end())
      throw std::invalid_argument(std::string(kWho) + "world " + id + " is listed twice");
    _ids.push_back(std::move(full));
    _specs.push_back(std::move(s));
  }
  _count = _ids.size();
}

world_list::world_list(cvc::app &app, const train_worlds &tw, const std::string &role) {
  if (!tw.split)
    throw std::invalid_argument(std::string(kWho) + "role '" + role + "' needs a split");
  const w::world_split &s = *tw.split;
  _count = w::world_split_count(s, role); // a role the split lacks, or a sealed one, throws
  const w::world_split_role &r = s.roles.at(role);
  if (!r.ranges.empty()) {
    if (!tw.family)
      throw std::invalid_argument(std::string(kWho) + "role '" + role +
                                  "' lists index ranges: train_worlds::family is needed");
    if (tw.family->id() != s.family)
      throw std::invalid_argument(std::string(kWho) + "the family given is " +
                                  w::world_short_id(tw.family->id()) + ", not the split's " +
                                  w::world_short_id(s.family));
    for (const auto &[lo, hi] : r.ranges) {
      if (!tw.family->contains(lo) || !tw.family->contains(hi))
        throw std::invalid_argument(std::string(kWho) + "role '" + role + "' range [" +
                                    std::to_string(lo) + ", " + std::to_string(hi) +
                                    "] is not inside the family's seeds");
      _in_ranges += hi - lo + 1u;
    }
    _family = tw.family;
    _ranges = r.ranges;
  }
  for (const std::string &id : r.ids) {
    _specs.push_back(registered(app, id));
    _ids.push_back(id);
  }
}

std::string world_list::id(std::uint64_t k) const {
  if (k >= _count)
    throw std::out_of_range(std::string(kWho) + "world " + std::to_string(k) + " of a list of " +
                            std::to_string(_count));
  for (const auto &[lo, hi] : _ranges) {
    if (k <= hi - lo)
      return _family->member_id(lo + k);
    k -= hi - lo + 1u;
  }
  return _ids[static_cast<std::size_t>(k)];
}

w::world_spec world_list::spec(std::uint64_t k) const {
  if (k >= _count)
    throw std::out_of_range(std::string(kWho) + "world " + std::to_string(k) + " of a list of " +
                            std::to_string(_count));
  for (const auto &[lo, hi] : _ranges) {
    if (k <= hi - lo)
      return _family->member(lo + k);
    k -= hi - lo + 1u;
  }
  return _specs[static_cast<std::size_t>(k)];
}

bool world_list::contains(const w::world_spec &s) const {
  const std::string id = w::world_id(s);
  if (std::find(_ids.begin(), _ids.end(), id) != _ids.end())
    return true;
  // A family's member i has seed i: it is in a range when its seed is and it is that member.
  const std::uint64_t i = s.params.seed;
  for (const auto &[lo, hi] : _ranges)
    if (i >= lo && i <= hi)
      return _family->member_id(i) == id;
  return false;
}

} // namespace nav
} // namespace cvc
