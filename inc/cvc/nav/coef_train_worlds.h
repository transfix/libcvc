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

#ifndef __CVC_NAV_COEF_TRAIN_WORLDS_H__
#define __CVC_NAV_COEF_TRAIN_WORLDS_H__

// The coef trainer's worlds (docs/roadmap/WORLD_IDENTITY.md section 8, WI5): a world's training
// scene from its spec, the scenes kept by id, and a run's list of worlds resolved. train_config's
// train_worlds (coef_train.h) is what a caller sets; coef_trainer::train(app) uses these.
//
//   cvc::nav::world_scene_cache scenes(opts);                  // world_scene_options, metres
//   std::shared_ptr<const training_scene> s = scenes.get(app, id);   // built once, by id
//
//   cvc::nav::train_worlds w;                                   // a split and a role
//   w.split = std::make_shared<world_split>(world_split_from_json(split_text));
//   w.family = std::make_shared<world_family>(world_family::from_json(family_text));
//   cvc::nav::world_list train(app, w, w.role);                 // the role's worlds, resolved
//   train.id(train.size() - 1);                                 // a member's id, without a list

#include <cstdint>
#include <cvc/nav/coef_train.h>
#include <cvc/world/world_family.h>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
namespace nav {

// The training scene of a spec's world: generate_world(app, spec, resolve) (its inputs checked by
// their SHA-256), its geometry's grid (make_grid at o.cell_m, o.half_m, o.inflate) and grid_scene
// at o.scale with o's vehicle. Throws what generate_world and make_grid throw.
training_scene world_scene(cvc::app &app, const cvc::world::world_spec &spec,
                           const world_scene_options &o = {},
                           const cvc::world::world_input_resolver &resolve = {});

// Training scenes by world id, each built once (world_scene) and kept: `keep` > 0 keeps that many,
// the most recently used. A scene handed out stays valid while its holder keeps it. Not
// thread-safe: one trainer at a time.
class world_scene_cache {
public:
  explicit world_scene_cache(world_scene_options o = {}, std::size_t keep = 0)
      : _o(o), _keep(keep) {}
  const world_scene_options &options() const { return _o; }

  // The scene of a spec's world, by its id (world_id).
  std::shared_ptr<const training_scene> get(cvc::app &app, const cvc::world::world_spec &spec,
                                            const cvc::world::world_input_resolver &resolve = {});
  // The scene of a world the app's registry knows (an id or a prefix of at least 8). Throws
  // std::invalid_argument naming an id it does not know.
  std::shared_ptr<const training_scene> get(cvc::app &app, const std::string &id,
                                            const cvc::world::world_input_resolver &resolve = {});
  bool has(const std::string &id) const { return _scenes.count(id) != 0; }
  std::size_t size() const { return _scenes.size(); }
  std::size_t builds() const { return _builds; } // scenes built, a rebuild after eviction counted

private:
  struct entry {
    std::shared_ptr<const training_scene> scene;
    std::list<std::string>::iterator use;
  };
  world_scene_options _o;
  std::size_t _keep = 0, _builds = 0;
  std::map<std::string, entry> _scenes;
  std::list<std::string> _uses; // most recent first
};

// A list of worlds resolved: train_worlds' ids, or a role of its split. Its k-th world is found
// without listing the role (a role of 100000 members is not expanded): the role's index ranges'
// members in order, then its listed ids (world_split_members' order).
class world_list {
public:
  world_list() = default;
  // `ids` resolved through the app's registry (std::invalid_argument naming one it does not
  // know).
  world_list(cvc::app &app, const std::vector<std::string> &ids);
  // `role` of w.split (w.family for its ranges). Throws std::invalid_argument for a role the split
  // does not have, a sealed role, ranges with no family or a family that is not the split's, and
  // a listed id the registry does not know.
  world_list(cvc::app &app, const train_worlds &w, const std::string &role);

  std::uint64_t size() const { return _count; }
  bool empty() const { return _count == 0; }
  std::string id(std::uint64_t k) const;
  cvc::world::world_spec spec(std::uint64_t k) const;
  // Whether the list holds the world of `s` (one of its ids, or the member of a range).
  bool contains(const cvc::world::world_spec &s) const;

private:
  std::shared_ptr<const cvc::world::world_family> _family;
  std::vector<std::pair<std::uint64_t, std::uint64_t>> _ranges; // the family's members, inclusive
  std::vector<std::string> _ids;                                // full ids, after the ranges
  std::vector<cvc::world::world_spec> _specs;                   // theirs
  std::uint64_t _in_ranges = 0, _count = 0;
};

} // namespace nav
} // namespace cvc

#endif // __CVC_NAV_COEF_TRAIN_WORLDS_H__
