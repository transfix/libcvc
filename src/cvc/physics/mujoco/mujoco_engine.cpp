/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// MuJoCo behind cvc::physics::mujoco_robot.
//
// This file is compiled as its own target (cvc_physics_mujoco, src/cvc/CMakeLists.txt) with
// mujoco::mujoco linked PRIVATE, so MuJoCo's headers reach only this translation unit. It sees the
// std-only cvc/physics headers and nothing else of libcvc.
//
// Rules:
//  - No process-wide state: no mju_user_* handlers, no plugin registration, no statics. The model
//    and the data are this object's; the model's actuator gains are rewritten in place when a mode
//    or gain changes, which touches no other robot.
//  - Readouts never move the trajectory. The last step's actuator forces and contacts are copied
//    out right after it; reading the current state (energies, body poses) runs mj_forward, which
//    writes only derived quantities, and the solver's warm start is put back around it.
//  - The terrain is a MuJoCo hfield in place of the model's floor geom, with the floor's contact
//    parameters. MuJoCo stores an hfield's elevations normalized to [0, 1] (it rescales whatever
//    it is given), so the geom sits at the lowest height and the field's size[2] is the range.
//    Its rows run along +y from the minimum y and its columns along +x, and each cell is split
//    from (r, c) to (r + 1, c + 1), as in cvc::height_field.
//  - Contact slots (mujoco_robot_options::contact_slots) are free bodies appended after the
//    robot's, each with kSeats box geoms compiled as placeholders. set_slot rewrites their model
//    entries in place (geom type, size, mesh, bounds, pose, contact bits, priority, friction; the
//    body's mass, inertia and its inverse weights) and their qpos and qvel; the collision driver
//    reads those per step. Their own contact bit (kept off the model's) lets a slot meet the robot
//    and the ground but no other slot, and they never use a body BVH (body_bvhadr -1), whose
//    compiled boxes would be the placeholders'. A cleared slot meets nothing and is held at the
//    origin at rest.

#include "../mujoco_engine.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <list>
#include <memory>
#include <mujoco/mujoco.h>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace cvc {
namespace physics {
namespace detail {

namespace {

constexpr const char *kTerrain = "cvc_terrain";
constexpr const char *kSlot = "cvc_slot_";
constexpr int kSeats = mujoco_slot_geoms;
constexpr int kMaxSlots = 64;
// A slot that does not give (a kinematic body): its mass, kg.
constexpr double kFixedMass = 1e7;
// A contact that decides its friction (a slot's geom, a robot geom on the ground's friction) with
// less than this slides without any: condim 1. MuJoCo's pyramidal cone regularizes its edges by
// 2 mu^2 R, so near mu = 0 its four edges are one row four times over, unregularized, and the
// solve runs away (a frictionless car into a G1 did).
constexpr double kSlideless = 0.02;
constexpr double kInf = std::numeric_limits<double>::infinity();
// The depth of the terrain's solid below its lowest point (MuJoCo's hfield size[3]), m.
constexpr double kTerrainBase = 1.0;
// A flat field's elevation range (MuJoCo's hfield size[2], which must be > 0). Its surface is at
// the lowest height whatever this is, but the field's bounding box reaches this far above it, and
// every geom inside that box is tested against the field's cells: 1 mm keeps that to the geoms at
// the ground (a 1 m range had the G1's whole legs tested, 3.6 times slower).
constexpr double kFlatRange = 1e-3;
// How far above the terrain the start is lifted once nothing reaches into it, m.
constexpr double kStartClearance = 1e-4;
// rest_on_terrain: how far down, and in what steps, a start clear of the terrain looks for it (m).
constexpr double kRestReach = 1.0;
constexpr double kRestStep = 0.02;

struct spec_free {
  void operator()(mjSpec *s) const { mj_deleteSpec(s); }
};
struct model_free {
  void operator()(mjModel *m) const { mj_deleteModel(m); }
};
struct data_free {
  void operator()(mjData *d) const { mj_deleteData(d); }
};

std::string name_of(const mjModel *m, int type, int id) {
  const char *n = mj_id2name(m, type, id);
  return n ? std::string(n) : std::string();
}

quat mul(const quat &a, const quat &b) {
  return {
      a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
      a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}

quat normalized(const quat &q) {
  const double n = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
  return {q.w / n, q.x / n, q.y / n, q.z / n};
}

// The shortest rotation taking +z to the unit vector n (n.z > -1).
quat tilt_to(const vec3 &n) { return normalized({1.0 + n.z, -n.y, n.x, 0.0}); }

vec3 rotate(const quat &q, const vec3 &v) {
  const quat p = mul(mul(q, {0.0, v.x, v.y, v.z}), {q.w, -q.x, -q.y, -q.z});
  return {p.x, p.y, p.z};
}

double dot(const mjtNum *a, const std::vector<mjtNum> &b) {
  double s = 0.0;
  for (std::size_t i = 0; i < b.size(); ++i)
    s += a[i] * b[i];
  return s;
}

// Raise the geom `floor` by `height` (m).
void raise_floor(mjSpec *s, const std::string &floor, double height) {
  mjsElement *fe = mjs_findElement(s, mjOBJ_GEOM, floor.c_str());
  if (!fe)
    throw std::runtime_error("no geom named '" + floor + "' to raise to the floor's height");
  mjs_asGeom(fe)->pos[2] += height;
}

// Weld payload P to its body: a body of its own with a solid box's inertia (even density), and no
// geoms, so it touches nothing.
void add_payload(mjSpec *s, const mujoco_payload &p) {
  mjsBody *parent = mjs_findBody(s, p.body.c_str());
  if (!parent)
    throw std::runtime_error("no body named '" + p.body + "' to carry payload '" + p.name + "'");
  if (mjs_findBody(s, p.name.c_str()))
    throw std::runtime_error("payload '" + p.name + "': a body already has that name");
  mjsBody *b = mjs_addBody(parent, nullptr);
  if (!b || mjs_setName(b->element, p.name.c_str()) != 0)
    throw std::runtime_error("payload '" + p.name + "': MuJoCo could not add it");
  b->pos[0] = p.pos.x;
  b->pos[1] = p.pos.y;
  b->pos[2] = p.pos.z;
  b->mass = p.mass;
  b->ipos[0] = b->ipos[1] = b->ipos[2] = 0.0;
  b->iquat[0] = 1.0;
  b->iquat[1] = b->iquat[2] = b->iquat[3] = 0.0;
  const double k = p.mass / 3.0, x2 = p.half.x * p.half.x, y2 = p.half.y * p.half.y,
               z2 = p.half.z * p.half.z;
  b->inertia[0] = k * (y2 + z2);
  b->inertia[1] = k * (x2 + z2);
  b->inertia[2] = k * (x2 + y2);
  b->explicitinertial = 1;
}

bool same(const vec3 &a, const vec3 &b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
bool same(const std::vector<mujoco_payload> &a, const std::vector<mujoco_payload> &b) {
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i)
    if (a[i].body != b[i].body || a[i].name != b[i].name || a[i].mass != b[i].mass ||
        !same(a[i].pos, b[i].pos) || !same(a[i].half, b[i].half))
      return false;
  return true;
}

// Replace the geom `floor` with an hfield geom holding `g`, in the world body, with the floor's
// contact and visual parameters.
void add_terrain(mjSpec *s, const std::string &floor, const mujoco_grid &g) {
  mjsElement *fe = mjs_findElement(s, mjOBJ_GEOM, floor.c_str());
  if (!fe)
    throw std::runtime_error("no geom named '" + floor + "' to replace with the terrain");
  const mjsGeom *f = mjs_asGeom(fe);
  mjsGeom keep = *f; // the numbers; the strings are copied below, before the floor goes
  const std::string material = f->material ? mjs_getString(f->material) : "";
  if (mjs_delete(s, fe) != 0)
    throw std::runtime_error("could not remove the floor geom '" + floor + "'");

  const auto mm = std::minmax_element(g.heights.begin(), g.heights.end());
  const double lo = *mm.first, hi = *mm.second;
  mjsHField *hf = mjs_addHField(s);
  mjs_setName(hf->element, kTerrain);
  hf->nrow = g.rows;
  hf->ncol = g.cols;
  hf->size[0] = 0.5 * g.dx * (g.cols - 1);
  hf->size[1] = 0.5 * g.dy * (g.rows - 1);
  hf->size[2] = hi > lo ? hi - lo : kFlatRange; // a flat field normalizes to 0 whatever this is
  hf->size[3] = kTerrainBase;
  mjs_setFloat(hf->userdata, g.heights.data(), static_cast<int>(g.heights.size()));

  mjsGeom *t = mjs_addGeom(mjs_findBody(s, "world"), nullptr);
  mjs_setName(t->element, kTerrain);
  t->type = mjGEOM_HFIELD;
  mjs_setString(t->hfieldname, kTerrain);
  t->pos[0] = g.x0 + hf->size[0];
  t->pos[1] = g.y0 + hf->size[1];
  t->pos[2] = lo;
  t->contype = keep.contype;
  t->conaffinity = keep.conaffinity;
  t->condim = keep.condim;
  t->priority = keep.priority;
  std::copy(keep.friction, keep.friction + 3, t->friction);
  t->solmix = keep.solmix;
  std::copy(keep.solref, keep.solref + mjNREF, t->solref);
  std::copy(keep.solimp, keep.solimp + mjNIMP, t->solimp);
  t->margin = keep.margin;
  t->gap = keep.gap;
  t->group = keep.group;
  std::copy(keep.rgba, keep.rgba + 4, t->rgba);
  if (!material.empty())
    mjs_setString(t->material, material.c_str());
}

// N contact slots after everything else in the world body: free bodies of kSeats box geoms each,
// with placeholder frames (none the same as its body's, so kinematics always reads their poses)
// and an inertia off the body's frame for the same reason. They meet nothing until set_slot
// gives them contact bits. Every keyframe gets each slot's start (at the origin, at rest).
void add_slots(mjSpec *s, int n) {
  mjsBody *world = mjs_findBody(s, "world");
  for (int k = 0; k < n; ++k) {
    mjsBody *b = mjs_addBody(world, nullptr);
    mjs_setName(b->element, (std::string(kSlot) + std::to_string(k)).c_str());
    b->mass = 1.0;
    b->ipos[0] = 0.01, b->ipos[1] = 0.02, b->ipos[2] = 0.03;
    b->iquat[0] = 0.9, b->iquat[1] = 0.1, b->iquat[2] = 0.2, b->iquat[3] = 0.3;
    b->inertia[0] = 0.1, b->inertia[1] = 0.2, b->inertia[2] = 0.3;
    b->explicitinertial = 1;
    b->simple = 0;
    mjsJoint *j = mjs_addFreeJoint(b);
    j->align = mjALIGNFREE_FALSE;
    for (int i = 0; i < kSeats; ++i) {
      mjsGeom *g = mjs_addGeom(b, nullptr);
      g->type = mjGEOM_BOX;
      g->size[0] = g->size[1] = g->size[2] = 0.05;
      g->pos[0] = 0.01 * (i + 1);
      g->quat[0] = 0.9, g->quat[1] = 0.1, g->quat[2] = 0.2, g->quat[3] = 0.3;
      g->contype = 0;
      g->conaffinity = 0;
      g->condim = 3;
      g->mass = 0.0;
      g->density = 0.0;
      g->group = 5;
    }
  }
  // Each keyframe that gives qpos or qvel gives the slots' too.
  for (mjsElement *e = mjs_firstElement(s, mjOBJ_KEY); e; e = mjs_nextElement(s, e)) {
    mjsKey *key = mjs_asKey(e);
    int nq = 0, nv = 0;
    const double *q = mjs_getDouble(key->qpos, &nq);
    const double *v = mjs_getDouble(key->qvel, &nv);
    if (nq > 0) {
      std::vector<double> qq(q, q + nq);
      for (int k = 0; k < n; ++k)
        qq.insert(qq.end(), {0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0});
      mjs_setDouble(key->qpos, qq.data(), static_cast<int>(qq.size()));
    }
    if (nv > 0) {
      std::vector<double> vv(v, v + nv);
      vv.resize(vv.size() + 6 * static_cast<std::size_t>(n), 0.0);
      mjs_setDouble(key->qvel, vv.data(), static_cast<int>(vv.size()));
    }
  }
}

// One single-joint actuator, as this robot drives it.
struct actuator_info {
  int joint = -1, qpos = -1, qvel = -1;
  double gear = 1.0;
  double fmin = -kInf, fmax = kInf; // N m
  bool joint_limited = false;       // and its range, rad
  double jmin = 0.0, jmax = 0.0;
  actuator_mode mode = actuator_mode::torque;
  double kp = 0.0, kd = 0.0;
};

// What a compiled model was built from: the MJCF (its path and its own text), the ground put in
// its floor's place, the payloads added to it, and the options that go into the compile.
struct model_key {
  std::string model, text, floor;
  bool has_grid = false;
  mujoco_grid grid;
  double floor_height = 0.0, timestep = 0.0;
  std::string integrator;
  bool energy = false;
  std::vector<mujoco_payload> payloads;
  int slots = 0;

  bool operator==(const model_key &k) const {
    return model == k.model && text == k.text && floor == k.floor && has_grid == k.has_grid &&
           grid.rows == k.grid.rows && grid.cols == k.grid.cols && grid.x0 == k.grid.x0 &&
           grid.y0 == k.grid.y0 && grid.dx == k.grid.dx && grid.dy == k.grid.dy &&
           grid.heights == k.grid.heights && floor_height == k.floor_height &&
           timestep == k.timestep && integrator == k.integrator && energy == k.energy &&
           same(payloads, k.payloads) && slots == k.slots;
  }
};

// The models this process compiled last, newest first.
constexpr std::size_t kCompiledModels = 4;
// How many models this process has compiled (mujoco_robot::models_compiled).
std::atomic<std::uint64_t> models_compiled_count{0};

// The model O asks for, compiled: parsed from its MJCF (the meshes it names loaded, collision
// hulls built), the floor given its ground, compiled. That is most of the cost of building a
// robot (about 300 ms for the G1), and every robot built from the same MJCF, ground and options
// gets the same model; so the last few are kept, and a robot built again from what one was built
// from copies it (mj_copyModel, the same numbers) instead. The MJCF's own text is part of what it
// was built from (a file rewritten under the same name is compiled again); the files it includes
// and the meshes it names are taken to stay as they were while the process runs.
std::shared_ptr<const mjModel> compiled_model(const mujoco_robot_options &o,
                                              const mujoco_grid *grid) {
  model_key k;
  k.model = o.model;
  if (std::ifstream f{o.model, std::ios::binary})
    k.text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  k.floor = o.floor;
  k.has_grid = grid != nullptr;
  if (grid)
    k.grid = *grid;
  else
    k.floor_height = o.floor_height;
  k.timestep = o.timestep;
  k.integrator = o.integrator;
  k.energy = o.energy;
  k.payloads = o.payloads;
  k.slots = o.contact_slots;
  // The cells are not part of the model (only the ground's friction reads them).
  k.grid.cells.clear();

  static std::mutex mu;
  static std::list<std::pair<model_key, std::shared_ptr<const mjModel>>> kept;
  const std::lock_guard<std::mutex> lock(mu);
  for (auto it = kept.begin(); it != kept.end(); ++it)
    if (it->first == k) {
      kept.splice(kept.begin(), kept, it);
      return kept.front().second;
    }
  char err[1024] = "";
  std::unique_ptr<mjSpec, spec_free> spec(mj_parseXML(o.model.c_str(), nullptr, err, sizeof err));
  if (!spec)
    throw std::runtime_error(o.model + ": " + err);
  if (grid)
    add_terrain(spec.get(), o.floor, *grid);
  else if (o.floor_height != 0.0)
    raise_floor(spec.get(), o.floor, o.floor_height);
  for (const mujoco_payload &p : o.payloads)
    add_payload(spec.get(), p);
  if (o.timestep > 0.0)
    spec->option.timestep = o.timestep;
  if (o.integrator == "euler")
    spec->option.integrator = mjINT_EULER;
  else if (o.integrator == "rk4")
    spec->option.integrator = mjINT_RK4;
  else if (o.integrator == "implicit")
    spec->option.integrator = mjINT_IMPLICIT;
  else if (o.integrator == "implicitfast")
    spec->option.integrator = mjINT_IMPLICITFAST;
  else if (!o.integrator.empty())
    throw std::runtime_error("unknown integrator '" + o.integrator +
                             "' (euler, rk4, implicit, implicitfast)");
  if (o.energy)
    spec->option.enableflags |= mjENBL_ENERGY;
  if (o.contact_slots > 0)
    add_slots(spec.get(), o.contact_slots);
  mjModel *m = mj_compile(spec.get(), nullptr);
  if (!m)
    throw std::runtime_error(o.model + ": " + mjs_getError(spec.get()));
  std::shared_ptr<const mjModel> compiled(m, model_free{});
  ++models_compiled_count;
  kept.emplace_front(std::move(k), compiled);
  if (kept.size() > kCompiledModels)
    kept.pop_back();
  return compiled;
}

class engine final : public mujoco_engine {
public:
  engine(const mujoco_robot_options &o, const mujoco_grid *grid, const mujoco_ground &ground) {
    // Its own copy: the per-joint settings below change it.
    const std::shared_ptr<const mjModel> compiled = compiled_model(o, grid);
    _m.reset(mj_copyModel(nullptr, compiled.get()));
    if (!_m)
      throw std::runtime_error(o.model + ": MuJoCo could not copy its compiled model");
    _d.reset(mj_makeData(_m.get()));
    if (!_d)
      throw std::runtime_error(o.model + ": MuJoCo could not allocate its data");
    mjModel *m = _m.get();
    mjData *d = _d.get();
    lay_out_slots(o);

    if (m->nout != m->nu || m->nactuator != m->nu)
      throw std::runtime_error(o.model + ": every actuator must have one control and one output");
    _act.resize(static_cast<std::size_t>(m->nu));
    for (int i = 0; i < m->nu; ++i) {
      actuator_info &a = _act[static_cast<std::size_t>(i)];
      if (m->actuator_trntype[i] != mjTRN_JOINT)
        throw std::runtime_error(o.model + ": actuator '" + name_of(m, mjOBJ_ACTUATOR, i) +
                                 "' does not drive a joint");
      a.joint = m->actuator_trnid[2 * i];
      const int type = m->jnt_type[a.joint];
      if (type != mjJNT_HINGE && type != mjJNT_SLIDE)
        throw std::runtime_error(o.model + ": actuator '" + name_of(m, mjOBJ_ACTUATOR, i) +
                                 "' drives a joint with more than one degree of freedom");
      a.qpos = m->jnt_qposadr[a.joint];
      a.qvel = m->jnt_dofadr[a.joint];
      a.gear = m->actuator_gear[6 * i];
      if (m->actuator_forcelimited[i]) {
        a.fmin = m->actuator_forcerange[2 * i];
        a.fmax = m->actuator_forcerange[2 * i + 1];
      } else if (m->actuator_gaintype[i] == mjGAIN_FIXED &&
                 m->actuator_biastype[i] == mjBIAS_NONE && m->actuator_ctrllimited[i]) {
        const double g = m->actuator_gainprm[mjNGAIN * i];
        const double u0 = g * m->actuator_ctrlrange[2 * i],
                     u1 = g * m->actuator_ctrlrange[2 * i + 1];
        a.fmin = std::min(u0, u1);
        a.fmax = std::max(u0, u1);
      }
      a.joint_limited = m->jnt_limited[a.joint] != 0;
      a.jmin = m->jnt_range[2 * a.joint];
      a.jmax = m->jnt_range[2 * a.joint + 1];
      a.kp = o.kp;
      a.kd = o.kd;
    }
    _clamp_targets = o.clamp_targets;
    _align = o.align_to_terrain;
    _rest = o.rest_on_terrain;
    // The per-joint settings: joint parameters in the model now (as a policy's trainer set them on
    // its compiled model), start angles once the keyframe is in, gains on the joint's actuator.
    std::vector<std::pair<int, double>> angles;
    for (const mujoco_joint_setting &s : o.joints) {
      const int j = mj_name2id(m, mjOBJ_JOINT, s.joint.c_str());
      if (j < 0)
        throw std::runtime_error(o.model + ": no joint named '" + s.joint + "'");
      if (m->jnt_type[j] != mjJNT_HINGE && m->jnt_type[j] != mjJNT_SLIDE)
        throw std::runtime_error(o.model + ": joint '" + s.joint +
                                 "' has more than one degree of freedom");
      const int dof = m->jnt_dofadr[j];
      if (!std::isnan(s.armature))
        m->dof_armature[dof] = s.armature;
      if (!std::isnan(s.damping))
        m->dof_damping[dof] = s.damping;
      if (!std::isnan(s.frictionloss))
        m->dof_frictionloss[dof] = s.frictionloss;
      if (!std::isnan(s.angle))
        angles.emplace_back(m->jnt_qposadr[j], s.angle);
      if (!std::isnan(s.kp) || !std::isnan(s.kd)) {
        bool found = false;
        for (actuator_info &a : _act)
          if (a.joint == j) {
            found = true;
            if (!std::isnan(s.kp))
              a.kp = s.kp;
            if (!std::isnan(s.kd))
              a.kd = s.kd;
          }
        if (!found)
          throw std::runtime_error(o.model + ": servo gains for joint '" + s.joint +
                                   "', which no actuator drives");
      }
    }
    for (int j = 0; j < m->njnt; ++j)
      if (m->jnt_type[j] == mjJNT_FREE && m->jnt_bodyid[j] < _slot_body0) {
        _free = j;
        break;
      }
    if (grid) {
      _terrain = mj_name2id(m, mjOBJ_GEOM, kTerrain);
      _grid_rows = grid->rows;
      _grid_cols = grid->cols;
      _grid_x0 = grid->x0;
      _grid_y0 = grid->y0;
      _grid_dx = grid->dx;
      _grid_dy = grid->dy;
      if (grid->cells.size() ==
          static_cast<std::size_t>(grid->rows - 1) * static_cast<std::size_t>(grid->cols - 1))
        _cells = grid->cells;
    }

    if (!o.keyframe.empty()) {
      const int key = mj_name2id(m, mjOBJ_KEY, o.keyframe.c_str());
      if (key < 0)
        throw std::runtime_error(o.model + ": no keyframe named '" + o.keyframe + "'");
      mj_resetDataKeyframe(m, d, key);
    } else {
      mj_resetData(m, d);
    }
    for (const auto &qa : angles)
      d->qpos[qa.first] = qa.second;
    if (_free >= 0) { // the keyframe's base, which every placing starts from
      const mjtNum *q = d->qpos + m->jnt_qposadr[_free];
      _key_height = q[2];
      _key_rotation = {q[3], q[4], q[5], q[6]};
    }
    park_slots();
    place(ground, o.yaw);
    for (int i = 0; i < m->nu; ++i)
      set_mode(i, o.mode);
    mj_forward(m, d);
    _fresh = true;
    if (energy_on())
      _books.energy_start = robot_energy().total();
    _start = save();
  }

  int nq() const override { return _nq_robot; }
  int nv() const override { return _nv_robot; }
  int actuators() const override { return static_cast<int>(_m->nu); }
  int bodies() const override { return static_cast<int>(_m->nbody); }
  int geoms() const override { return static_cast<int>(_m->ngeom); }
  int actuator(const std::string &n) const override {
    return mj_name2id(_m.get(), mjOBJ_ACTUATOR, n.c_str());
  }
  int body(const std::string &n) const override {
    return mj_name2id(_m.get(), mjOBJ_BODY, n.c_str());
  }
  int geom(const std::string &n) const override {
    return mj_name2id(_m.get(), mjOBJ_GEOM, n.c_str());
  }
  int joint(const std::string &n) const override {
    return mj_name2id(_m.get(), mjOBJ_JOINT, n.c_str());
  }
  std::string actuator_name(int i) const override { return name_of(_m.get(), mjOBJ_ACTUATOR, i); }
  std::string body_name(int b) const override { return name_of(_m.get(), mjOBJ_BODY, b); }
  std::string geom_name(int g) const override { return name_of(_m.get(), mjOBJ_GEOM, g); }
  int geom_body(int g) const override { return _m->geom_bodyid[g]; }
  int body_parent(int b) const override { return _m->body_parentid[b]; }
  int terrain_geom() const override { return _terrain; }
  int actuator_joint(int i) const override { return at(i).joint; }
  int actuator_qpos(int i) const override { return at(i).qpos; }
  int actuator_qvel(int i) const override { return at(i).qvel; }
  double force_min(int i) const override { return at(i).fmin; }
  double force_max(int i) const override { return at(i).fmax; }
  double joint_min(int i) const override { return at(i).joint_limited ? at(i).jmin : -kInf; }
  double joint_max(int i) const override { return at(i).joint_limited ? at(i).jmax : kInf; }
  double mass() const override {
    double sum = 0.0;
    for (int b = 1; b < _slot_body0; ++b)
      sum += _m->body_mass[b];
    return sum;
  }
  double timestep() const override { return _m->opt.timestep; }
  double time() const override { return _d->time; }

  void set_mode(int i, actuator_mode mode) override {
    actuator_info &a = at(i);
    a.mode = mode;
    write(i);
    _d->ctrl[i] = mode == actuator_mode::position ? a.gear * _d->qpos[a.qpos] : 0.0;
  }
  actuator_mode mode(int i) const override { return at(i).mode; }
  void set_gains(int i, double kp, double kd) override {
    at(i).kp = kp;
    at(i).kd = kd;
    write(i);
  }
  double kp(int i) const override { return at(i).kp; }
  double kd(int i) const override { return at(i).kd; }
  void command(int i, double u) override { _d->ctrl[i] = u; }
  std::vector<double> commands() const override {
    return std::vector<double>(_d->ctrl, _d->ctrl + _m->nu);
  }
  void hold() override {
    for (int i = 0; i < _m->nu; ++i) {
      const actuator_info &a = at(i);
      if (a.mode == actuator_mode::position)
        _d->ctrl[i] = a.gear * _d->qpos[a.qpos];
    }
  }

  void apply_wrench(int b, const vec3 &f, const vec3 &t) override {
    mjtNum *x = _d->xfrc_applied + 6 * b;
    x[0] = f.x, x[1] = f.y, x[2] = f.z;
    x[3] = t.x, x[4] = t.y, x[5] = t.z;
  }
  void clear_wrenches() override {
    std::fill(_d->xfrc_applied, _d->xfrc_applied + 6 * _m->nbody, 0.0);
  }
  vec3 body_com(int b) override {
    refresh();
    const mjtNum *p = _d->xipos + 3 * b;
    return {p[0], p[1], p[2]};
  }
  void set_air(mujoco_air air) override {
    _air = std::move(air);
    _air_f = _air_t = vec3{};
  }
  vec3 air_force() const override { return _air_f; }
  vec3 air_torque() const override { return _air_t; }

  void step() override {
    mjModel *m = _m.get();
    mjData *d = _d.get();
    const std::size_t nv = static_cast<std::size_t>(m->nv);
    _v0.assign(d->qvel, d->qvel + nv);
    const int bad = bad_count();
    const bool air = static_cast<bool>(_air);
    const bool held = holds_slots();
    // The air's wrench, and the lift that keeps a weightless slot up, are this step's only: the
    // pushes as they were given go back when the step ends, however it ends (a throw too), unless
    // MuJoCo reset the state, which clears them with or without air. Without this the wrench
    // would stay in xfrc_applied and add up step by step.
    struct put_back {
      engine &e;
      bool on;
      int bad;
      ~put_back() {
        if (!on)
          return;
        const bool reset = e.bad_count() != bad && !(e._m->opt.disableflags & mjDSBL_AUTORESET);
        if (!reset)
          std::copy(e._user.begin(), e._user.end(), e._d->xfrc_applied);
      }
    } guard{*this, air || held, bad};
    if (air || held) // the pushes as given, first: what the step puts back, whatever happens after
      _user.assign(d->xfrc_applied, d->xfrc_applied + 6 * static_cast<std::size_t>(m->nbody));
    if (air)
      push_air();
    if (held)
      hold_slots();
    if (!_mu.empty()) {
      if (!air) // push_air placed the geoms already
        mj_kinematics(m, d);
      ground_friction();
    }
    mj_step(m, d);
    if (bad_count() != bad)
      throw std::runtime_error("MuJoCo found the state unusable (NaN or a runaway value in qpos, "
                               "qvel or qacc) and reset it, at t = " +
                               std::to_string(d->time));
    book(); // the air's wrench with apply_wrench's, as external work
    read_back();
    collect_slots();
    park_idle_slots();
    _fresh = false;
  }

  std::vector<double> qpos() const override {
    return std::vector<double>(_d->qpos, _d->qpos + _m->nq);
  }
  std::vector<double> qvel() const override {
    return std::vector<double>(_d->qvel, _d->qvel + _m->nv);
  }
  vec3 base_position() override {
    if (_free < 0)
      return body_position(1);
    const mjtNum *q = _d->qpos + _m->jnt_qposadr[_free];
    return {q[0], q[1], q[2]};
  }
  quat base_rotation() override {
    if (_free < 0)
      return body_rotation(1);
    const mjtNum *q = _d->qpos + _m->jnt_qposadr[_free] + 3;
    return {q[0], q[1], q[2], q[3]};
  }
  vec3 base_velocity() override {
    if (_free < 0)
      return {};
    const mjtNum *v = _d->qvel + _m->jnt_dofadr[_free];
    return {v[0], v[1], v[2]};
  }
  vec3 base_spin() override {
    if (_free < 0)
      return {};
    const mjtNum *w = _d->qvel + _m->jnt_dofadr[_free] + 3;
    return rotate(base_rotation(), {w[0], w[1], w[2]}); // MuJoCo keeps it in body axes
  }
  vec3 body_position(int b) override {
    refresh();
    const mjtNum *p = _d->xpos + 3 * b;
    return {p[0], p[1], p[2]};
  }
  quat body_rotation(int b) override {
    refresh();
    const mjtNum *q = _d->xquat + 4 * b;
    return {q[0], q[1], q[2], q[3]};
  }
  vec3 geom_position(int g) override {
    refresh();
    const mjtNum *p = _d->geom_xpos + 3 * g;
    return {p[0], p[1], p[2]};
  }

  void set_state(const std::vector<double> &qpos, const std::vector<double> &qvel) override {
    std::copy(qpos.begin(), qpos.end(), _d->qpos);
    std::copy(qvel.begin(), qvel.end(), _d->qvel);
    _forces.clear();
    _contacts.clear();
    _constraint.clear();
    _fresh = false;
    refresh();
    _books = mujoco_books{};
    if (energy_on())
      _books.energy_start = _d->energy[0] + _d->energy[1];
  }
  std::vector<double> accelerations(bool constraints) override {
    _fresh = false; // they depend on the commands and pushes too, which refresh() does not track
    refresh();
    const mjtNum *a = constraints ? _d->qacc : _d->qacc_smooth;
    return std::vector<double>(a, a + _m->nv);
  }
  std::vector<double> mass_matrix() override {
    refresh();
    const std::size_t nv = static_cast<std::size_t>(_m->nv);
    std::vector<double> M(nv * nv);
    mj_fullM(_m.get(), _d.get(), M.data());
    return M;
  }

  std::vector<double> actuator_forces() const override { return _forces; }
  std::vector<mujoco_contact> contacts() const override { return _contacts; }
  std::vector<double> constraint_forces() const override { return _constraint; }

  bool energy_on() const override { return (_m->opt.enableflags & mjENBL_ENERGY) != 0; }
  mujoco_energy energy() override {
    refresh();
    return robot_energy();
  }
  mujoco_books books() override {
    mujoco_books b = _books;
    if (energy_on())
      b.energy_now = energy().total();
    return b;
  }

  mujoco_snapshot save() const override {
    mujoco_snapshot s;
    s.state.resize(static_cast<std::size_t>(mj_stateSize(_m.get(), mjSTATE_INTEGRATION)));
    mj_getState(_m.get(), _d.get(), s.state.data(), mjSTATE_INTEGRATION);
    for (const actuator_info &a : _act) {
      s.modes.push_back(static_cast<std::uint8_t>(a.mode));
      s.kp.push_back(a.kp);
      s.kd.push_back(a.kd);
    }
    s.books = _books;
    return s;
  }
  void restore(const mujoco_snapshot &s) override {
    if (s.state.size() != static_cast<std::size_t>(mj_stateSize(_m.get(), mjSTATE_INTEGRATION)) ||
        s.modes.size() != _act.size() || s.kp.size() != _act.size() || s.kd.size() != _act.size())
      throw std::runtime_error("the snapshot is not this robot's");
    mj_setState(_m.get(), _d.get(), s.state.data(), mjSTATE_INTEGRATION);
    for (std::size_t i = 0; i < _act.size(); ++i) {
      _act[i].mode = static_cast<actuator_mode>(s.modes[i]);
      _act[i].kp = s.kp[i];
      _act[i].kd = s.kd[i];
      write(static_cast<int>(i));
    }
    _books = s.books;
    _forces.clear();
    _contacts.clear();
    _constraint.clear();
    clear_all_slots(); // the model's slots are not in a snapshot: none, and each at rest
    _fresh = false;
  }
  void reset() override { restore(_start); }
  void reset_at(const mujoco_ground &ground, double yaw) override {
    restore(_start);
    place(ground, yaw);
    mj_forward(_m.get(), _d.get());
    _fresh = true;
    _books = mujoco_books{};
    if (energy_on())
      _books.energy_start = robot_energy().total();
  }

  void move_base(const vec3 &by, double turn) override {
    if (_free < 0)
      return;
    const double e0 = energy_on() ? energy().total() : 0.0;
    mjModel *m = _m.get();
    mjData *d = _d.get();
    mjtNum *q = d->qpos + m->jnt_qposadr[_free];
    mjtNum *v = d->qvel + m->jnt_dofadr[_free];
    q[0] += by.x;
    q[1] += by.y;
    q[2] += by.z;
    const quat t{std::cos(0.5 * turn), 0.0, 0.0, std::sin(0.5 * turn)};
    const quat r = normalized(mul(t, quat{q[3], q[4], q[5], q[6]}));
    q[3] = r.w, q[4] = r.x, q[5] = r.y, q[6] = r.z;
    const double c = std::cos(turn), s = std::sin(turn);
    const double vx = v[0], vy = v[1];
    v[0] = c * vx - s * vy;
    v[1] = s * vx + c * vy;
    _fresh = false;
    _contacts.clear(); // the last step's, where it was
    if (energy_on())
      _books.energy_start += energy().total() - e0;
  }

  void set_state(const std::vector<double> &qpos, const std::vector<double> &qvel) override {
    const double e0 = energy_on() ? energy().total() : 0.0;
    mjData *d = _d.get();
    std::copy(qpos.begin(), qpos.end(), d->qpos);
    if (qvel.empty())
      std::fill(d->qvel, d->qvel + _nv_robot, 0.0);
    else
      std::copy(qvel.begin(), qvel.end(), d->qvel);
    if (_free >= 0) { // a unit rotation
      mjtNum *q = d->qpos + _m->jnt_qposadr[_free] + 3;
      const quat r = normalized(quat{q[0], q[1], q[2], q[3]});
      q[0] = r.w, q[1] = r.x, q[2] = r.y, q[3] = r.z;
    }
    _fresh = false;
    _contacts.clear();
    if (energy_on())
      _books.energy_start += energy().total() - e0;
  }
  int base_qpos() const override { return _free < 0 ? -1 : _m->jnt_qposadr[_free]; }
  int base_qvel() const override { return _free < 0 ? -1 : _m->jnt_dofadr[_free]; }

  // --- contact slots ---------------------------------------------------------------------------

  int slots() const override { return static_cast<int>(_slots.size()); }

  void set_slot(int k, const mujoco_slot &s) override {
    mjModel *m = _m.get();
    mjData *d = _d.get();
    slot_info &si = _slots.at(static_cast<std::size_t>(k));
    const int b = si.body;
    // The geoms: each seat's shape, frame and contact parameters.
    double reach = 0.0; // the farthest any geom reaches from the slot's frame (m)
    bool any = false;
    for (int i = 0; i < kSeats; ++i) {
      const int g = m->body_geomadr[b] + i;
      const mujoco_slot_geom &sg = s.geoms[i];
      if (sg.shape == mujoco_slot_shape::none) {
        idle_geom(g);
        continue;
      }
      any = true;
      mjtNum *size = m->geom_size + 3 * g, *aabb = m->geom_aabb + 6 * g;
      std::fill(aabb, aabb + 6, 0.0);
      std::fill(size, size + 3, 0.0);
      m->geom_dataid[g] = -1;
      switch (sg.shape) {
      case mujoco_slot_shape::box:
        m->geom_type[g] = mjGEOM_BOX;
        size[0] = aabb[3] = sg.size.x;
        size[1] = aabb[4] = sg.size.y;
        size[2] = aabb[5] = sg.size.z;
        m->geom_rbound[g] =
            std::sqrt(sg.size.x * sg.size.x + sg.size.y * sg.size.y + sg.size.z * sg.size.z);
        break;
      case mujoco_slot_shape::sphere:
        m->geom_type[g] = mjGEOM_SPHERE;
        size[0] = aabb[3] = aabb[4] = aabb[5] = sg.size.x;
        m->geom_rbound[g] = sg.size.x;
        break;
      case mujoco_slot_shape::capsule:
      case mujoco_slot_shape::cylinder: {
        const bool capsule = sg.shape == mujoco_slot_shape::capsule;
        m->geom_type[g] = capsule ? mjGEOM_CAPSULE : mjGEOM_CYLINDER;
        size[0] = aabb[3] = aabb[4] = sg.size.x;
        size[1] = sg.size.y;
        aabb[5] = capsule ? sg.size.y + sg.size.x : sg.size.y;
        m->geom_rbound[g] = capsule ? sg.size.y + sg.size.x
                                    : std::sqrt(sg.size.x * sg.size.x + sg.size.y * sg.size.y);
        break;
      }
      case mujoco_slot_shape::model: {
        const int from = sg.geom;
        if (from < 0 || from >= m->ngeom || m->geom_bodyid[from] >= _slot_body0 ||
            m->geom_type[from] == mjGEOM_PLANE || m->geom_type[from] == mjGEOM_HFIELD ||
            m->geom_type[from] == mjGEOM_SDF)
          throw std::invalid_argument("a slot geom of the model's must be a robot's convex geom");
        m->geom_type[g] = m->geom_type[from];
        m->geom_dataid[g] = m->geom_dataid[from];
        std::copy(m->geom_size + 3 * from, m->geom_size + 3 * from + 3, size);
        std::copy(m->geom_aabb + 6 * from, m->geom_aabb + 6 * from + 6, aabb);
        m->geom_rbound[g] = m->geom_rbound[from];
        break;
      }
      default:
        break;
      }
      mjtNum *pos = m->geom_pos + 3 * g, *gq = m->geom_quat + 4 * g;
      pos[0] = sg.position.x, pos[1] = sg.position.y, pos[2] = sg.position.z;
      const quat r = normalized(sg.rotation);
      gq[0] = r.w, gq[1] = r.x, gq[2] = r.y, gq[3] = r.z;
      m->geom_sameframe[g] = mjSAMEFRAME_NONE;
      m->geom_contype[g] = _slot_contype;
      m->geom_conaffinity[g] = s.ground ? _slot_conaffinity : 0;
      m->geom_priority[g] = _p_slot;
      m->geom_condim[g] = sg.friction < kSlideless ? 1 : 3;
      m->geom_friction[3 * g] = sg.friction;
      set_bounce(g, sg.restitution);
      m->geom_margin[g] = 0.0;
      m->geom_gap[g] = 0.0;
      reach = std::max(reach, std::sqrt(pos[0] * pos[0] + pos[1] * pos[1] + pos[2] * pos[2]) +
                                  m->geom_rbound[g]);
    }
    if (!any)
      throw std::invalid_argument("a slot needs a geom");
    m->body_contype[b] = _slot_contype;
    m->body_conaffinity[b] = s.ground ? _slot_conaffinity : 0;
    m->body_margin[b] = 0.0;
    m->body_bvhadr[b] = -1; // all-to-all: the compiled BVH bounds the placeholders

    // The inertia: as given, else a solid sphere's of its reach; a body that does not give is
    // heavy enough not to (and weightless).
    const bool fixed = !(std::isfinite(s.mass) && s.mass > 0.0);
    const double mass = fixed ? kFixedMass : s.mass;
    vec3 I = s.inertia;
    if (fixed || !(I.x > 0.0 && I.y > 0.0 && I.z > 0.0)) {
      const double r = std::max(reach, 0.05);
      I = vec3{1.0, 1.0, 1.0} * (0.4 * mass * r * r);
    }
    m->body_mass[b] = mass;
    m->body_subtreemass[0] += mass - m->body_subtreemass[b];
    m->body_subtreemass[b] = mass;
    m->body_inertia[3 * b] = I.x, m->body_inertia[3 * b + 1] = I.y,
                        m->body_inertia[3 * b + 2] = I.z;
    m->body_ipos[3 * b] = s.com.x, m->body_ipos[3 * b + 1] = s.com.y;
    m->body_ipos[3 * b + 2] = s.com.z;
    const quat ir = normalized(s.inertia_rotation);
    m->body_iquat[4 * b] = ir.w, m->body_iquat[4 * b + 1] = ir.x;
    m->body_iquat[4 * b + 2] = ir.y, m->body_iquat[4 * b + 3] = ir.z;
    m->body_sameframe[b] = mjSAMEFRAME_NONE;
    const double rot = (1.0 / I.x + 1.0 / I.y + 1.0 / I.z) / 3.0, Imean = (I.x + I.y + I.z) / 3.0;
    m->body_invweight0[2 * b] = 1.0 / mass;
    m->body_invweight0[2 * b + 1] = rot;
    for (int i = 0; i < 6; ++i) {
      m->dof_invweight0[si.dof + i] = i < 3 ? 1.0 / mass : rot;
      m->dof_M0[si.dof + i] = i < 3 ? mass : Imean;
    }

    // The state: the frame, and the velocities a free joint takes (its frame's origin's linear
    // velocity, world, and the spin in the body's axes).
    const quat q = normalized(s.rotation);
    mjtNum *qp = d->qpos + si.qpos;
    qp[0] = s.position.x, qp[1] = s.position.y, qp[2] = s.position.z;
    qp[3] = q.w, qp[4] = q.x, qp[5] = q.y, qp[6] = q.z;
    const vec3 com = s.position + rotate(q, s.com);
    const vec3 w = s.spin, r = s.position - com;
    const vec3 v =
        s.velocity + vec3{w.y * r.z - w.z * r.y, w.z * r.x - w.x * r.z, w.x * r.y - w.y * r.x};
    const vec3 wl = rotate(quat{q.w, -q.x, -q.y, -q.z}, w);
    mjtNum *qv = d->qvel + si.dof;
    qv[0] = v.x, qv[1] = v.y, qv[2] = v.z;
    qv[3] = wl.x, qv[4] = wl.y, qv[5] = wl.z;
    std::fill(d->qacc_warmstart + si.dof, d->qacc_warmstart + si.dof + 6, 0.0);
    si.active = true;
    si.weightless = fixed || s.weightless;
    si.push = mujoco_slot_push{};
    si.weight = 0.0;
    _fresh = false;
  }

  void clear_slot(int k) override {
    park(_slots.at(static_cast<std::size_t>(k)));
    _fresh = false;
  }

  bool slot_active(int k) const override { return _slots.at(static_cast<std::size_t>(k)).active; }

  mujoco_slot_push slot_push(int k) const override {
    const slot_info &si = _slots.at(static_cast<std::size_t>(k));
    mujoco_slot_push p = si.push;
    if (si.weight > 0.0)
      p.point = p.point * (1.0 / si.weight);
    return p;
  }

  mujoco_slot_state slot_state(int k) override {
    const slot_info &si = _slots.at(static_cast<std::size_t>(k));
    refresh();
    mujoco_slot_state st;
    const mjtNum *p = _d->xpos + 3 * si.body, *q = _d->xquat + 4 * si.body;
    st.position = {p[0], p[1], p[2]};
    st.rotation = {q[0], q[1], q[2], q[3]};
    mjtNum v[6];
    mj_objectVelocity(_m.get(), _d.get(), mjOBJ_BODY, si.body, v, 0);
    st.spin = {v[0], v[1], v[2]};
    st.velocity = {v[3], v[4], v[5]};
    return st;
  }

  mujoco_link link(int b) override {
    if (b < 1 || b >= _slot_body0)
      throw std::out_of_range("no robot body " + std::to_string(b));
    const mjModel *m = _m.get();
    refresh();
    mjData *d = _d.get();
    mujoco_link l;
    l.body = b;
    const mjtNum *p = d->xpos + 3 * b, *q = d->xquat + 4 * b, *c = d->xipos + 3 * b;
    l.position = {p[0], p[1], p[2]};
    l.rotation = {q[0], q[1], q[2], q[3]};
    l.com = {c[0], c[1], c[2]};
    mjtNum v[6];
    mj_objectVelocity(m, d, mjOBJ_BODY, b, v, 0);
    l.spin = {v[0], v[1], v[2]};
    l.velocity = {v[3], v[4], v[5]};
    // 3 / trace(J M^-1 J^T) for the centre of mass's Jacobian and the body's rotation's.
    const std::size_t nv = static_cast<std::size_t>(m->nv);
    _jacp.assign(3 * nv, 0.0);
    _jacr.assign(3 * nv, 0.0);
    mj_jacBodyCom(m, d, _jacp.data(), _jacr.data(), b);
    _x.resize(nv);
    const auto trace = [&](const std::vector<mjtNum> &J) {
      double t = 0.0;
      for (int r = 0; r < 3; ++r) {
        const mjtNum *row = J.data() + static_cast<std::size_t>(r) * nv;
        mj_solveM(m, d, _x.data(), row, 1);
        for (std::size_t i = 0; i < nv; ++i)
          t += row[i] * _x[i];
      }
      return t;
    };
    const double tp = trace(_jacp), tr = trace(_jacr);
    l.mass = tp > 0.0 ? 3.0 / tp : 0.0;
    l.inertia = tr > 0.0 ? 3.0 / tr : 0.0;
    for (int g = m->body_geomadr[b]; g < m->body_geomadr[b] + m->body_geomnum[b]; ++g) {
      if (m->geom_contype[g] == 0 && m->geom_conaffinity[g] == 0)
        continue;
      mujoco_slot_geom sg;
      sg.shape = mujoco_slot_shape::model;
      sg.geom = g;
      const mjtNum *gp = m->geom_pos + 3 * g, *gq = m->geom_quat + 4 * g;
      sg.position = {gp[0], gp[1], gp[2]};
      sg.rotation = {gq[0], gq[1], gq[2], gq[3]};
      sg.friction = _friction0[static_cast<std::size_t>(g)];
      l.geoms.push_back(sg);
      l.reach = std::max(l.reach, std::sqrt(gp[0] * gp[0] + gp[1] * gp[1] + gp[2] * gp[2]) +
                                      m->geom_rbound[g]);
    }
    return l;
  }

  void bounds(vec3 &lo, vec3 &hi) override {
    refresh();
    const mjModel *m = _m.get();
    const mjData *d = _d.get();
    lo = vec3{kInf, kInf, kInf};
    hi = vec3{-kInf, -kInf, -kInf};
    for (const int g : _robot_geoms) {
      const mjtNum *p = d->geom_xpos + 3 * g;
      const double r = m->geom_rbound[g];
      lo = {std::min(lo.x, p[0] - r), std::min(lo.y, p[1] - r), std::min(lo.z, p[2] - r)};
      hi = {std::max(hi.x, p[0] + r), std::max(hi.y, p[1] + r), std::max(hi.z, p[2] + r)};
    }
  }

  // --- the ground's friction ---------------------------------------------------------------------

  void set_ground_friction(const std::vector<double> &mu) override {
    _mu = mu;
    if (_mu.empty()) { // the model's again, as built
      mjModel *m = _m.get();
      for (const int g : _robot_geoms) {
        m->geom_friction[3 * g] = _friction0[static_cast<std::size_t>(g)];
        m->geom_priority[g] = _priority0[static_cast<std::size_t>(g)];
        m->geom_condim[g] = _condim0[static_cast<std::size_t>(g)];
      }
    }
  }

  double ground_friction_at(double x, double y) const override {
    const int s = surface_at(x, y);
    return static_cast<std::size_t>(s) < _mu.size() ? _mu[static_cast<std::size_t>(s)]
                                                    : std::numeric_limits<double>::quiet_NaN();
  }

private:
  actuator_info &at(int i) { return _act.at(static_cast<std::size_t>(i)); }
  const actuator_info &at(int i) const { return _act.at(static_cast<std::size_t>(i)); }

  // Actuator i's gains, bias and ranges in the model, for its mode.
  void write(int i) {
    mjModel *m = _m.get();
    const actuator_info &a = at(i);
    mjtNum *gain = m->actuator_gainprm + mjNGAIN * i;
    mjtNum *bias = m->actuator_biasprm + mjNBIAS * i;
    std::fill(gain, gain + mjNGAIN, 0.0);
    std::fill(bias, bias + mjNBIAS, 0.0);
    m->actuator_gaintype[i] = mjGAIN_FIXED;
    const bool limited = std::isfinite(a.fmin) || std::isfinite(a.fmax);
    m->actuator_forcelimited[i] = limited;
    m->actuator_forcerange[2 * i] = std::isfinite(a.fmin) ? a.fmin : -mjMAXVAL;
    m->actuator_forcerange[2 * i + 1] = std::isfinite(a.fmax) ? a.fmax : mjMAXVAL;
    if (a.mode == actuator_mode::position) {
      gain[0] = a.kp;
      m->actuator_biastype[i] = mjBIAS_AFFINE;
      bias[1] = -a.kp;
      bias[2] = -a.kd;
      m->actuator_ctrllimited[i] = a.joint_limited && _clamp_targets;
      const double c0 = a.gear * a.jmin, c1 = a.gear * a.jmax;
      m->actuator_ctrlrange[2 * i] = std::min(c0, c1);
      m->actuator_ctrlrange[2 * i + 1] = std::max(c0, c1);
    } else {
      gain[0] = 1.0;
      m->actuator_biastype[i] = mjBIAS_NONE;
      m->actuator_ctrllimited[i] = limited;
      m->actuator_ctrlrange[2 * i] = m->actuator_forcerange[2 * i];
      m->actuator_ctrlrange[2 * i + 1] = m->actuator_forcerange[2 * i + 1];
    }
  }

  // --- contact slots ---------------------------------------------------------------------------

  struct slot_info {
    int body = -1, qpos = -1, dof = -1;
    bool active = false, weightless = false;
    mujoco_slot_push push;
    double weight = 0.0; // the push's point's weights (N s)
  };

  // Where the slots are in the model, and the contact bits and priorities they and the ground's
  // friction use; the model's own friction and priority per geom, to go back to.
  void lay_out_slots(const mujoco_robot_options &o) {
    const mjModel *m = _m.get();
    _slot_body0 = m->nbody;
    _nq_robot = m->nq;
    _nv_robot = m->nv;
    if (o.contact_slots > 0) {
      _slot_body0 = mj_name2id(m, mjOBJ_BODY, (std::string(kSlot) + "0").c_str());
      if (_slot_body0 < 0 || _slot_body0 + o.contact_slots != m->nbody)
        throw std::runtime_error("the contact slots are not the model's last bodies");
      const int j0 = m->body_jntadr[_slot_body0];
      _nq_robot = m->jnt_qposadr[j0];
      _nv_robot = m->jnt_dofadr[j0];
    }
    int contype = 0, conaffinity = 0, priority = 0;
    for (int g = 0; g < m->ngeom; ++g) {
      if (m->geom_bodyid[g] >= _slot_body0)
        continue;
      contype |= m->geom_contype[g];
      conaffinity |= m->geom_conaffinity[g];
      priority = std::max(priority, m->geom_priority[g]);
      if (m->geom_bodyid[g] > 0 && (m->geom_contype[g] != 0 || m->geom_conaffinity[g] != 0))
        _robot_geoms.push_back(g);
    }
    _p_robot = priority + 1;
    _p_slot = priority + 2;
    _friction0.assign(m->geom_friction, m->geom_friction + 3 * m->ngeom);
    for (std::size_t g = 0; g < static_cast<std::size_t>(m->ngeom); ++g)
      _friction0[g] = m->geom_friction[3 * g];
    _friction0.resize(static_cast<std::size_t>(m->ngeom));
    _priority0.assign(m->geom_priority, m->geom_priority + m->ngeom);
    _condim0.assign(m->geom_condim, m->geom_condim + m->ngeom);
    // A slot's own bit, one no geom of the model has, which the robot's collision geoms take into
    // their affinity: every slot meets the robot, and no slot meets another. A slot that meets
    // the ground too takes the model's contype bits as its affinity (the ground's among them).
    _slot_contype = 0;
    for (int bit = 0; bit < 31; ++bit)
      if (!((contype | conaffinity) & (1 << bit))) {
        _slot_contype = 1 << bit;
        break;
      }
    _slot_conaffinity = contype;
    if (o.contact_slots > 0 && (_slot_contype == 0 || _slot_conaffinity == 0))
      throw std::runtime_error("no contact bit is free for the contact slots");
    if (o.contact_slots > 0) {
      for (const int g : _robot_geoms) {
        m->geom_conaffinity[g] |= _slot_contype;
        m->body_conaffinity[m->geom_bodyid[g]] |= _slot_contype;
      }
    }
    for (int k = 0; k < o.contact_slots; ++k) {
      slot_info si;
      si.body = _slot_body0 + k;
      const int j = m->body_jntadr[si.body];
      si.qpos = m->jnt_qposadr[j];
      si.dof = m->jnt_dofadr[j];
      _slots.push_back(si);
    }
    for (const slot_info &si : _slots) { // the general paths for the slots' bodies and dofs
      _m->body_simple[si.body] = 0;
      for (int i = 0; i < 6; ++i)
        _m->dof_simplenum[si.dof + i] = 0;
    }
  }

  // Geom g meets nothing, at its body's origin.
  // Geom g's contacts as a spring and a damper (MuJoCo's direct reference, solref < 0: stiffness
  // K dmax^2 and damping B dmax): the spring of MuJoCo's default contact (mujoco_slot_contact_time,
  // held to two steps, dampratio 1), the damper for restitution E, held as mujoco_robot.h says;
  // MuJoCo's default impedance.
  void set_bounce(int g, double e) {
    mjModel *m = _m.get();
    const double dt = m->opt.timestep;
    const double t = std::max(mujoco_slot_contact_time, 2.0 * dt);
    const double most = std::max(1.0, mujoco_slot_most_damping * t / dt);
    const double zeta = std::min(mujoco_restitution_damping(std::min(1.0, std::max(0.0, e))), most);
    m->geom_solref[mjNREF * g] = -1.0 / (t * t);
    m->geom_solref[mjNREF * g + 1] = -2.0 * zeta / t;
    static const mjtNum imp[mjNIMP] = {0.9, 0.95, 0.001, 0.5, 2.0};
    std::copy(imp, imp + mjNIMP, m->geom_solimp + mjNIMP * g);
  }

  void idle_geom(int g) {
    mjModel *m = _m.get();
    m->geom_type[g] = mjGEOM_BOX;
    m->geom_dataid[g] = -1;
    mjtNum *size = m->geom_size + 3 * g, *aabb = m->geom_aabb + 6 * g;
    size[0] = size[1] = size[2] = 0.01;
    std::fill(aabb, aabb + 3, 0.0);
    aabb[3] = aabb[4] = aabb[5] = 0.01;
    m->geom_rbound[g] = 0.02;
    std::fill(m->geom_pos + 3 * g, m->geom_pos + 3 * g + 3, 0.0);
    mjtNum *q = m->geom_quat + 4 * g;
    q[0] = 1.0, q[1] = q[2] = q[3] = 0.0;
    m->geom_contype[g] = 0;
    m->geom_conaffinity[g] = 0;
  }

  // Slot si without a body: meets nothing, 1 kg at the origin, at rest.
  void park(slot_info &si) {
    mjModel *m = _m.get();
    const int b = si.body;
    for (int i = 0; i < kSeats; ++i)
      idle_geom(m->body_geomadr[b] + i);
    m->body_contype[b] = 0;
    m->body_conaffinity[b] = 0;
    m->body_subtreemass[0] += 1.0 - m->body_subtreemass[b];
    m->body_subtreemass[b] = m->body_mass[b] = 1.0;
    std::fill(m->body_inertia + 3 * b, m->body_inertia + 3 * b + 3, 0.01);
    std::fill(m->body_ipos + 3 * b, m->body_ipos + 3 * b + 3, 0.0);
    mjtNum *iq = m->body_iquat + 4 * b;
    iq[0] = 1.0, iq[1] = iq[2] = iq[3] = 0.0;
    m->body_invweight0[2 * b] = 1.0;
    m->body_invweight0[2 * b + 1] = 100.0;
    for (int i = 0; i < 6; ++i) {
      m->dof_invweight0[si.dof + i] = i < 3 ? 1.0 : 100.0;
      m->dof_M0[si.dof + i] = i < 3 ? 1.0 : 0.01;
    }
    si.active = false;
    si.weightless = false;
    rest(si);
  }

  // Slot si at the origin, at rest, its warm start gone.
  void rest(const slot_info &si) {
    mjData *d = _d.get();
    mjtNum *qp = d->qpos + si.qpos;
    std::fill(qp, qp + 7, 0.0);
    qp[3] = 1.0;
    std::fill(d->qvel + si.dof, d->qvel + si.dof + 6, 0.0);
    std::fill(d->qacc_warmstart + si.dof, d->qacc_warmstart + si.dof + 6, 0.0);
  }

  void park_slots() {
    for (slot_info &si : _slots)
      park(si);
  }
  void clear_all_slots() {
    for (slot_info &si : _slots)
      park(si);
  }
  // After a step: the cleared slots back at rest (gravity moved them).
  void park_idle_slots() {
    for (const slot_info &si : _slots)
      if (!si.active)
        rest(si);
  }

  bool holds_slots() const {
    for (const slot_info &si : _slots)
      if (si.active && si.weightless)
        return true;
    return false;
  }
  // Each weightless slot's lift against gravity for the step about to be taken (put back after).
  void hold_slots() {
    const mjModel *m = _m.get();
    mjData *d = _d.get();
    if (m->opt.disableflags & mjDSBL_GRAVITY)
      return;
    for (const slot_info &si : _slots)
      if (si.active && si.weightless)
        for (int k = 0; k < 3; ++k)
          d->xfrc_applied[6 * si.body + k] -= m->body_mass[si.body] * m->opt.gravity[k];
  }

  // The step just taken's contacts between the robot and each slot, into the slot's push.
  void collect_slots() {
    if (_slots.empty())
      return;
    const mjModel *m = _m.get();
    mjData *d = _d.get();
    const double h = m->opt.timestep;
    _step_force.assign(_slots.size(), vec3{});
    for (slot_info &si : _slots)
      if (si.active)
        si.push.time += h;
    for (int c = 0; c < d->ncon; ++c) {
      const mjContact &k = d->contact[c];
      if (k.efc_address < 0 || k.geom[0] < 0 || k.geom[1] < 0)
        continue;
      const int b0 = m->geom_bodyid[k.geom[0]], b1 = m->geom_bodyid[k.geom[1]];
      const bool s0 = b0 >= _slot_body0, s1 = b1 >= _slot_body0;
      if (s0 == s1)
        continue;
      const int other = s0 ? b1 : b0;
      if (m->body_weldid[other] == 0)
        continue; // the ground's push on the slot is its host's to work out
      const std::size_t slot = static_cast<std::size_t>((s0 ? b0 : b1) - _slot_body0);
      slot_info &si = _slots[slot];
      mjtNum f[6];
      mj_contactForce(m, d, c, f);
      const vec3 n{k.frame[0], k.frame[1], k.frame[2]};
      const vec3 t1{k.frame[3], k.frame[4], k.frame[5]};
      const vec3 t2{k.frame[6], k.frame[7], k.frame[8]};
      vec3 F = n * f[0] + t1 * f[1] + t2 * f[2]; // on geom[1]'s body, from geom[0]'s
      if (s0)
        F = F * -1.0;
      const vec3 p{k.pos[0], k.pos[1], k.pos[2]};
      si.push.impulse = si.push.impulse + F * h;
      si.push.moment =
          si.push.moment +
          vec3{p.y * F.z - p.z * F.y, p.z * F.x - p.x * F.z, p.x * F.y - p.y * F.x} * h;
      const double w = std::sqrt(F.x * F.x + F.y * F.y + F.z * F.z) * h;
      si.push.point = si.push.point + p * w;
      si.weight += w;
      ++si.push.contacts;
      _step_force[slot] = _step_force[slot] + F;
    }
    for (std::size_t i = 0; i < _slots.size(); ++i) {
      const vec3 &F = _step_force[i];
      _slots[i].push.peak_force =
          std::max(_slots[i].push.peak_force, std::sqrt(F.x * F.x + F.y * F.y + F.z * F.z));
    }
  }

  // The robot's own energies: MuJoCo's, less the slots' (their weight's potential and their
  // motion's kinetic energy; a slot's degrees of freedom are its own, so its kinetic energy is
  // v^T M v / 2 over them alone). Needs the current state's derived quantities.
  mujoco_energy robot_energy() {
    const mjModel *m = _m.get();
    mjData *d = _d.get();
    mujoco_energy e{d->energy[0], d->energy[1]};
    if (_slots.empty())
      return e;
    if (!(m->opt.disableflags & mjDSBL_GRAVITY))
      for (const slot_info &si : _slots)
        e.potential += m->body_mass[si.body] * (m->opt.gravity[0] * d->xipos[3 * si.body] +
                                                m->opt.gravity[1] * d->xipos[3 * si.body + 1] +
                                                m->opt.gravity[2] * d->xipos[3 * si.body + 2]);
    const std::size_t nv = static_cast<std::size_t>(m->nv);
    _tmp.assign(nv, 0.0);
    for (std::size_t i = static_cast<std::size_t>(_nv_robot); i < nv; ++i)
      _tmp[i] = d->qvel[i];
    _x.resize(nv);
    mj_mulM(m, d, _x.data(), _tmp.data());
    double ke = 0.0;
    for (std::size_t i = static_cast<std::size_t>(_nv_robot); i < nv; ++i)
      ke += _tmp[i] * _x[i];
    e.kinetic -= 0.5 * ke;
    return e;
  }

  // The surface id under (x, y): cvc::height_field::cell_of's cell, 0 off the grid or without
  // cells.
  int surface_at(double x, double y) const {
    if (_cells.empty() || _grid_rows < 2 || _grid_cols < 2)
      return 0;
    const int crows = _grid_rows - 1, ccols = _grid_cols - 1;
    const double u = (x - _grid_x0) / _grid_dx, v = (y - _grid_y0) / _grid_dy;
    if (!(u >= 0.0) || !(v >= 0.0) || u > ccols || v > crows)
      return 0;
    const int c = std::min(static_cast<int>(u), ccols - 1);
    const int r = std::min(static_cast<int>(v), crows - 1);
    return _cells[static_cast<std::size_t>(r) * static_cast<std::size_t>(ccols) +
                  static_cast<std::size_t>(c)];
  }

  // Each collision geom's friction from the ground under its centre (geom_xpos placed for the
  // step about to be taken), or the model's own.
  void ground_friction() {
    mjModel *m = _m.get();
    const mjData *d = _d.get();
    for (const int g : _robot_geoms) {
      const mjtNum *p = d->geom_xpos + 3 * g;
      const int s = surface_at(p[0], p[1]);
      const double mu = static_cast<std::size_t>(s) < _mu.size()
                            ? _mu[static_cast<std::size_t>(s)]
                            : std::numeric_limits<double>::quiet_NaN();
      if (std::isfinite(mu)) {
        m->geom_friction[3 * g] = mu;
        m->geom_priority[g] = _p_robot;
        m->geom_condim[g] = mu < kSlideless ? 1 : _condim0[static_cast<std::size_t>(g)];
      } else {
        m->geom_friction[3 * g] = _friction0[static_cast<std::size_t>(g)];
        m->geom_priority[g] = _priority0[static_cast<std::size_t>(g)];
        m->geom_condim[g] = _condim0[static_cast<std::size_t>(g)];
      }
    }
  }

  // The keyframe's base over `g` heading `yaw`, then raised until no geom reaches into the world's
  // geoms (and with rest_on_terrain, lowered until one is just clear of them).
  void place(const mujoco_ground &g, double yaw_angle) {
    if (_free < 0)
      return;
    mjModel *m = _m.get();
    mjData *d = _d.get();
    mjtNum *q = d->qpos + m->jnt_qposadr[_free];
    const double h0 = _key_height;
    const quat yaw{std::cos(0.5 * yaw_angle), 0.0, 0.0, std::sin(0.5 * yaw_angle)};
    const vec3 up = _align ? g.normal : vec3{0.0, 0.0, 1.0};
    const quat r = normalized(mul(_align ? tilt_to(g.normal) : quat{}, mul(yaw, _key_rotation)));
    q[0] = g.point.x + up.x * h0;
    q[1] = g.point.y + up.y * h0;
    q[2] = g.point.z + up.z * h0;
    q[3] = r.w, q[4] = r.x, q[5] = r.y, q[6] = r.z;
    for (int it = 0; it < 64; ++it) {
      const double deepest = deepest_into_world();
      if (deepest >= 0.0)
        break;
      q[2] += kStartClearance - deepest;
    }
    if (!_rest)
      return;
    // Down in steps until something reaches in, then halve the step between the last clear height
    // and the first that is not; a robot with nothing under it within reach stays where it is.
    const double start = q[2];
    double clear = start, touching = start;
    bool found = false;
    const int steps = static_cast<int>(std::lround(kRestReach / kRestStep));
    for (int n = 0; n < steps; ++n) {
      q[2] = clear - kRestStep;
      if (deepest_into_world() < 0.0) {
        touching = q[2];
        found = true;
        break;
      }
      clear = q[2];
    }
    if (found)
      for (int it = 0; it < 40 && clear - touching > 1e-6; ++it) {
        q[2] = 0.5 * (clear + touching);
        (deepest_into_world() < 0.0 ? touching : clear) = q[2];
      }
    q[2] = found ? clear + kStartClearance : start;
    mj_forward(m, d);
  }

  // How far the robot's geoms reach into the world's (body 0's) now, as a negative distance (m); 0
  // when nothing does. Runs mj_forward.
  double deepest_into_world() {
    const mjModel *m = _m.get();
    mjData *d = _d.get();
    mj_forward(m, d);
    double deepest = 0.0;
    for (int c = 0; c < d->ncon; ++c) {
      const mjContact &k = d->contact[c];
      if (k.geom[0] < 0 || k.geom[1] < 0 || m->geom_bodyid[k.geom[0]] >= _slot_body0 ||
          m->geom_bodyid[k.geom[1]] >= _slot_body0)
        continue;
      const bool w0 = m->geom_bodyid[k.geom[0]] == 0, w1 = m->geom_bodyid[k.geom[1]] == 0;
      if (w0 != w1)
        deepest = std::min(deepest, k.dist);
    }
    return deepest;
  }

  int bad_count() const {
    return _d->warning[mjWARN_BADQPOS].number + _d->warning[mjWARN_BADQVEL].number +
           _d->warning[mjWARN_BADQACC].number;
  }

  // The air's wrench for the step about to be taken, added to xfrc_applied (the pushes kept in
  // _user, put back after the step). The poses and velocities it reads are the step's start's,
  // computed here from qpos and qvel (mj_kinematics, mj_comPos, mj_comVel): mj_step computes the
  // same again from the same state, so this changes nothing else of the step.
  void push_air() {
    const mjModel *m = _m.get();
    mjData *d = _d.get();
    mj_kinematics(m, d);
    mj_comPos(m, d);
    mj_comVel(m, d);
    _air_geoms.clear();
    for (int g = 0; g < m->ngeom; ++g) {
      const int b = m->geom_bodyid[g];
      if (m->body_weldid[b] == 0 || m->body_mocapid[b] >= 0 || b >= _slot_body0 ||
          (m->geom_contype[g] == 0 && m->geom_conaffinity[g] == 0))
        continue; // the world's (the terrain), bodies welded to it, mocap bodies, the slots,
                  // visual geoms
      const mjtNum *box = m->geom_aabb + 6 * g; // centre and half sizes, in the geom's frame
      const mjtNum *R = d->geom_xmat + 9 * g;   // row-major: world = R local
      const mjtNum *p = d->geom_xpos + 3 * g;
      mujoco_air_geom a;
      a.body = b;
      a.centre = {p[0] + R[0] * box[0] + R[1] * box[1] + R[2] * box[2],
                  p[1] + R[3] * box[0] + R[4] * box[1] + R[5] * box[2],
                  p[2] + R[6] * box[0] + R[7] * box[1] + R[8] * box[2]};
      for (int k = 0; k < 3; ++k)
        a.axis[k] = {R[k], R[3 + k], R[6 + k]};
      a.half = {box[3], box[4], box[5]};
      mjtNum v[6]; // at the geom's origin: angular, then linear, world axes
      mj_objectVelocity(m, d, mjOBJ_GEOM, g, v, 0);
      const vec3 w{v[0], v[1], v[2]}, r = a.centre - vec3{p[0], p[1], p[2]};
      a.velocity = {v[3] + w.y * r.z - w.z * r.y, v[4] + w.z * r.x - w.x * r.z,
                    v[5] + w.x * r.y - w.y * r.x};
      _air_geoms.push_back(a);
    }
    const std::size_t nb = static_cast<std::size_t>(m->nbody);
    _air_coms.resize(nb);
    for (std::size_t b = 0; b < nb; ++b)
      _air_coms[b] = {d->xipos[3 * b], d->xipos[3 * b + 1], d->xipos[3 * b + 2]};
    _air_wrench.assign(6 * nb, 0.0);
    _air(d->time, _air_geoms, _air_coms, _air_wrench);
    _air_f = _air_t = vec3{};
    for (std::size_t b = 1; b < static_cast<std::size_t>(_slot_body0); ++b) {
      const double *w = _air_wrench.data() + 6 * b;
      for (int k = 0; k < 6; ++k)
        d->xfrc_applied[6 * b + k] += w[k];
      const vec3 f{w[0], w[1], w[2]}, c = _air_coms[b];
      _air_f = _air_f + f;
      _air_t = _air_t + vec3{w[3] + c.y * f.z - c.z * f.y, w[4] + c.z * f.x - c.x * f.z,
                             w[5] + c.x * f.y - c.y * f.x};
    }
  }

  // The current state's derived quantities (energies, poses), leaving the trajectory alone.
  void refresh() {
    if (_fresh)
      return;
    const std::size_t nv = static_cast<std::size_t>(_m->nv);
    _warm.assign(_d->qacc_warmstart, _d->qacc_warmstart + nv);
    mj_forward(_m.get(), _d.get());
    std::copy(_warm.begin(), _warm.end(), _d->qacc_warmstart);
    _fresh = true;
  }

  // The step just taken into the books: each force mj_step computed from the step's start, against
  // the mean of the start's and the end's velocities.
  void book() {
    const mjModel *m = _m.get();
    mjData *d = _d.get();
    const std::size_t nv = static_cast<std::size_t>(m->nv);
    const double h = m->opt.timestep;
    _vbar.resize(nv);
    for (std::size_t i = 0; i < nv; ++i) // the robot's: a slot's motion is not the robot's work
      _vbar[i] = i < static_cast<std::size_t>(_nv_robot) ? 0.5 * (_v0[i] + d->qvel[i]) : 0.0;

    _books.actuators += h * dot(d->qfrc_actuator, _vbar);

    _tmp.assign(d->qfrc_applied, d->qfrc_applied + nv);
    for (int b = 1; b < m->nbody; ++b) {
      const mjtNum *x = d->xfrc_applied + 6 * b;
      if (x[0] != 0.0 || x[1] != 0.0 || x[2] != 0.0 || x[3] != 0.0 || x[4] != 0.0 || x[5] != 0.0)
        mj_applyFT(m, d, x, x + 3, d->xipos + 3 * b, b, _tmp.data());
    }
    _books.external += h * dot(_tmp.data(), _vbar);

    if (d->nefc > 0) {
      _jv.resize(static_cast<std::size_t>(d->nefc));
      mj_mulJacVec(m, d, _jv.data(), _vbar.data());
      for (int r = 0; r < d->nefc; ++r) {
        const double w = h * d->efc_force[r] * _jv[static_cast<std::size_t>(r)];
        switch (d->efc_type[r]) {
        case mjCNSTR_CONTACT_FRICTIONLESS:
        case mjCNSTR_CONTACT_PYRAMIDAL:
        case mjCNSTR_CONTACT_ELLIPTIC:
          _books.contacts += w;
          break;
        case mjCNSTR_FRICTION_DOF:
        case mjCNSTR_FRICTION_TENDON:
          _books.joint_friction += w;
          break;
        case mjCNSTR_LIMIT_JOINT:
        case mjCNSTR_LIMIT_TENDON:
          _books.joint_limits += w;
          break;
        default:
          _books.other += w;
          break;
        }
      }
    }

    // Euler (unless its damping is made explicit) and the implicit integrators apply the joints'
    // damping at the end's velocity: -D v1, not the -D v0 that qfrc_damper holds.
    const bool implicit_damping =
        (m->opt.integrator == mjINT_EULER && !(m->opt.disableflags & mjDSBL_EULERDAMP)) ||
        m->opt.integrator == mjINT_IMPLICIT || m->opt.integrator == mjINT_IMPLICITFAST;
    double damping = 0.0, other = 0.0;
    for (std::size_t i = 0; i < nv; ++i) {
      double fd = d->qfrc_damper[i];
      if (implicit_damping)
        fd += m->dof_damping[i] * (_v0[i] - d->qvel[i]);
      damping += fd * _vbar[i];
      other += (d->qfrc_passive[i] - d->qfrc_spring[i] - d->qfrc_damper[i]) * _vbar[i];
    }
    _books.joint_damping += h * damping;
    _books.other += h * other;
  }

  // The last step's actuator forces and contacts, before anything recomputes them.
  void read_back() {
    const mjModel *m = _m.get();
    const mjData *d = _d.get();
    _forces.assign(d->actuator_force, d->actuator_force + m->nu);
    _constraint.assign(d->qfrc_constraint, d->qfrc_constraint + m->nv);
    _contacts.clear();
    for (int c = 0; c < d->ncon; ++c) {
      const mjContact &k = d->contact[c];
      if (k.efc_address < 0)
        continue; // detected, but not in the solve (inside its margin's gap, or excluded)
      mujoco_contact x;
      for (int s = 0; s < 2; ++s) {
        x.geom[s] = k.geom[s];
        x.body[s] = k.geom[s] >= 0 ? m->geom_bodyid[k.geom[s]] : -1;
      }
      x.position = {k.pos[0], k.pos[1], k.pos[2]};
      const vec3 n{k.frame[0], k.frame[1], k.frame[2]};
      const vec3 t1{k.frame[3], k.frame[4], k.frame[5]};
      const vec3 t2{k.frame[6], k.frame[7], k.frame[8]};
      x.normal = n;
      x.distance = k.dist;
      mjtNum f[6];
      mj_contactForce(m, d, c, f);
      x.force = n * f[0] + t1 * f[1] + t2 * f[2];
      x.torque = n * f[3] + t1 * f[4] + t2 * f[5];
      _contacts.push_back(x);
    }
  }

  std::unique_ptr<mjModel, model_free> _m;
  std::unique_ptr<mjData, data_free> _d;
  std::vector<actuator_info> _act;
  int _free = -1, _terrain = -1;
  bool _fresh = false;
  bool _clamp_targets = true, _align = true, _rest = false;
  double _key_height = 0.0; // the keyframe's free base: height over z = 0 and rotation
  quat _key_rotation;
  mujoco_books _books;
  mujoco_snapshot _start; // as built, for reset()
  std::vector<double> _forces, _constraint;
  std::vector<mujoco_contact> _contacts;
  std::vector<mjtNum> _v0, _vbar, _tmp, _jv, _warm;
  // The air (set_air): its function, what it reads and gives a step, the pushes kept aside, and
  // its last step's sums.
  mujoco_air _air;
  std::vector<mujoco_air_geom> _air_geoms;
  std::vector<vec3> _air_coms;
  std::vector<double> _air_wrench;
  std::vector<mjtNum> _user;
  vec3 _air_f, _air_t;
  // The contact slots: where they are, their contact bits and priority, and the robot's own size.
  std::vector<slot_info> _slots;
  int _slot_body0 = 0, _nq_robot = 0, _nv_robot = 0;
  int _slot_contype = 0, _slot_conaffinity = 0, _p_robot = 1, _p_slot = 2;
  std::vector<vec3> _step_force;
  std::vector<mjtNum> _jacp, _jacr, _x;
  // The ground's friction: the robot's collision geoms, the model's friction and priority per
  // geom, the table by surface id, and the terrain's cells.
  std::vector<int> _robot_geoms;
  std::vector<mjtNum> _friction0;
  std::vector<int> _priority0, _condim0;
  std::vector<double> _mu;
  std::vector<std::uint16_t> _cells;
  int _grid_rows = 0, _grid_cols = 0;
  double _grid_x0 = 0.0, _grid_y0 = 0.0, _grid_dx = 1.0, _grid_dy = 1.0;
};

} // namespace

std::unique_ptr<mujoco_engine> make_mujoco_engine(const mujoco_robot_options &options,
                                                  const mujoco_grid *grid,
                                                  const mujoco_ground &ground) {
  return std::make_unique<engine>(options, grid, ground);
}

std::string mujoco_version() { return std::string("MuJoCo ") + mj_versionString(); }

std::uint64_t mujoco_models_compiled() { return models_compiled_count.load(); }

} // namespace detail
} // namespace physics
} // namespace cvc
