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

#ifndef __CVC_ARIADNE_WORLD_GYM_H__
#define __CVC_ARIADNE_WORLD_GYM_H__

#include <cstdint>
#include <cvc/ariadne/world_vehicles.h> // entity_spec
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

class AppRuntime;
class SceneWorld;
class holon;

// ----------------
// The gym: a world document driven by reset, step and observe (ARIADNE_WORLDS.md §14, L4)
// ----------------
// A world document (its scene's worlds, physics and bodies, its world: vehicles: and spawns:)
// run headless, with no GL and no window, and driven one control tick at a time:
//
//   cvc::ariadne::WorldGym gym("world_lab.ari", opts);   // loads it on an app of its own
//   gym_observation o = gym.reset(7);                    // the agents spawned, seeded
//   while (true) {
//     gym_step s = gym.step(steer, accel);               // a tick of every agent's command
//     if (s.terminated || s.truncated) break;
//   }
//   gym.save_log("episode.csv");
//
// The agents are the world's vehicles (WorldVehicles), each a Jolt vehicle in the scene's own
// physics world. A step gives each its command for one navigator tick (gym_options::tick, by
// default cvc::kSimTick, 7 quanta of 1/120 s: a whole number of physics steps): the steering's
// bicycle angle (rad, + left) and the acceleration along its heading (m/s^2). A command that is not
// finite leaves that agent to its controller for the tick (nav@1, the navigator, drives it to its
// goal; none holds it still), so NaN everywhere is the navigator's baseline.
//
// The world steps on its clock, paused, only by step(): N steps from a reset with one seed and
// one list of commands give the same world on every run. Each gym has its own app (state tree,
// clock, physics world), so one process runs many side by side; the same document opens in
// arigl to watch one.
//
// Keys, under `<prefix>.gym`: episode, step, time, return (the reward summed over the agents and
// the episode), done (1 once terminated or truncated), agents, world (the world's id: gym_
// observation::world), status.
//
// LOCAL IS THE SAME (ARIADNE_WORLDS.md §18.2, OW7a). The world runs in a server-role holon of the
// gym's own (local_holon()), as a relay's runs in its holon: the same world, the same entities,
// the same code path. Its clock is lockstep, and a step advances it one physics step at a time;
// the world takes the steps the gym's own clock would have given it, to the bit. So people can be
// in it (gym_options::people): avatars, bodies in the world beside the vehicles, which the cars
// shove and are slowed by and which the navigators steer around, as on the relay. A build without
// the holon's avatar physics (no Jolt) steps the world on the gym's clock, without people.

// A person in the gym's world (gym_options::people): an avatar standing at (x, y) facing `yaw`
// (rad), walking at `walk` m/s along it from the reset on (0: standing). Its body is the room's
// rules' avatar body (a 70 kg, 0.5 x 0.5 x 1.7 m box), on the world's ground under it.
struct gym_person {
  std::string name; // its participant id in the holon ("" person <i>)
  double x = 0.0, y = 0.0, yaw = 0.0;
  double walk = 0.0;
};

// Every agent at one tick, as flat arrays of `n` (SI: m, rad, m/s), in spawn order.
struct gym_observation {
  std::uint64_t episode = 0; // resets so far
  std::uint64_t step = 0;    // steps since the reset
  double time = 0.0;         // s since the reset
  // The world the agents are in, by its id (WORLD_IDENTITY.md section 6): the world on's generated
  // worlds' ids (SceneWorld::world_id), comma-separated in its nodes' order; empty for a world
  // with none.
  std::string world;
  std::size_t n = 0;
  std::vector<std::uint64_t> id;  // the entity ids (WorldVehicles)
  std::vector<std::string> plant; // what drives each: jolt, kinematic, dynamic or dynamic4w
  // The chassis's centre and heading (0 along +x, counter-clockwise), its speed along the heading
  // (negative backing up), its velocity in the world, the steering's angle now.
  std::vector<double> x, y, z, yaw, speed, vx, vy, steer;
  // Its goal, the distance to it, and within `reach` of it.
  std::vector<double> goal_x, goal_y, goal_dist, reach;
  std::vector<std::uint8_t> reached;
  // Over the last tick: touching the world's bodies other than its ground and the people
  // (hit_obstacle), touching another vehicle (hit_vehicle), touching a person (hit_person,
  // gym_options::people), and any of these (collided).
  std::vector<std::uint8_t> collided, hit_obstacle, hit_vehicle, hit_person;
  // Out of the world: off its grid, or more than 5 m below the grid's ground under it (fallen off
  // an edge, or through the ground). The episode ends.
  std::vector<std::uint8_t> out;
  // The distance to anything blocked in the world's grid along each ray from the chassis's centre
  // (n x rays, row-major), at `ray_angles` off the heading, up to `range_m`.
  std::vector<float> ranges;
  std::vector<double> ray_angles;
  double range_m = 0.0;
  // Each agent's body and envelope: the chassis's length and width, its wheelbase, the steering's
  // lock (rad), its acceleration and braking (m/s^2), its top speed (m/s; 0 unlimited).
  std::vector<double> length, width, wheelbase, max_steer, max_accel, max_decel, max_speed;
  // The people (gym_options::people, in that order): their feet and velocity in the world.
  std::size_t people = 0;
  std::vector<double> person_x, person_y, person_z, person_vx, person_vy;
};

// The world as a differentiable twin of it reads it (fields(); ARIADNE_WORLDS.md §14, L4's twin):
// the navigator's grid with its ground and its signed distance, each on the grid's samples
// (rows x cols, row-major, row 0 at min_y, sample (r, c) at (min_x + c cell, min_y + r cell)).
struct gym_fields {
  int rows = 0, cols = 0;
  double min_x = 0.0, min_y = 0.0, max_x = 0.0, max_y = 0.0, cell = 0.0;
  std::vector<std::uint8_t> occupancy; // 1 blocked, the wall included
  std::vector<float> height;           // the terrain's height (m; 0 without one)
  // The ground's grip under each sample: the dynamic plants' (one value for the whole ground
  // today; a world with materials per cell would give each its own). Double, as the plants
  // sample it, so a twin's ground is theirs to the last bit.
  std::vector<double> mu;
  // The navigator's signed distance (m, + free; cvc::nav::signed_distance) and its gradient
  // (central differences, one-sided at the edges).
  std::vector<float> sdf, sdf_dx, sdf_dy;
  navigator_params navigator; // the navigator the agents drive with
};

// What step() returns.
struct gym_step {
  gym_observation observation;
  std::vector<double> reward; // one per agent
  // Every agent with a goal at it (when goals are held), or one out. An agent whose controller is
  // none has no goal of its own: it parks at its start, which is its goal, and is not counted.
  bool terminated = false;
  bool truncated = false; // the episode reached max_steps
};

// A reward: each agent's, from the observation before a step, the commands it took (as given,
// NaN included) and the observation after.
using gym_reward = std::function<std::vector<double>(
    const gym_observation &before, const std::vector<double> &steer,
    const std::vector<double> &accel, const gym_observation &after)>;

// The default reward: each agent's progress toward its goal over the step (m), less 1 for a tick
// it collided, plus 10 on the step it first reaches its goal.
std::vector<double> gym_progress_reward(const gym_observation &before,
                                        const std::vector<double> &steer,
                                        const std::vector<double> &accel,
                                        const gym_observation &after);

struct gym_options {
  // The document's bind prefix (its keys, <prefix>.vehicles and the rest; "" none).
  std::string prefix;
  // State keys written after the document loads and before its world is first run, as `--set`
  // gives them (a key relative to the prefix: world.seed, scene.world.source, ...).
  std::map<std::string, std::string> set;
  // The scene's world to run ("" the document's).
  std::string world;
  // Each reset makes a generated world on again from the reset's seed (its world.seed, exactly:
  // every unsigned 64-bit seed is its own), so every episode has a world of its own; the same seed,
  // the same world, and the observation and the log name it by its id. Off: one world for all.
  bool regenerate = false;
  // The agents each reset spawns, in this order (a spec's empty archetype: the document's first;
  // its plant: jolt, kinematic, dynamic or dynamic4w, "" the archetype's). Empty: `count` of the
  // document's first vehicle archetype, each with nav@1 when the archetype allows it. A spec
  // without a place starts where the document's spawn points and their policy put it, else at a
  // free point; every draw follows the reset's seed.
  std::vector<entity_spec> agents;
  int count = 1;
  // The document's fleets (its world: vehicles: start: entries with fleet:, by name) each reset
  // lays out after `agents`, from the fleet's seed: plus the reset's seed, so each episode has a
  // layout of its own and the same seed the same one. Their vehicles join the agents in the
  // fleets' order, their goals held (a team's at its rally point). With fleets and no `agents`,
  // the fleets' vehicles are the only agents.
  std::vector<std::string> fleets;
  // Whether an agent at its goal gets another (nav@1's wandering). Off: goals are held for the
  // episode, and it ends when every agent is at its own.
  bool wander = false;
  // The people each reset puts in the world (gym_person), after the agents. A car that touches
  // one has hit a person (gym_observation::hit_person, a collision); the navigators steer around
  // them. Ignored without the local holon (local_holon() null).
  std::vector<gym_person> people;
  // The world in a local server-role holon (OW7a). Off: on the gym's own clock, as before, with
  // no people; the world takes the same steps either way.
  bool holon = true;
  std::uint64_t max_steps = 1000; // steps per episode (58.3 s at the default tick); 0 unlimited
  // The navigator's tick (s): one step of the gym. 0: cvc::kSimTick (7/120 s), the one simulation
  // tick every host shares (cvc/core/sim_tick.h). A whole number of the physics world's steps
  // (1/120 s); another is held to the nearest.
  double tick = 0.0;
  int rays = 16;
  double range_m = 60.0;
  // How long the constructor waits for the world (a generated world being made), s.
  double ready_timeout = 120.0;
  // The navigators keep their drive's telemetry (WorldVehicles::set_drive_telemetry), so plants()
  // reports what each agent's drive did on the last step. It does not change the drive.
  bool drive_telemetry = true;
};

// One row per agent per step (and one per agent at each reset, step 0), every episode since the
// gym was made or the log was cleared.
struct gym_log {
  std::vector<std::uint64_t> episode, step, id;
  std::vector<double> time, x, y, yaw, speed, steer_cmd, accel_cmd, goal_dist, reward;
  std::vector<std::uint8_t> reached, collided;
  // Each episode's world, by its id (gym_observation::world at its reset), by episode.
  std::map<std::uint64_t, std::string> worlds;
  std::size_t size() const { return step.size(); }
  void clear();
};

class WorldGym {
public:
  // Load `document` headless on an app of its own and wait for its world. Throws
  // std::runtime_error when it cannot load, runs no world, offers no vehicles, or its world is
  // not ready in time; the message says which.
  explicit WorldGym(const std::string &document, gym_options options = {});
  ~WorldGym();
  WorldGym(const WorldGym &) = delete;
  WorldGym &operator=(const WorldGym &) = delete;

  // A new episode: every agent gone, the world rebuilt as the document built it (clock at tick
  // 0; with options.regenerate a generated world made from `seed`), the draws seeded with `seed`,
  // and the options' agents spawned. Throws std::runtime_error when an agent cannot be spawned or
  // the world is not made again in options.ready_timeout.
  const gym_observation &reset(std::uint64_t seed = 0);
  // One control tick: each agent's command (n values each; not finite: its controller drives).
  // Throws std::invalid_argument when the sizes are not the agents', std::logic_error before a
  // reset. A reward that throws, or gives other than n values, throws on from here after the step
  // (the gym is at the new tick).
  gym_step step(const std::vector<double> &steer, const std::vector<double> &accel);
  // The agents now (as the last reset or step left them, with any goal set since).
  const gym_observation &observe() const;
  // Drive agent `id` to (x, y) world metres from the next step (its goal in observe() at once).
  // False when it is not an agent in the world.
  bool set_goal(std::uint64_t id, double x, double y);

  // The reward step() pays (gym_progress_reward by default; null puts it back).
  void set_reward(gym_reward reward);

  // ---- what a differentiable twin of the world reads (ARIADNE_WORLDS.md §14, L4's twin) ----
  // The world's fields, as the agents drive in it now. Throws std::logic_error before a reset.
  gym_fields fields() const;
  // Each agent's plant as a model a twin steps (WorldVehicles::plants), in observe()'s order.
  std::vector<entity_plant> plants() const;

  const gym_log &log() const;
  void clear_log();
  // The log as CSV, a header and a row per entry, its last column the episode's world (its id).
  // False when the file cannot be written.
  bool save_log(const std::string &path) const;

  // The seconds one step covers (the navigator's tick).
  double dt() const;
  std::size_t agents() const;
  // The reward summed over the agents and the episode's steps so far.
  double episode_return() const;
  // The load's warnings and the runs' since (the world, the document's programs).
  std::vector<std::string> take_warnings();

  cvc::app &app();
  AppRuntime &runtime();
  SceneWorld &world();
  WorldVehicles &vehicles();
  // The server-role holon the world runs in (OW7a), null in a build without its avatar physics.
  holon *local_holon();

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_WORLD_GYM_H__
