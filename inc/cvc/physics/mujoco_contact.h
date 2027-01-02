/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Contact between a MuJoCo robot and a cvc::physics::world, both ways (docs/MUJOCO.md, "Contact
// with the world"): the robot's contact slots (mujoco_robot.h) filled with the world's bodies and
// static surfaces near it, and what the robot did to them given back to the world. A host runs,
// for each world step:
//
//   cvc::physics::mujoco_world_contact c(world, robot);
//   c.fill(n);     // the slots for the robot's next n steps, from the world as it is now
//   robot.step(n); // MuJoCo steps the robot and its slots together
//   c.give_back(); // what the robot did to each body, as world::add_outside_contact
//   world.step();  // the world, over the same time
//
// avatar_world (avatar_physics.h) does this for its G1s, and legged_plant (legged_plant.h) for
// its Go2s, with candidates of their own besides (other robots' links, mujoco_link_candidates);
// any robot can do it alone (a Go2: physics_mujoco_contact_test).
//
// Without MuJoCo a mujoco_robot cannot be made, so neither can this.

#ifndef __CVC_PHYSICS_MUJOCO_CONTACT_H__
#define __CVC_PHYSICS_MUJOCO_CONTACT_H__

#include <cstddef>
#include <cvc/physics/mujoco_robot.h>
#include <cvc/physics/world.h>
#include <functional>
#include <vector>

namespace cvc {
namespace physics {

struct mujoco_contact_options {
  // A body is met when it comes within `skin` of the robot's bounding box once both have moved at
  // their velocities over the steps; the world is asked for the moving bodies within `reach` of
  // the box plus `speed` (a fast car's) times the steps' time.
  double skin = 0.05;  // m
  double reach = 0.3;  // m
  double speed = 20.0; // m/s
  // An impulse on a body set into the robot (a respawn) is held to its mass times this.
  double max_kick = 20.0; // m/s
  // The static bodies too, within `reach` (plus the robot's own way over the steps): a box or a
  // sphere as itself, anything else (a mesh, a hull, a terrain's cells) by its faces, each a slab
  // `slab` thick behind the face (MuJoCo pushes a geom out of a box by its nearest side, so a hand
  // pressed past a thin slab's middle would go through). A face whose back is to the robot's
  // middle is left out. A triangle that is half of a rectangle is met
  // as that rectangle (both halves as one), any other as the rectangle about it on its longest
  // side. All of them kinematic, packed mujoco_slot_geoms to a slot. What lies on the robot's own
  // ground (within ground_tolerance of mujoco_robot::ground_height at every corner) or under it is
  // left out: the robot meets its ground there already.
  bool statics = true;
  double slab = 0.3;              // m
  double ground_tolerance = 0.02; // m
  std::size_t max_faces = 256;    // asked of the world at most
};

// One thing the robot may meet over its next steps (mujoco_world_contact::gather).
struct mujoco_slot_candidate {
  double gap = 0.0;  // m from the robot once both have moved (< 0: into it); the nearest are met
  mujoco_slot slot;  // a face's: one geom, geoms[0], in the slot's frame
  bool face = false; // a static surface: packed with others into one kinematic slot
  body_id body;      // the world's body (invalid: the host's own candidate)
  double mass = 0.0; // kg: give_back holds its impulse to mass * max_kick (0: not held)
  vec3 com;          // world: the angular impulse given back is taken about it
  bool give = true;  // give_back gives the world's body its impulse (false: only reads it)
  int tag = -1;      // the host's own
};

// What the robot did to one slot's body over the steps (mujoco_world_contact::give_back).
struct mujoco_world_touch {
  body_id body;      // the world's body; a face slot's: its nearest face's
  bool face = false; // a static surface's slot
  int tag = -1;      // the candidate's
  vec3 impulse;      // N s on it, world
  vec3 moment;       // N m s, about the world's origin (mujoco_slot_push::moment)
  vec3 point;        // where, world (the contacts' impulse-weighted mean)
  double peak_force = 0.0;
  int contacts = 0;
};

class mujoco_world_contact {
public:
  mujoco_world_contact(world &w, mujoco_robot &r, const mujoco_contact_options &o = {});
  // Without a world: the host's own candidates alone (other robots' links), gather finding none
  // and give_back giving nothing to a world.
  explicit mujoco_world_contact(mujoco_robot &r, const mujoco_contact_options &o = {});

  // The world's body the robot is in it as (its proxy; invalid for none): never a candidate, and
  // the `by` of the touches given back (world::add_outside_contact).
  body_id self;
  // A host's say on each moving body: false leaves it out; it may change the candidate (its mass,
  // whether it is given its push).
  std::function<bool(const outside_body &, mujoco_slot_candidate &)> keep_body;
  // ... and on each static surface (a ghost a host leaves out).
  std::function<bool(const static_face &)> keep_static;

  // The world's moving bodies and static surfaces the robot may meet over its next `steps` steps
  // (mujoco_robot::timestep() each), appended to `out`. None for a robot without slots.
  void gather(int steps, std::vector<mujoco_slot_candidate> &out) const;
  // The nearest of `candidates` into the robot's slots: each one to a slot, the faces
  // mujoco_slot_geoms to a slot, until the slots run out. Returns the slots filled.
  int seat(std::vector<mujoco_slot_candidate> candidates);
  // gather, then seat.
  int fill(int steps);
  // After the robot's steps: each slot the robot touched as a touch, and each world body's
  // impulse given to it (world::add_outside_contact, which moves a dynamic one) unless it is a
  // face, its candidate's `give` is false or it has no body. The slots are then cleared.
  std::vector<mujoco_world_touch> give_back();

private:
  world *_w = nullptr;
  mujoco_robot &_r;
  mujoco_contact_options _o;
  struct seated {
    int slot = -1;
    mujoco_slot_candidate c;
  };
  std::vector<seated> _seated;
};

// Robot OTHER's links that robot R may meet over R's next `steps` steps (within `skin` of R's
// bounding box once both have moved at their velocities), appended to `out` as candidates for
// R's slots: each link with its own geoms when OTHER is of R's model (SAME; the furthest from
// the link's origin first when there are more than a slot holds), else a sphere as far as its
// geoms reach; of its apparent mass and inertia (mujoco_robot::link), weightless (OTHER's joints
// hold it up) and off the ground (OTHER's ground is its own); not given (give false: the host
// pushes OTHER's link with what R did to it, mujoco_world_touch::impulse and moment), and tagged
// tag(body) to find it by. OTHER's contact slots are not links.
void mujoco_link_candidates(const mujoco_robot &r, const mujoco_robot &other, bool same, int steps,
                            double skin, const std::function<int(int body)> &tag,
                            std::vector<mujoco_slot_candidate> &out);

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_MUJOCO_CONTACT_H__
