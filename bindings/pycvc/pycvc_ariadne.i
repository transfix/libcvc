// pycvc_ariadne.i — the GL-free half of a Python Ariadne host, in pycvc:
//
// - pycvc.host_function(name, fn, is_async=False, with_call=False, done_channel=""): a Python
//   callable as a host function with arguments and a value (pycvc::host_function, pycvc_value.h).
//   pycvc builds it because the value conversion lives here; pycvc_gl.AriRuntime and pycvc.AriApp
//   register it (register_host_function), and the document calls it as (name a b ...).
// - pycvc.AriApp(app, prefix="ari"): cvc::ariadne::AppRuntime with no backend and no scene, for
//   running a document's programs with no window and no GL (tests, CI, a server). Its init:,
//   residents, actions, host functions and state behave as under arigl; nothing is drawn, so a
//   computed bind: or text: is never evaluated, and a document that requires gl.scene does not
//   load. pycvc.ari.Host(mode="headless") drives it. grid(node, cell, half) and world_geometry(node)
//   read the scene's world (SceneWorld) wherever it runs: this runtime's, or, attached to a drawn
//   host's runtime (ari_app_attach), its renderer's.
// - pycvc.ari_app_attach(app, runtime): an AriApp over a scripting host's own AppRuntime (arix,
//   ariglx lend it as a "cvc.ariadne.AppRuntime" capsule, _arihost.runtime()), which it does not
//   own: the host's python: blocks register their functions through it, and
//   pycvc.ari.Host() drives it in arix.
// - pycvc.WorldEntities: the running world's entities (its vehicles, WorldVehicles), from
//   AriApp.entities() or pycvc.world_entities(app, runtime) over a "cvc.ariadne.AppRuntime"
//   capsule (a GL host's: pycvc_gl.AriRuntime.app_runtime_capsule()). It lists, spawns and
//   removes them, sets their intents (set_intent: a steer and acceleration, a force), and places
//   the `pose` entities an outside simulation runs (set_pose, set_poses: no plant integrates them).
// - pycvc.ServerDocumentRuntime(app, room): a relay's server document (arisrv --doc,
//   cvc::ariadne::ServerDocument) run in this process as the relay runs it, its world in a holon:
//   pycvc.ariadne.testing.ServerHarness(document=) runs a service's server document with it, so
//   the program's host.entities reaches that document's world as it does in arisrvx.
//
// The GIL: frame()/step()/load()/run_program's drain and wait_idle() release it, so a Python
// function the document calls (which takes it back) and an async function on a pool thread run.
// %include'd from pycvc.i after pycvc_exec.h. NOTE: a SWIG interface file — do NOT run clang-format.
%{
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/holon.h> // world_tick: the local holon (OW7h)
#include <cvc/ariadne/server_document.h> // ServerDocumentRuntime: a relay's document, here
#include <cvc/ariadne/world_trace.h> // OW7j: the entities' verbs recorded, a world trace
#include <cvc/ariadne/world_vehicles.h>
#include <cvc/core/input_trace.h>
#include <cvc/nav/world_grid.h>
#include <cvc/world/world_geometry.h>
#include <cmath>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/state/state_exec/async_host.h>
#include <stdexcept>

namespace pycvc {

// A Python callable as a C++ callback: it owns a reference (dropped under the GIL), takes the GIL
// for each call, and prints (never propagates) a Python exception, as pycvc_gl's handlers do.
static std::function<void()> ariadne_void_callback(PyObject *fn, const char *who) {
  if (fn == nullptr || !PyCallable_Check(fn))
    throw std::invalid_argument(std::string(who) + ": expected a callable");
  std::shared_ptr<PyObject> held = python_ref(fn);
  return [held]() {
    PyGILState_STATE g = PyGILState_Ensure();
    PyObject *r = PyObject_CallObject(held.get(), nullptr);
    if (r == nullptr)
      PyErr_Print();
    Py_XDECREF(r);
    PyGILState_Release(g);
  };
}

static std::function<void(const std::string &)> ariadne_done_callback(PyObject *fn,
                                                                     const char *who) {
  if (fn == nullptr || fn == Py_None)
    return nullptr;
  if (!PyCallable_Check(fn))
    throw std::invalid_argument(std::string(who) + ": done must be callable or None");
  std::shared_ptr<PyObject> held = python_ref(fn);
  return [held](const std::string &how) {
    PyGILState_STATE g = PyGILState_Ensure();
    PyObject *r = PyObject_CallFunction(held.get(), "s", how.c_str());
    if (r == nullptr)
      PyErr_Print();
    Py_XDECREF(r);
    PyGILState_Release(g);
  };
}

host_function make_host_function(const std::string &name, PyObject *fn, bool is_async,
                                 bool with_call, const std::string &done_channel) {
  if (name.empty())
    throw std::invalid_argument("pycvc.host_function: the name is empty");
  host_function f;
  f.name = name;
  if (is_async) {
    f.marshal = python_async_marshal("pycvc.host_function", name, fn, with_call);
    f.done_channel = done_channel;
  } else {
    if (with_call)
      throw std::invalid_argument("pycvc.host_function: with_call is for an async function");
    if (!done_channel.empty())
      throw std::invalid_argument("pycvc.host_function: done_channel is for an async function");
    f.call = python_native_fn("pycvc.host_function", name, fn);
  }
  return f;
}

// A world's entities for a Python host (WorldVehicles): over an AppRuntime it does not own, finding
// the running world again on each call, so it follows a reload. list(), spawn() and despawn() run
// on the thread that drains the runtime (a frame hook, a host function); set_intent(), intent(),
// clear_intent(), set_pose(), set_poses() and pose() from any thread while the document is loaded.
// Each call holds the world (AppRuntime::lock_world) while it reaches it, so a holon's thread
// (set_world_thread) steps it between calls, never during one (OW7h). A server document's world,
// which arisrv's holon steps on the relay's thread, is held the same way (set_world_hold): there
// arisrvx's program calls them all from its script thread (pycvc.ariadne's host.entities).
// Without a world with vehicles, list() is empty and the rest return False / 0 / None.
class WorldEntities {
public:
  WorldEntities(std::shared_ptr<cvc::app> app, cvc::ariadne::AppRuntime *rt)
      : app_(std::move(app)), rt_(rt) {
    if (!app_ || !rt_)
      throw std::invalid_argument("pycvc.WorldEntities: no app or no runtime");
  }
  bool available() const {
    const auto held = hold();
    return vehicles() != nullptr;
  }
  // OW7j: record the verbs below that take (spawn, despawn, set_intent, clear_intent, set_pose,
  // set_poses, set_goal, set_wander, set_policy, set_nav_scale) as a world trace's events, on
  // `recorder` (pycvc.input_trace_recorder over the app's world clock, started with
  // AriApp.world_trace_header()); None stops. The recorder must outlive the recording (the
  // binding keeps it alive).
  void record(cvc::input_trace_recorder *recorder) { rec_ = recorder; }
  bool recording() const { return rec_ != nullptr; }

  // One dict per entity: id, name, archetype, team, controller, plant, placed, x, y, z, yaw, speed,
  // power_kw, energy_wh, distance, gear, the command its plant took (steer, accel) and its intent;
  // vx, vy (m/s), steer (rad), goal_x, goal_y, reach (m), reached, collided (a contact with a
  // body other than the ground, or another vehicle, since the last tick); and its body: length, width,
  // wheelbase (m), max_steer (rad), max_accel, max_decel (m/s^2), max_speed (m/s), and its wading
  // (pycvc.wading_desc.as_dict's form: enabled, fording_depth (m), ...).
  PyObject *list() const {
    const auto held = hold();
    PyObject *out = PyList_New(0);
    if (!out)
      return nullptr;
    if (cvc::ariadne::WorldVehicles *v = vehicles())
      for (const cvc::ariadne::entity_info &e : v->entities()) {
        PyObject *d = PyDict_New();
        put(d, "id", PyLong_FromUnsignedLongLong(e.id));
        put(d, "name", PyUnicode_FromString(e.spec.name.c_str()));
        put(d, "archetype", PyUnicode_FromString(e.spec.archetype.c_str()));
        put(d, "team", PyLong_FromLong(e.spec.team));
        put(d, "collision_group", PyLong_FromUnsignedLong(e.spec.collision_group));
        put(d, "controller", PyUnicode_FromString(e.spec.controller.c_str()));
        put(d, "plant", PyUnicode_FromString(e.plant.c_str()));
        put(d, "placed", PyBool_FromLong(e.placed ? 1 : 0));
        put(d, "x", PyFloat_FromDouble(e.x));
        put(d, "y", PyFloat_FromDouble(e.y));
        put(d, "z", PyFloat_FromDouble(e.z));
        put(d, "yaw", PyFloat_FromDouble(e.yaw));
        put(d, "speed", PyFloat_FromDouble(e.speed));
        put(d, "power_kw", PyFloat_FromDouble(e.power_kw));
        put(d, "energy_wh", PyFloat_FromDouble(e.energy_wh));
        put(d, "distance", PyFloat_FromDouble(e.distance));
        put(d, "gear", PyLong_FromLong(e.gear));
        put(d, "command_steer", PyFloat_FromDouble(e.command_steer));
        put(d, "command_accel", PyFloat_FromDouble(e.command_accel));
        put(d, "intent", intent_dict(e.intent));
        put(d, "vx", PyFloat_FromDouble(e.vx));
        put(d, "vy", PyFloat_FromDouble(e.vy));
        put(d, "steer", PyFloat_FromDouble(e.steer));
        put(d, "goal_x", PyFloat_FromDouble(e.goal_x));
        put(d, "goal_y", PyFloat_FromDouble(e.goal_y));
        put(d, "reach", PyFloat_FromDouble(e.reach));
        put(d, "reached", PyBool_FromLong(e.reached ? 1 : 0));
        put(d, "collided", PyBool_FromLong(e.obstacle_contacts > 0 || e.vehicle_contact ? 1 : 0));
        cvc::physics::vehicle_desc body = cvc::physics::vehicle_desc::humvee();
        for (const cvc::ariadne::vehicle_archetype &a : v->archetypes())
          if (a.id == e.spec.archetype) {
            try {
              body = cvc::ariadne::vehicle_desc_of(a, e.spec.mass, e.spec.max_speed);
            } catch (const std::exception &) {
            }
            break;
          }
        put(d, "length", PyFloat_FromDouble(2.0 * body.half_extents.x));
        put(d, "width", PyFloat_FromDouble(2.0 * body.half_extents.y));
        put(d, "wheelbase", PyFloat_FromDouble(body.wheelbase()));
        put(d, "max_steer", PyFloat_FromDouble(body.max_steer));
        put(d, "max_accel", PyFloat_FromDouble(body.max_accel));
        put(d, "max_decel", PyFloat_FromDouble(body.max_decel));
        put(d, "max_speed", PyFloat_FromDouble(body.max_speed));
        {
          const cvc::physics::wading_desc &g = body.wading;
          put(d, "wading",
              Py_BuildValue("{s:O,s:d,s:d,s:d,s:d,s:d,s:d,s:d,s:d}", "enabled",
                            g.enabled ? Py_True : Py_False, "displacement", g.displacement,
                            "wheel_displacement", g.wheel_displacement, "wheel_drag",
                            g.wheel_drag, "underbody_depth", g.underbody_depth, "underbody_drag",
                            g.underbody_drag, "tire_pressure", g.tire_pressure, "fording_depth",
                            g.fording_depth, "flood_area", g.flood_area));
        }
        put(d, "posed", PyBool_FromLong(e.posed ? 1 : 0));
        put(d, "pose", e.posed ? pose_dict(e.pose) : (Py_INCREF(Py_None), Py_None));
        PyList_Append(out, d);
        Py_DECREF(d);
      }
    return out;
  }
  // A spawn (entity_spec): its id, or 0 when it was refused (why() says why). `at` is None (a
  // spawn point, else a free point) or (x, y) / (x, y, yaw_degrees) in world metres. `policy`
  // (OW7i): its nav@1 policy, a .cvcnav path held to `sha256` when one is given ("" its fleet's,
  // else the built-in net), as set_policy() gives one later. `collision_group` (OW7i): 0 none;
  // entities in two different groups neither touch nor steer around each other (training arms
  // in one world), and all meet the world and those in none. `plant` (OW7k): jolt, kinematic,
  // dynamic or dynamic4w in place of its archetype's ("" the archetype's).
  unsigned long long spawn(const std::string &archetype, const std::string &name = "",
                           const std::string &controller = "", int team = 0,
                           PyObject *at = nullptr, double mass = 0.0, double max_speed = 0.0,
                           const std::string &policy = "", const std::string &sha256 = "",
                           unsigned long collision_group = 0, const std::string &plant = "",
                           PyObject *color = nullptr) {
    const auto held = hold();
    why_.clear();
    cvc::ariadne::WorldVehicles *v = vehicles();
    if (!v) {
      why_ = "no world with vehicles";
      return 0;
    }
    cvc::ariadne::entity_spec s;
    s.archetype = archetype;
    s.name = name;
    s.controller = controller;
    s.team = team;
    s.mass = mass;
    s.max_speed = max_speed;
    if (collision_group > 0xFFFFFFFEul)
      throw std::invalid_argument("pycvc.WorldEntities.spawn: collision_group must be below "
                                  "4294967295");
    s.collision_group = static_cast<std::uint32_t>(collision_group);
    s.plant = plant;
    s.policy = policy;
    s.policy_sha256 = policy.empty() ? std::string() : sha256;
    if (at && at != Py_None) {
      PyObject *seq = PySequence_Fast(at, "pycvc.WorldEntities.spawn: at must be (x, y[, yaw])");
      if (!seq)
        throw std::invalid_argument("pycvc.WorldEntities.spawn: at must be (x, y[, yaw])");
      const Py_ssize_t n = PySequence_Fast_GET_SIZE(seq);
      double xyz[3] = {0.0, 0.0, 0.0};
      for (Py_ssize_t i = 0; i < n && i < 3; ++i)
        xyz[i] = PyFloat_AsDouble(PySequence_Fast_GET_ITEM(seq, i));
      Py_DECREF(seq);
      if (PyErr_Occurred()) {
        PyErr_Clear();
        throw std::invalid_argument("pycvc.WorldEntities.spawn: at must hold numbers");
      }
      if (n < 2 || n > 3)
        throw std::invalid_argument("pycvc.WorldEntities.spawn: at must be (x, y[, yaw])");
      s.placed = true;
      s.x = xyz[0];
      s.y = xyz[1];
      if (n == 3)
        s.yaw = xyz[2] * 3.14159265358979323846 / 180.0;
    }
    // Its look's primary colour (a box look's), (r, g, b) in [0, 1].
    if (color && color != Py_None) {
      PyObject *seq = PySequence_Fast(color, "pycvc.WorldEntities.spawn: color must be (r, g, b)");
      if (!seq || PySequence_Fast_GET_SIZE(seq) != 3) {
        Py_XDECREF(seq);
        PyErr_Clear();
        throw std::invalid_argument("pycvc.WorldEntities.spawn: color must be (r, g, b)");
      }
      for (Py_ssize_t i = 0; i < 3; ++i)
        s.color[static_cast<std::size_t>(i)] =
            static_cast<float>(PyFloat_AsDouble(PySequence_Fast_GET_ITEM(seq, i)));
      Py_DECREF(seq);
      if (PyErr_Occurred()) {
        PyErr_Clear();
        throw std::invalid_argument("pycvc.WorldEntities.spawn: color must hold numbers");
      }
    }
    return cvc::ariadne::trace_spawn(*v, rec_, s, &why_);
  }
  std::string why() const { return why_; }
  bool despawn(unsigned long long id) {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    return v && cvc::ariadne::trace_despawn(*v, rec_, id);
  }
  // An intent (entity_intent): `steer` (rad, + left) and `accel` (m/s^2) as the command, `mode`
  // "replace", "blend" (with `weight`) or "off" ("": replace when a steer or an accel is given,
  // else off), and `force` (fx, fy) in m/s^2, world frame. False for an id that is not an entity.
  bool set_intent(unsigned long long id, PyObject *steer = nullptr, PyObject *accel = nullptr,
                  const std::string &mode = "", double weight = 0.5, PyObject *force = nullptr,
                  bool force_steers = true) {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    if (!v)
      return false;
    cvc::ariadne::entity_intent in;
    const bool has_steer = number(steer, "steer", in.steer);
    const bool has_accel = number(accel, "accel", in.accel);
    if (mode.empty())
      in.command = has_steer || has_accel ? cvc::ariadne::entity_intent::mode::replace
                                          : cvc::ariadne::entity_intent::mode::off;
    else if (!cvc::ariadne::parse_intent_mode(mode, in.command))
      throw std::invalid_argument("pycvc.WorldEntities.set_intent: mode must be replace, blend or "
                                  "off, not '" + mode + "'");
    if (!(weight >= 0.0 && weight <= 1.0))
      throw std::invalid_argument("pycvc.WorldEntities.set_intent: weight must be in [0, 1]");
    in.weight = weight;
    if (force && force != Py_None) {
      PyObject *seq = PySequence_Fast(force, "pycvc.WorldEntities.set_intent: force must be (fx, fy)");
      if (!seq)
        throw std::invalid_argument("pycvc.WorldEntities.set_intent: force must be (fx, fy)");
      const bool two = PySequence_Fast_GET_SIZE(seq) == 2;
      if (two) {
        in.force_x = PyFloat_AsDouble(PySequence_Fast_GET_ITEM(seq, 0));
        in.force_y = PyFloat_AsDouble(PySequence_Fast_GET_ITEM(seq, 1));
      }
      Py_DECREF(seq);
      if (!two || PyErr_Occurred()) {
        PyErr_Clear();
        throw std::invalid_argument("pycvc.WorldEntities.set_intent: force must be (fx, fy)");
      }
    }
    in.force_steers = force_steers;
    return cvc::ariadne::trace_set_intent(*v, rec_, id, in);
  }
  PyObject *intent(unsigned long long id) const {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    return intent_dict(v ? v->intent(id) : cvc::ariadne::entity_intent{});
  }
  bool clear_intent(unsigned long long id) {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    return v && cvc::ariadne::trace_clear_intent(*v, rec_, id);
  }
  // A `pose` entity's pose (entity_pose): (x, y) its chassis's centre in world metres, or its rear
  // axle with rear_axle=True; z None (standing on the ground) or metres; heading, pitch and roll in
  // rad; speed (m/s, its wheels roll at it) and steer (rad, + left); t None, or the time (s) of the
  // simulation that put it there (timed poses are drawn between the last two). Taken at the next
  // physics step. False for an id that is not a `pose` entity; RuntimeError for a number that
  // is not finite.
  bool set_pose(unsigned long long id, double x, double y, PyObject *z = nullptr,
                double heading = 0.0, double pitch = 0.0, double roll = 0.0, double speed = 0.0,
                double steer = 0.0, PyObject *t = nullptr, bool rear_axle = false) {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    if (!v)
      return false;
    cvc::ariadne::entity_pose p;
    p.x = x;
    p.y = y;
    number(z, "z", p.z, "set_pose");
    p.heading = heading;
    p.pitch = pitch;
    p.roll = roll;
    p.speed = speed;
    p.steer = steer;
    number(t, "t", p.time, "set_pose");
    p.rear_axle = rear_axle;
    for (const double u : {x, y, heading, pitch, roll, speed, steer})
      if (!std::isfinite(u))
        throw std::invalid_argument("pycvc.WorldEntities.set_pose: x, y, the angles, speed and "
                                    "steer must be finite");
    return cvc::ariadne::trace_set_pose(*v, rec_, id, p);
  }
  // Many poses at once, under one lock: `ids` (N whole numbers) and `poses`, N rows of 2 to 9
  // numbers, x y [z heading pitch roll speed steer t] (NaN for z or t: not given; a short row
  // leaves the rest at set_pose's defaults), a numpy array or nested sequences. How many it took
  // (a row for an id that is not a `pose` entity, or with a number that is not finite, is left).
  unsigned long long set_poses(PyObject *ids, PyObject *poses, bool rear_axle = false) {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    if (!v)
      return 0;
    PyArrayObject *ia = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(ids, NPY_UINT64, 1, 1, NPY_ARRAY_IN_ARRAY | NPY_ARRAY_FORCECAST));
    if (!ia) {
      PyErr_Clear();
      throw std::invalid_argument("pycvc.WorldEntities.set_poses: ids must be N whole numbers");
    }
    PyArrayObject *pa = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(poses, NPY_DOUBLE, 2, 2, NPY_ARRAY_IN_ARRAY | NPY_ARRAY_FORCECAST));
    if (!pa) {
      Py_DECREF(ia);
      PyErr_Clear();
      throw std::invalid_argument("pycvc.WorldEntities.set_poses: poses must be N rows of 2 to 9 "
                                  "numbers");
    }
    const npy_intp n = PyArray_DIM(ia, 0), rows = PyArray_DIM(pa, 0), cols = PyArray_DIM(pa, 1);
    if (rows != n || cols < 2 || cols > 9) {
      Py_DECREF(ia);
      Py_DECREF(pa);
      throw std::invalid_argument("pycvc.WorldEntities.set_poses: poses must be one row of 2 to 9 "
                                  "numbers per id");
    }
    const auto *id = static_cast<const unsigned long long *>(PyArray_DATA(ia));
    const auto *m = static_cast<const double *>(PyArray_DATA(pa));
    std::vector<cvc::ariadne::entity_pose_update> batch(static_cast<std::size_t>(n));
    for (npy_intp i = 0; i < n; ++i) {
      cvc::ariadne::entity_pose &p = batch[static_cast<std::size_t>(i)].pose;
      batch[static_cast<std::size_t>(i)].id = id[i];
      double *field[9] = {&p.x, &p.y, &p.z, &p.heading, &p.pitch, &p.roll, &p.speed, &p.steer,
                          &p.time};
      for (npy_intp c = 0; c < cols; ++c)
        *field[c] = m[i * cols + c];
      p.rear_axle = rear_axle;
    }
    Py_DECREF(ia);
    Py_DECREF(pa);
    if (rec_) { // recorded one by one, each that took
      unsigned long long took = 0;
      for (const cvc::ariadne::entity_pose_update &u : batch)
        took += cvc::ariadne::trace_set_pose(*v, rec_, u.id, u.pose) ? 1 : 0;
      return took;
    }
    return v->set_poses(batch);
  }
  // The pose last given to entity `id` (a dict as set_pose's arguments), or None.
  PyObject *pose(unsigned long long id) const {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    cvc::ariadne::entity_pose p;
    if (!v || !v->pose(id, p))
      Py_RETURN_NONE;
    return pose_dict(p);
  }
  // How far (m) a pose may be from the last for the entity to move there (farther: at once).
  bool set_pose_jump(double metres) {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    if (!v)
      return false;
    v->set_pose_jump(metres);
    return true;
  }
  // Entity `id`'s goal (world metres), which nav@1 drives to; False for an id that is not one.
  bool set_goal(unsigned long long id, double x, double y) {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    return v && cvc::ariadne::trace_set_goal(*v, rec_, id, x, y);
  }
  // Whether nav@1 draws another goal at each one it reaches (True by default); False holds them.
  bool set_wander(bool wander) {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    if (!v)
      return false;
    cvc::ariadne::trace_set_wander(*v, rec_, wander);
    return true;
  }
  // OW7i: entity `id`'s nav@1 policy from its next tick: a .cvcnav path, held to `sha256` (64 hex
  // digits) when one is given; "" its fleet's again, else the built-in net. False when refused
  // (why() says why: no such nav@1 entity, a policy that cannot be loaded or run here).
  bool set_policy(unsigned long long id, const std::string &policy,
                  const std::string &sha256 = "") {
    const auto held = hold();
    why_.clear();
    cvc::ariadne::WorldVehicles *v = vehicles();
    if (!v) {
      why_ = "no world with vehicles";
      return false;
    }
    return cvc::ariadne::trace_set_policy(*v, rec_, id, policy, sha256, &why_);
  }
  // Entity `id`'s policy: {"policy": the one it was given ("" its fleet's or the built-in net),
  // "key": the one its navigator drives it with ("sha256:<hex>"; "" the built-in net, or not
  // placed)}, or None for an id that is not an entity.
  PyObject *policy(unsigned long long id) const {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    std::string p, k;
    if (!v || !v->policy_of(id, p, k))
      Py_RETURN_NONE;
    return Py_BuildValue("{s:s,s:s}", "policy", p.c_str(), "key", k.c_str());
  }
  // OW7i: whether the navigators keep their drive telemetry each tick (drive_telemetry()). Off by
  // default; the drive steers the same either way. False without a world with vehicles.
  bool set_drive_telemetry(bool on) {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    if (!v)
      return false;
    v->set_drive_telemetry(on);
    return true;
  }
  // OW7k: whether each navigator reads the settings under <prefix>.nav before each of its ticks
  // (WorldVehicles::set_nav_keys), as a host's settings panel edits them. False without a world
  // with vehicles.
  bool set_nav_keys(bool on, const std::string &prefix = "") {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    if (!v)
      return false;
    v->set_nav_keys(on, prefix);
    return true;
  }
  // Each navigator reads <prefix>.nav now, as its next tick would, seeding the keys not set
  // (WorldVehicles::pull_nav_keys). False without a world with vehicles.
  bool pull_nav_keys() {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    if (!v)
      return false;
    v->pull_nav_keys();
    return true;
  }
  // The navigators' normalized units per metre (WorldVehicles::set_nav_scale; 0.05 by default):
  // the frame a nav@1 policy sees the world in, which must be the one it was trained in. A new
  // scale makes the navigators again at once and every vehicle goes back to its start. Raises
  // RuntimeError for a scale that is not finite and > 0. False without a world with vehicles.
  bool set_nav_scale(double scale) {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    if (!v)
      return false;
    cvc::ariadne::trace_set_nav_scale(*v, rec_, scale);
    return true;
  }
  // The navigators' normalized units per metre, or 0.0 without a world with vehicles.
  double nav_scale() const {
    const auto held = hold();
    const cvc::ariadne::WorldVehicles *v = vehicles();
    return v ? v->nav_scale() : 0.0;
  }
  // OW7k: the occupancy plant `plant`'s navigator plans on now (WorldVehicles::belief): (rows,
  // cols) uint8, 1 blocked, row 0 at min_y; the grid under known, its belief under fog. None
  // when that plant has no navigator.
  PyObject *belief(const std::string &plant) const {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    std::vector<std::uint8_t> occ;
    int rows = 0, cols = 0;
    if (!v || !v->belief(plant, occ, rows, cols) ||
        occ.size() != static_cast<std::size_t>(rows) * static_cast<std::size_t>(cols))
      Py_RETURN_NONE;
    npy_intp dims[2] = {rows, cols};
    PyObject *a = PyArray_ZEROS(2, dims, NPY_UINT8, 0);
    if (a && !occ.empty())
      std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(a)), occ.data(), occ.size());
    return a;
  }
  // OW7k (b): arms on the world (WorldVehicles::begin_arms): `ids` a list per arm of its nav@1
  // entities (agent i the i-th), a collision group of its own each; `arms` each a name or a dict
  // {name, uri, sha256, meta} as pycvc.nav_arms_create takes them; the rest the run's options.
  // The world records every arm's navigator each tick it steps; arms_log() is the run's log for
  // pycvc.nav_run_log_*. False, saying why (why()).
  bool begin_arms(PyObject *ids, PyObject *arms, unsigned long long seed = 0,
                  const std::string &scene = "", const std::string &plant = "",
                  const std::string &world = "{}",
                  const std::string &settings = "{}", const std::string &meta = "{}",
                  const std::string &log_path = "", double clear_safety_m = 2.0) {
    const char *who = "pycvc.WorldEntities.begin_arms";
    if (!ids || !PyList_Check(ids))
      throw std::invalid_argument(std::string(who) + ": ids is a list (one list of ids per arm)");
    std::vector<std::vector<std::uint64_t>> sets;
    for (Py_ssize_t a = 0; a < PyList_Size(ids); ++a) {
      PyObject *seq = PySequence_Fast(PyList_GetItem(ids, a), "an arm's ids");
      if (!seq)
        throw std::invalid_argument(std::string(who) + ": an arm's ids are a list");
      std::vector<std::uint64_t> one;
      for (Py_ssize_t i = 0; i < PySequence_Fast_GET_SIZE(seq); ++i)
        one.push_back(PyLong_AsUnsignedLongLong(PySequence_Fast_GET_ITEM(seq, i)));
      Py_DECREF(seq);
      if (PyErr_Occurred()) {
        PyErr_Clear();
        throw std::invalid_argument(std::string(who) + ": an id is a whole number");
      }
      sets.push_back(std::move(one));
    }
    std::vector<cvc::nav::arm> as = pycvc_nav_lab::arms_of(arms, who);
    cvc::nav::arms_options o = pycvc_nav_lab::arms_options_of(
        seed, scene, plant, world, settings, meta, log_path, clear_safety_m);
    const auto held = hold();
    why_.clear();
    cvc::ariadne::WorldVehicles *v = vehicles();
    if (!v) {
      why_ = "no world with vehicles";
      return false;
    }
    return v->begin_arms(sets, std::move(as), std::move(o), &why_);
  }
  bool arms_on() const {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    return v && v->arms_on();
  }
  // The last arms run's log (a pycvc.nav_run_log_* handle), live while it is on: read it between
  // the world's steps (on the frame's thread, or after Host.wait_world). None before the first.
  PyObject *arms_log() const {
    std::shared_ptr<const cvc::nav::run_log> log;
    {
      const auto held = hold();
      cvc::ariadne::WorldVehicles *v = vehicles();
      if (v)
        log = v->arms_log();
    }
    if (!log)
      Py_RETURN_NONE;
    return pycvc_nav_lab::log_capsule(std::move(log));
  }
  // Every arm's agent i to goals[i] ((N, 2) world metres) from the next tick: a new leg. False
  // when no run is on or the goals are not one per agent.
  bool arms_retarget(PyObject *goals) {
    PyObject *seq = PySequence_Fast(goals, "pycvc.WorldEntities.arms_retarget: goals (N, 2)");
    if (!seq)
      throw std::invalid_argument("pycvc.WorldEntities.arms_retarget: goals are (N, 2)");
    std::vector<std::array<double, 2>> g;
    for (Py_ssize_t i = 0; i < PySequence_Fast_GET_SIZE(seq); ++i) {
      PyObject *p = PySequence_Fast(PySequence_Fast_GET_ITEM(seq, i), "a goal (x, y)");
      if (!p || PySequence_Fast_GET_SIZE(p) != 2) {
        Py_XDECREF(p);
        Py_DECREF(seq);
        PyErr_Clear();
        throw std::invalid_argument("pycvc.WorldEntities.arms_retarget: a goal is (x, y)");
      }
      g.push_back({PyFloat_AsDouble(PySequence_Fast_GET_ITEM(p, 0)),
                   PyFloat_AsDouble(PySequence_Fast_GET_ITEM(p, 1))});
      Py_DECREF(p);
    }
    Py_DECREF(seq);
    if (PyErr_Occurred()) {
      PyErr_Clear();
      throw std::invalid_argument("pycvc.WorldEntities.arms_retarget: goals hold numbers");
    }
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    return v && v->arms_retarget(g);
  }
  void end_arms() {
    const auto held = hold();
    if (cvc::ariadne::WorldVehicles *v = vehicles())
      v->end_arms();
  }
  // OW7i: the navigators' drive on their last tick, for each entity a navigator drives, while
  // they keep it (set_drive_telemetry): a dict of (N,) arrays named as
  // pycvc.nav_sim_world_drive_telemetry names them (alpha, beta, gamma, lam_soft, lam_hard, mu,
  // ..., clearance, potential, u_goal ... u_terrain, force_x, force_y, potential_end,
  // projection_work, context_work; binding uint8), with "id" (N,) uint64 the entities' ids, in
  // list() order. None while they don't keep it, or without a world with vehicles.
  PyObject *drive_telemetry() const {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    if (!v || !v->drive_telemetry())
      Py_RETURN_NONE;
    std::vector<unsigned long long> ids;
    std::vector<cvc::nav::drive_telemetry> tel;
    for (const cvc::ariadne::entity_info &e : v->entities()) {
      cvc::nav::drive_telemetry t;
      if (v->drive_telemetry(e.id, t)) {
        ids.push_back(e.id);
        tel.push_back(t);
      }
    }
    PyObject *d = pycvc_telemetry::to_dict(tel.data(), static_cast<int>(tel.size()));
    npy_intp n = static_cast<npy_intp>(ids.size());
    PyObject *ia = PyArray_SimpleNew(1, &n, NPY_UINT64);
    if (ia && n > 0)
      std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(ia)), ids.data(),
                  ids.size() * sizeof(unsigned long long));
    put(d, "id", ia);
    return d;
  }
  // OW7j (c): a leg of nav_stats for entity `id`, armed on its navigator as
  // pycvc.nav_sim_world_begin_nav_stats arms a world's (the same arguments): from where the
  // navigator's vehicles stand to their goals now. Every entity on that navigator starts a leg
  // with it; a collision group's entities have a navigator of their own. False when refused (why()
  // says why: no such entity, or one on no navigator: a `pose` entity, or one not placed). The leg
  // ends when the navigator is made again (a new grid or tick, a restart).
  bool begin_nav_stats(unsigned long long id, double speed_eps_mps = 0.10,
                       double turn_event_rad = 0.20, double clear_safety_m = 2.0,
                       double contact_r = 0.0, double time_budget_s = 0.0,
                       double eta_multiple = 0.0, double speed_ref_mps = 0.0,
                       double fuel_budget = 0.0, const std::string &scene_id = "",
                       unsigned seed = 0, const std::string &checkpoint = "") {
    const auto held = hold();
    why_.clear();
    cvc::ariadne::WorldVehicles *v = vehicles();
    if (!v) {
      why_ = "no world with vehicles";
      return false;
    }
    cvc::nav::nav_stats_params p;
    p.speed_eps_mps = speed_eps_mps;
    p.turn_event_rad = turn_event_rad;
    p.clear_safety_m = clear_safety_m;
    p.min_gap_m = contact_r;
    cvc::nav::budget_policy b;
    b.time_budget_s = time_budget_s;
    b.eta_multiple = eta_multiple;
    b.speed_ref_mps = speed_ref_mps;
    b.fuel_budget = fuel_budget;
    return v->begin_nav_stats(id, p, b, scene_id, seed, checkpoint, &why_);
  }
  // OW7j (c): entity `id`'s leg so far as a JSON string, as pycvc.nav_sim_world_nav_stats gives a
  // world's (json.loads it): the episode's totals are its navigator's, and "per_vehicle" holds the
  // entity's own record alone. None while its navigator is not armed, or for an id that is not an
  // entity.
  PyObject *nav_stats(unsigned long long id) const {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    cvc::nav::episode_nav_stats ep;
    if (!v || !v->nav_stats(id, ep))
      Py_RETURN_NONE;
    const std::string j = ep.to_json();
    return PyUnicode_FromStringAndSize(j.data(), static_cast<Py_ssize_t>(j.size()));
  }
  // OW7i: ranges along `count` rays from each placed entity's chassis's centre, as
  // pycvc.WorldGym's observation casts them: the distance (m) to the first blocked sample of the
  // world's grid, up to `range` m. A full turn (`fov` >= 2 pi) puts them at -pi + 2 pi k / count
  // off the heading; a narrower one spreads them from -fov / 2 to fov / 2. For the entities `ids`
  // names (None: every placed one). A dict: id (N,) uint64, angles (count,), ranges (N, count)
  // float32, range; N is 0 without a grid.
  PyObject *rays(int count = 16, double range = 60.0, double fov = 6.283185307179586,
                 PyObject *ids = nullptr) const {
    if (count < 0 || !(range > 0.0) || !(fov > 0.0))
      throw std::invalid_argument("pycvc.WorldEntities.rays: count must be >= 0, range and fov "
                                  "> 0");
    std::vector<std::uint64_t> want;
    if (ids && ids != Py_None) {
      PyArrayObject *ia = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(ids, NPY_UINT64, 1, 1, NPY_ARRAY_IN_ARRAY | NPY_ARRAY_FORCECAST));
      if (!ia) {
        PyErr_Clear();
        throw std::invalid_argument("pycvc.WorldEntities.rays: ids must be whole numbers");
      }
      const auto *p = static_cast<const unsigned long long *>(PyArray_DATA(ia));
      want.assign(p, p + PyArray_DIM(ia, 0));
      Py_DECREF(ia);
      if (want.empty()) // none asked for: none, not every one
        want.push_back(0);
    }
    cvc::ariadne::WorldVehicles::entity_rays r;
    {
      const auto held = hold();
      if (cvc::ariadne::WorldVehicles *v = vehicles())
        r = v->rays(count, range, fov, want);
    }
    PyObject *d = PyDict_New();
    npy_intp n = static_cast<npy_intp>(r.id.size());
    PyObject *ia = PyArray_SimpleNew(1, &n, NPY_UINT64);
    if (ia && n > 0)
      std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(ia)), r.id.data(),
                  r.id.size() * sizeof(std::uint64_t));
    put(d, "id", ia);
    npy_intp k = static_cast<npy_intp>(count);
    PyObject *aa = PyArray_ZEROS(1, &k, NPY_DOUBLE, 0);
    if (aa && !r.angles.empty())
      std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(aa)), r.angles.data(),
                  r.angles.size() * sizeof(double));
    put(d, "angles", aa);
    npy_intp dims[2] = {n, k};
    PyObject *ra = PyArray_ZEROS(2, dims, NPY_FLOAT, 0);
    if (ra && !r.ranges.empty())
      std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(ra)), r.ranges.data(),
                  r.ranges.size() * sizeof(float));
    put(d, "ranges", ra);
    put(d, "range", PyFloat_FromDouble(range));
    return d;
  }
  // The navigator's grid of the world on, as pycvc.WorldGym.grid gives it: occupancy (rows, cols)
  // uint8 (1 blocked, row 0 at min_y), height (rows, cols) float32, bounds (min_x, min_y, max_x,
  // max_y). None without a world with vehicles, or before it has a grid.
  PyObject *grid() const {
    const auto held = hold();
    cvc::ariadne::WorldVehicles *v = vehicles();
    std::shared_ptr<const cvc::nav::world_grid> g = v ? v->grid() : nullptr;
    if (!g)
      Py_RETURN_NONE;
    PyObject *d = PyDict_New();
    npy_intp dims[2] = {g->rows, g->cols};
    PyObject *occ = PyArray_ZEROS(2, dims, NPY_UINT8, 0);
    if (occ && g->occupancy.size() == static_cast<std::size_t>(g->rows) * g->cols)
      std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(occ)), g->occupancy.data(),
                  g->occupancy.size());
    put(d, "occupancy", occ);
    PyObject *h = PyArray_ZEROS(2, dims, NPY_FLOAT, 0);
    if (h && g->height.size() == g->occupancy.size() && !g->height.empty())
      std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(h)), g->height.data(),
                  g->height.size() * sizeof(float));
    put(d, "height", h);
    put(d, "bounds", Py_BuildValue("(dddd)", g->min_x, g->min_y, g->max_x, g->max_y));
    return d;
  }

private:
  // The world held while a call reaches it (OW7h): its holon's thread steps it otherwise, or the
  // host that steps it itself (arisrv's relay thread, AppRuntime::set_world_hold). The GIL goes
  // while it waits, so a frame that holds the world and calls into Python goes on.
  cvc::ariadne::world_worker::frame_lock hold() const {
    if (!rt_->world_held())
      return {};
    pycvc::gil_release nogil;
    return rt_->lock_world();
  }
  cvc::ariadne::WorldVehicles *vehicles() const {
    cvc::ariadne::SceneWorld *w = rt_->running_world();
    return w ? w->vehicles() : nullptr;
  }
  static void put(PyObject *d, const char *k, PyObject *v) {
    PyDict_SetItemString(d, k, v);
    Py_XDECREF(v);
  }
  static PyObject *intent_dict(const cvc::ariadne::entity_intent &in) {
    PyObject *d = PyDict_New();
    put(d, "mode", PyUnicode_FromString(cvc::ariadne::intent_mode_name(in.command)));
    put(d, "steer", PyFloat_FromDouble(in.steer));
    put(d, "accel", PyFloat_FromDouble(in.accel));
    put(d, "weight", PyFloat_FromDouble(in.weight));
    put(d, "force", Py_BuildValue("(dd)", in.force_x, in.force_y));
    put(d, "force_steers", PyBool_FromLong(in.force_steers ? 1 : 0));
    return d;
  }
  static PyObject *pose_dict(const cvc::ariadne::entity_pose &p) {
    PyObject *d = PyDict_New();
    const auto opt = [](double v) {
      if (std::isnan(v))
        Py_RETURN_NONE;
      return PyFloat_FromDouble(v);
    };
    put(d, "x", PyFloat_FromDouble(p.x));
    put(d, "y", PyFloat_FromDouble(p.y));
    put(d, "z", opt(p.z));
    put(d, "heading", PyFloat_FromDouble(p.heading));
    put(d, "pitch", PyFloat_FromDouble(p.pitch));
    put(d, "roll", PyFloat_FromDouble(p.roll));
    put(d, "speed", PyFloat_FromDouble(p.speed));
    put(d, "steer", PyFloat_FromDouble(p.steer));
    put(d, "t", opt(p.time));
    put(d, "rear_axle", PyBool_FromLong(p.rear_axle ? 1 : 0));
    return d;
  }
  // A Python number into `out`: false for None (not given); throws for anything else.
  static bool number(PyObject *o, const char *name, double &out,
                     const char *who = "set_intent") {
    if (!o || o == Py_None)
      return false;
    const double x = PyFloat_AsDouble(o);
    if (PyErr_Occurred() || !std::isfinite(x)) {
      PyErr_Clear();
      throw std::invalid_argument(std::string("pycvc.WorldEntities.") + who + ": " + name +
                                  " must be a finite number or None");
    }
    out = x;
    return true;
  }
  std::shared_ptr<cvc::app> app_;
  cvc::ariadne::AppRuntime *rt_ = nullptr;
  std::string why_;
  cvc::input_trace_recorder *rec_ = nullptr; // record(): the verbs' recorder, or none
};

// A GL-free Ariadne host: an AppRuntime over `app`'s state at `prefix`, with no backend and no
// scene. Its methods mirror pycvc_gl.AriRuntime's, so pycvc.ari.Host drives either.
class AriApp {
public:
  AriApp(std::shared_ptr<cvc::app> app, const std::string &prefix)
      : app_(std::move(app)), prefix_(prefix) {
    if (!app_)
      throw std::invalid_argument("pycvc.AriApp: app is None");
    if (prefix_.empty())
      throw std::invalid_argument("pycvc.AriApp: the prefix is empty");
    // Build the app's lazily made singletons on this thread before a pool thread needs them.
    app_->exec_scheduler();
    app_->exec_async_host();
    owned_ = std::make_unique<cvc::ariadne::AppRuntime>(*app_, prefix_);
    rt_ = owned_.get();
    // OW7h: its world in a local holon, as a drawn host's is (on this thread until
    // set_world_thread).
    rt_->set_world_holon(cvc::ariadne::AppRuntime::world_holon::frame);
  }
  // Over a runtime someone else owns (ari_app_attach): `rt` outlives this AriApp.
  AriApp(std::shared_ptr<cvc::app> app, cvc::ariadne::AppRuntime *rt)
      : app_(std::move(app)), prefix_(rt ? rt->prefix() : std::string()), rt_(rt) {
    if (!app_ || !rt_)
      throw std::invalid_argument("pycvc.ari_app_attach: no app or no runtime");
  }
  ~AriApp() { owned_.reset(); }

  void add_component_path(const std::string &dir) { rt_->add_component_path(dir); }
  void on(const std::string &event, PyObject *handler) {
    rt_->on(event, ariadne_void_callback(handler, "AriApp.on"));
  }
  void register_host_function(const host_function &f) {
    if (f.is_async())
      rt_->register_async_function(f.name, f.marshal, f.done_channel);
    else
      rt_->register_function(f.name, f.call);
  }
  void register_quit() { rt_->register_quit(); }
  void set_document_args(const std::vector<std::string> &argv, const std::string &invocation,
                         bool validate) {
    rt_->set_document_args(argv, invocation, validate);
  }
  std::vector<std::string> load(const std::string &path) { return rt_->load(path); }
  void frame(double dt_seconds) {
    (void)dt_seconds; // no camera, no scene clock: the drain is the frame
    if (inFrame_)
      throw std::logic_error("AriApp::frame: called from inside a frame (a host handler or "
                             "function)");
    inFrame_ = true;
    try {
      rt_->drain();
    } catch (...) {
      inFrame_ = false;
      throw;
    }
    inFrame_ = false;
  }
  void render() {} // nothing is drawn headless
  void step(double dt_seconds) { frame(dt_seconds); }
  bool should_close() const { return rt_->should_close(); }
  void request_close() { rt_->request_close(); }
  int exit_code() const { return rt_->exit_code(); }
  bool idle() const { return rt_->idle(); }
  void run_program(const std::string &script, PyObject *done) {
    rt_->run_program(script, ariadne_done_callback(done, "AriApp.run_program"));
  }
  bool post_signal(const std::string &signal, const std::string &source) {
    return rt_->post_signal(signal, source);
  }
  std::vector<std::string> take_warnings() { return rt_->take_warnings(); }
  bool reload_if_changed() { return rt_->reload_if_changed(); }
  // sim.step / sim.restart, as the document's Step and Restart buttons raise them
  // (AppRuntime::step_world / restart_world).
  void step_world(unsigned long long n = 1) { rt_->step_world(n); }
  bool restart_world() { return rt_->restart_world(); }
  // The navigator's grid of the world scene node `node` makes (a generated world, a dataset, a
  // terrain, a flat ground): SceneWorld::grid on the scene's world wherever it runs, this runtime
  // or its renderer's adapter (AppRuntime::running_world), so an AriApp attached to a drawn host
  // reads it too. None when the document runs no world, or the node has no world yet.
  world_grid *grid(const std::string &node, double cell, double half = 0.0) {
    cvc::ariadne::SceneWorld *w = rt_->running_world();
    if (!w)
      return nullptr;
    std::shared_ptr<const cvc::nav::world_grid> g = w->grid(node, cell, half);
    return g ? new world_grid(*g) : nullptr;
  }
  // The world scene node `node` makes at run time (a generated world's colliders, a dataset's
  // world): SceneWorld::world_geometry on the scene's world wherever it runs, a copy sharing its
  // arrays (as pycvc.data_world's). What a host's own physics collides with when it is not in that
  // world. None when the document runs no world, or the node has none (yet).
  cvc::world::world_geometry *world_geometry(const std::string &node) {
    cvc::ariadne::SceneWorld *w = rt_->running_world();
    if (!w)
      return nullptr;
    std::shared_ptr<const cvc::world::world_geometry> g = w->world_geometry(node);
    return g ? new cvc::world::world_geometry(*g) : nullptr;
  }
  // OW7h (ARIADNE_WORLDS.md §18.11): the world in its local holon on a thread of its own, stepped
  // between frames, or (False, the default) on this one in each frame where it was followed.
  // From the next frame; a build without threads keeps it on this one.
  void set_world_thread(bool on) {
    rt_->set_world_holon(on ? cvc::ariadne::AppRuntime::world_holon::thread
                            : cvc::ariadne::AppRuntime::world_holon::frame);
  }
  // Where the world steps: "thread", "frame" (in its holon, on the frame's thread), or "" (in no
  // holon: no world, none stepped yet, or one no holon takes, followed as before).
  std::string world_holon() const {
    cvc::ariadne::world_worker *w = rt_->running_worker();
    return !w ? std::string() : w->threaded() ? "thread" : "frame";
  }
  // The holon's tick (the world's quanta since its start), or -1 with none.
  long long world_tick() {
    if (!rt_->running_worker())
      return -1;
    cvc::ariadne::world_worker::frame_lock held;
    {
      pycvc::gil_release nogil;
      held = rt_->lock_world();
    }
    cvc::ariadne::world_worker *w = rt_->running_worker();
    return w ? static_cast<long long>(w->local_holon().tick()) : -1;
  }
  // Block until the world has run to the host's tick (a holon's thread steps it after each
  // frame), or `timeout` seconds pass; True when it got there, and at once on the frame's thread.
  bool wait_world(double timeout = 10.0) {
    cvc::ariadne::world_worker *w = rt_->running_worker();
    return !w || !w->threaded() || w->wait_caught_up(timeout);
  }
  std::string prefix() const { return prefix_; }
  // The running world's entities (pycvc.WorldEntities), over this runtime.
  WorldEntities *entities() { return new WorldEntities(app_, rt_); }
  // OW7j: a world trace's header for the world now (world_trace_header: after the first frame,
  // before the first step), for pycvc.input_trace_recorder.start; ValueError, saying why, for a
  // world it can't describe.
  cvc::input_trace_header world_trace_header(const std::string &world_id = "",
                                             unsigned long long seed = 0,
                                             const std::string &meta = "{}") {
    const auto held = rt_->lock_world();
    cvc::ariadne::world_trace_options o;
    o.world_id = world_id;
    o.seed = seed;
    o.meta = meta;
    return cvc::ariadne::world_trace_header(*rt_, o);
  }
  // The world's state hash ("sha256:<hex>", world_state_hash), for a recorder's check() and
  // finish(). RuntimeError without a world.
  std::string world_state_hash() {
    const auto held = rt_->lock_world();
    cvc::ariadne::SceneWorld *w = rt_->scene_world();
    if (!w)
      throw std::runtime_error("AriApp.world_state_hash: no world here");
    return cvc::ariadne::world_state_hash(*w);
  }
  // Apply a world trace's event (pycvc.input_trace_player.apply_due's) to the world's entities:
  // a host that plays a trace itself. False for an event that isn't the world's.
  bool apply_trace_event(const cvc::input_trace_record &e) {
    const auto held = rt_->lock_world();
    cvc::ariadne::SceneWorld *w = rt_->scene_world();
    if (!w || !w->vehicles())
      throw std::runtime_error("AriApp.apply_trace_event: no world with vehicles here");
    return cvc::ariadne::apply_world_trace_event(*w->vehicles(), e);
  }
  bool has_function(const std::string &name) { return rt_->runtime().has_function(name); }
  void wait_idle() {
    if (inFrame_)
      throw std::logic_error("AriApp::wait_idle: called from inside a frame");
    rt_->wait_idle(); // the app's host and the document's own group's (S1.9)
  }
  static bool have_yaml() { return cvc::ariadne::AppRuntime::have_yaml(); }

private:
  std::shared_ptr<cvc::app> app_;
  std::string prefix_;
  std::unique_ptr<cvc::ariadne::AppRuntime> owned_; // null when attached
  cvc::ariadne::AppRuntime *rt_ = nullptr;
  bool inFrame_ = false;
};

// The entities of the world the AppRuntime in a "cvc.ariadne.AppRuntime" capsule runs (a GL
// host's, pycvc_gl.AriRuntime.app_runtime_capsule(); a scripting host's, _arihost.runtime()).
WorldEntities *world_entities(std::shared_ptr<cvc::app> app, PyObject *runtime) {
  if (!runtime || !PyCapsule_CheckExact(runtime))
    throw std::invalid_argument("pycvc.world_entities: runtime is not a PyCapsule");
  void *p = PyCapsule_GetPointer(runtime, "cvc.ariadne.AppRuntime");
  if (!p) {
    PyErr_Clear();
    throw std::invalid_argument(
        "pycvc.world_entities: the capsule is not a \"cvc.ariadne.AppRuntime\"");
  }
  return new WorldEntities(std::move(app), static_cast<cvc::ariadne::AppRuntime *>(p));
}

// OW7j: replay a world trace headlessly on `app` (a fresh one), as replay_world_trace does: the
// document loaded again, the events played at their ticks, the hashes compared. `policy_files`
// ({entity id: .cvcnav path}) replaces an entity's policy. Returns a dict: matched, has_end, ticks,
// hash, expected, compared, agreed, diverged, first_divergence, notes, report and, with
// keep_poses, pose_ticks and poses (a list, per quantum, of (n, 5) float64 arrays: id, x, y, yaw,
// speed).
// {entity id: .cvcnav path} into `out`; `who` names the call in the error.
void policy_files_of(PyObject *policy_files, const char *who,
                     std::map<std::uint64_t, std::string> &out) {
  if (policy_files && policy_files != Py_None) {
    if (!PyDict_Check(policy_files))
      throw std::invalid_argument(std::string(who) + ": policy_files must be {id: path}");
    PyObject *k = nullptr, *v = nullptr;
    Py_ssize_t pos = 0;
    while (PyDict_Next(policy_files, &pos, &k, &v)) {
      const unsigned long long id = PyLong_AsUnsignedLongLong(k);
      const char *s = PyUnicode_AsUTF8(v);
      if (PyErr_Occurred() || !s) {
        PyErr_Clear();
        throw std::invalid_argument(std::string(who) + ": policy_files must be {id: path}");
      }
      out[id] = s;
    }
  }
}

// A world replay's result as a dict (world_trace_replay's, WorldReplay.result's).
PyObject *replay_result_dict(const cvc::ariadne::world_replay_result &r, bool keep_poses) {
  PyObject *d = PyDict_New();
  auto put = [&](const char *k, PyObject *v) {
    PyDict_SetItemString(d, k, v);
    Py_DECREF(v);
  };
  put("matched", PyBool_FromLong(r.matched));
  put("has_end", PyBool_FromLong(r.has_end));
  put("ticks", PyLong_FromUnsignedLongLong(r.ticks));
  put("hash", PyUnicode_FromString(r.hash.c_str()));
  put("expected", PyUnicode_FromString(r.expected.c_str()));
  put("compared", PyLong_FromSize_t(r.compared));
  put("agreed", PyLong_FromSize_t(r.agreed));
  put("diverged", PyBool_FromLong(r.diverged));
  put("first_divergence", PyLong_FromUnsignedLongLong(r.first_divergence));
  PyObject *notes = PyList_New(static_cast<Py_ssize_t>(r.notes.size()));
  for (std::size_t k = 0; k < r.notes.size(); ++k)
    PyList_SET_ITEM(notes, static_cast<Py_ssize_t>(k), PyUnicode_FromString(r.notes[k].c_str()));
  put("notes", notes);
  put("report", PyUnicode_FromString(cvc::ariadne::describe(r).c_str()));
  if (keep_poses) {
    PyObject *ticks = PyList_New(static_cast<Py_ssize_t>(r.pose_ticks.size()));
    PyObject *poses = PyList_New(static_cast<Py_ssize_t>(r.poses.size()));
    for (std::size_t k = 0; k < r.pose_ticks.size(); ++k)
      PyList_SET_ITEM(ticks, static_cast<Py_ssize_t>(k),
                      PyLong_FromUnsignedLongLong(r.pose_ticks[k]));
    for (std::size_t k = 0; k < r.poses.size(); ++k) {
      npy_intp dims[2] = {static_cast<npy_intp>(r.poses[k].size() / 5), 5};
      PyObject *a = PyArray_SimpleNew(2, dims, NPY_DOUBLE);
      if (!a) {
        Py_DECREF(ticks);
        Py_DECREF(poses);
        Py_DECREF(d);
        throw std::runtime_error("pycvc: world replay: alloc failed");
      }
      if (!r.poses[k].empty())
        std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(a)), r.poses[k].data(),
                    r.poses[k].size() * sizeof(double));
      PyList_SET_ITEM(poses, static_cast<Py_ssize_t>(k), a);
    }
    put("pose_ticks", ticks);
    put("poses", poses);
  }
  return d;
}

PyObject *world_trace_replay(std::shared_ptr<cvc::app> app, const cvc::input_trace &trace,
                             const std::string &document = "", bool check_document = true,
                             PyObject *policy_files = nullptr, bool keep_poses = false) {
  if (!app)
    throw std::invalid_argument("world_trace_replay: app is None");
  cvc::ariadne::world_replay_options o;
  o.document = document;
  o.check_document = check_document;
  o.keep_poses = keep_poses;
  policy_files_of(policy_files, "world_trace_replay", o.policy_files);
  cvc::ariadne::world_replay_result r;
  std::string err;
  Py_BEGIN_ALLOW_THREADS
  try {
    r = cvc::ariadne::replay_world_trace(*app, trace, o);
  } catch (const std::exception &e) {
    err = e.what();
    if (err.empty())
      err = "world_trace_replay failed";
  }
  Py_END_ALLOW_THREADS
  if (!err.empty())
    throw std::runtime_error(err);
  return replay_result_dict(r, keep_poses);
}

// OW7j (b): a world trace's replay that seeks (cvc::ariadne::world_replay), on `app` (a fresh
// one). It keeps a keyframe every `keyframe_every` clock ticks as it plays (0: only those
// keyframe() keeps); seek(tick) moves the world there, back by a keyframe. The long calls release
// the GIL.
class WorldReplay {
public:
  WorldReplay(std::shared_ptr<cvc::app> app, const cvc::input_trace &trace,
              const std::string &document = "", bool check_document = true,
              PyObject *policy_files = nullptr, unsigned long long keyframe_every = 0)
      : app_(std::move(app)) {
    if (!app_)
      throw std::invalid_argument("WorldReplay: app is None");
    cvc::ariadne::world_replay_options o;
    o.document = document;
    o.check_document = check_document;
    policy_files_of(policy_files, "WorldReplay", o.policy_files);
    std::string err;
    Py_BEGIN_ALLOW_THREADS
    try {
      r_ = std::make_unique<cvc::ariadne::world_replay>(*app_, trace, o, keyframe_every);
    } catch (const std::exception &e) {
      err = e.what();
      if (err.empty())
        err = "WorldReplay failed";
    }
    Py_END_ALLOW_THREADS
    if (!err.empty())
      throw std::runtime_error(err);
  }
  ~WorldReplay() {
    Py_BEGIN_ALLOW_THREADS
    r_.reset();
    Py_END_ALLOW_THREADS
  }
  WorldReplay(const WorldReplay &) = delete;
  WorldReplay &operator=(const WorldReplay &) = delete;

  void seek(unsigned long long tick) {
    nogil([&] { r_->seek(tick); });
  }
  void run() {
    nogil([&] { r_->run(); });
  }
  void keyframe() {
    nogil([&] { r_->keyframe(); });
  }
  unsigned long long tick() const { return r_->tick(); }
  unsigned long long start_tick() const { return r_->start_tick(); }
  unsigned long long last_tick() const { return r_->last_tick(); }
  std::size_t keyframes() const { return r_->keyframes(); }
  unsigned long long quanta_played() const { return r_->quanta_played(); }
  std::size_t restored_in_place() const { return r_->restored_in_place(); }
  std::size_t loads() const { return r_->loads(); }
  std::string state_hash() { return cvc::ariadne::world_state_hash(r_->world()); }
  PyObject *result() const { return replay_result_dict(r_->result(), false); }

private:
  template <class F> void nogil(F &&f) {
    std::string err;
    Py_BEGIN_ALLOW_THREADS
    try {
      f();
    } catch (const std::exception &e) {
      err = e.what();
      if (err.empty())
        err = "WorldReplay failed";
    }
    Py_END_ALLOW_THREADS
    if (!err.empty())
      throw std::runtime_error(err);
  }
  std::shared_ptr<cvc::app> app_;
  std::unique_ptr<cvc::ariadne::world_replay> r_;
};

// A relay's server document, run here as arisrv runs it (ServerDocument): read() its server:
// block, load() it, then step() it once per room step. Its world runs in a holon on the thread
// that steps it (AppRuntime::world_holon::frame), so a WorldEntities over runtime_capsule() holds
// it between steps from any thread, as arisrvx's Python holds the relay's. step_world(n) runs it
// exactly n quanta, its clock paused, then one step at the clock's tick: a test's deterministic
// room step.
class ServerDocumentRuntime {
public:
  ServerDocumentRuntime(std::shared_ptr<cvc::app> app, const std::string &room)
      : app_(std::move(app)) {
    if (!app_)
      throw std::invalid_argument("pycvc.ServerDocumentRuntime: no app");
    doc_ = std::make_unique<cvc::ariadne::ServerDocument>(*app_, room);
    doc_->runtime().set_world_holon(cvc::ariadne::AppRuntime::world_holon::frame);
  }
  // "" or what is wrong with `path` (it does not parse, or its server: block is bad).
  std::string read(const std::string &path) { return doc_->read(path); }
  std::vector<std::string> load(const std::string &path) { return doc_->load(path); }
  void step(unsigned long long tick, double seconds) { doc_->step(tick, seconds); }
  void step_world(unsigned long long n = 1) {
    doc_->runtime().pause_world(true);
    doc_->runtime().step_world(n);
    const cvc::world_clock &c = app_->world_clock();
    doc_->step(c.tick(), c.t()); // its drain takes the n steps
  }
  unsigned long long tick() const { return app_->world_clock().tick(); }
  std::string prefix() const { return doc_->prefix(); }
  std::vector<std::string> publish() const { return doc_->block().publish; }
  bool should_close() const { return doc_->should_close(); }
  int exit_code() const { return doc_->exit_code(); }
  // The document's AppRuntime, as _arihost.runtime() lends arisrvx's: for pycvc.world_entities.
  // It lives as long as this object.
  PyObject *runtime_capsule() {
    return PyCapsule_New(&doc_->runtime(), "cvc.ariadne.AppRuntime", nullptr);
  }

private:
  std::shared_ptr<cvc::app> app_;
  std::unique_ptr<cvc::ariadne::ServerDocument> doc_;
};

// An AriApp over the AppRuntime in a "cvc.ariadne.AppRuntime" capsule (a scripting host's,
// _arihost.runtime()), not owning it.
AriApp *ari_app_attach(std::shared_ptr<cvc::app> app, PyObject *runtime) {
  if (!runtime || !PyCapsule_CheckExact(runtime))
    throw std::invalid_argument("pycvc.ari_app_attach: runtime is not a PyCapsule");
  void *p = PyCapsule_GetPointer(runtime, "cvc.ariadne.AppRuntime");
  if (!p) {
    PyErr_Clear();
    throw std::invalid_argument(
        "pycvc.ari_app_attach: the capsule is not a \"cvc.ariadne.AppRuntime\"");
  }
  return new AriApp(std::move(app), static_cast<cvc::ariadne::AppRuntime *>(p));
}

} // namespace pycvc
%}

// The long calls release the GIL (a Python function the document calls retakes it), and so does
// the destructor: ~AppRuntime ends the document's processes. pycvc::gil_release is pycvc_lod.i's.
// File scope, so the names are qualified.
%define PYCVC_ARIADNE_NOGIL(NAME)
%exception NAME {
  try {
    pycvc::gil_release pycvc_nogil;
    $action
  }
  PYCVC_STATE_EXEC_CATCH
}
%enddef
PYCVC_ARIADNE_NOGIL(pycvc::AriApp::frame)
PYCVC_ARIADNE_NOGIL(pycvc::AriApp::step)
PYCVC_ARIADNE_NOGIL(pycvc::AriApp::load)
PYCVC_ARIADNE_NOGIL(pycvc::AriApp::wait_idle)
PYCVC_ARIADNE_NOGIL(pycvc::AriApp::wait_world)
PYCVC_ARIADNE_NOGIL(pycvc::AriApp::~AriApp)
PYCVC_ARIADNE_NOGIL(pycvc::ServerDocumentRuntime::load)
PYCVC_ARIADNE_NOGIL(pycvc::ServerDocumentRuntime::step)
PYCVC_ARIADNE_NOGIL(pycvc::ServerDocumentRuntime::step_world)
PYCVC_ARIADNE_NOGIL(pycvc::ServerDocumentRuntime::~ServerDocumentRuntime)

%feature("kwargs") pycvc::make_host_function;
%rename(host_function) pycvc::make_host_function;
%rename(HostFunction) pycvc::host_function;
%nodefaultctor pycvc::host_function;
%feature("kwargs") pycvc::AriApp::AriApp;
%newobject pycvc::ari_app_attach;
%feature("kwargs") pycvc::AriApp::run_program;
%feature("kwargs") pycvc::AriApp::post_signal;
%feature("kwargs") pycvc::AriApp::set_document_args;
%feature("kwargs") pycvc::AriApp::world_trace_header;
%feature("kwargs") pycvc::world_trace_replay;
%feature("kwargs") pycvc::WorldReplay::WorldReplay;
// AriApp keeps its app alive in C++ (a shared_ptr), and its handlers / functions their callables.
// What SWIG sees: the data the C++ struct and class hold stay out of the proxy.
namespace pycvc {
struct host_function {
  %immutable;
  std::string name;
  std::string done_channel;
  %mutable;
  bool is_async() const;
};
host_function make_host_function(const std::string &name, PyObject *fn, bool is_async = false,
                                 bool with_call = false, const std::string &done_channel = "");

%newobject pycvc::AriApp::grid;
%feature("kwargs") pycvc::AriApp::grid;
%newobject pycvc::AriApp::world_geometry;
%newobject pycvc::AriApp::entities;
%newobject pycvc::world_entities;
%feature("kwargs") WorldEntities::spawn;
%feature("kwargs") WorldEntities::set_intent;
%feature("kwargs") WorldEntities::set_pose;
%feature("kwargs") WorldEntities::set_poses;
%feature("kwargs") WorldEntities::set_policy;
%feature("kwargs") WorldEntities::rays;
%feature("kwargs") WorldEntities::begin_nav_stats;
%feature("kwargs") WorldEntities::set_nav_keys;
%feature("kwargs") WorldEntities::begin_arms;
// The recorder WorldEntities.record() is given lives as long as the WorldEntities that records.
%pythonappend WorldEntities::record %{
  self._recorder = recorder
%}
%nodefaultctor WorldEntities;
class WorldEntities {
public:
  bool available() const;
  void record(cvc::input_trace_recorder *recorder);
  bool recording() const;
  PyObject *list() const;
  unsigned long long spawn(const std::string &archetype, const std::string &name = "",
                           const std::string &controller = "", int team = 0,
                           PyObject *at = nullptr, double mass = 0.0, double max_speed = 0.0,
                           const std::string &policy = "", const std::string &sha256 = "",
                           unsigned long collision_group = 0, const std::string &plant = "",
                           PyObject *color = nullptr);
  std::string why() const;
  bool despawn(unsigned long long id);
  bool set_intent(unsigned long long id, PyObject *steer = nullptr, PyObject *accel = nullptr,
                  const std::string &mode = "", double weight = 0.5, PyObject *force = nullptr,
                  bool force_steers = true);
  PyObject *intent(unsigned long long id) const;
  bool clear_intent(unsigned long long id);
  bool set_pose(unsigned long long id, double x, double y, PyObject *z = nullptr,
                double heading = 0.0, double pitch = 0.0, double roll = 0.0, double speed = 0.0,
                double steer = 0.0, PyObject *t = nullptr, bool rear_axle = false);
  unsigned long long set_poses(PyObject *ids, PyObject *poses, bool rear_axle = false);
  PyObject *pose(unsigned long long id) const;
  bool set_pose_jump(double metres);
  bool set_goal(unsigned long long id, double x, double y);
  bool set_wander(bool wander);
  bool set_policy(unsigned long long id, const std::string &policy,
                  const std::string &sha256 = "");
  PyObject *policy(unsigned long long id) const;
  bool set_drive_telemetry(bool on);
  bool set_nav_keys(bool on, const std::string &prefix = "");
  bool pull_nav_keys();
  bool set_nav_scale(double scale);
  double nav_scale() const;
  PyObject *belief(const std::string &plant) const;
  bool begin_arms(PyObject *ids, PyObject *arms, unsigned long long seed = 0,
                  const std::string &scene = "", const std::string &plant = "",
                  const std::string &world = "{}",
                  const std::string &settings = "{}", const std::string &meta = "{}",
                  const std::string &log_path = "", double clear_safety_m = 2.0);
  bool arms_on() const;
  PyObject *arms_log() const;
  bool arms_retarget(PyObject *goals);
  void end_arms();
  PyObject *drive_telemetry() const;
  bool begin_nav_stats(unsigned long long id, double speed_eps_mps = 0.10,
                       double turn_event_rad = 0.20, double clear_safety_m = 2.0,
                       double contact_r = 0.0, double time_budget_s = 0.0,
                       double eta_multiple = 0.0, double speed_ref_mps = 0.0,
                       double fuel_budget = 0.0, const std::string &scene_id = "",
                       unsigned seed = 0, const std::string &checkpoint = "");
  PyObject *nav_stats(unsigned long long id) const;
  PyObject *rays(int count = 16, double range = 60.0, double fov = 6.283185307179586,
                 PyObject *ids = nullptr) const;
  PyObject *grid() const;
};
WorldEntities *world_entities(std::shared_ptr<cvc::app> app, PyObject *runtime);
class AriApp {
public:
  AriApp(std::shared_ptr<cvc::app> app, const std::string &prefix = "ari");
  ~AriApp();
  void add_component_path(const std::string &dir);
  void on(const std::string &event, PyObject *handler);
  void register_host_function(const host_function &f);
  void register_quit();
  void set_document_args(const std::vector<std::string> &argv, const std::string &invocation = "",
                         bool validate = true);
  std::vector<std::string> load(const std::string &path);
  void frame(double dt_seconds);
  void render();
  void step(double dt_seconds);
  bool should_close() const;
  void request_close();
  int exit_code() const;
  bool idle() const;
  void run_program(const std::string &script, PyObject *done = nullptr);
  bool post_signal(const std::string &signal, const std::string &source = "host");
  std::vector<std::string> take_warnings();
  bool reload_if_changed();
  void step_world(unsigned long long n = 1);
  bool restart_world();
  void set_world_thread(bool on);
  std::string world_holon() const;
  long long world_tick();
  bool wait_world(double timeout = 10.0);
  world_grid *grid(const std::string &node, double cell, double half = 0.0);
  cvc::world::world_geometry *world_geometry(const std::string &node);
  std::string prefix() const;
  WorldEntities *entities();
  cvc::input_trace_header world_trace_header(const std::string &world_id = "",
                                             unsigned long long seed = 0,
                                             const std::string &meta = "{}");
  std::string world_state_hash();
  bool apply_trace_event(const cvc::input_trace_record &e);
  bool has_function(const std::string &name);
  void wait_idle();
  static bool have_yaml();
};
AriApp *ari_app_attach(std::shared_ptr<cvc::app> app, PyObject *runtime);
PyObject *world_trace_replay(std::shared_ptr<cvc::app> app, const cvc::input_trace &trace,
                             const std::string &document = "", bool check_document = true,
                             PyObject *policy_files = nullptr, bool keep_poses = false);
class WorldReplay {
public:
  WorldReplay(std::shared_ptr<cvc::app> app, const cvc::input_trace &trace,
              const std::string &document = "", bool check_document = true,
              PyObject *policy_files = nullptr, unsigned long long keyframe_every = 0);
  ~WorldReplay();
  void seek(unsigned long long tick);
  void run();
  void keyframe();
  unsigned long long tick() const;
  unsigned long long start_tick() const;
  unsigned long long last_tick() const;
  std::size_t keyframes() const;
  unsigned long long quanta_played() const;
  std::size_t restored_in_place() const;
  std::size_t loads() const;
  std::string state_hash();
  PyObject *result() const;
};
class ServerDocumentRuntime {
public:
  ServerDocumentRuntime(std::shared_ptr<cvc::app> app, const std::string &room);
  ~ServerDocumentRuntime();
  std::string read(const std::string &path);
  std::vector<std::string> load(const std::string &path);
  void step(unsigned long long tick, double seconds);
  void step_world(unsigned long long n = 1);
  unsigned long long tick() const;
  std::string prefix() const;
  std::vector<std::string> publish() const;
  bool should_close() const;
  int exit_code() const;
  PyObject *runtime_capsule();
};
} // namespace pycvc
