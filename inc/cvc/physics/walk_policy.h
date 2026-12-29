/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A pretrained walking policy for the Unitree G1 humanoid, evaluated in C++ (docs/MUJOCO.md,
// "Walking"). It turns velocity commands (vx, vy, wz: forward m/s, left m/s and yaw rate rad/s,
// in the robot's heading frame) into joint position targets at 50 Hz for PD servos.
//
//   cvc::physics::g1_walk_controller c;      // ramps, an integral term, the policy
//   c.set_command(0.5, 0.0, 0.3);
//   every 20 ms: robot.command(c.control(observation));  // 29 targets, then 10 steps of 2 ms
//
// The policy is a network of unitreerobotics/unitree_rl_gym's G1 shape (an LSTM of 64 units over
// 47 inputs, then a 32-unit ELU layer, driving the 12 leg joints; the waist and the arms are held
// at their stand pose), with one of two sets of weights (g1_network):
// - g1_network_rlgym(), the default: unitree_rl_gym's own (deploy/pre_train/g1/motion.pt @
//   276801e4, BSD-3-Clause; its notice is beside its weights in src/cvc/physics/
//   g1_rlgym_weights.cpp), trained on flat ground in Isaac Gym;
// - g1_network_rough(): those weights trained on in MuJoCo, on this G1 at 35 kg, over rough and
//   sloped ground (cy-pca/mujoco-characters training/; docs/MUJOCO.md, "Rough ground");
// - g1_network_arms(): the rough-ground one trained on to swing its arms as it walks, each arm
//   against its own leg (65 inputs, 18 outputs: the legs and each arm's shoulder pitch and roll
//   and elbow; docs/MUJOCO.md, "Arm swing"). The controller around it is mujoco-characters' (mjchar
// 0.2.0, `mjchar.locomotion.Walker`): commands are clipped to what the policy tracks and ramped,
// and an integral term on the low-passed tracking error is added, so the walk tracks to a few cm/s.
// The same arithmetic as mjchar's numpy, checked step by step against a trace of it
// (physics_g1_walk_test, src/cvc/tests/data/g1_rlgym_walk_trace.json, to 1e-9 rad).
//
// cvc::physics::g1_walker (g1_walker.h) runs it on the Menagerie's G1 in a mujoco_robot.
//
// Build: the weights are compiled in with CVC_WITH_MUJOCO only. Without it available() is false and
// the constructors throw cvc::unsupported_exception; the free functions still work.
//
// State: the policy's memory (the LSTM's state and its last action) and the controller's (the ramp
// and the integral term) are plain members, so copying a controller is a snapshot and two
// controllers share nothing. The weights are constants. Nothing here is MuJoCo's.

#ifndef __CVC_PHYSICS_WALK_POLICY_H__
#define __CVC_PHYSICS_WALK_POLICY_H__

#include <array>
#include <cstdint>
#include <cvc/physics/types.h>

namespace cvc {
namespace physics {

// The G1's 29 joints in the MuJoCo Menagerie's order (unitree_g1/g1.xml), which is the Unitree
// SDK's motor order: left leg (hip pitch, roll, yaw, knee, ankle pitch, roll), right leg, waist
// (yaw, roll, pitch), left arm (shoulder pitch, roll, yaw, elbow, wrist roll, pitch, yaw), right
// arm.
constexpr int g1_joint_count = 29;
constexpr int g1_leg_joint_count = 12;
using g1_joints = std::array<double, g1_joint_count>;
using g1_legs = std::array<double, g1_leg_joint_count>;

// Joint i's name in the Menagerie's G1 ("left_hip_pitch_joint", ...); its actuator has the same
// name. Null for i out of range.
const char *g1_joint_name(int i);
// Joint i's range (rad), as the Menagerie's g1.xml limits it: what a pose's angles are quantized
// over (cvc/ariadne/humanoid_pose.h). {0, 0} for i out of range.
struct joint_range {
  double lo = 0.0, hi = 0.0;
};
joint_range g1_joint_range(int i);

// The G1's kinematic tree, as the Menagerie's g1.xml has it: body 0 is the pelvis (on the free
// joint), and body i + 1 is the one joint i turns (each body has one hinge, at its origin), its
// parent before it. g1_body_parent(b) is -1 for the pelvis and for b out of range; g1_body_name(b)
// is the body's name ("pelvis", "left_hip_pitch_link", ..., "torso_link", ...), null out of range.
constexpr int g1_body_count = g1_joint_count + 1;
int g1_body_parent(int b);
const char *g1_body_name(int b);
// A body's pose in the world.
struct g1_body_pose {
  vec3 position;
  quat rotation;
};
// Every body's pose for the pelvis at PELVIS turned PELVIS_ROTATION (its free joint) with the
// joint angles Q: the forward kinematics MuJoCo's xpos and xquat give, without MuJoCo, so a
// client draws a G1 from its joint block (cvc/ariadne/humanoid_pose.h).
std::array<g1_body_pose, g1_body_count>
g1_body_poses(const vec3 &pelvis, const quat &pelvis_rotation, const g1_joints &q);

// What a walking controller reads from the robot at the start of a control period.
struct walk_observation {
  // The pelvis's rotation, world from pelvis, row-major (MuJoCo's xmat).
  std::array<double, 9> pelvis_rotation{1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
  vec3 pelvis_velocity; // world axes, m/s (a free joint's linear velocity)
  vec3 pelvis_spin;     // pelvis axes, rad/s (a free joint's angular velocity)
  g1_joints q{};        // joint angles, rad
  g1_joints dq{};       // joint speeds, rad/s
  // Whether each foot (left, right) is down on the ground: what the stand mode waits for, both
  // down, before it stops the policy and holds the legs (walk_stand). The policy does not read
  // them; g1_walker::observe fills them, and false (the default) never stands.
  std::array<bool, 2> feet_down{false, false};
};

// The pelvis's heading: the yaw of its x axis about +z, from +x (rad).
double walk_heading(const walk_observation &o);
// The pelvis's velocity in the heading frame: forward m/s, left m/s, and its yaw rate about the
// world's z (rad/s).
vec3 walk_velocity(const walk_observation &o);
// Gravity's direction (a unit vector) in pelvis axes.
vec3 walk_gravity(const walk_observation &o);
// The world-axes pelvis rotation as a row-major matrix, from a unit quaternion (w, x, y, z).
std::array<double, 9> walk_rotation(const quat &q);

// The servos a policy was trained with, per joint (g1 order).
struct walk_servo {
  g1_joints kp{};             // N m / rad
  g1_joints kd{};             // N m s / rad
  g1_joints pose{};           // the stand pose, and the target of joints the policy does not drive
  double armature = 0.0;      // kg m^2, every joint
  double frictionloss = 0.0;  // N m, every joint
  bool clamp_targets = false; // whether targets are held to the joints' ranges
};

// A walking network's weights: an LSTM (`inputs` in, `units` units, gates i, f, g, o as PyTorch
// orders them, its bias the sum of PyTorch's two), then Linear(units, hidden), ELU,
// Linear(hidden, outputs). Each array is float32, flat, row-major, (in, out). The networks are
// constants compiled into libcvc with CVC_WITH_MUJOCO; without it their arrays are null.
struct g1_network {
  const char *name = "";   // "g1-rlgym", "g1-rough"
  const char *source = ""; // where its weights came from
  int inputs = 0, units = 0, hidden = 0, outputs = 0;
  const float *lstm_wi = nullptr, *lstm_wh = nullptr, *lstm_b = nullptr;
  const float *mlp0_w = nullptr, *mlp0_b = nullptr, *mlp1_w = nullptr, *mlp1_b = nullptr;
};
// unitree_rl_gym's G1 walking network, trained on flat ground (the default).
const g1_network &g1_network_rlgym();
// The same network trained on from it in MuJoCo over rough and sloped ground: bumps, waves, blocks
// and steps up to 10 cm, slopes up to 17 degrees, ground friction 0.3 to 1.25, pushes, on the G1 at
// 35 kg with the servos and torque limits g1_walker gives it (docs/MUJOCO.md, "Rough ground").
const g1_network &g1_network_rough();
// The rough-ground network trained on to swing its arms: 18 more inputs (each arm's shoulder pitch
// and roll and elbow: angles less g1_walk_policy::arm_pose(), speeds x 0.05, its last action)
// after the 47, and 6 more outputs (x 0.25 plus arm_pose()) after the legs' 12.
const g1_network &g1_network_arms();
// The network named NAME ("g1-rlgym", "g1-rough", "g1-arms"), or null.
const g1_network *g1_network_named(const char *name);

// unitree_rl_gym's G1 policy. Each control period it observes (47 numbers) the pelvis's spin x
// 0.25, gravity in pelvis axes, the command x (2, 2, 0.25), the leg angles less their stand pose,
// the leg speeds x 0.05, its own last action, and the sine and cosine of a 0.8 s gait clock; its
// action (12) x 0.25 plus the stand pose is the legs' targets.
class g1_walk_policy {
public:
  static constexpr int inputs = 47;
  static constexpr int units = 64;               // the LSTM's
  static constexpr int hidden = 32;              // the ELU layer's
  static constexpr double control_period = 0.02; // s, 50 Hz
  static constexpr double physics_step = 0.002;  // s, the step it was trained at
  static constexpr double action_scale = 0.25;
  static constexpr double gait_period = 0.8; // s
  // A network that swings the arms (g1_network_arms()) takes arm_count more inputs x 3 and gives
  // arm_count more outputs.
  static constexpr int arm_count = 6;
  // The arm joints it drives (g1 order): left shoulder pitch, roll, elbow, then the right's; and
  // their pose its actions are about while walking: hanging a little out from the body, the elbow
  // 25 degrees from straight (the stand pose's 0 holds the forearms forward).
  static const std::array<int, arm_count> &arm_joints();
  static const std::array<double, arm_count> &arm_pose();

  // Whether this build has the weights (CVC_WITH_MUJOCO).
  static bool available();
  // The servos it was trained with: kp 100/100/100/150/40/40 and kd 2/2/2/4/2/2 per leg (hip pitch,
  // roll, yaw, knee, ankle pitch, roll); the waist held at kp 200, kd 5 and the arms at kp 40, kd
  // 2, since its model had them rigid; armature 0.01, no joint friction, targets not clamped.
  static const walk_servo &servo();
  // The commands it tracks on the Menagerie's G1 (mjchar's limits, inside its training's +-1):
  // vx -0.8 to 1.0 m/s, vy -0.5 to 0.5 m/s, wz -1 to 1 rad/s.
  static vec3 command_min();
  static vec3 command_max();

  // Throws cvc::unsupported_exception without the weights, cvc::physics_error for a network not
  // of this shape (47 inputs, 64 units, 32 hidden, 12 outputs; or 65 inputs and 18 outputs with
  // the arms). The network is held by reference: the compiled-in networks last as long as the
  // program.
  explicit g1_walk_policy(const g1_network &network = g1_network_rlgym());
  // Its memory back to zero: the LSTM's state and the last action.
  void reset();
  // One control period: the 12 leg joints' targets (rad, g1 order) for the robot observed in `o`,
  // given the command it is to track (vx, vy, wz, heading frame) and the time since reset at the
  // end of this period's physics (s), which drives the gait clock.
  g1_legs act(const walk_observation &o, const vec3 &command, double t);
  // The last action (before scaling), as it observes it next period.
  const g1_legs &last_action() const { return _last; }
  // Whether its network swings the arms, and if so their targets from the last act() (rad, in
  // arm_joints() order; arm_pose() before the first) and its last action for them.
  bool swings_arms() const { return _net->outputs == g1_leg_joint_count + arm_count; }
  const std::array<double, arm_count> &arm_targets() const { return _arm_targets; }
  const std::array<double, arm_count> &last_arm_action() const { return _last_arms; }
  // Its weights.
  const g1_network &network() const { return *_net; }
  // A 64-bit FNV-1a digest of its memory (the LSTM's state and the last action, their bits) and
  // its network's name, continuing from `seed`: equal for equal memories in the same network.
  std::uint64_t digest(std::uint64_t seed = 14695981039346656037ull) const;

private:
  const g1_network *_net;
  std::array<double, units> _h{}, _c{};
  g1_legs _last{};
  std::array<double, arm_count> _last_arms{}, _arm_targets{};
};

// How fast the tracked command may follow the one asked for, per second (vx, vy, wz): a step in
// the command becomes a ramp.
struct walk_limits {
  vec3 accel{1.5, 1.5, 3.0};
};

// The integral term: ki times the integral of (command - measured), per axis, clamped, added to
// the command the policy sees. The measured velocity is low-passed over tau, since the pelvis sways
// and twists with every step, and the error is clipped so that a push (large and brief) does not
// wind the integral up. Without it g1-rlgym drifts 0.12 m/s at a zero command and turns 10 to 30 %
// slow.
struct walk_correction {
  bool enabled = true;
  vec3 ki{0.8, 0.8, 1.2};
  vec3 clamp{0.3, 0.3, 0.5};
  double tau = 0.4; // s
  vec3 error_clip{0.25, 0.25, 0.3};
};

// The stand mode. The policy was trained to step all the time: its gait clock never stops, so at a
// zero command it marches in place. With this on, a robot starts standing (reset(): it is still, at
// the stand pose), and once nothing has been asked for a while (the command asked and the ramp's
// both within `command` and `turn`, the robot's low-passed speed under `speed`, for `after`
// seconds), it stops at the next calm moment in double support: both feet down, and the pelvis's
// speed and spin over the last two control periods (the policy's steps chatter at 25 Hz, which the
// pair cancels) under `calm_speed` and `calm_spin`. Then the controller stops running the policy,
// its gait clock paused, and over `ease` seconds the legs go from the policy's push to the servos
// holding the stance they stopped in, each foot turned flat by its ankle. (The stance, not the
// stand pose: a march leaves the feet a few cm off the pose, and servos aiming the legs at it with
// the feet planted push the body over.) The ease keeps each leg's torque continuous: its target is
// the stance plus the policy's lead at the stop (its last target less the leg's angle) times
// (1 - s) kp_policy / kp(s), with s the blend and kp(s) the gains easing from the policy's to
// `kp`, so kp(s) times the leg's offset goes from the policy's torque to the stance's. (Blending
// the targets themselves met the stand's gains, 15 times the policy's at the ankles, with most of
// the policy's lead mid-ease: a jolt that pitched the body some 5 degrees, and at 35 kg the stance
// it stopped in toppled in 3 of 8 stops.) A command past `wake_command` or
// `wake_turn` (wider than the quiet band: hysteresis) wakes it, and so does a push that moves the
// pelvis faster than `wake_speed` or turns it faster than `wake_spin` once it has stood `settle`
// past the ease (the march's own sway, 2 to 3 rad/s of pelvis pitch, dies out first). Awake, the
// policy starts again from a fresh memory with its clock at zero, as it starts after reset() from
// the stand pose, and it steps. The integral term keeps what it had (it holds still while
// standing).
struct walk_stand {
  bool enabled = true;
  double after = 0.4;        // s of quiet before it stands
  double ease = 0.3;         // s from the policy's last targets to the stance (0: at once)
  double settle = 0.4;       // s after the ease before a push can wake it
  double command = 0.05;     // m/s, forward and sideways: within this nothing is asked...
  double turn = 0.1;         // rad/s: ...nor a turn
  double speed = 0.15;       // m/s: the robot's low-passed speed under this counts as at rest
  double calm_speed = 0.1;   // m/s: the pelvis's speed over two periods under this...
  double calm_spin = 1.0;    // rad/s: ...and its spin under this is a calm moment to stop in
  double wake_command = 0.1; // m/s: a command past this wakes it...
  double wake_turn = 0.25;   // rad/s: ...or a turn past this
  double wake_speed = 0.2;   // m/s: the pelvis pushed faster than this wakes it...
  double wake_spin = 1.0;    // rad/s: ...or turned faster than this
  // The legs' servo gains while standing, for each leg's hip pitch, roll and yaw, knee, and ankle
  // pitch and roll (N m / rad, N m s / rad), eased in from the policy's with the pose and back to
  // the policy's at a wake (g1_walker sets them). The policy's own cannot hold the body up without
  // it: about the ankles the body's weight topples it with m g h, some 240 N m per rad, against
  // the two ankles' 80. Softer gains, or less damping, leave the body rocking on its ankles
  // (docs/MUJOCO.md, "The stand mode").
  std::array<double, 6> kp{300.0, 300.0, 300.0, 400.0, 600.0, 600.0};
  std::array<double, 6> kd{40.0, 40.0, 40.0, 60.0, 80.0, 80.0};
};

// The policy with mjchar's controller around it, for 29 servos.
class g1_walk_controller {
public:
  // Throws cvc::unsupported_exception without the weights, cvc::physics_error for a stand mode's
  // times or thresholds that are negative or not finite (and as g1_walk_policy for its network).
  explicit g1_walk_controller(const walk_limits &limits = {},
                              const walk_correction &correction = {}, const walk_stand &stand = {},
                              const g1_network &network = g1_network_rlgym());
  // Back to the start: the policy's memory, the commands, the integral term and the clock.
  void reset();
  // Back to the start, but (in the stand mode) standing in the stance the robot is in, as a stop
  // takes it: the legs' angles in `o`, each foot turned flat, eased into from LEGS (the leg targets
  // the robot had until now) over the stand mode's ease. g1_walker takes a robot that got up back
  // this way, so the legs do not snap to the stand pose.
  void reset_standing(const walk_observation &o, const g1_legs &legs);
  // Ask for a velocity (heading frame), clipped to the policy's range; returns what was kept.
  vec3 set_command(double vx, double vy, double wz);
  // One control period, before its physics: every joint's target (rad), the legs' from the policy
  // and the rest at the stand pose. Advances the clock by one period.
  g1_joints control(const walk_observation &o);

  vec3 target() const { return _target; }           // asked for, clipped
  vec3 command() const { return _command; }         // the ramp's, toward the target
  vec3 policy_command() const { return _fed; }      // what the policy got last period
  vec3 correction() const { return _bias; }         // the integral term now
  std::int64_t periods() const { return _periods; } // control periods since reset
  // The gait clock: control periods the policy has run since it last started (reset, or a wake
  // from standing). periods() while it never stood.
  std::int64_t gait_periods() const { return _gait; }
  // Standing (walk_stand): the policy stopped, the legs held at (or easing to) their stance.
  bool standing() const { return _standing; }
  // Seconds nothing has been asked for (walk_stand's quiet), 0 while standing.
  double quiet() const { return _quiet; }
  // Seconds it has stood (since the stand mode stopped the policy), 0 walking.
  double stood() const { return _stood; }
  // How far standing has eased the legs from the policy's last targets and gains to the stance
  // and walk_stand's gains: 0 walking, rising to 1 over walk_stand::ease (smoothstep).
  double stand_blend() const;
  const g1_walk_policy &policy() const { return _policy; }
  const walk_limits &limits() const { return _limits; }
  const walk_correction &correction_options() const { return _correction; }
  const walk_stand &stand_options() const { return _stand; }
  // A digest of its state (the policy's memory, the commands, the integral term, the clocks, the
  // stand mode's), as g1_walk_policy::digest: what a snapshot of a world holding it can hash.
  std::uint64_t digest(std::uint64_t seed = 14695981039346656037ull) const;

private:
  g1_walk_policy _policy;
  walk_limits _limits;
  walk_correction _correction;
  walk_stand _stand;
  vec3 _target, _command, _fed, _bias, _filtered;
  bool _have_filtered = false;
  std::int64_t _periods = 0;
  // The stand mode: the gait clock (periods the policy has run since it started), whether it
  // stands, the quiet so far, how long it has stood, the legs' targets it eases from and the
  // stance it holds, and the policy's last leg targets.
  std::int64_t _gait = 0;
  bool _standing = false;
  double _quiet = 0.0, _stood = 0.0;
  g1_legs _lead{}, _hold{}, _legs{};
  vec3 _last_v, _last_w; // the pelvis's velocity (heading frame) and spin a period ago

  // Stand in the stance observed in `o`, eased into from _legs.
  void take_stance(const walk_observation &o);
};

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_WALK_POLICY_H__
