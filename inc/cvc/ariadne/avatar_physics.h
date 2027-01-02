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

#ifndef __CVC_ARIADNE_AVATAR_PHYSICS_H__
#define __CVC_ARIADNE_AVATAR_PHYSICS_H__

#include <cstdint>
#include <cvc/algo/wind_field.h>
#include <cvc/ariadne/avatar_sim.h>    // avatar_intent
#include <cvc/ariadne/humanoid_pose.h> // a peer's joint block
#include <cvc/physics/body.h>
#include <cvc/physics/field.h> // field_id
#include <cvc/physics/types.h>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
class height_field;
namespace world {
class world_geometry;
}
} // namespace cvc

namespace cvc {
namespace physics {
class world;
struct world_config;
class flow_velocity;
class g1_walker;
struct g1_energy;
class mujoco_world_contact;
} // namespace physics
namespace ariadne {

// ----------------
// cvc::ariadne::avatar_world (H1 physics)
// ----------------
// The room's avatars as rigid bodies in a Jolt cvc::physics::world: each avatar is a dynamic box
// with a mass, under gravity, colliding with the other avatars and with the room's static objects
// (the ground it stands on, the reference cube, ...). The holon steps it once per quantum: the
// server with every avatar dynamic (the authority), a client with its OWN avatar dynamic and each
// peer a kinematic body held at the pose it is shown at (so the client predicts bumping into it;
// what the peer does in return is the server's call).
//
// An intent DRIVES its avatar (drive()) through its CONTROLLER (ARIADNE_CONFERENCE_ROADMAP.md §5k):
// what turns a participant's intent into forces on its body. There is one so far, the walker: the
// horizontal velocity eases toward the intent's, pushed with at most the energy policy's
// force_max (so a heavier body accelerates more slowly), and the body is held upright facing the
// intent's yaw. Everything else -- gravity, a push from a heavier avatar, stopping at the cube --
// is the solver's. The avatar's material is frictionless (the drive is its grip on the floor), so
// a still avatar shoved by another slides and the drive brings it back to rest.
//
// The controller pays for what it does from the avatar's reserve (avatar_energy_policy, the same
// for every avatar): the positive work it does on the body, plus carrying the body along. The
// server sets the policy, and a client predicts under the same one, so both spend alike.
//
// Poses in and out are the avatar's FEET (body_state.position at floor level, as holon_sync
// replicates and room_view draws); the box's centre is half its height above them.
//
// ONE WORLD (ARIADNE_WORLDS.md section 18.2): an avatar_world made over a world it does not own
// (the shared-world constructor: a server document's SceneWorld, with its statics, its vehicles and
// its other bodies) puts the avatars in that world. Its owner steps it, and its gravity and air are
// the owner's: step(), set_statics(), set_wind() and set_time() are then not this class's to do
// (step and set_statics throw std::logic_error; the wind and the time are the owner's, no-ops), and
// set_gravity() only prices the walk. Avatars there meet everything else in the world: a car
// shoves them, and they stop what they are heavy enough to stop.
//
// The world runs in cvc::physics' cross-platform determinism mode, so the server (Linux) and a
// client (Windows, wasm) stepping the same inputs from the same state agree -- what client
// prediction relies on. Creation order is part of a Jolt run, so statics are always created first,
// in the order given.

// An avatar's physical body: its archetype's (world_rules.h), the same for every avatar so far.
struct avatar_body {
  double mass = 70.0;  // kg
  double width = 0.5;  // m, the box's x and y edge
  double height = 1.7; // m
  // kg/m^3, a person's (OW9b, ARIADNE_WORLDS.md section 18.10): in water the box displaces
  // mass / density, not its own volume, so a person floats head-out (98.5% of the box under)
  // rather than like a cork. The box stays the shape for contact and prediction.
  double density = 985.0;
  bool operator==(const avatar_body &) const = default;
};

// The share of an avatar's box that displaces water (physics::body_desc::displacement): its mass
// over the body's density, over the box's volume. 0.167 for the default person.
double avatar_displacement(const avatar_body &body, double mass);

// What an avatar is doing when its battery is refilled, which sets how fast
// (avatar_energy_policy::refill_*): exhausted (its battery ran out and has not refilled
// recover_fraction of itself since), else by how fast it moves across the ground before its drive:
// under 0.1 m/s resting, more than 5% past its controller's walk_speed running, else walking. A
// robot's speed is its last command's: its pelvis surges past its walk speed within each stride,
// and only the relay runs one (a client's stand-in asks no refill).
enum class avatar_refill_state : std::uint8_t { rest, walk, run, exhausted };
// "rest", "walk", "run", "exhausted".
const char *avatar_refill_state_name(avatar_refill_state s);

// What an avatar's controller may spend (§5k). The SERVER sets it, the same for every avatar, and
// publishes it in the room (room_avatar.h) so a client predicts under the same rule.
struct avatar_energy_policy {
  // false: no budget, only the force limit (the reserve stays full).
  bool enabled = true;
  // The most the controller pushes the body with, whatever its mass, in N: 840 N moves the
  // default 70 kg at 12 m/s^2, a 140 kg body at 6.
  double force_max = 840.0;
  double power_max = 1200.0;    // W: the most it spends in a step
  double reserve_max = 30000.0; // J: the battery
  // What refills the battery, W, by what the avatar is doing (avatar_refill_state). It comes from
  // the room's shared reserve (avatar_shared_policy) while that is on, else from nowhere. An empty
  // battery may spend what refills it (`rest`), so the walking refill is the pace a tired walker
  // keeps: 300 W carries 70 kg at about 2.1 m/s. Resting refills fastest (a 30 kJ battery in 75 s),
  // running slowest; an exhausted avatar gets the walking rate. A document's `power_rest: W` sets
  // all four (the single refill before ARIADNE_WORLDS.md section 18.13).
  double refill_rest = 400.0;
  double refill_walk = 300.0;
  double refill_run = 100.0;
  double refill_exhausted = 300.0;
  double refill(avatar_refill_state s) const;
  // Carrying the body along costs c x m g |v| (horizontal), so a steady walk on the frictionless
  // floor is not free. c is its cost of transport: transport_cost (a walking human's) up to the
  // controller's walk_speed, rising in a straight line to run_cost (a running human's, about
  // 1 kcal/kg/km) at its run_speed, and run_cost beyond. A run_cost below transport_cost is
  // taken as transport_cost: running never costs less per metre than walking. A 70 kg walker
  // sustains about 2.1 m/s on resting power, and pays 1100 W to run at 4 m/s.
  double transport_cost = 0.2;
  double run_cost = 0.4;
  // When the reserve runs out: `rest` leaves resting power (it slows to what that sustains);
  // `stop` stops it speeding up at all until recover_fraction of the reserve has refilled.
  enum class when_empty { rest, stop };
  when_empty empty = when_empty::rest;
  double recover_fraction = 0.25;
  bool operator==(const avatar_energy_policy &) const = default;
};

// Where an avatar's reserve went since it was added, in J (the energy books). They balance:
//   reserve now = start + refilled - work - carried - overflow + unpaid + corrections
//                 - robot_charged
struct avatar_ledger {
  double start = 0.0;       // the reserve it was added with
  double refilled = 0.0;    // its refills: what it drew from the room's shared reserve, when on
  double work = 0.0;        // positive work on the body: speeding up, pushing
  double carried = 0.0;     // carrying the body along (transport_cost to run_cost x m g |v|)
  double overflow = 0.0;    // refill a full reserve could not hold (back to the shared reserve)
  double unpaid = 0.0;      // spending an empty reserve could not cover (a `stop` coming to rest)
  double corrections = 0.0; // set_reserve's changes: the server correcting a client's prediction
  double distance = 0.0;    // m moved horizontally
  double time = 0.0;        // s of drives booked
  double exhausted_time = 0.0;
  double peak_power = 0.0; // W, the most one drive spent (a robot's: the most it drew)
  // A robot's (humanoid@1, docs/MUJOCO.md "Energy"): what its motors drew in its MuJoCo steps,
  // by line (cvc::physics::g1_energy: positive mechanical work, the windings' copper loss, the idle
  // draw of the rest), and what of it the reserve paid: all of it with the controller's `charge`
  // (avatar_humanoid::charge), none without (shown, not charged). Only robot_charged is in
  // residual(); the other three are what it drew.
  double robot_motors = 0.0;
  double robot_copper = 0.0;
  double robot_idle = 0.0;
  double robot_charged = 0.0;
  // Swimming's share of the lines above (walker@2, OW9c): the work and carrying it paid for while
  // swimming, in J, and the metres it swam. In `work` and `carried` already, so not in residual().
  double swam = 0.0;
  double swam_distance = 0.0;
  // Running's share (the run key; an intent asking faster than the controller's walk_speed, on
  // foot): the work and carrying it paid for while running, in J, and the metres it ran. A
  // robot's: what its motors drew while running (humanoid@1's run is a fast walk up to its
  // max_vx). In the lines above already, so not in residual().
  double ran = 0.0;
  double ran_distance = 0.0;
  // The books' own error: what the lines do not account for (0 up to rounding).
  double residual(double reserve) const {
    return reserve -
           (start + refilled - work - carried - overflow + unpaid + corrections - robot_charged);
  }
};

// What carrying a body along costs per m g |v| at speed v (its cost of transport): c0 up to v0,
// rising in a straight line to c1 at v1, c1 beyond; c0 throughout when v1 <= v0.
struct avatar_carry_price {
  double c0 = 0.0, v0 = 0.0, c1 = 0.0, v1 = 0.0;
  double at(double v) const;
  // The speed whose carrying costs X per m g (at(v) v = X): the fastest X pays for. Infinite when
  // carrying is free.
  double speed_for(double x) const;
  bool free() const { return c0 <= 0.0 && c1 <= 0.0; }
};
// On foot under P, for a controller walking at WALK and running at RUN (m/s): transport_cost up
// to WALK, rising to run_cost (at least transport_cost) at RUN.
avatar_carry_price avatar_foot_price(const avatar_energy_policy &p, double walk, double run);

// The room's shared reserve (ARIADNE_WORLDS.md section 18.13): the store every battery refills
// from. It holds up to `capacity` J, starts with `start`, and regenerates `regen` W of its own.
// Once a tick, before the drives (avatar_world::refill), each battery with a budget asks its
// state's refill (avatar_energy_policy::refill_*); while the shared reserve holds that much, each
// gets all it asked, else each the same share of it. What a battery could not hold (it was full)
// goes straight back. The defaults suit an average room of several people (ARIADNE_WORLDS.md
// section 18.13 sizes them): a room standing about draws nothing, five walking draw less than it
// regains (six a little more), and a crowd all refilling at once empties it only after minutes.
// Off: each battery refills from nowhere, at its state's rate.
struct avatar_shared_policy {
  bool enabled = true;
  double capacity = 600000.0; // J: twenty 30 kJ batteries
  double regen = 1500.0;      // W: five walkers' refill (300 W each)
  double start = 600000.0;    // J, when it is made or turned on
  bool operator==(const avatar_shared_policy &) const = default;
};

// The shared reserve now, and its books, in J. They balance:
//   level = start + regenerated - spilled - given - lent + corrections
struct avatar_shared_reserve {
  double level = 0.0;
  double share = 1.0; // of what the batteries asked, what the last refill gave each (1: all of it)
  double asked = 0.0; // W the batteries asked in the last refill
  double lent = 0.0;  // J granted to batteries whose drives have not yet taken it
  struct books {
    double start = 0.0;
    double regenerated = 0.0;
    double spilled = 0.0;     // regeneration a full shared reserve could not hold
    double given = 0.0;       // what the batteries kept (a grant less what they could not hold)
    double corrections = 0.0; // a policy's cut or fill; a client's following the server's level
  } ledger;
  double residual() const {
    return level - (ledger.start + ledger.regenerated - ledger.spilled - ledger.given - lent +
                    ledger.corrections);
  }
};

// An avatar's energy now.
struct avatar_energy {
  double reserve = 0.0;   // J
  double power = 0.0;     // W spent over the last drive (a robot's: what its motors drew)
  bool exhausted = false; // ran out, waiting for recover_fraction (`stop` stands still meanwhile)
  // Its state at the last refill (avatar_world::refill), and the refill it got then, W.
  avatar_refill_state state = avatar_refill_state::rest;
  double refill = 0.0;
  avatar_ledger ledger;
  // A robot this world runs (humanoid@1): its model's mass (kg), what its cost of transport is per;
  // 0 for anything else, and for a robot's stand-in (avatar_kind::robot_stand_in).
  double robot_mass = 0.0;
};

// How an avatar is in the water (walker@2, ARIADNE_WORLDS.md section 18.10): its controller's
// state, which the relay publishes beside the pose (room_avatar.h) for drawing.
enum class avatar_motion : std::uint8_t {
  walking,  // dry, or the water below wade_depth: walker@1
  wading,   // feet on the bed, the water from wade_depth to swim_depth: slower by the depth
  swimming, // the water over swim_depth, or the feet off the bed with the water over half of it
};
// "walking", "wading", "swimming".
const char *avatar_motion_name(avatar_motion m);
// The motion NAME names; false (OUT untouched) for any other text.
bool avatar_motion_of(const std::string &name, avatar_motion &out);

// walker@2's knobs (section 18.10.2), from its controller's params; off for walker@1, which
// ignores the water. Every speed is m/s, every depth metres of water above the feet.
struct avatar_swim {
  bool on = false;
  double walk_speed = 2.0;   // what a walk asks: a swim's pace is the intent's share of it
  double wade_depth = 0.3;   // wading from here...
  double swim_depth = 1.2;   // ...swimming from here (chest-high)
  double wade_slow = 0.6;    // the pace lost wading, at swim_depth
  double swim_speed = 1.0;   // a swim asked at walk_speed
  double swim_sprint = 1.8;  // the fastest a run swims
  double swim_force = 300.0; // N, the most a stroke pushes with, each way (across, up and down)
  double dive_speed = 0.8;   // diving and surfacing (move.z, -1 to 1, a share of it)
  double climb_height = 0.6; // the highest edge above the water a stroke up climbs onto
  double swim_cost = 0.8;    // carrying the body while swimming: swim_cost m g |v|, v the water's
  bool operator==(const avatar_swim &) const = default;
};
// Its knobs from a controller's params (walk_speed, wade_depth, ...: each one left out keeps its
// default), on.
avatar_swim avatar_swim_of(const std::map<std::string, double> &params);

// HUMANOID@1 (ARIADNE_WORLDS.md section 18.12; docs/MUJOCO.md, "Walking"): every avatar is a
// Unitree G1 walking in MuJoCo (cvc::physics::g1_walker: unitree_rl_gym's policy on the Menagerie's
// G1), on its own MuJoCo ground (the world's terrain, or a floor at its feet), and its body in this
// world is a proxy: a dynamic box of the robot's mass, set where the robot is at each drive.
//
// CONTACT (docs/MUJOCO.md, "Contact with the world"), both ways. Each drive puts the bodies near
// the robot into its MuJoCo contact slots (avatar_humanoid::contact_slots): each dynamic or
// kinematic body of the world (a car's chassis, a prop, another avatar's box) as its shape (a
// sphere, else its box about its centre of mass), its mass and inertia, moving as it moves, and
// each link of another robot that has not driven yet this tick as its own geoms with its apparent
// mass and inertia, and the static bodies' surfaces near it (a wall, a building, a step: a box as
// itself, a mesh by its faces; not the ground the robot stands on, which MuJoCo has already).
// MuJoCo steps the robot and those bodies together, so the robot meets each with its own feet,
// hands and torso and its true inertia: it stops a light box or is stopped by it, stands on it, is
// knocked over by a car, puts a hand on a wall. What the robot's contacts did to each body comes
// back as an impulse: on a world body now (physics::world::add_outside_contact, which the step
// reports as the body's contact, so a vehicle's plant takes it), on another robot's links over its
// next drive. A kinematic or static body does not give. On a client, a peer's avatar (a kinematic
// body it only follows) is met as the relay has it, a dynamic body of the avatar's mass, and not
// pushed. The proxy then meets nothing. With contact_slots 0 the proxy meets everything, a box, and
// what a touch did to its velocity in the last step comes back to the robot as a push on its
// torso (physics::mujoco_world_contact does the slots' part for any host).
//
// GROUND FRICTION: with the terrain's surfaces named (avatar_humanoid::terrain_surfaces), each
// collision geom of the robot slides on the friction of the world material of the terrain's cell
// under it (the material's friction now: a rain's wetness too), and keeps the model's own off the
// terrain, on a cell of the default material, and without names.
//
// A drive turns the intent into a velocity command (humanoid_command), and the
// robot takes the 2 ms MuJoCo steps the world's time has reached, so the policy keeps its 2 ms step
// and 20 ms control period on any holon rate. A robot that falls stands up again where it fell (the
// policy cannot get up).
//
// Its energy is its motors' (docs/MUJOCO.md, "Energy"): what they draw in its MuJoCo steps
// (g1_walker's books) goes into the avatar's ledger as its own lines (robot_motors, robot_copper,
// robot_idle), its power and peak are that draw, and its distance the pelvis's. Its battery (the
// reserve) pays that draw, and refills from the room's shared reserve as a person's does
// (avatar_shared_policy, ARIADNE_WORLDS.md section 18.13): the draw comes off both. A robot whose
// battery runs out stands until recover_fraction of it has refilled, whatever the policy's `empty`
// (a robot cannot walk slower on less power). A controller's `charge: 0` only shows the draw (the
// battery is not spent).
struct avatar_humanoid {
  bool on = false;
  // The robot's MJCF: the Menagerie's unitree_g1/scene.xml (the host finds it; holon_config).
  std::string model;
  // The fastest it is asked to go (forward m/s, sideways m/s, turning rad/s), within the policy's
  // range (vx -0.8 to 1, vy +-0.5, wz +-1): a move faster than these is cut to them.
  double max_vx = 1.0, max_vy = 0.5, max_wz = 1.0;
  double k_yaw = 2.0; // the turn toward the intent's facing: rad/s per rad of error
  // Its walking network (the controller's `walk_policy` param): 0, unitree_rl_gym's (flat ground,
  // the default); 1, the one trained over rough and sloped ground (cvc::physics::
  // g1_network_rough); 2, that one trained on to swing its arms (g1_network_arms). Any other value
  // is -1, which check_world_rules refuses (and a robot so made walks on the default).
  int walk_policy = 0;
  // A fallen robot (the controller's `get_up` param): the seconds it tries to get up, with the
  // get-up network (cvc::physics::g1_network_getup), before it stands again where it fell; 0 (the
  // default) stands it again at once, as before there was a get-up network.
  double get_up = 0.0;
  // The battery pays its motors' draw (the controller's `charge` param, on unless 0); else the
  // draw is only shown.
  bool charge = true;
  // Its MuJoCo ground: the world's terrain (the holon gives it), or null for the model's floor,
  // a plane, raised to the height of the feet each robot is stood on (a flat world is best given
  // so: see docs/MUJOCO.md).
  std::shared_ptr<const cvc::height_field> terrain;
  // Its terrain's surfaces by id (the cells' cell_materials), each the name of the world material
  // it is in the world the avatars are in ("" for one that is none): what its ground friction
  // reads. Empty: the model's frictions everywhere. The holon gives it with the terrain.
  std::vector<std::string> terrain_surfaces;
  // The bodies it can meet in MuJoCo at once (the controller's `contact_slots` param, up to 64):
  // the nearest each drive. 0: none, the proxy meets everything as a box.
  int contact_slots = 12;
  bool operator==(const avatar_humanoid &) const = default;
};
// Its knobs from a controller's params (max_vx, max_vy, max_wz, k_yaw, charge, walk_policy, get_up,
// contact_slots: each one left out keeps its default), on; the model is the host's to set.
avatar_humanoid avatar_humanoid_of(const std::map<std::string, double> &params);
// mjchar's from_intent: a One World intent (a move in the world's frame, m/s, and an absolute
// facing) as the walker's command (forward, left, yaw rate) for a robot heading `heading`: the
// move turned into its heading frame and cut to max_vx and max_vy, the turn k_yaw times the
// wrapped error to the intent's facing, cut to max_wz.
cvc::physics::vec3 humanoid_command(const avatar_intent &in, double heading,
                                    const avatar_humanoid &h);

// AN AVATAR'S KIND: what it is in the world -- its body, the walker's jump and swimming, its walk
// and run, and whether it is a robot (humanoid@1). The world has one (set_body, set_jump_speed,
// set_gait, set_swim, set_humanoid), which every avatar is until it is given one of its own
// (avatar_world::set_kind): a participant who picked another person than the room's
// (ARIADNE_WORLDS.md section 18.12), a G1 among people or a person among G1s.
struct avatar_kind {
  avatar_body body;
  double jump_speed = 4.0;
  // What its controller's keys ask walking and running (controller_walk_speed and
  // controller_run_speed, world_rules.h), m/s: an intent faster than walk_speed is a run, and the
  // price of carrying the body rises from walking's to running's between the two.
  double walk_speed = 2.0, run_speed = 4.0;
  avatar_swim swim;
  avatar_humanoid humanoid;
  // A robot (humanoid@1) this world does not run, its box standing in for it (a client that does
  // not predict robots, or a host without MuJoCo or the model): the box books no energy, its
  // reserve left as it is and its power 0. What the robot draws is booked where it runs (the relay
  // publishes it: room_avatar.h, write_avatar_robot_energy).
  bool robot_stand_in = false;
  // The energy policy its avatars spend under (its controller's, world_rules::policy_of), none
  // for the world's (set_energy_policy).
  std::optional<avatar_energy_policy> energy;
  bool operator==(const avatar_kind &) const = default;
};

// A static object avatars collide with: the room scene's ground, boxes and spheres; or, from the
// world document itself (world_replica, ARIADNE_WORLDS.md section 18.5, OW5c), a static body as
// the document's world made it (`body`: its shape and pose, a mesh's or a terrain's included) or
// the colliders a node makes at run time (`geometry`: a generated world's terrain and buildings).
struct avatar_static {
  enum class kind { box, sphere, body, geometry };
  kind type = kind::box;
  cvc::physics::vec3 center;
  cvc::physics::quat rotation;
  cvc::physics::vec3 half_extents{0.5, 0.5, 0.5};             // box
  double radius = 0.5;                                        // sphere
  std::shared_ptr<const cvc::physics::body_desc> body;        // body: made static
  std::shared_ptr<const cvc::world::world_geometry> geometry; // geometry: its collide items
  // body: its surface (friction, restitution) as the world it came from has it (body->material is
  // that world's id, not this one's); null: this world's default (ARIADNE_WORLDS.md section 18.5,
  // OW5h). A geometry's items carry their own surface classes.
  std::shared_ptr<const cvc::physics::material> material;
  // Ground a vehicle drives on (OW5p), as the relay's world has it (SceneWorldBody::ground): a
  // vehicle's chassis touching it has not hit anything. A geometry's: its height fields (its
  // terrain), not its other items (its buildings) or its edge walls.
  bool ground = false;
};

class avatar_world {
public:
  // Throws cvc::unsupported_exception when this build has no Jolt backend.
  avatar_world(double fixed_dt, const avatar_body &body,
               const avatar_energy_policy &energy = avatar_energy_policy{});
  // ... in a world of its own made with CFG (its backend Jolt, its step and gravity CFG's), for a
  // world that must step as another does (vehicle_dynamics.h's jolt plant: the relay's config).
  avatar_world(const cvc::physics::world_config &cfg, const avatar_body &body,
               const avatar_energy_policy &energy = avatar_energy_policy{});
  // The avatars in `shared`, a world the caller owns and steps (see ONE WORLD above): its fixed_dt
  // is the walker's step and its gravity prices the walk. `shared` must outlive this, or this must
  // be released (release()) first. The avatars' material goes into `shared` with the first avatar,
  // so a world no one stands in is as its owner made it (its state_hash too).
  avatar_world(cvc::physics::world &shared, const avatar_body &body,
               const avatar_energy_policy &energy = avatar_energy_policy{});
  // A shared world's avatars stay in it (the world may be gone already); release() takes them out.
  ~avatar_world();
  avatar_world(const avatar_world &) = delete;
  avatar_world &operator=(const avatar_world &) = delete;

  // Whether the world is someone else's (the shared-world constructor).
  bool shares_world() const { return _own == nullptr; }
  // A shared world: take every avatar's body out of it, and forget the avatars.
  void release();
  // A shared world that its owner replaced (a restart): the avatars again, in `shared` now, each at
  // `feet` (by pid; one not there keeps where it was last read, at rest), with its mass and its
  // reserve. The old world is not touched (it may be gone).
  void move_to(cvc::physics::world &shared,
               const std::map<std::string, cvc::physics::body_state> &feet);
  cvc::physics::world &world() { return *_world; }

  // Replace the static objects (a body or a geometry without one is skipped). Avatars are
  // re-created after them (same pids, same states), so the world's creation order stays
  // statics-then-avatars. Not in a shared world (its owner's bodies are the statics):
  // std::logic_error.
  void set_statics(const std::vector<avatar_static> &statics);
  // The world's body from now on (every avatar's without a kind of its own, set_kind): each is
  // re-created at its feet, keeping its velocity and its reserve, with the new mass unless set_mass
  // gave it its own.
  void set_body(const avatar_body &body);
  // The world's gravity (m/s^2) from the next step; carrying a body along (transport_cost) costs
  // its weight under it.
  void set_gravity(const cvc::physics::vec3 &g);
  const cvc::physics::vec3 &gravity() const { return _gravity; }
  // The room's wind (world_physics' wind, O14): a flow field of air (1.225 kg/m^3, C_d 1) whose
  // velocity is the wind (cvc::physics::wind_flow, its height profile over `base_z`), so it pushes
  // every dynamic avatar with drag against its box (0.5 x 1.7 m across it: 50 N at 9 m/s), and
  // the walker leans into it within force_max. A speed of 0 takes the field out.
  void set_wind(const cvc::algo::wind_state &w, double base_z = 0.0);
  // The water the avatars are in (OW9a, ARIADNE_WORLDS.md section 18.10): fluid fields as the
  // relay's world has them (a sea, its free surface read at set_time's time), so a dynamic avatar
  // floats and is dragged as it is there. Replaces the water set before; an empty list dries the
  // world. A shared world's water is its owner's: nothing.
  void set_water(const std::vector<cvc::physics::field> &water);
  // The time the wind's gusts are read at (world::set_field_time): the holon sets it to its tick's,
  // so the server and every client read the same gust at the same tick.
  void set_time(double t);

  // Add an avatar standing at `feet` (dynamic: simulated; kinematic: placed by the host).
  void add_avatar(const std::string &pid, const cvc::physics::body_state &feet, bool dynamic);
  void remove_avatar(const std::string &pid);
  bool has_avatar(const std::string &pid) const;
  // Its body in the world (invalid for no such avatar).
  cvc::physics::body_id body_of(const std::string &pid) const;

  // Before a step: drive a dynamic avatar from its intent through its controller, paying from its
  // reserve (see above).
  void drive(const std::string &pid, const avatar_intent &in);
  // The walker's jump (avatar_intent::jump): the upward speed it leaves the ground with (m/s; 4
  // clears about 0.8 m under Earth's gravity, 0 no jumping). It jumps while the intent holds jump
  // and something is under its feet (within 8 cm), and not while already rising; with a budget
  // (avatar_energy_policy) the reserve pays the jump's kinetic energy, and one it cannot pay for
  // is no jump.
  // The world's (an avatar of its own kind jumps as its kind does).
  void set_jump_speed(double v) { _kind.jump_speed = v; }
  double jump_speed() const { return _kind.jump_speed; }
  // What the world's avatars' keys ask walking and running (m/s; avatar_kind::walk_speed): a
  // drive asking faster than WALK is a run, and carrying the body costs more between the two.
  void set_gait(double walk, double run) {
    _kind.walk_speed = walk;
    _kind.run_speed = run;
  }
  // WALKER@2 (OW9c, ARIADNE_WORLDS.md section 18.10.2): with SWIM on, each drive reads the water
  // at the avatar's feet (physics::world::water_at, less its own wake) and the ground under them,
  // and is in one of three motions:
  //   walking   walker@1, jump and all.
  //   wading    walker@1 with the intent's move cut by the depth, to 1 - wade_slow at swim_depth;
  //             no jump above half swim_depth.
  //   swimming  across, toward the intent's move through the water (its share of walk_speed times
  //             swim_speed, at most swim_sprint) with at most swim_force, paying swim_cost m g |v|
  //             for carrying it; no move, no push: the water's drag carries it with the water.
  //             Up and down, move.z (-1 to 1) dives or surfaces at that share of dive_speed with
  //             swim_force; jump is a stroke up, surfacing, or onto an edge in front within
  //             climb_height of the surface, paying m g for the height it climbs.
  // Off (the default), the walker of walker@1, which ignores the water. The world's (an avatar of
  // its own kind swims as its kind does).
  void set_swim(const avatar_swim &swim) { _kind.swim = swim; }
  // Whether the world's avatars are robots' stand-ins (avatar_kind::robot_stand_in).
  void set_robot_stand_in(bool on) { _kind.robot_stand_in = on; }
  const avatar_swim &swim() const { return _kind.swim; }
  // The motion of an avatar's last drive (walking before its first, and always without swim).
  // Throws std::out_of_range for an unknown pid.
  avatar_motion motion(const std::string &pid) const;
  // HUMANOID@1 (avatar_humanoid above): on, every dynamic avatar without a kind of its own (each
  // one here now, at its feet, and each added later) is a G1 in MuJoCo with its proxy; off, each
  // is a box the walker drives again, at the robot's feet. Throws cvc::unsupported_exception when
  // it is on in a build without MuJoCo, and cvc::physics_error when the model does not load; the
  // avatars are then as they were.
  void set_humanoid(const avatar_humanoid &h);
  const avatar_humanoid &humanoid() const { return _kind.humanoid; }
  // An avatar's robot (null for none: humanoid@1 off, a kinematic avatar, an unknown pid): its
  // joints, save() and restore(), digest() for a world's snapshot.
  const cvc::physics::g1_walker *walker_of(const std::string &pid) const;
  cvc::physics::g1_walker *walker_of(const std::string &pid);
  // An avatar's own kind from now on (avatar_kind above), in place of the world's: its body is
  // re-created at its feet with the kind's body (and its mass, unless set_mass gave it one),
  // keeping its velocity and its reserve, and it is a robot standing where it stood when the
  // kind's humanoid is on and it is dynamic. The world's setters leave it as it is. Throws
  // std::out_of_range for an unknown pid, and what set_humanoid throws for a robot; the avatar is
  // then as it was.
  void set_kind(const std::string &pid, const avatar_kind &k);
  // Back to the world's kind, the same way.
  void clear_kind(const std::string &pid);
  // Whether an avatar has a kind of its own, and its kind (its own, or the world's). Both throw
  // std::out_of_range for an unknown pid.
  bool has_own_kind(const std::string &pid) const;
  const avatar_kind &kind_of(const std::string &pid) const;
  // The world's kind (set_body, set_jump_speed, set_gait, set_swim, set_humanoid).
  const avatar_kind &kind() const { return _kind; }
  // The energy policy every avatar spends under but one whose kind has its own
  // (avatar_kind::energy). An avatar added later starts with a full reserve; one already here
  // keeps a full reserve full, and any other is cut to the new reserve_max (as a new kind's is).
  void set_energy_policy(const avatar_energy_policy &p);
  const avatar_energy_policy &energy_policy() const { return _energy; }
  // The policy avatar PID spends under: its kind's, or the world's. Throws std::out_of_range for an
  // unknown pid.
  const avatar_energy_policy &energy_policy(const std::string &pid) const;
  // An avatar's energy. Throws std::out_of_range for an unknown pid.
  avatar_energy energy(const std::string &pid) const;
  // Set a dynamic avatar's reserve (J, clamped to [0, reserve_max]): a client correcting its
  // prediction to the server's, a replay restoring where it began.
  void set_reserve(const std::string &pid, double joules);

  // The room's shared reserve (avatar_shared_policy). A world has none until this is called, and
  // each battery refills from nowhere at its state's rate. Making it, or turning it on, fills it to
  // `start`; a later policy keeps its level, cut to a smaller capacity (a correction either way).
  void set_shared_policy(const avatar_shared_policy &p);
  const avatar_shared_policy &shared_policy() const { return _shared_policy; }
  const avatar_shared_reserve &shared_reserve() const { return _shared; }
  // Each battery's refill for the drives to come, from the shared reserve: call it once a tick,
  // before them (with no shared reserve each drive refills its own battery). The shared reserve
  // regenerates, takes back what an undriven avatar left of its last grant, and grants each budget
  // its state's refill (all of it while it holds enough, else each the same share).
  void refill();
  // A client predicting its own avatar follows the server's shared reserve instead of running one:
  // its refills get the server's share of what they ask, and its level is the server's
  // (set_shared_reserve), never spent here.
  void set_shared_follower(bool on) { _shared_follower = on; }
  bool shared_follower() const { return _shared_follower; }
  // The server's level and share, for a follower: the level's change booked as a correction.
  void set_shared_reserve(double level, double share);
  // Teleport an avatar (feet pose + velocities): a reconcile snap, a respawn. A robot stands
  // there afresh (from its keyframe).
  void place(const std::string &pid, const cvc::physics::body_state &feet);
  // humanoid@1: an avatar's robot as it is now (its walker's whole state and the drives it has
  // had), and back to that (restore_humanoid), then carried rigidly to stand at FEET's (x, y)
  // facing FEET's yaw (g1_walker::move_to), its proxy with it. A predicting client's reconcile:
  // the server's root, and the gait it predicted for that tick, where place() would stand the
  // robot afresh. False (nothing changes) for an avatar without a robot, or a state from another
  // robot. Throw std::out_of_range for an unknown pid.
  struct humanoid_state;
  std::shared_ptr<const humanoid_state> save_humanoid(const std::string &pid) const;
  // humanoid@1: what a robot's last drive did through its contact slots, one entry per body it
  // touched: a world body's id (and 0 for robot; a static one's for its surfaces, `fixed`), or
  // another robot's pid and its MuJoCo body; the impulse its contacts gave it (N s, world), where
  // (their impulse-weighted mean point, world), their largest total force in one MuJoCo step (N),
  // and their contact steps. Empty for an avatar without a robot. Throws std::out_of_range for an
  // unknown pid.
  struct robot_touch {
    std::uint32_t body = 0;
    bool fixed = false; // a static body's surfaces (the nearest's id in `body`)
    std::string robot;
    int link = -1;
    cvc::physics::vec3 impulse;
    cvc::physics::vec3 point;
    double peak_force = 0.0;
    int contacts = 0;
  };
  std::vector<robot_touch> robot_touches(const std::string &pid) const;
  bool restore_humanoid(const std::string &pid, const humanoid_state &s,
                        const cvc::physics::body_state &feet);
  // A kinematic avatar: arrive at this feet pose by the end of the next step.
  void move_kinematic(const std::string &pid, const cvc::physics::pose &feet);
  // CLIENT: a followed peer's robot's joints, its joint block as the relay sent it. A robot of its
  // model here meets the peer by its links, as the relay meets another robot's: each with its own
  // geoms, its apparent mass and inertia, posed as the block says on the peer's feet where they
  // are now (a stand-in robot of the model, posed and never stepped), and not pushed (the relay
  // does that). The links move with the feet and as the blocks of the last two world ticks with
  // one say the joints and the pelvis move (its offset, its spin): one block alone, or two more
  // than 30 ticks apart, gives the feet's motion alone. Without a block, or with one of another
  // skeleton or for a peer of another model, it meets the peer's box. Ignored for a dynamic avatar.
  // Throws std::out_of_range for an unknown pid.
  void set_peer_joints(const std::string &pid, const humanoid_pose &pose);
  // A dynamic avatar's mass (kg, > 0) from the next step on, and the water it displaces with it
  // (avatar_displacement); it survives set_statics. A kinematic avatar has no mass (a no-op).
  void set_mass(const std::string &pid, double kg);

  // OBSTACLES (ARIADNE_WORLDS.md section 18.5, OW5): a box the host holds where it shows something
  // this world does not simulate -- a client's view of the room's vehicles. Each is a kinematic
  // body, HALF_EXTENTS about its centre: it moves only as the host moves it, and pushes what it
  // meets as it goes. The first hold of KEY (or one with other extents) creates it at CENTRE; a
  // later one moves it there by the end of the next step. Kept through set_statics (re-created
  // after the avatars), set_body and move_to; release() takes them out with the avatars.
  void hold_obstacle(std::uint64_t key, const cvc::physics::vec3 &half_extents,
                     const cvc::physics::pose &centre);
  void remove_obstacle(std::uint64_t key);
  bool has_obstacle(std::uint64_t key) const;
  // Its centre now. Throws std::out_of_range for an unknown key.
  cvc::physics::body_state obstacle_state(std::uint64_t key) const;

  // The statics' bodies that are ground (avatar_static::ground), as set_statics made them.
  const std::vector<cvc::physics::body_id> &ground_bodies() const { return _ground; }

  // One step of the world. Not in a shared world (its owner steps it): std::logic_error.
  void step();

  // An avatar's state, at its feet. Throws std::out_of_range for an unknown pid.
  cvc::physics::body_state state(const std::string &pid) const;

  // The world's body (an avatar of its own kind has its kind's).
  const avatar_body &body() const { return _kind.body; }

private:
  struct avatar {
    std::uint32_t id = 0; // cvc::physics::body_id value
    bool dynamic = true;
    double mass = 0.0;     // kg; avatar_body::mass until set_mass
    bool own_mass = false; // set_mass gave it one: a new body keeps it
    avatar_energy energy;
    avatar_motion motion = avatar_motion::walking; // its last drive's
    // Its refill for the next drive from the shared reserve (refill()), J.
    double grant = 0.0;
    // humanoid@1: its robot, and the drives it has had since it stood (its MuJoCo steps are the
    // ones that time reaches). Shared only so that an avatar stays copyable; never aliased.
    std::shared_ptr<cvc::physics::g1_walker> g1;
    std::int64_t drives = 0;
    // A robot's last command across the ground (m/s, as the walker kept it): its refill state's
    // speed (refill_state).
    double commanded = 0.0;
    // Its Jolt proxy (two-way contact): the velocity the last drive gave it, the bodies touching
    // it, and whether the last step touched it at all.
    cvc::physics::vec3 proxy_velocity;
    std::vector<std::uint32_t> touching;
    bool touched = false;
    // Its contact slots: the world tick of its last drive (another robot that drives after it in
    // the same tick leaves it out of its slots: the pair is resolved once), what other robots'
    // drives did to its MuJoCo bodies since its last (by body: impulse, and its moment about the
    // world's origin), and what its last drive did (robot_touches).
    std::uint64_t drive_tick = ~std::uint64_t{0};
    std::map<int, std::pair<cvc::physics::vec3, cvc::physics::vec3>> queued;
    std::vector<robot_touch> touches;
    // What it overlapped when it was stood somewhere afresh (a stand-up after a fall, a place, a
    // new robot): world bodies and other robots it leaves out of its slots until they part, as
    // MuJoCo cannot push apart bodies set into each other; after a failed drive, the static ones
    // too.
    std::set<std::uint32_t> ghosts;
    std::set<std::string> ghost_robots;
    std::vector<std::pair<cvc::physics::vec3, cvc::physics::vec3>> ghost_boxes;
    // Its own kind (set_kind), null for the world's.
    std::shared_ptr<const avatar_kind> own;
    // A followed peer's robot's joints (set_peer_joints), null for none, and the world tick it
    // came at; the block before it, from an earlier tick; and the rates between the two: the
    // joints' (rad/s, empty for none), the pelvis offset's (m/s) and the pelvis's spin (rad/s).
    std::shared_ptr<const humanoid_pose> peer_joints, peer_before;
    std::uint64_t peer_tick = 0, peer_before_tick = 0;
    std::vector<double> peer_rates;
    cvc::physics::vec3 peer_pelvis_rate, peer_spin;
  };
  const avatar_kind &kind_of(const avatar &a) const { return a.own ? *a.own : _kind; }
  const avatar_energy_policy &energy_of(const avatar &a) const {
    const avatar_kind &k = kind_of(a);
    return k.energy ? *k.energy : _energy;
  }
  // A's reserve under policy P after BEFORE: a full one stays full, any other is cut to P's
  // reserve_max (all of it with the budget off), the difference booked as a correction.
  static void retune(avatar &a, const avatar_energy_policy &before, const avatar_energy_policy &p);
  // Give avatar PID kind OWN (null: the world's), its robot made first (set_kind).
  void rekind(const std::string &pid, std::shared_ptr<const avatar_kind> own);
  std::uint32_t create_avatar(const avatar_body &body, const cvc::physics::body_state &feet,
                              bool dynamic, double mass);
  // A's body: its box, or a robot's proxy, a dynamic box of its model's mass that stands
  // kProxyClearance over its feet (clear of the ground) and is set where the robot is each drive.
  std::uint32_t create_body(avatar &a, const cvc::physics::body_state &feet);
  // Set robot A's proxy where the robot will be at the end of the coming step.
  void set_proxy(avatar &a);
  // What the last step did to robot A's proxy while something touched it, as an impulse (N s) on
  // the robot: zero when nothing did.
  cvc::physics::vec3 proxy_push(avatar &a);
  // The last step's contacts into each robot's touching and touched, once per world tick.
  void read_touches();
  std::uint64_t _touches_tick = ~std::uint64_t{0};
  // The robot H makes for an avatar standing at FEET (on H's terrain, or on a floor at the feet's
  // height); and its feet (on its ground, facing its heading) for where it is now.
  std::shared_ptr<cvc::physics::g1_walker> make_walker(const avatar_humanoid &h,
                                                       const cvc::physics::body_state &feet) const;
  cvc::physics::body_state walker_feet(const cvc::physics::g1_walker &g) const;
  // Robot A's drive, its books from BEFORE to AFTER and MOVED metres, into its energy
  // (avatar_humanoid's comment).
  void book_robot(avatar &a, const cvc::physics::g1_energy &before,
                  const cvc::physics::g1_energy &after, double moved) const;
  // humanoid@1's drive: the push from the last step, the command, the steps the time has reached,
  // the proxy after the robot.
  void drive_humanoid(avatar &a, const avatar_intent &in);
  // What robot A meets in its contact slots over the coming STEPS MuJoCo steps (the world's
  // bodies and static surfaces near it, other robots' links), set into them through C; and after
  // the steps, what it did to each, given back.
  void fill_slots(avatar &a, int steps, cvc::physics::mujoco_world_contact &c);
  void give_back(avatar &a, cvc::physics::mujoco_world_contact &c);
  // The other robots' links fill_slots offered (a candidate's tag is its index); a followed peer's
  // (set_peer_joints) has no robot here to push.
  struct link_use {
    avatar *robot = nullptr;
    std::string pid;
    int link = -1;
  };
  std::vector<link_use> _links;
  // The stand-in a client poses a followed peer's robot on (set_peer_joints), of model
  // _puppet_model; never stepped.
  std::shared_ptr<cvc::physics::g1_walker> _puppet;
  std::string _puppet_model;
  // Robot A stood somewhere afresh: what overlaps it now becomes its ghosts (with STATICS, the
  // static bodies too).
  void ghost_overlaps(avatar &a, bool statics = false);
  // Robot A's ground friction from its kind's terrain_surfaces and the world's materials now.
  void ground_friction(avatar &a);
  // The world's materials by name, kept while their count stays (materials are never removed).
  std::map<std::string, std::uint32_t> _material_names;
  std::size_t _material_count = 0;
  void add_avatar_material();
  // Remove every avatar's body and create it again (statics untouched, so the order stays
  // statics-then-avatars), each from its feet state.
  void recreate_avatars(const std::map<std::string, cvc::physics::body_state> &feet);
  // On foot (A's walk_speed and run_speed): avatar_foot_price.
  avatar_carry_price foot_price(const avatar &a) const;
  // The walker controller: ease the horizontal velocity of S toward (TX, TY) within FORCE (N) and
  // what A can pay for, carrying the body at PRICE, and charge A for it.
  void drive_walker(avatar &a, cvc::physics::body_state &s, double tx, double ty, double force,
                    const avatar_carry_price &price) const;
  // walker@2 (set_swim): the motion the water gives it, then that motion's drive.
  void drive_walker2(avatar &a, cvc::physics::body_state &s, const avatar_intent &in) const;
  // A swimmer's push up or down toward VZ (m/s) within swim_force, paying its work; false when A
  // cannot pay.
  void swim_vertical(avatar &a, cvc::physics::body_state &s, double vz) const;
  // A stroke up onto an edge in front of S within climb_height of SURFACE (the water's height):
  // placed on it, paying m g for the height. False when there is none, or A cannot pay.
  bool climb_out(avatar &a, cvc::physics::body_state &s, const avatar_intent &in,
                 double surface) const;
  // Pay JOULES of work from A's reserve as a jump does: false (nothing paid) when it cannot.
  bool pay_work(avatar &a, double joules) const;
  // Whether something is under the feet of S, A's centre's state (within 8 cm), as a jump needs.
  bool standing(const avatar &a, const cvc::physics::body_state &s) const;
  // The walker's jump: S (its centre's state) leaves the ground if the intent asks, it stands on
  // something and A can pay.
  void jump(avatar &a, cvc::physics::body_state &s, const avatar_intent &in) const;
  avatar_kind _kind; // the world's
  avatar_energy_policy _energy;
  // The room's shared reserve (refill()), none until set_shared_policy; a client's follows the
  // server's.
  static avatar_shared_policy no_shared() {
    avatar_shared_policy p;
    p.enabled = false;
    return p;
  }
  avatar_shared_policy _shared_policy = no_shared();
  avatar_shared_reserve _shared;
  bool _shared_made = false;
  bool _shared_follower = false;
  // What avatar A is doing, for its refill (avatar_refill_state), and the refill (J) its battery
  // asks for the coming drive: none without a budget, for a robot's stand-in, or for a robot
  // whose draw is only shown.
  avatar_refill_state refill_state(const avatar &a) const;
  double refill_ask(avatar &a) const;
  // A's grant settled after its drive: what its battery kept is given, the rest (what it could not
  // hold, or a grant its drive did not book) goes back.
  void settle(avatar &a, double refilled_before, double overflow_before);
  cvc::physics::vec3 _gravity{0.0, 0.0, -9.80665};
  double _dt;
  std::unique_ptr<cvc::physics::world> _own; // the world, when this owns it
  cvc::physics::world *_world = nullptr;     // the world the avatars are in (_own's or shared)
  std::uint32_t _avatar_material = 0;
  bool _has_material = false; // _avatar_material is in _world (a shared one's: at its first avatar)
  std::vector<std::uint32_t> _statics;
  std::vector<cvc::physics::body_id> _ground; // the statics that are ground (OW5p)
  // The statics' materials added to the world, each once (set_statics): the material and its id.
  std::vector<std::pair<cvc::physics::material, cvc::physics::material_id>> _static_materials;
  std::vector<cvc::physics::field_id> _static_fields; // a static geometry's volumes
  std::map<std::string, avatar> _avatars;
  struct obstacle {
    std::uint32_t id = 0; // cvc::physics::body_id value
    cvc::physics::vec3 half_extents;
  };
  std::map<std::uint64_t, obstacle> _obstacles;
  std::uint32_t create_obstacle(const cvc::physics::vec3 &half_extents,
                                const cvc::physics::body_state &centre);
  std::uint32_t _wind_field = 0xffffffffu;           // the wind's flow field (none)
  std::vector<cvc::physics::field_id> _water_fields; // set_water's fluid fields
};

// A kinematic avatar's drift in a wind (O14): what a body the host places, not the solver, does in
// it. It holds its ground while the wind's drag on it (1/2 rho C_d A |w|^2, rho 1.225, C_d 1, A its
// width times its height, as the dynamic avatar's) is under what its controller can push with
// (force_max), as a dynamic walker does; past that it slides downwind at the speed where the drag
// at the relative wind equals force_max. 0 below about 40 m/s for the default 70 kg person and
// 840 N. `feet` is where it stands, t the wind's time.
cvc::physics::vec3 avatar_wind_drift(const cvc::physics::flow_velocity &wind,
                                     const avatar_body &body, double force_max,
                                     const cvc::physics::vec3 &feet, double t);

} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_AVATAR_PHYSICS_H__
