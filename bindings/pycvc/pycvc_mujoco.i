// pycvc_mujoco.i — SWIG surface for cvc::physics::mujoco_robot (docs/MUJOCO.md): one MuJoCo robot
// (the Unitree Go2 first) on a cvc::height_field, driven from Python, for the C-PHAST lab's gym:
//
//   go2 = pycvc.mujoco_robot(menagerie + "/unitree_go2/scene.xml", terrain=field)
//   base = go2.body("base")
//   go2.apply_wrench(base, (0.0, 60.0, 0.0)); go2.step(50); go2.clear_wrenches()
//   go2.qpos(), go2.qvel(), go2.actuator_forces()   # read-only numpy float64 copies
//   go2.base(), go2.contacts()                      # a dict, a list of dicts
//   go2.energy(), go2.books()                       # MuJoCo's energies, the work books (J)
//   go2.reset()                                     # back to the start: the next episode
//   pycvc.run_mujoco_trial(model, slope_deg=10.0, push=(0.0, 60.0, 0.0))   # a dict
//
// NOT a standalone module: %include'd by pycvc.i after pycvc_physics.i (its vec3 and tuple
// helpers) and pycvc_world.i (height_field, copy_of).
//
// Every pycvc has it. Without CVC_WITH_MUJOCO, mujoco_available() is False and the constructor
// raises RuntimeError.
//
// SWIG APPROACH (as pycvc_physics.i): the class is declared here by hand and every call goes to
// the real header. Bodies, geoms and actuators cross as ints (MuJoCo's ids). Arrays come back as
// read-only numpy copies, vectors as tuples ((w, x, y, z) for rotations), everything else as
// dicts. step() releases the GIL. The terrain is copied in; the robot keeps no Python object.

%{
#include <cvc/physics/mujoco_robot.h>

namespace pycvc_mujoco {

namespace ph = cvc::physics;

// A sequence of numbers.
std::vector<double> doubles_of(PyObject *o, const char *what) {
  PyObject *seq = o ? PySequence_Fast(o, what) : nullptr;
  if (!seq) {
    PyErr_Clear();
    throw std::invalid_argument(std::string(what) + ": expected a sequence of numbers");
  }
  std::vector<double> out(static_cast<std::size_t>(PySequence_Fast_GET_SIZE(seq)));
  for (std::size_t i = 0; i < out.size(); ++i) {
    out[i] = PyFloat_AsDouble(PySequence_Fast_GET_ITEM(seq, static_cast<Py_ssize_t>(i)));
    if (PyErr_Occurred()) {
      Py_DECREF(seq);
      PyErr_Clear();
      throw std::invalid_argument(std::string(what) + ": expected numbers");
    }
  }
  Py_DECREF(seq);
  return out;
}

pycvc::ArrayView array_of(std::vector<double> v) {
  const long n = static_cast<long>(v.size());
  return pycvc_world::copy_of(std::move(v), {n}, pycvc::DType::Float64);
}

ph::actuator_mode mode_of(const std::string &m) {
  if (m == "position")
    return ph::actuator_mode::position;
  if (m == "torque")
    return ph::actuator_mode::torque;
  throw std::invalid_argument("mujoco_robot: a mode is 'position' or 'torque', not '" + m + "'");
}

const char *mode_name(ph::actuator_mode m) {
  return m == ph::actuator_mode::position ? "position" : "torque";
}

PyObject *books_dict(const ph::mujoco_books &b) {
  return Py_BuildValue("{s:d,s:d,s:d,s:d,s:d,s:d,s:d,s:d,s:d,s:d,s:d}", "actuators", b.actuators,
                       "external", b.external, "contacts", b.contacts, "joint_friction",
                       b.joint_friction, "joint_limits", b.joint_limits, "joint_damping",
                       b.joint_damping, "other", b.other, "energy_start", b.energy_start,
                       "energy_now", b.energy_now, "work", b.work(), "residual", b.residual());
}

PyObject *contact_dict(const ph::mujoco_contact &c) {
  PyObject *d = PyDict_New();
  pycvc_physics::put(d, "geom", Py_BuildValue("(ii)", c.geom[0], c.geom[1]));
  pycvc_physics::put(d, "body", Py_BuildValue("(ii)", c.body[0], c.body[1]));
  pycvc_physics::put(d, "position", pycvc_physics::tuple3(c.position));
  pycvc_physics::put(d, "normal", pycvc_physics::tuple3(c.normal));
  pycvc_physics::put(d, "distance", PyFloat_FromDouble(c.distance));
  pycvc_physics::put(d, "force", pycvc_physics::tuple3(c.force));
  pycvc_physics::put(d, "torque", pycvc_physics::tuple3(c.torque));
  return d;
}

PyObject *trial_dict(const ph::mujoco_trial_result &r) {
  PyObject *d = PyDict_New();
  pycvc_physics::put(d, "steps", PyLong_FromLong(r.steps));
  pycvc_physics::put(d, "fell", PyBool_FromLong(r.fell ? 1 : 0));
  pycvc_physics::put(d, "recovered", PyBool_FromLong(r.recovered ? 1 : 0));
  pycvc_physics::put(d, "settled",
                     Py_BuildValue("{s:d,s:d,s:d}", "height", r.settled_height, "up_z",
                                   r.settled_up_z, "speed", r.settled_speed));
  pycvc_physics::put(d, "end",
                     Py_BuildValue("{s:d,s:d,s:d,s:d}", "height", r.end_height, "up_z", r.end_up_z,
                                   "speed", r.end_speed, "displacement", r.end_displacement));
  pycvc_physics::put(d, "min_height", PyFloat_FromDouble(r.min_height));
  pycvc_physics::put(d, "min_up_z", PyFloat_FromDouble(r.min_up_z));
  pycvc_physics::put(d, "max_displacement", PyFloat_FromDouble(r.max_displacement));
  pycvc_physics::put(d, "body_contact_steps", PyLong_FromLong(r.body_contact_steps));
  pycvc_physics::put(d, "books", books_dict(r.books));
  return d;
}

} // namespace pycvc_mujoco
%}

// ── availability ──────────────────────────────────────────────────────────────

%feature("kwargs") pycvc::run_mujoco_trial;

%inline %{
namespace pycvc {
// Whether this pycvc's libcvc has MuJoCo (CVC_WITH_MUJOCO), and which: e.g. "MuJoCo 4.0.0".
bool mujoco_available() { return cvc::physics::mujoco_robot::available(); }
std::string mujoco_version() { return cvc::physics::mujoco_robot::version(); }

// run_mujoco_trial (mujoco_robot.h) as a dict: the robot on a plane rising along +x at slope_deg,
// settled under its servos until push_at, pushed on its base with `push` (N, world axes) for
// push_for, then run to `duration` (s).
PyObject *run_mujoco_trial(const std::string &model, double slope_deg = 0.0, double yaw = 0.0,
                           PyObject *push = nullptr, double push_at = 1.0, double push_for = 0.1,
                           double duration = 4.0, double kp = 60.0, double kd = 2.0,
                           double timestep = 0.0, double half_extent = 4.0, double cell = 0.05) {
  cvc::physics::mujoco_trial_options t;
  t.model = model;
  t.slope_deg = slope_deg;
  t.yaw = yaw;
  t.push = pycvc_physics::vec3_of(push, "run_mujoco_trial: push");
  t.settle = push_at;
  t.push_duration = push_for;
  t.duration = duration;
  t.kp = kp;
  t.kd = kd;
  t.timestep = timestep;
  t.half_extent = half_extent;
  t.cell = cell;
  cvc::physics::mujoco_trial_result r;
  {
    pycvc::gil_release nogil;
    r = cvc::physics::run_mujoco_trial(t);
  }
  return pycvc_mujoco::trial_dict(r);
}
} // namespace pycvc
%}

// ── cvc::physics::mujoco_snapshot ─────────────────────────────────────────────
// Opaque: what save() returns and restore() takes.

%rename(mujoco_snapshot) cvc::physics::mujoco_snapshot;

namespace cvc {
namespace physics {
struct mujoco_snapshot {};
} // namespace physics
} // namespace cvc

// ── cvc::physics::mujoco_robot ────────────────────────────────────────────────

%rename(mujoco_robot) cvc::physics::mujoco_robot;
%feature("kwargs") cvc::physics::mujoco_robot::mujoco_robot;
%feature("kwargs") cvc::physics::mujoco_robot::set_wind;

namespace cvc {
namespace physics {
class mujoco_robot {
public:
  ~mujoco_robot();
};
} // namespace physics
} // namespace cvc

%extend cvc::physics::mujoco_robot {
  // The MJCF file `model`; `terrain` (a pycvc.height_field, copied) replaces its geom `floor`
  // (None keeps the model's floor). The start: `keyframe`'s joint angles with the base at (x, y)
  // heading yaw, tilted with the terrain when align_to_terrain. Every actuator starts in `mode`
  // ("position" or "torque") with the servo gains kp, kd. timestep 0 keeps the model's.
  mujoco_robot(const std::string &model, const cvc::height_field *terrain = nullptr,
               const std::string &floor = "floor", double timestep = 0.0, bool energy = true,
               const std::string &keyframe = "home", double x = 0.0, double y = 0.0,
               double yaw = 0.0, bool align_to_terrain = true,
               const std::string &mode = "position", double kp = 60.0, double kd = 2.0) {
    cvc::physics::mujoco_robot_options o;
    o.model = model;
    if (terrain)
      o.terrain = std::make_shared<cvc::height_field>(*terrain);
    o.floor = floor;
    o.timestep = timestep;
    o.energy = energy;
    o.keyframe = keyframe;
    o.x = x;
    o.y = y;
    o.yaw = yaw;
    o.align_to_terrain = align_to_terrain;
    o.mode = pycvc_mujoco::mode_of(mode);
    o.kp = kp;
    o.kd = kd;
    return new cvc::physics::mujoco_robot(o);
  }

  // ── the model ──
  int nq() const { return $self->nq(); }
  int nv() const { return $self->nv(); }
  int actuators() const { return $self->actuators(); }
  int bodies() const { return $self->bodies(); }
  int geoms() const { return $self->geoms(); }
  // By name; -1 when there is none.
  int actuator(const std::string &name) const { return $self->actuator(name); }
  int body(const std::string &name) const { return $self->body(name); }
  int geom(const std::string &name) const { return $self->geom(name); }
  std::string actuator_name(int i) const { return $self->actuator_name(i); }
  std::string body_name(int b) const { return $self->body_name(b); }
  std::string geom_name(int g) const { return $self->geom_name(g); }
  int geom_body(int g) const { return $self->geom_body(g); }
  int body_parent(int b) const { return $self->body_parent(b); }
  // The terrain's geom (-1 when the model's floor was kept).
  int terrain_geom() const { return $self->terrain_geom(); }
  // Actuator i's joint, and where its angle is in qpos and its speed in qvel.
  int actuator_joint(int i) const { return $self->actuator_joint(i); }
  int actuator_qpos(int i) const { return $self->actuator_qpos(i); }
  int actuator_qvel(int i) const { return $self->actuator_qvel(i); }
  // Actuator i's force range (min, max), N m.
  PyObject *force_range(int i) const {
    return Py_BuildValue("(dd)", $self->force_min(i), $self->force_max(i));
  }
  double mass() const { return $self->mass(); }
  double timestep() const { return $self->timestep(); }
  double time() const { return $self->time(); }

  // ── commands ──
  // Every actuator, or actuator i, to "position" or "torque"; its command restarts (a servo holds
  // its joint where it is, a motor applies 0).
  void set_mode(const std::string &mode) { $self->set_mode(pycvc_mujoco::mode_of(mode)); }
  void set_mode(int i, const std::string &mode) { $self->set_mode(i, pycvc_mujoco::mode_of(mode)); }
  std::string mode(int i) const { return pycvc_mujoco::mode_name($self->mode(i)); }
  void set_gains(int i, double kp, double kd) { $self->set_gains(i, kp, kd); }
  double kp(int i) const { return $self->kp(i); }
  double kd(int i) const { return $self->kd(i); }
  // Every actuator's command (one number each: a target in position mode, a force in torque
  // mode), or actuator i's.
  void command(PyObject *u) {
    $self->command(pycvc_mujoco::doubles_of(u, "mujoco_robot.command"));
  }
  void command(int i, double u) { $self->command(i, u); }
  pycvc::ArrayView commands() const { return pycvc_mujoco::array_of($self->commands()); }
  // Every position actuator's target becomes its joint's angle now.
  void hold() { $self->hold(); }

  // ── pushes ── held until replaced or cleared; world axes.
  void apply_wrench(int body, PyObject *force, PyObject *torque = nullptr) {
    $self->apply_wrench(body, pycvc_physics::vec3_of(force, "mujoco_robot.apply_wrench: force"),
                        pycvc_physics::vec3_of(torque, "mujoco_robot.apply_wrench: torque"));
  }
  void apply_force_at(int body, PyObject *force, PyObject *point) {
    $self->apply_force_at(body, pycvc_physics::vec3_of(force, "mujoco_robot.apply_force_at: force"),
                          pycvc_physics::vec3_of(point, "mujoco_robot.apply_force_at: point"));
  }
  void clear_wrenches() { $self->clear_wrenches(); }

  // ── the wind ── the air the robot stands in (a pycvc.wind_flow or scene_wind_flow; None: still
  // air), read at each step's start at time() + time_offset: the time its owner reads it at (a
  // physics world's field time at the robot's start). Each moving geom takes 1/2 rho C_d A |u| u.
  // wind_force() and wind_torque() (about the world's origin) are the last step's, N and N m.
  void set_wind(std::shared_ptr<const cvc::physics::flow_velocity> air, double time_offset = 0.0,
                double drag_coefficient = 1.0, double density = 1.225) {
    $self->set_wind(std::move(air), time_offset, drag_coefficient, density);
  }
  PyObject *wind_force() const { return pycvc_physics::tuple3($self->wind_force()); }
  PyObject *wind_torque() const { return pycvc_physics::tuple3($self->wind_torque()); }

  // ── stepping ── n fixed steps, without the GIL.
  void step(int n = 1) {
    pycvc::gil_release nogil;
    $self->step(n);
  }

  // ── the state ──
  pycvc::ArrayView qpos() const { return pycvc_mujoco::array_of($self->qpos()); }
  pycvc::ArrayView qvel() const { return pycvc_mujoco::array_of($self->qvel()); }
  // The floating base as a dict: position, rotation (w, x, y, z), velocity and spin (world axes),
  // up_z (its up axis's world z).
  PyObject *base() const {
    PyObject *d = PyDict_New();
    pycvc_physics::put(d, "position", pycvc_physics::tuple3($self->base_position()));
    pycvc_physics::put(d, "rotation", pycvc_physics::tuple4($self->base_rotation()));
    pycvc_physics::put(d, "velocity", pycvc_physics::tuple3($self->base_velocity()));
    pycvc_physics::put(d, "spin", pycvc_physics::tuple3($self->base_spin()));
    pycvc_physics::put(d, "up_z", PyFloat_FromDouble($self->base_up_z()));
    return d;
  }
  PyObject *body_position(int b) const { return pycvc_physics::tuple3($self->body_position(b)); }
  PyObject *body_rotation(int b) const { return pycvc_physics::tuple4($self->body_rotation(b)); }

  // ── the last step ──
  pycvc::ArrayView actuator_forces() const {
    return pycvc_mujoco::array_of($self->actuator_forces());
  }
  // A dict per contact: geom and body (pairs; body 0 is the world), position, normal (from geom[0]
  // toward geom[1]), distance (< 0 overlapping), force and torque on body[1] (world axes).
  PyObject *contacts() const {
    const std::vector<cvc::physics::mujoco_contact> c = $self->contacts();
    PyObject *l = PyList_New(static_cast<Py_ssize_t>(c.size()));
    for (std::size_t i = 0; i < c.size(); ++i)
      PyList_SET_ITEM(l, static_cast<Py_ssize_t>(i), pycvc_mujoco::contact_dict(c[i]));
    return l;
  }

  // ── energy ── RuntimeError when built with energy=False.
  // MuJoCo's energies of the current state: potential, kinetic, total (J).
  PyObject *energy() const {
    const cvc::physics::mujoco_energy e = $self->energy();
    return Py_BuildValue("{s:d,s:d,s:d}", "potential", e.potential, "kinetic", e.kinetic,
                         "total", e.total());
  }
  // The work each kind of force did since the start (J): actuators, external, contacts,
  // joint_friction, joint_limits, joint_damping, other; energy_start, energy_now, work, residual.
  PyObject *books() const { return pycvc_mujoco::books_dict($self->books()); }

  // ── snapshots ──
  cvc::physics::mujoco_snapshot save() const { return $self->save(); }
  void restore(const cvc::physics::mujoco_snapshot &s) { $self->restore(s); }
  // Back to how the robot was built (a gym's reset).
  void reset() { $self->reset(); }
}

// ── the Go2 lab: cvc::physics::legged_robot, legged_plant and policy files ───────
// (docs/MUJOCO.md, "The Go2 lab"; docs/LEGGED_POLICY.md)
//
//   go2 = pycvc.legged_robot(menagerie + "/unitree_go2/scene.xml")     # the stand-in trot
//   go2 = pycvc.legged_robot(model, policy="go2_flat.json")            # a converted checkpoint
//   go2.set_command(0.4, 0.0, 0.2); go2.step(50)                       # 50 control periods
//   go2.push(go2.base_body(), (0.0, 150.0, 0.0), duration=0.1)         # 150 N for 100 ms
//   go2.state(), go2.feet(), go2.energy(), go2.cost_of_transport()
//   pycvc.legged_policy_info("go2_flat.json")                          # what a policy file says
//   plant = pycvc.legged_plant(model); pycvc.nav_sim_world_set_plant(sim, plant)
//
// `gait` (the stand-in's options, a dict) takes: control_period, height, period, swing_height,
// kv, reach, kp, kd, stepping, wake_speed, wake_spin, calm_speed, calm_spin, stop_after. Every
// call that steps releases the GIL.

%{
#include <cvc/physics/go2_gait.h>
#include <cvc/physics/legged_plant.h>
#include <cvc/physics/legged_policy.h>
#include <cvc/physics/legged_robot.h>

namespace pycvc_mujoco {

// What legged_robot.save() returns: its snapshot, opaque.
struct legged_snapshot {
  cvc::physics::legged_robot::snapshot s;
};

ph::go2_gait_options gait_of(PyObject *d) {
  ph::go2_gait_options g;
  if (!d || d == Py_None)
    return g;
  if (!PyDict_Check(d))
    throw std::invalid_argument("legged_robot: gait is a dict of the stand-in's options");
  PyObject *key = nullptr, *val = nullptr;
  Py_ssize_t pos = 0;
  while (PyDict_Next(d, &pos, &key, &val)) {
    if (!PyUnicode_Check(key))
      throw std::invalid_argument("legged_robot: gait's keys are strings");
    const std::string k = PyUnicode_AsUTF8(key);
    if (k == "stepping") {
      g.stepping = PyObject_IsTrue(val) == 1;
      continue;
    }
    const double v = PyFloat_AsDouble(val);
    if (PyErr_Occurred()) {
      PyErr_Clear();
      throw std::invalid_argument("legged_robot: gait's " + k + " is a number");
    }
    if (k == "control_period") g.control_period = v;
    else if (k == "height") g.height = v;
    else if (k == "period") g.period = v;
    else if (k == "swing_height") g.swing_height = v;
    else if (k == "kv") g.kv = v;
    else if (k == "reach") g.reach = v;
    else if (k == "kp") g.kp = v;
    else if (k == "kd") g.kd = v;
    else if (k == "wake_speed") g.wake_speed = v;
    else if (k == "wake_spin") g.wake_spin = v;
    else if (k == "calm_speed") g.calm_speed = v;
    else if (k == "calm_spin") g.calm_spin = v;
    else if (k == "stop_after") g.stop_after = v;
    else
      throw std::invalid_argument("legged_robot: the stand-in has no option '" + k + "'");
  }
  return g;
}

// The controller: a converted policy file, else the stand-in with `gait`.
std::shared_ptr<const ph::legged_controller> controller_of(const std::string &policy,
                                                           PyObject *gait) {
  if (!policy.empty()) {
    if (gait && gait != Py_None)
      throw std::invalid_argument("legged_robot: a policy or the stand-in's gait, not both");
    return std::make_shared<ph::legged_policy_controller>(ph::read_legged_policy(policy));
  }
  return std::make_shared<ph::go2_gait_controller>(gait_of(gait));
}

ph::legged_robot_options legged_options(const std::string &model, const cvc::height_field *terrain,
                                        const std::string &policy, PyObject *gait, double x,
                                        double y, double yaw, double floor_height,
                                        double timestep, double idle) {
  ph::legged_robot_options o;
  o.model = model;
  if (terrain)
    o.terrain = std::make_shared<cvc::height_field>(*terrain);
  o.controller = controller_of(policy, gait);
  o.x = x;
  o.y = y;
  o.yaw = yaw;
  o.floor_height = floor_height;
  o.timestep = timestep;
  if (idle >= 0.0)
    o.power.idle = idle;
  return o;
}

PyObject *energy_dict(const ph::legged_energy &e) {
  return Py_BuildValue("{s:d,s:d,s:d,s:d,s:d}", "motors", e.motors, "copper", e.copper, "idle",
                       e.idle, "time", e.time, "total", e.total());
}

PyObject *feet_list(const std::vector<ph::legged_foot> &feet) {
  PyObject *l = PyList_New(static_cast<Py_ssize_t>(feet.size()));
  for (std::size_t i = 0; i < feet.size(); ++i) {
    PyObject *d = PyDict_New();
    pycvc_physics::put(d, "down", PyBool_FromLong(feet[i].down ? 1 : 0));
    pycvc_physics::put(d, "force", pycvc_physics::tuple3(feet[i].force));
    pycvc_physics::put(d, "position", pycvc_physics::tuple3(feet[i].position));
    PyList_SET_ITEM(l, static_cast<Py_ssize_t>(i), d);
  }
  return l;
}

// A sequence of strings.
std::vector<std::string> strings_of(PyObject *o, const char *what) {
  PyObject *seq = o && !PyUnicode_Check(o) ? PySequence_Fast(o, what) : nullptr;
  if (!seq) {
    PyErr_Clear();
    throw std::invalid_argument(std::string(what) + ": expected a sequence of strings");
  }
  std::vector<std::string> out(static_cast<std::size_t>(PySequence_Fast_GET_SIZE(seq)));
  for (std::size_t i = 0; i < out.size(); ++i) {
    const char *c = PyUnicode_AsUTF8(PySequence_Fast_GET_ITEM(seq, static_cast<Py_ssize_t>(i)));
    if (!c) {
      Py_DECREF(seq);
      PyErr_Clear();
      throw std::invalid_argument(std::string(what) + ": expected strings");
    }
    out[i] = c;
  }
  Py_DECREF(seq);
  return out;
}

// legged_plant.touches(i): a dict each, the world's body (its id, None for another robot),
// whether it is a static surface, the other robot (its agent, None for the world's), the impulse
// on it, its moment about the origin, where, the largest force and the contact steps.
PyObject *touch_list(const std::vector<ph::mujoco_world_touch> &touches) {
  PyObject *l = PyList_New(static_cast<Py_ssize_t>(touches.size()));
  for (std::size_t i = 0; i < touches.size(); ++i) {
    const ph::mujoco_world_touch &t = touches[i];
    const bool robot = !t.body.valid() && t.tag >= 0;
    PyObject *d = PyDict_New();
    pycvc_physics::put(d, "body", t.body.valid() ? PyLong_FromUnsignedLong(t.body.value)
                                                 : (Py_INCREF(Py_None), Py_None));
    pycvc_physics::put(d, "static", PyBool_FromLong(t.face ? 1 : 0));
    pycvc_physics::put(d, "robot", robot ? PyLong_FromLong(t.tag) : (Py_INCREF(Py_None), Py_None));
    pycvc_physics::put(d, "impulse", pycvc_physics::tuple3(t.impulse));
    pycvc_physics::put(d, "moment", pycvc_physics::tuple3(t.moment));
    pycvc_physics::put(d, "point", pycvc_physics::tuple3(t.point));
    pycvc_physics::put(d, "peak_force", PyFloat_FromDouble(t.peak_force));
    pycvc_physics::put(d, "contacts", PyLong_FromLong(t.contacts));
    PyList_SET_ITEM(l, static_cast<Py_ssize_t>(i), d);
  }
  return l;
}

PyObject *legged_state(const ph::legged_robot &r) {
  PyObject *d = PyDict_New();
  pycvc_physics::put(d, "time", PyFloat_FromDouble(r.time()));
  pycvc_physics::put(d, "steps", PyLong_FromLongLong(r.steps()));
  pycvc_physics::put(d, "position", pycvc_physics::tuple3(r.base_position()));
  pycvc_physics::put(d, "rotation", pycvc_physics::tuple4(r.base_rotation()));
  pycvc_physics::put(d, "velocity", pycvc_physics::tuple3(r.base_velocity()));
  pycvc_physics::put(d, "spin", pycvc_physics::tuple3(r.base_spin()));
  pycvc_physics::put(d, "heading", PyFloat_FromDouble(r.heading()));
  pycvc_physics::put(d, "heading_velocity", pycvc_physics::tuple3(r.heading_velocity()));
  pycvc_physics::put(d, "height", PyFloat_FromDouble(r.base_height()));
  pycvc_physics::put(d, "up_z", PyFloat_FromDouble(r.up_z()));
  pycvc_physics::put(d, "fallen", PyBool_FromLong(r.fallen() ? 1 : 0));
  pycvc_physics::put(d, "standing", PyBool_FromLong(r.controller().standing() ? 1 : 0));
  pycvc_physics::put(d, "command", pycvc_physics::tuple3(r.controller().command()));
  return d;
}

PyObject *strings_list(const std::vector<std::string> &v) {
  PyObject *l = PyList_New(static_cast<Py_ssize_t>(v.size()));
  for (std::size_t i = 0; i < v.size(); ++i)
    PyList_SET_ITEM(l, static_cast<Py_ssize_t>(i), PyUnicode_FromString(v[i].c_str()));
  return l;
}

PyObject *doubles_list(const std::vector<double> &v) {
  PyObject *l = PyList_New(static_cast<Py_ssize_t>(v.size()));
  for (std::size_t i = 0; i < v.size(); ++i)
    PyList_SET_ITEM(l, static_cast<Py_ssize_t>(i), PyFloat_FromDouble(v[i]));
  return l;
}

PyObject *policy_info(const ph::legged_policy_file &f) {
  const ph::legged_policy_spec &s = f.spec;
  PyObject *d = PyDict_New();
  pycvc_physics::put(d, "name", PyUnicode_FromString(s.name.c_str()));
  pycvc_physics::put(d, "robot", PyUnicode_FromString(s.robot.c_str()));
  pycvc_physics::put(d, "source", PyUnicode_FromString(s.source.c_str()));
  pycvc_physics::put(d, "joints", strings_list(s.joints));
  pycvc_physics::put(d, "default_pose", doubles_list(s.default_pose));
  pycvc_physics::put(d, "action", PyUnicode_FromString(mode_name(s.action)));
  pycvc_physics::put(d, "action_scale", doubles_list(s.action_scale));
  pycvc_physics::put(d, "kp", doubles_list(s.kp));
  pycvc_physics::put(d, "kd", doubles_list(s.kd));
  pycvc_physics::put(d, "control_period", PyFloat_FromDouble(s.control_period));
  pycvc_physics::put(d, "physics_step", PyFloat_FromDouble(s.physics_step));
  std::vector<std::string> terms;
  for (const ph::policy_obs_term &t : s.observation)
    terms.push_back(t.name);
  pycvc_physics::put(d, "terms", strings_list(terms));
  pycvc_physics::put(d, "observation_size", PyLong_FromLong(s.observation_size()));
  pycvc_physics::put(d, "inputs", PyLong_FromLong(f.network.inputs));
  pycvc_physics::put(d, "outputs", PyLong_FromLong(f.network.outputs));
  pycvc_physics::put(d, "layers", PyLong_FromLong(static_cast<long>(f.network.layers.size())));
  pycvc_physics::put(d, "recurrent", PyBool_FromLong(ph::policy_net(f.network).recurrent() ? 1 : 0));
  pycvc_physics::put(d, "command_min", pycvc_physics::tuple3(s.command_min));
  pycvc_physics::put(d, "command_max", pycvc_physics::tuple3(s.command_max));
  return d;
}

} // namespace pycvc_mujoco
%}

%inline %{
namespace pycvc {
// What a cvc-legged-policy/1 file holds (its spec, its network's shape) as a dict; raises
// RuntimeError for a file that does not parse or fit together.
PyObject *legged_policy_info(const std::string &path) {
  return pycvc_mujoco::policy_info(cvc::physics::read_legged_policy(path));
}
// A policy file's network over a sequence of observations (a list of lists), its memory carried
// from one to the next: the actions, one list each. For checking a conversion against torch.
PyObject *legged_policy_forward(const std::string &path, PyObject *observations) {
  cvc::physics::policy_net net(cvc::physics::read_legged_policy(path).network);
  PyObject *seq = PySequence_Fast(observations, "legged_policy_forward: a list of observations");
  if (!seq) {
    PyErr_Clear();
    throw std::invalid_argument("legged_policy_forward: a list of observations");
  }
  const Py_ssize_t n = PySequence_Fast_GET_SIZE(seq);
  std::vector<std::vector<double>> xs;
  try {
    for (Py_ssize_t i = 0; i < n; ++i)
      xs.push_back(pycvc_mujoco::doubles_of(PySequence_Fast_GET_ITEM(seq, i),
                                            "legged_policy_forward: an observation"));
  } catch (...) {
    Py_DECREF(seq);
    throw;
  }
  Py_DECREF(seq);
  PyObject *out = PyList_New(n);
  for (Py_ssize_t i = 0; i < n; ++i)
    PyList_SET_ITEM(out, i, pycvc_mujoco::doubles_list(net.forward(xs[static_cast<std::size_t>(i)])));
  return out;
}
} // namespace pycvc
%}

%rename(legged_snapshot) pycvc_mujoco::legged_snapshot;
namespace pycvc_mujoco {
struct legged_snapshot {};
} // namespace pycvc_mujoco

// ── cvc::physics::legged_robot ────────────────────────────────────────────────

%rename(legged_robot) cvc::physics::legged_robot;
%feature("kwargs") cvc::physics::legged_robot::legged_robot;
%feature("kwargs") cvc::physics::legged_robot::push;
%feature("kwargs") cvc::physics::legged_robot::push_at;

namespace cvc {
namespace physics {
class legged_robot {
public:
  ~legged_robot();
};
} // namespace physics
} // namespace cvc

%extend cvc::physics::legged_robot {
  // The robot in the MJCF `model` (the Go2: <menagerie>/unitree_go2/scene.xml) on `terrain` (a
  // pycvc.height_field, copied; None: the model's floor at floor_height), standing at (x, y)
  // facing yaw. Its controller: `policy`, a cvc-legged-policy/1 file, else the stand-in trot with
  // `gait`'s options. `idle` (W, >= 0) replaces the power model's idle draw.
  legged_robot(const std::string &model, const cvc::height_field *terrain = nullptr,
               const std::string &policy = "", PyObject *gait = nullptr, double x = 0.0,
               double y = 0.0, double yaw = 0.0, double floor_height = 0.0,
               double timestep = 0.0, double idle = -1.0) {
    return new cvc::physics::legged_robot(pycvc_mujoco::legged_options(
        model, terrain, policy, gait, x, y, yaw, floor_height, timestep, idle));
  }

  // ── the robot ──
  int base_body() const { return $self->base(); }
  double mass() const { return $self->mass(); }
  int joints() const { return $self->joints(); }
  PyObject *joint_names() const { return pycvc_mujoco::strings_list($self->joint_names()); }
  std::string controller_name() const { return $self->controller().name(); }
  double control_period() const { return $self->control_period(); }
  // The commands its controller tracks: ((vx, vy, wz) min, max).
  PyObject *command_range() const {
    return Py_BuildValue("(NN)", pycvc_physics::tuple3($self->controller().command_min()),
                         pycvc_physics::tuple3($self->controller().command_max()));
  }
  // The MuJoCo body id of a body by name (-1 when none), for push.
  int body(const std::string &name) const { return $self->robot().body(name); }

  // ── commands ──
  void reset(double x = 0.0, double y = 0.0, double yaw = 0.0) { $self->reset(x, y, yaw); }
  // The velocity command (heading frame: forward m/s, left m/s, yaw rad/s), clipped; returns what
  // was kept. It hands the joints back to the controller.
  PyObject *set_command(double vx, double vy = 0.0, double wz = 0.0) {
    return pycvc_physics::tuple3($self->set_command(vx, vy, wz));
  }
  // The joints directly, in joint_names()' order, until use_controller().
  void set_joint_targets(PyObject *q) {
    $self->set_joint_targets(pycvc_mujoco::doubles_of(q, "legged_robot.set_joint_targets"));
  }
  void set_joint_torques(PyObject *tau) {
    $self->set_joint_torques(pycvc_mujoco::doubles_of(tau, "legged_robot.set_joint_torques"));
  }
  void set_joint_gains(PyObject *kp, PyObject *kd) {
    $self->set_joint_gains(pycvc_mujoco::doubles_of(kp, "legged_robot.set_joint_gains: kp"),
                           pycvc_mujoco::doubles_of(kd, "legged_robot.set_joint_gains: kd"));
  }
  void use_controller() { $self->use_controller(); }
  // "controller", "targets" or "torques".
  std::string driving() const {
    switch ($self->driving()) {
    case cvc::physics::legged_robot::drive::targets:
      return "targets";
    case cvc::physics::legged_robot::drive::torques:
      return "torques";
    default:
      return "controller";
    }
  }

  // ── pushes ── world axes; for `duration` s (<= 0: until clear_pushes).
  void push(int body, PyObject *force, PyObject *torque = nullptr, double duration = 0.0) {
    $self->push(body, pycvc_physics::vec3_of(force, "legged_robot.push: force"),
                pycvc_physics::vec3_of(torque, "legged_robot.push: torque"), duration);
  }
  void push_at(int body, PyObject *force, PyObject *point, double duration = 0.0) {
    $self->push_at(body, pycvc_physics::vec3_of(force, "legged_robot.push_at: force"),
                   pycvc_physics::vec3_of(point, "legged_robot.push_at: point"), duration);
  }
  void clear_pushes() { $self->clear_pushes(); }
  PyObject *push_force() const { return pycvc_physics::tuple3($self->push_force()); }

  // ── stepping ── control periods, or MuJoCo steps; without the GIL.
  void step(int periods = 1) {
    pycvc::gil_release nogil;
    $self->step(periods);
  }
  void advance(int steps) {
    pycvc::gil_release nogil;
    $self->advance(steps);
  }

  // ── the state ──
  // A dict: time, steps, position, rotation (w, x, y, z), velocity and spin (world axes),
  // heading, heading_velocity (forward, left, yaw rate), height over the ground, up_z, fallen,
  // standing (the stand-in's stand mode), command.
  PyObject *state() const { return pycvc_mujoco::legged_state(*$self); }
  pycvc::ArrayView joint_angles() const { return pycvc_mujoco::array_of($self->joint_angles()); }
  pycvc::ArrayView joint_speeds() const { return pycvc_mujoco::array_of($self->joint_speeds()); }
  pycvc::ArrayView joint_torques() const { return pycvc_mujoco::array_of($self->joint_torques()); }
  pycvc::ArrayView joint_commands() const { return pycvc_mujoco::array_of($self->joint_commands()); }
  // Each foot: down, force (the ground's on it, N), position.
  PyObject *feet() const { return pycvc_mujoco::feet_list($self->feet()); }
  int body_contacts() const { return $self->body_contacts(); }
  int trunk_contacts() const { return $self->trunk_contacts(); }
  bool fallen() const { return $self->fallen(); }
  double ground_at(double x, double y) const { return $self->ground_at(x, y); }
  // The policy's observation now (a converted policy's controller only).
  pycvc::ArrayView observation() const {
    const auto *p = dynamic_cast<const cvc::physics::legged_policy_controller *>(&$self->controller());
    if (!p)
      throw std::invalid_argument("legged_robot.observation: its controller is not a policy");
    return pycvc_mujoco::array_of(p->observe($self->observe()));
  }

  // ── energy ── J drawn: motors, copper, idle, time, total.
  PyObject *energy() const { return pycvc_mujoco::energy_dict($self->energy()); }
  double power() const { return $self->power(); }
  double distance() const { return $self->distance(); }
  double cost_of_transport() const { return $self->cost_of_transport(); }
  // The power model: idle (W) and copper (W / (N m)^2 per joint).
  PyObject *power_model() const {
    return Py_BuildValue("{s:d,s:N}", "idle", $self->power_model().idle, "copper",
                         pycvc_mujoco::doubles_list($self->power_model().copper));
  }

  // ── snapshots ──
  pycvc_mujoco::legged_snapshot save() const { return pycvc_mujoco::legged_snapshot{$self->save()}; }
  void restore(const pycvc_mujoco::legged_snapshot &s) { $self->restore(s.s); }
  unsigned long long digest() const { return $self->digest(); }
}

// ── cvc::physics::legged_plant ────────────────────────────────────────────────

%rename(legged_plant) cvc::physics::legged_plant;
%feature("kwargs") cvc::physics::legged_plant::legged_plant;
%pythonappend cvc::physics::legged_plant::legged_plant %{
  # The merged __init__ takes *args, **kwargs: world is the tenth argument.
  self._world = args[9] if len(args) > 9 else kwargs.get("world")
%}

namespace cvc {
namespace physics {
class legged_plant {
public:
  ~legged_plant();
  int size() const;
};
} // namespace physics
} // namespace cvc

%extend cvc::physics::legged_plant {
  // A sim_world's agents as legged robots (pycvc.nav_sim_world_set_plant): each one the `model`
  // (empty: the Go2 under CVC_MUJOCO_MENAGERIE) under `policy` or the stand-in, on `terrain` (in
  // metres; None: flat at ground_z). The bicycle nav plans with: `wheelbase` (m) and `max_steer`
  // (rad). A robot fallen for right_after s is stood up where it lies (0: never). With `world`
  // (a physics_world, kept alive by the plant, which steps it: nav's tick a whole number of its
  // fixed_dt) the robots meet its moving bodies both ways and its static ones as walls; with
  // robots_meet, each other; each through its `contact_slots` (0: only its ground). The ground's
  // friction by the terrain's surface id: `ground_friction` (numbers; nan keeps the model's),
  // else, with a world, `terrain_surfaces` (the names of its materials for surfaces 0, 1, ...).
  legged_plant(const std::string &model = "", const std::string &policy = "",
               PyObject *gait = nullptr, const cvc::height_field *terrain = nullptr,
               double ground_z = 0.0, double metres_per_world_unit = 1.0,
               double wheelbase = 0.387, double max_steer = 0.6, double right_after = 2.0,
               cvc::physics::world *world = nullptr, int contact_slots = 16,
               bool robots_meet = true, PyObject *ground_friction = nullptr,
               PyObject *terrain_surfaces = nullptr) {
    cvc::physics::legged_plant_options o;
    o.physics = world;
    o.contact_slots = contact_slots;
    o.robots_meet = robots_meet;
    if (ground_friction && ground_friction != Py_None)
      o.ground_friction = pycvc_mujoco::doubles_of(ground_friction, "legged_plant: ground_friction");
    if (terrain_surfaces && terrain_surfaces != Py_None)
      o.terrain_surfaces =
          pycvc_mujoco::strings_of(terrain_surfaces, "legged_plant: terrain_surfaces");
    o.robot.model = model;
    o.robot.controller = pycvc_mujoco::controller_of(policy, gait);
    if (terrain)
      o.robot.terrain = std::make_shared<cvc::height_field>(*terrain);
    o.plant.ground_z = ground_z;
    o.plant.metres_per_world_unit = metres_per_world_unit;
    o.wheelbase = wheelbase;
    o.max_steer = max_steer;
    o.right_after = right_after;
    return new cvc::physics::legged_plant(o);
  }
  // Agent i's robot now (legged_robot.state()'s dict), its feet, its energy books.
  PyObject *state(int i) const {
    pycvc_physics::need_agent(i, $self->size(), "legged_plant.state");
    return pycvc_mujoco::legged_state($self->robot(i));
  }
  PyObject *feet(int i) const {
    pycvc_physics::need_agent(i, $self->size(), "legged_plant.feet");
    return pycvc_mujoco::feet_list($self->robot(i).feet());
  }
  PyObject *energy(int i) const {
    pycvc_physics::need_agent(i, $self->size(), "legged_plant.energy");
    return pycvc_mujoco::energy_dict($self->robot(i).energy());
  }
  // J agent i drew over the last tick; the velocity command its controller got; how many times
  // it was stood up again.
  double energy_step(int i) const {
    pycvc_physics::need_agent(i, $self->size(), "legged_plant.energy_step");
    return $self->energy_step(i);
  }
  PyObject *robot_command(int i) const {
    pycvc_physics::need_agent(i, $self->size(), "legged_plant.robot_command");
    return pycvc_physics::tuple3($self->robot_command(i));
  }
  int righted(int i) const {
    pycvc_physics::need_agent(i, $self->size(), "legged_plant.righted");
    return $self->righted(i);
  }
  // What agent i's robot touched over the last tick (touch dicts, each world step's in order),
  // and the static surfaces it came to touch.
  PyObject *touches(int i) const {
    pycvc_physics::need_agent(i, $self->size(), "legged_plant.touches");
    return pycvc_mujoco::touch_list($self->touches(i));
  }
  int static_contacts_step(int i) const {
    pycvc_physics::need_agent(i, $self->size(), "legged_plant.static_contacts_step");
    return $self->static_contacts_step(i);
  }
  // Agent i's ground friction by surface id now (nan: the model's; empty: the model's
  // everywhere).
  PyObject *ground_friction(int i) const {
    pycvc_physics::need_agent(i, $self->size(), "legged_plant.ground_friction");
    return pycvc_mujoco::doubles_list($self->robot(i).robot().ground_friction());
  }
}
