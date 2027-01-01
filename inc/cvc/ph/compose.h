/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph composition: port-Hamiltonian components joined by power-preserving ports. The method is
// C-PHAST, by Shubham Bhardwaj and Chandrajit Bajaj (UT Austin, CVC); the port-Hamiltonian
// interconnection it builds on is classical (van der Schaft and Jeltsema, "Port-Hamiltonian
// Systems Theory: An Introductory Overview", 2014). docs/PH_COMPOSE.md describes the API.
//
// A component (block_law) has a state x, a stored energy H, a lossless structure J = -J^T, a
// dissipation R = R^T >= 0, coupling ports B and external inputs G:
//
// clang-format off
//   dx/dt = (J - R) e + B u_hat + G u,    e = grad H,    y_hat = B^T e
// clang-format on
//
// A system stacks components and pairs their coupling ports by a skew matrix C = -C^T (the
// pairing): u_hat = -C y_hat. Its blocks C_ij may be rectangular and C_ii = 0. The composed field
// is
//
// clang-format off
//   dx/dt = (J_hat - B_hat C B_hat^T - R_hat) grad H_total + G_hat u
// clang-format on
//
// with block-diagonal stacks, H_total the sum of the component energies. The pairing does no net
// work, sum_i u_hat_i . y_hat_i = -y_hat . C y_hat = 0, so
//
//   dH_total/dt = -e . R_hat e + e . G_hat u        (loss, then the external ports' power)
//
// The numerical transition is a split step: per substep d = dt / substeps,
//
//   x <- E_{d/2}(x),  each block x_i <- LocalStep_d(x_i, u_i),  x <- E_{d/2}(x)
//
// where E_tau advances only the coupling field f_c = -B_hat C B_hat^T grad H, by explicit Euler
// (x + tau f_c(x)) or explicit midpoint (x + tau f_c(x + tau/2 f_c(x))), and LocalStep is
// kick tau/2, damp tau/2, conserve tau, damp tau/2, kick tau/2 over each of its own nsub substeps
// (kick: the input field G u; damp: -R grad H; conserve: J grad H by implicit midpoint or
// leapfrog). Euler coupling makes the step first order, midpoint coupling second order. Neither
// conserves energy exactly: each step's books (step_books, the trapezoid rule) carry a residual of
// the integrator's own error, O(dt^2) per step with Euler coupling and O(dt^3) with midpoint.
// step_rk4 and step_implicit_midpoint integrate the whole field instead, as references.
//
// Laws are immutable and shared (std::shared_ptr<const block_law>); a system is a value the
// caller owns (a composite). Nothing here is process-global.

#ifndef __CVC_PH_COMPOSE_H__
#define __CVC_PH_COMPOSE_H__

#include <array>
#include <cvc/nav/detail/dyn_bike.h> // dyn_ph_books: the energy books every libcvc plant keeps
#include <iosfwd>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
namespace ph {

using vecd = std::vector<double>;

// One step's energy books, in the plants' record: dH = supplied - dissipated + residual (floor,
// grade and limiter are zero here). supplied is the external ports' work, dissipated the loss,
// both by the trapezoid rule; residual is what the integrator added or removed.
using books = cvc::nav::diff::dyn_ph_books<double>;

// The implicit solves: Picard iteration from an explicit-Euler start, stopping when every
// coordinate moves by less than tol, or after max_iter iterations (returning the last iterate
// without an error).
struct solve_opts {
  int max_iter = 10;
  double tol = 1e-6;
};

// A block as the coupling step sees it at a frozen configuration (block_law::freeze). Algorithm
// 2's port subflow moves momenta and port-integrated states and never a mechanical block's
// configuration; a law whose port and input maps depend only on coordinates the subflow holds
// gives this view, and the coupling step then solves its implicit midpoint on the active
// coordinates alone, with the maps evaluated once and an analytic Jacobian.
class frozen_block {
public:
  virtual ~frozen_block() = default;
  // The coordinates the subflow moves (local indices, ascending): the rows of B and G that are
  // not zero.
  std::vector<int> active;
  // B (n x ports) and G (n x inputs) at the frozen configuration, row-major.
  vecd B, G;
  // The effort is linear on the active coordinates (a constant Jacobian: the floating base's
  // M^-1 mu at frozen q), so the coupling step evaluates its Jacobian once.
  bool linear = false;
  // The effort at x (only the active entries of e need be right, and only x's active entries
  // differ from the frozen state's) and, when de is non-null, its Jacobian on the active
  // coordinates (|active| x |active|, row-major: de[a][b] = d e_active[a] / d x_active[b]).
  virtual void effort(const double *x, double *e, double *de) const = 0;
  // The block's gate (block_law::gate) at x, and its gradient on the active coordinates when dg is
  // non-null. The default is the law's [x_0]_+ when 0 is active.
  virtual double gate(const double *x, double *dg) const;
};

// A component law. Matrices are row-major: J and R are n x n, B is n x ports, G is n x inputs.
class block_law {
public:
  virtual ~block_law() = default;

  virtual std::string kind() const = 0;
  virtual int state_dim() const = 0;
  virtual int port_dim() const = 0;
  virtual int input_dim() const = 0;

  virtual double energy(const double *x) const = 0;
  virtual void effort(const double *x, double *e) const = 0;
  virtual void structure(const double *x, double *J, double *R) const = 0;
  virtual void port_map(const double *x, double *B) const = 0;
  virtual void input_map(const double *x, double *G) const = 0;

  // The local split maps, each advancing x in place over a duration tau.
  // kick: the input field, x += tau G(x) u (u held).
  virtual void kick(double tau, const double *u, double *x) const;
  // damp: the dissipative field -R grad H.
  virtual void damp(double tau, double *x) const = 0;
  // conserve: the lossless field J grad H; returns the Picard iterations used (0 if explicit).
  virtual int conserve(double tau, double *x, const solve_opts &o) const = 0;

  // LocalStep over dt in nsub substeps; returns the largest Picard count. With supplied and
  // dissipated, adds each kick's energy change to *supplied and each damping stage's loss to
  // *dissipated: what the stages applied.
  int local_step(double dt, int nsub, const double *u, double *x, const solve_opts &o) const;
  int local_step(double dt, int nsub, const double *u, double *x, const solve_opts &o,
                 double *supplied, double *dissipated) const;

  // The block at the frozen configuration x, for the coupling step (frozen_block), or null (the
  // default): the coupling step then re-evaluates the law throughout.
  virtual std::unique_ptr<frozen_block> freeze(const double *x) const;

  // How far a damper this block gates is engaged at x (composite::connect_damper): its coefficient
  // is c gate(x). [x_0]_+ by default, a contact's compression (Hunt-Crossley damping).
  virtual double gate(const double *x) const;
};

using law_ptr = std::shared_ptr<const block_law>;

// ── linear_law: H = 1/2 x^T Q x with constant J, R, B, G ────────────────────────────────────────
// A transmission line (Q = 1/L, J = 0, R = R_line, B = 1), a linear DGU, or any other
// linear-quadratic component. damp is the trapezoid (Cayley) step of x' = -R Q x and conserve the
// implicit midpoint of x' = J Q x, both exact solves of linear maps.
struct linear_spec {
  int n = 0, ports = 0, inputs = 0;
  vecd Q, J, R, B, G; // Q, J, R: n x n; B: n x ports; G: n x inputs (row-major)
};

class linear_law final : public block_law {
public:
  explicit linear_law(linear_spec s); // throws std::invalid_argument on a malformed spec
  const linear_spec &spec() const { return s_; }

  std::string kind() const override { return "linear"; }
  int state_dim() const override { return s_.n; }
  int port_dim() const override { return s_.ports; }
  int input_dim() const override { return s_.inputs; }
  double energy(const double *x) const override;
  void effort(const double *x, double *e) const override;
  void structure(const double *x, double *J, double *R) const override;
  void port_map(const double *x, double *B) const override;
  void input_map(const double *x, double *G) const override;
  void damp(double tau, double *x) const override;
  int conserve(double tau, double *x, const solve_opts &o) const override;
  std::unique_ptr<frozen_block> freeze(const double *x) const override; // its maps are constant

private:
  linear_spec s_;
};

// ── canonical_law: the canonical mechanical form
// ────────────────────────────────────────────────────── x = (q, p) in R^n x R^n, H = V(q) + 1/2 p
// . M(q)^-1 p, J = [[0, I], [-I, 0]], R = diag(0, D(q)):
//
//   V(q) = 1/2 (q - c) . K (q - c) + v_scale v_net(q) + sum_i C(q_i)
//   M(q) = diag(mass)        or diag(softplus(m_net(q)) + m_min)
//   D(q) = diag(damping)     or diag(softplus(d_net(q)) + d_min)
//
// An electrical DGU (distributed generation unit) is n = 1 with q the capacitor charge, p the
// inductor flux, V its capacitor energy, M its inductance and D its resistance: the efforts are the
// capacitor voltage dH/dq and the inductor current dH/dp. damp is p_j <- (1 - c D_j/M_j) / (1 + c
// D_j/M_j) p_j with c = tau / 2 and q frozen (the scalar Cayley step); conserve is implicit
// midpoint solved by Picard iteration (the full gradients, so M may depend on q) or, when M is
// constant, leapfrog (kick-drift-kick).

enum class activation { identity, silu, tanh, softplus, sigmoid };

struct dense_layer {
  int in = 0, out = 0;
  vecd W, b; // W: out x in, row-major
  activation act = activation::identity;
};

// A small multilayer perceptron with its input Jacobian.
struct mlp {
  std::vector<dense_layer> layers;
  bool empty() const { return layers.empty(); }
  int in_dim() const { return layers.empty() ? 0 : layers.front().in; }
  int out_dim() const { return layers.empty() ? 0 : layers.back().out; }
  // y = net(x); jac (out x in, row-major) when non-null.
  void eval(const double *x, double *y, double *jac = nullptr) const;
};

enum class conservative_scheme { implicit_midpoint, leapfrog };

// A point carried by a chain of revolute joints, one per configuration coordinate: joint i sits at
// offset[i] in joint i-1's frame (the block's base frame for i = 0) and turns its frame by q_i
// about axis[i], a unit vector in that frame. The point sits at `point` in the last joint's frame.
// At q = 0 every frame is aligned with the base: MuJoCo's body tree for a hinge chain without body
// rotations (the Go2's legs, a planar arm).
//
// Its position r(q) and Jacobian dr/dq make the collocated port of C-PHAST's attachment maps
// (Eq. 49): a force F at the point enters as the generalized force (dr/dq)^T F, and the port's
// output is the point's velocity (dr/dq) qdot, so F . rdot = tau . qdot. `components` picks which
// of the point's x, y, z the port carries.
struct serial_chain {
  std::vector<std::array<double, 3>> offset, axis; // one per joint
  std::array<double, 3> point{};
  std::vector<int> components{0, 1, 2};
  int joints() const { return static_cast<int>(offset.size()); }
  // r (3) and, when jac is non-null, dr/dq (3 x joints(), row-major) at q.
  void eval(const double *q, double *r, double *jac = nullptr) const;
};

struct canonical_spec {
  int n = 1;
  vecd K, center; // n x n stiffness (symmetric) and its centre; empty K is no quadratic term
  // A pendulum's gravity per coordinate: V += sum_i cosine[i] (1 - cos q_i). Empty is none.
  vecd cosine;
  // A capacitor curve, the same for every coordinate: charge q = sum_j capacitor[j] v^j as a
  // function of the effort v (an odd polynomial: capacitor[1] > 0, odd entries >= 0, even entries
  // 0). Its energy C(q) = sum_j capacitor[j] j / (j + 1) v^(j + 1) has dC/dq = v, found from q by
  // Newton. Empty is none. A linear capacitor of capacitance c is {0, c}: C(q) = q^2 / (2 c).
  vecd capacitor;
  double v_scale = 1.0;
  mlp v_net; // R^n -> R; empty is none
  vecd mass; // n constants, used when m_net is empty
  mlp m_net; // R^n -> R^n
  double m_min = 0.0;
  vecd damping; // n constants (empty: no damping), used when d_net is empty
  mlp d_net;    // R^n -> R^n
  double d_min = 0.0;
  int ports = 0, inputs = 0;
  vecd B, G; // 2n x ports, 2n x inputs (row-major; rows q_1..q_n then p_1..p_n)
  // State-dependent ports and inputs at attachment points (each chain has n joints): every point
  // adds one column per component after B's (or G's), zero in the q rows and (dr/dq)^T in the p
  // rows. port_dim() is ports plus the port points' components, input_dim() likewise.
  std::vector<serial_chain> port_points, input_points;
  conservative_scheme scheme = conservative_scheme::implicit_midpoint;
};

class canonical_law final : public block_law {
public:
  explicit canonical_law(canonical_spec s); // throws std::invalid_argument
  const canonical_spec &spec() const { return s_; }

  std::string kind() const override { return "canonical"; }
  int state_dim() const override { return 2 * s_.n; }
  int port_dim() const override { return port_dim_; }
  int input_dim() const override { return input_dim_; }
  double energy(const double *x) const override;
  void effort(const double *x, double *e) const override;
  void structure(const double *x, double *J, double *R) const override;
  void port_map(const double *x, double *B) const override;
  void input_map(const double *x, double *G) const override;
  void damp(double tau, double *x) const override;
  int conserve(double tau, double *x, const solve_opts &o) const override;

  // The capacitor curve's effort for one coordinate's charge: v with q = sum_j capacitor[j] v^j.
  double capacitor_voltage(double q) const;

  // A frozen view when its maps hold still in the port subflow: constant B and G (no attachment
  // points), or attachment points with B and G zero in the q rows (momentum ports at frozen q).
  std::unique_ptr<frozen_block> freeze(const double *x) const override;

  // The pieces at q (n each): V, its gradient, the diagonal of M and of D.
  double potential(const double *q, double *grad = nullptr) const;
  void mass(const double *q, double *m,
            double *dm = nullptr) const; // dm: n x n, dm[j][i] = dM_j/dq_i
  void damping(const double *q, double *d) const;

private:
  canonical_spec s_;
  int port_dim_ = 0, input_dim_ = 0;
  // Fills the point columns of a 2n x cols map (row-major) from column `first` on.
  void point_columns(const std::vector<serial_chain> &points, const double *q, int cols, int first,
                     double *M) const;
};

// ── contact_law: a compliant one-sided contact ──────────────────────────────────────────────────
// One coordinate s, the compression (touching when s > 0), with H = k/2 [s]_+^2, J = R = 0 and one
// port (B = 1): its output is the contact force k [s]_+, its input the compression rate. Paired
// with an attachment point's normal velocity, connect(foot, port, contact, 0, -1) gives
// ds/dt = -v and the foot the force +k [s]_+ along the normal. It is the storage of a penalty
// contact; its loss is a damper on the foot's port gated by s (composite::connect_damper), since a
// damper on the relative velocity has no storage of its own. attach_contact (mechanical.h) does
// both. Like any port-integrated state, s follows the geometry only as well as the integrator does.
class contact_law final : public block_law {
public:
  explicit contact_law(double stiffness); // throws std::invalid_argument unless stiffness > 0
  double stiffness() const { return k_; }

  std::string kind() const override { return "contact"; }
  int state_dim() const override { return 1; }
  int port_dim() const override { return 1; }
  int input_dim() const override { return 0; }
  double energy(const double *x) const override;
  void effort(const double *x, double *e) const override;
  void structure(const double *x, double *J, double *R) const override;
  void port_map(const double *x, double *B) const override;
  void input_map(const double *, double *) const override {}
  void damp(double, double *) const override {}
  int conserve(double, double *, const solve_opts &) const override { return 0; }
  std::unique_ptr<frozen_block> freeze(const double *x) const override;

private:
  double k_;
};

// A frozen view of any law whose B and G do not depend on the coordinates where they are not zero
// (they are evaluated once, at x): the effort from the law, its Jacobian by central differences.
// Laws use it from block_law::freeze when that holds.
std::unique_ptr<frozen_block> freeze_generic(const block_law &law, const double *x);

// ── composite: components and their pairing
// ───────────────────────────────────────────────────────

struct power_terms {
  double stored = 0;   // H_total
  double loss = 0;     // e . R_hat e plus the dampers' and frictions' work against y, >= 0
  double external = 0; // e . G_hat u, the power the external inputs supply
  double internal = 0; // -y_hat . C y_hat, the pairing's power: zero for a skew pairing
};

// A damper on one port (composite::connect_damper).
struct port_damper {
  int port = 0;  // the composite's port index
  double c = 0;  // >= 0
  int gate = -1; // a block that gates it (c times the block's gate(): c [s]_+ for a contact), or -1
  bool unilateral = false; // its pull held to the contact's push on the port (connect_damper)
};

// Friction on a pair of ports in a cone (composite::connect_friction).
struct port_friction {
  int px = 0, py = 0; // the composite's port indices: the two tangential velocities
  double c = 0;       // the damping per unit gate (>= 0)
  double mu = 0;      // the cone: |force| <= mu f_n
  int gate = 0;       // the contact that gates it and carries f_n (its effort[0])
};

class composite {
public:
  // Adds a component; returns its index. Names are optional but must be unique when given.
  int add_block(law_ptr law, std::string name = {});

  // Pairs port a of block i with port b of block j by coefficient c: C(i.a, j.b) += c and
  // C(j.b, i.a) -= c, so u_hat_i[a] gets -c y_hat_j[b] and u_hat_j[b] gets +c y_hat_i[a].
  void connect(int i, int a, int j, int b, double c = 1.0);
  // An electrical network: buses[k]'s port bus_port pairs with lines[l]'s
  // port line_port through the incidence matrix A (buses x lines, row-major; -1 at a line's sending
  // bus, +1 at its receiving bus), so that dq_bus += A i_line and dphi_line -= A^T v_bus.
  void connect_incidence(const std::vector<int> &buses, int bus_port, const std::vector<int> &lines,
                         int line_port, const vecd &A);
  // A dense rule over repeated components (s x s, row-major): port `port` of blocks[a] pairs with
  // the same port of blocks[b] by (C - C^T)/2, the skew part of the matrix given.
  void connect_skew(const std::vector<int> &blocks, int port, const vecd &C);
  // A damper on port a of block i, a resistive termination: u_hat_i[a] -= c(x) y_hat_i[a], which
  // dissipates c(x) y_hat_i[a]^2. c(x) = c, or c times the gate's block_law::gate() when `gate`
  // names a block: c [s]_+ for a contact_law of compression s (Hunt-Crossley damping, zero at
  // touchdown).
  // unilateral: the gate must be a contact (its first port carries its first effort, the normal
  // force f_n, as contact_law's and soft_contact_law's do) and its first port already paired with
  // this one (as attach_contact and attach_foot pair them). The contact pushes the port with
  // sigma f_n, sigma = -C(port, the gate's port 0), and the damper's force against that push, when
  // the port separates, is held to |sigma| f_n. The spring and the damper together then never
  // pull the port back, as MuJoCo's contact normal force (>= 0) never does. The damper's loss is
  // minus its force times y_hat: c(x) y_hat^2, or |sigma| f_n |y_hat| while held. (A connect()
  // that cancels that pairing makes it a plain damper for good: its unilateral flag clears.)
  void connect_damper(int i, int a, double c, int gate = -1, bool unilateral = false);
  const std::vector<port_damper> &dampers() const { return dampers_; }
  // Friction on ports a and b of block i (two tangential velocities v at a contact), gated by the
  // contact block `gate`: the force on the ports is -c g v while that lies within the cone
  // |force| <= mu f_n, and -mu f_n v / |v| (sliding) once it would not, with g the contact's
  // gate() and f_n its normal force (its first effort). It dissipates the force times the speed.
  // MuJoCo's contact friction behaves this way: a soft velocity constraint (no position term, so
  // a sustained load creeps) bounded by its elliptic cone. mu may be +inf (no cone).
  void connect_friction(int i, int a, int b, double c, double mu, int gate);
  const std::vector<port_friction> &frictions() const { return frictions_; }

  int blocks() const { return static_cast<int>(laws_.size()); }
  const block_law &law(int i) const { return *laws_.at(i); }
  law_ptr law_ptr_at(int i) const { return laws_.at(i); }
  const std::string &name(int i) const { return names_.at(i); }
  int find(const std::string &name) const; // -1 when absent

  int state_dim() const { return nx_; }
  int input_dim() const { return nu_; }
  int port_dim() const { return ny_; }
  int state_offset(int i) const { return xoff_.at(i); }
  int input_offset(int i) const { return uoff_.at(i); }
  int port_offset(int i) const { return yoff_.at(i); }

  // The assembled pairing C (port_dim x port_dim, row-major). Skew by construction.
  const vecd &pairing() const { return C_; }

  double energy(const double *x) const;
  void effort(const double *x, double *e) const;
  void outputs(const double *x, double *y) const; // y_hat = B_hat^T e (port_dim)
  void field(const double *x, const double *u, double *dx) const;
  void coupling_field(const double *x, double *dx) const; // -B_hat C B_hat^T grad H
  power_terms powers(const double *x, const double *u) const;

  // The physical readout: every block's efforts in block order (state_dim values). For a DGU
  // these are its voltage and current, for a line its current.
  int readout_dim() const { return nx_; }
  void readout(const double *x, double *y) const { effort(x, y); }

private:
  std::vector<law_ptr> laws_;
  std::vector<std::string> names_;
  std::vector<int> xoff_, uoff_, yoff_;
  int nx_ = 0, nu_ = 0, ny_ = 0;
  vecd C_; // ny_ x ny_
  std::vector<port_damper> dampers_;
  std::vector<port_friction> frictions_;
  void grow_pairing(int new_ny);
};

// ── transitions ─────────────────────────────────────────────────────────────────────────────────

// The coupling half-step E_tau: explicit Euler, explicit midpoint, or implicit midpoint (cayley,
// x+ = x + tau f_c((x + x+)/2), by Newton with a central-difference Jacobian). For momentum ports
// (B zero in the q rows, as every mechanical port is) the coupling subflow holds q, is linear in
// p, and the implicit midpoint is the Cayley map of Algorithm 2 (Eq. 64): it keeps the
// frozen-position kinetic energy to the solve's rounding.
enum class coupling_scheme { euler, midpoint, cayley };
enum class step_scheme { split, rk4, implicit_midpoint };
// Where the input kicks sit in the split step. coupling_outside (phast's typed composition API):
// E_{d/2} o LocalStep_d o E_{d/2}, the kicks inside LocalStep. inputs_outside (Algorithm 2, the
// mechanical realization): K_{d/2} o E_{d/2} o LocalStep_d o E_{d/2} o K_{d/2}, every block's
// input kick around the coupling and a LocalStep without inputs. inputs_with_coupling: the port
// subflow, coupling and inputs together (f_c + G u), by E's scheme on either side of a LocalStep
// without inputs; the paper's remark after Algorithm 2 for forces the port subflow changes. A
// stiff coupling that balances an input (a contact carrying a load) needs it: split apart, the
// kick leaves a velocity inside each step that the coupling's damper dissipates unbooked, and the
// state creeps.
enum class split_order { coupling_outside, inputs_outside, inputs_with_coupling };

struct transition_opts {
  double dt = 0.01;
  int substeps = 2;       // repetitions of E_{d/2} o L_d o E_{d/2}, d = dt / substeps
  int local_substeps = 1; // LocalStep's nsub inside L_d
  coupling_scheme coupling = coupling_scheme::midpoint;
  step_scheme scheme = step_scheme::split;
  split_order order = split_order::coupling_outside;
  solve_opts solve;
  // The Cayley coupling step on frozen blocks (block_law::freeze) when every block gives one:
  // the same solve on the active coordinates with an analytic Jacobian. false re-evaluates every
  // law with a finite-difference Jacobian (the reference the fast path is checked against).
  bool frozen_coupling = true;
};

// A step's own books (step()'s ledger): what its stages applied, rather than a quadrature over its
// endpoints (step_books). supplied is each kick's energy change and, in a port subflow with the
// inputs, the inputs' power; block_loss each damping stage's energy loss; port_loss the port
// dampers' and frictions' loss. A coupling stage books its loss and its inputs' power at one point:
// the stage's endpoints' mean for Cayley (its own midpoint) and explicit midpoint (not that
// scheme's predicted midpoint), the start for Euler (that scheme's own point). With Cayley
// coupling and quadratic storage these are exactly what the stages did, so the residual is the
// conservative stages' error and the coupling's on non-quadratic storage (a soft contact). Euler's
// and explicit midpoint's books are first-order and endpoint-mean quadratures of their stages,
// and the residual carries their error too.
struct step_ledger {
  double dH = 0.0, supplied = 0.0, block_loss = 0.0, port_loss = 0.0;
  double residual() const { return dH - supplied + block_loss + port_loss; }
  books as_books() const; // dissipated = block_loss + port_loss
};

struct step_stats {
  int iterations = 0;      // the largest Picard count of the step
  bool converged = true;   // false when capped or unsolved_stages > 0
  bool capped = false;     // some Picard solve stopped at max_iter
  int unsolved_stages = 0; // the Cayley coupling stages left unsolved (coupling_step)
};

// Advances x (state_dim) by one step of opts.dt with u (input_dim) held. With a ledger, also its
// own books (step_ledger; rk4's are step_books', implicit_midpoint's step_books_midpoint's).
step_stats step(const composite &s, const transition_opts &opts, const double *u, double *x,
                step_ledger *ledger = nullptr);
// The coupling half-step E_tau alone; with u (input_dim), the port subflow f_c + G u. frozen: as
// transition_opts::frozen_coupling, and a stage the frozen solve leaves unsolved is solved again
// by the reference. False when cayley's implicit midpoint was not solved (Newton with a line
// search, then continuation in the stage's length, both short of 1e-10 of the state's scale); x
// then holds where the reference's first Newton attempt stopped (the continuation's attempts and,
// on the frozen path, the frozen solve's are discarded). step() reports that in
// step_stats::unsolved_stages and step_stats::converged.
bool coupling_step(const composite &s, coupling_scheme c, double tau, double *x,
                   const double *u = nullptr, bool frozen = true);
// Whole-field references.
void step_rk4(const composite &s, double dt, const double *u, double *x);
step_stats step_implicit_midpoint(const composite &s, double dt, const double *u, double *x,
                                  const solve_opts &o);

// A step's books from its endpoints, u held: supplied = dt/2 (P_ext(x0) + P_ext(x1)), dissipated =
// dt/2 (P_loss(x0) + P_loss(x1)), residual = dH - supplied + dissipated.
books step_books(const composite &s, double dt, const double *x0, const double *x1,
                 const double *u);
// The same books by the midpoint rule (the powers at (x0 + x1)/2). For a quadratic H, implicit
// midpoint balances them exactly: its residual is the solver's tolerance alone.
books step_books_midpoint(const composite &s, double dt, const double *x0, const double *x1,
                          const double *u);

struct rollout_result {
  std::vector<vecd> x; // steps + 1 states, x[0] the start
  std::vector<books> ledger;
  std::vector<step_stats> stats;
};

// Rolls out `steps` steps from x0. u holds one input row (input_dim, held throughout) or `steps`
// rows (row k held over step k).
rollout_result rollout(const composite &s, const transition_opts &opts, const vecd &x0,
                       const vecd &u, int steps);

// ── checks ──────────────────────────────────────────────────────────────────────────────────────

// The power balance at x, u: |e . f(x, u) - (external - loss)| and |internal|, each
// relative to the largest power term (at least 1).
struct balance_check {
  double rate_error = 0;     // dH/dt from the field against -loss + external
  double internal_error = 0; // the pairing's net power
  double skew_error = 0;     // max |C + C^T|
};
balance_check check_balance(const composite &s, const double *x, const double *u);

// ── states ──────────────────────────────────────────────────────────────────────────────────────

// The state whose efforts are e (state_dim values in block order, as readout() gives them: a DGU's
// voltage and current, a line's current), block by block, by Newton from x0 (zeros when empty)
// with a central-difference Jacobian. Each update is capped at `cap` in the infinity norm; it
// stops when every effort is within `tol`. The physical-to-storage map of a component model.
struct storage_result {
  vecd x;
  bool converged = false;
  int iterations = 0;    // the most any block took
  double residual = 0.0; // the largest |effort - e| at the end
};
storage_result storage_from_efforts(const composite &s, const vecd &e, const vecd &x0 = {},
                                    int max_iter = 30, double tol = 1e-9, double cap = 2.0);

// A candidate's start from the actual system's state: each candidate block whose name is a block
// of `now` keeps that block's state (their laws must have the same state size); every other
// block takes its state from `added`, by name. Throws std::invalid_argument for a block with
// neither, or a state of the wrong size.
vecd assign_state(const composite &now, const vecd &x_now, const composite &candidate,
                  const std::map<std::string, vecd> &added = {});

// check_balance's worst case over `samples` random states and inputs (normal, standard deviation
// `scale`, from `seed`).
struct balance_summary {
  int samples = 0;
  balance_check worst;
};
balance_summary check_balance_random(const composite &s, int samples, unsigned seed,
                                     double scale = 1.0);

// ── reports ─────────────────────────────────────────────────────────────────────────────────────

// The blocks (name, kind, state, ports, inputs, offsets) and the pairing's nonzero entries.
std::string describe(const composite &s);
// A rollout's summary: the start and end energies, the books' totals and worst residual, the
// solves, and the end state by block.
std::string describe(const composite &s, const transition_opts &o, const rollout_result &r);
// One row per state: t, every coordinate (<block>.<i>), H, then the step's books (empty on row 0).
void write_csv(std::ostream &out, const composite &s, const transition_opts &o,
               const rollout_result &r);

// ── files ───────────────────────────────────────────────────────────────────────────────────────
// "cvc-ph-law/1": {"format", "kind": "linear" | "canonical" | "contact" | "soft_contact" |
// "floating", ...}; "cvc-ph-system/1": {"format", "laws": {name: law}, "blocks": [{"name",
// "law"}], "couplings": [{"type": "pair" | "incidence" | "skew" | "damper" | "friction", ...}]}.
// The fields are in docs/PH_COMPOSE.md. Both throw std::runtime_error on a file they cannot read.

// The same formats written out: every law in full (numbers to 17 digits), each shared law once,
// the pairing as "pair" couplings (its upper triangle) and the dampers as "damper" couplings, so a
// file read back gives the same composite. A block without a name is written as "b<index>". Laws
// other than linear_law, canonical_law, contact_law, soft_contact_law (mechanical.h) and
// floating_law (floating.h) throw std::invalid_argument.
std::string law_json(const block_law &law);
std::string system_json(const composite &s);

law_ptr load_law(const std::string &path);
law_ptr parse_law(const std::string &json);
composite load_system(const std::string &path);
composite parse_system(const std::string &json);

const char *to_string(coupling_scheme c);
const char *to_string(step_scheme s);
const char *to_string(split_order o);
coupling_scheme coupling_scheme_of(const std::string &s); // throws std::invalid_argument
step_scheme step_scheme_of(const std::string &s);
split_order split_order_of(const std::string &s);

} // namespace ph
} // namespace cvc

#endif
