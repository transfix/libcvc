/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::legged_robot: a legged robot in MuJoCo on the libcvc terrain, driven by a legged
// controller (legged_policy.h) on velocity commands, or by its joints directly; the C-PHAST lab's
// plant (docs/MUJOCO.md, "The Go2 lab").
//
//   cvc::physics::legged_robot_options o;
//   o.model = menagerie + "/unitree_go2/scene.xml";
//   o.terrain = field;                        // or the scene's floor
//   cvc::physics::legged_robot go2(o);        // the Go2's stand-in controller, standing
//   go2.set_command(0.4, 0.0, 0.3);           // forward m/s, left m/s, yaw rate rad/s
//   go2.step(50);                             // 50 control periods (1 s)
//   go2.push(go2.base(), {0, 150, 0}, {}, 0.1); // 150 N on the base for 100 ms
//   go2.feet();                               // each foot: down, its ground force
//   go2.energy().total();                     // J drawn from the battery
//
// Inputs:
// - set_command: the controller's velocity command (the default way to drive it).
// - set_joint_targets / set_joint_torques: the joints directly, in the controller's joint
//   order, past the controller until use_controller(). Targets go to MuJoCo's position servos
//   (the controller's gains, or set_joint_gains'); torques go to the motors as they are, clamped
//   to their ranges.
// - push / push_at: external wrenches on any body, for a duration (or until cleared).
// Outputs: the base (pose, velocities, height over the ground, tilt), the joints (angles, speeds,
// torques), the feet (down, their ground reaction force), contacts of other parts with the
// ground (a fall), and the energy the motors drew (legged_power_model) with the cost of transport.
//
// The controller is the Go2's stand-in (go2_gait_controller) unless options.controller names
// another, such as a trained policy (legged_policy_controller). The robot is built with its
// servos: its gains, its stand pose, the joint parameters it was trained with.
//
// Build: needs CVC_WITH_MUJOCO (available()); without it the constructor throws
// cvc::unsupported_exception. Determinism: as mujoco_robot's, the same bits in one build.

#ifndef __CVC_PHYSICS_LEGGED_ROBOT_H__
#define __CVC_PHYSICS_LEGGED_ROBOT_H__

#include <array>
#include <cstdint>
#include <cvc/physics/legged_policy.h>
#include <cvc/physics/mujoco_robot.h>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class height_field;
namespace physics {

// What the motors draw from the battery, booked each MuJoCo step as g1_power_model does
// (g1_walker.h): each joint's positive mechanical power (no regeneration), its windings' copper
// loss b tau^2 (W / (N m)^2), and the idle draw of everything else.
struct legged_power_model {
  double idle = 0.0;          // W
  std::vector<double> copper; // per joint, the controller's order; empty: none
};
// The Go2's (docs/MUJOCO.md, "Energy: what the Go2 draws"): copper b from the measured phase
// resistance and torque constant of a Go2 joint motor (0.117 W / (N m)^2 at the hips and
// thighs, 0.032 at the knees behind their extra 1.92 reduction), and an idle draw fitted to
// Unitree's 1 to 2 hours on the Go2's 236.8 Wh battery.
legged_power_model go2_power_model();

// The energy books since the robot was built (or last reset): J drawn, by line.
struct legged_energy {
  double motors = 0.0; // the joints' positive mechanical work
  double copper = 0.0; // the windings' loss
  double idle = 0.0;   // the idle draw
  double time = 0.0;   // s of MuJoCo steps they cover
  double total() const { return motors + copper + idle; }
};

// One foot after the last MuJoCo step.
struct legged_foot {
  bool down = false; // held up: touching the ground (any geom of the world body), or a body in one
                     // of its contact slots (a crate or a step it stands on), with a force up
  vec3 force;        // their force on it, world axes (N): + z holds it up
  vec3 position;     // its centre, world (m)
};

struct legged_robot_options {
  std::string model; // the MJCF, e.g. <menagerie>/unitree_go2/scene.xml
  // The controller (cloned). Null: go2_gait_controller with its defaults.
  std::shared_ptr<const legged_controller> controller;
  // The ground: mujoco_robot_options::terrain (null keeps the model's floor, at floor_height).
  std::shared_ptr<const cvc::height_field> terrain;
  std::string floor = "floor";
  double floor_height = 0.0;
  // Where it starts: standing at the controller's stand pose at (x, y) facing yaw.
  double x = 0.0, y = 0.0, yaw = 0.0;
  double timestep = 0.0; // s; 0 keeps the model's (the Go2's 2 ms). The controller's period
                         // must be a whole number of steps.
  bool energy = false;   // MuJoCo's own energies and work books (mujoco_robot::books())
  legged_power_model power = go2_power_model();
  std::string base = "base";                                // the floating base's body
  std::vector<std::string> feet = {"FL", "FR", "RL", "RR"}; // the foot geoms
  // Contact slots (mujoco_robot_options::contact_slots): bodies from outside its MuJoCo model it
  // can meet at once, a Jolt world's (mujoco_world_contact) or another robot's links. 0: none,
  // the robot meets only its ground.
  int contact_slots = 0;
};

class legged_robot {
public:
  // Whether this build can run one (MuJoCo).
  static bool available();

  // Builds the robot (mujoco_robot's errors) with the controller's servos and stand pose, resting
  // on the ground. Throws cvc::physics_error when the model has no joint or actuator the
  // controller names, no free joint on the base, or no foot geom named; or when the controller's
  // period is not a whole number of steps, or the power model's copper is not one per joint.
  explicit legged_robot(const legged_robot_options &options);

  // --- the robot ----------------------------------------------------------------------------
  int base() const { return _base; } // the base's body id (for push)
  double mass() const;
  int joints() const { return static_cast<int>(_act.size()); }
  const std::vector<std::string> &joint_names() const { return _ctl->joints(); }
  legged_controller &controller() { return *_ctl; }
  const legged_controller &controller() const { return *_ctl; }
  mujoco_robot &robot() { return _robot; }
  const mujoco_robot &robot() const { return _robot; }

  // --- commands -----------------------------------------------------------------------------
  // Stand afresh at (x, y) facing yaw: the robot as built there, the controller reset, the books
  // begun again, the pushes cleared.
  void reset(double x, double y, double yaw);
  // The controller's velocity command (heading frame), clipped to what it tracks; also hands the
  // joints back to the controller.
  vec3 set_command(double vx, double vy, double wz);
  // The joints directly (the controller's order), until use_controller(): servo targets (rad),
  // or motor torques (N m). Throws cvc::physics_error for the wrong count.
  void set_joint_targets(const std::vector<double> &q);
  void set_joint_torques(const std::vector<double> &tau);
  // The servos' gains for set_joint_targets (per joint, or one for all).
  void set_joint_gains(const std::vector<double> &kp, const std::vector<double> &kd);
  // The controller drives the joints again (its gains back, its memory kept).
  void use_controller();
  enum class drive : std::uint8_t { controller, targets, torques };
  drive driving() const { return _drive; }

  // --- pushes -------------------------------------------------------------------------------
  // A force and torque on body b (world axes, at its centre of mass) from the next step, for
  // `duration` seconds (rounded to whole steps, at least one), or until clear_pushes() when
  // duration <= 0. Pushes add up. A force at a world point instead: its force and its moment
  // about b's centre of mass.
  void push(int body, const vec3 &force, const vec3 &torque = {}, double duration = 0.0);
  void push_at(int body, const vec3 &force, const vec3 &point, double duration = 0.0);
  void clear_pushes();
  // The pushes acting now: the sum of their forces (N, world axes).
  vec3 push_force() const;

  // --- stepping -----------------------------------------------------------------------------
  // One control period: the controller's commands (unless the joints are driven directly), then
  // the MuJoCo steps of its period. Throws cvc::physics_error when MuJoCo found the state
  // unusable (mujoco_robot::step).
  void step();
  void step(int periods);
  // N MuJoCo steps, the controller run at the start of each period they enter (a host on another
  // clock takes the steps its time has reached).
  void advance(int steps);
  std::int64_t steps() const { return _steps; }
  double time() const; // s since the start (MuJoCo's clock)
  double control_period() const { return _ctl->control_period(); }

  // --- the state ----------------------------------------------------------------------------
  // What the controller reads now.
  legged_observation observe() const;
  vec3 base_position() const;
  quat base_rotation() const;
  vec3 base_velocity() const; // world axes
  vec3 base_spin() const;     // world axes
  double heading() const;     // rad from +x
  // Forward and left m/s in the heading frame, and the yaw rate (rad/s).
  vec3 heading_velocity() const;
  double base_height() const; // over the ground under it (m)
  double up_z() const;        // the base's up axis's world z
  // The joints, in the controller's order: rad, rad/s, and the torques the last step applied
  // (N m).
  std::vector<double> joint_angles() const;
  std::vector<double> joint_speeds() const;
  std::vector<double> joint_torques() const;
  // What the controller (or set_joint_*) last commanded: targets or torques.
  const std::vector<double> &joint_commands() const { return _u; }
  // The feet after the last step (options.feet's order).
  std::vector<legged_foot> feet() const;
  // Contacts between the ground and a part that is not a foot over the last step (a contact
  // slot's body on the ground is not a part).
  int body_contacts() const;
  // Those of them on the trunk: the base, or a body hung from it directly (the Go2's hips). A
  // thigh or a shin down while it catches itself is a stumble, not a fall.
  int trunk_contacts() const;
  // Down: its base under 0.12 m over the ground, tilted past 60 degrees, or its trunk on the
  // ground.
  bool fallen() const;
  // The ground's height under (x, y): the terrain's (NaN off it), else the floor's.
  double ground_at(double x, double y) const;

  // --- energy -------------------------------------------------------------------------------
  const legged_energy &energy() const { return _energy; }
  double power() const { return _power; } // W over the last step
  const legged_power_model &power_model() const { return _power_model; }
  // How far the base has gone over the ground since the start (m): its horizontal path.
  double distance() const { return _distance; }
  // The cost of transport since the start: energy drawn / (m g distance); infinite before it
  // has moved.
  double cost_of_transport() const;

  // --- snapshots ----------------------------------------------------------------------------
  struct snapshot {
    mujoco_snapshot robot;
    std::shared_ptr<const legged_controller> controller;
    std::int64_t steps = 0;
    legged_energy energy;
    double power = 0.0, distance = 0.0;
    drive driving = drive::controller;
    std::vector<double> u, kp, kd;
    struct timed_push {
      int body = 0;
      vec3 force, torque;
      std::int64_t until = -1; // the step it ends at (-1: held)
      bool at_point = false;   // push_at: the force acts at `local`, in the body's frame
      vec3 local;
    };
    std::vector<timed_push> pushes;
  };
  snapshot save() const;
  void restore(const snapshot &s);
  // A digest of the state (MuJoCo's integration state, the servos, the controller, the pushes);
  // not the energy books.
  std::uint64_t digest() const;

private:
  bool own_body(int b) const; // one of the robot's bodies (not the world's, not a slot's)
  mujoco_robot _robot;
  std::unique_ptr<legged_controller> _ctl;
  std::shared_ptr<const cvc::height_field> _terrain;
  double _floor_height = 0.0;
  int _base = -1;
  int _substeps = 1;
  std::vector<int> _act, _qpos, _qvel; // per controller joint
  std::vector<int> _feet;              // foot geoms
  std::vector<double> _kp, _kd;        // the controller's servo gains (per joint)
  std::vector<double> _u;              // the joints' last commands
  drive _drive = drive::controller;
  std::int64_t _steps = 0;
  std::vector<snapshot::timed_push> _pushes;
  legged_power_model _power_model;
  legged_energy _energy;
  double _power = 0.0, _distance = 0.0;
  void apply_pushes();             // the active pushes into the robot's wrenches
  void set_modes(actuator_mode m); // every controlled actuator
  void book_step(std::vector<double> &v0);
};

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_LEGGED_ROBOT_H__
