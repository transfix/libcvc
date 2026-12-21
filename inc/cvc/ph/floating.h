/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph floating base: a free rigid body carrying limbs of revolute joints, as one exact
// port-Hamiltonian block (C-PHAST, Phase 6 of docs/roadmap/PH-COMPOSE-ROADMAP.md;
// docs/PH_COMPOSE.md, "Floating base").
//
// Why one block. A leg's kinetic energy depends on the body's velocity as well as its own joints'
// (a foot moves when the body does), so the energy of a body with legs does not split into a body
// term and leg terms. The paper says as much (its assumption A5, and Appendix A.1.2: "this does
// not prevent summing physical body energies; those energies can depend on several joints"). The
// floating base is that sum: one block whose energy is the sum of its bodies' energies, assembled
// from a free body and its limbs joined at their mounts. Everything else attaches to it through
// ports: contact, loads and pushes at the limbs' end points (C-PHAST's attachment-point ports, Eq.
// 49), joint torques and a wrench on the body as inputs.
//
// The state, x (13 + 2 n values for n joints in all):
//
//   r (3)       the body frame's origin, world
//   quat (4)    its rotation, world from body, (w, x, y, z); any nonzero scale (it is normalized
//               where it is read)
//   q (n)       the joint angles, limb by limb
//   mu (6 + n)  the momenta conjugate to the body's twist and the joint rates: the whole system's
//               linear and angular momentum (about the body origin) in body axes, then one per
//               joint. mu = M(q) v with v = (v_b, w_b, qdot), the body's velocity and angular
//               velocity in body axes, and M(q) the (6 + n)-square joint-space inertia (the
//               bodies' spatial inertias and the joints' armature).
//
// The energy is H = 1/2 mu . M(q)^-1 mu + g sum_k m_k z_k (every body's centre of mass). The
// structure is the Hamel form of a body on SE(3) carrying joints (a reduced Lie-Poisson bracket):
//
//   dr/dt = R v_b,  dquat/dt = 1/2 quat (x) (0, w_b),  dq/dt = qdot,
//   dP/dt = P x w_b + F,  dL/dt = L x w_b + P x v_b + T,  dp_j/dt = dT/dq_j - dV/dq_j - D_j qdot_j
//
// (P, L the body part of mu; F, T the forces and torques on it in body axes). It is skew, so the
// power balance of compose.h holds as for any block; R is the joints' viscous damping. This is
// the same motion as MuJoCo's free joint (ph_floating_test checks M(q), the accelerations and
// rollouts against MuJoCo's own for the Go2).
//
// Ports: each limb's end point (its chain's `point`, or the lowest point of a foot of the limb's
// radius about it), the chain's components of it in world axes:
// force in, velocity out, collocated (B = [0; J_point^T], zero in the configuration rows, so
// Algorithm 2's Cayley coupling and attach_contact work on it as on a fixed leg's foot).
//
// Inputs, in this order: the joint torques (n); when `body_wrench`, a force at the body's centre
// of mass and a torque, world axes (6, MuJoCo's xfrc_applied); when `point_forces`, a force at
// each limb's end point, world axes (3 per limb); when `generalized`, a generalized force in
// MuJoCo's free-joint coordinates (6 + n: the linear part in world axes, the angular in body
// axes, then the joints), e.g. MuJoCo's own constraint forces played back.
//
// The local split maps: kick (the inputs at the start state), damp (the joints' damping by the
// Cayley step with q frozen), conserve (the implicit midpoint of the lossless field by Picard
// iteration; it keeps |quat| to the solve's tolerance).

#ifndef __CVC_PH_FLOATING_H__
#define __CVC_PH_FLOATING_H__

#include <array>
#include <cvc/ph/compose.h>
#include <string>
#include <vector>

namespace cvc {
namespace ph {

// A rigid body's inertial, as MJCF writes it: mass, centre of mass and principal axes (a w, x, y,
// z quaternion) in the body's frame, and the principal moments (kg m^2).
struct rigid_inertial {
  double mass = 0.0;
  std::array<double, 3> com{};
  std::array<double, 4> quat{1.0, 0.0, 0.0, 0.0};
  std::array<double, 3> diag{};
};

// A limb: a serial_chain of revolute joints on the body (its first offset is the mount in the body
// frame; compose.h), each joint carrying one link whose inertial is in that joint's frame. Its end
// point (chain.point, in the last joint's frame) carries its port. With a radius, the end point is
// a sphere's centre (a foot) and the port is the sphere's lowest point, `radius` below the centre
// along world -z: the point of the last link that touches flat ground, whose velocity is the
// centre's plus the link's spin crossed into it. A foot that rolls then moves its port only as far
// as it slides, as a contact on that point should see it.
struct limb_spec {
  std::string name;
  serial_chain chain;
  std::vector<rigid_inertial> links; // one per joint
  vecd armature, damping;            // one per joint (kg m^2, N m s / rad); empty: zeros
  double radius = 0.0;               // m
};

struct floating_spec {
  rigid_inertial body;
  std::vector<limb_spec> limbs;
  double gravity = 9.81; // m/s^2, along world -z
  bool body_wrench = true, point_forces = true, generalized = false;
};

class floating_law final : public block_law {
public:
  explicit floating_law(floating_spec s); // throws std::invalid_argument
  const floating_spec &spec() const { return s_; }

  int joints() const { return nj_; }
  int dofs() const { return 6 + nj_; } // MuJoCo's nv
  int limbs() const { return static_cast<int>(s_.limbs.size()); }
  int joint_offset(int limb) const { return first_.at(limb); } // its first joint
  double total_mass() const { return mass_; }
  // Where the pieces of x are.
  static constexpr int position = 0, rotation = 3, angles = 7;
  int momenta() const { return 7 + nj_; }
  // Where the input groups start (-1 when the spec leaves the group out).
  int torque_inputs() const { return 0; }
  int wrench_inputs() const { return wrench_in_; }
  int point_inputs() const { return point_in_; }
  int generalized_inputs() const { return general_in_; }

  std::string kind() const override { return "floating"; }
  int state_dim() const override { return 13 + 2 * nj_; }
  int port_dim() const override { return ports_; }
  int input_dim() const override { return inputs_; }
  double energy(const double *x) const override;
  void effort(const double *x, double *e) const override;
  void structure(const double *x, double *J, double *R) const override;
  void port_map(const double *x, double *B) const override;
  void input_map(const double *x, double *G) const override;
  void damp(double tau, double *x) const override;
  int conserve(double tau, double *x, const solve_opts &o) const override;

  // M(q) (dofs() square, row-major) from x's joint angles.
  void mass_matrix(const double *x, double *M) const;
  // v = M^-1 mu (dofs()), and mu = M v written into x's momenta.
  void velocity(const double *x, double *v) const;
  void set_velocity(double *x, const double *v) const;
  // The kinetic and potential energies.
  double kinetic(const double *x) const;
  double potential(const double *x) const;
  // dv/dt (dofs(), body axes for the body's part) under the block's own field and inputs u (no
  // ports): M^-1 (dmu/dt - dM/dt v), dM/dt exact (forward-mode).
  void acceleration(const double *x, const double *u, double *a) const;
  // Limb l's port point (world: its end point, or its foot's lowest point) and the system's
  // centre of mass (world).
  std::array<double, 3> point(const double *x, int limb) const;
  std::array<double, 3> centre_of_mass(const double *x) const;
  // The joint origins (world), one per joint: for drawing.
  std::vector<std::array<double, 3>> joint_positions(const double *x) const;

private:
  floating_spec s_;
  int nj_ = 0, ports_ = 0, inputs_ = 0;
  int wrench_in_ = -1, point_in_ = -1, general_in_ = -1;
  double mass_ = 0.0;
  std::vector<int> first_; // each limb's first joint
  // The body's spatial inertia about its origin and each link's rotational inertia about its
  // centre in its joint's frame (row-major), from the spec.
  std::array<double, 36> body_inertia_{};
  std::vector<std::array<double, 9>> link_inertia_;
};

// ── MuJoCo's free-joint coordinates ─────────────────────────────────────────────────────────────
// qpos = (r, quat, q), qvel = (the origin's velocity in world axes, the angular velocity in body
// axes, qdot), with the joints in the limbs' order (a Menagerie robot's body tree order).

vecd floating_state(const floating_law &L, const vecd &qpos, const vecd &qvel);
void floating_coordinates(const floating_law &L, const double *x, vecd &qpos, vecd &qvel);
// dv/dt (acceleration()) as MuJoCo's qacc: the linear part is d/dt of the world velocity.
vecd floating_qacc(const floating_law &L, const double *x, const double *u);

} // namespace ph
} // namespace cvc

#endif
