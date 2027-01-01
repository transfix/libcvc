/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics::mujoco_robot: one articulated robot simulated by MuJoCo, standing on a
// cvc::height_field (docs/MUJOCO.md). MuJoCo owns the robot; the ground is the same height
// field the renderer, nav and the Jolt world read.
//
//   cvc::physics::mujoco_robot_options o;
//   o.model = menagerie + "/unitree_go2/scene.xml";
//   o.terrain = field;                          // in place of the scene's "floor" plane
//   cvc::physics::mujoco_robot go2(o);          // at the "home" keyframe, its servos holding it
//   go2.apply_wrench(go2.body("base"), {0, 60, 0}); // a push, held until changed
//   go2.step(50);
//   go2.clear_wrenches();
//   go2.set_wind(scene_air, clock_t0);          // the scene's wind on every geom (xfrc_applied)
//   cvc::physics::mujoco_energy e = go2.energy(); // MuJoCo's own (mjENBL_ENERGY)
//
// Build: CVC_WITH_MUJOCO, off by default, with MuJoCo from cvcpkg (`cvcpkg install mujoco
// mujoco-menagerie`). Without it, available() is false and the constructor throws
// cvc::unsupported_exception. MuJoCo (Apache-2.0) is linked as its own library and never
// compiled into libcvc; this header names none of its types.
//
// Units and frame: SI, z up, the libcvc world's frame, which is MuJoCo's world frame unmoved.
// The generalized coordinates are MuJoCo's: qpos (nq) and qvel (nv). A free joint's qpos is its
// position and unit quaternion (w, x, y, z); its qvel is the linear velocity (world axes) and
// then the angular velocity (body axes).
//
// State: everything lives on the object (the model, the data, the books). Nothing here installs
// MuJoCo callbacks (mju_user_*) or registers plugins, so two robots share nothing and two threads
// may each step their own. MuJoCo's own fatal errors still go to MuJoCo's handler.
//
// Determinism: MuJoCo documents it for one binary. Two robots built from the same options and
// given the same commands step to the same bits in one build; across builds and platforms they
// need not (the Jolt world's cross-platform mode has no counterpart here). Reading the robot
// (energy(), body_position(), ...) never changes its trajectory.

#ifndef __CVC_PHYSICS_MUJOCO_ROBOT_H__
#define __CVC_PHYSICS_MUJOCO_ROBOT_H__

#include <cstdint>
#include <cvc/physics/types.h>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class height_field;
namespace physics {
class flow_velocity; // flow_velocity.h: the wind
namespace detail {
class mujoco_engine; // src/cvc/physics/mujoco_engine.h
}

// How an actuator reads its command.
enum class actuator_mode : std::uint8_t {
  torque,   // the actuator's force (N m on a hinge), clamped to its force range
  position, // a joint target (rad): MuJoCo's servo, kp (target - q) - kd qdot, its force clamped to
            // the same range and the target to the joint's range (unless clamp_targets is off)
};

// One joint's settings, applied as the robot is built; the joint is named as in the MJCF. A NaN
// keeps the model's value. The joint must be a hinge or a slide, and kp and kd need an actuator on
// it. A walking policy's servos and joint parameters (g1_walker.h) are given this way.
//   angle         its start angle (rad), over the keyframe's
//   armature      rotor inertia added to the joint's (kg m^2)
//   damping       viscous damping (N m s / rad)
//   frictionloss  dry friction (N m)
//   kp, kd        its actuator's servo gains, over the options' kp and kd
struct mujoco_joint_setting {
  std::string joint;
  double angle = std::numeric_limits<double>::quiet_NaN();
  double armature = std::numeric_limits<double>::quiet_NaN();
  double damping = std::numeric_limits<double>::quiet_NaN();
  double frictionloss = std::numeric_limits<double>::quiet_NaN();
  double kp = std::numeric_limits<double>::quiet_NaN();
  double kd = std::numeric_limits<double>::quiet_NaN();
};

// A mass the MJCF leaves out, riding on one of its bodies: a body of its own welded there, a solid
// box of even density with no geoms (it touches nothing), so only the robot's mass, its centre and
// its inertia change. A G1's battery is one (g1_walker_options::battery).
struct mujoco_payload {
  std::string body;  // the body it rides on
  std::string name;  // its own body's name, new to the model
  double mass = 0.0; // kg
  vec3 pos;          // its centre, in BODY's frame (m)
  vec3 half;         // the box's half extents (m), for its inertia
};

struct mujoco_robot_options {
  // The MJCF file, e.g. <prefix>/share/mujoco-menagerie/unitree_go2/scene.xml.
  std::string model;
  // The ground: replaces the geom named `floor` with this height field (a MuJoCo hfield, which
  // splits each cell along the same diagonal as height_field::height(), so the robot stands where
  // field->height(x, y) says). The floor's contact parameters carry over. Null keeps the model's
  // floor. A field with holes (NaN) is refused: MuJoCo's height fields have none.
  std::shared_ptr<const cvc::height_field> terrain;
  std::string floor = "floor";
  // Without a terrain, the floor raised to this height (m), for a flat ground that is not at
  // z = 0: the start is taken from the ground there. Ignored with a terrain.
  double floor_height = 0.0;
  double timestep = 0.0; // s; 0 keeps the model's (the Go2's is 0.002)
  // MuJoCo's integrator: "euler", "rk4", "implicit" or "implicitfast"; empty keeps the model's
  // (the Go2's is Euler). The books are kept for all but RK4 (mujoco_books).
  std::string integrator;
  // MuJoCo's energies (mjENBL_ENERGY), for energy() and books().
  bool energy = true;
  // The start: the keyframe's joint angles (empty: the model's qpos0), with the floating base at
  // (x, y) heading yaw (rad, from +x). Its height is the keyframe's, which is measured from z = 0,
  // the floor the model was written for: here it is taken from the ground at (x, y), along the
  // ground's normal there when align_to_terrain (the base tilted with it), else straight up. The
  // base is then raised until no geom reaches into the terrain. A robot without a free joint
  // stays where its model puts it.
  std::string keyframe = "home";
  double x = 0.0, y = 0.0, yaw = 0.0;
  bool align_to_terrain = true;
  // Also lower a robot that starts clear of the terrain until its nearest geom is just clear of it
  // (within 0.1 mm), so it starts standing rather than dropping. Off, a robot starts at the
  // keyframe's height when nothing reaches into the terrain there.
  bool rest_on_terrain = false;
  // Every actuator starts in `mode`: in position mode its target is its joint's start angle, in
  // torque mode its force is 0. The servos' gains, N m / rad and N m s / rad.
  actuator_mode mode = actuator_mode::position;
  double kp = 60.0, kd = 2.0;
  // Whether a servo's target is held to its joint's range. Off, the servo may aim past it, as a
  // policy trained without the limit expects; the joint's own limit and the force range still hold.
  bool clamp_targets = true;
  // Per-joint settings (start angles, joint parameters, servo gains), by name. An unknown joint, or
  // gains for a joint no actuator drives, is refused.
  std::vector<mujoco_joint_setting> joints;
  // Masses the MJCF leaves out (mujoco_payload), added before it compiles. One that names no body
  // of the model or a name the model has, or whose mass is not finite and > 0, is refused.
  std::vector<mujoco_payload> payloads;
  // CONTACT SLOTS (docs/MUJOCO.md, "Contact with the world"): this many free bodies of
  // mujoco_slot_geoms seats each, added to the model after the robot's own, that set_slot shapes
  // as bodies from outside MuJoCo for the robot to meet (a box or a car of a Jolt world, a link of
  // another robot). 0 (the default) adds none: the model is the MJCF's. Up to 64.
  int contact_slots = 0;
};

// Contact slots: what set_slot gives a slot, and what the robot did to it (slot_push).
//
// A slot is a rigid body MuJoCo steps with the robot: a free body of the slot's mass and inertia,
// shaped by up to mujoco_slot_geoms convex geoms, that meets the robot (and, unless told not to,
// the ground) and is pushed by it as MuJoCo's solver says. The robot meets it with its true
// inertia, so it can stop the robot, be pushed aside or be stood on. Its host puts it where its
// own simulation has the body at the start of the steps it covers, and takes back what the robot
// did to it (slot_push) as an impulse to apply there. A slot without a body (clear_slot) is parked
// far away, meets nothing and costs only its six idle degrees of freedom.
//
// Everything about slots is outside the robot: mass(), nq() and nv() count the robot alone (qpos()
// and qvel() hold the slots' coordinates after the robot's), energy() and books() leave the slots
// out (the contacts book is the contact forces' work on the robot), the wind does not push them,
// and reset() and restore() clear them.
constexpr int mujoco_slot_geoms = 4;

// A slot's contacts are MuJoCo's spring and damper on the overlap, let go once their force is
// spent (a contact only pushes): the spring of MuJoCo's default contact (its time constant
// mujoco_slot_contact_time, held to two steps), the damper set for the slot geom's restitution.
// mujoco_contact_restitution is the share of the closing speed such a contact gives back for a
// damping ratio zeta: exp(-zeta (pi - 2 asin zeta) / sqrt(1 - zeta^2)) below 1, exp(-2) at 1,
// exp(-2 zeta acosh zeta / sqrt(zeta^2 - 1)) above (so a critically damped contact, MuJoCo's
// default, gives back 13.5%). mujoco_restitution_damping is its inverse (infinite for 0). A
// damper that takes most of the closing speed out in one step makes the contact's force that
// step's alone (a peak of m v / dt, and a body resting on the robot jittering with it), so the
// damping ratio is held to mujoco_slot_most_damping t / dt (a step takes out no more than about
// 40% of the closing speed), and to no less than 1: the least restitution a robot's slots give is
// mujoco_robot::least_restitution (4.8% at 2 ms).
constexpr double mujoco_slot_contact_time = 0.02; // s
constexpr double mujoco_slot_most_damping = 0.2;
double mujoco_contact_restitution(double damping_ratio);
double mujoco_restitution_damping(double restitution);

enum class mujoco_slot_shape : std::uint8_t {
  none,     // an unused seat
  box,      // size: half extents
  sphere,   // size.x: the radius
  capsule,  // size.x: the radius, size.y: the half length of its axis (local z)
  cylinder, // the same as a capsule
  model,    // this robot's model's geom `geom` (its type, size and mesh): a link of another robot
            // of the same model
};

struct mujoco_slot_geom {
  mujoco_slot_shape shape = mujoco_slot_shape::none;
  vec3 size;
  int geom = -1; // shape model: the geom
  vec3 position; // in the slot's frame
  quat rotation; // in the slot's frame
  // Sliding, against what it meets (it decides: its priority is the highest). Below 0.02 it
  // slides without friction (MuJoCo's condim 1: a cone that narrow is not one MuJoCo can solve).
  double friction = 1.0;
  // Bouncing, against what it meets (it decides too): the share of the closing speed along the
  // normal its contacts give back, 0 to 1, as a material's restitution; no less than
  // mujoco_robot::least_restitution (above).
  double restitution = 0.0;
};

struct mujoco_slot {
  // The slot's frame, world.
  vec3 position;
  quat rotation;
  mujoco_slot_geom geoms[mujoco_slot_geoms];
  // kg; 0 or not finite: it does not give (a kinematic body), its mass taken as 1e7 kg and its
  // inertia to match, and it is weightless.
  double mass = 0.0;
  vec3 com;              // its centre of mass, in the slot's frame
  vec3 inertia;          // principal moments about it, kg m^2 (0: a solid sphere's of its bound)
  quat inertia_rotation; // their axes, in the slot's frame
  vec3 velocity;         // of its centre of mass, world
  vec3 spin;             // world
  // Whether gravity pulls it in MuJoCo (a body held up by what MuJoCo does not have, such as a
  // link of another robot, is better weightless), and whether it meets the ground (the terrain,
  // or the model's floor) as well as the robot. A body that does not give, or one whose own
  // ground is elsewhere (another robot's link), is better kept off it: a kinematic body pressed
  // on the ground drags on its friction as a heavy body would.
  bool weightless = false;
  bool ground = true;
};

// What the robot did to a slot over the steps since it was set: the contact forces' impulse on it
// (N s, world) and that impulse's moment about the world's origin (N m s), the impulse-weighted
// point of contact, the contact steps (a contact acting over one step counts once), and the
// largest total contact force in one step (N).
struct mujoco_slot_push {
  vec3 impulse;
  vec3 moment;
  vec3 point;
  int contacts = 0;
  double peak_force = 0.0;
  double time = 0.0; // s, over which
};

// A slot's body as MuJoCo has it (mujoco_robot::slot_state): its frame, and its centre of mass's
// velocity and its spin, world.
struct mujoco_slot_state {
  vec3 position;
  quat rotation;
  vec3 velocity;
  vec3 spin;
};

// A body of the robot as another robot's slot takes it (mujoco_robot::link): its frame, its
// centre of mass and that point's velocity, and its apparent mass and moment of inertia there
// (what a push on that point meets, the robot's joints and the rest of its bodies included,
// averaged over directions: 3 / trace(J M^-1 J^T) for the point's and the body's rotation's
// Jacobians J).
struct mujoco_link {
  int body = -1;
  vec3 position; // the body's frame, world
  quat rotation;
  vec3 com;             // world
  vec3 velocity;        // of com, world
  vec3 spin;            // world
  double mass = 0.0;    // kg, apparent
  double inertia = 0.0; // kg m^2, apparent
  // Its collision geoms (contype or conaffinity not 0) as a slot of a robot of the same model
  // takes them: shape model, the geom, its pose in the body's frame and its sliding friction; and
  // how far they reach from the body's frame's origin (m).
  std::vector<mujoco_slot_geom> geoms;
  double reach = 0.0;
};

// One contact over the last step.
struct mujoco_contact {
  int geom[2] = {-1, -1};
  int body[2] = {-1, -1}; // body 0 is the world, which holds the terrain
  vec3 position;          // world
  vec3 normal;            // unit, from geom[0] toward geom[1]
  double distance = 0.0;  // < 0: the geoms overlap (m)
  vec3 force;             // on body[1] from body[0], world axes (N); repulsive along +normal
  vec3 torque;            // the torsional and rolling part (condim 4 and 6), N m, world axes
};

// MuJoCo's energies of the current state (mjENBL_ENERGY), J.
struct mujoco_energy {
  double potential = 0.0; // gravity and springs
  double kinetic = 0.0;
  double total() const { return potential + kinetic; }
};

// The work each kind of force did on the robot since it was built (or since the restored
// snapshot was saved), J. A step of h adds h f . (v0 + v1) / 2: the generalized force f that
// acted over the step, against the mean of the velocities it began and ended with. Joint damping
// is booked as MuJoCo's Euler step applies it, implicitly (-D v1). The integrator's own error is
// what is left over, residual(), which shrinks with h. Booked for the Euler and implicit
// integrators; under RK4 the forces read back are the last stage's, so the books are rough.
struct mujoco_books {
  double actuators = 0.0;      // the actuators
  double external = 0.0;       // apply_wrench's forces, and the wind's (set_wind)
  double contacts = 0.0;       // contact forces (soft contacts give some energy back)
  double joint_friction = 0.0; // dry friction in the joints (frictionloss)
  double joint_limits = 0.0;   // joint and tendon limits
  double joint_damping = 0.0;  // viscous damping in the joints and tendons
  double other = 0.0;          // equality constraints and the other passive forces
  double energy_start = 0.0;   // E when the books began
  double energy_now = 0.0;     // E of the current state
  double work() const {
    return actuators + external + contacts + joint_friction + joint_limits + joint_damping + other;
  }
  double residual() const { return energy_now - energy_start - work(); }
};

// Everything a robot needs to go back to a moment: MuJoCo's integration state (time, qpos, qvel,
// controls, applied forces, the solver's warm start), the actuators' modes and gains, and the
// books. Opaque: give it to restore() on the robot that saved it.
struct mujoco_snapshot {
  std::vector<double> state;
  std::vector<std::uint8_t> modes;
  std::vector<double> kp, kd;
  mujoco_books books;
};

class mujoco_robot {
public:
  // Whether this build has MuJoCo, and which: e.g. "MuJoCo 4.0.0" ("" without it).
  static bool available();
  static std::string version();
  // How many models this process has compiled. A robot built from the MJCF, ground and options
  // one of the last few was built from copies that one's compiled model and compiles none (0
  // without MuJoCo).
  static std::uint64_t models_compiled();

  // Loads options.model, puts the terrain in, places the robot. Throws cvc::physics_error when
  // the model does not load or compile, the floor is missing, the keyframe is unknown, or an
  // actuator is not a single-joint one; cvc::unsupported_exception without MuJoCo.
  explicit mujoco_robot(const mujoco_robot_options &options);
  ~mujoco_robot();
  mujoco_robot(mujoco_robot &&) noexcept;
  mujoco_robot &operator=(mujoco_robot &&) noexcept;
  mujoco_robot(const mujoco_robot &) = delete;
  mujoco_robot &operator=(const mujoco_robot &) = delete;

  // --- the model ---------------------------------------------------------------------------
  int nq() const;
  int nv() const;
  int actuators() const;
  int bodies() const;
  int geoms() const;
  // By name; -1 when there is none.
  int actuator(const std::string &name) const;
  int body(const std::string &name) const;
  int geom(const std::string &name) const;
  int joint(const std::string &name) const; // MuJoCo's joint id, as actuator_joint() gives it
  std::string actuator_name(int i) const;
  std::string body_name(int b) const;
  std::string geom_name(int g) const;
  int geom_body(int g) const;
  int body_parent(int b) const; // the world (0) is its own
  // The terrain's geom (-1 when the model's floor was kept).
  int terrain_geom() const;
  // Actuator i's joint (MuJoCo's id) and where its angle is in qpos and its speed in qvel.
  int actuator_joint(int i) const;
  int actuator_qpos(int i) const;
  int actuator_qvel(int i) const;
  // Actuator i's force range (N m), from the model's forcerange, else a motor's ctrlrange.
  double force_min(int i) const;
  double force_max(int i) const;
  // Actuator i's joint's range (rad, or m on a slide); -inf and +inf for a joint without limits.
  double joint_min(int i) const;
  double joint_max(int i) const;
  double mass() const;     // kg, every body
  double timestep() const; // s
  double time() const;     // s since the start

  // --- commands ------------------------------------------------------------------------------
  // Switch actuator i (or all) to `m`; its command restarts: a position actuator holds its joint
  // where it is, a torque actuator applies 0.
  void set_mode(int i, actuator_mode m);
  void set_mode(actuator_mode m);
  actuator_mode mode(int i) const;
  // Actuator i's servo gains (used in position mode).
  void set_gains(int i, double kp, double kd);
  double kp(int i) const;
  double kd(int i) const;
  // Actuator i's command (a target in position mode, a force in torque mode), or all of them.
  void command(int i, double u);
  void command(const std::vector<double> &u);
  std::vector<double> commands() const;
  // Every position actuator's target becomes its joint's angle now.
  void hold();

  // --- pushes --------------------------------------------------------------------------------
  // A force and torque on body b (world axes, at its centre of mass), held until changed or
  // cleared; a second call on b replaces the first.
  void apply_wrench(int b, const vec3 &force, const vec3 &torque = {});
  // A force at a world point on body b: the same as its force and moment about b's centre.
  void apply_force_at(int b, const vec3 &force, const vec3 &point);
  void clear_wrenches();

  // --- the wind ------------------------------------------------------------------------------
  // The air the robot stands in (flow_velocity.h: the scene's wind_flow, its storms' gust fronts
  // in it (cvc::ariadne::StormWindFlow), or any flow), read at each step's start at time() +
  // time_offset, the time the flow is read at by the world that owns it. For a scene's air
  // (SceneWorld::wind()) that is its physics world's field time at the robot's start
  // (SceneWorld::world().field_time()), not the clock's: the air reads its storms at the field time
  // plus its own offset to the clock, so the clock's time would read them that much ahead. Each
  // collision geom of a body that moves (not one welded to the world, not a mocap body) takes the
  // drag
  // 1/2 rho C_d A |u| u: u is the air at its bounding box's centre (the flow's reference velocity
  // at its body's centre of mass times the flow's height profile at the box's centre, as the
  // world's field step reads it) less the velocity of that centre, and A is the box's area across
  // u. The forces and their moments about each body's centre of mass go into MuJoCo's
  // xfrc_applied for that step, beside apply_wrench's (which they neither replace nor show in),
  // and into the books as external work. Null: still air, the default (the robot steps as
  // without this). Throws cvc::physics_error for a non-finite or negative C_d or a density <= 0.
  void set_wind(std::shared_ptr<const flow_velocity> air, double time_offset = 0.0,
                double drag_coefficient = 1.0, double density = 1.225);
  // The air's force on the robot over the last step, summed over its bodies (N, world axes), and
  // its torque about the world's origin (N m); 0 in still air and before the first step.
  vec3 wind_force() const;
  vec3 wind_torque() const;

  // --- stepping ------------------------------------------------------------------------------
  // One fixed step of timestep() (n of them). Throws cvc::physics_error when MuJoCo found the
  // state unusable (NaN or a runaway acceleration) and reset it.
  void step();
  void step(int n);

  // --- the state -----------------------------------------------------------------------------
  std::vector<double> qpos() const;
  std::vector<double> qvel() const;
  // The floating base (the first free joint): position, rotation, linear velocity (world) and
  // angular velocity (world). Without a free joint, body 1's pose and a zero velocity.
  vec3 base_position() const;
  quat base_rotation() const;
  vec3 base_velocity() const;
  vec3 base_spin() const;
  // The base's up axis's world z: 1 upright, 0 on its side.
  double base_up_z() const;
  // Body b's centre (its frame's origin) and rotation now, and its centre of mass.
  vec3 body_position(int b) const;
  quat body_rotation(int b) const;
  // Body b's centre of mass and geom g's centre now (world).
  vec3 body_com(int b) const;
  vec3 geom_position(int g) const;

  // --- the state as a model sees it --------------------------------------------------------
  // For checking a model of the robot against MuJoCo (cvc::ph's floating base, floating.h).
  // set_state puts qpos (nq) and qvel (nv) in, the commands and pushes kept, and begins the books
  // again from there; the last step's readouts (actuator_forces(), contacts(),
  // constraint_forces()) are cleared. Throws cvc::physics_error for the wrong sizes or a value
  // that is not finite.
  void set_state(const std::vector<double> &qpos, const std::vector<double> &qvel);
  // MuJoCo's generalized accelerations (nv) at the current state, commands and pushes
  // (mj_forward: nothing steps): with the constraints (qacc: contacts, joint limits, dry friction)
  // or without them (qacc_smooth: the bodies and joints alone, a robot in free flight).
  std::vector<double> accelerations(bool constraints = true) const;
  // The joint-space inertia at the current state (nv x nv, row-major; mj_fullM), in MuJoCo's
  // coordinates (a free joint's linear part in world axes, its angular part in body axes).
  std::vector<double> mass_matrix() const;

  // --- the last step -------------------------------------------------------------------------
  // What each actuator applied (N m), and the contacts that acted: empty before the first step
  // and after restore().
  std::vector<double> actuator_forces() const;
  std::vector<mujoco_contact> contacts() const;
  // The generalized constraint forces that acted over it (qfrc_constraint, nv): contacts, joint
  // limits and joint friction. Empty before the first step.
  std::vector<double> constraint_forces() const;

  // --- energy --------------------------------------------------------------------------------
  // MuJoCo's own energies of the current state, and the work books. Throw std::logic_error when
  // the robot was built without energy.
  mujoco_energy energy() const;
  mujoco_books books() const;

  // --- snapshots -----------------------------------------------------------------------------
  mujoco_snapshot save() const;
  void restore(const mujoco_snapshot &s);
  // Back to how the robot was built: the start's state, modes, gains and books (a gym's reset).
  void reset();
  // The same, but stood at (x, y) heading yaw: placed on the terrain there as the constructor
  // places its start (the options' align_to_terrain and rest_on_terrain), its books begun again.
  // Throws cvc::physics_error for a start off the terrain or not finite.
  void reset(double x, double y, double yaw);
  // The robot moved rigidly, mid-motion: its floating base translated by BY and turned by TURN
  // (rad) about +Z through the base, its joints and their speeds kept, its linear velocity turned
  // with it (the angular is in body axes, and stays). The books take the move as no work: the
  // energy it starts from moves with the robot's. Without a free joint, nothing.
  void move_base(const vec3 &by, double turn);
  // The robot's coordinates and velocities (nq() and nv() of them, in qpos() and qvel()'s order;
  // QVEL empty: at rest) set as they are, the slots kept, no step taken: a pose for its kinematics
  // (link, body_position, bounds), such as a client's stand-in for another's robot. The books take
  // it as no work, as move_base. Throws cvc::physics_error for the wrong counts or values that are
  // not finite.
  void set_state(const std::vector<double> &qpos, const std::vector<double> &qvel = {});
  // Where the floating base's coordinates are in qpos() (7: its position, then its rotation w, x,
  // y, z) and its velocities in qvel() (6: linear, world, then angular, body axes); -1 without a
  // free joint.
  int base_qpos() const;
  int base_qvel() const;

  // --- contact slots (mujoco_robot_options::contact_slots) ------------------------------------
  int contact_slots() const;
  // The least restitution a slot's contacts give at this timestep (mujoco_slot_contact_time).
  double least_restitution() const;
  // Slot k becomes S from the next step on, its push begun again. Throws std::out_of_range for a
  // slot that is not there, and cvc::physics_error for a slot without a geom, a model geom that
  // is not the model's, or values that are not finite.
  void set_slot(int k, const mujoco_slot &s);
  void clear_slot(int k);
  void clear_slots();
  bool slot_active(int k) const;
  mujoco_slot_push slot_push(int k) const;
  // Slot k's body now (MuJoCo's: where the steps since set_slot took it): its frame, and its
  // centre of mass's velocity and its spin, world.
  mujoco_slot_state slot_state(int k) const;
  // Robot body b as a slot of another robot takes it.
  mujoco_link link(int b) const;
  // The world bounding box of the robot's collision geoms now.
  void bounds(vec3 &lo, vec3 &hi) const;

  // --- the ground's friction (docs/MUJOCO.md, "Ground friction") --------------------------------
  // The sliding friction of the ground by surface id: each step, each collision geom of the robot
  // takes MU[s] for the surface s of the terrain's cell under its centre (cvc::height_field's
  // cell_materials; a point off the grid, or a terrain without them, reads surface 0), and keeps
  // the model's own friction where MU has no finite value for s. A geom given a friction this way
  // decides its contacts with the ground (MuJoCo's priority), as a slot's geoms decide theirs;
  // below 0.02 it slides without friction (condim 1), as a slot's geom does.
  // Empty (the default): the model's frictions everywhere, the robot steps as without this.
  // Throws cvc::physics_error for a negative value.
  void set_ground_friction(const std::vector<double> &mu_by_surface);
  const std::vector<double> &ground_friction() const;
  // The friction a geom centred at (x, y) takes; NaN where the model's own holds.
  double ground_friction_at(double x, double y) const;
  // The robot's ground under (x, y): the terrain's height there (NaN off it or over a hole), or
  // the floor's.
  double ground_height(double x, double y) const;

private:
  std::unique_ptr<detail::mujoco_engine> _e;
  std::shared_ptr<const cvc::height_field> _terrain; // for reset(x, y, yaw)
  double _floor_height = 0.0;                        // ... without one
  std::vector<double> _ground_mu;                    // set_ground_friction's
};

// A standing trial, as the tests and `cvc mujoco stand` run it: a robot on a plane that rises
// along +x at slope_deg, settled for `settle` seconds under its servos, then pushed on its base
// with `push` (N, world axes) for push_duration, and run to `duration`. Everything is measured on
// the base.
struct mujoco_trial_options {
  std::string model;
  double slope_deg = 0.0;
  double yaw = 0.0;           // the robot's heading (rad): 0 faces uphill
  double half_extent = 4.0;   // the terrain's half size (m), centred on the robot
  double cell = 0.05;         // its spacing (m)
  double timestep = 0.0;      // 0: the model's
  double kp = 60.0, kd = 2.0; // the servos
  double settle = 1.0;        // s before the push
  vec3 push;                  // N on the base, world axes
  double push_duration = 0.1; // s
  double duration = 4.0;      // s in all
  std::string base = "base";
  // The geoms allowed to touch the terrain; any other touching it is a fall. The Go2's feet.
  std::vector<std::string> feet = {"FL", "FR", "RL", "RR"};
};

struct mujoco_trial_result {
  int steps = 0;
  // At the push (the end of settling) and at the end: the base's height over the terrain under
  // it (m), its up axis's world z, and its speed (m/s).
  double settled_height = 0.0, end_height = 0.0;
  double settled_up_z = 0.0, end_up_z = 0.0;
  double settled_speed = 0.0, end_speed = 0.0;
  // After the push: the base's lowest height and up z, and how far it moved over the ground from
  // where it was at the push (m), at most and at the end.
  double min_height = 0.0, min_up_z = 0.0;
  double max_displacement = 0.0, end_displacement = 0.0;
  // Steps on which a geom that is not a foot touched the terrain.
  int body_contact_steps = 0;
  // Fell: the base tipped past 60 degrees (up z < 0.5) or a geom that is not a foot touched the
  // terrain. Recovered: did not fall, and ends within 2 cm of the settled height, 0.02 of the
  // settled up z, and below 0.05 m/s.
  bool fell = false;
  bool recovered = false;
  mujoco_books books;
};

mujoco_trial_result run_mujoco_trial(const mujoco_trial_options &options);

// For `cvc mujoco`: a robot's model in words (MuJoCo's version, sizes, mass, step, actuators with
// their joints and ranges, bodies), and a trial's result as one JSON object.
std::string describe(const mujoco_robot &robot);
std::string to_json(const mujoco_trial_result &result);

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_MUJOCO_ROBOT_H__
