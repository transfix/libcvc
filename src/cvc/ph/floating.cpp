/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph floating base (inc/cvc/ph/floating.h). Spatial vectors are (linear, angular) pairs in
// the body's axes, about its origin: a twist (v, w) is the velocity of the point at the origin and
// the angular velocity; a momentum (p, l) the linear momentum and the angular momentum about the
// origin. The joint-space inertia is assembled as the composite-rigid-body algorithm does
// (Featherstone, "Rigid Body Dynamics Algorithms", 2008, ch. 6), and the kinetic part of dH/dq_j
// is h_j . [V_parent(j), S_j]: h_j the momentum of the links joint j carries, S_j its twist,
// [ , ] the se(3) bracket.

#include <algorithm>
#include <cmath>
#include <cvc/ph/floating.h>
#include <stdexcept>
#include <string>
#include <utility>

namespace cvc {
namespace ph {

namespace {

[[noreturn]] void bad(const std::string &what) { throw std::invalid_argument("cvc::ph: " + what); }

// Forward-mode differentiation along one direction, for dM/dt = dM/dq . qdot.
struct dual {
  double v = 0.0, d = 0.0;
  dual() = default;
  dual(double a) : v(a) {} // NOLINT: a constant
  dual(double a, double b) : v(a), d(b) {}
};
dual operator+(dual a, dual b) { return {a.v + b.v, a.d + b.d}; }
dual operator-(dual a, dual b) { return {a.v - b.v, a.d - b.d}; }
dual operator-(dual a) { return {-a.v, -a.d}; }
dual operator*(dual a, dual b) { return {a.v * b.v, a.v * b.d + a.d * b.v}; }
dual &operator+=(dual &a, dual b) { return a = a + b; }
dual &operator-=(dual &a, dual b) { return a = a - b; }
dual sin(dual a) { return {std::sin(a.v), std::cos(a.v) * a.d}; }
dual cos(dual a) { return {std::cos(a.v), -std::sin(a.v) * a.d}; }
using std::cos;
using std::sin;

template <class S> using v3 = std::array<S, 3>;
template <class S> using m3 = std::array<S, 9>; // row-major
template <class S> using v6 = std::array<S, 6>;
template <class S> using m6 = std::array<S, 36>; // row-major

template <class S> v3<S> cross(const v3<S> &a, const v3<S> &b) {
  return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
template <class S> S dot3(const v3<S> &a, const v3<S> &b) {
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
template <class S> v3<S> mv(const m3<S> &R, const v3<S> &x) {
  return {R[0] * x[0] + R[1] * x[1] + R[2] * x[2], R[3] * x[0] + R[4] * x[1] + R[5] * x[2],
          R[6] * x[0] + R[7] * x[1] + R[8] * x[2]};
}
template <class S> m3<S> mm(const m3<S> &A, const m3<S> &B) {
  m3<S> C{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      C[i * 3 + j] = A[i * 3] * B[j] + A[i * 3 + 1] * B[3 + j] + A[i * 3 + 2] * B[6 + j];
  return C;
}
template <class S> m3<S> mt(const m3<S> &A) {
  return {A[0], A[3], A[6], A[1], A[4], A[7], A[2], A[5], A[8]};
}
template <class S, class T> v3<S> lift(const std::array<T, 3> &a) { return {a[0], a[1], a[2]}; }

// The rotation by t about the unit axis a (Rodrigues).
template <class S> m3<S> rotation(const std::array<double, 3> &a, S t) {
  const S c = cos(t), s = sin(t), v = S(1.0) - c;
  return {c + a[0] * a[0] * v,        a[0] * a[1] * v - a[2] * s, a[0] * a[2] * v + a[1] * s,
          a[1] * a[0] * v + a[2] * s, c + a[1] * a[1] * v,        a[1] * a[2] * v - a[0] * s,
          a[2] * a[0] * v - a[1] * s, a[2] * a[1] * v + a[0] * s, c + a[2] * a[2] * v};
}

// World from body for any nonzero quaternion (w, x, y, z): the quadratic form over |quat|^2, so
// the potential that reads it does not change with the quaternion's scale.
m3<double> of_quat(const double *q) {
  const double w = q[0], x = q[1], y = q[2], z = q[3];
  const double n = w * w + x * x + y * y + z * z;
  return {(w * w + x * x - y * y - z * z) / n,
          2 * (x * y - w * z) / n,
          2 * (x * z + w * y) / n,
          2 * (x * y + w * z) / n,
          (w * w - x * x + y * y - z * z) / n,
          2 * (y * z - w * x) / n,
          2 * (x * z - w * y) / n,
          2 * (y * z + w * x) / n,
          (w * w - x * x - y * y + z * z) / n};
}

// dquat/dt = 1/2 E(quat) w for the body-axes angular velocity w: E is 4 x 3, row-major.
std::array<double, 12> quat_rate(const double *q) {
  const double w = q[0], x = q[1], y = q[2], z = q[3];
  return {-x, -y, -z, w, -z, y, z, w, -x, -y, x, w};
}

// The rotational inertia about the centre of mass in the frame the inertial is written in.
m3<double> inertia_of(const rigid_inertial &b) {
  const double *q0 = b.quat.data();
  const m3<double> F = of_quat(q0);
  m3<double> I{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      for (int k = 0; k < 3; ++k)
        I[i * 3 + j] += F[i * 3 + k] * b.diag[k] * F[j * 3 + k];
  return I;
}

// The spatial inertia about the origin of a body of mass m, centre c and rotational inertia Ic
// about c (all in the same axes): [[m 1, -m [c]x], [m [c]x, Ic - m [c]x [c]x]].
template <class S> m6<S> spatial(double m, const v3<S> &c, const m3<S> &Ic) {
  m6<S> I{};
  for (int i = 0; i < 3; ++i)
    I[i * 6 + i] = S(m);
  const S mx = m * c[0], my = m * c[1], mz = m * c[2];
  // -m [c]x in the top right, m [c]x in the bottom left.
  const m3<S> X = {S(0.0), -mz, my, mz, S(0.0), -mx, -my, mx, S(0.0)};
  const S cc = c[0] * c[0] + c[1] * c[1] + c[2] * c[2];
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) {
      I[i * 6 + 3 + j] = -X[i * 3 + j];
      I[(3 + i) * 6 + j] = X[i * 3 + j];
      I[(3 + i) * 6 + 3 + j] = Ic[i * 3 + j] + m * ((i == j ? cc : S(0.0)) - c[i] * c[j]);
    }
  return I;
}

template <class S> v6<S> mul6(const m6<S> &I, const v6<S> &v) {
  v6<S> r{};
  for (int i = 0; i < 6; ++i) {
    S s(0.0);
    for (int j = 0; j < 6; ++j)
      s += I[i * 6 + j] * v[j];
    r[i] = s;
  }
  return r;
}
template <class S> S dot6(const v6<S> &a, const v6<S> &b) {
  S s(0.0);
  for (int i = 0; i < 6; ++i)
    s += a[i] * b[i];
  return s;
}

// [V, W] for twists V = (v, w), W = (u, n): (w x u - n x v, w x n).
v6<double> bracket(const v6<double> &V, const v6<double> &W) {
  const v3<double> v{V[0], V[1], V[2]}, w{V[3], V[4], V[5]}, u{W[0], W[1], W[2]},
      n{W[3], W[4], W[5]};
  const v3<double> a = cross(w, u), b = cross(n, v), c = cross(w, n);
  return {a[0] - b[0], a[1] - b[1], a[2] - b[2], c[0], c[1], c[2]};
}

// Every joint's frame at q, in the body's axes.
template <class S> struct frames {
  std::vector<v3<S>> origin, axis, com; // the joint's origin and axis, its link's centre of mass
  std::vector<m6<S>> inertia;           // its link's spatial inertia about the body origin
  std::vector<v6<S>> twist;             // the joint's unit twist S_j = (p_j x w_j, w_j)
  std::vector<m3<S>> rot;               // its link's frame, body from link
  std::vector<v3<S>> end;               // each limb's end point
};

template <class S>
frames<S> kinematics(const floating_spec &s, const std::vector<m3<double>> &Ic, const S *q) {
  frames<S> f;
  int j = 0;
  for (const limb_spec &l : s.limbs) {
    m3<S> R = {S(1.0), S(0.0), S(0.0), S(0.0), S(1.0), S(0.0), S(0.0), S(0.0), S(1.0)};
    v3<S> o{S(0.0), S(0.0), S(0.0)};
    for (int i = 0; i < l.chain.joints(); ++i, ++j) {
      const v3<S> d = mv(R, lift<S>(l.chain.offset[i]));
      for (int k = 0; k < 3; ++k)
        o[k] += d[k];
      const v3<S> w = mv(R, lift<S>(l.chain.axis[i]));
      R = mm(R, rotation<S>(l.chain.axis[i], q[j]));
      const v3<S> dc = mv(R, lift<S>(l.links[i].com));
      const v3<S> c{o[0] + dc[0], o[1] + dc[1], o[2] + dc[2]};
      m3<S> I0{};
      for (int a = 0; a < 9; ++a)
        I0[a] = S(Ic[j][a]);
      const m3<S> Ib = mm(mm(R, I0), mt(R));
      const v3<S> pw = cross(o, w);
      f.origin.push_back(o);
      f.axis.push_back(w);
      f.com.push_back(c);
      f.inertia.push_back(spatial<S>(l.links[i].mass, c, Ib));
      f.twist.push_back({pw[0], pw[1], pw[2], w[0], w[1], w[2]});
      f.rot.push_back(R);
    }
    const v3<S> d = mv(R, lift<S>(l.chain.point));
    f.end.push_back({o[0] + d[0], o[1] + d[1], o[2] + d[2]});
  }
  return f;
}

// M(q) (nv x nv) from the frames: the body block is every inertia's sum, the body-joint column of
// joint j is I^c_j S_j and the joint-joint entry (i an ancestor of j, or j itself) S_i . I^c_j S_j,
// with I^c_j the inertia of the links j carries; joints on different limbs do not share links.
template <class S>
void assemble(const floating_spec &s, const std::vector<int> &first, const m6<double> &I0,
              const frames<S> &f, std::vector<S> &M) {
  const int nj = static_cast<int>(f.twist.size()), nv = 6 + nj;
  M.assign(size_t(nv) * nv, S(0.0));
  m6<S> body{};
  for (int a = 0; a < 36; ++a)
    body[a] = S(I0[a]);
  for (size_t l = 0; l < s.limbs.size(); ++l) {
    const int a = first[l], n = s.limbs[l].chain.joints();
    m6<S> comp{};
    for (int j = a + n - 1; j >= a; --j) {
      for (int k = 0; k < 36; ++k)
        comp[k] += f.inertia[j][k];
      const v6<S> F = mul6(comp, f.twist[j]);
      for (int r = 0; r < 6; ++r) {
        M[size_t(r) * nv + 6 + j] = F[r];
        M[size_t(6 + j) * nv + r] = F[r];
      }
      for (int i = j; i >= a; --i) {
        const S v = dot6(f.twist[i], F);
        M[size_t(6 + i) * nv + 6 + j] = v;
        M[size_t(6 + j) * nv + 6 + i] = v;
      }
      const limb_spec &L = s.limbs[l];
      if (!L.armature.empty())
        M[size_t(6 + j) * nv + 6 + j] += S(L.armature[j - a]);
    }
    for (int k = 0; k < 36; ++k)
      body[k] += comp[k];
  }
  for (int r = 0; r < 6; ++r)
    for (int c = 0; c < 6; ++c)
      M[size_t(r) * nv + c] = body[r * 6 + c];
}

// In place Cholesky factor (lower) of the n x n symmetric A; throws if it is not positive definite.
void cholesky(int n, vecd &A) {
  for (int j = 0; j < n; ++j) {
    double d = A[size_t(j) * n + j];
    for (int k = 0; k < j; ++k)
      d -= A[size_t(j) * n + k] * A[size_t(j) * n + k];
    if (!(d > 0))
      throw std::runtime_error("cvc::ph: a floating base's inertia is not positive definite");
    const double l = std::sqrt(d);
    A[size_t(j) * n + j] = l;
    for (int i = j + 1; i < n; ++i) {
      double v = A[size_t(i) * n + j];
      for (int k = 0; k < j; ++k)
        v -= A[size_t(i) * n + k] * A[size_t(j) * n + k];
      A[size_t(i) * n + j] = v / l;
    }
  }
}
void cholesky_solve(int n, const vecd &L, double *b) {
  for (int i = 0; i < n; ++i) {
    double v = b[i];
    for (int k = 0; k < i; ++k)
      v -= L[size_t(i) * n + k] * b[k];
    b[i] = v / L[size_t(i) * n + i];
  }
  for (int i = n - 1; i >= 0; --i) {
    double v = b[i];
    for (int k = i + 1; k < n; ++k)
      v -= L[size_t(k) * n + i] * b[k];
    b[i] = v / L[size_t(i) * n + i];
  }
}

} // namespace

// ── the law ─────────────────────────────────────────────────────────────────────────────────────

namespace {

// What the effort and the field are computed from at one state.
struct floating_eval {
  frames<double> f;
  vecd M, L, v; // M, its factor, v = M^-1 mu
  m3<double> R;
};

// What evaluate() computes besides the frames: M, then its factor and v = M^-1 mu.
enum need { frames_only, with_mass, with_velocity };

floating_eval evaluate(const floating_spec &s, const std::vector<int> &first, int nj,
                       const m6<double> &I0, const std::vector<m3<double>> &Ic, const double *x,
                       need what) {
  floating_eval ev;
  ev.f = kinematics<double>(s, Ic, x + floating_law::angles);
  ev.R = of_quat(x + floating_law::rotation);
  if (what == frames_only)
    return ev;
  assemble<double>(s, first, I0, ev.f, ev.M);
  if (what == with_velocity) {
    const int nv = 6 + nj;
    ev.L = ev.M;
    cholesky(nv, ev.L);
    ev.v.assign(x + 7 + nj, x + 7 + nj + nv);
    cholesky_solve(nv, ev.L, ev.v.data());
  }
  return ev;
}

} // namespace

floating_law::floating_law(floating_spec s) : s_(std::move(s)) {
  if (!(s_.body.mass > 0) || !(s_.body.diag[0] > 0) || !(s_.body.diag[1] > 0) ||
      !(s_.body.diag[2] > 0))
    bad("a floating base's body needs a positive mass and principal moments");
  if (!std::isfinite(s_.gravity))
    bad("a floating base needs a finite gravity");
  mass_ = s_.body.mass;
  for (size_t l = 0; l < s_.limbs.size(); ++l) {
    limb_spec &L = s_.limbs[l];
    const int n = L.chain.joints();
    const std::string what = "floating base limb " + std::to_string(l) + " ";
    if (n < 1 || L.chain.axis.size() != size_t(n))
      bad(what + "needs one offset and one axis per joint, at least one joint");
    if (L.links.size() != size_t(n))
      bad(what + "needs one link per joint");
    if (!L.armature.empty() && L.armature.size() != size_t(n))
      bad(what + "needs one armature per joint (or none)");
    if (!L.damping.empty() && L.damping.size() != size_t(n))
      bad(what + "needs one damping per joint (or none)");
    for (double a : L.armature)
      if (!(a >= 0))
        bad(what + "has a negative armature");
    for (double d : L.damping)
      if (!(d >= 0))
        bad(what + "has a negative damping");
    for (const auto &a : L.chain.axis)
      if (std::fabs(a[0] * a[0] + a[1] * a[1] + a[2] * a[2] - 1.0) > 1e-12)
        bad(what + "has a joint axis that is not a unit vector");
    for (const rigid_inertial &b : L.links)
      if (!(b.mass >= 0) || !(b.diag[0] >= 0) || !(b.diag[1] >= 0) || !(b.diag[2] >= 0))
        bad(what + "has a link with a negative mass or moment");
    if (L.chain.components.empty())
      bad(what + "needs at least one port component");
    for (int c : L.chain.components)
      if (c < 0 || c > 2)
        bad(what + "has a port component outside 0..2");
    if (!(L.radius >= 0) || !std::isfinite(L.radius))
      bad(what + "needs a finite radius >= 0");
    if ((!L.frictionloss.empty() && L.frictionloss.size() != size_t(n)) ||
        L.friction_damping.size() != L.frictionloss.size())
      bad(what + "needs one frictionloss and one friction_damping per joint (or neither)");
    for (size_t i = 0; i < L.frictionloss.size(); ++i) {
      if (!(L.frictionloss[i] >= 0) || !(L.friction_damping[i] >= 0) ||
          !std::isfinite(L.frictionloss[i]) || !std::isfinite(L.friction_damping[i]))
        bad(what + "has a dry friction that is not finite and >= 0");
      dry_ = dry_ || (L.frictionloss[i] > 0 && L.friction_damping[i] > 0);
    }
    for (const rigid_inertial &b : L.links)
      mass_ += b.mass;
    first_.push_back(nj_);
    nj_ += n;
    ports_ += static_cast<int>(L.chain.components.size());
  }
  for (size_t k = 0; k < s_.points.size(); ++k) {
    const body_point &b = s_.points[k];
    const std::string what = "floating base point " + std::to_string(k) + " ";
    if (b.joint < -1 || b.joint >= nj_)
      bad(what + "names no link (joint -1 for the body, or a joint's index)");
    if (!(b.radius >= 0) || !std::isfinite(b.radius))
      bad(what + "needs a finite radius >= 0");
    if (b.components.empty())
      bad(what + "needs at least one port component");
    for (int c : b.components)
      if (c < 0 || c > 2)
        bad(what + "has a port component outside 0..2");
    point_port_.push_back(ports_);
    ports_ += static_cast<int>(b.components.size());
  }
  inputs_ = nj_;
  if (s_.body_wrench) {
    wrench_in_ = inputs_;
    inputs_ += 6;
  }
  if (s_.point_forces) {
    point_in_ = inputs_;
    inputs_ += 3 * limbs();
  }
  if (s_.generalized) {
    general_in_ = inputs_;
    inputs_ += 6 + nj_;
  }
  body_inertia_ = spatial<double>(s_.body.mass, lift<double>(s_.body.com), inertia_of(s_.body));
  for (const limb_spec &l : s_.limbs)
    for (const rigid_inertial &b : l.links)
      link_inertia_.push_back(inertia_of(b));
}

void floating_law::mass_matrix(const double *x, double *M) const {
  const floating_eval ev = evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, with_mass);
  std::copy(ev.M.begin(), ev.M.end(), M);
}

void floating_law::velocity(const double *x, double *v) const {
  const floating_eval ev =
      evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, with_velocity);
  std::copy(ev.v.begin(), ev.v.end(), v);
}

void floating_law::set_velocity(double *x, const double *v) const {
  const floating_eval ev = evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, with_mass);
  const int nv = dofs();
  for (int i = 0; i < nv; ++i) {
    double m = 0;
    for (int j = 0; j < nv; ++j)
      m += ev.M[size_t(i) * nv + j] * v[j];
    x[momenta() + i] = m;
  }
}

double floating_law::kinetic(const double *x) const {
  const floating_eval ev =
      evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, with_velocity);
  double t = 0;
  for (int i = 0; i < dofs(); ++i)
    t += x[momenta() + i] * ev.v[i];
  return 0.5 * t;
}

double floating_law::potential(const double *x) const {
  const frames<double> f = kinematics<double>(s_, link_inertia_, x + angles);
  const m3<double> R = of_quat(x + rotation);
  v3<double> mc{s_.body.mass * s_.body.com[0], s_.body.mass * s_.body.com[1],
                s_.body.mass * s_.body.com[2]};
  int j = 0;
  for (const limb_spec &l : s_.limbs)
    for (const rigid_inertial &b : l.links) {
      for (int a = 0; a < 3; ++a)
        mc[a] += b.mass * f.com[j][a];
      ++j;
    }
  return s_.gravity * (mass_ * x[position + 2] + mv(R, mc)[2]);
}

double floating_law::energy(const double *x) const { return kinetic(x) + potential(x); }

namespace {

// The effort's pieces: e = (dV/dr, dH/dquat, dH/dq, v).
void effort_of(const floating_spec &s, const std::vector<int> &first, int nj, double mass,
               const double *x, const floating_eval &ev, double *e) {
  const int nv = 6 + nj;
  const v6<double> Vb{ev.v[0], ev.v[1], ev.v[2], ev.v[3], ev.v[4], ev.v[5]};
  // Each joint's twist V_j and its parent's, then the momenta h_j = I_j V_j of the links.
  std::vector<v6<double>> parent(nj), sub(nj);
  for (size_t l = 0; l < s.limbs.size(); ++l) {
    const int a = first[l], n = s.limbs[l].chain.joints();
    v6<double> V = Vb;
    for (int j = a; j < a + n; ++j) {
      parent[j] = V;
      for (int r = 0; r < 6; ++r)
        V[r] += ev.f.twist[j][r] * ev.v[6 + j];
      sub[j] = mul6(ev.f.inertia[j], V);
    }
    for (int j = a + n - 2; j >= a; --j)
      for (int r = 0; r < 6; ++r)
        sub[j][r] += sub[j + 1][r];
  }
  // Gravity in body axes, and the masses and mass moments each joint carries.
  const v3<double> gb = {-s.gravity * ev.R[6], -s.gravity * ev.R[7], -s.gravity * ev.R[8]};
  std::vector<double> msub(nj, 0.0);
  std::vector<v3<double>> ssub(nj, v3<double>{0.0, 0.0, 0.0});
  v3<double> mc{s.body.mass * s.body.com[0], s.body.mass * s.body.com[1],
                s.body.mass * s.body.com[2]};
  for (size_t l = 0; l < s.limbs.size(); ++l) {
    const int a = first[l], n = s.limbs[l].chain.joints();
    for (int j = a + n - 1; j >= a; --j) {
      const double m = s.limbs[l].links[j - a].mass;
      msub[j] = m + (j + 1 < a + n ? msub[j + 1] : 0.0);
      for (int k = 0; k < 3; ++k) {
        ssub[j][k] = m * ev.f.com[j][k] + (j + 1 < a + n ? ssub[j + 1][k] : 0.0);
        mc[k] += m * ev.f.com[j][k];
      }
    }
  }
  // dV/dr, then dV/dquat = -2 E T / |quat|^2 with T gravity's torque about the origin.
  e[0] = 0.0;
  e[1] = 0.0;
  e[2] = s.gravity * mass;
  const v3<double> T = cross(mc, gb);
  const double *qu = x + floating_law::rotation;
  const double nq = qu[0] * qu[0] + qu[1] * qu[1] + qu[2] * qu[2] + qu[3] * qu[3];
  const std::array<double, 12> E = quat_rate(qu);
  for (int r = 0; r < 4; ++r)
    e[3 + r] = -2.0 * (E[r * 3] * T[0] + E[r * 3 + 1] * T[1] + E[r * 3 + 2] * T[2]) / nq;
  // dH/dq_j = -dT/dq_j + dV/dq_j.
  for (int j = 0; j < nj; ++j) {
    const double dT = dot6(sub[j], bracket(parent[j], ev.f.twist[j]));
    const v3<double> arm{ssub[j][0] - msub[j] * ev.f.origin[j][0],
                         ssub[j][1] - msub[j] * ev.f.origin[j][1],
                         ssub[j][2] - msub[j] * ev.f.origin[j][2]};
    const double dV = -dot3(gb, cross(ev.f.axis[j], arm));
    e[7 + j] = -dT + dV;
  }
  for (int i = 0; i < nv; ++i)
    e[7 + nj + i] = ev.v[i];
}

// The lossless field J e at x, without forming J.
void lossless_field(int nj, const double *x, const m3<double> &R, const double *e, double *f) {
  const double *mu = x + 7 + nj, *v = e + 7 + nj;
  const v3<double> P{mu[0], mu[1], mu[2]}, L{mu[3], mu[4], mu[5]}, vb{v[0], v[1], v[2]},
      w{v[3], v[4], v[5]};
  const v3<double> rd = mv(R, vb);
  for (int k = 0; k < 3; ++k)
    f[k] = rd[k];
  const std::array<double, 12> E = quat_rate(x + floating_law::rotation);
  for (int r = 0; r < 4; ++r)
    f[3 + r] = 0.5 * (E[r * 3] * w[0] + E[r * 3 + 1] * w[1] + E[r * 3 + 2] * w[2]);
  for (int j = 0; j < nj; ++j)
    f[7 + j] = v[6 + j];
  // dP = P x w - R^T dV/dr; dL = L x w + P x v - 1/2 E^T dH/dquat; dp = -dH/dq.
  const v3<double> Pw = cross(P, w), Lw = cross(L, w), Pv = cross(P, vb);
  const v3<double> Rg = {R[0] * e[0] + R[3] * e[1] + R[6] * e[2],
                         R[1] * e[0] + R[4] * e[1] + R[7] * e[2],
                         R[2] * e[0] + R[5] * e[1] + R[8] * e[2]};
  double *dmu = f + 7 + nj;
  for (int k = 0; k < 3; ++k) {
    double t = 0;
    for (int r = 0; r < 4; ++r)
      t += E[r * 3 + k] * e[3 + r];
    dmu[k] = Pw[k] - Rg[k];
    dmu[3 + k] = Lw[k] + Pv[k] - 0.5 * t;
  }
  for (int j = 0; j < nj; ++j)
    dmu[6 + j] = -e[7 + j];
}

} // namespace

void floating_law::effort(const double *x, double *e) const {
  const floating_eval ev =
      evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, with_velocity);
  effort_of(s_, first_, nj_, mass_, x, ev, e);
}

void floating_law::structure(const double *x, double *J, double *R) const {
  const int N = state_dim(), m = momenta();
  std::fill(J, J + size_t(N) * N, 0.0);
  std::fill(R, R + size_t(N) * N, 0.0);
  const m3<double> W = of_quat(x + rotation);
  const std::array<double, 12> E = quat_rate(x + rotation);
  auto at = [&](double *A, int r, int c) -> double & { return A[size_t(r) * N + c]; };
  for (int a = 0; a < 3; ++a)
    for (int b = 0; b < 3; ++b) {
      at(J, position + a, m + b) = W[a * 3 + b];
      at(J, m + b, position + a) = -W[a * 3 + b];
    }
  for (int r = 0; r < 4; ++r)
    for (int k = 0; k < 3; ++k) {
      at(J, rotation + r, m + 3 + k) = 0.5 * E[r * 3 + k];
      at(J, m + 3 + k, rotation + r) = -0.5 * E[r * 3 + k];
    }
  for (int j = 0; j < nj_; ++j) {
    at(J, angles + j, m + 6 + j) = 1.0;
    at(J, m + 6 + j, angles + j) = -1.0;
  }
  // The Lie-Poisson block: [[0, [P]x], [[P]x, [L]x]].
  const double *P = x + m, *L = x + m + 3;
  const m3<double> Px = {0.0, -P[2], P[1], P[2], 0.0, -P[0], -P[1], P[0], 0.0};
  const m3<double> Lx = {0.0, -L[2], L[1], L[2], 0.0, -L[0], -L[1], L[0], 0.0};
  for (int a = 0; a < 3; ++a)
    for (int b = 0; b < 3; ++b) {
      at(J, m + a, m + 3 + b) = Px[a * 3 + b];
      at(J, m + 3 + a, m + b) = Px[a * 3 + b];
      at(J, m + 3 + a, m + 3 + b) = Lx[a * 3 + b];
    }
  for (size_t l = 0; l < s_.limbs.size(); ++l)
    if (!s_.limbs[l].damping.empty())
      for (int i = 0; i < s_.limbs[l].chain.joints(); ++i)
        at(R, m + 6 + first_[l] + i, m + 6 + first_[l] + i) = s_.limbs[l].damping[i];
  if (!dry_)
    return;
  // Dry friction as a state-dependent damping: its torque over the joint's rate.
  const floating_eval ev =
      evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, with_velocity);
  for (size_t l = 0; l < s_.limbs.size(); ++l)
    for (size_t i = 0; i < s_.limbs[l].frictionloss.size(); ++i) {
      const int j = first_[l] + static_cast<int>(i);
      const double c = s_.limbs[l].friction_damping[i], f = s_.limbs[l].frictionloss[i];
      const double v = ev.v[6 + j];
      at(R, m + 6 + j, m + 6 + j) += std::fabs(c * v) <= f ? c : f / std::fabs(v);
    }
}

namespace {

// Limb l's port point in body axes: its end point, less its radius along world z.
v3<double> port_point(const floating_spec &s, const floating_eval &ev, size_t l) {
  const double r = s.limbs[l].radius;
  const v3<double> &e = ev.f.end[l];
  return {e[0] - r * ev.R[6], e[1] - r * ev.R[7], e[2] - r * ev.R[8]}; // R^T e_z = row 2 of R
}

// Body point k's port point in body axes, and the joints that carry it: [a, a + n).
v3<double> body_point_at(const floating_spec &s, const std::vector<int> &first,
                         const floating_eval &ev, size_t k, int &a, int &n) {
  const body_point &b = s.points[k];
  v3<double> p = lift<double>(b.point);
  a = 0;
  n = 0;
  if (b.joint >= 0) {
    size_t l = 0;
    while (l + 1 < first.size() && first[l + 1] <= b.joint)
      ++l;
    a = first[l];
    n = b.joint - a + 1;
    const v3<double> d = mv(ev.f.rot[b.joint], p);
    p = {ev.f.origin[b.joint][0] + d[0], ev.f.origin[b.joint][1] + d[1],
         ev.f.origin[b.joint][2] + d[2]};
  }
  const double r = b.radius;
  return {p[0] - r * ev.R[6], p[1] - r * ev.R[7], p[2] - r * ev.R[8]};
}

// A force f (world) at the point p (body axes) on the links of one limb (joints [a, a + n)) as a
// generalized force in the momentum rows: (R^T f, p x R^T f, w_j x (p - p_j) . R^T f).
void point_column(const floating_eval &ev, int nj, int a, int n, const v3<double> &p,
                  const v3<double> &fb, int col, int cols, double *G) {
  const int m = 7 + nj;
  const v3<double> t = cross(p, fb);
  for (int k = 0; k < 3; ++k) {
    G[size_t(m + k) * cols + col] = fb[k];
    G[size_t(m + 3 + k) * cols + col] = t[k];
  }
  for (int j = a; j < a + n; ++j) {
    const v3<double> l{p[0] - ev.f.origin[j][0], p[1] - ev.f.origin[j][1],
                       p[2] - ev.f.origin[j][2]};
    G[size_t(m + 6 + j) * cols + col] = dot3(cross(ev.f.axis[j], l), fb);
  }
}

} // namespace

void floating_law::port_map(const double *x, double *B) const {
  const int N = state_dim();
  std::fill(B, B + size_t(N) * ports_, 0.0);
  const floating_eval ev = evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, frames_only);
  int col = 0;
  for (size_t l = 0; l < s_.limbs.size(); ++l)
    for (int c : s_.limbs[l].chain.components) {
      const v3<double> fb{ev.R[c * 3], ev.R[c * 3 + 1], ev.R[c * 3 + 2]}; // R^T e_c
      point_column(ev, nj_, first_[l], s_.limbs[l].chain.joints(), port_point(s_, ev, l), fb, col++,
                   ports_, B);
    }
  for (size_t k = 0; k < s_.points.size(); ++k) {
    int a = 0, n = 0;
    const v3<double> p = body_point_at(s_, first_, ev, k, a, n);
    for (int c : s_.points[k].components) {
      const v3<double> fb{ev.R[c * 3], ev.R[c * 3 + 1], ev.R[c * 3 + 2]};
      point_column(ev, nj_, a, n, p, fb, col++, ports_, B);
    }
  }
}

void floating_law::input_map(const double *x, double *G) const {
  const int N = state_dim(), K = inputs_, m = momenta();
  std::fill(G, G + size_t(N) * K, 0.0);
  for (int j = 0; j < nj_; ++j)
    G[size_t(m + 6 + j) * K + j] = 1.0;
  if (wrench_in_ < 0 && point_in_ < 0 && general_in_ < 0)
    return;
  const floating_eval ev = evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, frames_only);
  if (wrench_in_ >= 0)
    for (int k = 0; k < 3; ++k) {
      const v3<double> fb{ev.R[k * 3], ev.R[k * 3 + 1], ev.R[k * 3 + 2]};
      const v3<double> t = cross(lift<double>(s_.body.com), fb);
      for (int a = 0; a < 3; ++a) {
        G[size_t(m + a) * K + wrench_in_ + k] = fb[a];
        G[size_t(m + 3 + a) * K + wrench_in_ + k] = t[a];
        G[size_t(m + 3 + a) * K + wrench_in_ + 3 + k] = fb[a];
      }
    }
  if (point_in_ >= 0)
    for (size_t l = 0; l < s_.limbs.size(); ++l)
      for (int k = 0; k < 3; ++k) {
        const v3<double> fb{ev.R[k * 3], ev.R[k * 3 + 1], ev.R[k * 3 + 2]};
        point_column(ev, nj_, first_[l], s_.limbs[l].chain.joints(), port_point(s_, ev, l), fb,
                     point_in_ + 3 * static_cast<int>(l) + k, K, G);
      }
  if (general_in_ >= 0) {
    for (int k = 0; k < 3; ++k)
      for (int a = 0; a < 3; ++a)
        G[size_t(m + a) * K + general_in_ + k] = ev.R[k * 3 + a];
    for (int i = 3; i < 6 + nj_; ++i)
      G[size_t(m + i) * K + general_in_ + i] = 1.0;
  }
}

namespace {

// The dry friction's torque magnitude, signed with the rate: clamp(c v, -f, f).
double dry_torque(double c, double f, double v) {
  const double t = c * v;
  return t > f ? f : (t < -f ? -f : t);
}

} // namespace

void floating_law::damp(double tau, double *x) const {
  bool any = dry_;
  for (const limb_spec &l : s_.limbs)
    for (double d : l.damping)
      any = any || d > 0;
  if (!any)
    return;
  if (dry_) {
    // The implicit midpoint with q frozen: for the midpoint rate w,
    //   r(w) = (2 / tau) M (w - v) + D w + phi(w) = 0,   v+ = 2 w - v,   mu+ = M v+,
    // phi the joints' dry friction, clamp(c w, -f, f). r is the gradient of the strictly convex,
    // piecewise quadratic
    //   P(w) = 1/tau (w - v) . M (w - v) + 1/2 w . D w + sum_j Huber_j(w_j)
    // (Huber_j(w) = c w^2 / 2 inside the bound, f |w| - f^2 / (2 c) past it). Newton's direction
    // descends P, and the step along it is P's exact minimum there: P' along the line is piecewise
    // linear, with a kink where a joint crosses its bound, so the root is found between kinks.
    // Without that, Newton flips joints across their bounds and cycles once tau passes a few
    // milliseconds, and a backtracking search crawls when the slope is stiff against M / tau. Each
    // step may stop at a kink (a joint entering its band), so the iterations grow with the joints
    // that change regime; the cap, 100 plus 20 per dof, is far above what the Go2 takes (under 25,
    // for tau up to 0.5 s and slopes up to 1e12 times go2.xml's; far stiffer slopes, whose band
    // f / c is below the rates' rounding, are beyond it).
    const floating_eval ev =
        evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, with_velocity);
    const int nv = dofs();
    vecd D(nv, 0.0), C(nv, 0.0), F(nv, 0.0);
    for (size_t l = 0; l < s_.limbs.size(); ++l) {
      const limb_spec &L = s_.limbs[l];
      for (size_t i = 0; i < L.damping.size(); ++i)
        D[6 + first_[l] + i] = L.damping[i];
      for (size_t i = 0; i < L.frictionloss.size(); ++i) {
        C[6 + first_[l] + i] = L.friction_damping[i];
        F[6 + first_[l] + i] = L.frictionloss[i];
      }
    }
    const double k = 2.0 / tau;
    double scale = 0;
    for (int i = 0; i < nv; ++i)
      scale = std::max(scale, std::fabs(k * x[momenta() + i]));
    vecd w = ev.v, g(nv), r(nv), d(nv), Kd(nv), A(size_t(nv) * nv), kinks;
    // P' at w - a d: d . (a (k M + D) d - g - phi(w - a d)), with g = k M (w - v) + D w.
    auto slope = [&](double a) {
      double s = 0;
      for (int i = 0; i < nv; ++i)
        s += d[i] * (a * Kd[i] - g[i] - dry_torque(C[i], F[i], w[i] - a * d[i]));
      return s;
    };
    for (int it = 0; it < 100 + 20 * nv; ++it) {
      double rmax = 0;
      for (int i = 0; i < nv; ++i) {
        double v = 0;
        for (int j = 0; j < nv; ++j)
          v += ev.M[size_t(i) * nv + j] * (w[j] - ev.v[j]);
        g[i] = k * v + D[i] * w[i];
        r[i] = g[i] + dry_torque(C[i], F[i], w[i]);
        rmax = std::max(rmax, std::fabs(r[i]));
      }
      if (rmax <= 1e-15 * (1 + scale) || !std::isfinite(rmax))
        break;
      for (int i = 0; i < nv; ++i)
        for (int j = 0; j < nv; ++j)
          A[size_t(i) * nv + j] =
              k * ev.M[size_t(i) * nv + j] +
              (i == j ? D[i] + (std::fabs(C[i] * w[i]) < F[i] ? C[i] : 0.0) : 0.0);
      d = r;
      cholesky(nv, A);
      cholesky_solve(nv, A, d.data());
      double dmax = 0, wmax = 0, q = 0, dg = 0, df = 0;
      for (int i = 0; i < nv; ++i) {
        double v = 0;
        for (int j = 0; j < nv; ++j)
          v += ev.M[size_t(i) * nv + j] * d[j];
        Kd[i] = k * v + D[i] * d[i];
        q += d[i] * Kd[i];
        dg += d[i] * g[i];
        if (C[i] > 0 && F[i] > 0)
          df += std::fabs(d[i]) * F[i];
        dmax = std::max(dmax, std::fabs(d[i]));
      }
      // P'(a) >= a q - d . g - sum |d_i| f_i, so the root is before reach: kinks past it do not
      // matter (and a band far wider than any rate, f / c huge, would overflow P' there).
      const double reach = (std::max(dg, 0.0) + df) / q;
      kinks.clear();
      for (int i = 0; i < nv; ++i)
        if (C[i] > 0 && F[i] > 0 && d[i] != 0)
          for (double b : {F[i] / C[i], -F[i] / C[i]}) {
            const double a = (w[i] - b) / d[i];
            if (a > 0 && a <= reach)
              kinks.push_back(a);
          }
      std::sort(kinks.begin(), kinks.end());
      // P'(0) = -r . A^-1 r < 0; P' rises, linearly between kinks, and is >= 0 at reach.
      double lo = 0, slo = slope(0), alpha = -1;
      for (double b : kinks) {
        if (!(b > lo))
          continue;
        const double sb = slope(b);
        if (sb >= 0) {
          alpha = lo - slo * (b - lo) / (sb - slo);
          break;
        }
        lo = b;
        slo = sb;
      }
      if (alpha < 0) { // no kink up to reach: P' is affine on [lo, reach] and P'(reach) >= 0
        const double sr = slope(reach);
        alpha = sr > slo ? lo - slo * (reach - lo) / (sr - slo) : lo;
      }
      for (int i = 0; i < nv; ++i) {
        w[i] -= alpha * d[i];
        wmax = std::max(wmax, std::fabs(w[i]));
      }
      // Newton's own step is negligible (a short step stopped at a kink is not: it goes on).
      if (dmax <= 1e-15 * (1 + wmax))
        break;
    }
    double *mu = x + momenta();
    for (int i = 0; i < nv; ++i) {
      double s = 0;
      for (int j = 0; j < nv; ++j)
        s += ev.M[size_t(i) * nv + j] * (2 * w[j] - ev.v[j]);
      mu[i] = s;
    }
    return;
  }
  // (M + c D) v+ = mu - c D v, mu+ = M v+ (c = tau / 2, q frozen): the trapezoid step of
  // dmu/dt = -D M^-1 mu.
  const floating_eval ev =
      evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, with_velocity);
  const int nv = dofs();
  vecd D(nv, 0.0);
  for (size_t l = 0; l < s_.limbs.size(); ++l)
    for (size_t i = 0; i < s_.limbs[l].damping.size(); ++i)
      D[6 + first_[l] + i] = s_.limbs[l].damping[i];
  const double c = 0.5 * tau;
  double *mu = x + momenta();
  vecd A = ev.M, b(nv);
  for (int i = 0; i < nv; ++i) {
    A[size_t(i) * nv + i] += c * D[i];
    b[i] = mu[i] - c * D[i] * ev.v[i];
  }
  cholesky(nv, A);
  cholesky_solve(nv, A, b.data());
  for (int i = 0; i < nv; ++i) {
    double s = 0;
    for (int j = 0; j < nv; ++j)
      s += ev.M[size_t(i) * nv + j] * b[j];
    mu[i] = s;
  }
}

int floating_law::conserve(double tau, double *x, const solve_opts &o) const {
  const int N = state_dim();
  vecd e(N), f(N), x1(N), x2(N), mid(N);
  auto field = [&](const double *at, double *out) {
    const floating_eval ev =
        evaluate(s_, first_, nj_, body_inertia_, link_inertia_, at, with_velocity);
    effort_of(s_, first_, nj_, mass_, at, ev, e.data());
    lossless_field(nj_, at, ev.R, e.data(), out);
  };
  field(x, f.data());
  for (int i = 0; i < N; ++i)
    x1[i] = x[i] + tau * f[i];
  for (int it = 1; it <= o.max_iter; ++it) {
    for (int i = 0; i < N; ++i)
      mid[i] = 0.5 * (x[i] + x1[i]);
    field(mid.data(), f.data());
    double d = 0;
    for (int i = 0; i < N; ++i) {
      x2[i] = x[i] + tau * f[i];
      d = std::max(d, std::fabs(x2[i] - x1[i]));
    }
    x1.swap(x2);
    if (d < o.tol) {
      std::copy(x1.begin(), x1.end(), x);
      return it;
    }
  }
  std::copy(x1.begin(), x1.end(), x);
  return -o.max_iter;
}

void floating_law::acceleration(const double *x, const double *u, double *a) const {
  const int N = state_dim(), nv = dofs(), m = momenta();
  const floating_eval ev =
      evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, with_velocity);
  vecd e(N), f(N);
  effort_of(s_, first_, nj_, mass_, x, ev, e.data());
  lossless_field(nj_, x, ev.R, e.data(), f.data());
  // The damping and the inputs.
  for (size_t l = 0; l < s_.limbs.size(); ++l) {
    const limb_spec &L = s_.limbs[l];
    for (size_t i = 0; i < L.damping.size(); ++i) {
      const int j = 6 + first_[l] + static_cast<int>(i);
      f[m + j] -= L.damping[i] * ev.v[j];
    }
    for (size_t i = 0; i < L.frictionloss.size(); ++i) {
      const int j = 6 + first_[l] + static_cast<int>(i);
      f[m + j] -= dry_torque(L.friction_damping[i], L.frictionloss[i], ev.v[j]);
    }
  }
  if (u && inputs_ > 0) {
    vecd G(size_t(N) * inputs_);
    input_map(x, G.data());
    for (int r = m; r < N; ++r)
      for (int k = 0; k < inputs_; ++k)
        f[r] += G[size_t(r) * inputs_ + k] * u[k];
  }
  // dM/dt v, forward-mode along qdot.
  std::vector<dual> qd(nj_);
  for (int j = 0; j < nj_; ++j)
    qd[j] = dual(x[angles + j], ev.v[6 + j]);
  const frames<dual> fd = kinematics<dual>(s_, link_inertia_, qd.data());
  std::vector<dual> Md;
  assemble<dual>(s_, first_, body_inertia_, fd, Md);
  for (int i = 0; i < nv; ++i) {
    double s = 0;
    for (int j = 0; j < nv; ++j)
      s += Md[size_t(i) * nv + j].d * ev.v[j];
    a[i] = f[m + i] - s;
  }
  cholesky_solve(nv, ev.L, a);
}

std::array<double, 3> floating_law::point(const double *x, int limb) const {
  const floating_eval ev = evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, frames_only);
  const v3<double> p = mv(ev.R, port_point(s_, ev, static_cast<size_t>(limb)));
  return {x[0] + p[0], x[1] + p[1], x[2] + p[2]};
}

std::array<double, 3> floating_law::body_point_position(const double *x, int k) const {
  if (k < 0 || k >= points())
    bad("body_point_position: no point " + std::to_string(k));
  const floating_eval ev = evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, frames_only);
  int a = 0, n = 0;
  const v3<double> p = mv(ev.R, body_point_at(s_, first_, ev, static_cast<size_t>(k), a, n));
  return {x[0] + p[0], x[1] + p[1], x[2] + p[2]};
}

double floating_law::mobility(const double *x, int joint,
                              const std::array<double, 3> &point) const {
  if (joint < -1 || joint >= nj_)
    bad("mobility: no link for joint " + std::to_string(joint));
  const floating_eval ev =
      evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, with_velocity);
  floating_spec one;
  one.limbs = s_.limbs;
  one.points = {body_point{"", joint, point, 0.0, {0, 1, 2}}};
  int a = 0, n = 0;
  const v3<double> p = body_point_at(one, first_, ev, 0, a, n);
  const int N = state_dim(), nv = dofs(), m = momenta();
  double sum = 0;
  vecd col(N), z(nv);
  for (int c = 0; c < 3; ++c) {
    std::fill(col.begin(), col.end(), 0.0);
    const v3<double> fb{ev.R[c * 3], ev.R[c * 3 + 1], ev.R[c * 3 + 2]};
    point_column(ev, nj_, a, n, p, fb, 0, 1, col.data());
    for (int i = 0; i < nv; ++i)
      z[i] = col[m + i];
    cholesky_solve(nv, ev.L, z.data());
    for (int i = 0; i < nv; ++i)
      sum += col[m + i] * z[i];
  }
  return sum / 3;
}

vecd floating_law::inverse_inertia(const double *x) const {
  const floating_eval ev =
      evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, with_velocity);
  const int nv = dofs();
  vecd d(nv), z(nv);
  for (int i = 0; i < nv; ++i) {
    std::fill(z.begin(), z.end(), 0.0);
    z[i] = 1.0;
    cholesky_solve(nv, ev.L, z.data());
    d[i] = z[i];
  }
  return d;
}

namespace {

// The frozen view: M's factor held, the momenta active, the effort M^-1 mu and its Jacobian M^-1.
class floating_frozen final : public frozen_block {
public:
  floating_frozen(int m, int nv, vecd L)
      : m_(m), nv_(nv), L_(std::move(L)), Minv_(size_t(nv) * nv) {
    vecd z(nv);
    for (int c = 0; c < nv; ++c) {
      std::fill(z.begin(), z.end(), 0.0);
      z[c] = 1.0;
      cholesky_solve(nv, L_, z.data());
      for (int r = 0; r < nv; ++r)
        Minv_[size_t(r) * nv + c] = z[r];
    }
    for (int i = 0; i < nv; ++i)
      active.push_back(m + i);
    linear = true;
  }
  void effort(const double *x, double *e, double *de) const override {
    std::copy(x + m_, x + m_ + nv_, e + m_);
    cholesky_solve(nv_, L_, e + m_);
    if (de)
      std::copy(Minv_.begin(), Minv_.end(), de);
  }

private:
  int m_, nv_;
  vecd L_, Minv_;
};

} // namespace

std::unique_ptr<frozen_block> floating_law::freeze(const double *x) const {
  const floating_eval ev =
      evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, with_velocity);
  auto f = std::make_unique<floating_frozen>(momenta(), dofs(), ev.L);
  const int N = state_dim();
  f->B.assign(size_t(N) * ports_, 0.0);
  f->G.assign(size_t(N) * inputs_, 0.0);
  if (ports_ > 0)
    port_map(x, f->B.data());
  if (inputs_ > 0)
    input_map(x, f->G.data());
  return f;
}

std::array<double, 3> floating_law::centre_of_mass(const double *x) const {
  const floating_eval ev = evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, frames_only);
  v3<double> mc{s_.body.mass * s_.body.com[0], s_.body.mass * s_.body.com[1],
                s_.body.mass * s_.body.com[2]};
  int j = 0;
  for (const limb_spec &l : s_.limbs)
    for (const rigid_inertial &b : l.links) {
      for (int a = 0; a < 3; ++a)
        mc[a] += b.mass * ev.f.com[j][a];
      ++j;
    }
  const v3<double> p = mv(ev.R, mc);
  return {x[0] + p[0] / mass_, x[1] + p[1] / mass_, x[2] + p[2] / mass_};
}

std::vector<std::array<double, 3>> floating_law::joint_positions(const double *x) const {
  const floating_eval ev = evaluate(s_, first_, nj_, body_inertia_, link_inertia_, x, frames_only);
  std::vector<std::array<double, 3>> out;
  for (const v3<double> &o : ev.f.origin) {
    const v3<double> p = mv(ev.R, o);
    out.push_back({x[0] + p[0], x[1] + p[1], x[2] + p[2]});
  }
  return out;
}

// ── MuJoCo's coordinates ────────────────────────────────────────────────────────────────────────

vecd floating_state(const floating_law &L, const vecd &qpos, const vecd &qvel) {
  const int nj = L.joints(), nv = L.dofs();
  if (qpos.size() != size_t(7 + nj) || qvel.size() != size_t(nv))
    bad("floating_state needs qpos of 7 + joints and qvel of 6 + joints values");
  vecd x(L.state_dim(), 0.0);
  std::copy(qpos.begin(), qpos.end(), x.begin());
  const m3<double> R = of_quat(x.data() + floating_law::rotation);
  vecd v(qvel);
  for (int k = 0; k < 3; ++k) // the world velocity into body axes
    v[k] = R[k] * qvel[0] + R[3 + k] * qvel[1] + R[6 + k] * qvel[2];
  L.set_velocity(x.data(), v.data());
  return x;
}

void floating_coordinates(const floating_law &L, const double *x, vecd &qpos, vecd &qvel) {
  const int nj = L.joints(), nv = L.dofs();
  qpos.assign(x, x + 7 + nj);
  qvel.assign(nv, 0.0);
  L.velocity(x, qvel.data());
  const m3<double> R = of_quat(x + floating_law::rotation);
  const v3<double> w = mv(R, v3<double>{qvel[0], qvel[1], qvel[2]});
  for (int k = 0; k < 3; ++k)
    qvel[k] = w[k];
}

vecd floating_qacc(const floating_law &L, const double *x, const double *u) {
  const int nv = L.dofs();
  vecd a(nv), v(nv);
  L.acceleration(x, u, a.data());
  L.velocity(x, v.data());
  const m3<double> R = of_quat(x + floating_law::rotation);
  // d/dt (R v_b) = R (w x v_b + dv_b/dt).
  const v3<double> wv = cross(v3<double>{v[3], v[4], v[5]}, v3<double>{v[0], v[1], v[2]});
  const v3<double> lin = mv(R, v3<double>{wv[0] + a[0], wv[1] + a[1], wv[2] + a[2]});
  for (int k = 0; k < 3; ++k)
    a[k] = lin[k];
  return a;
}

} // namespace ph
} // namespace cvc
