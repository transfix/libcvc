/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::g1_walker: the Unitree G1 humanoid walking on velocity commands in MuJoCo, on the
// libcvc terrain (docs/MUJOCO.md, "Walking"). A mujoco_robot of the Menagerie's G1 with the servos
// its policy was trained with, driven by a g1_walk_controller (walk_policy.h) every 20 ms.
//
//   cvc::physics::g1_walker_options o;
//   o.model = menagerie + "/unitree_g1/scene.xml";
//   o.terrain = field;                    // in place of the scene's floor, as for mujoco_robot
//   cvc::physics::g1_walker g1(o);        // standing at rest at (o.x, o.y), facing o.yaw
//   g1.set_command(0.6, 0.0, 0.2);        // forward m/s, left m/s, yaw rate rad/s (heading frame)
//   for (...) g1.step();                  // 20 ms: the policy, then 10 MuJoCo steps of 2 ms
//   g1.joint_angles();                    // the 29 joints, for drawing
//
// The waist and the arms are held at the stand pose; the policy walks on flat ground and does not
// get up after a fall (fallen() says when it has). What it tracks and survives on flat ground is in
// docs/MUJOCO.md.
//
// Build: needs CVC_WITH_MUJOCO (available()); otherwise the constructor throws
// cvc::unsupported_exception. Determinism: as mujoco_robot's, the same bits in one build.

#ifndef __CVC_PHYSICS_G1_WALKER_H__
#define __CVC_PHYSICS_G1_WALKER_H__

#include <array>
#include <cstdint>
#include <cvc/physics/getup_policy.h>
#include <cvc/physics/mujoco_robot.h>
#include <cvc/physics/walk_policy.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cvc {
class height_field;
namespace physics {

// What the G1's motors draw from its battery (docs/MUJOCO.md, "Energy"), booked each MuJoCo step:
// each joint's positive mechanical power, the force the step applied times the joint's mean speed
// over the step (as mujoco_books prices work; no regeneration, so a joint braking draws nothing
// and gives nothing back); its windings' copper loss b tau^2 (I^2 R, with tau = Kt I, so
// b = R / Kt^2, paid whether the joint moves or holds); and the idle draw of everything else
// (computers, sensors, the drives' own electronics).
struct g1_power_model {
  double idle = 0.0;  // W
  g1_joints copper{}; // W / (N m)^2: each joint's b, in g1 order
  bool operator==(const g1_power_model &) const = default;
};
// The G1's, from what is published (docs/MUJOCO.md, "Energy", has the sources):
// - the arms' copper b from Deniz et al. 2026 (arXiv 2606.15915), who identified a G1 arm's
//   electrical power per joint; where they found none (wrist roll and yaw), the mean of the 25 N m
//   motors and the wrist pitch's;
// - the legs' and the waist's, which nobody has published, a fit: the copper loss at a motor's peak
//   torque (the Menagerie's force range) the same as the arm's 25 N m motors' at theirs,
//   b = 0.362 (25 / tau_max)^2;
// - the idle draw fitted so that the robot standing (the stand mode) draws the 135 W they measured
//   at the battery of a G1 standing under Unitree's locomotion controller.
g1_power_model g1_power_unitree();

// The G1's battery, which the Menagerie's model leaves out: its bodies weigh 33.341142 kg, and
// Unitree gives the G1 as 35 kg with its battery. So the 1.658858 kg between them rides in the
// torso (torso_link), where the battery slots in at the back: a 6 x 16 x 12 cm pack in the back
// half of the torso's shell, at about its centre of mass's height.
mujoco_payload g1_battery();

// A walker's energy books since it was built (or last reset): J drawn, by line, and the seconds of
// MuJoCo steps they cover.
struct g1_energy {
  double motors = 0.0; // the joints' positive mechanical work
  double copper = 0.0; // the windings' loss
  double idle = 0.0;   // the idle draw
  double time = 0.0;   // s
  double total() const { return motors + copper + idle; }
};

struct g1_walker_options {
  // The MJCF: the Menagerie's unitree_g1/scene.xml, or any scene with its G1 (joints and actuators
  // named as there, the pelvis on a free joint).
  std::string model;
  // The ground, as mujoco_robot_options::terrain (null keeps the model's floor), and the floor geom
  // it replaces.
  std::shared_ptr<const cvc::height_field> terrain;
  std::string floor = "floor";
  // Without a terrain, the floor's height (m): mujoco_robot_options::floor_height.
  double floor_height = 0.0;
  // Where it starts: standing at rest at (x, y) on the ground, facing yaw (rad, from +x).
  double x = 0.0, y = 0.0, yaw = 0.0;
  // MuJoCo's energies (mujoco_robot's books), off by default: a walker rarely needs them.
  bool energy = false;
  // mujoco_robot_options::contact_slots: bodies from outside MuJoCo it can meet (robot().set_slot).
  int contact_slots = 0;
  walk_limits limits;
  walk_correction correction;
  // Its walking network's weights (g1_network): unitree_rl_gym's by default; g1_network_rough() for
  // rough and sloped ground. Null is the default. Held by pointer: it must outlive the walker (the
  // compiled-in networks last as long as the program).
  const g1_network *network = nullptr;
  // Getting up after a fall (g1_getup_policy): the network it gets up with (g1_network_getup()),
  // or null (the default) for none: a fallen robot then lies until reset() stands it again. With
  // one, a robot that has fallen (fallen()) runs it from the next control period, every joint on
  // the walking policy's servos, until it has stood for getup_settle seconds (the pelvis 0.70 m
  // over the ground under it, the torso within 26 degrees of upright, the pelvis under 0.3 m/s);
  // then the walking controller takes it again, standing (as after its reset), with the command
  // it was given.
  const g1_network *getup = nullptr;
  double getup_settle = 0.5;
  // The stand mode (walk_stand): on by default, so a zero command stands still rather than
  // marching in place. A foot is down when its ankle-roll link is within 8 mm of the height over
  // the ground it had standing at the start (the joint angles' forward kinematics, g1_body_poses,
  // so a restored snapshot reads the same).
  walk_stand stand;
  // What its motors draw (g1_energy, energy()): the G1's by default.
  g1_power_model power = g1_power_unitree();
  // Its battery (g1_battery() by default, so it weighs what a G1 weighs): a mass the model leaves
  // out (mujoco_payload). A mass of 0 leaves the model as the Menagerie has it.
  mujoco_payload battery = g1_battery();
};

class g1_walker {
public:
  // Whether this build can walk a G1 (MuJoCo and the policy's weights).
  static bool available();

  // Builds the robot (mujoco_robot's errors), with the policy's servos on every joint, its 2 ms
  // step, and the stand pose, resting on the ground. Throws cvc::physics_error when the model has
  // no G1 joint or actuator of that name, or no free joint at its pelvis.
  explicit g1_walker(const g1_walker_options &options);

  // Stand at rest at (x, y) facing yaw, the controller restarted (a respawn).
  void reset(double x, double y, double yaw);
  // The robot carried, mid-stride, to stand at (x, y) facing YAW: moved rigidly (mujoco_robot::
  // move_base), its pelvis at the same height over the ground there as here, its joints, speeds
  // and the controller's state kept, so it walks on as it was walking. reset() stands it afresh.
  void move_to(double x, double y, double yaw);
  // The command to track (vx, vy, wz in the heading frame), clipped to the policy's range; returns
  // what was kept. It is reached by a ramp (walk_limits).
  vec3 set_command(double vx, double vy, double wz);
  // One control period (20 ms): the controller's targets, then 10 MuJoCo steps.
  void step();
  void step(int periods);
  // N MuJoCo steps of 2 ms, the controller run at the start of each control period they enter: a
  // host on another clock (a holon's 1/120 s) takes the steps its time has reached, so the policy
  // keeps its 2 ms and 20 ms. step() is advance() to the end of the current period.
  void advance(int steps);
  // MuJoCo steps since the start (or the last reset).
  std::int64_t steps() const { return _steps; }

  // What the controller reads: the pelvis and the 29 joints now, and whether each foot is down.
  walk_observation observe() const;
  // Standing still (the stand mode, walk_stand): the policy stopped, the legs held at the stance
  // it stopped in (the stand pose, from a reset).
  bool standing() const { return _ctl.standing(); }
  // The pelvis's heading (rad) and velocity in its heading frame (forward, left m/s; yaw rate).
  double heading() const;
  vec3 velocity() const;
  // The pelvis below 0.5 m over the ground under it, or the torso tilted past 60 degrees.
  bool fallen() const;
  // Getting up (g1_walker_options::getup): whether it can, whether it is now, and for how long it
  // has been (s, from the control period it started in; 0 when it is not).
  bool can_get_up() const { return _getup.has_value(); }
  bool getting_up() const { return _rising; }
  double getting_up_for() const { return _rise_time; }
  // The ground's height under (x, y): the terrain's (NaN off it), else the floor's.
  double ground_at(double x, double y) const;
  // The 29 joint angles (rad, g1 order), and the pelvis's pose: what a client needs to draw it.
  g1_joints joint_angles() const;
  // The robot stood with its pelvis at PELVIS turned ROTATION and its joints at Q, moving at the
  // pelvis's VELOCITY and SPIN (world) and the joints' RATES (rad/s, g1 order; null: at rest), no
  // step taken (mujoco_robot::set_state): for its kinematics alone, such as a client's stand-in
  // for another's robot, posed from its joint blocks.
  void pose(const vec3 &pelvis, const quat &rotation, const g1_joints &q, const vec3 &velocity,
            const vec3 &spin = {}, const g1_joints *rates = nullptr);
  vec3 pelvis_position() const;
  quat pelvis_rotation() const;
  // Seconds since the start (MuJoCo's clock).
  double time() const;
  // What its motors have drawn since the start (or the last reset), by line (g1_power_model), and
  // the draw over the last MuJoCo step (W; 0 before the first).
  const g1_energy &energy() const { return _energy; }
  double power() const { return _power; }
  const g1_power_model &power_model() const { return _power_model; }

  const g1_walk_controller &controller() const { return _ctl; }
  mujoco_robot &robot() { return _robot; }
  const mujoco_robot &robot() const { return _robot; }

  // The whole state: the robot's and the controller's, and the energy books. Restoring replays the
  // run to the bit.
  struct snapshot {
    mujoco_snapshot robot;
    g1_walk_controller controller;
    std::int64_t steps = 0;
    g1_energy energy;
    double power = 0.0;
    std::optional<g1_getup_policy> getup;
    bool rising = false;
    double rise_time = 0.0, risen = 0.0;
  };
  snapshot save() const;
  void restore(const snapshot &s);
  // A 64-bit digest of that state: MuJoCo's integration state (time, qpos, qvel, controls, applied
  // forces, the solver's warm start), the servos' modes and gains, and the controller's, and with
  // a get-up network its state; not the energy books, which tally the past (as mujoco_robot's are
  // not in it). Equal states give equal
  // digests; a world's snapshot can hash a walker through it.
  std::uint64_t digest() const;

private:
  mujoco_robot _robot;
  g1_walk_controller _ctl;
  std::shared_ptr<const cvc::height_field> _terrain;
  double _floor_height = 0.0;
  std::array<int, g1_joint_count> _act{}; // the robot's actuator for each G1 joint
  std::array<int, g1_joint_count> _qpos{}, _qvel{};
  int _pelvis = -1, _torso = -1;
  std::int64_t _steps = 0; // MuJoCo steps since the start: the control periods' phase
  // Each foot's ankle-roll link's height over the ground, standing at the start (m).
  std::array<double, 2> _foot_rest{};
  g1_power_model _power_model;
  g1_energy _energy;
  double _power = 0.0;
  // Getting up: the policy (with a network), whether it is getting up, for how long, and for how
  // long it has stood since.
  std::optional<g1_getup_policy> _getup;
  double _getup_settle = 0.5;
  bool _rising = false;
  double _rise_time = 0.0, _risen = 0.0;
  void stand_gains(); // the legs' gains for the stand mode's blend now
  // This control period's targets while getting up; it ends getting up when the robot has stood
  // long enough, and returns the walking controller's then.
  g1_joints rise();
  // The MuJoCo step just taken, from the speeds V0 at its start, into the energy books; V0 becomes
  // the speeds at its end.
  void book_step(std::vector<double> &v0);
};

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_G1_WALKER_H__
