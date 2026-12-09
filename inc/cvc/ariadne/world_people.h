/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// world_people.h — the people a world runs (ARIADNE_WORLDS.md section 18.4, OW3).
//
// A world's people (world: avatars: start:, person_start) are people the server owns: each a body
// like a participant's, whose driver is a navigator (nav@1) or nothing. WorldPeople is their
// navigator and nothing else: it has no physics. Their bodies are a holon's (holon::attach_world),
// which hands it where each one's feet are after every step (set_feet) and drives each body with
// the intent it gives (intent) before every step, as it drives a participant's.
//
// The navigator is nav's sim_world on its kinematic arm, one for all of them, over the world's
// grid (set_ground; SceneWorld hands it the grid its vehicles drive on) with water deeper than
// `depth` blocked. A person plans as a small, slow vehicle that turns about in place: 0.35 m round,
// at its own pace (person_start::speed), at most 1.5 m/s^2, never backing up, passing the others on
// their right. Its normalized size, pace and barrier are the trained policy's (rr 0.15, d_hat 0.35,
// vmax 0.9: kScale 0.4 per metre), so the built-in net and a trained one steer it as they learned
// to steer. Every navigator tick (cvc::sim_tick of the world's step: 7 steps at 120 Hz), each
// person's agent is put where its feet are, the participants and the cars are points its
// separation steers round, and the navigator steps once; the step's displacement over the tick is
// the velocity the person wants, which walker_velocity() (people_walk.h) holds clear of the cars'
// boxes, and the intent is that velocity, facing the agent's heading.
//
// Where a person goes: to its goal: and stays there, along its route: (round again with loop:),
// else from one free point to the next. A person whose driver is none stands where it starts. The
// same document, ground and seed give the same people, starts, goals and intents everywhere.

#ifndef __CVC_ARIADNE_WORLD_PEOPLE_H__
#define __CVC_ARIADNE_WORLD_PEOPLE_H__

#include <array>
#include <cstdint>
#include <cvc/ariadne/avatar_sim.h>  // avatar_intent
#include <cvc/ariadne/world_rules.h> // person_start
#include <cvc/physics/types.h>       // body_state
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace nav {
struct world_grid;
}
namespace ariadne {

class WorldVehicles;

// One of the world's people, as WorldPeople runs it.
struct person_info {
  std::uint64_t id = 0;  // 1, 2, ... in the order they came; never reused
  std::string name;      // its start's name (" 1", " 2", ... after it for a count)
  std::string archetype; // its avatar archetype ("" the first person)
  std::string driver;    // nav@1 or none
  std::string policy;    // "" the built-in net, or a .cvcnav's path
  int team = 0;
  std::array<float, 3> color{0.8f, 0.8f, 0.8f};
  double speed = 1.4;      // m/s, its pace
  bool placed = false;     // on the ground: its start drawn (false until the world has a grid)
  std::uint64_t epoch = 0; // goes up each time it is put back at its start (a new ground, a reset)
  double x = 0.0, y = 0.0, yaw = 0.0; // its start: where its feet go, and its heading (rad)
  double gx = 0.0, gy = 0.0;          // where it is walking to now
  bool arrived = false;               // at a goal it stays at (goal:, a route's end, none)
};

class WorldPeople {
public:
  // The world's physics step (s), whose cvc::sim_tick the navigator ticks on, and the water deeper
  // than `depth` m that its people walk round (the person's controller's swim_depth).
  explicit WorldPeople(double fixed_dt, double depth = 1.2);
  ~WorldPeople();
  WorldPeople(const WorldPeople &) = delete;
  WorldPeople &operator=(const WorldPeople &) = delete;

  // The people of STARTS, each start's count of them, in order; a start's problem (an unreadable
  // policy) warns and leaves its people on the built-in net. Each is placed once the world has a
  // grid. Their ids follow any already there.
  void spawn_starts(const std::vector<person_start> &starts,
                    std::vector<std::string> *warnings = nullptr);
  // One person more (START's count is ignored): its id, or 0 (with WHY) for a start
  // check_world_rules would refuse.
  std::uint64_t spawn(const person_start &start, std::string *why = nullptr);
  // Person ID gone; false for none.
  bool despawn(std::uint64_t id);

  // The ground they walk on (SceneWorld: the world on's grid, as its vehicles have it): a new one
  // (another world, a Regenerate) puts everyone back at a start on it, and null takes them off it
  // (placed false) until the next.
  void set_ground(std::shared_ptr<const cvc::nav::world_grid> grid);
  // Everyone back at its start, as when first placed (a restart: the world was made again).
  void world_reset();

  // The cars they walk round (null: none), read at each tick: footprints() for walker_velocity
  // and the separation. Must outlive this, or be set to null first.
  void set_vehicles(const WorldVehicles *vehicles);
  // The world's other people (a holon's participants), as points in the world's metres, which
  // their separation steers round as it does round each other. Kept until set again.
  void set_movers(std::vector<std::array<double, 2>> xy);
  // Where person ID's feet are now (a holon's body, after each step).
  void set_feet(std::uint64_t id, const cvc::physics::body_state &feet);

  // Before each step of the world: every k-th runs the navigator's tick (k = steps_per_tick()).
  void before_step();
  // What person ID asks to do until the next tick: a velocity (m/s, horizontal) and a facing.
  // False for an unknown person, or one not placed yet.
  bool intent(std::uint64_t id, avatar_intent &out) const;

  // Walk person ID to (x, y) and stay there (its route or wandering ends). False for an unknown
  // person.
  bool set_goal(std::uint64_t id, double x, double y);
  // Their keys (SceneWorld: <prefix>.people, an absolute state path; "" none): a program steers a
  // person by writing `<key>.<name>.goal` (its start's name, when that is a state name) or
  // `<key>.n<id>.goal` as "x, y" (metres); each change is a set_goal. poll() reads them
  // (SceneWorld's sync does, each frame).
  void set_keys(cvc::app *app, const std::string &people_key);
  void poll();
  // Or along ROUTE (round again with LOOP). False for an unknown person or an empty route.
  bool set_route(std::uint64_t id, const std::vector<std::array<double, 2>> &route, bool loop);

  // The people, in id order, and a revision that goes up when one comes or goes, or is put back at
  // its start (its epoch moves).
  std::vector<person_info> people() const;
  std::uint64_t revision() const;
  std::size_t size() const;

  // The navigator's tick in seconds and in steps, and how many it has run.
  double tick_seconds() const;
  int steps_per_tick() const;
  std::uint64_t ticks() const;

  // A person's size and limits as its navigator plans with them (m, m/s, m/s^2).
  static constexpr double kRadius = 0.35;
  static constexpr double kBarrier = 1.0;
  static constexpr double kAccel = 1.5;
  static constexpr double kScale = 0.4; // the navigator's normalized units per metre

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_WORLD_PEOPLE_H__
