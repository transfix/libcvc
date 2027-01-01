/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph mechanics: C-PHAST's mechanical components (Shubham Bhardwaj and Chandrajit Bajaj;
// docs/PH_COMPOSE.md, "Mechanics"; Phase 5 of docs/roadmap/PH-COMPOSE-ROADMAP.md).
//
// A mechanical block is a canonical_law (compose.h): x = (q, p), H = V(q) + 1/2 p . M(q)^-1 p,
// R = diag(0, D(q)). Its ports are momentum ports, B = [0; B_p(q)]: identity columns for directly
// applied generalized forces (the arm's joints), or an attachment point's (dr/dq)^T (a foot,
// serial_chain). Algorithm 2 steps such a system with
//
//   transition_opts o;
//   o.order = split_order::inputs_outside; // input -> coupling -> local -> coupling -> input
//   o.coupling = coupling_scheme::cayley;  // each coupling half-step keeps its kinetic energy
//
// This file holds the pieces around that:
//
//   - the planar arm of the count-transfer study (Appendix K.1): the simulator that makes its data
//     (phast's PlanarRobotArm), the known per-joint law, the dense count-transfer coupling
//     (Eq. 208) and its fit;
//   - the state from positions alone (Appendix A.3): finite-difference velocities (Eq. 65) and
//     their canonicalization (p = M qdot), or a fit of the window's start through the model;
//     then the takeover rollout (Eq. 67);
//   - the Unitree Go2's legs as blocks, with their feet as attachment ports (the Menagerie's
//     go2.xml), and compliant contact on a port (contact_law, connect_damper).
//
// Every function here is a pure function of its arguments; nothing is process-global.

#ifndef __CVC_PH_MECHANICAL_H__
#define __CVC_PH_MECHANICAL_H__

#include <cstdint>
#include <cvc/ph/compose.h>
#include <cvc/ph/floating.h>
#include <string>
#include <vector>

namespace cvc {
namespace ph {

// ── the planar arm (Appendix K.1) ───────────────────────────────────────────────────────────────

// phast's planar arm in its interconnection setting (generate_robot_arm_interconnection_data):
// homogeneous joints of inertia `inertia` and viscous damping `damping`, the separable gravity
// V_i = gravity (1 - cos q_i), joint limits by a soft clamp, and the hidden skew coupling
// u_coup = -C_true qdot with C_true = coupling x chain / sqrt(n) (chain: +1 above the diagonal, -1
// below). Inputs are per-joint sinusoids tau_i = torque_scale sin(2 pi f_i t + phi_i), with f_i
// = torque_freq (0.5 + U(0, 1)) and phi_i ~ U(0, 2 pi); the start is init_scale N(0, 1) for every
// angle and velocity.
struct arm_params {
  double dt = 0.02;
  double gravity = 9.81;
  double inertia = 1.0, damping = 0.1;
  double coupling = 1.0;
  bool normalize = true; // C_true / sqrt(n) (phast's inv_sqrt_n); false: no normalization
  double limit = 2.5, limit_beta = 10.0;
  double torque_scale = 2.0, torque_freq = 0.5, init_scale = 0.5;
};

// C_true (n x n, row-major).
vecd arm_true_coupling(int n, const arm_params &p);

// One step of the simulator: q and qdot (n each) in place, tau (n) held. phast's PlanarRobotArm
// .step: a Cayley half-step of the coupling (qdot <- (I + c A)^-1 (I - c A) qdot, A = C / inertia,
// c = dt / 4), semi-implicit Euler (qdot += dt (tau - damping qdot - gravity sin q) / inertia,
// q += dt qdot), the closing Cayley half-step, then the soft clamp of q and qdot <- (q_new - q) /
// dt. That last assignment supersedes the closing half-step, as in phast, so the coupling acts for
// half of each step: the data carry C_true / 2, and that is what a fit recovers.
void arm_true_step(int n, const arm_params &p, const vecd &C, double *q, double *qdot,
                   const double *tau);

// A trajectory of `steps` + 1 states: q[k] and qdot[k] (n each) at step k; tau[k] (n) is held over
// step k (steps rows).
struct arm_trajectory {
  std::vector<vecd> q, qdot, tau;
};

std::vector<arm_trajectory> arm_dataset(int n, int count, int steps, std::uint64_t seed,
                                        const arm_params &p = {});

// The KNOWN per-joint law of Table 10: a canonical 1-DOF block with mass `inertia`, damping
// `damping`, the potential gravity (1 - cos q), one momentum port and one momentum input (the
// joint torque), stepped by leapfrog.
law_ptr arm_joint(const arm_params &p = {});

// The homogeneous count-transfer coupling (Eq. 208): C_hat(s) = ((U - U^T) restricted to the
// first s blocks) / sqrt(s), for U smax x smax (row-major) and s <= smax.
vecd count_coupling(const vecd &U, int smax, int s);

// n joints "j0" ... "j<n-1>" of one law, their port 0 paired by the skew C_hat (n x n; empty: no
// coupling).
composite arm_system(law_ptr joint, int n, const vecd &C_hat = {});

// Algorithm 2 for the arm: one step of p.dt, inputs outside, Cayley coupling.
transition_opts arm_transition(const arm_params &p = {});

// ── the state from positions (Appendix A.3) ─────────────────────────────────────────────────────

// Each canonical block's configuration coordinates (its first n state indices), in block order:
// what a joint encoder measures.
std::vector<int> position_channels(const composite &s);

// p = M(q) qdot block by block (the diagonal-mass canonicalizer); positions and velocities are in
// position_channels' order. Blocks with no configuration coordinates take a zero state.
vecd canonicalize(const composite &s, const vecd &q, const vecd &qdot);

enum class observer_kind {
  // Eq. 65 without the learned residual: qdot at the last frame is (q_t - q_{t-1}) / dt, then
  // canonicalize. phast adds a temporal convolutional network's correction (Eq. 66), which is not
  // ported; window_fit takes its place.
  finite_difference,
  // The window's start fit through the frozen transition to every observed frame (fit_history in
  // state space, query.h), then run to the last frame: the model's own estimate, no training.
  window_fit,
};

struct observer_options {
  observer_kind kind = observer_kind::window_fit;
  // window_fit's prior: the start's positions about the first frame, its momenta about zero.
  double position_scale = 0.05, momentum_scale = 3.0;
  double noise_floor = 0.002; // fit_history's weight floor
  int max_evals = 40;
};

// The latent state at the last of positions.size() frames (rows of position_channels values),
// with inputs[k] (input_dim) held between frames k and k + 1 (positions.size() - 1 rows).
vecd observe(const composite &s, const transition_opts &o, const std::vector<vecd> &positions,
             const std::vector<vecd> &inputs, const observer_options &obs = {});

// The takeover rollout (Eq. 67): from x, the positions after each of inputs.size() steps.
std::vector<vecd> takeover(const composite &s, const transition_opts &o, const vecd &x,
                           const std::vector<vecd> &inputs);

// ── the count-transfer study (Section 4.4, Table 10) ────────────────────────────────────────────

struct takeover_options {
  int context = 5;  // observed frames (L_h)
  int horizon = 50; // predicted steps (N_pred)
  int windows = 1;  // windows per trajectory, back to back from frame 0
  observer_options observer;
};

// The joint-position MSE of takeover predictions over every window of the trajectories (all of
// one joint count, the system's).
double takeover_mse(const composite &s, const transition_opts &o,
                    const std::vector<arm_trajectory> &data, const takeover_options &t);

// Fits the coupling of an arm of n_train joints to its trajectories: the skew entries of
// C_hat(n_train), by Levenberg-Marquardt on the takeover residuals (central differences). The
// window starts are observed with the current coupling and held through each fit, `rounds` times
// over. U is smax x smax with only its first n_train rows and columns set, so count_coupling(U,
// smax, s) re-instantiates the coupling at any s <= smax: entries beyond the training block are
// zero (they get no data), and the trained ones scale by sqrt(n_train / s).
struct coupling_fit_options {
  takeover_options takeover;
  int smax = 8;
  int rounds = 2;
  int max_evals = 30; // residual evaluations per round, besides the Jacobian's
  double jacobian_step = 1e-4;
  double ftol = 1e-10, xtol = 1e-10;
};

struct coupling_fit_result {
  vecd U; // smax x smax
  int smax = 0;
  double mse_start = 0; // the takeover MSE with no coupling
  double mse = 0;       // and with the fitted one
  int evals = 0;        // residual evaluations, besides the Jacobian's
};

coupling_fit_result fit_arm_coupling(law_ptr joint, int n_train,
                                     const std::vector<arm_trajectory> &data,
                                     const transition_opts &o, const coupling_fit_options &f = {});

// ── the Go2's legs ──────────────────────────────────────────────────────────────────────────────

enum class go2_leg { front_left, front_right, rear_left, rear_right };
const char *to_string(go2_leg leg);       // "FL", "FR", "RL", "RR", the Menagerie's prefixes
go2_leg go2_leg_of(const std::string &s); // throws std::invalid_argument

// The foot of a leg in the base frame: hip (abduction about x), thigh and calf (about y), from the
// Menagerie's go2.xml (unitree_go2, its "foot" geom's centre). Ports carry x, y and z.
serial_chain go2_foot(go2_leg leg);

// The diagonal of the leg's joint-space inertia at q (hip, thigh, calf; kg m^2), from the bodies'
// inertials in go2.xml and the joints' armature, the base held fixed.
vecd go2_leg_inertia(go2_leg leg, const vecd &q);

// A leg as one block: n = 3, mass the inertia's diagonal at q_ref (the home keyframe's 0, 0.9,
// -1.8 by default), the joints' viscous damping (go2.xml's 2 N m s / rad), no potential of its own
// (gravity and contact arrive through ports and inputs). Ports: the foot's x, y, z (force in,
// velocity out). Inputs: the three joint torques, then a force at the foot (x, y, z: the foot's
// load, say). Leapfrog.
struct go2_leg_options {
  vecd q_ref = {0.0, 0.9, -1.8};
  double damping = 2.0;
};
law_ptr go2_leg_law(go2_leg leg, const go2_leg_options &o = {});

// The Go2 as one floating base (floating.h): its base from go2.xml, the four legs (FL, FR, RL, RR,
// MuJoCo's body order) mounted at their hips, each leg's three links (hip, thigh, calf) and its
// joints' armature and damping (go2.xml's 0.01 kg m^2 and 2 N m s / rad), the feet as the ports
// (x, y, z each, world axes): the lowest point of each foot's sphere (go2.xml's 0.022 m), or its
// centre with foot_radius 0. State and inputs as floating.h lays them out; MuJoCo's qpos and qvel
// for the Go2 map onto it with floating_state.
//
// dry_friction adds go2.xml's frictionloss (0.2 N m on every joint) with MuJoCo's slope below the
// bound: (dmin / (1 - dmin)) B / invweight0 with solimpfriction's dmin 0.9 and B = 2 / (dmax
// timeconst) from solreffriction (0.02, 1) and dmax 0.95, invweight0 M^-1's diagonal at qpos0
// (33.1, 33.2 and 11.9 N m s / rad for hip, thigh and calf).
//
// body_contacts adds 42 body points (floating.h) where a fallen Go2 meets the floor, after the
// feet's 12 ports, in this order: the base box's 8 corners, the head cylinder as a sphere of its
// radius, the nose sphere; each hip's cylinder as 4 spheres of its half-length around its axis;
// each thigh's bar as 2 spheres at its ends; each calf's upper cylinder as spheres of its radius
// at its ends (go2_body_points has their names and geometry).
struct go2_body_options {
  double damping = 2.0, armature = 0.01;
  double foot_radius = 0.022;
  double gravity = 9.81;
  bool body_wrench = true, point_forces = true, generalized = false;
  bool dry_friction = false;
  double frictionloss = 0.2;
  bool body_contacts = false;
};
floating_spec go2_body_spec(const go2_body_options &o = {});
std::shared_ptr<const floating_law> go2_body_law(const go2_body_options &o = {});

// The body points body_contacts adds, with each one's MuJoCo body (for its invweight0).
std::vector<body_point> go2_body_points();

// The Go2's state at MuJoCo's qpos0 (the base at the origin, unturned; every joint at 0), where
// MuJoCo computes its invweight0.
vecd go2_qpos0(const floating_law &go2);

// ── contact ─────────────────────────────────────────────────────────────────────────────────────

// Compliant contact on a normal port (an attachment point's z): adds a contact_law block of the
// stiffness (its state the compression, s = ground height - foot height while touching), pairs it
// with port `port` of block `block` so ds/dt = -(the port's velocity), and puts a Hunt-Crossley
// damper of coefficient `damping` x [s]_+ on that port. Returns the contact block. The contact's
// state is the caller's to set at the start.
int attach_contact(composite &s, int block, int port, double stiffness, double damping,
                   std::string name = {});

// A soft contact as MuJoCo's behaves (MuJoCo's documentation, "Solver parameters"): one coordinate
// s, the compression, with the force f(s) = k r d(r)^2 / (1 - d(r)) for r = s - offset > 0 (0
// below), d MuJoCo's impedance of r (solimp: dmin, dmax, width, midpoint, power; MuJoCo clips dmin,
// dmax and midpoint to [1e-4, 0.9999] before drawing the curve, and holds it flat at the mean of
// dmin and dmax when they meet or the width is below 1e-15, and so does this law) and H = the
// integral of f.
//
// Why that law: a MuJoCo constraint row asks for the acceleration a_ref = -B v - K d r and is
// regularized by R = (1 - d) / d A, with A the contact's inverse apparent mass (MuJoCo takes it
// from the bodies' invweight0 at qpos0: floating_law::mobility). At rest that gives the force
// d^2 / (1 - d) K r / A, which is this law with k = K / A; its damping is d / (1 - d) B / A, the
// same impedance's d / (1 - d) times B / A. So the law's gate (block_law::gate, which the dampers
// on its port read) is d(r) / (1 - d(r)): a damper of coefficient B / A on the normal port, and a
// friction of impratio times that on the tangential ones (composite::connect_friction), damp as
// MuJoCo's do. Measured on MuJoCo 4.0's standing Go2, the law gives each foot's force to 0.05%.
// MuJoCo's rows also carry an inerter (an apparent mass 1 / R on the contact's normal and
// friction), which is not a stored energy in MuJoCo's own books and is not modelled here.
struct soft_contact_spec {
  double stiffness = 0.0, offset = 0.0;
  double dmin = 0.9, dmax = 0.95, width = 0.001, midpoint = 0.5, power = 2.0; // MuJoCo's defaults
};

class soft_contact_law final : public block_law {
public:
  explicit soft_contact_law(soft_contact_spec s); // throws std::invalid_argument
  const soft_contact_spec &spec() const { return s_; }
  double impedance(double r) const; // d(r)
  double force(double s) const;     // f(s)
  double force_at(double r) const;  // f at r = s - offset > 0
  // f'(s), d(gate)/ds and the gate at s.
  void derivatives(double s, double &df, double &gate, double &dgate) const;

  std::string kind() const override { return "soft_contact"; }
  int state_dim() const override { return 1; }
  int port_dim() const override { return 1; }
  int input_dim() const override { return 0; }
  double energy(const double *x) const override;
  void effort(const double *x, double *e) const override { e[0] = force(x[0]); }
  void structure(const double *, double *J, double *R) const override {
    J[0] = 0.0;
    R[0] = 0.0;
  }
  void port_map(const double *, double *B) const override { B[0] = 1.0; }
  void input_map(const double *, double *) const override {}
  void damp(double, double *) const override {}
  int conserve(double, double *, const solve_opts &) const override { return 0; }
  double gate(const double *x) const override;
  std::unique_ptr<frozen_block> freeze(const double *x) const override;

private:
  soft_contact_spec s_;
  double lo_ = 0.0, hi_ = 0.0, mid_ = 0.5; // dmin, dmax and midpoint, clipped as MuJoCo clips them
  bool flat_ = false;                      // d constant at (lo_ + hi_) / 2
};

// A contact on flat ground through ports x, y and z (first_port, + 1, + 2: world axes, a floating
// base's foot or body point): a soft contact on z with its damper there, and friction on x and y in
// the cone |f_t| <= mu f_n (composite::connect_friction), all gated by the contact. The damper is
// unilateral (composite::connect_damper): leaving the floor, it never pulls harder than the
// contact pushes, so the normal force stays >= 0 as MuJoCo's does. Returns the
// contact block; its state (the compression: the ground's height less the port's) is the caller's
// to set at the start. A point that does not touch carries no force.
struct foot_contact_options {
  soft_contact_spec contact;
  double damping = 0.0;  // the normal damper's coefficient (N s / m per unit gate)
  double friction = 0.0; // the friction's (N s / m per unit gate; MuJoCo's: impratio x damping)
  double mu = 1.0;       // the cone
};
int attach_foot(composite &s, int block, int first_port, const foot_contact_options &o,
                std::string name = {});

// MuJoCo's soft contact of a geom with the floor, as foot_contact_options: the pair's solref
// (timeconst, dampratio), solimp, margin (the two geoms' summed), the scene's impratio and the
// pair's sliding friction, and A, the contact's inverse apparent mass (the sum of the two bodies'
// invweight0; the floor's is 0). k = K / A and damping = B / A, with K = 1 / (dmax^2 timeconst^2
// dampratio^2) and B = 2 / (dmax timeconst) (dmax clipped as MuJoCo clips it), offset = -margin
// (the force starts within the margin), friction = impratio x damping, mu = friction. timeconst
// is the caller's to hold above twice MuJoCo's step (MuJoCo's refsafe).
struct mujoco_contact_params {
  double timeconst = 0.02, dampratio = 1.0;
  double dmin = 0.9, dmax = 0.95, width = 0.001, midpoint = 0.5, power = 2.0;
  double margin = 0.0, impratio = 1.0, friction = 1.0;
};
foot_contact_options mujoco_contact(const mujoco_contact_params &p, double inverse_mass);

// The Go2's foot on MuJoCo's floor (go2.xml's feet: solimp 0.015 1 0.022, solref's defaults,
// margin 0.001, friction 0.8; the scene's impratio 100), A the calf's invweight0 computed from the
// floating Go2 at qpos0 (1.7667 front, 1.7732 rear).
foot_contact_options go2_foot_contact(go2_leg leg);
// The same for the given Go2 (its calf's invweight0, which its armature changes).
foot_contact_options go2_foot_contact(const floating_law &go2, go2_leg leg);

// The floor's contact for body point k of a Go2 with body_contacts (MuJoCo's: every non-foot geom
// against the floor takes the floor's friction 1 and the default solimp and solref, margin 0.001,
// impratio 100), A that point's body's invweight0 from `go2` at qpos0.
foot_contact_options go2_body_contact(const floating_law &go2, int k);

// The floating Go2 (go2_body_law) on MuJoCo's floor, as the push study models it: block "go2", then
// each foot's contact (attach_foot with go2_foot_contact: blocks "FL", "FR", "RL", "RR"), then each
// body point's (go2_body_contact, named as the points), none without body_contacts. It writes to
// and reads from cvc-ph-system/1 (system_json) like any composite.
composite go2_on_ground(std::shared_ptr<const floating_law> go2);
// Its state for MuJoCo's qpos and qvel: the floating base's (floating_state), then each contact's
// compression, the floor (z = 0) less the height of the point whose z port it pairs with. Any
// composite of that shape works, in any block order (a file's): a floating base at block 0 and
// soft contacts, each paired with exactly one of its z ports as attach_foot pairs them. Anything
// else throws std::invalid_argument.
vecd go2_on_ground_state(const composite &s, const vecd &qpos, const vecd &qvel);

} // namespace ph
} // namespace cvc

#endif
