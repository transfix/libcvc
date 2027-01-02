/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cmath>
#include <cvc/physics/mujoco_contact.h>
#include <iterator>

namespace cvc {
namespace physics {

namespace {

double vdot(const vec3 &a, const vec3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double vlen(const vec3 &v) { return std::sqrt(vdot(v, v)); }
vec3 vcross(const vec3 &a, const vec3 &b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
vec3 vunit(const vec3 &v) {
  const double n = vlen(v);
  return n > 0.0 ? v * (1.0 / n) : vec3{};
}
quat qmul(const quat &a, const quat &b) {
  return {
      a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
      a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}
quat qconj(const quat &q) { return {q.w, -q.x, -q.y, -q.z}; }
vec3 qrot(const quat &q, const vec3 &v) {
  const quat p = qmul(qmul(q, {0.0, v.x, v.y, v.z}), qconj(q));
  return {p.x, p.y, p.z};
}
// The rotation whose columns are the orthonormal right-handed axes x, y, z.
quat from_axes(const vec3 &x, const vec3 &y, const vec3 &z) {
  const double m00 = x.x, m01 = y.x, m02 = z.x;
  const double m10 = x.y, m11 = y.y, m12 = z.y;
  const double m20 = x.z, m21 = y.z, m22 = z.z;
  const double tr = m00 + m11 + m22;
  quat q;
  if (tr > 0.0) {
    const double s = 2.0 * std::sqrt(tr + 1.0);
    q = {0.25 * s, (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s};
  } else if (m00 > m11 && m00 > m22) {
    const double s = 2.0 * std::sqrt(1.0 + m00 - m11 - m22);
    q = {(m21 - m12) / s, 0.25 * s, (m01 + m10) / s, (m02 + m20) / s};
  } else if (m11 > m22) {
    const double s = 2.0 * std::sqrt(1.0 + m11 - m00 - m22);
    q = {(m02 - m20) / s, (m01 + m10) / s, 0.25 * s, (m12 + m21) / s};
  } else {
    const double s = 2.0 * std::sqrt(1.0 + m22 - m00 - m11);
    q = {(m10 - m01) / s, (m02 + m20) / s, (m12 + m21) / s, 0.25 * s};
  }
  const double n = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
  return {q.w / n, q.x / n, q.y / n, q.z / n};
}
// How far point p is from the box [lo, hi] (0 inside).
double box_distance(const vec3 &lo, const vec3 &hi, const vec3 &p) {
  const double dx = std::max({lo.x - p.x, 0.0, p.x - hi.x});
  const double dy = std::max({lo.y - p.y, 0.0, p.y - hi.y});
  const double dz = std::max({lo.z - p.z, 0.0, p.z - hi.z});
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}
// How far apart two boxes are (0 when they meet).
double boxes_apart(const vec3 &alo, const vec3 &ahi, const vec3 &blo, const vec3 &bhi) {
  const double dx = std::max({blo.x - ahi.x, 0.0, alo.x - bhi.x});
  const double dy = std::max({blo.y - ahi.y, 0.0, alo.y - bhi.y});
  const double dz = std::max({blo.z - ahi.z, 0.0, alo.z - bhi.z});
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}
// A box's corners, world.
void corners(const vec3 &centre, const quat &q, const vec3 &half, vec3 (&out)[8]) {
  int k = 0;
  for (int i = -1; i <= 1; i += 2)
    for (int j = -1; j <= 1; j += 2)
      for (int l = -1; l <= 1; l += 2)
        out[k++] = centre + qrot(q, vec3{i * half.x, j * half.y, l * half.z});
}

// A body's restitution against the robot's, as the world combines two (the robot taken as the
// default material: restitution 0).
double against_robot(combine_rule rule, double r) {
  r = std::min(1.0, std::max(0.0, r));
  switch (rule) {
  case combine_rule::max:
    return r;
  case combine_rule::average:
    return 0.5 * r;
  default: // product, min, geometric mean: 0
    return 0.0;
  }
}

// The part of polygon P inside the box [lo, hi] (Sutherland-Hodgman, plane by plane).
std::vector<vec3> clip(std::vector<vec3> p, const vec3 &lo, const vec3 &hi) {
  for (int axis = 0; axis < 3 && !p.empty(); ++axis)
    for (int side = 0; side < 2 && !p.empty(); ++side) {
      const auto at = [axis](const vec3 &v) { return axis == 0 ? v.x : (axis == 1 ? v.y : v.z); };
      const double limit = side == 0 ? at(lo) : at(hi);
      const auto in = [&](const vec3 &v) { return side == 0 ? at(v) >= limit : at(v) <= limit; };
      std::vector<vec3> out;
      for (std::size_t i = 0; i < p.size(); ++i) {
        const vec3 &a = p[i], &b = p[(i + 1) % p.size()];
        if (in(a))
          out.push_back(a);
        if (in(a) != in(b)) {
          const double t = (limit - at(a)) / (at(b) - at(a));
          out.push_back(a + (b - a) * t);
        }
      }
      p = std::move(out);
    }
  return p;
}

// A static box as one kinematic slab: its frame, half extents, world bounds.
struct slab {
  vec3 centre;
  quat rotation;
  vec3 half;
  vec3 lo, hi;
  vec3 normal; // a face's: out of its body
};

void bounds_of(slab &s) {
  vec3 c[8];
  corners(s.centre, s.rotation, s.half, c);
  s.lo = s.hi = c[0];
  for (const vec3 &p : c) {
    s.lo = {std::min(s.lo.x, p.x), std::min(s.lo.y, p.y), std::min(s.lo.z, p.z)};
    s.hi = {std::max(s.hi.x, p.x), std::max(s.hi.y, p.y), std::max(s.hi.z, p.z)};
  }
}

// Triangle (a, b, c), counter-clockwise from outside, as a slab `thick` behind it: a right
// triangle as the rectangle on its two legs (the rectangle it is half of), any other as the
// rectangle on its longest side. False for a triangle with no area.
bool slab_of(const vec3 &a, const vec3 &b, const vec3 &c, double thick, slab &out) {
  const vec3 n = vcross(b - a, c - a);
  const double twice = vlen(n);
  const double longest = std::max({vlen(b - a), vlen(c - b), vlen(a - c)});
  if (!(twice > 1e-9 * std::max(1.0, longest * longest)))
    return false;
  const vec3 w = n * (1.0 / twice);
  // P is the corner opposite the longest side, Q and R the others.
  const vec3 p[3] = {a, b, c};
  const double opp[3] = {vlen(c - b), vlen(a - c), vlen(b - a)};
  const int i = opp[0] >= opp[1] && opp[0] >= opp[2] ? 0 : (opp[1] >= opp[2] ? 1 : 2);
  const vec3 &P = p[i], &Q = p[(i + 1) % 3], &R = p[(i + 2) % 3];
  const vec3 pq = Q - P, pr = R - P;
  const double cosP = vdot(pq, pr) / (vlen(pq) * vlen(pr));
  const vec3 u = std::fabs(cosP) < 1e-3 ? vunit(pq) : vunit(R - Q);
  const vec3 v = vcross(w, u);
  double u0 = 0.0, u1 = 0.0, v0 = 0.0, v1 = 0.0;
  for (int k = 0; k < 3; ++k) {
    const vec3 d = p[k] - a;
    const double du = vdot(d, u), dv = vdot(d, v);
    u0 = std::min(u0, du), u1 = std::max(u1, du);
    v0 = std::min(v0, dv), v1 = std::max(v1, dv);
  }
  out.normal = w;
  out.rotation = from_axes(u, v, w);
  out.half = {0.5 * (u1 - u0), 0.5 * (v1 - v0), 0.5 * thick};
  out.centre = a + u * (0.5 * (u0 + u1)) + v * (0.5 * (v0 + v1)) - w * (0.5 * thick);
  bounds_of(out);
  return true;
}

// The same rectangle twice (both halves of one): its centre, its normal and its sides alike.
bool same_slab(const slab &x, const slab &y) {
  const double e = 1e-4;
  return vlen(x.centre - y.centre) < e && vdot(x.normal, y.normal) > 1.0 - 1e-6 &&
         std::fabs(std::max(x.half.x, x.half.y) - std::max(y.half.x, y.half.y)) < e &&
         std::fabs(std::min(x.half.x, x.half.y) - std::min(y.half.x, y.half.y)) < e;
}

} // namespace

mujoco_world_contact::mujoco_world_contact(world &w, mujoco_robot &r,
                                           const mujoco_contact_options &o)
    : _w(&w), _r(r), _o(o) {}

mujoco_world_contact::mujoco_world_contact(mujoco_robot &r, const mujoco_contact_options &o)
    : _r(r), _o(o) {}

void mujoco_world_contact::gather(int steps, std::vector<mujoco_slot_candidate> &out) const {
  if (!_w || _r.contact_slots() <= 0 || steps <= 0)
    return;
  const world &w = *_w;
  const double T = steps * _r.timestep();
  const combine_rule bounce = w.config().restitution;
  vec3 lo, hi;
  _r.bounds(lo, hi);
  const vec3 v = _r.base_velocity();

  // The moving bodies: each as one convex primitive about its centre of mass.
  const double reach = _o.reach + _o.speed * T;
  const vec3 out_by{reach, reach, reach};
  for (const outside_body &o : w.bodies_in(lo - out_by, hi + out_by)) {
    if (self.valid() && o.id == self)
      continue;
    const double radius = o.sphere ? o.radius : vlen(o.half_extents);
    const double gap =
        box_distance(lo, hi, o.centre) - radius - vlen(o.state.linear_velocity - v) * T;
    if (gap > _o.skin)
      continue;
    mujoco_slot_candidate c;
    c.gap = gap;
    mujoco_slot &s = c.slot;
    s.position = o.centre;
    s.rotation = o.rotation;
    mujoco_slot_geom &g = s.geoms[0];
    if (o.sphere) {
      g.shape = mujoco_slot_shape::sphere;
      g.size = {std::max(o.radius, 1e-3), 0.0, 0.0};
    } else {
      g.shape = mujoco_slot_shape::box;
      g.size = {std::max(o.half_extents.x, 1e-3), std::max(o.half_extents.y, 1e-3),
                std::max(o.half_extents.z, 1e-3)};
    }
    // Its material against the robot's: its friction decides (the slots' priority is highest).
    g.friction = std::max(0.0, o.friction);
    g.restitution = against_robot(bounce, o.restitution);
    const quat inv = qconj(o.rotation);
    s.mass = o.motion == motion_type::dynamic ? o.mass : 0.0;
    // A kinematic body goes its way, over the ground or through it, as in the world.
    s.ground = o.motion == motion_type::dynamic;
    s.com = qrot(inv, o.com - o.centre);
    s.inertia = o.inertia;
    s.inertia_rotation = qmul(inv, o.inertia_rotation);
    s.velocity = o.state.linear_velocity; // of its centre of mass
    s.spin = o.state.angular_velocity;
    c.body = o.id;
    c.mass = s.mass;
    c.com = o.com;
    if (keep_body && !keep_body(o, c))
      continue;
    out.push_back(c);
  }

  if (!_o.statics)
    return;
  // The static surfaces: within reach of the robot as it goes.
  const double sweep = vlen(v) * T;
  const double rs = _o.reach + sweep;
  const vec3 rs_by{rs, rs, rs};
  const double tol = _o.ground_tolerance;
  const vec3 qlo = lo - rs_by, qhi = hi + rs_by;
  const vec3 mid = (lo + hi) * 0.5;
  // At or under the robot's ground (NaN there: not).
  const auto grounded = [&](const vec3 &p) {
    const double g = _r.ground_height(p.x, p.y);
    return std::isfinite(g) && p.z <= g + tol;
  };
  // A face whose part near the robot (in the query's box) is all at or under the ground: the
  // ground, a floor, or something under them (its far corners may be off the robot's terrain).
  const auto on_ground = [&](std::vector<vec3> face) {
    const std::vector<vec3> near = clip(std::move(face), qlo, qhi);
    return std::all_of(near.begin(), near.end(), grounded);
  };
  std::vector<slab> seen;
  for (const static_face &f : w.static_faces(qlo, qhi, _o.max_faces)) {
    if (keep_static && !keep_static(f))
      continue;
    mujoco_slot_candidate c;
    c.face = true;
    c.body = f.body;
    mujoco_slot &s = c.slot;
    mujoco_slot_geom &g = s.geoms[0];
    g.friction = std::max(0.0, f.friction);
    g.restitution = against_robot(bounce, f.restitution);
    s.mass = 0.0; // it does not give
    s.ground = false;
    vec3 flo, fhi;
    if (f.type == static_face::kind::sphere) {
      if (grounded(f.centre + vec3{0.0, 0.0, f.radius}))
        continue;
      s.position = f.centre;
      g.shape = mujoco_slot_shape::sphere;
      g.size = {std::max(f.radius, 1e-3), 0.0, 0.0};
      const vec3 r{f.radius, f.radius, f.radius};
      flo = f.centre - r;
      fhi = f.centre + r;
    } else {
      slab b;
      if (f.type == static_face::kind::box) {
        bool above = false; // any of its faces, near the robot
        for (int axis = 0; axis < 3 && !above; ++axis)
          for (int sign = -1; sign <= 1 && !above; sign += 2) {
            std::vector<vec3> q;
            const double su[4] = {-1.0, -1.0, 1.0, 1.0}, sv[4] = {-1.0, 1.0, 1.0, -1.0};
            for (int k = 0; k < 4; ++k) {
              double c[3];
              c[axis] = sign;
              c[(axis + 1) % 3] = su[k];
              c[(axis + 2) % 3] = sv[k];
              q.push_back(f.centre +
                          qrot(f.rotation, vec3{c[0] * f.half_extents.x, c[1] * f.half_extents.y,
                                                c[2] * f.half_extents.z}));
            }
            above = !on_ground(std::move(q));
          }
        if (!above)
          continue; // a floor, or something under the ground
        b.centre = f.centre;
        b.rotation = f.rotation;
        b.half = f.half_extents;
        bounds_of(b);
      } else {
        if (on_ground({f.a, f.b, f.c}))
          continue; // the ground itself (a terrain's cell, a floor), or under it
        if (vdot(mid - f.a, vcross(f.b - f.a, f.c - f.a)) < 0.0)
          continue; // its back to the robot (a wall's far side): its slab would stand out of the
                    // near side of a wall thinner than it
        if (!slab_of(f.a, f.b, f.c, _o.slab, b))
          continue;
        if (std::any_of(seen.begin(), seen.end(), [&b](const slab &x) { return same_slab(x, b); }))
          continue; // the other half of a rectangle
        seen.push_back(b);
      }
      s.position = b.centre;
      s.rotation = b.rotation;
      g.shape = mujoco_slot_shape::box;
      g.size = {std::max(b.half.x, 1e-3), std::max(b.half.y, 1e-3), std::max(b.half.z, 1e-3)};
      flo = b.lo;
      fhi = b.hi;
    }
    c.gap = boxes_apart(lo, hi, flo, fhi) - sweep;
    if (c.gap > _o.skin)
      continue;
    c.com = s.position;
    out.push_back(c);
  }
}

int mujoco_world_contact::seat(std::vector<mujoco_slot_candidate> candidates) {
  _seated.clear();
  const int slots = _r.contact_slots();
  std::stable_sort(
      candidates.begin(), candidates.end(),
      [](const mujoco_slot_candidate &x, const mujoco_slot_candidate &y) { return x.gap < y.gap; });
  int next = 0;
  // The faces' slot being filled: its index in _seated, and its seats taken.
  int pack = -1, taken = 0;
  for (mujoco_slot_candidate &c : candidates) {
    if (!c.face) {
      if (next >= slots)
        continue;
      _seated.push_back({next++, std::move(c)});
      continue;
    }
    if (pack >= 0 && taken < mujoco_slot_geoms) { // a seat in the open slot, in its frame
      mujoco_slot &s = _seated[static_cast<std::size_t>(pack)].c.slot;
      mujoco_slot_geom g = c.slot.geoms[0];
      const quat inv = qconj(s.rotation);
      g.position = qrot(inv, c.slot.position - s.position);
      g.rotation = qmul(inv, c.slot.rotation);
      s.geoms[taken++] = g;
      continue;
    }
    if (next >= slots)
      continue;
    pack = static_cast<int>(_seated.size());
    taken = 1;
    _seated.push_back({next++, std::move(c)});
  }
  for (const seated &s : _seated)
    _r.set_slot(s.slot, s.c.slot);
  return next;
}

int mujoco_world_contact::fill(int steps) {
  std::vector<mujoco_slot_candidate> c;
  gather(steps, c);
  return seat(std::move(c));
}

std::vector<mujoco_world_touch> mujoco_world_contact::give_back() {
  std::vector<mujoco_world_touch> out;
  for (const seated &s : _seated) {
    const mujoco_slot_push p = _r.slot_push(s.slot);
    if (p.contacts == 0)
      continue;
    mujoco_world_touch t;
    t.body = s.c.body;
    t.face = s.c.face;
    t.tag = s.c.tag;
    t.impulse = p.impulse;
    t.moment = p.moment;
    t.point = p.point;
    t.peak_force = p.peak_force;
    t.contacts = p.contacts;
    if (_w && !s.c.face && s.c.give && s.c.body.valid()) {
      vec3 J = p.impulse, L = p.moment - vcross(s.c.com, p.impulse);
      // A body set into the robot (a respawn) is thrown out no faster than max_kick.
      const double j = vlen(J);
      if (s.c.mass > 0.0 && j > s.c.mass * _o.max_kick) {
        const double k = s.c.mass * _o.max_kick / j;
        J = J * k;
        L = L * k;
      }
      _w->add_outside_contact(s.c.body, self, J, L, p.point);
    }
    out.push_back(t);
  }
  _r.clear_slots();
  _seated.clear();
  return out;
}

void mujoco_link_candidates(const mujoco_robot &r, const mujoco_robot &other, bool same, int steps,
                            double skin, const std::function<int(int body)> &tag,
                            std::vector<mujoco_slot_candidate> &out) {
  if (r.contact_slots() <= 0 || steps <= 0)
    return;
  const double T = steps * r.timestep();
  vec3 lo, hi;
  r.bounds(lo, hi);
  const vec3 v = r.base_velocity();
  for (int body = 1; body < other.bodies() - other.contact_slots(); ++body) {
    mujoco_link l = other.link(body);
    if (l.geoms.empty() || !(l.mass > 0.0))
      continue;
    const double gap = box_distance(lo, hi, l.position) - l.reach - vlen(l.velocity - v) * T;
    if (gap > skin)
      continue;
    mujoco_slot_candidate k;
    k.gap = gap;
    mujoco_slot &s = k.slot;
    s.position = l.position;
    s.rotation = l.rotation;
    if (same) { // its own geoms, the largest first when there are more than a slot holds
      std::stable_sort(l.geoms.begin(), l.geoms.end(),
                       [](const mujoco_slot_geom &x, const mujoco_slot_geom &y) {
                         return vlen(x.position) > vlen(y.position);
                       });
      for (std::size_t i = 0; i < l.geoms.size() && i < mujoco_slot_geoms; ++i)
        s.geoms[i] = l.geoms[i];
    } else { // another model's: a sphere as far as its geoms reach
      s.geoms[0].shape = mujoco_slot_shape::sphere;
      s.geoms[0].size = {l.reach, 0.0, 0.0};
    }
    s.mass = l.mass;
    const double I = l.inertia > 0.0 ? l.inertia : 0.4 * l.mass * l.reach * l.reach;
    s.inertia = {I, I, I};
    s.com = qrot(qconj(l.rotation), l.com - l.position);
    s.velocity = l.velocity;
    s.spin = l.spin;
    s.weightless = true; // held up by its own robot's joints, on its own robot's ground
    s.ground = false;
    k.mass = l.mass;
    k.com = l.com;
    k.give = false; // its push goes to its own robot (the host's)
    k.tag = tag ? tag(body) : -1;
    out.push_back(k);
  }
}

} // namespace physics
} // namespace cvc
