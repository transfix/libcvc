// NOTE: do NOT run `clang-format -i` on this .i file. clang-format reads
// the SWIG directives %{ / %} / %inline %{ as C operators and mangles them
// (%{ -> % {), which breaks the SWIG parse. The CI clang-format leg
// deliberately excludes *.i for this reason; keep it that way.
// pycvc_nav.i — Python surface for cvc::nav (belief-space grid navigation).
//
// The compute lives in libcvc (inc/cvc/nav/grid_nav.h); this file only
// marshals numpy <-> the raw-pointer kernels. All numpy C-API use is kept
// INSIDE this interface file so it compiles into the SWIG wrapper translation
// unit — the one that called import_array() (%init in pycvc.i) — exactly like
// image.from_numpy. Array results are returned through the existing
// pycvc::ArrayView out-typemap (one owned copy, viewed zero-copy by numpy);
// occupancy/cost/path inputs come in as numpy arrays (PyObject*), coerced to a
// contiguous dtype for the duration of the call and released before returning,
// so no input array is pinned by a result.

%{
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cvc/nav/belief_material.h>
#include <cvc/nav/belief_material_controller.h>
#include <initializer_list>
#include <cvc/nav/belief_occupancy.h>
#include <cvc/nav/coef_mlp.h>
#include <cvc/core/app.h>
#include <cvc/nav/coef_train.h>
#include <cvc/nav/coef_train_worlds.h>
#include <cvc/nav/drive.h>
#include <cvc/nav/grid_nav.h>
#include <cvc/nav/coef_energy_net.h>
#include <cvc/nav/detail/material_ext.h>
#include <cvc/nav/geom_rollout.h>
#include <cvc/nav/material.h>
#include <cvc/nav/material_train.h>
#include <cvc/nav/nav_stats.h>
#include <cvc/nav/policy_library.h>
#include <cvc/nav/route_follower.h>
#include <cvc/nav/sim_thread.h>
#include <cvc/nav/sim_world.h>
#include <cvc/nav/vehicle_plant.h>
#include <cvc/nav/vehicle_route.h>
#include <cvc/physics/jolt_rollout.h>
#include <cvc/physics/nav_plant.h>
#include <cvc/physics/vehicle.h>
#include <cvc/world/world_family.h>
#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

      namespace {

          // Coerce `o` to a C-contiguous 2-D uint8 array (accepts bool / int / uint8).
          // Returns a NEW reference the caller must Py_DECREF; throws on failure.
          PyArrayObject * pycvc_nav_as_u8(PyObject * o, int &rows, int &cols){
                              PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
                                  PyArray_FROMANY(o, NPY_UINT8, 2, 2, NPY_ARRAY_C_CONTIGUOUS));
if (!a)
  throw std::invalid_argument("pycvc.nav: expected a 2-D uint8/bool array");
rows = static_cast<int>(PyArray_DIM(a, 0));
cols = static_cast<int>(PyArray_DIM(a, 1));
return a;
}

// Move `src` into a heap buffer and return an ArrayView the out-typemap turns
// into a numpy array owning that buffer. The buffer is owned SOLELY by the
// numpy view (through the capsule), so the array is writable: mutating it — as
// GRL-SNAM does with the SDF/EDT fields (in-place np.clip, scaling) — touches
// only memory numpy exclusively holds, and it matches the fresh-writable-array
// contract of the pure-Python functions these replace.
template <class T>
pycvc::ArrayView pycvc_nav_view(std::vector<T> &&src, std::vector<long> shape, pycvc::DType dt) {
  auto buf = std::make_shared<std::vector<T>>(std::move(src));
  pycvc::ArrayView v;
  v.dtype = dt;
  v.shape = std::move(shape);
  v.writable = true;
  v.data = buf->empty() ? nullptr : buf->data();
  v.owner = buf;
  return v;
}

// Borrow a writable, C-contiguous ndarray of an EXACT dtype+ndim, WITHOUT a
// copy (never PyArray_FROMANY here — a coerce-copy would silently swallow every
// in-place write while the returned flips still looked plausible). Validate and
// reject: throws unless the caller's array is already exactly right. Returns the
// raw data pointer into caller memory (so the kernel writes through) and fills
// `shp` with the dims. The array stays alive via the caller's live reference for
// the whole call, so no INCREF is needed.
void *pycvc_nav_writable(PyObject *o, int typenum, int ndim, const char *name,
                         std::vector<npy_intp> &shp) {
  const std::string who = std::string("pycvc.nav_sense_batch: ") + name;
  if (!o || !PyArray_Check(o))
    throw std::invalid_argument(who + " must be a numpy ndarray");
  PyArrayObject *a = reinterpret_cast<PyArrayObject *>(o);
  if (PyArray_TYPE(a) != typenum)
    throw std::invalid_argument(who + " has the wrong dtype (mutated in place, never coerced)");
  if (PyArray_NDIM(a) != ndim)
    throw std::invalid_argument(who + " has the wrong ndim");
  if (!PyArray_ISWRITEABLE(a))
    throw std::invalid_argument(who + " must be writable (it is mutated in place)");
  if (!PyArray_ISCARRAY(a))
    throw std::invalid_argument(who + " must be C-contiguous and aligned");
  shp.assign(PyArray_DIMS(a), PyArray_DIMS(a) + ndim);
  return PyArray_DATA(a);
}

// A flattened [r0,c0,...] path -> a fresh (K,2) uint64 numpy array (new ref).
PyObject *pycvc_nav_path_array(const std::vector<int> &p) {
  npy_intp dims[2] = {static_cast<npy_intp>(p.size() / 2), 2};
  PyObject *arr = PyArray_SimpleNew(2, dims, NPY_UINT64);
  if (!arr)
    return nullptr;
  auto *d = static_cast<std::uint64_t *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(arr)));
  for (std::size_t j = 0; j < p.size(); ++j)
    d[j] = static_cast<std::uint64_t>(p[j]);
  return arr;
}

// The batched belief sense behind nav_sense_batch and nav_sense_batch_material.
// `material_seen` ((M,H,W) numpy-bool, mutated in place) and `material_range_m`
// ((N,) f64) are optional (null / None = not kept); with a mask, *mchg_out receives a
// fresh (M,) u8 material_changed (new ref). Returns a fresh (N,) i32 flips.
PyObject *pycvc_nav_sense_impl(PyObject *truth, PyObject *positions, PyObject *headings,
                               PyObject *range_m, PyObject *n_rays, PyObject *fov_rad,
                               PyObject *logodds, PyObject *last_visible, PyObject *ever_seen,
                               PyObject *version, PyObject *agent_map, PyObject *peer_boxes,
                               PyObject *mover_boxes, double min_x, double min_y, double max_x,
                               double max_y, double l_occ, double l_free, double l_clamp,
                               int num_threads, PyObject *material_seen,
                               PyObject *material_range_m, PyObject **mchg_out) {
  // (a) In-place planes: borrow + validate (never copy). All three (M,H,W)
  // blocks must agree; version is (M,).
  std::vector<npy_intp> s_lo, s_lv, s_es, s_ver;
  float *lo = static_cast<float *>(pycvc_nav_writable(logodds, NPY_FLOAT, 3, "logodds", s_lo));
  std::uint8_t *lv = static_cast<std::uint8_t *>(
      pycvc_nav_writable(last_visible, NPY_BOOL, 3, "last_visible", s_lv));
  std::uint8_t *es =
      static_cast<std::uint8_t *>(pycvc_nav_writable(ever_seen, NPY_BOOL, 3, "ever_seen", s_es));
  std::int32_t *ver =
      static_cast<std::int32_t *>(pycvc_nav_writable(version, NPY_INT32, 1, "version", s_ver));
  const int M = static_cast<int>(s_lo[0]), H = static_cast<int>(s_lo[1]),
            W = static_cast<int>(s_lo[2]);
  if (s_lv != s_lo || s_es != s_lo || s_ver[0] != M)
    throw std::invalid_argument("pycvc.nav_sense_batch: logodds/last_visible/ever_seen must "
                                "share (M,H,W) and version be (M,)");
  std::uint8_t *ms = nullptr;
  if (material_seen && material_seen != Py_None) {
    std::vector<npy_intp> s_ms;
    ms = static_cast<std::uint8_t *>(
        pycvc_nav_writable(material_seen, NPY_BOOL, 3, "material_seen", s_ms));
    if (s_ms != s_lo)
      throw std::invalid_argument("pycvc.nav_sense_batch: material_seen must be (M,H,W)");
  }

  // (b) Read-only inputs: FROMANY contiguous copies, tracked for cleanup.
  std::vector<PyArrayObject *> hold;
  auto fail = [&](const char *msg) {
    for (PyArrayObject *h : hold)
      Py_DECREF(h);
    throw std::invalid_argument(msg);
  };
  auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
    PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
    if (!a)
      fail("pycvc.nav_sense_batch: an input array had the wrong dtype/rank");
    hold.push_back(a);
    return a;
  };
  PyArrayObject *tr = take(truth, NPY_UINT8, 2);
  if (PyArray_DIM(tr, 0) != H || PyArray_DIM(tr, 1) != W)
    fail("pycvc.nav_sense_batch: truth must be (H,W) matching the belief planes");
  PyArrayObject *po = take(positions, NPY_DOUBLE, 2);
  const int N = static_cast<int>(PyArray_DIM(po, 0));
  if (PyArray_DIM(po, 1) != 2)
    fail("pycvc.nav_sense_batch: positions must be (N,2)");
  PyArrayObject *he = take(headings, NPY_DOUBLE, 1);
  PyArrayObject *rg = take(range_m, NPY_DOUBLE, 1);
  PyArrayObject *nr = take(n_rays, NPY_INT32, 1);
  PyArrayObject *fv = take(fov_rad, NPY_DOUBLE, 1);
  PyArrayObject *am = take(agent_map, NPY_INT32, 1);
  if (PyArray_DIM(he, 0) != N || PyArray_DIM(rg, 0) != N || PyArray_DIM(nr, 0) != N ||
      PyArray_DIM(fv, 0) != N || PyArray_DIM(am, 0) != N)
    fail("pycvc.nav_sense_batch: headings/range_m/n_rays/fov_rad/agent_map must all be length N");

  const std::int32_t *peer = nullptr;
  int kmax = 0;
  if (peer_boxes && peer_boxes != Py_None) {
    PyArrayObject *pb = take(peer_boxes, NPY_INT32, 3);
    if (PyArray_DIM(pb, 0) != N || PyArray_DIM(pb, 2) != 4)
      fail("pycvc.nav_sense_batch: peer_boxes must be (N,Kmax,4)");
    kmax = static_cast<int>(PyArray_DIM(pb, 1));
    peer = static_cast<const std::int32_t *>(PyArray_DATA(pb));
  }
  const std::int32_t *mov = nullptr;
  int n_movers = 0;
  if (mover_boxes && mover_boxes != Py_None) {
    PyArrayObject *mb = take(mover_boxes, NPY_INT32, 2);
    if (PyArray_DIM(mb, 1) != 4)
      fail("pycvc.nav_sense_batch: mover_boxes must be (Mv,4)");
    n_movers = static_cast<int>(PyArray_DIM(mb, 0));
    mov = static_cast<const std::int32_t *>(PyArray_DATA(mb));
  }
  // Validate agent_map range before releasing the GIL (a bad index is OOB write).
  const std::int32_t *amd = static_cast<const std::int32_t *>(PyArray_DATA(am));
  for (int i = 0; i < N; ++i)
    if (amd[i] < 0 || amd[i] >= M)
      fail("pycvc.nav_sense_batch: agent_map has an out-of-range plane index");

  cvc::nav::sense_agents ag;
  ag.pos = static_cast<const double *>(PyArray_DATA(po));
  ag.heading = static_cast<const double *>(PyArray_DATA(he));
  ag.range_m = static_cast<const double *>(PyArray_DATA(rg));
  ag.fov_rad = static_cast<const double *>(PyArray_DATA(fv));
  ag.n_rays = static_cast<const std::int32_t *>(PyArray_DATA(nr));
  ag.agent_map = amd;
  ag.n = N;
  const double *mrange = nullptr;
  if (material_range_m && material_range_m != Py_None) {
    PyArrayObject *mr = take(material_range_m, NPY_DOUBLE, 1);
    if (PyArray_DIM(mr, 0) != N)
      fail("pycvc.nav_sense_batch: material_range_m must be length N");
    mrange = static_cast<const double *>(PyArray_DATA(mr));
  }
  ag.material_range_m = mrange;
  cvc::nav::belief_planes pl{lo, lv, es, ver, M};
  PyObject *mchg = nullptr;
  if (ms) {
    npy_intp md = M;
    mchg = PyArray_SimpleNew(1, &md, NPY_UINT8);
    if (!mchg)
      fail("pycvc.nav_sense_batch: material_changed alloc failed");
    pl.material_seen = ms;
    pl.material_changed =
        static_cast<std::uint8_t *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(mchg)));
  }

  npy_intp fd = N;
  PyObject *flips = PyArray_SimpleNew(1, &fd, NPY_INT32);
  if (!flips) {
    Py_XDECREF(mchg);
    fail("pycvc.nav_sense_batch: flips alloc failed");
  }
  std::int32_t *fo =
      static_cast<std::int32_t *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(flips)));

  const std::uint8_t *trd = static_cast<const std::uint8_t *>(PyArray_DATA(tr));
  Py_BEGIN_ALLOW_THREADS cvc::nav::sense_batch(trd, H, W, min_x, min_y, max_x, max_y, ag, peer,
                                               kmax, mov, n_movers, pl, l_occ, l_free, l_clamp,
                                               fo, num_threads);
  Py_END_ALLOW_THREADS

      for (PyArrayObject *h : hold) Py_DECREF(h); // planes/version are borrowed (NOT decref'd)
  if (mchg_out)
    *mchg_out = mchg;
  else
    Py_XDECREF(mchg);
  return flips;
}

// A vehicle for the Jolt rollout's bindings, by name.
cvc::physics::vehicle_desc pycvc_nav_jolt_vehicle(const char *name) {
  const std::string v = name ? name : "";
  if (v == "humvee")
    return cvc::physics::vehicle_desc::humvee();
  if (v == "roboracer")
    return cvc::physics::vehicle_desc::roboracer();
  throw std::invalid_argument("pycvc: the Jolt rollout's vehicle is \"humvee\" or \"roboracer\", "
                              "not \"" +
                              v + "\"");
}

// A calibration (cvc::nav::calibrate_dyn4) as a dict.
PyObject *pycvc_nav_calibration_dict(const cvc::nav::dyn4_calibration &c) {
  PyObject *d = PyDict_New();
  const auto put = [&](const char *k, double x) {
    PyObject *f = PyFloat_FromDouble(x);
    PyDict_SetItemString(d, k, f);
    Py_DECREF(f);
  };
  put("drive_gain", c.drive_gain);
  put("brake_gain", c.brake_gain);
  put("resist_comp", c.resist_comp);
  put("tau_drive", c.tau_drive);
  put("tire", c.tire);
  put("drag", c.drag);
  put("rolling", c.rolling);
  put("damper", c.damper);
  put("price_drive", c.price.drive);
  put("price_idle", c.price.idle);
  put("dissipated_error", c.after.dissipated.error());
  put("drawn_error", c.after.drawn.error());
  put("twist_rms", c.after.twist_rms);
  put("ticks", static_cast<double>(c.after.ticks));
  return d;
}

// The coef trainers' keyword arguments past their scene's: the history, the checkpoints and a
// world list (docs/roadmap/WORLD_IDENTITY.md section 8). `worlds` (a list of world ids) or `split`
// (a cvc.world_split/1's text, `family` its family's) and `role` fill cfg.worlds, each world's
// scene its grid at cell_m (half_m) with (scale, rr, d_hat, dt, vmax) as the frame and vehicle
// (normalized, as for an occupancy scene); `registry` (a JSON-lines file of specs) is loaded into
// the app's world registry first. `app` is made when the list needs one and none was given.
// Returns whether a world list was given.
bool pycvc_nav_train_options(cvc::nav::train_config &cfg, const char *history_path,
                             int checkpoint_every, const char *checkpoint_prefix,
                             PyObject *worlds, const char *split, const char *family,
                             const char *role, const char *heldout_role, int heldout_count,
                             double cell_m, double half_m, double scale, double rr, double d_hat,
                             double dt, double vmax, const char *registry,
                             std::shared_ptr<cvc::app> &app) {
  cfg.history_path = history_path ? history_path : "";
  cfg.checkpoint_every = checkpoint_every;
  cfg.checkpoint_prefix = checkpoint_prefix ? checkpoint_prefix : "";
  const std::string split_text = split ? split : "", family_text = family ? family : "";
  const bool listed = worlds && worlds != Py_None;
  if (listed) {
    if (!PyList_Check(worlds) && !PyTuple_Check(worlds))
      throw std::invalid_argument("pycvc: worlds is a list of world ids");
    const Py_ssize_t k = PySequence_Size(worlds);
    for (Py_ssize_t i = 0; i < k; ++i) {
      PyObject *id = PySequence_GetItem(worlds, i);
      const char *c = id && PyUnicode_Check(id) ? PyUnicode_AsUTF8(id) : nullptr;
      if (c)
        cfg.worlds.ids.push_back(c);
      Py_XDECREF(id);
      if (!c)
        throw std::invalid_argument("pycvc: worlds is a list of world ids");
    }
    if (cfg.worlds.ids.empty())
      throw std::invalid_argument("pycvc: worlds names no world");
  }
  if (listed && !split_text.empty())
    throw std::invalid_argument("pycvc: give worlds or a split, not both");
  if (!split_text.empty())
    cfg.worlds.split = std::make_shared<cvc::world::world_split>(
        cvc::world::world_split_from_json(split_text));
  if (!family_text.empty())
    cfg.worlds.family = std::make_shared<cvc::world::world_family>(
        cvc::world::world_family::from_json(family_text));
  if (cfg.worlds.empty())
    return false;
  cfg.worlds.role = role ? role : "train";
  cfg.worlds.heldout_role = heldout_role ? heldout_role : "";
  cfg.worlds.heldout_count = heldout_count;
  if (!(scale > 0.0))
    throw std::invalid_argument("pycvc: a world list needs a scale above 0");
  cfg.worlds.scene.cell_m = cell_m;
  cfg.worlds.scene.half_m = half_m;
  cfg.worlds.scene.scale = scale;
  cfg.worlds.scene.rr_m = rr / scale;
  cfg.worlds.scene.d_hat_m = d_hat / scale;
  cfg.worlds.scene.vmax_mps = vmax / scale;
  cfg.worlds.scene.dt = static_cast<float>(dt);
  if (!app)
    app = std::make_shared<cvc::app>();
  if (registry && *registry)
    cvc::world::world_registry_of(*app).load_jsonl(registry);
  return true;
}

// The text of the Python error set now, cleared.
std::string pycvc_nav_py_error() {
  PyObject *type = nullptr, *value = nullptr, *tb = nullptr;
  PyErr_Fetch(&type, &value, &tb);
  std::string text = "a Python error";
  if (value) {
    if (PyObject *str = PyObject_Str(value)) {
      if (const char *c = PyUnicode_AsUTF8(str))
        text = c;
      Py_DECREF(str);
    }
  }
  PyErr_Clear();
  Py_XDECREF(type);
  Py_XDECREF(value);
  Py_XDECREF(tb);
  return text;
}

// The trainers' `fitness`: None (no selection), "heldout" (the held-out loss on a world list's
// held-out worlds, train_worlds::select_heldout), or a callable f(step, path) -> float, higher
// better, `path` the checkpoint's .cvcnav (checkpoint_prefix's, else `scratch`, rewritten each
// time). The callable runs with the GIL taken back; an error it raises ends training with it.
cvc::nav::coef_trainer::checkpoint_fitness
pycvc_nav_fitness(cvc::nav::train_config &cfg, PyObject *fitness, const std::string &scratch) {
  if (!fitness || fitness == Py_None)
    return {};
  if (PyUnicode_Check(fitness)) {
    const std::string v = PyUnicode_AsUTF8(fitness);
    if (v.empty())
      return {};
    if (v != "heldout")
      throw std::invalid_argument("pycvc: fitness is None, \"heldout\" or a callable f(step, "
                                  "path), not \"" +
                                  v + "\"");
    if (cfg.worlds.empty())
      throw std::invalid_argument("pycvc: fitness \"heldout\" needs a world list (worlds, or a "
                                  "split)");
    cfg.worlds.select_heldout = true;
    return {};
  }
  if (!PyCallable_Check(fitness))
    throw std::invalid_argument("pycvc: fitness is None, \"heldout\" or a callable f(step, path)");
  const std::string prefix = cfg.checkpoint_prefix;
  return [fitness, prefix, scratch](const cvc::nav::coef_mlp &policy, int step) {
    std::string path = cvc::nav::coef_checkpoint_path(prefix, step);
    if (prefix.empty()) {
      path = scratch;
      policy.save(path, "pycvc: a checkpoint being scored");
    }
    PyGILState_STATE g = PyGILState_Ensure();
    PyObject *r = PyObject_CallFunction(fitness, "is", step, path.c_str());
    double v = r ? PyFloat_AsDouble(r) : 0.0;
    std::string err;
    if (!r || PyErr_Occurred())
      err = pycvc_nav_py_error();
    Py_XDECREF(r);
    PyGILState_Release(g);
    if (!err.empty())
      throw std::runtime_error("the fitness raised: " + err);
    return v;
  };
}

} // namespace
%}

// MaterialTrainer is an internal state holder (not default-constructible — it
// owns a material_adam). It is reached only through the nav_material_trainer_*
// handle functions, so SWIG must NOT try to wrap it as a Python class.
%ignore pycvc::MaterialTrainer;
// Internal numpy->material_batch marshaller (non-copyable, and its bind() takes 18
// raw PyObject*). Reached only through the nav_material_trainer_* functions.
%ignore pycvc::MaterialBatchArgs;
// The same for the bicycle rollout entry points (nav_integrate_bicycle_material*)
// and their output helpers.
%ignore pycvc::BikeRolloutArgs;
// The external-force arrays of the material entry points (cvc::nav::material_ext).
%ignore pycvc::MaterialExtArgs;
%ignore pycvc::pycvc_new_f32;
%ignore pycvc::pycvc_f32;

// The vehicle-route bindings' option dicts: every key known (a typo is an error), every value
// a number, absent keys keep the C++ default.
%{
namespace pycvc_routes {

inline void check_keys(PyObject *d, const char *what, std::initializer_list<const char *> known) {
  if (!d || d == Py_None)
    return;
  if (!PyDict_Check(d))
    throw std::invalid_argument(std::string("pycvc.nav: ") + what + " must be a dict");
  PyObject *k, *v;
  Py_ssize_t pos = 0;
  while (PyDict_Next(d, &pos, &k, &v)) {
    const char *name = PyUnicode_Check(k) ? PyUnicode_AsUTF8(k) : nullptr;
    bool ok = false;
    for (const char *kn : known)
      ok = ok || (name && std::strcmp(name, kn) == 0);
    if (!ok)
      throw std::invalid_argument(std::string("pycvc.nav: ") + what + " has an unknown key '" +
                                  (name ? name : "?") + "'");
  }
}

inline double num(PyObject *d, const char *key, double def) {
  if (!d || d == Py_None)
    return def;
  PyObject *v = PyDict_GetItemString(d, key);
  if (!v)
    return def;
  const double x = PyFloat_AsDouble(v);
  if (x == -1.0 && PyErr_Occurred()) {
    PyErr_Clear();
    throw std::invalid_argument(std::string("pycvc.nav: '") + key + "' must be a number");
  }
  return x;
}

inline cvc::nav::route_vehicle vehicle_from(PyObject *d) {
  check_keys(d, "vehicle", {"min_radius", "disc_offsets", "disc_radius", "reverse",
                            "reverse_cost", "cusp_cost"});
  cvc::nav::route_vehicle v;
  v.min_radius = num(d, "min_radius", v.min_radius);
  v.disc_radius = num(d, "disc_radius", v.disc_radius);
  v.reverse = num(d, "reverse", v.reverse ? 1.0 : 0.0) != 0.0;
  v.reverse_cost = num(d, "reverse_cost", v.reverse_cost);
  v.cusp_cost = num(d, "cusp_cost", v.cusp_cost);
  if (d && d != Py_None) {
    if (PyObject *offs = PyDict_GetItemString(d, "disc_offsets")) {
      PyObject *seq = PySequence_Fast(offs, "pycvc.nav: 'disc_offsets' must be a sequence");
      if (!seq)
        throw std::invalid_argument("pycvc.nav: 'disc_offsets' must be a sequence of numbers");
      const Py_ssize_t n = PySequence_Fast_GET_SIZE(seq);
      for (Py_ssize_t i = 0; i < n; ++i) {
        const double x = PyFloat_AsDouble(PySequence_Fast_GET_ITEM(seq, i));
        if (x == -1.0 && PyErr_Occurred()) {
          PyErr_Clear();
          Py_DECREF(seq);
          throw std::invalid_argument("pycvc.nav: 'disc_offsets' must hold numbers");
        }
        v.disc_offsets.push_back(x);
      }
      Py_DECREF(seq);
    }
  }
  return v;
}

inline cvc::nav::route_options options_from(PyObject *d) {
  check_keys(d, "options", {"step", "headings", "goal_tolerance", "margin", "comfort",
                            "comfort_cost", "escape", "heuristic_weight", "max_expansions"});
  cvc::nav::route_options o;
  o.step = num(d, "step", o.step);
  o.headings = static_cast<int>(num(d, "headings", o.headings));
  o.goal_tolerance = num(d, "goal_tolerance", o.goal_tolerance);
  o.margin = num(d, "margin", o.margin);
  o.comfort = num(d, "comfort", o.comfort);
  o.comfort_cost = num(d, "comfort_cost", o.comfort_cost);
  o.escape = static_cast<int>(num(d, "escape", o.escape));
  o.heuristic_weight = num(d, "heuristic_weight", o.heuristic_weight);
  o.max_expansions = static_cast<int>(num(d, "max_expansions", o.max_expansions));
  return o;
}

inline cvc::nav::follower_options follower_from(PyObject *d) {
  check_keys(d, "follower options", {"wheelbase", "max_steer", "lookahead", "manoeuvre_speed",
                                     "pursuit_speed", "accel", "stop_speed", "cusp_tolerance"});
  cvc::nav::follower_options o;
  o.wheelbase = num(d, "wheelbase", o.wheelbase);
  o.max_steer = num(d, "max_steer", o.max_steer);
  o.lookahead = num(d, "lookahead", o.lookahead);
  o.manoeuvre_speed = num(d, "manoeuvre_speed", o.manoeuvre_speed);
  o.pursuit_speed = num(d, "pursuit_speed", o.pursuit_speed);
  o.accel = num(d, "accel", o.accel);
  o.stop_speed = num(d, "stop_speed", o.stop_speed);
  o.cusp_tolerance = num(d, "cusp_tolerance", o.cusp_tolerance);
  return o;
}

} // namespace pycvc_routes
%}

// drive_telemetry for N agents as a dict of (N,) arrays named as its fields: f32, binding uint8,
// U_nav's terms as u_goal, u_barrier, u_soft, u_hard, u_terrain. potential_end, projection_work
// and context_work are the tick's books, which only sim_world::step fills (zero elsewhere).
%{
namespace pycvc_telemetry {

inline PyObject *to_dict(const cvc::nav::drive_telemetry *tel, int N) {
  using T = cvc::nav::drive_telemetry;
  npy_intp d1 = N;
  PyObject *dict = PyDict_New();
  if (!dict)
    throw std::runtime_error("pycvc.nav: telemetry dict alloc failed");
  auto set = [&](const char *key, PyObject *a) {
    if (!a) {
      Py_DECREF(dict);
      throw std::runtime_error("pycvc.nav: telemetry array alloc failed");
    }
    PyDict_SetItemString(dict, key, a);
    Py_DECREF(a);
  };
  auto put = [&](const char *key, float (*get)(const T &)) {
    PyObject *a = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    if (a) {
      float *ad = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(a)));
      for (int i = 0; i < N; ++i)
        ad[i] = get(tel[i]);
    }
    set(key, a);
  };
  put("alpha", [](const T &t) { return t.alpha; });
  put("beta", [](const T &t) { return t.beta; });
  put("gamma", [](const T &t) { return t.gamma; });
  put("lam_soft", [](const T &t) { return t.lam_soft; });
  put("lam_hard", [](const T &t) { return t.lam_hard; });
  put("mu", [](const T &t) { return t.mu; });
  put("mrisk", [](const T &t) { return t.mrisk; });
  put("v_risk", [](const T &t) { return t.v_risk; });
  put("ext_fx", [](const T &t) { return t.ext_fx; });
  put("ext_fy", [](const T &t) { return t.ext_fy; });
  put("steer", [](const T &t) { return t.steer; });
  put("curvature", [](const T &t) { return t.curvature; });
  put("clearance", [](const T &t) { return t.clearance; });
  put("potential", [](const T &t) { return t.potential; });
  put("u_goal", [](const T &t) { return t.terms.goal; });
  put("u_barrier", [](const T &t) { return t.terms.barrier; });
  put("u_soft", [](const T &t) { return t.terms.soft; });
  put("u_hard", [](const T &t) { return t.terms.hard; });
  put("u_terrain", [](const T &t) { return t.terms.terrain; });
  put("force_x", [](const T &t) { return t.force_x; });
  put("force_y", [](const T &t) { return t.force_y; });
  put("potential_end", [](const T &t) { return t.potential_end; });
  put("projection_work", [](const T &t) { return t.projection_work; });
  put("context_work", [](const T &t) { return t.context_work; });
  PyObject *b = PyArray_SimpleNew(1, &d1, NPY_UINT8);
  if (b) {
    std::uint8_t *bd =
        static_cast<std::uint8_t *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(b)));
    for (int i = 0; i < N; ++i)
      bd[i] = tel[i].binding;
  }
  set("binding", b);
  return dict;
}

} // namespace pycvc_telemetry

// A colour, (r, g, b), from a Python sequence of three numbers (pycvc.nav_sim_world_*).
namespace pycvc_nav_agents {
static void rgb_from(PyObject *o, float *out, const char *who) {
  PyObject *seq = PySequence_Fast(o, who);
  if (!seq)
    throw std::invalid_argument(std::string(who) + ": a colour is three numbers");
  const bool ok = PySequence_Fast_GET_SIZE(seq) == 3;
  for (Py_ssize_t k = 0; ok && k < 3; ++k)
    out[k] = static_cast<float>(PyFloat_AsDouble(PySequence_Fast_GET_ITEM(seq, k)));
  Py_DECREF(seq);
  if (!ok || PyErr_Occurred()) {
    PyErr_Clear();
    throw std::invalid_argument(std::string(who) + ": a colour is three numbers");
  }
}
} // namespace pycvc_nav_agents

// A fresh float32 ndarray of `shape` holding a copy of `src` (prod(shape) values).
inline PyObject *pycvc_f32_array(const float *src, std::initializer_list<int> shape) {
  npy_intp dims[4];
  int nd = 0;
  npy_intp n = 1;
  for (int s : shape) {
    dims[nd++] = s;
    n *= s;
  }
  PyObject *a = PyArray_SimpleNew(nd, dims, NPY_FLOAT);
  if (!a)
    throw std::runtime_error("pycvc.nav: array alloc failed");
  if (n)
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(a)), src,
                static_cast<std::size_t>(n) * sizeof(float));
  return a;
}

// A belief-material contract as a dict of its fields plus "meta" (its to_meta()).
inline PyObject *pycvc_belief_contract_dict(const cvc::nav::belief_material_contract &c) {
  PyObject *d = PyDict_New();
  if (!d)
    throw std::runtime_error("pycvc.nav: dict alloc failed");
  auto put = [&](const char *k, PyObject *v) {
    PyDict_SetItemString(d, k, v);
    Py_DECREF(v);
  };
  put("feature_frame", PyUnicode_FromString(c.feature_frame.c_str()));
  put("feature_scale_m", PyFloat_FromDouble(c.feature_scale_m));
  put("k_sharp", PyFloat_FromDouble(c.k_sharp));
  put("d_hat_sdf_m", PyFloat_FromDouble(c.d_hat_sdf_m));
  put("material_gate_trigger", PyFloat_FromDouble(c.material_gate_trigger));
  put("geometry_d_hat_m", PyFloat_FromDouble(c.geometry_d_hat_m));
  const std::string m = c.to_meta();
  put("meta", PyUnicode_FromStringAndSize(m.data(), static_cast<Py_ssize_t>(m.size())));
  return d;
}
%}

// The agents' calls take keywords: most of their arguments are optional.
%feature("kwargs") pycvc::nav_sim_world_add_agent;
%feature("kwargs") pycvc::nav_sim_world_set_colors;
%feature("kwargs") pycvc::nav_sim_world_set_policy;
%feature("kwargs") pycvc::nav_sim_world_add_plane;
%feature("kwargs") pycvc::nav_train_coef_mlp;
%feature("compactdefaultargs") pycvc::nav_train_coef_mlp;
%feature("kwargs") pycvc::nav_train_coef_mlp_jolt;
%feature("compactdefaultargs") pycvc::nav_train_coef_mlp_jolt;

%inline %{
  namespace pycvc {

  // (H,W) uint8/bool occupancy -> (H,W) float64 squared Euclidean distance
  // transform to the nearest set (nonzero) cell. See cvc::nav::edt2_squared.
  ArrayView nav_edt2_squared(PyObject *occ) {
    int rows, cols;
    PyArrayObject *a = pycvc_nav_as_u8(occ, rows, cols);
    std::vector<double> d =
        cvc::nav::edt2_squared(static_cast<const std::uint8_t *>(PyArray_DATA(a)), rows, cols);
    Py_DECREF(a);
    return pycvc_nav_view<double>(std::move(d), {(long)rows, (long)cols}, DType::Float64);
  }

  // Footprint occupancy -> normalized SDF + unit normals (cvc::nav::build_sdf),
  // returned as a single (3, H, W) float32 array: plane 0 = phi, plane 1 =
  // normal_x (d/dcol), plane 2 = normal_y (d/drow). That is exactly the layout
  // GRL-SNAM's SDFField stacks internally, so the adapter can hand the three
  // planes straight through.
  ArrayView nav_build_sdf(PyObject *occ, double min_x, double min_y, double max_x, double max_y,
                          double scale) {
    int rows, cols;
    PyArrayObject *a = pycvc_nav_as_u8(occ, rows, cols);
    cvc::nav::sdf_field f = cvc::nav::build_sdf(static_cast<const std::uint8_t *>(PyArray_DATA(a)),
                                                rows, cols, min_x, min_y, max_x, max_y, scale);
    Py_DECREF(a);
    const long n = static_cast<long>(rows) * cols;
    std::vector<float> out(3 * n);
    std::copy(f.phi.begin(), f.phi.end(), out.begin());
    std::copy(f.normal_x.begin(), f.normal_x.end(), out.begin() + n);
    std::copy(f.normal_y.begin(), f.normal_y.end(), out.begin() + 2 * n);
    return pycvc_nav_view<float>(std::move(out), {3, (long)rows, (long)cols}, DType::Float32);
  }

  // (H,W) uint8/bool -> (H,W) uint8 dilated by `cells` 4-connected steps.
  ArrayView nav_inflate(PyObject *occ, int cells) {
    int rows, cols;
    PyArrayObject *a = pycvc_nav_as_u8(occ, rows, cols);
    std::vector<std::uint8_t> o =
        cvc::nav::inflate(static_cast<const std::uint8_t *>(PyArray_DATA(a)), rows, cols, cells);
    Py_DECREF(a);
    return pycvc_nav_view<std::uint8_t>(std::move(o), {(long)rows, (long)cols}, DType::UInt8);
  }

  // True iff no blocked cell lies on the inclusive Bresenham segment.
  bool nav_line_of_sight(PyObject *occ, int ar, int ac, int br, int bc) {
    int rows, cols;
    PyArrayObject *a = pycvc_nav_as_u8(occ, rows, cols);
    bool r = cvc::nav::line_of_sight(static_cast<const std::uint8_t *>(PyArray_DATA(a)), rows, cols,
                                     ar, ac, br, bc);
    Py_DECREF(a);
    return r;
  }

  // Snap (r,c) to the nearest free cell. Returns a (2,) uint64 {row,col}, or an
  // empty (0,) array meaning None.
  ArrayView nav_nearest_free(PyObject *occ, int r, int c, int max_radius = 12) {
    int rows, cols;
    PyArrayObject *a = pycvc_nav_as_u8(occ, rows, cols);
    std::pair<int, int> p = cvc::nav::nearest_free(
        static_cast<const std::uint8_t *>(PyArray_DATA(a)), rows, cols, r, c, max_radius);
    Py_DECREF(a);
    if (p.first < 0)
      return pycvc_nav_view<std::uint64_t>({}, {0}, DType::UInt64);
    std::vector<std::uint64_t> out = {(std::uint64_t)p.first, (std::uint64_t)p.second};
    return pycvc_nav_view<std::uint64_t>(std::move(out), {2}, DType::UInt64);
  }

  // 8-connected A* with corner-cut prevention. `cost` is a (H,W) float64 numpy
  // array (per-cell surcharge) or None. Returns an (N,2) uint64 path, or an
  // empty (0,2) array when unreachable.
  ArrayView nav_astar(PyObject *occ, int start_r, int start_c, int goal_r, int goal_c,
                      PyObject *cost) {
    int rows, cols;
    PyArrayObject *a = pycvc_nav_as_u8(occ, rows, cols);
    const double *cptr = nullptr;
    PyArrayObject *ca = nullptr;
    if (cost && cost != Py_None) {
      ca = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(cost, NPY_DOUBLE, 2, 2, NPY_ARRAY_C_CONTIGUOUS));
      if (!ca) {
        Py_DECREF(a);
        throw std::invalid_argument("pycvc.nav_astar: cost must be a 2-D float64 array");
      }
      if (PyArray_DIM(ca, 0) != rows || PyArray_DIM(ca, 1) != cols) {
        Py_DECREF(a);
        Py_DECREF(ca);
        throw std::invalid_argument("pycvc.nav_astar: cost shape must match occupancy");
      }
      cptr = static_cast<const double *>(PyArray_DATA(ca));
    }
    std::vector<int> path = cvc::nav::astar(static_cast<const std::uint8_t *>(PyArray_DATA(a)),
                                            rows, cols, start_r, start_c, goal_r, goal_c, cptr);
    Py_DECREF(a);
    if (ca)
      Py_DECREF(ca);
    const long n = static_cast<long>(path.size() / 2);
    std::vector<std::uint64_t> out(path.begin(), path.end());
    return pycvc_nav_view<std::uint64_t>(std::move(out), {n, 2}, DType::UInt64);
  }

  // String-pull an (N,2) int path. Returns an (M,2) uint64 path.
  ArrayView nav_simplify(PyObject *occ, PyObject *path) {
    int rows, cols;
    PyArrayObject *a = pycvc_nav_as_u8(occ, rows, cols);
    PyArrayObject *pa = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(path, NPY_INT32, 2, 2, NPY_ARRAY_C_CONTIGUOUS));
    if (!pa) {
      Py_DECREF(a);
      throw std::invalid_argument("pycvc.nav_simplify: path must be an (N,2) int array");
    }
    if (PyArray_DIM(pa, 1) != 2) {
      Py_DECREF(a);
      Py_DECREF(pa);
      throw std::invalid_argument("pycvc.nav_simplify: path must have shape (N,2)");
    }
    const int n = static_cast<int>(PyArray_DIM(pa, 0));
    std::vector<int> s =
        cvc::nav::simplify(static_cast<const std::uint8_t *>(PyArray_DATA(a)), rows, cols,
                           static_cast<const int *>(PyArray_DATA(pa)), n);
    Py_DECREF(a);
    Py_DECREF(pa);
    const long m = static_cast<long>(s.size() / 2);
    std::vector<std::uint64_t> out(s.begin(), s.end());
    return pycvc_nav_view<std::uint64_t>(std::move(out), {m, 2}, DType::UInt64);
  }

  // ── Batched, threaded kernels (PERFORMANCE.md stage 4) ──────────────────────

  // Batched A*. `occ` is (N,H,W) uint8/bool — plane i is agent i's belief;
  // `starts`/`goals` are (N,2) int; `cost` is (N,H,W) float64 or None;
  // `num_threads` <= 0 uses hardware concurrency. Returns a length-N Python list
  // of (Ki,2) uint64 paths ((0,2) == unreachable). The GIL is released across
  // the parallel compute, so the N agents run concurrently.
  PyObject *nav_astar_batch(PyObject *occ, PyObject *starts, PyObject *goals, PyObject *cost,
                            int num_threads = 0) {
    PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(occ, NPY_UINT8, 3, 3, NPY_ARRAY_C_CONTIGUOUS));
    if (!a)
      throw std::invalid_argument("pycvc.nav_astar_batch: occ must be an (N,H,W) uint8/bool array");
    const int N = static_cast<int>(PyArray_DIM(a, 0));
    const int rows = static_cast<int>(PyArray_DIM(a, 1));
    const int cols = static_cast<int>(PyArray_DIM(a, 2));
    PyArrayObject *sa = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(starts, NPY_INT32, 2, 2, NPY_ARRAY_C_CONTIGUOUS));
    PyArrayObject *ga = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(goals, NPY_INT32, 2, 2, NPY_ARRAY_C_CONTIGUOUS));
    if (!sa || !ga || PyArray_DIM(sa, 0) != N || PyArray_DIM(ga, 0) != N ||
        PyArray_DIM(sa, 1) != 2 || PyArray_DIM(ga, 1) != 2) {
      Py_DECREF(a);
      Py_XDECREF(sa);
      Py_XDECREF(ga);
      throw std::invalid_argument("pycvc.nav_astar_batch: starts/goals must be (N,2) matching occ");
    }
    PyArrayObject *ca = nullptr;
    const double *cost_base = nullptr;
    if (cost && cost != Py_None) {
      ca = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(cost, NPY_DOUBLE, 3, 3, NPY_ARRAY_C_CONTIGUOUS));
      if (!ca || PyArray_DIM(ca, 0) != N || PyArray_DIM(ca, 1) != rows ||
          PyArray_DIM(ca, 2) != cols) {
        Py_DECREF(a);
        Py_DECREF(sa);
        Py_DECREF(ga);
        Py_XDECREF(ca);
        throw std::invalid_argument("pycvc.nav_astar_batch: cost must be (N,H,W) matching occ");
      }
      cost_base = static_cast<const double *>(PyArray_DATA(ca));
    }
    const std::uint8_t *occ_base = static_cast<const std::uint8_t *>(PyArray_DATA(a));
    const std::int32_t *sd = static_cast<const std::int32_t *>(PyArray_DATA(sa));
    const std::int32_t *gd = static_cast<const std::int32_t *>(PyArray_DATA(ga));
    const long plane = static_cast<long>(rows) * cols;
    std::vector<cvc::nav::astar_query> qs(N);
    for (int i = 0; i < N; ++i) {
      qs[i].occ = occ_base + static_cast<long>(i) * plane;
      qs[i].start_r = sd[2 * i];
      qs[i].start_c = sd[2 * i + 1];
      qs[i].goal_r = gd[2 * i];
      qs[i].goal_c = gd[2 * i + 1];
      qs[i].cost = cost_base ? cost_base + static_cast<long>(i) * plane : nullptr;
    }
    std::vector<std::vector<int>> results;
    Py_BEGIN_ALLOW_THREADS results = cvc::nav::astar_batch(qs, rows, cols, num_threads);
    Py_END_ALLOW_THREADS Py_DECREF(a);
    Py_DECREF(sa);
    Py_DECREF(ga);
    Py_XDECREF(ca);
    PyObject *lst = PyList_New(static_cast<Py_ssize_t>(results.size()));
    if (!lst)
      throw std::runtime_error("pycvc.nav_astar_batch: result list alloc failed");
    for (std::size_t i = 0; i < results.size(); ++i) {
      PyObject *arr = pycvc_nav_path_array(results[i]);
      if (!arr) {
        Py_DECREF(lst);
        throw std::runtime_error("pycvc.nav_astar_batch: path array alloc failed");
      }
      PyList_SET_ITEM(lst, static_cast<Py_ssize_t>(i), arr); // steals the ref
    }
    return lst;
  }

  // Batched SDF build. `occ` is (N,H,W) uint8/bool. Returns (N,3,H,W) float32:
  // plane [i,0]=phi, [i,1]=normal_x, [i,2]=normal_y. GIL released across compute.
  ArrayView nav_build_sdf_batch(PyObject *occ, double min_x, double min_y, double max_x,
                                double max_y, double scale, int num_threads = 0) {
    PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(occ, NPY_UINT8, 3, 3, NPY_ARRAY_C_CONTIGUOUS));
    if (!a)
      throw std::invalid_argument(
          "pycvc.nav_build_sdf_batch: occ must be an (N,H,W) uint8/bool array");
    const int N = static_cast<int>(PyArray_DIM(a, 0));
    const int rows = static_cast<int>(PyArray_DIM(a, 1));
    const int cols = static_cast<int>(PyArray_DIM(a, 2));
    const std::uint8_t *base = static_cast<const std::uint8_t *>(PyArray_DATA(a));
    const long plane = static_cast<long>(rows) * cols;
    std::vector<const std::uint8_t *> occs(N);
    for (int i = 0; i < N; ++i)
      occs[i] = base + static_cast<long>(i) * plane;
    std::vector<cvc::nav::sdf_field> fields;
    Py_BEGIN_ALLOW_THREADS fields =
        cvc::nav::build_sdf_batch(occs, rows, cols, min_x, min_y, max_x, max_y, scale, num_threads);
    Py_END_ALLOW_THREADS Py_DECREF(a);
    std::vector<float> out(static_cast<std::size_t>(N) * 3 * plane);
    for (int i = 0; i < N; ++i) {
      float *dst = out.data() + static_cast<std::size_t>(i) * 3 * plane;
      std::copy(fields[i].phi.begin(), fields[i].phi.end(), dst);
      std::copy(fields[i].normal_x.begin(), fields[i].normal_x.end(), dst + plane);
      std::copy(fields[i].normal_y.begin(), fields[i].normal_y.end(), dst + 2 * plane);
    }
    return pycvc_nav_view<float>(std::move(out), {(long)N, 3, (long)rows, (long)cols},
                                 DType::Float32);
  }

  // Batched inflate. `occ` is (N,H,W) uint8/bool. Returns (N,H,W) uint8 dilated by
  // `cells` 4-connected steps. GIL released across the parallel compute.
  ArrayView nav_inflate_batch(PyObject *occ, int cells, int num_threads = 0) {
    PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(occ, NPY_UINT8, 3, 3, NPY_ARRAY_C_CONTIGUOUS));
    if (!a)
      throw std::invalid_argument(
          "pycvc.nav_inflate_batch: occ must be an (N,H,W) uint8/bool array");
    const int N = static_cast<int>(PyArray_DIM(a, 0));
    const int rows = static_cast<int>(PyArray_DIM(a, 1));
    const int cols = static_cast<int>(PyArray_DIM(a, 2));
    const std::uint8_t *base = static_cast<const std::uint8_t *>(PyArray_DATA(a));
    const long plane = static_cast<long>(rows) * cols;
    std::vector<const std::uint8_t *> occs(N);
    for (int i = 0; i < N; ++i)
      occs[i] = base + static_cast<long>(i) * plane;
    std::vector<std::vector<std::uint8_t>> res;
    Py_BEGIN_ALLOW_THREADS res = cvc::nav::inflate_batch(occs, rows, cols, cells, num_threads);
    Py_END_ALLOW_THREADS Py_DECREF(a);
    std::vector<std::uint8_t> out(static_cast<std::size_t>(N) * plane);
    for (int i = 0; i < N; ++i)
      std::copy(res[i].begin(), res[i].end(), out.data() + static_cast<std::size_t>(i) * plane);
    return pycvc_nav_view<std::uint8_t>(std::move(out), {(long)N, (long)rows, (long)cols},
                                        DType::UInt8);
  }

  // Fixed-radius neighbour query (nanoflann k-d tree). `positions` is an (N,2) float64
  // array of (x,y). Returns a length-N Python list; entry i is a uint64 array of
  // the indices of every OTHER point within `radius` of point i.
  PyObject *nav_neighbors(PyObject *positions, double radius) {
    PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(positions, NPY_DOUBLE, 2, 2, NPY_ARRAY_C_CONTIGUOUS));
    if (!a)
      throw std::invalid_argument("pycvc.nav_neighbors: positions must be an (N,2) float64 array");
    if (PyArray_DIM(a, 1) != 2) {
      Py_DECREF(a);
      throw std::invalid_argument("pycvc.nav_neighbors: positions must have shape (N,2)");
    }
    const int n = static_cast<int>(PyArray_DIM(a, 0));
    const double *pos = static_cast<const double *>(PyArray_DATA(a));
    cvc::nav::neighbor_csr csr;
    Py_BEGIN_ALLOW_THREADS csr = cvc::nav::neighbors_within_radius(pos, n, radius);
    Py_END_ALLOW_THREADS Py_DECREF(a);
    PyObject *lst = PyList_New(n);
    if (!lst)
      throw std::runtime_error("pycvc.nav_neighbors: result list alloc failed");
    for (int i = 0; i < n; ++i) {
      npy_intp dim = csr.offsets[i + 1] - csr.offsets[i];
      PyObject *arr = PyArray_SimpleNew(1, &dim, NPY_UINT64);
      if (!arr) {
        Py_DECREF(lst);
        throw std::runtime_error("pycvc.nav_neighbors: array alloc failed");
      }
      auto *d = static_cast<std::uint64_t *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(arr)));
      for (int j = csr.offsets[i]; j < csr.offsets[i + 1]; ++j)
        d[j - csr.offsets[i]] = static_cast<std::uint64_t>(csr.indices[j]);
      PyList_SET_ITEM(lst, i, arr);
    }
    return lst;
  }

  // Batched belief sense. `logodds` (M,H,W f32), `last_visible`/`ever_seen`
  // (M,H,W numpy-bool), `version` (M,) i32 are MUTATED IN PLACE (borrowed +
  // validated, never copied — see pycvc_nav_writable). N agents (`positions`
  // (N,2)f64, `headings`/`range_m`/`fov_rad` (N,)f64, `n_rays` (N,)i32) ray-cast
  // `truth` (H,W u8) into plane `agent_map[i]` ((N,)i32). `peer_boxes` (N,Kmax,4)
  // i32 and `mover_boxes` (Mv,4) i32 are optional half-open cell blockers (None to
  // omit). Returns a fresh `flips` (N,) i32. GIL released across the compute.
  PyObject *nav_sense_batch(PyObject *truth, PyObject *positions, PyObject *headings,
                            PyObject *range_m, PyObject *n_rays, PyObject *fov_rad,
                            PyObject *logodds, PyObject *last_visible, PyObject *ever_seen,
                            PyObject *version, PyObject *agent_map, PyObject *peer_boxes,
                            PyObject *mover_boxes, double min_x, double min_y, double max_x,
                            double max_y, double l_occ, double l_free, double l_clamp,
                            int num_threads = 0) {
    return pycvc_nav_sense_impl(truth, positions, headings, range_m, n_rays, fov_rad, logodds,
                                last_visible, ever_seen, version, agent_map, peer_boxes,
                                mover_boxes, min_x, min_y, max_x, max_y, l_occ, l_free, l_clamp,
                                num_threads, nullptr, nullptr, nullptr);
  }

  // nav_sense_batch plus the belief-material mask (grid_nav.h belief_planes::material_seen):
  // `material_seen` (M,H,W numpy-bool) is MUTATED IN PLACE like ever_seen; `material_range_m`
  // is (N,) f64 or None (None, or an entry <= 0, = that agent's sense range). Returns the
  // tuple (flips (N,) i32, material_changed (M,) u8). A new symbol: GRL-SNAM can probe it.
  PyObject *nav_sense_batch_material(PyObject *truth, PyObject *positions, PyObject *headings,
                                     PyObject *range_m, PyObject *n_rays, PyObject *fov_rad,
                                     PyObject *logodds, PyObject *last_visible,
                                     PyObject *ever_seen, PyObject *version, PyObject *agent_map,
                                     PyObject *peer_boxes, PyObject *mover_boxes,
                                     PyObject *material_seen, PyObject *material_range_m,
                                     double min_x, double min_y, double max_x, double max_y,
                                     double l_occ, double l_free, double l_clamp,
                                     int num_threads = 0) {
    if (!material_seen || material_seen == Py_None)
      throw std::invalid_argument("pycvc.nav_sense_batch_material: material_seen is required");
    PyObject *mchg = nullptr;
    PyObject *flips = pycvc_nav_sense_impl(
        truth, positions, headings, range_m, n_rays, fov_rad, logodds, last_visible, ever_seen,
        version, agent_map, peer_boxes, mover_boxes, min_x, min_y, max_x, max_y, l_occ, l_free,
        l_clamp, num_threads, material_seen, material_range_m, &mchg);
    PyObject *tup = PyTuple_Pack(2, flips, mchg);
    Py_DECREF(flips);
    Py_DECREF(mchg);
    return tup;
  }

  // Torch-free bilinear SDF sample (the drive's field read). `field` is (M,3,H,W)
  // float32, `on` is (N,2) float32 normalized positions, `map_id` is (N,) int32 or
  // None (=> plane 0 for all). The world<->grid constants match SDFField. Returns
  // a Python tuple (phi (N,) f32, normal (N,2) f32). Float-equivalent to
  // SDFField.sample / BatchedSDFField.sample; GIL released across the compute.
  PyObject *nav_sdf_sample(PyObject *field, PyObject *on, PyObject *map_id, double min_x,
                           double min_y, double max_x, double max_y, double cx, double cy,
                           double scale, int num_threads = 0) {
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_sdf_sample: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *fa = take(field, NPY_FLOAT, 4);
    if (PyArray_DIM(fa, 1) != 3)
      fail("pycvc.nav_sdf_sample: field must be (M,3,H,W) float32");
    PyArrayObject *oa = take(on, NPY_FLOAT, 2);
    if (PyArray_DIM(oa, 1) != 2)
      fail("pycvc.nav_sdf_sample: on must be (N,2) float32");
    const int M = static_cast<int>(PyArray_DIM(fa, 0));
    const int H = static_cast<int>(PyArray_DIM(fa, 2));
    const int W = static_cast<int>(PyArray_DIM(fa, 3));
    const int N = static_cast<int>(PyArray_DIM(oa, 0));
    const int *mid = nullptr;
    if (map_id && map_id != Py_None) {
      PyArrayObject *ma = take(map_id, NPY_INT32, 1);
      if (PyArray_DIM(ma, 0) != N)
        fail("pycvc.nav_sdf_sample: map_id must be (N,)");
      const std::int32_t *m = static_cast<const std::int32_t *>(PyArray_DATA(ma));
      for (int i = 0; i < N; ++i)
        if (m[i] < 0 || m[i] >= M)
          fail("pycvc.nav_sdf_sample: map_id has an out-of-range plane index");
      mid = m;
    }

    npy_intp pd = N;
    PyObject *phi = PyArray_SimpleNew(1, &pd, NPY_FLOAT);
    npy_intp nd2[2] = {N, 2};
    PyObject *nrm = PyArray_SimpleNew(2, nd2, NPY_FLOAT);
    if (!phi || !nrm) {
      Py_XDECREF(phi);
      Py_XDECREF(nrm);
      fail("pycvc.nav_sdf_sample: output alloc failed");
    }
    float *phid = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(phi)));
    float *nrmd = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(nrm)));

    cvc::nav::field_stack fs;
    fs.data = static_cast<const float *>(PyArray_DATA(fa));
    fs.M = M;
    fs.H = H;
    fs.W = W;
    fs.mnx = min_x;
    fs.mny = min_y;
    fs.mxx = max_x;
    fs.mxy = max_y;
    fs.cx = cx;
    fs.cy = cy;
    fs.S = scale;
    const float *ond = static_cast<const float *>(PyArray_DATA(oa));
    Py_BEGIN_ALLOW_THREADS cvc::nav::sdf_sample(fs, ond, N, mid, phid, nrmd, num_threads);
    Py_END_ALLOW_THREADS

        for (PyArrayObject *h : hold) Py_DECREF(h);
    PyObject *tup = PyTuple_Pack(2, phi, nrm);
    Py_DECREF(phi);
    Py_DECREF(nrm);
    return tup;
  }

  // Belief log-odds -> planning occupancy (belief.to_occupancy / composite).
  // logodds (H,W) f32; optional dyn_stamp (H,W) f64. Returns occ (H,W) uint8 (0/1).
  PyObject *nav_composite_occupancy(PyObject *logodds, const char *policy, double p_thresh,
                                    double band, PyObject *dyn_stamp, double t_now, double ttl_s) {
    PyArrayObject *la = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(logodds, NPY_FLOAT, 2, 2, NPY_ARRAY_C_CONTIGUOUS));
    if (!la)
      throw std::invalid_argument("pycvc.nav_composite_occupancy: logodds must be (H,W) float32");
    const int H = static_cast<int>(PyArray_DIM(la, 0));
    const int W = static_cast<int>(PyArray_DIM(la, 1));
    cvc::nav::unknown_policy pol = cvc::nav::unknown_policy::optimistic;
    if (std::string(policy) == "pessimistic")
      pol = cvc::nav::unknown_policy::pessimistic;
    else if (std::string(policy) != "optimistic") {
      Py_DECREF(la);
      throw std::invalid_argument(
          "pycvc.nav_composite_occupancy: policy must be optimistic/pessimistic");
    }
    PyArrayObject *da = nullptr;
    const double *dyn = nullptr;
    if (dyn_stamp && dyn_stamp != Py_None) {
      da = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(dyn_stamp, NPY_DOUBLE, 2, 2, NPY_ARRAY_C_CONTIGUOUS));
      if (!da) {
        Py_DECREF(la);
        throw std::invalid_argument(
            "pycvc.nav_composite_occupancy: dyn_stamp must be (H,W) float64");
      }
      if (PyArray_DIM(da, 0) != H || PyArray_DIM(da, 1) != W) {
        Py_DECREF(la);
        Py_DECREF(da);
        throw std::invalid_argument("pycvc.nav_composite_occupancy: dyn_stamp shape != logodds");
      }
      dyn = static_cast<const double *>(PyArray_DATA(da));
    }
    npy_intp dims[2] = {H, W};
    PyObject *occ = PyArray_SimpleNew(2, dims, NPY_UINT8);
    if (!occ) {
      Py_DECREF(la);
      Py_XDECREF(da);
      throw std::runtime_error("pycvc.nav_composite_occupancy: output alloc failed");
    }
    const float *lo = static_cast<const float *>(PyArray_DATA(la));
    std::uint8_t *od =
        static_cast<std::uint8_t *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(occ)));
    Py_BEGIN_ALLOW_THREADS cvc::nav::composite_occupancy(lo, H, W, pol, p_thresh, band, dyn, t_now,
                                                         ttl_s, od);
    Py_END_ALLOW_THREADS Py_DECREF(la);
    Py_XDECREF(da);
    return occ;
  }

  // Load a `.cvcnav` policy from `path` and forward `feats` (N,in) float32 ->
  // coeffs (N,out) float32. Reloads per call (a utility / the parity test uses it;
  // a long-lived C++ host holds the coef_mlp object). Float-equivalent to
  // CoefMLP.forward; GIL released across the compute.
  PyObject *nav_coef_mlp_forward(const char *path, PyObject *feats, int num_threads = 0) {
    PyArrayObject *fa = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(feats, NPY_FLOAT, 2, 2, NPY_ARRAY_C_CONTIGUOUS));
    if (!fa)
      throw std::invalid_argument("pycvc.nav_coef_mlp_forward: feats must be (N,in) float32");
    cvc::nav::coef_mlp model = cvc::nav::coef_mlp::load(path); // throws on a bad/stale file
    const int N = static_cast<int>(PyArray_DIM(fa, 0));
    const int in = static_cast<int>(PyArray_DIM(fa, 1));
    if (in != model.in_features()) {
      Py_DECREF(fa);
      throw std::invalid_argument("pycvc.nav_coef_mlp_forward: feats width != model in_features");
    }
    npy_intp dims[2] = {N, model.out_features()};
    PyObject *out = PyArray_SimpleNew(2, dims, NPY_FLOAT);
    if (!out) {
      Py_DECREF(fa);
      throw std::runtime_error("pycvc.nav_coef_mlp_forward: output alloc failed");
    }
    const float *fd = static_cast<const float *>(PyArray_DATA(fa));
    float *od = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(out)));
    Py_BEGIN_ALLOW_THREADS model.forward(fd, N, od, num_threads);
    Py_END_ALLOW_THREADS Py_DECREF(fa);
    return out;
  }

  // Coefficient-net features. field (M,3,H,W) f32, on/goal (N,2) f32 normalized,
  // map_id (N,) i32 or None. Returns feat (N,5) f32. Float-equivalent to
  // sdf_nav.coef_feats; GIL released across the compute.
  PyObject *nav_coef_feats(PyObject *field, PyObject *on, PyObject *goal, PyObject *map_id,
                           double min_x, double min_y, double max_x, double max_y, double cx,
                           double cy, double scale, int num_threads = 0) {
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_coef_feats: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *fa = take(field, NPY_FLOAT, 4);
    PyArrayObject *oa = take(on, NPY_FLOAT, 2);
    PyArrayObject *ga = take(goal, NPY_FLOAT, 2);
    const int M = static_cast<int>(PyArray_DIM(fa, 0));
    const int N = static_cast<int>(PyArray_DIM(oa, 0));
    if (PyArray_DIM(fa, 1) != 3 || PyArray_DIM(oa, 1) != 2 || PyArray_DIM(ga, 0) != N ||
        PyArray_DIM(ga, 1) != 2)
      fail("pycvc.nav_coef_feats: shapes must be field(M,3,H,W) on(N,2) goal(N,2)");
    const int *mid = nullptr;
    if (map_id && map_id != Py_None) {
      PyArrayObject *ma = take(map_id, NPY_INT32, 1);
      if (PyArray_DIM(ma, 0) != N)
        fail("pycvc.nav_coef_feats: map_id must be (N,)");
      const std::int32_t *m = static_cast<const std::int32_t *>(PyArray_DATA(ma));
      for (int i = 0; i < N; ++i)
        if (m[i] < 0 || m[i] >= M)
          fail("pycvc.nav_coef_feats: map_id has an out-of-range plane index");
      mid = m;
    }
    npy_intp dims[2] = {N, 5};
    PyObject *feat = PyArray_SimpleNew(2, dims, NPY_FLOAT);
    if (!feat)
      fail("pycvc.nav_coef_feats: output alloc failed");
    cvc::nav::field_stack fs;
    fs.data = static_cast<const float *>(PyArray_DATA(fa));
    fs.M = M;
    fs.H = static_cast<int>(PyArray_DIM(fa, 2));
    fs.W = static_cast<int>(PyArray_DIM(fa, 3));
    fs.mnx = min_x;
    fs.mny = min_y;
    fs.mxx = max_x;
    fs.mxy = max_y;
    fs.cx = cx;
    fs.cy = cy;
    fs.S = scale;
    const float *ond = static_cast<const float *>(PyArray_DATA(oa));
    const float *gd = static_cast<const float *>(PyArray_DATA(ga));
    float *fo = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(feat)));
    Py_BEGIN_ALLOW_THREADS cvc::nav::coef_feats(fs, ond, gd, N, mid, fo, num_threads);
    Py_END_ALLOW_THREADS for (PyArrayObject *h : hold) Py_DECREF(h);
    return feat;
  }

  // One bicycle drive tick (nsub substeps). Returns fresh (o (N,2), th (N,), sp
  // (N,), minclr (N,)) f32; inputs are not mutated. Float-equivalent to
  // sdf_nav.bicycle_rollout(steps=1). GIL released across the compute.
  PyObject *nav_bicycle_rollout(PyObject *field, PyObject *on, PyObject *th, PyObject *sp,
                                PyObject *goal, PyObject *al, PyObject *be, PyObject *ga,
                                PyObject *map_id, double min_x, double min_y, double max_x,
                                double max_y, double cx, double cy, double scale, double rr,
                                double d_hat, double dt, double vmax, double L, double delta_max,
                                double a_max, double a_lat_max, double k_steer, int nsub,
                                int allow_reverse, int num_threads = 0,
                                PyObject *body_offsets = nullptr, double body_rr = 0.0,
                                double body_gain = 1.0, double track_width = 0.0,
                                PyObject *grip = nullptr) {
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_bicycle_rollout: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *fa = take(field, NPY_FLOAT, 4);
    PyArrayObject *oa = take(on, NPY_FLOAT, 2);
    PyArrayObject *ta = take(th, NPY_FLOAT, 1);
    PyArrayObject *sa = take(sp, NPY_FLOAT, 1);
    PyArrayObject *gla = take(goal, NPY_FLOAT, 2);
    PyArrayObject *aa = take(al, NPY_FLOAT, 1);
    PyArrayObject *ba = take(be, NPY_FLOAT, 1);
    PyArrayObject *gaa = take(ga, NPY_FLOAT, 1);
    const int M = static_cast<int>(PyArray_DIM(fa, 0));
    const int N = static_cast<int>(PyArray_DIM(oa, 0));
    if (PyArray_DIM(oa, 1) != 2 || PyArray_DIM(ta, 0) != N || PyArray_DIM(sa, 0) != N ||
        PyArray_DIM(gla, 0) != N || PyArray_DIM(gla, 1) != 2 || PyArray_DIM(aa, 0) != N ||
        PyArray_DIM(ba, 0) != N || PyArray_DIM(gaa, 0) != N)
      fail("pycvc.nav_bicycle_rollout: pose / coeff arrays must all be length N");
    const int *mid = nullptr;
    if (map_id && map_id != Py_None) {
      PyArrayObject *ma = take(map_id, NPY_INT32, 1);
      if (PyArray_DIM(ma, 0) != N)
        fail("pycvc.nav_bicycle_rollout: map_id must be (N,)");
      const std::int32_t *m = static_cast<const std::int32_t *>(PyArray_DATA(ma));
      for (int i = 0; i < N; ++i)
        if (m[i] < 0 || m[i] >= M)
          fail("pycvc.nav_bicycle_rollout: map_id has an out-of-range plane index");
      mid = m;
    }
    // Fresh output copies (mutated in place); inputs untouched.
    npy_intp d2[2] = {N, 2}, d1 = N;
    PyObject *oo = PyArray_SimpleNew(2, d2, NPY_FLOAT);
    PyObject *to = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *so = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *mc = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    if (!oo || !to || !so || !mc) {
      Py_XDECREF(oo);
      Py_XDECREF(to);
      Py_XDECREF(so);
      Py_XDECREF(mc);
      fail("pycvc.nav_bicycle_rollout: output alloc failed");
    }
    float *ood = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(oo)));
    float *tod = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(to)));
    float *sod = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(so)));
    float *mcd = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(mc)));
    std::memcpy(ood, PyArray_DATA(oa), sizeof(float) * 2 * N);
    std::memcpy(tod, PyArray_DATA(ta), sizeof(float) * N);
    std::memcpy(sod, PyArray_DATA(sa), sizeof(float) * N);

    cvc::nav::field_stack fs;
    fs.data = static_cast<const float *>(PyArray_DATA(fa));
    fs.M = M;
    fs.H = static_cast<int>(PyArray_DIM(fa, 2));
    fs.W = static_cast<int>(PyArray_DIM(fa, 3));
    fs.mnx = min_x;
    fs.mny = min_y;
    fs.mxx = max_x;
    fs.mxy = max_y;
    fs.cx = cx;
    fs.cy = cy;
    fs.S = scale;
    cvc::nav::veh_params v;
    v.rr = static_cast<float>(rr);
    v.d_hat = static_cast<float>(d_hat);
    v.dt = static_cast<float>(dt);
    v.vmax = static_cast<float>(vmax);
    v.L = static_cast<float>(L);
    v.delta_max = static_cast<float>(delta_max);
    v.a_max = static_cast<float>(a_max);
    v.a_lat_max = static_cast<float>(a_lat_max);
    v.k_steer = static_cast<float>(k_steer);
    v.nsub = nsub;
    v.allow_reverse = allow_reverse != 0;
    // Optional vehicle refinements; absent (None / 0) leaves the legacy drive
    // bit-for-bit. The arrays are borrowed for the call, kept alive by `hold`.
    v.body_rr = static_cast<float>(body_rr);
    v.body_gain = static_cast<float>(body_gain);
    v.track_width = static_cast<float>(track_width);
    if (body_offsets && body_offsets != Py_None) {
      PyArrayObject *boa = take(body_offsets, NPY_FLOAT, 1);
      v.body_offsets = static_cast<const float *>(PyArray_DATA(boa));
      v.n_body = static_cast<int>(PyArray_DIM(boa, 0));
      if (v.n_body > 0 && !(v.body_rr > 0.0f))
        fail("nav_bicycle_rollout: body_offsets needs a positive body_rr");
    }
    cvc::nav::friction_field gf;
    if (grip && grip != Py_None) {
      // The grip raster shares the FIELD's world frame — same bounds, center and
      // scale. Anything else would need its own seven constants on an already
      // long signature, and every caller builds both from one scenario anyway.
      PyArrayObject *gpa = take(grip, NPY_FLOAT, 2);
      gf.data = static_cast<const float *>(PyArray_DATA(gpa));
      gf.M = 1;
      gf.H = static_cast<int>(PyArray_DIM(gpa, 0));
      gf.W = static_cast<int>(PyArray_DIM(gpa, 1));
      gf.mnx = min_x;
      gf.mny = min_y;
      gf.mxx = max_x;
      gf.mxy = max_y;
      gf.cx = cx;
      gf.cy = cy;
      gf.S = scale;
      v.grip = &gf;
    }
    const float *gld = static_cast<const float *>(PyArray_DATA(gla));
    const float *ald = static_cast<const float *>(PyArray_DATA(aa));
    const float *bed = static_cast<const float *>(PyArray_DATA(ba));
    const float *gad = static_cast<const float *>(PyArray_DATA(gaa));
    Py_BEGIN_ALLOW_THREADS cvc::nav::bicycle_rollout(fs, ood, tod, sod, gld, ald, bed, gad, N, mid,
                                                     v, mcd, num_threads);
    Py_END_ALLOW_THREADS for (PyArrayObject *h : hold) Py_DECREF(h);
    PyObject *tup = PyTuple_Pack(4, oo, to, so, mc);
    Py_DECREF(oo);
    Py_DECREF(to);
    Py_DECREF(so);
    Py_DECREF(mc);
    return tup;
  }

  // Carrot FSM (swarm.py._plan_carrot). The read-only pose/sample come in as
  // (N,2)/(N,) f32; the FSM state columns are borrowed writable and mutated IN
  // PLACE (stall/mode/hist_count i32, turn/dhit/best/wall_entry/pos_hist f32,
  // we_valid bool, sp f32); tracking/parked/active are read-only bool. Returns
  // carrot (N,2) f32.
  // ── sim_world: the pure-C++ reactive swarm runtime ──────────────────────────
  // Wrapped as an opaque PyCapsule handle (the object owns beliefs/field/policy/
  // columns); create -> step -> snapshot, with live retarget.

  static constexpr const char *kSimWorldCapsule = "cvc.nav.sim_world";

  static void sim_world_capsule_dtor(PyObject *cap) {
    auto *sw = static_cast<cvc::nav::sim_world *>(PyCapsule_GetPointer(cap, kSimWorldCapsule));
    delete sw;
    // The plant set on it (pycvc_physics.i's nav_sim_world_set_plant), released after the
    // world that borrowed it.
    Py_XDECREF(static_cast<PyObject *>(PyCapsule_GetContext(cap)));
  }

  static cvc::nav::sim_world *sim_world_from(PyObject *cap) {
    if (!cap || !PyCapsule_CheckExact(cap))
      throw std::invalid_argument("pycvc.nav_sim_world_*: not a sim_world handle");
    auto *sw = static_cast<cvc::nav::sim_world *>(PyCapsule_GetPointer(cap, kSimWorldCapsule));
    if (!sw)
      throw std::invalid_argument("pycvc.nav_sim_world_*: null / already-destroyed handle");
    return sw;
  }

  PyObject *nav_sim_world_create(PyObject *truth, PyObject *prior_occ, const char *weights_path,
                                 PyObject *on, PyObject *goal, PyObject *color, int rows, int cols,
                                 double min_x, double min_y, double max_x, double max_y, double cx,
                                 double cy, double scale, double range_m, int n_rays,
                                 double fov_rad, double rr, double d_hat, double dt, double vmax,
                                 double L, double delta_max, double a_max, double a_lat_max,
                                 double k_steer, int nsub, int allow_reverse, double reach_tol,
                                 int sense_every, int freeze_sense, double l_occ, double l_free,
                                 double l_clamp, int optimistic, double p_thresh, double band,
                                 double ttl_s, PyObject *map_id = nullptr, int n_planes = 1) {
    // map_id (optional, (N,) ints each in [0, n_planes)) puts each agent in its own belief
    // plane: one per agent is the fog-of-war twin, one per group a clustered fleet. Omitted:
    // one shared plane.
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_sim_world_create: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *tr = take(truth, NPY_UINT8, 2);
    PyArrayObject *pr = take(prior_occ, NPY_UINT8, 2);
    PyArrayObject *oa = take(on, NPY_FLOAT, 2);
    PyArrayObject *ga = take(goal, NPY_FLOAT, 2);
    PyArrayObject *ca = take(color, NPY_FLOAT, 2);
    const int N = static_cast<int>(PyArray_DIM(oa, 0));
    if (PyArray_DIM(tr, 0) != rows || PyArray_DIM(tr, 1) != cols || PyArray_DIM(pr, 0) != rows ||
        PyArray_DIM(pr, 1) != cols || PyArray_DIM(ga, 0) != N || PyArray_DIM(ca, 0) != N)
      fail("pycvc.nav_sim_world_create: truth/prior (rows,cols), on/goal/color (N,.) mismatch");

    // An empty path: the built-in default policy (coef_mlp::default_biased), as the C++ tests
    // and from_occupancy use.
    cvc::nav::coef_mlp model = (weights_path && *weights_path)
                                   ? cvc::nav::coef_mlp::load(weights_path) // throws on bad/stale
                                   : cvc::nav::coef_mlp::default_biased();

    cvc::nav::sim_world::config cfg;
    cfg.rows = rows;
    cfg.cols = cols;
    cfg.min_x = min_x;
    cfg.min_y = min_y;
    cfg.max_x = max_x;
    cfg.max_y = max_y;
    cfg.cx = cx;
    cfg.cy = cy;
    cfg.scale = scale;
    cfg.range_m = range_m;
    cfg.n_rays = n_rays;
    cfg.fov_rad = fov_rad;
    cfg.veh.rr = static_cast<float>(rr);
    cfg.veh.d_hat = static_cast<float>(d_hat);
    cfg.veh.dt = static_cast<float>(dt);
    cfg.veh.vmax = static_cast<float>(vmax);
    cfg.veh.L = static_cast<float>(L);
    cfg.veh.delta_max = static_cast<float>(delta_max);
    cfg.veh.a_max = static_cast<float>(a_max);
    cfg.veh.a_lat_max = static_cast<float>(a_lat_max);
    cfg.veh.k_steer = static_cast<float>(k_steer);
    cfg.veh.nsub = nsub;
    cfg.veh.allow_reverse = allow_reverse != 0;
    cfg.reach_tol = static_cast<float>(reach_tol);
    cfg.sense_every = sense_every;
    cfg.freeze_sense = freeze_sense != 0;
    cfg.l_occ = l_occ;
    cfg.l_free = l_free;
    cfg.l_clamp = l_clamp;
    cfg.optimistic = optimistic != 0;
    cfg.p_thresh = p_thresh;
    cfg.band = band;
    cfg.ttl_s = ttl_s;

    const int *mid = nullptr;
    if (map_id && map_id != Py_None) {
      PyArrayObject *ma = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(map_id, NPY_INT32, 1, 1, NPY_ARRAY_C_CONTIGUOUS | NPY_ARRAY_FORCECAST));
      if (!ma) {
        PyErr_Clear();
        fail("pycvc.nav_sim_world_create: map_id is an (N,) array of plane ids");
      }
      hold.push_back(ma);
      if (PyArray_DIM(ma, 0) != N || n_planes < 1)
        fail("pycvc.nav_sim_world_create: map_id must hold N ids, and n_planes be >= 1");
      mid = static_cast<const int *>(PyArray_DATA(ma));
      for (int i = 0; i < N; ++i)
        if (mid[i] < 0 || mid[i] >= n_planes)
          fail("pycvc.nav_sim_world_create: a map_id is outside [0, n_planes)");
    }

    cvc::nav::sim_world *sw = nullptr;
    try {
      sw = new cvc::nav::sim_world(cfg, static_cast<const std::uint8_t *>(PyArray_DATA(tr)),
                                   static_cast<const std::uint8_t *>(PyArray_DATA(pr)),
                                   std::move(model), static_cast<const float *>(PyArray_DATA(oa)),
                                   static_cast<const float *>(PyArray_DATA(ga)),
                                   static_cast<const float *>(PyArray_DATA(ca)), N, mid,
                                   mid ? n_planes : 1);
    } catch (...) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw;
    }
    for (PyArrayObject *h : hold)
      Py_DECREF(h);
    return PyCapsule_New(sw, kSimWorldCapsule, sim_world_capsule_dtor);
  }

  PyObject *nav_sim_world_step(PyObject *handle, int num_threads = 0) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    Py_BEGIN_ALLOW_THREADS sw->step(num_threads);
    Py_END_ALLOW_THREADS Py_RETURN_NONE;
  }

  // Returns (pos (N,2) f32 world, heading (N,) f32, speed (N,) f32, mode (N,) i32,
  // reached (N,) bool).
  PyObject *nav_sim_world_snapshot(PyObject *handle) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    const int N = sw->size();
    npy_intp d2[2] = {N, 2}, d1 = N;
    PyObject *pos = PyArray_SimpleNew(2, d2, NPY_FLOAT);
    PyObject *hd = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *sp = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *md = PyArray_SimpleNew(1, &d1, NPY_INT32);
    PyObject *rc = PyArray_SimpleNew(1, &d1, NPY_BOOL);
    if (!pos || !hd || !sp || !md || !rc) {
      Py_XDECREF(pos);
      Py_XDECREF(hd);
      Py_XDECREF(sp);
      Py_XDECREF(md);
      Py_XDECREF(rc);
      throw std::runtime_error("pycvc.nav_sim_world_snapshot: alloc failed");
    }
    sw->snapshot(static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(pos))),
                 static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(hd))),
                 static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(sp))),
                 static_cast<int *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(md))),
                 static_cast<std::uint8_t *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(rc))));
    PyObject *tup = PyTuple_Pack(5, pos, hd, sp, md, rc);
    Py_DECREF(pos);
    Py_DECREF(hd);
    Py_DECREF(sp);
    Py_DECREF(md);
    Py_DECREF(rc);
    return tup;
  }

  PyObject *nav_sim_world_retarget(PyObject *handle, int i, double gx_n, double gy_n) {
    sim_world_from(handle)->retarget(i, static_cast<float>(gx_n), static_cast<float>(gy_n));
    Py_RETURN_NONE;
  }

  // The caller's commands for the next nav_sim_world_step only, in place of the navigator's
  // (sim_world::override_command): steer (N,) bicycle angles (rad, + left) and accel (N,)
  // accelerations along the heading, normalized / s^2 (m/s^2 times the world's scale). A NaN in
  // either array leaves that agent to the navigator for the step. On nav's kinematic bicycle the
  // agent integrates the command; on a plant (nav_sim_world_set_plant) it is the plant's command.
  // Either way the steer is held to the lock and the acceleration to the agent's top speed (and,
  // with the risk governor, its cap). Returns how many agents took a command.
  int nav_sim_world_override(PyObject *handle, PyObject *steer, PyObject *accel) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    const int N = sw->size();
    PyArrayObject *s = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(steer, NPY_DOUBLE, 1, 1, NPY_ARRAY_C_CONTIGUOUS));
    if (!s)
      throw std::invalid_argument("pycvc.nav_sim_world_override: steer must be an (N,) array");
    PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(accel, NPY_DOUBLE, 1, 1, NPY_ARRAY_C_CONTIGUOUS));
    if (!a) {
      Py_DECREF(s);
      throw std::invalid_argument("pycvc.nav_sim_world_override: accel must be an (N,) array");
    }
    if (PyArray_DIM(s, 0) != N || PyArray_DIM(a, 0) != N) {
      Py_DECREF(s);
      Py_DECREF(a);
      throw std::invalid_argument(
          "pycvc.nav_sim_world_override: steer and accel must hold one value per agent");
    }
    const double *sv = static_cast<const double *>(PyArray_DATA(s));
    const double *av = static_cast<const double *>(PyArray_DATA(a));
    int taken = 0;
    for (int i = 0; i < N; ++i) {
      if (std::isnan(sv[i]) || std::isnan(av[i]))
        continue;
      sw->override_command(i, static_cast<float>(sv[i]), static_cast<float>(av[i]));
      ++taken;
    }
    Py_DECREF(s);
    Py_DECREF(a);
    return taken;
  }

  // Put agent i at (x_n, y_n) (normalized) with a heading (rad) and a speed (normalized / s), on
  // nav's kinematic bicycle (sim_world::set_pose). A plant owns its vehicles' poses: with one set
  // this does nothing and returns False, so place the agents first and set the plant after (it
  // attaches each vehicle at its agent's pose). An index out of range is an error.
  bool nav_sim_world_set_pose(PyObject *handle, int i, double x_n, double y_n, double heading,
                              double speed = 0.0) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    if (i < 0 || i >= sw->size())
      throw std::invalid_argument("pycvc.nav_sim_world_set_pose: no such agent");
    return sw->set_pose(i, static_cast<float>(x_n), static_cast<float>(y_n),
                        static_cast<float>(heading), static_cast<float>(speed));
  }

  // ── agents at run time, their identity and a policy each ────────────────────────
  // sim_world::add_agent / remove_agent: an agent's id stays its own for its life and is never
  // reused (the created world's are 1..N); an index is a position, and drops by one past a
  // removed agent. Neither works while nav_stats is armed. With a plant set (both of pycvc's
  // plants take vehicles at run time), the plant adds and drops the agents' vehicles.

  // Add an agent from (x_n, y_n) to (goal_x_n, goal_y_n) (normalized) and return its id. heading
  // (rad; None faces the goal), speed (normalized / s; with a plant it starts at rest), color and
  // color2 ((r, g, b) in [0, 1]), plane (its belief plane), team, priority and name as
  // sim_world::agent_spec; own_plane gives it a new belief plane of its own (seeded from the
  // prior map) in place of `plane`, and vehicle picks which of the plant's vehicles it drives
  // (-1: the one its index would get at attach).
  PyObject *nav_sim_world_add_agent(PyObject *handle, double x_n, double y_n, double goal_x_n,
                                    double goal_y_n, PyObject *heading = nullptr,
                                    double speed = 0.0, PyObject *color = nullptr,
                                    PyObject *color2 = nullptr, int plane = 0, int team = 0,
                                    double priority = 0.0, const char *name = "",
                                    bool own_plane = false, int vehicle = -1) {
    const char *who = "pycvc.nav_sim_world_add_agent";
    cvc::nav::sim_world *sw = sim_world_from(handle);
    cvc::nav::sim_world::agent_spec a;
    a.x = static_cast<float>(x_n);
    a.y = static_cast<float>(y_n);
    a.goal_x = static_cast<float>(goal_x_n);
    a.goal_y = static_cast<float>(goal_y_n);
    if (heading && heading != Py_None) {
      a.heading = static_cast<float>(PyFloat_AsDouble(heading));
      if (PyErr_Occurred()) {
        PyErr_Clear();
        throw std::invalid_argument(std::string(who) + ": heading is a number or None");
      }
    }
    a.speed = static_cast<float>(speed);
    if (color && color != Py_None)
      pycvc_nav_agents::rgb_from(color, a.color, who);
    if (color2 && color2 != Py_None)
      pycvc_nav_agents::rgb_from(color2, a.color2, who);
    else
      std::copy(a.color, a.color + 3, a.color2);
    a.plane = plane;
    a.team = team;
    a.priority = static_cast<float>(priority);
    a.name = name ? name : "";
    a.own_plane = own_plane;
    a.vehicle = vehicle;
    return PyLong_FromUnsignedLongLong(sw->add_agent(a));
  }

  // A new belief plane, returning its index: seeded from the prior map, or (copy_of >= 0) a copy
  // of what that plane knows (sim_world::add_plane). An agent joins it by add_agent's plane.
  int nav_sim_world_add_plane(PyObject *handle, int copy_of = -1) {
    return sim_world_from(handle)->add_plane(copy_of);
  }

  // Remove belief plane m, which no agent may be in; later planes and their agents' plane ids
  // move down one (sim_world::remove_plane). remove_agent drops a plane its agent was alone in.
  void nav_sim_world_remove_plane(PyObject *handle, int m) {
    sim_world_from(handle)->remove_plane(m);
  }

  // Remove the agent with this id; False if there is none.
  bool nav_sim_world_remove_agent(PyObject *handle, unsigned long long id) {
    return sim_world_from(handle)->remove_agent(id);
  }

  // The agents' ids in index order, (N,) uint64.
  PyObject *nav_sim_world_ids(PyObject *handle) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    npy_intp d = sw->size();
    PyObject *out = PyArray_SimpleNew(1, &d, NPY_UINT64);
    if (!out)
      throw std::runtime_error("pycvc.nav_sim_world_ids: alloc failed");
    if (d > 0)
      std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(out)), sw->ids(),
                  static_cast<std::size_t>(d) * sizeof(std::uint64_t));
    return out;
  }

  // The index of the agent with this id, or -1.
  int nav_sim_world_index_of(PyObject *handle, unsigned long long id) {
    return sim_world_from(handle)->index_of(id);
  }

  void nav_sim_world_set_name(PyObject *handle, int i, const char *name) {
    sim_world_from(handle)->set_name(i, name ? name : "");
  }

  // Agent i's team (a convoy for yielding, a label for spawn rules).
  void nav_sim_world_set_team(PyObject *handle, int i, int team) {
    sim_world_from(handle)->set_team(i, team);
  }

  // Agent i's primary and secondary colours ((r, g, b) in [0, 1]); None keeps one.
  void nav_sim_world_set_colors(PyObject *handle, int i, PyObject *color = nullptr,
                                PyObject *color2 = nullptr) {
    const char *who = "pycvc.nav_sim_world_set_colors";
    float p[3], s[3];
    const bool hp = color && color != Py_None, hs = color2 && color2 != Py_None;
    if (hp)
      pycvc_nav_agents::rgb_from(color, p, who);
    if (hs)
      pycvc_nav_agents::rgb_from(color2, s, who);
    sim_world_from(handle)->set_colors(i, hp ? p : nullptr, hs ? s : nullptr);
  }

  // One of agent i's metadata keys (the user's own; nothing reads it); an empty value removes it.
  void nav_sim_world_set_metadata(PyObject *handle, int i, const char *key, const char *value) {
    sim_world_from(handle)->set_metadata(i, key ? key : "", value ? value : "");
  }

  // Agent i's identity: {"id", "index", "name", "team", "color", "color2", "metadata",
  // "policy"} (the policy as its key: "" for the world's own, "default" or "sha256:<hex>").
  PyObject *nav_sim_world_identity(PyObject *handle, int i) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    float p[3], s[3];
    sw->colors(i, p, s); // throws for an index out of range
    PyObject *d = PyDict_New();
    auto put = [&](const char *k, PyObject *v) {
      PyDict_SetItemString(d, k, v);
      Py_DECREF(v);
    };
    put("id", PyLong_FromUnsignedLongLong(sw->id_of(i)));
    put("index", PyLong_FromLong(i));
    put("name", PyUnicode_FromString(sw->name(i).c_str()));
    put("team", PyLong_FromLong(sw->team(i)));
    put("color", Py_BuildValue("(ddd)", p[0], p[1], p[2]));
    put("color2", Py_BuildValue("(ddd)", s[0], s[1], s[2]));
    PyObject *meta = PyDict_New();
    for (const auto &kv : sw->metadata(i)) {
      PyObject *v = PyUnicode_FromString(kv.second.c_str());
      PyDict_SetItemString(meta, kv.first.c_str(), v);
      Py_DECREF(v);
    }
    put("metadata", meta);
    put("policy", PyUnicode_FromString(sw->policy_key(sw->policy_of(i)).c_str()));
    return d;
  }

  // ── nav@1's policies: loaded once per content hash (cvc::nav::policy_library) ────
  static constexpr const char *kPolicyLibraryCapsule = "cvc.nav.policy_library";

  static void policy_library_capsule_dtor(PyObject *cap) {
    delete static_cast<cvc::nav::policy_library *>(
        PyCapsule_GetPointer(cap, kPolicyLibraryCapsule));
  }

  static cvc::nav::policy_library *policy_library_from(PyObject *cap) {
    if (!cap || !PyCapsule_CheckExact(cap))
      throw std::invalid_argument("pycvc.nav_policy_library_*: not a policy_library handle");
    auto *lib = static_cast<cvc::nav::policy_library *>(
        PyCapsule_GetPointer(cap, kPolicyLibraryCapsule));
    if (!lib)
      throw std::invalid_argument("pycvc.nav_policy_library_*: null handle");
    return lib;
  }

  // A library of nav@1 policies. Worlds share one, so a policy any of them names is loaded once.
  PyObject *nav_policy_library_create() {
    return PyCapsule_New(new cvc::nav::policy_library(), kPolicyLibraryCapsule,
                         policy_library_capsule_dtor);
  }

  int nav_policy_library_size(PyObject *library) {
    return static_cast<int>(policy_library_from(library)->size());
  }

  // Drive agent i by the nav@1 policy (uri, sha256) names, loaded through `library`: a .cvcnav by
  // path or file:// URI, checked against its SHA-256 when one is given; uri "" for the default
  // policy. Returns the policy's key ("default" or "sha256:<hex>"); agents given the same key
  // share one copy.
  PyObject *nav_sim_world_set_policy(PyObject *handle, int i, PyObject *library,
                                     const char *uri = "", const char *sha256 = "") {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    const cvc::nav::policy_library::entry e =
        policy_library_from(library)->get({uri ? uri : "", sha256 ? sha256 : ""});
    sw->set_policy(i, e.model, e.key);
    return PyUnicode_FromString(e.key.c_str());
  }

  // Back to the world's own policy (policy 0).
  void nav_sim_world_reset_policy(PyObject *handle, int i) {
    sim_world_from(handle)->reset_policy(i);
  }

  // Agent i's policy index (0: the world's own), how many policies are in use, and policy p's key.
  int nav_sim_world_policy_of(PyObject *handle, int i) {
    return sim_world_from(handle)->policy_of(i);
  }

  int nav_sim_world_policy_count(PyObject *handle) {
    return sim_world_from(handle)->policy_count();
  }

  PyObject *nav_sim_world_policy_key(PyObject *handle, int p) {
    return PyUnicode_FromString(sim_world_from(handle)->policy_key(p).c_str());
  }

  // ── the drive telemetry of the last tick (sim_world::drive_telemetry_data) ──────
  // Off by default; turn it on before the step()s to read (the world steps bit for bit the same
  // either way). nav_sim_world_drive_telemetry returns the last captured tick as a dict of (N,)
  // arrays named as drive_telemetry's fields (as nav_drive_step_material_cuda's telemetry), with
  // the tick's books against U_nav that only a world fills: potential_end, projection_work and
  // context_work (zero on the first captured tick). None while capture is off; from turning it on
  // until the first captured step() the arrays hold drive_telemetry's defaults.
  PyObject *nav_sim_world_set_capture_drive_telemetry(PyObject *handle, int on) {
    sim_world_from(handle)->set_capture_drive_telemetry(on != 0);
    Py_RETURN_NONE;
  }

  PyObject *nav_sim_world_drive_telemetry(PyObject *handle) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    const cvc::nav::drive_telemetry *tel = sw->drive_telemetry_data();
    if (!tel)
      Py_RETURN_NONE;
    return pycvc_telemetry::to_dict(tel, sw->size());
  }

  // ── the risk governor (sim_world::set_risk_governor) ────────────────────────────
  // From the next step: the material's (and the terrain's) risk caps each agent's speed, down to
  // vmin at risk 1, with `probes` points out to `lookahead` ahead slowing it before it gets there
  // (speeds and look-ahead normalized). The material's forces alone do not slow an agent at its top
  // speed that drives square at a hazard; this does. A bad argument raises RuntimeError.
  PyObject *nav_sim_world_set_risk_governor(PyObject *handle, int on, double vmin = 0.0,
                                            double onset = 0.3, double lookahead = 0.0,
                                            int probes = 3) {
    sim_world_from(handle)->set_risk_governor(on != 0, static_cast<float>(vmin),
                                              static_cast<float>(onset),
                                              static_cast<float>(lookahead), probes);
    Py_RETURN_NONE;
  }

  PyObject *nav_sim_world_risk_governor(PyObject *handle) {
    return PyBool_FromLong(sim_world_from(handle)->risk_governor() ? 1 : 0);
  }

  // ── base nav_stats on the sim_world (internal collector) ────────────────────
  // Arm the world's own base nav_stats_collector. Captures the CURRENT pose as the
  // episode start, so CALL RIGHT AFTER create (before the first step). contact_r is the
  // pairwise-contact threshold in WORLD metres (0 = off). No GIL release (cheap: sizes
  // buffers + one snapshot), so the SWIG->Python throw path is safe.
  PyObject *nav_sim_world_begin_nav_stats(PyObject *handle, double speed_eps_mps = 0.10,
                                          double turn_event_rad = 0.20, double clear_safety_m = 2.0,
                                          double contact_r = 0.0, double time_budget_s = 0.0,
                                          double eta_multiple = 0.0, double speed_ref_mps = 0.0,
                                          double fuel_budget = 0.0, const char *scene_id = "",
                                          unsigned seed = 0, const char *checkpoint = "") {
    cvc::nav::sim_world *sw = sim_world_from(handle);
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
    sw->begin_nav_stats(p, b, scene_id ? scene_id : "", seed, checkpoint ? checkpoint : "");
    Py_RETURN_NONE;
  }

  // Finish the internal collector -> the base episode record as a JSON string
  // (episode_nav_stats::to_json; Python does json.loads). Throws (SWIG -> Python) if
  // never armed. Owner-thread only. No GIL release, so the throw is safe.
  PyObject *nav_sim_world_nav_stats(PyObject *handle) {
    const std::string j = sim_world_from(handle)->nav_stats().to_json();
    return PyUnicode_FromStringAndSize(j.data(), static_cast<Py_ssize_t>(j.size()));
  }

  // ── material on the sim_world (P2b) ─────────────────────────────────────────
  // risk/hard are [planes,H,W] (planes==1 shared; >1 one plane per belief group,
  // keyed per agent by the SAME map_id as belief). The material_config is passed
  // as scalars, matching the sim_world_create style.
  PyObject *nav_sim_world_set_material(PyObject *handle, PyObject *risk, PyObject *hard, int planes,
                                       double lam_soft, double lam_hard, double k_sharp,
                                       double d_hat_m, double sigma, int gate_enabled,
                                       int primitive_count, int horizon_cells, double hard_margin_m,
                                       double improvement_margin, double material_trigger,
                                       double progress_slack_cells) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    if (planes < 1)
      throw std::invalid_argument("pycvc.nav_sim_world_set_material: planes must be >= 1");
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, 1, 3, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_sim_world_set_material: risk/hard had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *r = take(risk, NPY_FLOAT);
    PyArrayObject *h = take(hard, NPY_UINT8);
    const npy_intp want =
        static_cast<npy_intp>(planes) * sw->rows() * sw->cols();
    if (PyArray_SIZE(r) != want || PyArray_SIZE(h) != want)
      fail("pycvc.nav_sim_world_set_material: risk/hard must hold planes*rows*cols elements");
    cvc::nav::material_config mc;
    mc.lam_soft = static_cast<float>(lam_soft);
    mc.lam_hard = static_cast<float>(lam_hard);
    mc.k_sharp = static_cast<float>(k_sharp);
    mc.d_hat_m = static_cast<float>(d_hat_m);
    mc.sigma = sigma;
    mc.gate_enabled = gate_enabled != 0;
    mc.gate.primitive_count = primitive_count;
    mc.gate.horizon_cells = horizon_cells;
    mc.gate.hard_margin_m = hard_margin_m;
    mc.gate.improvement_margin = improvement_margin;
    mc.gate.material_trigger = material_trigger;
    mc.gate.progress_slack_cells = progress_slack_cells;
    // sim_world::set_material throws when any agent's map_id >= planes (each agent
    // indexes its material plane by its BELIEF plane id). A C++ throw crossing
    // Py_BEGIN_ALLOW_THREADS leaves the GIL unrestored and takes the interpreter
    // down, so validate the precondition HERE, before the release — the house rule
    // for every throwing kernel in this file.
    if (planes > 1) {
      const int *mid = sw->agent_planes();
      for (int i = 0, n = sw->size(); i < n; ++i)
        if (mid[i] >= planes)
          fail("pycvc.nav_sim_world_set_material: an agent's map_id is >= planes (each agent "
               "indexes its material plane by its belief plane id)");
    }
    const float *rd = static_cast<const float *>(PyArray_DATA(r));
    const std::uint8_t *hd = static_cast<const std::uint8_t *>(PyArray_DATA(h));
    Py_BEGIN_ALLOW_THREADS sw->set_material(rd, hd, mc, planes);
    Py_END_ALLOW_THREADS for (PyArrayObject *a : hold) Py_DECREF(a);
    Py_RETURN_NONE;
  }

  // Belief (observed) material on the sim_world (sim_world::set_material_belief). risk/hard
  // are ONE (H,W) truth plane; one material + gate plane is kept per belief plane, from what
  // that plane has seen. seen_rule is "raycast" or "disc". Every precondition set_material_belief
  // throws on is checked here first, before the GIL is released.
  PyObject *nav_sim_world_set_material_belief(
      PyObject *handle, PyObject *risk, PyObject *hard, double lam_soft, double lam_hard,
      double k_sharp, double d_hat_m, double sigma, int gate_enabled, int primitive_count,
      int horizon_cells, double hard_margin_m, double improvement_margin, double material_trigger,
      double progress_slack_cells, double unknown_risk, int unknown_hard, int unknown_gate_hard,
      const char *seen_rule, double material_range_m, int material_every = 1) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    const char *who = "pycvc.nav_sim_world_set_material_belief: ";
    cvc::nav::belief_material_params bp;
    bp.unknown_risk = static_cast<float>(unknown_risk);
    if (unknown_hard != 0 && unknown_hard != 1)
      throw std::invalid_argument(std::string(who) + "unknown_hard must be 0 or 1");
    bp.unknown_hard = static_cast<std::uint8_t>(unknown_hard);
    bp.unknown_gate_hard = unknown_gate_hard != 0;
    const std::string rule = seen_rule ? seen_rule : "";
    if (rule == "raycast")
      bp.rule = cvc::nav::seen_rule::raycast;
    else if (rule == "disc")
      bp.rule = cvc::nav::seen_rule::disc;
    else
      throw std::invalid_argument(std::string(who) + "seen_rule must be 'raycast' or 'disc'");
    bp.material_range_m = material_range_m;
    cvc::nav::validate(bp);
    if (sw->current_config().freeze_sense)
      throw std::invalid_argument(std::string(who) + "freeze_sense is on, so nothing is seen");
    if (material_range_m > sw->current_config().range_m)
      throw std::invalid_argument(std::string(who) + "material_range_m exceeds the sense range");
    if (material_every < 1)
      throw std::invalid_argument(std::string(who) + "material_every must be >= 1");
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const std::string &msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, 1, 2, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail(std::string(who) + "risk/hard had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *r = take(risk, NPY_FLOAT);
    PyArrayObject *h = take(hard, NPY_UINT8);
    const npy_intp want = static_cast<npy_intp>(sw->rows()) * sw->cols();
    if (PyArray_SIZE(r) != want || PyArray_SIZE(h) != want)
      fail(std::string(who) + "risk/hard must hold rows*cols elements");
    cvc::nav::material_config mc;
    mc.lam_soft = static_cast<float>(lam_soft);
    mc.lam_hard = static_cast<float>(lam_hard);
    mc.k_sharp = static_cast<float>(k_sharp);
    mc.d_hat_m = static_cast<float>(d_hat_m);
    mc.sigma = sigma;
    mc.gate_enabled = gate_enabled != 0;
    mc.gate.primitive_count = primitive_count;
    mc.gate.horizon_cells = horizon_cells;
    mc.gate.hard_margin_m = hard_margin_m;
    mc.gate.improvement_margin = improvement_margin;
    mc.gate.material_trigger = material_trigger;
    mc.gate.progress_slack_cells = progress_slack_cells;
    const float *rd = static_cast<const float *>(PyArray_DATA(r));
    const std::uint8_t *hd = static_cast<const std::uint8_t *>(PyArray_DATA(h));
    Py_BEGIN_ALLOW_THREADS sw->set_material_belief(rd, hd, mc, bp, material_every);
    Py_END_ALLOW_THREADS for (PyArrayObject *a : hold) Py_DECREF(a);
    Py_RETURN_NONE;
  }

  // Plane m's material seen mask as a fresh (H,W) numpy-bool array; None without belief
  // material or for an out-of-range m.
  PyObject *nav_sim_world_material_seen(PyObject *handle, int m) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    const std::uint8_t *src = sw->material_seen(m);
    if (!src)
      Py_RETURN_NONE;
    npy_intp dims[2] = {sw->rows(), sw->cols()};
    PyObject *arr = PyArray_SimpleNew(2, dims, NPY_BOOL);
    if (!arr)
      throw std::runtime_error("pycvc.nav_sim_world_material_seen: alloc failed");
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(arr)), src,
                static_cast<std::size_t>(dims[0] * dims[1]));
    return arr;
  }

  PyObject *nav_sim_world_clear_material(PyObject *handle) {
    sim_world_from(handle)->clear_material();
    Py_RETURN_NONE;
  }

  // Is material currently attached? The gate-active buffer is only sized inside
  // set_material, so this is the precondition for reading it.
  PyObject *nav_sim_world_has_material(PyObject *handle) {
    return PyBool_FromLong(sim_world_from(handle)->has_material() ? 1 : 0);
  }

  // Belief-plane count M (1 = shared). Agents index their MATERIAL plane by the
  // same map_id as their belief plane, so this is the bound set_material's
  // `planes` argument must satisfy.
  PyObject *nav_sim_world_planes(PyObject *handle) {
    return PyLong_FromLong(sim_world_from(handle)->planes());
  }

  // A copy of belief plane m's planning raster, (rows, cols) uint8: what the agents of that plane
  // currently treat as blocked (sim_world::belief_occ). A route planned on it uses only what the
  // agent knows.
  PyObject *nav_sim_world_belief_occ(PyObject *handle, int m) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    if (m < 0 || m >= sw->planes())
      throw std::out_of_range("pycvc.nav_sim_world_belief_occ: plane out of range");
    npy_intp d[2] = {sw->rows(), sw->cols()};
    PyObject *out = PyArray_SimpleNew(2, d, NPY_UINT8);
    if (!out)
      throw std::runtime_error("pycvc.nav_sim_world_belief_occ: alloc failed");
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(out)), sw->belief_occ(m),
                static_cast<std::size_t>(sw->rows()) * sw->cols());
    return out;
  }

  // The fog-of-war read and write surface (sim_world.h): the truth as it is now, and a plane's
  // fog tiers (ever_seen: remembered; last_visible: in view at the last sense tick), each (H,W)
  // uint8; a plane's dynamic layer, (H,W) float64 of the sim time each cell was last marked by
  // add_obstacle (-inf never); set_truth replaces the truth (the agents sense it from the next
  // sense tick), and add_obstacle stamps a decaying blob into every plane's dynamic layer.
  PyObject *nav_sim_world_truth(PyObject *handle) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    npy_intp d[2] = {sw->rows(), sw->cols()};
    PyObject *out = PyArray_SimpleNew(2, d, NPY_UINT8);
    if (!out)
      throw std::runtime_error("pycvc.nav_sim_world_truth: alloc failed");
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(out)), sw->truth(),
                static_cast<std::size_t>(sw->rows()) * sw->cols());
    return out;
  }
  PyObject *nav_sim_world_ever_seen(PyObject *handle, int m) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    if (m < 0 || m >= sw->planes())
      throw std::out_of_range("pycvc.nav_sim_world_ever_seen: plane out of range");
    npy_intp d[2] = {sw->rows(), sw->cols()};
    PyObject *out = PyArray_SimpleNew(2, d, NPY_UINT8);
    if (!out)
      throw std::runtime_error("pycvc.nav_sim_world_ever_seen: alloc failed");
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(out)), sw->ever_seen(m),
                static_cast<std::size_t>(sw->rows()) * sw->cols());
    return out;
  }
  PyObject *nav_sim_world_last_visible(PyObject *handle, int m) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    if (m < 0 || m >= sw->planes())
      throw std::out_of_range("pycvc.nav_sim_world_last_visible: plane out of range");
    npy_intp d[2] = {sw->rows(), sw->cols()};
    PyObject *out = PyArray_SimpleNew(2, d, NPY_UINT8);
    if (!out)
      throw std::runtime_error("pycvc.nav_sim_world_last_visible: alloc failed");
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(out)), sw->last_visible(m),
                static_cast<std::size_t>(sw->rows()) * sw->cols());
    return out;
  }
  PyObject *nav_sim_world_dynamic_stamps(PyObject *handle, int m) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    if (m < 0 || m >= sw->planes())
      throw std::out_of_range("pycvc.nav_sim_world_dynamic_stamps: plane out of range");
    npy_intp d[2] = {sw->rows(), sw->cols()};
    PyObject *out = PyArray_SimpleNew(2, d, NPY_FLOAT64);
    if (!out)
      throw std::runtime_error("pycvc.nav_sim_world_dynamic_stamps: alloc failed");
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(out)), sw->dynamic_stamps(m),
                sizeof(double) * static_cast<std::size_t>(sw->rows()) * sw->cols());
    return out;
  }
  PyObject *nav_sim_world_set_truth(PyObject *handle, PyObject *truth) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    int rows = 0, cols = 0;
    PyArrayObject *a = pycvc_nav_as_u8(truth, rows, cols);
    if (rows != sw->rows() || cols != sw->cols()) {
      Py_DECREF(a);
      throw std::invalid_argument("pycvc.nav_sim_world_set_truth: truth must be (rows, cols)");
    }
    sw->set_truth(static_cast<const std::uint8_t *>(PyArray_DATA(a)));
    Py_DECREF(a);
    Py_RETURN_NONE;
  }
  PyObject *nav_sim_world_add_obstacle(PyObject *handle, int r0, int r1, int c0, int c1) {
    sim_world_from(handle)->add_obstacle(r0, r1, c0, c1);
    Py_RETURN_NONE;
  }

  // [n] int32 per-agent belief/material plane id — the map_id set_material
  // validates against, so a caller can build a correctly-sized plane stack.
  PyObject *nav_sim_world_agent_planes(PyObject *handle) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    const int n = sw->size();
    npy_intp d1 = n;
    PyObject *out = PyArray_SimpleNew(1, &d1, NPY_INT32);
    if (!out)
      throw std::runtime_error("pycvc.nav_sim_world_agent_planes: alloc failed");
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(out)), sw->agent_planes(),
                sizeof(int) * static_cast<std::size_t>(n));
    return out;
  }

  // Last tick's per-agent gate decision [n] bool (valid only while material set).
  PyObject *nav_sim_world_material_gate_active(PyObject *handle) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    // material_gate_active() hands back mat_gate_active_.data(), and that vector is
    // only sized inside set_material — on a world that never had material attached
    // it is EMPTY, so the copy below would read N elements off a null/!dereferenceable
    // pointer. Refuse instead of corrupting the interpreter.
    if (!sw->has_material())
      throw std::invalid_argument("pycvc.nav_sim_world_material_gate_active: no material attached "
                                  "(call nav_sim_world_set_material first)");
    const int N = sw->size();
    npy_intp d1 = N;
    PyObject *out = PyArray_SimpleNew(1, &d1, NPY_BOOL);
    if (!out)
      throw std::runtime_error("pycvc.nav_sim_world_material_gate_active: alloc failed");
    const std::uint8_t *g = sw->material_gate_active();
    std::uint8_t *dst = static_cast<std::uint8_t *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(out)));
    for (int i = 0; i < N; ++i)
      dst[i] = g[i];
    return out;
  }

  // ── vehicle routes: plan_vehicle_route + route_follower (the plant's P9 R1/R2) ──
  // A route for a vehicle with a turning radius (reverse legs and cusps included), and a follower
  // that drives a sim_world's agents along routes. Lengths are in the occupancy grid's world
  // units. The follower capsule holds a reference to its sim_world capsule, as sim_thread does.

  // (rows,cols) occupancy, bounds, a start pose (x, y, heading rad) and a goal point -> a dict:
  // reached, poses (M,4) float64 [x, y, heading, reverse], cusps, length, reverse_length,
  // expansions. `vehicle` / `options` are dicts of route_vehicle / route_options fields.
  PyObject *nav_plan_vehicle_route(PyObject *occ, double min_x, double min_y, double max_x,
                                   double max_y, double start_x, double start_y,
                                   double start_heading, double goal_x, double goal_y,
                                   PyObject *vehicle = nullptr, PyObject *options = nullptr) {
    const cvc::nav::route_vehicle v = pycvc_routes::vehicle_from(vehicle);
    const cvc::nav::route_options o = pycvc_routes::options_from(options);
    int rows = 0, cols = 0;
    PyArrayObject *a = pycvc_nav_as_u8(occ, rows, cols);
    const std::uint8_t *g = static_cast<const std::uint8_t *>(PyArray_DATA(a));
    cvc::nav::route_pose start;
    start.x = start_x;
    start.y = start_y;
    start.heading = start_heading;
    cvc::nav::vehicle_route r;
    Py_BEGIN_ALLOW_THREADS r = cvc::nav::plan_vehicle_route(g, rows, cols, min_x, min_y, max_x,
                                                            max_y, v, start, goal_x, goal_y, o);
    Py_END_ALLOW_THREADS Py_DECREF(a);
    npy_intp dims[2] = {static_cast<npy_intp>(r.poses.size()), 4};
    PyObject *poses = PyArray_SimpleNew(2, dims, NPY_DOUBLE);
    if (!poses)
      throw std::runtime_error("pycvc.nav_plan_vehicle_route: alloc failed");
    double *dst = static_cast<double *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(poses)));
    for (const cvc::nav::route_pose &q : r.poses) {
      *dst++ = q.x;
      *dst++ = q.y;
      *dst++ = q.heading;
      *dst++ = q.reverse ? 1.0 : 0.0;
    }
    PyObject *out = Py_BuildValue("{s:O,s:N,s:i,s:d,s:d,s:i}", "reached",
                                  r.reached ? Py_True : Py_False, "poses", poses, "cusps", r.cusps,
                                  "length", r.length, "reverse_length", r.reverse_length,
                                  "expansions", r.expansions);
    if (!out)
      throw std::runtime_error("pycvc.nav_plan_vehicle_route: alloc failed");
    return out;
  }

  // How far a pose's discs keep from the walls (world units; negative = inside one).
  double nav_route_clearance(PyObject *occ, double min_x, double min_y, double max_x, double max_y,
                             double x, double y, double heading, PyObject *vehicle = nullptr) {
    const cvc::nav::route_vehicle v = pycvc_routes::vehicle_from(vehicle);
    int rows = 0, cols = 0;
    PyArrayObject *a = pycvc_nav_as_u8(occ, rows, cols);
    cvc::nav::route_pose p;
    p.x = x;
    p.y = y;
    p.heading = heading;
    const double c =
        cvc::nav::route_clearance(static_cast<const std::uint8_t *>(PyArray_DATA(a)), rows, cols,
                                  min_x, min_y, max_x, max_y, v, p);
    Py_DECREF(a);
    return c;
  }

  // Agent i's vehicle for nav_plan_vehicle_route and nav_route_follower_create, from the sim's
  // plant, in world units: None without a plant, else a dict min_radius (the rear axle's tightest
  // turn, wheelbase / tan(max steer)), disc_offsets and disc_radius (the body's footprint discs,
  // when the plant has a size), wheelbase, max_steer, and reach (the sim's reach_tol). The same
  // derivation a C++ host makes from sim_world::plant() and plant_plan_of.
  PyObject *nav_sim_world_route_vehicle(PyObject *handle, int i) {
    cvc::nav::sim_world *sw = sim_world_from(handle);
    if (i < 0 || i >= sw->size())
      throw std::out_of_range("pycvc.nav_sim_world_route_vehicle: agent index out of range");
    if (!sw->plant())
      Py_RETURN_NONE;
    const cvc::nav::sim_world::config &cfg = sw->current_config();
    const double S = cfg.scale;
    const cvc::nav::plant_limits l = sw->plant()->limits(i);
    const double wheelbase = (l.wheelbase > 0.0f ? l.wheelbase : cfg.veh.L) / S;
    const double steer = l.max_steer > 0.0f ? l.max_steer : cfg.veh.delta_max;
    PyObject *offs = PyList_New(0);
    double disc_radius = 0.0;
    cvc::nav::sim_world::plant_plan pp;
    if (sw->plant_plan_of(i, pp)) {
      disc_radius = pp.body_rr / S;
      for (const float off : pp.body_offsets) {
        PyObject *f = PyFloat_FromDouble(off / S);
        PyList_Append(offs, f);
        Py_DECREF(f);
      }
    }
    PyObject *out = Py_BuildValue("{s:d,s:N,s:d,s:d,s:d,s:d}", "min_radius",
                                  wheelbase / std::tan(steer), "disc_offsets", offs, "disc_radius",
                                  disc_radius, "wheelbase", wheelbase, "max_steer", steer, "reach",
                                  cfg.reach_tol / S);
    if (!out)
      throw std::runtime_error("pycvc.nav_sim_world_route_vehicle: alloc failed");
    return out;
  }

  static constexpr const char *kRouteFollowerCapsule = "cvc.nav.route_follower";

  static void route_follower_capsule_dtor(PyObject *cap) {
    delete static_cast<cvc::nav::route_follower *>(PyCapsule_GetPointer(cap, kRouteFollowerCapsule));
    Py_XDECREF(static_cast<PyObject *>(PyCapsule_GetContext(cap))); // the world, after the follower
  }

  static cvc::nav::route_follower *route_follower_from(PyObject *cap) {
    if (!cap || !PyCapsule_CheckExact(cap))
      throw std::invalid_argument("pycvc.nav_route_follower_*: not a route_follower handle");
    auto *f =
        static_cast<cvc::nav::route_follower *>(PyCapsule_GetPointer(cap, kRouteFollowerCapsule));
    if (!f)
      throw std::invalid_argument("pycvc.nav_route_follower_*: null handle");
    return f;
  }

  static int route_follower_agents(PyObject *cap) {
    return sim_world_from(static_cast<PyObject *>(PyCapsule_GetContext(cap)))->size();
  }

  // A follower for every agent of the sim_world `world_handle`; `options` is a dict of
  // follower_options fields (world units).
  PyObject *nav_route_follower_create(PyObject *world_handle, PyObject *options = nullptr) {
    cvc::nav::sim_world *sw = sim_world_from(world_handle); // validates the handle
    auto *f = new cvc::nav::route_follower(*sw, pycvc_routes::follower_from(options));
    PyObject *cap = PyCapsule_New(f, kRouteFollowerCapsule, route_follower_capsule_dtor);
    if (!cap) {
      delete f;
      throw std::runtime_error("pycvc.nav_route_follower_create: capsule alloc failed");
    }
    PyCapsule_SetContext(cap, world_handle); // keep the world alive under the follower
    Py_INCREF(world_handle);
    return cap;
  }

  // Agent i follows the route `poses`, (M,3) or (M,4) [x, y, heading(, reverse)] as
  // nav_plan_vehicle_route returns them; it replaces any route the agent had.
  void nav_route_follower_set(PyObject *cap, int i, PyObject *poses) {
    cvc::nav::route_follower *f = route_follower_from(cap);
    if (i < 0 || i >= route_follower_agents(cap))
      throw std::out_of_range("pycvc.nav_route_follower_set: agent index out of range");
    PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(poses, NPY_DOUBLE, 2, 2, NPY_ARRAY_C_CONTIGUOUS));
    if (!a)
      throw std::invalid_argument("pycvc.nav_route_follower_set: poses must be an (M,3|4) array");
    const npy_intp m = PyArray_DIM(a, 0), w = PyArray_DIM(a, 1);
    if (w != 3 && w != 4) {
      Py_DECREF(a);
      throw std::invalid_argument("pycvc.nav_route_follower_set: poses must be (M,3) or (M,4)");
    }
    const double *src = static_cast<const double *>(PyArray_DATA(a));
    cvc::nav::vehicle_route r;
    r.reached = true;
    r.poses.resize(static_cast<std::size_t>(m));
    for (npy_intp k = 0; k < m; ++k) {
      cvc::nav::route_pose &q = r.poses[static_cast<std::size_t>(k)];
      q.x = src[k * w];
      q.y = src[k * w + 1];
      q.heading = src[k * w + 2];
      q.reverse = w == 4 && src[k * w + 3] != 0.0;
    }
    Py_DECREF(a);
    f->set(i, r);
  }

  void nav_route_follower_clear(PyObject *cap, int i) {
    cvc::nav::route_follower *f = route_follower_from(cap);
    if (i < 0 || i >= route_follower_agents(cap))
      throw std::out_of_range("pycvc.nav_route_follower_clear: agent index out of range");
    f->clear(i);
  }

  // Before each nav_sim_world_step: retarget or command every following agent.
  void nav_route_follower_apply(PyObject *cap) { route_follower_from(cap)->apply(); }

  // Every agent's state: a dict of (N,) arrays following (bool), leg (int32), legs (int32),
  // reversing (bool), done (bool).
  PyObject *nav_route_follower_status(PyObject *cap) {
    cvc::nav::route_follower *f = route_follower_from(cap);
    const int n = route_follower_agents(cap);
    npy_intp d1 = n;
    PyObject *fo = PyArray_SimpleNew(1, &d1, NPY_BOOL), *lg = PyArray_SimpleNew(1, &d1, NPY_INT32),
             *ls = PyArray_SimpleNew(1, &d1, NPY_INT32), *rv = PyArray_SimpleNew(1, &d1, NPY_BOOL),
             *dn = PyArray_SimpleNew(1, &d1, NPY_BOOL);
    if (!fo || !lg || !ls || !rv || !dn) {
      Py_XDECREF(fo);
      Py_XDECREF(lg);
      Py_XDECREF(ls);
      Py_XDECREF(rv);
      Py_XDECREF(dn);
      throw std::runtime_error("pycvc.nav_route_follower_status: alloc failed");
    }
    const auto u8 = [](PyObject *o) {
      return static_cast<std::uint8_t *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(o)));
    };
    const auto i32 = [](PyObject *o) {
      return static_cast<std::int32_t *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(o)));
    };
    for (int i = 0; i < n; ++i) {
      u8(fo)[i] = f->following(i) ? 1 : 0;
      i32(lg)[i] = f->leg(i);
      i32(ls)[i] = f->legs(i);
      u8(rv)[i] = f->reversing(i) ? 1 : 0;
      u8(dn)[i] = f->done(i) ? 1 : 0;
    }
    PyObject *out = Py_BuildValue("{s:N,s:N,s:N,s:N,s:N}", "following", fo, "leg", lg, "legs", ls,
                                  "reversing", rv, "done", dn);
    if (!out)
      throw std::runtime_error("pycvc.nav_route_follower_status: alloc failed");
    return out;
  }

  // ── sim_thread: run a sim_world off the render thread ───────────────────────
  // The C++ worker is a real thread that never touches the GIL (it runs only
  // cvc::nav kernels), so it advances genuinely concurrently with Python. The
  // sim_thread capsule holds a reference to the sim_world capsule so the world
  // outlives the thread; ~sim_thread joins before the world is released.

  static constexpr const char *kSimThreadCapsule = "cvc.nav.sim_thread";

  static void sim_thread_capsule_dtor(PyObject *cap) {
    auto *st = static_cast<cvc::nav::sim_thread *>(PyCapsule_GetPointer(cap, kSimThreadCapsule));
    delete st; // ~sim_thread stops+joins the worker before the world can be freed
    PyObject *swcap = static_cast<PyObject *>(PyCapsule_GetContext(cap));
    Py_XDECREF(swcap);
  }

  static cvc::nav::sim_thread *sim_thread_from(PyObject *cap) {
    if (!cap || !PyCapsule_CheckExact(cap))
      throw std::invalid_argument("pycvc.nav_sim_thread_*: not a sim_thread handle");
    auto *st = static_cast<cvc::nav::sim_thread *>(PyCapsule_GetPointer(cap, kSimThreadCapsule));
    if (!st)
      throw std::invalid_argument("pycvc.nav_sim_thread_*: null handle");
    return st;
  }

  PyObject *nav_sim_thread_create(PyObject *world_handle, double hz) {
    cvc::nav::sim_world *sw = sim_world_from(world_handle); // validates the handle
    auto *st = new cvc::nav::sim_thread(*sw, hz);
    PyObject *cap = PyCapsule_New(st, kSimThreadCapsule, sim_thread_capsule_dtor);
    if (!cap) {
      delete st;
      throw std::runtime_error("pycvc.nav_sim_thread_create: capsule alloc failed");
    }
    PyCapsule_SetContext(cap, world_handle); // keep the world alive under us
    Py_INCREF(world_handle);
    return cap;
  }

  // Follow a shared clock (usually app.world_clock()): one navigator step every
  // veh.dt / clock.fixed_dt quanta, run as the caller's driver advances the clock
  // (pycvc.world_clock_binding.drive). The thread borrows the clock: the caller
  // keeps it (and the app that owns it) alive while the thread exists.
  PyObject *nav_sim_thread_create_on_clock(PyObject *world_handle, cvc::world_clock &clock) {
    cvc::nav::sim_world *sw = sim_world_from(world_handle); // validates the handle
    auto *st = new cvc::nav::sim_thread(*sw, clock); // throws if veh.dt is not whole quanta
    PyObject *cap = PyCapsule_New(st, kSimThreadCapsule, sim_thread_capsule_dtor);
    if (!cap) {
      delete st;
      throw std::runtime_error("pycvc.nav_sim_thread_create_on_clock: capsule alloc failed");
    }
    PyCapsule_SetContext(cap, world_handle); // keep the world alive under us
    Py_INCREF(world_handle);
    return cap;
  }

  // Block (GIL released) until the worker has run and published every step due
  // up to the clock's current tick, or timeout_s passes; True if caught up. A
  // capture calls it after driving the clock and before reading.
  PyObject *nav_sim_thread_wait_caught_up(PyObject *cap, double timeout_s) {
    cvc::nav::sim_thread *st = sim_thread_from(cap);
    bool ok = false;
    Py_BEGIN_ALLOW_THREADS ok = st->wait_caught_up(timeout_s);
    Py_END_ALLOW_THREADS return PyBool_FromLong(ok ? 1 : 0);
  }

  PyObject *nav_sim_thread_start(PyObject *cap) {
    sim_thread_from(cap)->start();
    Py_RETURN_NONE;
  }

  PyObject *nav_sim_thread_stop(PyObject *cap) {
    cvc::nav::sim_thread *st = sim_thread_from(cap);
    Py_BEGIN_ALLOW_THREADS st->stop();
    Py_END_ALLOW_THREADS Py_RETURN_NONE;
  }

  PyObject *nav_sim_thread_retarget(PyObject *cap, int i, double gx_n, double gy_n) {
    sim_thread_from(cap)->retarget(i, static_cast<float>(gx_n), static_cast<float>(gy_n));
    Py_RETURN_NONE;
  }

  PyObject *nav_sim_thread_set_paused(PyObject *cap, int paused) {
    sim_thread_from(cap)->set_paused(paused != 0);
    Py_RETURN_NONE;
  }

  PyObject *nav_sim_thread_set_rate(PyObject *cap, double hz) {
    sim_thread_from(cap)->set_rate(hz);
    Py_RETURN_NONE;
  }

  PyObject *nav_sim_thread_ticks(PyObject *cap) {
    return PyLong_FromLong(sim_thread_from(cap)->ticks());
  }

  PyObject *nav_sim_thread_behind(PyObject *cap) {
    return PyLong_FromLong(sim_thread_from(cap)->behind());
  }

  // Lock-free read of the latest published frame -> (pos (N,2) world f32, heading
  // f32, speed f32, mode i32, reached bool, tick int), or None before the first.
  PyObject *nav_sim_thread_read(PyObject *cap) {
    std::shared_ptr<const cvc::nav::sim_thread::snapshot> s = sim_thread_from(cap)->read();
    if (!s)
      Py_RETURN_NONE;
    const int N = s->n;
    npy_intp d2[2] = {N, 2}, d1 = N;
    PyObject *pos = PyArray_SimpleNew(2, d2, NPY_FLOAT);
    PyObject *hd = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *sp = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *md = PyArray_SimpleNew(1, &d1, NPY_INT32);
    PyObject *rc = PyArray_SimpleNew(1, &d1, NPY_BOOL);
    if (!pos || !hd || !sp || !md || !rc) {
      Py_XDECREF(pos);
      Py_XDECREF(hd);
      Py_XDECREF(sp);
      Py_XDECREF(md);
      Py_XDECREF(rc);
      throw std::runtime_error("pycvc.nav_sim_thread_read: alloc failed");
    }
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(pos)), s->pos.data(),
                sizeof(float) * 2 * N);
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(hd)), s->heading.data(),
                sizeof(float) * N);
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(sp)), s->speed.data(),
                sizeof(float) * N);
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(md)), s->mode.data(),
                sizeof(int) * N);
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(rc)), s->reached.data(),
                sizeof(std::uint8_t) * N);
    PyObject *tup = PyTuple_Pack(6, pos, hd, sp, md, rc, PyLong_FromLong(s->tick));
    Py_DECREF(pos);
    Py_DECREF(hd);
    Py_DECREF(sp);
    Py_DECREF(md);
    Py_DECREF(rc);
    return tup;
  }

  PyObject *nav_carrot_step(PyObject *on, PyObject *goal, PyObject *th, PyObject *sp, PyObject *phi,
                            PyObject *nrm, PyObject *stall, PyObject *mode, PyObject *turn,
                            PyObject *dhit, PyObject *best, PyObject *wall_entry,
                            PyObject *we_valid, PyObject *tracking, PyObject *pos_hist,
                            PyObject *hist_count, PyObject *parked, PyObject *active,
                            double reach_tol, double a_max, double dt, int num_threads = 0) {
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto ro = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_carrot_step: a read-only input had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *oa = ro(on, NPY_FLOAT, 2);
    PyArrayObject *ga = ro(goal, NPY_FLOAT, 2);
    PyArrayObject *tha = ro(th, NPY_FLOAT, 1);
    PyArrayObject *pha = ro(phi, NPY_FLOAT, 1);
    PyArrayObject *na = ro(nrm, NPY_FLOAT, 2);
    PyArrayObject *tka = ro(tracking, NPY_BOOL, 1);
    PyArrayObject *pka = ro(parked, NPY_BOOL, 1);
    PyArrayObject *aca = ro(active, NPY_BOOL, 1);
    const int N = static_cast<int>(PyArray_DIM(oa, 0));

    std::vector<npy_intp> sh;
    cvc::nav::fsm_state s;
    s.stall = static_cast<int *>(pycvc_nav_writable(stall, NPY_INT32, 1, "stall", sh));
    s.mode = static_cast<int *>(pycvc_nav_writable(mode, NPY_INT32, 1, "mode", sh));
    s.turn = static_cast<float *>(pycvc_nav_writable(turn, NPY_FLOAT, 1, "turn", sh));
    s.dhit = static_cast<float *>(pycvc_nav_writable(dhit, NPY_FLOAT, 1, "dhit", sh));
    s.best = static_cast<float *>(pycvc_nav_writable(best, NPY_FLOAT, 1, "best", sh));
    s.wall_entry =
        static_cast<float *>(pycvc_nav_writable(wall_entry, NPY_FLOAT, 2, "wall_entry", sh));
    s.we_valid =
        static_cast<std::uint8_t *>(pycvc_nav_writable(we_valid, NPY_BOOL, 1, "we_valid", sh));
    s.pos_hist = static_cast<float *>(pycvc_nav_writable(pos_hist, NPY_FLOAT, 3, "pos_hist", sh));
    s.hist_count =
        static_cast<int *>(pycvc_nav_writable(hist_count, NPY_INT32, 1, "hist_count", sh));
    float *spd = static_cast<float *>(pycvc_nav_writable(sp, NPY_FLOAT, 1, "sp", sh));
    s.tracking = static_cast<const std::uint8_t *>(PyArray_DATA(tka));
    s.parked = static_cast<const std::uint8_t *>(PyArray_DATA(pka));
    s.active = static_cast<const std::uint8_t *>(PyArray_DATA(aca));

    npy_intp d2[2] = {N, 2};
    PyObject *carrot = PyArray_SimpleNew(2, d2, NPY_FLOAT);
    if (!carrot)
      fail("pycvc.nav_carrot_step: output alloc failed");
    cvc::nav::carrot_params cp;
    cp.reach_tol = static_cast<float>(reach_tol);
    cp.a_max = static_cast<float>(a_max);
    cp.dt = static_cast<float>(dt);
    const float *ond = static_cast<const float *>(PyArray_DATA(oa));
    const float *gd = static_cast<const float *>(PyArray_DATA(ga));
    const float *thd = static_cast<const float *>(PyArray_DATA(tha));
    const float *phd = static_cast<const float *>(PyArray_DATA(pha));
    const float *nd = static_cast<const float *>(PyArray_DATA(na));
    float *cod = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(carrot)));
    Py_BEGIN_ALLOW_THREADS cvc::nav::carrot_step(ond, gd, thd, spd, phd, nd, s, N, cp, cod,
                                                 num_threads);
    Py_END_ALLOW_THREADS for (PyArrayObject *h : hold) Py_DECREF(h);
    return carrot;
  }

  // The fused per-agent drive tick: sample -> coef_feats -> coef_mlp(weights_path)
  // -> bicycle_rollout, given each agent's carrot. Returns fresh (o (N,2), th (N,),
  // sp (N,), minclr (N,)) f32. Float-equivalent to the torch Swarm drive.
  PyObject *nav_drive_step(PyObject *field, PyObject *on, PyObject *th, PyObject *sp,
                           PyObject *carrot, const char *weights_path, PyObject *map_id,
                           double min_x, double min_y, double max_x, double max_y, double cx,
                           double cy, double scale, double rr, double d_hat, double dt, double vmax,
                           double L, double delta_max, double a_max, double a_lat_max,
                           double k_steer, int nsub, int allow_reverse, int num_threads = 0) {
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_drive_step: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *fa = take(field, NPY_FLOAT, 4);
    PyArrayObject *oa = take(on, NPY_FLOAT, 2);
    PyArrayObject *ta = take(th, NPY_FLOAT, 1);
    PyArrayObject *sa = take(sp, NPY_FLOAT, 1);
    PyArrayObject *ca = take(carrot, NPY_FLOAT, 2);
    const int M = static_cast<int>(PyArray_DIM(fa, 0));
    const int N = static_cast<int>(PyArray_DIM(oa, 0));
    if (PyArray_DIM(oa, 1) != 2 || PyArray_DIM(ta, 0) != N || PyArray_DIM(sa, 0) != N ||
        PyArray_DIM(ca, 0) != N || PyArray_DIM(ca, 1) != 2)
      fail("pycvc.nav_drive_step: pose / carrot arrays must all be length N");
    const int *mid = nullptr;
    if (map_id && map_id != Py_None) {
      PyArrayObject *ma = take(map_id, NPY_INT32, 1);
      if (PyArray_DIM(ma, 0) != N)
        fail("pycvc.nav_drive_step: map_id must be (N,)");
      const std::int32_t *m = static_cast<const std::int32_t *>(PyArray_DATA(ma));
      for (int i = 0; i < N; ++i)
        if (m[i] < 0 || m[i] >= M)
          fail("pycvc.nav_drive_step: map_id has an out-of-range plane index");
      mid = m;
    }
    cvc::nav::coef_mlp model = cvc::nav::coef_mlp::load(weights_path); // throws on bad/stale file

    npy_intp d2[2] = {N, 2}, d1 = N;
    PyObject *oo = PyArray_SimpleNew(2, d2, NPY_FLOAT);
    PyObject *to = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *so = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *mc = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    if (!oo || !to || !so || !mc) {
      Py_XDECREF(oo);
      Py_XDECREF(to);
      Py_XDECREF(so);
      Py_XDECREF(mc);
      fail("pycvc.nav_drive_step: output alloc failed");
    }
    float *ood = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(oo)));
    float *tod = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(to)));
    float *sod = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(so)));
    float *mcd = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(mc)));
    std::memcpy(ood, PyArray_DATA(oa), sizeof(float) * 2 * N);
    std::memcpy(tod, PyArray_DATA(ta), sizeof(float) * N);
    std::memcpy(sod, PyArray_DATA(sa), sizeof(float) * N);

    cvc::nav::field_stack fs;
    fs.data = static_cast<const float *>(PyArray_DATA(fa));
    fs.M = M;
    fs.H = static_cast<int>(PyArray_DIM(fa, 2));
    fs.W = static_cast<int>(PyArray_DIM(fa, 3));
    fs.mnx = min_x;
    fs.mny = min_y;
    fs.mxx = max_x;
    fs.mxy = max_y;
    fs.cx = cx;
    fs.cy = cy;
    fs.S = scale;
    cvc::nav::veh_params v;
    v.rr = static_cast<float>(rr);
    v.d_hat = static_cast<float>(d_hat);
    v.dt = static_cast<float>(dt);
    v.vmax = static_cast<float>(vmax);
    v.L = static_cast<float>(L);
    v.delta_max = static_cast<float>(delta_max);
    v.a_max = static_cast<float>(a_max);
    v.a_lat_max = static_cast<float>(a_lat_max);
    v.k_steer = static_cast<float>(k_steer);
    v.nsub = nsub;
    v.allow_reverse = allow_reverse != 0;
    const float *cad = static_cast<const float *>(PyArray_DATA(ca));
    Py_BEGIN_ALLOW_THREADS cvc::nav::drive_step(fs, ood, tod, sod, cad, model, N, mid, v, mcd,
                                                num_threads);
    Py_END_ALLOW_THREADS for (PyArrayObject *h : hold) Py_DECREF(h);
    PyObject *tup = PyTuple_Pack(4, oo, to, so, mc);
    Py_DECREF(oo);
    Py_DECREF(to);
    Py_DECREF(so);
    Py_DECREF(mc);
    return tup;
  }

  // GPU fused drive tick (nav/drive.cu). Same surface as nav_drive_step but runs
  // on the default CUDA device; shared field (plane 0). Returns fresh
  // (o (N,2), th (N,), sp (N,), minclr (N,)) f32. Present always; raises if this
  // pycvc was built without CUDA.
  PyObject *nav_drive_step_cuda(PyObject *field, PyObject *on, PyObject *th, PyObject *sp,
                                PyObject *carrot, const char *weights_path, double min_x,
                                double min_y, double max_x, double max_y, double cx, double cy,
                                double scale, double rr, double d_hat, double dt, double vmax,
                                double L, double delta_max, double a_max, double a_lat_max,
                                double k_steer, int nsub, int allow_reverse) {
#ifdef CVC_USING_CUDA
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_drive_step_cuda: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *fa = take(field, NPY_FLOAT, 4);
    PyArrayObject *oa = take(on, NPY_FLOAT, 2);
    PyArrayObject *ta = take(th, NPY_FLOAT, 1);
    PyArrayObject *sa = take(sp, NPY_FLOAT, 1);
    PyArrayObject *ca = take(carrot, NPY_FLOAT, 2);
    const int N = static_cast<int>(PyArray_DIM(oa, 0));
    cvc::nav::coef_mlp model = cvc::nav::coef_mlp::load(weights_path);
    npy_intp d2[2] = {N, 2}, d1 = N;
    PyObject *oo = PyArray_SimpleNew(2, d2, NPY_FLOAT);
    PyObject *to = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *so = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *mc = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    if (!oo || !to || !so || !mc) {
      Py_XDECREF(oo);
      Py_XDECREF(to);
      Py_XDECREF(so);
      Py_XDECREF(mc);
      fail("pycvc.nav_drive_step_cuda: output alloc failed");
    }
    float *ood = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(oo)));
    float *tod = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(to)));
    float *sod = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(so)));
    float *mcd = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(mc)));
    std::memcpy(ood, PyArray_DATA(oa), sizeof(float) * 2 * N);
    std::memcpy(tod, PyArray_DATA(ta), sizeof(float) * N);
    std::memcpy(sod, PyArray_DATA(sa), sizeof(float) * N);
    cvc::nav::field_stack fs;
    fs.data = static_cast<const float *>(PyArray_DATA(fa));
    fs.M = static_cast<int>(PyArray_DIM(fa, 0));
    fs.H = static_cast<int>(PyArray_DIM(fa, 2));
    fs.W = static_cast<int>(PyArray_DIM(fa, 3));
    fs.mnx = min_x;
    fs.mny = min_y;
    fs.mxx = max_x;
    fs.mxy = max_y;
    fs.cx = cx;
    fs.cy = cy;
    fs.S = scale;
    cvc::nav::veh_params v;
    v.rr = (float)rr;
    v.d_hat = (float)d_hat;
    v.dt = (float)dt;
    v.vmax = (float)vmax;
    v.L = (float)L;
    v.delta_max = (float)delta_max;
    v.a_max = (float)a_max;
    v.a_lat_max = (float)a_lat_max;
    v.k_steer = (float)k_steer;
    v.nsub = nsub;
    v.allow_reverse = allow_reverse != 0;
    const float *cad = static_cast<const float *>(PyArray_DATA(ca));
    Py_BEGIN_ALLOW_THREADS cvc::nav::drive_step_cuda(fs, ood, tod, sod, cad, model, N, v, mcd);
    Py_END_ALLOW_THREADS for (PyArrayObject *h : hold) Py_DECREF(h);
    PyObject *tup = PyTuple_Pack(4, oo, to, so, mc);
    Py_DECREF(oo);
    Py_DECREF(to);
    Py_DECREF(so);
    Py_DECREF(mc);
    return tup;
#else
    (void)field;
    (void)on;
    (void)th;
    (void)sp;
    (void)carrot;
    (void)weights_path;
    throw std::runtime_error("pycvc.nav_drive_step_cuda: this pycvc was built without CUDA");
#endif
  }

  // Self-supervised training of the CoefMLP navigation policy from a scene's
  // occupancy (cvc::nav::coef_train) — NO torch, NO Python numerics. Trains and
  // writes the versioned .cvcnav to `out_path`; returns which backend ran (1.0 the
  // GPU, 0.0 the CPU). `occ` is a (H,W) uint8/bool free/obstacle grid; `rollout` is
  // 0 (surrogate) or 1 (bicycle); `use_cuda` picks the device-resident GPU trainer
  // when this pycvc was built with CUDA and a device is present. The CPU path
  // releases the GIL during training. This is the OPT-IN native trainer behind
  // GRL-SNAM's GRL_SNAM_TRAIN_BACKEND flag; the torch coef_train.py stays canonical.
  //
  // Keyword arguments (docs/NAV_TRAINING.md, "Training on many worlds"):
  //   history_path, checkpoint_every, checkpoint_prefix — train_config's: a JSON-lines
  //     history (cvc.nav.coef_train_history/v1), the checkpoints' cadence (0 = 25) and
  //     each checkpoint's .cvcnav.
  //   fitness — which checkpoint training ends on: None (the last), "heldout" (the
  //     least held-out loss on a world list), or a callable f(step, path) -> float,
  //     higher better, `path` the checkpoint's .cvcnav.
  //   worlds — a list of world ids, resolved through app's world registry (`registry`,
  //     a JSON-lines file of specs, is loaded into it first); or split (a
  //     cvc.world_split/1's text), family (its family's text) and role. Then `occ` and
  //     the extent are not read: each world's scene is its grid at cell_m (half_m) in
  //     metres, with scale, rr, d_hat, dt and vmax its frame and vehicle as for an
  //     occupancy scene. heldout_role ("" = the split's "validation") and heldout_count
  //     pick the held-out worlds each checkpoint is evaluated on.
  // The GPU trainer takes none of these: with any of them, training runs on the CPU.
  double nav_train_coef_mlp(PyObject *occ, double min_x, double min_y, double max_x, double max_y,
                            double scale, double rr, double d_hat, double dt, double vmax,
                            int steps, int horizon, int n, int window, int hidden, double lr,
                            double w_coll, double grad_clip, unsigned seed, int rollout,
                            int use_cuda, const char *out_path, const char *history_path = "",
                            int checkpoint_every = 0, const char *checkpoint_prefix = "",
                            PyObject *fitness = nullptr, PyObject *worlds = nullptr,
                            const char *split = "", const char *family = "",
                            const char *role = "train", const char *heldout_role = "",
                            int heldout_count = 4, double cell_m = 2.0, double half_m = 0.0,
                            const char *registry = "", std::shared_ptr<cvc::app> app = nullptr) {
    cvc::nav::train_config cfg;
    cfg.steps = steps;
    cfg.horizon = horizon;
    cfg.n = n;
    cfg.window = window;
    cfg.hidden = hidden;
    cfg.lr = (float)lr;
    cfg.w_coll = (float)w_coll;
    cfg.grad_clip = (float)grad_clip;
    cfg.seed = seed;
    cfg.rollout =
        rollout == 1 ? cvc::nav::rollout_kind::bicycle : cvc::nav::rollout_kind::surrogate;
    const bool on_worlds = pycvc_nav_train_options(
        cfg, history_path, checkpoint_every, checkpoint_prefix, worlds, split, family, role,
        heldout_role, heldout_count, cell_m, half_m, scale, rr, d_hat, dt, vmax, registry, app);
    const cvc::nav::coef_trainer::checkpoint_fitness fit =
        pycvc_nav_fitness(cfg, fitness, std::string(out_path) + ".scoring.cvcnav");
    std::optional<cvc::nav::training_scene> sc;
    if (!on_worlds) {
      int rows, cols;
      PyArrayObject *a = pycvc_nav_as_u8(occ, rows, cols);
      sc = cvc::nav::occupancy_scene(static_cast<const std::uint8_t *>(PyArray_DATA(a)), rows,
                                     cols, min_x, min_y, max_x, max_y, scale, (float)rr,
                                     (float)d_hat, (float)dt, (float)vmax);
      Py_DECREF(a);
    }
    const bool plain = !on_worlds && !fit && !cfg.worlds.select_heldout &&
                       cfg.history_path.empty() && cfg.checkpoint_prefix.empty();

    bool used_cuda = false;
#ifdef CVC_USING_CUDA
    if (use_cuda && plain && cvc::nav::train_cuda_available()) {
      cvc::nav::coef_mlp policy = cvc::nav::train_coef_mlp_cuda(*sc, cfg);
      policy.save(out_path, "trained by pycvc.nav_train_coef_mlp (cuda)");
      used_cuda = true;
    }
#else
    (void)use_cuda;
    (void)plain;
#endif
    if (!used_cuda) {
      std::exception_ptr err;
      Py_BEGIN_ALLOW_THREADS;
      try {
        cvc::nav::coef_trainer tr(cfg, 1);
        if (on_worlds)
          tr.train(*app, false, fit);
        else
          tr.train(*sc, false, fit);
        tr.to_coef_mlp().save(out_path, "trained by pycvc.nav_train_coef_mlp (cpu)");
      } catch (...) {
        err = std::current_exception();
      }
      Py_END_ALLOW_THREADS;
      if (err)
        std::rethrow_exception(err);
    }
    return used_cuda ? 1.0 : 0.0; // which backend ran (weights are on disk at out_path)
  }

  // The same training on a vehicle simulation: the Jolt rollout (rollout_kind::jolt;
  // docs/NAV_TRAINING.md, "Training on Jolt"). Jolt drives `vehicle` ("humvee" or "roboracer")
  // at veh_L normalized units of wheelbase, and the gradient is the four-wheel port-Hamiltonian
  // model's at Jolt's states, calibrated first on calib_agents vehicles for calib_steps steps of
  // this scene (cvc::physics::use_jolt_rollout). veh_a_max and veh_a_lat_max are the controller's
  // limits; w_energy > 0 prices the fuel Jolt burns. CPU only; the GIL is released during
  // calibration and training. Writes the .cvcnav to `out_path` and returns the calibration as a
  // dict (the drive's gain, brake gain, resistance trim and lag in s; the factors on the tires,
  // drag, rolling resistance and dampers; the price per unit of port work and the idle power in
  // the frame's units; and, on the fitted ticks, the books' errors and the one-tick twist rms).
  // The keyword arguments are nav_train_coef_mlp's, but for the held-out ones (no held-out
  // evaluation on Jolt: score it with a callable fitness); on a world list the calibration is on
  // the list's first world.
  PyObject *nav_train_coef_mlp_jolt(PyObject *occ, double min_x, double min_y, double max_x,
                                    double max_y, double scale, double rr, double d_hat, double dt,
                                    double vmax, int steps, int horizon, int n, int window,
                                    int hidden, double lr, double w_coll, double w_energy,
                                    double grad_clip, unsigned seed, const char *vehicle,
                                    double veh_L, double veh_a_max, double veh_a_lat_max,
                                    int calib_agents, int calib_steps, const char *out_path,
                                    const char *history_path = "", int checkpoint_every = 0,
                                    const char *checkpoint_prefix = "", PyObject *fitness = nullptr,
                                    PyObject *worlds = nullptr, const char *split = "",
                                    const char *family = "", const char *role = "train",
                                    double cell_m = 2.0, double half_m = 0.0,
                                    const char *registry = "",
                                    std::shared_ptr<cvc::app> app = nullptr) {
    const cvc::physics::vehicle_desc desc = pycvc_nav_jolt_vehicle(vehicle);
    cvc::nav::train_config cfg;
    cfg.steps = steps;
    cfg.horizon = horizon;
    cfg.n = n;
    cfg.window = window;
    cfg.hidden = hidden;
    cfg.lr = (float)lr;
    cfg.w_coll = (float)w_coll;
    cfg.w_energy = (float)w_energy;
    cfg.grad_clip = (float)grad_clip;
    cfg.seed = seed;
    cfg.veh_L = (float)veh_L;
    cfg.veh_a_max = (float)veh_a_max;
    cfg.veh_a_lat_max = (float)veh_a_lat_max;
    const bool on_worlds = pycvc_nav_train_options(cfg, history_path, checkpoint_every,
                                                   checkpoint_prefix, worlds, split, family, role,
                                                   "", 4, cell_m, half_m, scale, rr, d_hat, dt,
                                                   vmax, registry, app);
    const cvc::nav::coef_trainer::checkpoint_fitness fit =
        pycvc_nav_fitness(cfg, fitness, std::string(out_path) + ".scoring.cvcnav");
    std::optional<cvc::nav::training_scene> sc;
    if (!on_worlds) {
      int rows, cols;
      PyArrayObject *a = pycvc_nav_as_u8(occ, rows, cols);
      sc = cvc::nav::occupancy_scene(static_cast<const std::uint8_t *>(PyArray_DATA(a)), rows,
                                     cols, min_x, min_y, max_x, max_y, scale, (float)rr,
                                     (float)d_hat, (float)dt, (float)vmax);
      Py_DECREF(a);
    }
    cvc::nav::dyn4_calibration cal;
    std::exception_ptr err;
    Py_BEGIN_ALLOW_THREADS;
    try {
      std::shared_ptr<const cvc::nav::training_scene> first;
      if (on_worlds) { // calibrated on the list's first world, its scene kept for training
        cfg.worlds.cache = std::make_shared<cvc::nav::world_scene_cache>(cfg.worlds.scene);
        const cvc::nav::world_list list =
            cfg.worlds.split ? cvc::nav::world_list(*app, cfg.worlds, cfg.worlds.role)
                             : cvc::nav::world_list(*app, cfg.worlds.ids);
        if (list.empty())
          throw std::invalid_argument("role '" + cfg.worlds.role + "' lists no worlds");
        first = cfg.worlds.cache->get(*app, list.spec(0), cfg.worlds.resolve);
      }
      cal = cvc::physics::use_jolt_rollout(cfg, on_worlds ? *first : *sc, desc, calib_agents,
                                           calib_steps, seed);
      cvc::nav::coef_trainer tr(cfg, 1);
      if (on_worlds)
        tr.train(*app, false, fit);
      else
        tr.train(*sc, false, fit);
      tr.to_coef_mlp().save(out_path, "trained by pycvc.nav_train_coef_mlp_jolt (jolt)");
    } catch (...) {
      err = std::current_exception();
    }
    Py_END_ALLOW_THREADS;
    if (err) {
      try {
        std::rethrow_exception(err);
      } catch (const std::exception &e) {
        throw std::runtime_error(std::string("pycvc.nav_train_coef_mlp_jolt: ") + e.what());
      }
    }
    return pycvc_nav_calibration_dict(cal);
  }

  // ── material-aware navigation (cvc/nav/material.h) ──────────────────────────
  // NEW symbols (never a re-signatured existing one): GRL-SNAM keys its
  // HAS_MATERIAL capability off nav_witness_gate and HAS_MATERIAL_DRIVE off
  // nav_drive_step_material, so version skew degrades to the Python path.

  // (H,W) f32 raw risk + (H,W) u8 hard -> (6,H,W) f32 derived material planes
  // [r~, phi_m, grad_rx, grad_ry, grad_px, grad_py] — BIT-identical to
  // grl_snam.material.MaterialGrid._derive.
  ArrayView nav_material_build(PyObject *risk_raw, PyObject *hard, double cell_w, double scale,
                               double sigma) {
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_material_build: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *ra = take(risk_raw, NPY_FLOAT, 2);
    PyArrayObject *ha = take(hard, NPY_UINT8, 2);
    const int rows = static_cast<int>(PyArray_DIM(ra, 0));
    const int cols = static_cast<int>(PyArray_DIM(ra, 1));
    if (PyArray_DIM(ha, 0) != rows || PyArray_DIM(ha, 1) != cols)
      fail("pycvc.nav_material_build: risk and hard shapes differ");
    // Pre-validate the kernel's own throwing precondition HERE: a C++ exception
    // unwinding through Py_BEGIN_ALLOW_THREADS leaves the GIL unrestored.
    const int radius = static_cast<int>(4.0 * sigma + 0.5);
    if (sigma > 0.0 && (rows < radius + 1 || cols < radius + 1))
      fail("pycvc.nav_material_build: grid smaller than blur radius + 1");
    cvc::nav::material_planes mp;
    const float *rd = static_cast<const float *>(PyArray_DATA(ra));
    const std::uint8_t *hd = static_cast<const std::uint8_t *>(PyArray_DATA(ha));
    Py_BEGIN_ALLOW_THREADS mp = cvc::nav::material_build(rd, hd, rows, cols, cell_w, scale, sigma);
    Py_END_ALLOW_THREADS for (PyArrayObject *h : hold) Py_DECREF(h);
    std::vector<float> out = mp.stacked();
    return pycvc_nav_view<float>(std::move(out), {6, (long)rows, (long)cols}, DType::Float32);
  }

  // ── belief (observed) material (cvc/nav/belief_material.h) ───────────────────
  // NEW symbols. GRL-SNAM can key a capability off nav_belief_material_inputs.

  // (H,W) f32 risk_raw + (H,W) u8 hard + (H,W) u8/bool seen -> the tuple
  // (risk_b (H,W) f32, hard_b (H,W) u8): the truth where seen, the pinned values elsewhere.
  PyObject *nav_belief_material_inputs(PyObject *risk_raw, PyObject *hard, PyObject *seen,
                                       double unknown_risk, int unknown_hard) {
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_belief_material_inputs: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *ra = take(risk_raw, NPY_FLOAT, 2);
    PyArrayObject *ha = take(hard, NPY_UINT8, 2);
    PyArrayObject *sa = take(seen, NPY_UINT8, 2);
    const int rows = static_cast<int>(PyArray_DIM(ra, 0));
    const int cols = static_cast<int>(PyArray_DIM(ra, 1));
    if (PyArray_DIM(ha, 0) != rows || PyArray_DIM(ha, 1) != cols ||
        PyArray_DIM(sa, 0) != rows || PyArray_DIM(sa, 1) != cols)
      fail("pycvc.nav_belief_material_inputs: risk_raw/hard/seen shapes differ");
    if (unknown_hard != 0 && unknown_hard != 1)
      fail("pycvc.nav_belief_material_inputs: unknown_hard must be 0 or 1");
    cvc::nav::belief_material_params p;
    p.unknown_risk = static_cast<float>(unknown_risk);
    p.unknown_hard = static_cast<std::uint8_t>(unknown_hard);
    try {
      cvc::nav::validate(p);
    } catch (const std::invalid_argument &e) {
      fail(e.what());
    }
    npy_intp dims[2] = {rows, cols};
    PyObject *rb = PyArray_SimpleNew(2, dims, NPY_FLOAT);
    PyObject *hb = PyArray_SimpleNew(2, dims, NPY_UINT8);
    if (!rb || !hb) {
      Py_XDECREF(rb);
      Py_XDECREF(hb);
      fail("pycvc.nav_belief_material_inputs: alloc failed");
    }
    cvc::nav::belief_material_inputs(
        static_cast<const float *>(PyArray_DATA(ra)),
        static_cast<const std::uint8_t *>(PyArray_DATA(ha)),
        static_cast<const std::uint8_t *>(PyArray_DATA(sa)), rows, cols, p,
        static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(rb))),
        static_cast<std::uint8_t *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(hb))));
    for (PyArrayObject *h : hold)
      Py_DECREF(h);
    PyObject *tup = PyTuple_Pack(2, rb, hb);
    Py_DECREF(rb);
    Py_DECREF(hb);
    return tup;
  }

  // The gate surface on belief planes: (H,W) u8 hard_b, (H,W) u8 occ or None, (H,W) u8 seen
  // -> the tuple (gate_hard (H,W) u8, clear_m (H,W) f32), where gate_hard = hard_b | occ |
  // (unknown_gate_hard & !seen) and clear_m is its metres clearance (MaterialRuntime's chain).
  PyObject *nav_belief_gate_surface(PyObject *hard_b, PyObject *occ, PyObject *seen,
                                    double cell_w, int unknown_gate_hard) {
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_belief_gate_surface: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *ha = take(hard_b, NPY_UINT8, 2);
    PyArrayObject *sa = take(seen, NPY_UINT8, 2);
    const int rows = static_cast<int>(PyArray_DIM(ha, 0));
    const int cols = static_cast<int>(PyArray_DIM(ha, 1));
    if (PyArray_DIM(sa, 0) != rows || PyArray_DIM(sa, 1) != cols)
      fail("pycvc.nav_belief_gate_surface: hard_b/seen shapes differ");
    const std::uint8_t *od = nullptr;
    if (occ && occ != Py_None) {
      PyArrayObject *oa = take(occ, NPY_UINT8, 2);
      if (PyArray_DIM(oa, 0) != rows || PyArray_DIM(oa, 1) != cols)
        fail("pycvc.nav_belief_gate_surface: occ shape differs");
      od = static_cast<const std::uint8_t *>(PyArray_DATA(oa));
    }
    cvc::nav::belief_material_params p;
    p.unknown_gate_hard = unknown_gate_hard != 0;
    npy_intp dims[2] = {rows, cols};
    PyObject *gh = PyArray_SimpleNew(2, dims, NPY_UINT8);
    PyObject *cl = PyArray_SimpleNew(2, dims, NPY_FLOAT);
    if (!gh || !cl) {
      Py_XDECREF(gh);
      Py_XDECREF(cl);
      fail("pycvc.nav_belief_gate_surface: alloc failed");
    }
    const std::uint8_t *hd = static_cast<const std::uint8_t *>(PyArray_DATA(ha));
    const std::uint8_t *sd = static_cast<const std::uint8_t *>(PyArray_DATA(sa));
    std::uint8_t *ghd =
        static_cast<std::uint8_t *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(gh)));
    float *cld = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(cl)));
    Py_BEGIN_ALLOW_THREADS cvc::nav::belief_gate_surface(hd, od, sd, rows, cols, cell_w, p, ghd,
                                                         cld);
    Py_END_ALLOW_THREADS for (PyArrayObject *h : hold) Py_DECREF(h);
    PyObject *tup = PyTuple_Pack(2, gh, cl);
    Py_DECREF(gh);
    Py_DECREF(cl);
    return tup;
  }

  // seen_rule::disc for one agent: ORs the disc of radius R around world (px, py) into
  // `seen` ((H,W) numpy-bool, MUTATED IN PLACE). Returns True iff some cell changed.
  bool nav_seen_disc(PyObject *seen, double px, double py, double R, double min_x, double min_y,
                     double max_x, double max_y) {
    std::vector<npy_intp> shp;
    std::uint8_t *sd =
        static_cast<std::uint8_t *>(pycvc_nav_writable(seen, NPY_BOOL, 2, "seen", shp));
    return cvc::nav::seen_disc(px, py, R, static_cast<int>(shp[0]), static_cast<int>(shp[1]),
                               min_x, min_y, max_x, max_y, sd);
  }

  // The model's 3-channel belief risk patch for one agent (belief_material.h
  // material_patch_belief): (H,W) f32 risk (the belief planes' r~), (H,W) u8 hard_b and seen,
  // the grid's bounds, the world position, the patch's extent in metres and P -> (3,P,P) f32
  // [r~ | unknown_risk, hard | unknown_hard, seen].
  ArrayView nav_material_patch_belief(PyObject *risk, PyObject *hard_b, PyObject *seen,
                                      double min_x, double min_y, double max_x, double max_y,
                                      double px, double py, double extent_m, int P,
                                      double unknown_risk, int unknown_hard) {
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, 2, 2, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_material_patch_belief: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *ra = take(risk, NPY_FLOAT);
    PyArrayObject *ha = take(hard_b, NPY_UINT8);
    PyArrayObject *sa = take(seen, NPY_UINT8);
    const int rows = static_cast<int>(PyArray_DIM(ra, 0)), cols = static_cast<int>(PyArray_DIM(ra, 1));
    if (PyArray_DIM(ha, 0) != rows || PyArray_DIM(ha, 1) != cols || PyArray_DIM(sa, 0) != rows ||
        PyArray_DIM(sa, 1) != cols)
      fail("pycvc.nav_material_patch_belief: risk/hard_b/seen shapes differ");
    if (unknown_hard != 0 && unknown_hard != 1)
      fail("pycvc.nav_material_patch_belief: unknown_hard must be 0 or 1");
    cvc::nav::belief_material_params p;
    p.unknown_risk = static_cast<float>(unknown_risk);
    p.unknown_hard = static_cast<std::uint8_t>(unknown_hard);
    std::vector<float> out(static_cast<std::size_t>(3) * (P > 0 ? P : 0) * (P > 0 ? P : 0));
    try {
      cvc::nav::material_patch_belief(
          static_cast<const float *>(PyArray_DATA(ra)),
          static_cast<const std::uint8_t *>(PyArray_DATA(ha)),
          static_cast<const std::uint8_t *>(PyArray_DATA(sa)), rows, cols, min_x, min_y, max_x,
          max_y, px, py, extent_m, P, p, out.data());
    } catch (const std::invalid_argument &e) {
      fail(e.what());
    }
    for (PyArrayObject *h : hold)
      Py_DECREF(h);
    return pycvc_nav_view<float>(std::move(out), {3, (long)P, (long)P}, DType::Float32);
  }

  // ── The belief-material controller's contract and inputs (belief_material_controller.h, C1 of
  // NAV-BELIEF-MATERIAL-CONTROLLER-ROADMAP.md). Refusals raise ValueError, as GRL-SNAM's
  // BeliefMaterialContract / BeliefMaterialController do.

  // Parse a .cvcnm meta string -> dict {feature_frame, feature_scale_m, k_sharp, d_hat_sdf_m,
  // material_gate_trigger, geometry_d_hat_m, meta} (meta: the contract's to_meta()), or raise
  // ValueError, as BeliefMaterialContract.from_meta.
  PyObject *nav_belief_material_contract(const char *meta) {
    try {
      return pycvc_belief_contract_dict(
          cvc::nav::belief_material_contract::from_meta(meta ? meta : "", "meta"));
    } catch (const std::invalid_argument &e) {
      PyErr_SetString(PyExc_ValueError, e.what());
      return nullptr;
    }
  }

  // The meta string of the contract with these values (feature_frame robot_relative): byte-equal
  // to BeliefMaterialContract(...).to_meta(). ValueError on a value the contract refuses.
  PyObject *nav_belief_material_contract_to_meta(double feature_scale_m = 20.0,
                                                 double k_sharp = 5.0, double d_hat_sdf_m = 3.0,
                                                 double material_gate_trigger = 0.30,
                                                 double geometry_d_hat_m = 3.0) {
    cvc::nav::belief_material_contract c;
    c.feature_scale_m = feature_scale_m;
    c.k_sharp = k_sharp;
    c.d_hat_sdf_m = d_hat_sdf_m;
    c.material_gate_trigger = material_gate_trigger;
    c.geometry_d_hat_m = geometry_d_hat_m;
    try {
      const std::string m = c.to_meta();
      return PyUnicode_FromStringAndSize(m.data(), static_cast<Py_ssize_t>(m.size()));
    } catch (const std::invalid_argument &e) {
      PyErr_SetString(PyExc_ValueError, e.what());
      return nullptr;
    }
  }

  // Load a belief-material .cvcnm and run the header check and the contract parse
  // (BeliefMaterialController.from_cvcnm's checks) -> the contract dict, or raise ValueError
  // naming every mismatched header field.
  PyObject *nav_belief_material_check_cvcnm(const char *path, double unknown_risk = 0.0,
                                            int unknown_hard = 0, int unknown_gate_hard = 1,
                                            double material_range_m = 0.0, int patch_size = 25,
                                            double patch_extent_m = 100.0) {
    cvc::nav::belief_material_params bp;
    bp.unknown_risk = static_cast<float>(unknown_risk);
    bp.unknown_hard = static_cast<std::uint8_t>(unknown_hard != 0);
    bp.unknown_gate_hard = unknown_gate_hard != 0;
    bp.material_range_m = material_range_m;
    try {
      const auto ctl = cvc::nav::belief_material_controller::from_cvcnm(
          path ? path : "", bp, patch_size, patch_extent_m);
      return pycvc_belief_contract_dict(ctl.contract());
    } catch (const std::invalid_argument &e) {
      PyErr_SetString(PyExc_ValueError, e.what());
      return nullptr;
    }
  }

  // GRL-SNAM's scan_visible_geometry obstacles: (H,W) u8 last_visible and truth, the grid's
  // bounds, the world position and max_obstacles -> the tuple (centers (k,2) f32, radii (k,) f32,
  // weights (k,) f32), nearest first, equal distances in row-major order.
  PyObject *nav_visible_obstacles(PyObject *last_visible, PyObject *truth, double min_x,
                                  double min_y, double max_x, double max_y, double px, double py,
                                  int max_obstacles) {
    PyArrayObject *la = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(last_visible, NPY_UINT8, 2, 2, NPY_ARRAY_C_CONTIGUOUS));
    PyArrayObject *ta = la ? reinterpret_cast<PyArrayObject *>(
                                 PyArray_FROMANY(truth, NPY_UINT8, 2, 2, NPY_ARRAY_C_CONTIGUOUS))
                           : nullptr;
    auto release = [&] {
      Py_XDECREF(la);
      Py_XDECREF(ta);
    };
    if (!la || !ta) {
      release();
      PyErr_SetString(PyExc_ValueError,
                      "pycvc.nav_visible_obstacles: last_visible and truth must be 2-D arrays");
      return nullptr;
    }
    const int rows = static_cast<int>(PyArray_DIM(la, 0)), cols = static_cast<int>(PyArray_DIM(la, 1));
    if (PyArray_DIM(ta, 0) != rows || PyArray_DIM(ta, 1) != cols) {
      release();
      PyErr_SetString(PyExc_ValueError, "pycvc.nav_visible_obstacles: shapes differ");
      return nullptr;
    }
    const int cap = max_obstacles > 0 ? max_obstacles : 0;
    std::vector<float> C(static_cast<std::size_t>(2) * cap), R(cap), W(cap);
    int k = 0;
    try {
      k = cvc::nav::visible_obstacles(static_cast<const std::uint8_t *>(PyArray_DATA(la)),
                                      static_cast<const std::uint8_t *>(PyArray_DATA(ta)), rows,
                                      cols, min_x, min_y, max_x, max_y, px, py, max_obstacles,
                                      C.data(), R.data(), W.data());
    } catch (const std::invalid_argument &e) {
      release();
      PyErr_SetString(PyExc_ValueError, e.what());
      return nullptr;
    }
    release();
    PyObject *c = pycvc_f32_array(C.data(), {k, 2});
    PyObject *r = pycvc_f32_array(R.data(), {k});
    PyObject *w = pycvc_f32_array(W.data(), {k});
    PyObject *tup = PyTuple_Pack(3, c, r, w);
    Py_DECREF(c);
    Py_DECREF(r);
    Py_DECREF(w);
    return tup;
  }

  // build_belief_material_controller_inputs for one agent: world position and goal, the obstacles
  // (centers (N,2), radii (N,), weights (N,); f32-coercible, N may be 0), the belief planes ((H,W)
  // f32 risk, u8 hard_b and seen) and their bounds, the patch extent and P, the feature scale and
  // the belief pins -> the tuple (obs_feats (N,6) f32, obs_mask (N,) bool, goal_feats (4,) f32,
  // risk_patch (3,P,P) f32), byte-equal to GRL-SNAM's builder (goal_feats[2] within 1 ulp).
  PyObject *nav_belief_material_controller_inputs(
      double px, double py, double gx, double gy, PyObject *centers, PyObject *radii,
      PyObject *weights, PyObject *risk, PyObject *hard_b, PyObject *seen, double min_x,
      double min_y, double max_x, double max_y, double patch_extent_m = 100.0, int P = 25,
      double feature_scale_m = 20.0, double unknown_risk = 0.0, int unknown_hard = 0) {
    std::vector<PyArrayObject *> hold;
    auto release = [&] {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
    };
    auto take = [&](PyObject *o, int typ, int lo, int hi) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, lo, hi, NPY_ARRAY_C_CONTIGUOUS));
      if (a)
        hold.push_back(a);
      return a;
    };
    PyArrayObject *ca = take(centers, NPY_FLOAT, 1, 2);
    PyArrayObject *ra = ca ? take(radii, NPY_FLOAT, 1, 1) : nullptr;
    PyArrayObject *wa = ra ? take(weights, NPY_FLOAT, 1, 1) : nullptr;
    PyArrayObject *ka = wa ? take(risk, NPY_FLOAT, 2, 2) : nullptr;
    PyArrayObject *ha = ka ? take(hard_b, NPY_UINT8, 2, 2) : nullptr;
    PyArrayObject *sa = ha ? take(seen, NPY_UINT8, 2, 2) : nullptr;
    if (!sa) {
      release();
      PyErr_SetString(PyExc_ValueError, "pycvc.nav_belief_material_controller_inputs: an input "
                                        "array had the wrong dtype/rank");
      return nullptr;
    }
    const npy_intp n_c = PyArray_SIZE(ca);
    const int N = static_cast<int>(PyArray_DIM(ra, 0));
    const bool centers_ok = n_c == 0 ? N == 0
                                     : PyArray_NDIM(ca) == 2 && PyArray_DIM(ca, 1) == 2 &&
                                           PyArray_DIM(ca, 0) == N;
    const int rows = static_cast<int>(PyArray_DIM(ka, 0)), cols = static_cast<int>(PyArray_DIM(ka, 1));
    if (!centers_ok || PyArray_DIM(wa, 0) != N || PyArray_DIM(ha, 0) != rows ||
        PyArray_DIM(ha, 1) != cols || PyArray_DIM(sa, 0) != rows || PyArray_DIM(sa, 1) != cols) {
      release();
      PyErr_SetString(PyExc_ValueError, "pycvc.nav_belief_material_controller_inputs: centers must "
                                        "be (N,2) with (N,) radii and weights, and the planes one "
                                        "shape");
      return nullptr;
    }
    cvc::nav::belief_material_params bp;
    bp.unknown_risk = static_cast<float>(unknown_risk);
    bp.unknown_hard = static_cast<std::uint8_t>(unknown_hard != 0);
    cvc::nav::belief_material_view view;
    view.risk = static_cast<const float *>(PyArray_DATA(ka));
    view.hard_b = static_cast<const std::uint8_t *>(PyArray_DATA(ha));
    view.seen = static_cast<const std::uint8_t *>(PyArray_DATA(sa));
    view.rows = rows;
    view.cols = cols;
    view.min_x = min_x;
    view.min_y = min_y;
    view.max_x = max_x;
    view.max_y = max_y;
    cvc::nav::belief_material_controller_inputs in;
    try {
      cvc::nav::build_belief_material_controller_inputs(
          px, py, gx, gy, N ? static_cast<const float *>(PyArray_DATA(ca)) : nullptr,
          N ? static_cast<const float *>(PyArray_DATA(ra)) : nullptr,
          N ? static_cast<const float *>(PyArray_DATA(wa)) : nullptr, N, view, patch_extent_m, P,
          feature_scale_m, bp, in);
    } catch (const std::invalid_argument &e) {
      release();
      PyErr_SetString(PyExc_ValueError, e.what());
      return nullptr;
    }
    release();
    PyObject *of = pycvc_f32_array(in.obs_feats.data(), {N, 6});
    npy_intp nd = N;
    PyObject *om = PyArray_SimpleNew(1, &nd, NPY_BOOL);
    if (N)
      std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(om)), in.obs_mask.data(), N);
    PyObject *gf = pycvc_f32_array(in.goal_feats, {4});
    PyObject *rp = pycvc_f32_array(in.risk_patch.data(), {3, P, P});
    PyObject *tup = PyTuple_Pack(4, of, om, gf, rp);
    Py_DECREF(of);
    Py_DECREF(om);
    Py_DECREF(gf);
    Py_DECREF(rp);
    return tup;
  }

  // Frame-wise feasibility witness (BIT-identical to grl_snam.material.witness_gate).
  // Positions are CONTINUOUS CELL coords (row, col f64). gate_hard must already
  // include occupancy; clear_m is its metres clearance plane. Returns (10,) f64:
  // [active, nominal, best, feasible_count, dir_r, dir_c, end_r, end_c,
  //  min_clearance_m, 0].
  ArrayView nav_witness_gate(PyObject *risk, PyObject *gate_hard, PyObject *clear_m, double pos_r,
                             double pos_c, double goal_r, double goal_c, int horizon_cells,
                             double hard_margin_m, int primitive_count, double improvement_margin,
                             double material_trigger, double progress_slack_cells) {
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_witness_gate: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *ra = take(risk, NPY_FLOAT, 2);
    PyArrayObject *ha = take(gate_hard, NPY_UINT8, 2);
    PyArrayObject *ca = take(clear_m, NPY_FLOAT, 2);
    const int rows = static_cast<int>(PyArray_DIM(ra, 0));
    const int cols = static_cast<int>(PyArray_DIM(ra, 1));
    if (PyArray_DIM(ha, 0) != rows || PyArray_DIM(ha, 1) != cols || PyArray_DIM(ca, 0) != rows ||
        PyArray_DIM(ca, 1) != cols)
      fail("pycvc.nav_witness_gate: risk/gate_hard/clear_m shapes differ");
    cvc::nav::gate_params gp;
    gp.primitive_count = primitive_count;
    gp.horizon_cells = horizon_cells;
    gp.hard_margin_m = hard_margin_m;
    gp.improvement_margin = improvement_margin;
    gp.material_trigger = material_trigger;
    gp.progress_slack_cells = progress_slack_cells;
    const cvc::nav::gate_decision g = cvc::nav::witness_gate(
        static_cast<const float *>(PyArray_DATA(ra)),
        static_cast<const std::uint8_t *>(PyArray_DATA(ha)),
        static_cast<const float *>(PyArray_DATA(ca)), rows, cols, pos_r, pos_c, goal_r, goal_c, gp);
    for (PyArrayObject *h : hold)
      Py_DECREF(h);
    std::vector<double> out = {g.active ? 1.0 : 0.0,
                               g.nominal_risk,
                               g.best_risk,
                               static_cast<double>(g.feasible_count),
                               g.dir_r,
                               g.dir_c,
                               g.end_r,
                               g.end_c,
                               g.min_clearance_m,
                               0.0};
    return pycvc_nav_view<double>(std::move(out), {10}, DType::Float64);
  }

  // Batched witness gate over (N,2) f64 cell-coord positions/goals. Returns
  // (N,4) f64 [active, nominal, best, feasible_count]; byte-identical to N
  // serial gates. GIL released; threads across agents.
  // Grouped planes: risk/gate_hard/clear_m may be rank-2 (H,W) for one shared
  // surface, or rank-3 (M,H,W) with a [N] int32 `map_id` picking each agent's
  // plane. A rank-3 stack WITHOUT map_id is refused rather than silently read as
  // plane 0. Byte-identical to per-plane serial witness_gate calls either way.
  ArrayView nav_witness_gate_batch(PyObject *risk, PyObject *gate_hard, PyObject *clear_m,
                                   PyObject *pos_rc, PyObject *goal_rc, int horizon_cells,
                                   double hard_margin_m, int primitive_count,
                                   double improvement_margin, double material_trigger,
                                   double progress_slack_cells, int num_threads = 0,
                                   PyObject *map_id = nullptr) {
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_witness_gate_batch: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    // Accept (H,W) or (M,H,W) for the three surfaces; take() pins the rank, so
    // probe the risk array first and use the same rank for all three.
    auto take_any = [&](PyObject *o, int typ) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, 2, 3, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_witness_gate_batch: an input array had the wrong dtype/rank "
             "(want (H,W) or (M,H,W))");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *ra = take_any(risk, NPY_FLOAT);
    PyArrayObject *ha = take_any(gate_hard, NPY_UINT8);
    PyArrayObject *ca = take_any(clear_m, NPY_FLOAT);
    PyArrayObject *pa = take(pos_rc, NPY_DOUBLE, 2);
    PyArrayObject *ga = take(goal_rc, NPY_DOUBLE, 2);
    const int rank = PyArray_NDIM(ra);
    if (PyArray_NDIM(ha) != rank || PyArray_NDIM(ca) != rank)
      fail("pycvc.nav_witness_gate_batch: risk/gate_hard/clear_m must have the same rank");
    const int Mplanes = (rank == 3) ? static_cast<int>(PyArray_DIM(ra, 0)) : 1;
    const int rows = static_cast<int>(PyArray_DIM(ra, rank - 2));
    const int cols = static_cast<int>(PyArray_DIM(ra, rank - 1));
    const int N = static_cast<int>(PyArray_DIM(pa, 0));
    for (PyArrayObject *a : {ha, ca})
      if ((rank == 3 && PyArray_DIM(a, 0) != Mplanes) || PyArray_DIM(a, rank - 2) != rows ||
          PyArray_DIM(a, rank - 1) != cols)
        fail("pycvc.nav_witness_gate_batch: risk/gate_hard/clear_m shapes differ");
    if (PyArray_DIM(pa, 1) != 2 || PyArray_DIM(ga, 0) != N || PyArray_DIM(ga, 1) != 2)
      fail("pycvc.nav_witness_gate_batch: pos_rc/goal_rc must be (N,2)");
    const int *mid = nullptr;
    if (map_id && map_id != Py_None) {
      PyArrayObject *ma = take(map_id, NPY_INT32, 1);
      if (PyArray_DIM(ma, 0) != N)
        fail("pycvc.nav_witness_gate_batch: map_id must be (N,) int32");
      mid = static_cast<const int *>(PyArray_DATA(ma));
      for (int i = 0; i < N; ++i)
        if (mid[i] < 0 || mid[i] >= Mplanes)
          fail("pycvc.nav_witness_gate_batch: a map_id is outside [0, M)");
    } else if (Mplanes > 1) {
      fail("pycvc.nav_witness_gate_batch: grouped (M,H,W) surfaces need a map_id — without one "
           "every agent would silently gate against plane 0");
    }
    cvc::nav::gate_params gp;
    gp.primitive_count = primitive_count;
    gp.horizon_cells = horizon_cells;
    gp.hard_margin_m = hard_margin_m;
    gp.improvement_margin = improvement_margin;
    gp.material_trigger = material_trigger;
    gp.progress_slack_cells = progress_slack_cells;
    std::vector<std::uint8_t> act(N);
    std::vector<double> nom(N), best(N);
    std::vector<std::int32_t> cnt(N);
    const float *rd = static_cast<const float *>(PyArray_DATA(ra));
    const std::uint8_t *hd = static_cast<const std::uint8_t *>(PyArray_DATA(ha));
    const float *cd = static_cast<const float *>(PyArray_DATA(ca));
    const double *pd = static_cast<const double *>(PyArray_DATA(pa));
    const double *gd = static_cast<const double *>(PyArray_DATA(ga));
    Py_BEGIN_ALLOW_THREADS cvc::nav::witness_gate_batch(rd, hd, cd, rows, cols, pd, gd, N, gp,
                                                        act.data(), nom.data(), best.data(),
                                                        cnt.data(), num_threads, mid);
    Py_END_ALLOW_THREADS for (PyArrayObject *h : hold) Py_DECREF(h);
    std::vector<double> out(static_cast<std::size_t>(N) * 4);
    for (int i = 0; i < N; ++i) {
      out[4 * i + 0] = act[i] ? 1.0 : 0.0;
      out[4 * i + 1] = nom[i];
      out[4 * i + 2] = best[i];
      out[4 * i + 3] = static_cast<double>(cnt[i]);
    }
    return pycvc_nav_view<double>(std::move(out), {(long)N, 4}, DType::Float64);
  }

  // (M,6,H,W) f32 material stack sampled at (N,2) f32 normalized positions ->
  // (N,6) f32 [risk, phi_m, grad_rx, grad_ry, grad_px, grad_py]. FLOAT tier
  // (the sdf_sample op chain). GIL released.
  // `map_id` ([N] int32, optional) picks each agent's material plane in the
  // (M,6,H,W) stack. Omit it (None) ONLY for a shared single-plane field: the
  // C++ reads plane 0 for every agent when map_id is null, so passing a grouped
  // stack without it silently samples the wrong plane rather than failing.
  ArrayView nav_material_sample(PyObject *field, double min_x, double min_y, double max_x,
                                double max_y, double cx, double cy, double scale, PyObject *on,
                                int num_threads = 0, PyObject *map_id = nullptr) {
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_material_sample: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *fa = take(field, NPY_FLOAT, 4);
    PyArrayObject *oa = take(on, NPY_FLOAT, 2);
    if (PyArray_DIM(fa, 1) != 6)
      fail("pycvc.nav_material_sample: field must be (M,6,H,W)");
    const int N = static_cast<int>(PyArray_DIM(oa, 0));
    if (PyArray_DIM(oa, 1) != 2)
      fail("pycvc.nav_material_sample: on must be (N,2)");
    const int Mplanes = static_cast<int>(PyArray_DIM(fa, 0));
    const int *mid = nullptr;
    if (map_id && map_id != Py_None) {
      PyArrayObject *ma = take(map_id, NPY_INT32, 1);
      if (PyArray_DIM(ma, 0) != N)
        fail("pycvc.nav_material_sample: map_id must be (N,) int32");
      mid = static_cast<const int *>(PyArray_DATA(ma));
      for (int i = 0; i < N; ++i)
        if (mid[i] < 0 || mid[i] >= Mplanes)
          fail("pycvc.nav_material_sample: a map_id is outside [0, M)");
    } else if (Mplanes > 1) {
      fail("pycvc.nav_material_sample: field has M>1 planes but no map_id — every agent would "
           "silently sample plane 0; pass map_id, or a single-plane (1,6,H,W) field");
    }
    cvc::nav::material_stack ms;
    ms.data = static_cast<const float *>(PyArray_DATA(fa));
    ms.M = Mplanes;
    ms.H = static_cast<int>(PyArray_DIM(fa, 2));
    ms.W = static_cast<int>(PyArray_DIM(fa, 3));
    ms.mnx = min_x;
    ms.mny = min_y;
    ms.mxx = max_x;
    ms.mxy = max_y;
    ms.cx = cx;
    ms.cy = cy;
    ms.S = scale;
    std::vector<float> risk(N), phi(N), gr(static_cast<std::size_t>(2) * N),
        gp(static_cast<std::size_t>(2) * N);
    const float *ond = static_cast<const float *>(PyArray_DATA(oa));
    Py_BEGIN_ALLOW_THREADS cvc::nav::material_sample(ms, ond, N, mid, risk.data(), phi.data(),
                                                     gr.data(), gp.data(), num_threads);
    Py_END_ALLOW_THREADS for (PyArrayObject *h : hold) Py_DECREF(h);
    std::vector<float> out(static_cast<std::size_t>(N) * 6);
    for (int i = 0; i < N; ++i) {
      out[6 * i + 0] = risk[i];
      out[6 * i + 1] = phi[i];
      out[6 * i + 2] = gr[2 * i];
      out[6 * i + 3] = gr[2 * i + 1];
      out[6 * i + 4] = gp[2 * i];
      out[6 * i + 5] = gp[2 * i + 1];
    }
    return pycvc_nav_view<float>(std::move(out), {(long)N, 6}, DType::Float32);
  }

  // nav_bicycle_rollout with the material coupling: extra inputs are the
  // (Mm,6,H,W) material stack (same world transform as the field), the [N]
  // EFFECTIVE lam_soft (gate already multiplied in) and [N] lam_hard columns,
  // and the barrier constants. Returns the same (o, th, sp, minclr) tuple.
  PyObject *nav_bicycle_rollout_material(
      PyObject *field, PyObject *on, PyObject *th, PyObject *sp, PyObject *goal, PyObject *al,
      PyObject *be, PyObject *ga, PyObject *mat_field, PyObject *lam_soft, PyObject *lam_hard,
      double mat_k_sharp, double mat_d_hat_m, PyObject *map_id, double min_x, double min_y,
      double max_x, double max_y, double cx, double cy, double scale, double rr, double d_hat,
      double dt, double vmax, double L, double delta_max, double a_max, double a_lat_max,
      double k_steer, int nsub, int allow_reverse, int num_threads = 0,
      PyObject *body_offsets = nullptr, double body_rr = 0.0, double body_gain = 1.0,
      double track_width = 0.0, PyObject *grip = nullptr) {
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_bicycle_rollout_material: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *fa = take(field, NPY_FLOAT, 4);
    PyArrayObject *oa = take(on, NPY_FLOAT, 2);
    PyArrayObject *ta = take(th, NPY_FLOAT, 1);
    PyArrayObject *sa = take(sp, NPY_FLOAT, 1);
    PyArrayObject *gla = take(goal, NPY_FLOAT, 2);
    PyArrayObject *aa = take(al, NPY_FLOAT, 1);
    PyArrayObject *ba = take(be, NPY_FLOAT, 1);
    PyArrayObject *gaa = take(ga, NPY_FLOAT, 1);
    PyArrayObject *ma = take(mat_field, NPY_FLOAT, 4);
    PyArrayObject *lsa = take(lam_soft, NPY_FLOAT, 1);
    PyArrayObject *lha = take(lam_hard, NPY_FLOAT, 1);
    const int M = static_cast<int>(PyArray_DIM(fa, 0));
    const int N = static_cast<int>(PyArray_DIM(oa, 0));
    if (PyArray_DIM(fa, 1) != 3)
      fail("pycvc.nav_bicycle_rollout_material: field must be (M,3,H,W)");
    if (PyArray_DIM(ma, 1) != 6)
      fail("pycvc.nav_bicycle_rollout_material: mat_field must be (Mm,6,H,W)");
    if (PyArray_DIM(oa, 1) != 2 || PyArray_DIM(ta, 0) != N || PyArray_DIM(sa, 0) != N ||
        PyArray_DIM(gla, 0) != N || PyArray_DIM(gla, 1) != 2 || PyArray_DIM(aa, 0) != N ||
        PyArray_DIM(ba, 0) != N || PyArray_DIM(gaa, 0) != N || PyArray_DIM(lsa, 0) != N ||
        PyArray_DIM(lha, 0) != N)
      fail("pycvc.nav_bicycle_rollout_material: pose / coeff / lambda arrays must all be length N");
    const int Mm = static_cast<int>(PyArray_DIM(ma, 0));
    const int *mid = nullptr;
    if (map_id && map_id != Py_None) {
      PyArrayObject *mia = take(map_id, NPY_INT32, 1);
      if (PyArray_DIM(mia, 0) != N)
        fail("pycvc.nav_bicycle_rollout_material: map_id must be (N,)");
      const std::int32_t *m = static_cast<const std::int32_t *>(PyArray_DATA(mia));
      for (int i = 0; i < N; ++i)
        if (m[i] < 0 || m[i] >= M || (Mm > 1 && m[i] >= Mm))
          fail("pycvc.nav_bicycle_rollout_material: map_id has an out-of-range plane index");
      mid = m;
    }
    npy_intp d2[2] = {N, 2}, d1 = N;
    PyObject *oo = PyArray_SimpleNew(2, d2, NPY_FLOAT);
    PyObject *to = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *so = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *mc = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    if (!oo || !to || !so || !mc) {
      Py_XDECREF(oo);
      Py_XDECREF(to);
      Py_XDECREF(so);
      Py_XDECREF(mc);
      fail("pycvc.nav_bicycle_rollout_material: output alloc failed");
    }
    float *ood = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(oo)));
    float *tod = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(to)));
    float *sod = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(so)));
    float *mcd = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(mc)));
    std::memcpy(ood, PyArray_DATA(oa), sizeof(float) * 2 * N);
    std::memcpy(tod, PyArray_DATA(ta), sizeof(float) * N);
    std::memcpy(sod, PyArray_DATA(sa), sizeof(float) * N);
    cvc::nav::field_stack fs;
    fs.data = static_cast<const float *>(PyArray_DATA(fa));
    fs.M = M;
    fs.H = static_cast<int>(PyArray_DIM(fa, 2));
    fs.W = static_cast<int>(PyArray_DIM(fa, 3));
    fs.mnx = min_x;
    fs.mny = min_y;
    fs.mxx = max_x;
    fs.mxy = max_y;
    fs.cx = cx;
    fs.cy = cy;
    fs.S = scale;
    cvc::nav::material_stack ms;
    ms.data = static_cast<const float *>(PyArray_DATA(ma));
    ms.M = Mm;
    ms.H = static_cast<int>(PyArray_DIM(ma, 2));
    ms.W = static_cast<int>(PyArray_DIM(ma, 3));
    ms.mnx = min_x;
    ms.mny = min_y;
    ms.mxx = max_x;
    ms.mxy = max_y;
    ms.cx = cx;
    ms.cy = cy;
    ms.S = scale;
    cvc::nav::material_drive md;
    md.stack = &ms;
    md.lam_soft = static_cast<const float *>(PyArray_DATA(lsa));
    md.lam_hard = static_cast<const float *>(PyArray_DATA(lha));
    md.k_sharp = static_cast<float>(mat_k_sharp);
    md.d_hat_m = static_cast<float>(mat_d_hat_m);
    cvc::nav::veh_params v;
    v.rr = static_cast<float>(rr);
    v.d_hat = static_cast<float>(d_hat);
    v.dt = static_cast<float>(dt);
    v.vmax = static_cast<float>(vmax);
    v.L = static_cast<float>(L);
    v.delta_max = static_cast<float>(delta_max);
    v.a_max = static_cast<float>(a_max);
    v.a_lat_max = static_cast<float>(a_lat_max);
    v.k_steer = static_cast<float>(k_steer);
    v.nsub = nsub;
    v.allow_reverse = allow_reverse != 0;
    // Optional vehicle refinements; absent (None / 0) leaves the legacy drive
    // bit-for-bit. The arrays are borrowed for the call, kept alive by `hold`.
    v.body_rr = static_cast<float>(body_rr);
    v.body_gain = static_cast<float>(body_gain);
    v.track_width = static_cast<float>(track_width);
    if (body_offsets && body_offsets != Py_None) {
      PyArrayObject *boa = take(body_offsets, NPY_FLOAT, 1);
      v.body_offsets = static_cast<const float *>(PyArray_DATA(boa));
      v.n_body = static_cast<int>(PyArray_DIM(boa, 0));
      if (v.n_body > 0 && !(v.body_rr > 0.0f))
        fail("nav_bicycle_rollout: body_offsets needs a positive body_rr");
    }
    cvc::nav::friction_field gf;
    if (grip && grip != Py_None) {
      // The grip raster shares the FIELD's world frame — same bounds, center and
      // scale. Anything else would need its own seven constants on an already
      // long signature, and every caller builds both from one scenario anyway.
      PyArrayObject *gpa = take(grip, NPY_FLOAT, 2);
      gf.data = static_cast<const float *>(PyArray_DATA(gpa));
      gf.M = 1;
      gf.H = static_cast<int>(PyArray_DIM(gpa, 0));
      gf.W = static_cast<int>(PyArray_DIM(gpa, 1));
      gf.mnx = min_x;
      gf.mny = min_y;
      gf.mxx = max_x;
      gf.mxy = max_y;
      gf.cx = cx;
      gf.cy = cy;
      gf.S = scale;
      v.grip = &gf;
    }
    const float *gld = static_cast<const float *>(PyArray_DATA(gla));
    const float *ald = static_cast<const float *>(PyArray_DATA(aa));
    const float *bed = static_cast<const float *>(PyArray_DATA(ba));
    const float *gad = static_cast<const float *>(PyArray_DATA(gaa));
    Py_BEGIN_ALLOW_THREADS cvc::nav::bicycle_rollout_material(fs, ood, tod, sod, gld, ald, bed, gad,
                                                              N, mid, v, md, mcd, num_threads);
    Py_END_ALLOW_THREADS for (PyArrayObject *h : hold) Py_DECREF(h);
    PyObject *tuple = PyTuple_Pack(4, oo, to, so, mc);
    Py_DECREF(oo);
    Py_DECREF(to);
    Py_DECREF(so);
    Py_DECREF(mc);
    return tuple;
  }

  // The FUSED torch-free material drive: nav_drive_step (loads the coef_mlp from
  // weights_path, samples -> coef_feats -> forward -> bicycle) plus the material
  // coupling of nav_bicycle_rollout_material. This is what a torch-free host (or
  // GRL-SNAM's GRL_SNAM_NAV_DRIVE=native) calls to drive material-aware agents
  // without libtorch. risk_governor / risk_vmin / risk_onset / risk_lookahead / risk_probes:
  // veh_params' risk governor (off by default; speeds and the look-ahead normalized). Returns
  // fresh (o (N,2), th (N,), sp (N,), minclr (N,)) f32.
  PyObject *nav_drive_step_material(PyObject *field, PyObject *on, PyObject *th, PyObject *sp,
                                    PyObject *carrot, const char *weights_path, PyObject *mat_field,
                                    PyObject *lam_soft, PyObject *lam_hard, double mat_k_sharp,
                                    double mat_d_hat_m, PyObject *map_id, double min_x,
                                    double min_y, double max_x, double max_y, double cx, double cy,
                                    double scale, double rr, double d_hat, double dt, double vmax,
                                    double L, double delta_max, double a_max, double a_lat_max,
                                    double k_steer, int nsub, int allow_reverse,
                                    int num_threads = 0, int risk_governor = 0,
                                    double risk_vmin = 0.0, double risk_onset = 0.3,
                                    double risk_lookahead = 0.0, int risk_probes = 3) {
    std::vector<PyArrayObject *> hold;
    auto fail = [&](const char *msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("pycvc.nav_drive_step_material: an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *fa = take(field, NPY_FLOAT, 4);
    PyArrayObject *oa = take(on, NPY_FLOAT, 2);
    PyArrayObject *ta = take(th, NPY_FLOAT, 1);
    PyArrayObject *sa = take(sp, NPY_FLOAT, 1);
    PyArrayObject *ca = take(carrot, NPY_FLOAT, 2);
    PyArrayObject *ma = take(mat_field, NPY_FLOAT, 4);
    PyArrayObject *lsa = take(lam_soft, NPY_FLOAT, 1);
    PyArrayObject *lha = take(lam_hard, NPY_FLOAT, 1);
    const int M = static_cast<int>(PyArray_DIM(fa, 0));
    const int N = static_cast<int>(PyArray_DIM(oa, 0));
    if (PyArray_DIM(fa, 1) != 3)
      fail("pycvc.nav_drive_step_material: field must be (M,3,H,W)");
    if (PyArray_DIM(ma, 1) != 6)
      fail("pycvc.nav_drive_step_material: mat_field must be (Mm,6,H,W)");
    if (PyArray_DIM(oa, 1) != 2 || PyArray_DIM(ta, 0) != N || PyArray_DIM(sa, 0) != N ||
        PyArray_DIM(ca, 0) != N || PyArray_DIM(ca, 1) != 2 || PyArray_DIM(lsa, 0) != N ||
        PyArray_DIM(lha, 0) != N)
      fail("pycvc.nav_drive_step_material: pose / carrot / lambda arrays must all be length N");
    const int Mm = static_cast<int>(PyArray_DIM(ma, 0));
    const int *mid = nullptr;
    if (map_id && map_id != Py_None) {
      PyArrayObject *mia = take(map_id, NPY_INT32, 1);
      if (PyArray_DIM(mia, 0) != N)
        fail("pycvc.nav_drive_step_material: map_id must be (N,)");
      const std::int32_t *m = static_cast<const std::int32_t *>(PyArray_DATA(mia));
      for (int i = 0; i < N; ++i)
        if (m[i] < 0 || m[i] >= M || (Mm > 1 && m[i] >= Mm))
          fail("pycvc.nav_drive_step_material: map_id has an out-of-range plane index");
      mid = m;
    }
    cvc::nav::coef_mlp model = cvc::nav::coef_mlp::load(weights_path); // throws on bad/stale file

    npy_intp d2[2] = {N, 2}, d1 = N;
    PyObject *oo = PyArray_SimpleNew(2, d2, NPY_FLOAT);
    PyObject *to = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *so = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *mc = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    if (!oo || !to || !so || !mc) {
      Py_XDECREF(oo);
      Py_XDECREF(to);
      Py_XDECREF(so);
      Py_XDECREF(mc);
      fail("pycvc.nav_drive_step_material: output alloc failed");
    }
    float *ood = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(oo)));
    float *tod = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(to)));
    float *sod = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(so)));
    float *mcd = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(mc)));
    std::memcpy(ood, PyArray_DATA(oa), sizeof(float) * 2 * N);
    std::memcpy(tod, PyArray_DATA(ta), sizeof(float) * N);
    std::memcpy(sod, PyArray_DATA(sa), sizeof(float) * N);

    cvc::nav::field_stack fs;
    fs.data = static_cast<const float *>(PyArray_DATA(fa));
    fs.M = M;
    fs.H = static_cast<int>(PyArray_DIM(fa, 2));
    fs.W = static_cast<int>(PyArray_DIM(fa, 3));
    fs.mnx = min_x;
    fs.mny = min_y;
    fs.mxx = max_x;
    fs.mxy = max_y;
    fs.cx = cx;
    fs.cy = cy;
    fs.S = scale;
    cvc::nav::material_stack ms;
    ms.data = static_cast<const float *>(PyArray_DATA(ma));
    ms.M = Mm;
    ms.H = static_cast<int>(PyArray_DIM(ma, 2));
    ms.W = static_cast<int>(PyArray_DIM(ma, 3));
    ms.mnx = min_x;
    ms.mny = min_y;
    ms.mxx = max_x;
    ms.mxy = max_y;
    ms.cx = cx;
    ms.cy = cy;
    ms.S = scale;
    cvc::nav::material_drive md;
    md.stack = &ms;
    md.lam_soft = static_cast<const float *>(PyArray_DATA(lsa));
    md.lam_hard = static_cast<const float *>(PyArray_DATA(lha));
    md.k_sharp = static_cast<float>(mat_k_sharp);
    md.d_hat_m = static_cast<float>(mat_d_hat_m);
    cvc::nav::veh_params v;
    v.rr = static_cast<float>(rr);
    v.d_hat = static_cast<float>(d_hat);
    v.dt = static_cast<float>(dt);
    v.vmax = static_cast<float>(vmax);
    v.L = static_cast<float>(L);
    v.delta_max = static_cast<float>(delta_max);
    v.a_max = static_cast<float>(a_max);
    v.a_lat_max = static_cast<float>(a_lat_max);
    v.k_steer = static_cast<float>(k_steer);
    v.nsub = nsub;
    v.allow_reverse = allow_reverse != 0;
    v.risk_governor = risk_governor != 0;
    v.risk_vmin = static_cast<float>(risk_vmin);
    v.risk_onset = static_cast<float>(risk_onset);
    v.risk_lookahead = static_cast<float>(risk_lookahead);
    v.risk_probes = risk_probes;
    const float *cad = static_cast<const float *>(PyArray_DATA(ca));
    Py_BEGIN_ALLOW_THREADS cvc::nav::drive_step_material(fs, ood, tod, sod, cad, model, N, mid, v,
                                                         md, mcd, num_threads);
    Py_END_ALLOW_THREADS for (PyArrayObject *h : hold) Py_DECREF(h);
    PyObject *tuple = PyTuple_Pack(4, oo, to, so, mc);
    Py_DECREF(oo);
    Py_DECREF(to);
    Py_DECREF(so);
    Py_DECREF(mc);
    return tuple;
  }

  // True when this pycvc has the CUDA drive AND a device is present (cvc::nav::
  // drive_cuda_available); false in a build without CUDA. A caller or a test skips on it rather
  // than dying in cudaMalloc.
  bool nav_drive_cuda_available() { return cvc::nav::drive_cuda_available(); }

  // The fused GPU drive with everything the CPU drive applies (cvc::nav::drive_step_material_cuda
  // / drive_step_cuda): nav_drive_step_material's arguments, without map_id (the GPU drive reads
  // plane 0, so field and mat_field must be one plane each), plus optional
  //   - mat_field None: no material stack (drive_step_cuda); lam_soft / lam_hard None when the
  //     net's lam heads supply them (or there is no material);
  //   - lam_soft_scale / lam_hard_scale: the authority levers on a lam-head net's weights;
  //   - grip (H,W): mu; terrain (6,H,W): the terrain's material planes (grade cost, infeasible
  //     phi and their gradients) with ter_lam_soft / ter_lam_hard / ter_k_sharp / ter_d_hat_m
  //     (terrain_drive's defaults: weights 0, so only the risk and slope columns read it);
  //     slope (2,H,W): dz/dx, dz/dy for the governors, with gravity (normalized / s^2);
  //   - risk_governor / risk_vmin / risk_onset / risk_lookahead / risk_probes: veh_params' risk
  //     governor over the material stack and the terrain (off by default);
  //   - telemetry: nonzero returns a fifth element, a dict of (N,) arrays named as
  //     drive_telemetry's fields (binding uint8; U_nav's terms as u_goal, u_barrier, u_soft,
  //     u_hard, u_terrain).
  // Every raster shares the field's world frame, as the grip raster does in nav_bicycle_rollout.
  // Returns fresh (o (N,2), th (N,), sp (N,), minclr (N,)[, telemetry]) f32. Present always;
  // raises if this pycvc was built without CUDA.
  PyObject *nav_drive_step_material_cuda(
      PyObject *field, PyObject *on, PyObject *th, PyObject *sp, PyObject *carrot,
      const char *weights_path, PyObject *mat_field, PyObject *lam_soft, PyObject *lam_hard,
      double mat_k_sharp, double mat_d_hat_m, double min_x, double min_y, double max_x,
      double max_y, double cx, double cy, double scale, double rr, double d_hat, double dt,
      double vmax, double L, double delta_max, double a_max, double a_lat_max, double k_steer,
      int nsub, int allow_reverse, double lam_soft_scale = 1.0, double lam_hard_scale = 1.0,
      PyObject *grip = nullptr, PyObject *terrain = nullptr, double ter_lam_soft = 0.0,
      double ter_lam_hard = 0.0, double ter_k_sharp = 1.25, double ter_d_hat_m = 12.0,
      PyObject *slope = nullptr, double gravity = 0.0, int telemetry = 0, int risk_governor = 0,
      double risk_vmin = 0.0, double risk_onset = 0.3, double risk_lookahead = 0.0,
      int risk_probes = 3) {
#ifdef CVC_USING_CUDA
    const char *who = "pycvc.nav_drive_step_material_cuda";
    std::vector<PyArrayObject *> hold;
    std::string err;
    auto fail = [&](const std::string &msg) {
      for (PyArrayObject *h : hold)
        Py_DECREF(h);
      throw std::invalid_argument(std::string(who) + ": " + msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        fail("an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    auto given = [](PyObject *o) { return o && o != Py_None; };
    PyArrayObject *fa = take(field, NPY_FLOAT, 4);
    PyArrayObject *oa = take(on, NPY_FLOAT, 2);
    PyArrayObject *ta = take(th, NPY_FLOAT, 1);
    PyArrayObject *sa = take(sp, NPY_FLOAT, 1);
    PyArrayObject *ca = take(carrot, NPY_FLOAT, 2);
    const int N = static_cast<int>(PyArray_DIM(oa, 0));
    const int H = static_cast<int>(PyArray_DIM(fa, 2)), W = static_cast<int>(PyArray_DIM(fa, 3));
    if (PyArray_DIM(fa, 0) != 1 || PyArray_DIM(fa, 1) != 3)
      fail("field must be (1,3,H,W): the GPU drive reads plane 0");
    if (PyArray_DIM(oa, 1) != 2 || PyArray_DIM(ta, 0) != N || PyArray_DIM(sa, 0) != N ||
        PyArray_DIM(ca, 0) != N || PyArray_DIM(ca, 1) != 2)
      fail("pose / carrot arrays must all be length N");
    auto frame = [&](auto &g) {
      g.mnx = min_x;
      g.mny = min_y;
      g.mxx = max_x;
      g.mxy = max_y;
      g.cx = cx;
      g.cy = cy;
      g.S = scale;
    };
    auto stack6 = [&](PyObject *o, cvc::nav::material_stack &ms, const char *what) {
      PyArrayObject *a = take(o, NPY_FLOAT, 4);
      if (PyArray_DIM(a, 0) != 1 || PyArray_DIM(a, 1) != 6)
        fail(std::string(what) + " must be (1,6,H,W)");
      ms.data = static_cast<const float *>(PyArray_DATA(a));
      ms.M = 1;
      ms.H = static_cast<int>(PyArray_DIM(a, 2));
      ms.W = static_cast<int>(PyArray_DIM(a, 3));
      frame(ms);
    };
    auto column = [&](PyObject *o, const char *what) -> const float * {
      if (!given(o))
        return nullptr;
      PyArrayObject *a = take(o, NPY_FLOAT, 1);
      if (PyArray_DIM(a, 0) != N)
        fail(std::string(what) + " must be (N,)");
      return static_cast<const float *>(PyArray_DATA(a));
    };

    cvc::nav::field_stack fs;
    fs.data = static_cast<const float *>(PyArray_DATA(fa));
    fs.M = 1;
    fs.H = H;
    fs.W = W;
    frame(fs);
    cvc::nav::material_stack ms{}, ts{};
    cvc::nav::material_drive md;
    if (given(mat_field)) {
      stack6(mat_field, ms, "mat_field");
      md.stack = &ms;
      md.lam_soft = column(lam_soft, "lam_soft");
      md.lam_hard = column(lam_hard, "lam_hard");
      md.k_sharp = static_cast<float>(mat_k_sharp);
      md.d_hat_m = static_cast<float>(mat_d_hat_m);
      md.lam_soft_scale = static_cast<float>(lam_soft_scale);
      md.lam_hard_scale = static_cast<float>(lam_hard_scale);
    }
    cvc::nav::veh_params v;
    v.rr = static_cast<float>(rr);
    v.d_hat = static_cast<float>(d_hat);
    v.dt = static_cast<float>(dt);
    v.vmax = static_cast<float>(vmax);
    v.L = static_cast<float>(L);
    v.delta_max = static_cast<float>(delta_max);
    v.a_max = static_cast<float>(a_max);
    v.a_lat_max = static_cast<float>(a_lat_max);
    v.k_steer = static_cast<float>(k_steer);
    v.nsub = nsub;
    v.allow_reverse = allow_reverse != 0;
    cvc::nav::friction_field gf, sf;
    if (given(grip)) {
      PyArrayObject *gpa = take(grip, NPY_FLOAT, 2);
      gf.data = static_cast<const float *>(PyArray_DATA(gpa));
      gf.M = 1;
      gf.H = static_cast<int>(PyArray_DIM(gpa, 0));
      gf.W = static_cast<int>(PyArray_DIM(gpa, 1));
      frame(gf);
      v.grip = &gf;
    }
    cvc::nav::terrain_drive td;
    if (given(terrain)) {
      stack6(terrain, ts, "terrain");
      td.stack = &ts;
      td.lam_soft = static_cast<float>(ter_lam_soft);
      td.lam_hard = static_cast<float>(ter_lam_hard);
      td.k_sharp = static_cast<float>(ter_k_sharp);
      td.d_hat_m = static_cast<float>(ter_d_hat_m);
      v.terrain = &td;
    }
    if (given(slope)) {
      PyArrayObject *spa = take(slope, NPY_FLOAT, 3);
      if (PyArray_DIM(spa, 0) != 2)
        fail("slope must be (2,H,W): dz/dx, then dz/dy");
      sf.data = static_cast<const float *>(PyArray_DATA(spa));
      sf.M = 2;
      sf.H = static_cast<int>(PyArray_DIM(spa, 1));
      sf.W = static_cast<int>(PyArray_DIM(spa, 2));
      frame(sf);
      v.slope = &sf;
      v.gravity = static_cast<float>(gravity);
    }
    v.risk_governor = risk_governor != 0;
    v.risk_vmin = static_cast<float>(risk_vmin);
    v.risk_onset = static_cast<float>(risk_onset);
    v.risk_lookahead = static_cast<float>(risk_lookahead);
    v.risk_probes = risk_probes;
    cvc::nav::coef_mlp model = cvc::nav::coef_mlp::load(weights_path); // throws on bad/stale file

    npy_intp d2[2] = {N, 2}, d1 = N;
    PyObject *oo = PyArray_SimpleNew(2, d2, NPY_FLOAT);
    PyObject *to = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *so = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    PyObject *mc = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
    if (!oo || !to || !so || !mc) {
      Py_XDECREF(oo);
      Py_XDECREF(to);
      Py_XDECREF(so);
      Py_XDECREF(mc);
      fail("output alloc failed");
    }
    float *ood = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(oo)));
    float *tod = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(to)));
    float *sod = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(so)));
    float *mcd = static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(mc)));
    std::memcpy(ood, PyArray_DATA(oa), sizeof(float) * 2 * N);
    std::memcpy(tod, PyArray_DATA(ta), sizeof(float) * N);
    std::memcpy(sod, PyArray_DATA(sa), sizeof(float) * N);
    std::vector<cvc::nav::drive_telemetry> tel(telemetry ? N : 0);
    const float *cad = static_cast<const float *>(PyArray_DATA(ca));
    // The drive refuses what it cannot apply by throwing; catch it here, with the GIL released,
    // and raise once the GIL is back.
    Py_BEGIN_ALLOW_THREADS try {
      cvc::nav::drive_telemetry *tp = telemetry ? tel.data() : nullptr;
      if (md.stack)
        cvc::nav::drive_step_material_cuda(fs, ood, tod, sod, cad, model, N, v, md, mcd, tp);
      else
        cvc::nav::drive_step_cuda(fs, ood, tod, sod, cad, model, N, v, mcd, tp);
    } catch (const std::exception &e) {
      err = e.what();
    }
    Py_END_ALLOW_THREADS if (!err.empty()) {
      Py_DECREF(oo);
      Py_DECREF(to);
      Py_DECREF(so);
      Py_DECREF(mc);
      fail(err);
    }
    for (PyArrayObject *h : hold)
      Py_DECREF(h);
    PyObject *tuple = nullptr;
    if (!telemetry) {
      tuple = PyTuple_Pack(4, oo, to, so, mc);
    } else {
      PyObject *dict = pycvc_telemetry::to_dict(tel.data(), N);
      tuple = PyTuple_Pack(5, oo, to, so, mc, dict);
      Py_DECREF(dict);
    }
    Py_DECREF(oo);
    Py_DECREF(to);
    Py_DECREF(so);
    Py_DECREF(mc);
    return tuple;
#else
    (void)field;
    (void)on;
    (void)th;
    (void)sp;
    (void)carrot;
    (void)weights_path;
    (void)mat_field;
    (void)lam_soft;
    (void)lam_hard;
    (void)grip;
    (void)terrain;
    (void)slope;
    throw std::runtime_error(
        "pycvc.nav_drive_step_material_cuda: this pycvc was built without CUDA");
#endif
  }

// Learned material coefficient network forward (cvc::nav::coef_energy_net).
// Batched over n agents with ragged obstacle lists. Inputs: weights_path
// (.cvcnm), obs_feats (total,6) f32, obs_mask (total,) u8, obs_offsets (n+1,)
// i32, goal_feats (n,4) f32, risk_patch (n,2,P,P) f32. Returns tuple
// (alphas (total,), beta (n,), gamma (n,), lam_soft (n,), lam_hard (n,),
// mu_lat (n,)) f32. Float-equivalent to the torch CoefEnergyNetMaterial (math
// attention path). GIL released across the compute.
PyObject *nav_matnet_forward(const char *weights_path, PyObject *obs_feats, PyObject *obs_mask,
                             PyObject *obs_offsets, PyObject *goal_feats, PyObject *risk_patch,
                             int num_threads = 0)
{
  std::vector<PyArrayObject *> hold;
  auto fail = [&](const char *msg) {
    for (PyArrayObject *h : hold)
      Py_DECREF(h);
    throw std::invalid_argument(msg);
  };
  auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
    PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
    if (!a)
      fail("pycvc.nav_matnet_forward: an input array had the wrong dtype/rank");
    hold.push_back(a);
    return a;
  };
  PyArrayObject *ofa = take(obs_feats, NPY_FLOAT, 2);
  PyArrayObject *oma = take(obs_mask, NPY_UINT8, 1);
  PyArrayObject *oo = take(obs_offsets, NPY_INT32, 1);
  PyArrayObject *gfa = take(goal_feats, NPY_FLOAT, 2);
  PyArrayObject *rpa = take(risk_patch, NPY_FLOAT, 4);
  const int total = static_cast<int>(PyArray_DIM(ofa, 0));
  const int n = static_cast<int>(PyArray_DIM(gfa, 0));
  const int P = static_cast<int>(PyArray_DIM(rpa, 2));
  if (PyArray_DIM(ofa, 1) != 6 || PyArray_DIM(oma, 0) != total || PyArray_DIM(oo, 0) != n + 1 ||
      PyArray_DIM(gfa, 1) != 4 || PyArray_DIM(rpa, 0) != n || PyArray_DIM(rpa, 3) != P)
    fail("pycvc.nav_matnet_forward: shape mismatch (obs (T,6) mask (T,) offs (n+1,) goal (n,4) "
         "patch (n,C,P,P))");
  const int *offs = static_cast<const int *>(PyArray_DATA(oo));
  if (offs[0] != 0 || offs[n] != total)
    fail("pycvc.nav_matnet_forward: obs_offsets must start at 0 and end at total");

  cvc::nav::coef_energy_net model = cvc::nav::coef_energy_net::load(weights_path);
  if (model.patch_size() != P)
    fail("pycvc.nav_matnet_forward: risk_patch P does not match the model's patch_size");
  if (PyArray_DIM(rpa, 1) != model.risk_channels())
    fail("pycvc.nav_matnet_forward: risk_patch channels do not match the model's (2, or 3 for a "
         "version-2 .cvcnm)");

  npy_intp dt = total, dn = n;
  PyObject *al = PyArray_SimpleNew(1, &dt, NPY_FLOAT);
  PyObject *be = PyArray_SimpleNew(1, &dn, NPY_FLOAT);
  PyObject *ga = PyArray_SimpleNew(1, &dn, NPY_FLOAT);
  PyObject *ls = PyArray_SimpleNew(1, &dn, NPY_FLOAT);
  PyObject *lh = PyArray_SimpleNew(1, &dn, NPY_FLOAT);
  PyObject *ml = PyArray_SimpleNew(1, &dn, NPY_FLOAT);
  if (!al || !be || !ga || !ls || !lh || !ml) {
    Py_XDECREF(al);
    Py_XDECREF(be);
    Py_XDECREF(ga);
    Py_XDECREF(ls);
    Py_XDECREF(lh);
    Py_XDECREF(ml);
    fail("pycvc.nav_matnet_forward: output alloc failed");
  }
  auto D = [](PyObject *o) {
    return static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(o)));
  };
  const float *ofd = static_cast<const float *>(PyArray_DATA(ofa));
  const std::uint8_t *omd = static_cast<const std::uint8_t *>(PyArray_DATA(oma));
  const float *gfd = static_cast<const float *>(PyArray_DATA(gfa));
  const float *rpd = static_cast<const float *>(PyArray_DATA(rpa));
  Py_BEGIN_ALLOW_THREADS
  model.forward_batch(ofd, omd, offs, n, gfd, rpd, P, D(al), D(be), D(ga), D(ls), D(lh), D(ml),
                      num_threads);
  Py_END_ALLOW_THREADS
  for (PyArrayObject *h : hold)
    Py_DECREF(h);
  PyObject *tup = PyTuple_Pack(6, al, be, ga, ls, lh, ml);
  Py_DECREF(al);
  Py_DECREF(be);
  Py_DECREF(ga);
  Py_DECREF(ls);
  Py_DECREF(lh);
  Py_DECREF(ml);
  return tup;
}

// The external force of the material entry points (cvc::nav::material_ext): optional
// arrays, None (or omitted) for none. Either a force patch, ext_patch (B,K,2,Hp,Wp) f32 on
// the rollout patch's grid with an optional schedule ext_patch_of_step (B,steps) i32, or
// per-step values ext_F (B,steps,2) f32 with an optional Jacobian ext_J (B,steps,4) f32.
// ext_steer is ext_force::steer. Everything is checked here, with the GIL held (the
// rollouts' own check would throw with the GIL released). `steps` is the stride of the
// per-step arrays; a VJP's g_fext output takes it, max(H) when neither array gives one.
struct MaterialExtArgs {
  std::vector<PyArrayObject *> hold;
  cvc::nav::material_ext e;
  bool on = false;

  MaterialExtArgs() = default;
  MaterialExtArgs(const MaterialExtArgs &) = delete;
  MaterialExtArgs &operator=(const MaterialExtArgs &) = delete;
  ~MaterialExtArgs() {
    for (PyArrayObject *h : hold)
      Py_DECREF(h);
  }
  const cvc::nav::material_ext *ptr() const { return on ? &e : nullptr; }

  static bool none(PyObject *o) { return o == nullptr || o == Py_None; }

  void bind(const char *who, int B, int Hp, int Wp, const int *H, PyObject *patch, PyObject *pos,
            PyObject *F, PyObject *J, int steer) {
    auto oops = [&](const std::string &msg) {
      throw std::invalid_argument(std::string("pycvc.") + who + ": " + msg);
    };
    auto take = [&](PyObject *o, int typ, int nd, const char *name) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        oops(std::string(name) + " had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    int max_H = 0;
    for (int b = 0; b < B; ++b)
      max_H = std::max(max_H, H[b]);
    if (none(patch) && none(F)) {
      if (!none(pos) || !none(J))
        oops("ext_patch_of_step needs ext_patch, and ext_J needs ext_F");
      return;
    }
    on = true;
    e.steer = steer;
    e.steps = max_H;
    if (!none(patch)) {
      PyArrayObject *pa = take(patch, NPY_FLOAT, 5, "ext_patch");
      if (PyArray_DIM(pa, 0) != B || PyArray_DIM(pa, 2) != 2 || PyArray_DIM(pa, 3) != Hp ||
          PyArray_DIM(pa, 4) != Wp)
        oops("ext_patch must be (B,K,2,Hp,Wp) on the rollout patch's grid");
      e.patch = static_cast<const float *>(PyArray_DATA(pa));
      e.K = static_cast<int>(PyArray_DIM(pa, 1));
      if (!none(pos)) {
        PyArrayObject *sa = take(pos, NPY_INT32, 2, "ext_patch_of_step");
        if (PyArray_DIM(sa, 0) != B)
          oops("ext_patch_of_step must be (B,steps)");
        e.patch_of_step = static_cast<const int *>(PyArray_DATA(sa));
        e.steps = static_cast<int>(PyArray_DIM(sa, 1));
      }
    }
    if (!none(F)) {
      PyArrayObject *fa = take(F, NPY_FLOAT, 3, "ext_F");
      if (PyArray_DIM(fa, 0) != B || PyArray_DIM(fa, 2) != 2)
        oops("ext_F must be (B,steps,2)");
      e.F = static_cast<const float *>(PyArray_DATA(fa));
      e.steps = static_cast<int>(PyArray_DIM(fa, 1));
      if (!none(J)) {
        PyArrayObject *ja = take(J, NPY_FLOAT, 3, "ext_J");
        if (PyArray_DIM(ja, 0) != B || PyArray_DIM(ja, 1) != e.steps || PyArray_DIM(ja, 2) != 4)
          oops("ext_J must be (B,steps,4), its steps ext_F's");
        e.J = static_cast<const float *>(PyArray_DATA(ja));
      }
    }
    cvc::nav::detail::validate_ext(e, B, max_H, nullptr, (std::string("pycvc.") + who).c_str());
  }
};

// Obstacle-list material surrogate rollout (cvc::nav::integrate_surrogate_material).
// The faithful torch-free integrator of the source material method (per-obstacle
// IPC barriers + soft/hard material forces + semi-implicit Euler). B agents, N
// padded obstacles (masked), 6-channel patch (B,6,Hp,Wp). Returns fresh
// (oT (B,2), vT (B,2), min_clear (B,), cum_risk (B,), hard_count (B,),
// arc_length (B,)) f32. GIL released.
PyObject *nav_integrate_surrogate_material(
    PyObject *o0, PyObject *v0, PyObject *goal, PyObject *C, PyObject *R, PyObject *mask,
    PyObject *alphas, PyObject *beta, PyObject *gamma, PyObject *lam_soft, PyObject *lam_hard,
    PyObject *rollout_patch, PyObject *rr, PyObject *d_hat, PyObject *dt, PyObject *H,
    double margin_factor, double mass, double d_hat_sdf, double k_sharp, int num_threads = 0,
    PyObject *ext_patch = nullptr, PyObject *ext_patch_of_step = nullptr,
    PyObject *ext_F = nullptr, PyObject *ext_J = nullptr, int ext_steer = 1)
{
  std::vector<PyArrayObject *> hold;
  auto fail = [&](const char *msg) {
    for (PyArrayObject *h : hold)
      Py_DECREF(h);
    throw std::invalid_argument(msg);
  };
  auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
    PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
    if (!a)
      fail("pycvc.nav_integrate_surrogate_material: an input array had the wrong dtype/rank");
    hold.push_back(a);
    return a;
  };
  PyArrayObject *o0a = take(o0, NPY_FLOAT, 2);
  PyArrayObject *v0a = take(v0, NPY_FLOAT, 2);
  PyArrayObject *ga = take(goal, NPY_FLOAT, 2);
  PyArrayObject *Ca = take(C, NPY_FLOAT, 3);
  PyArrayObject *Ra = take(R, NPY_FLOAT, 2);
  PyArrayObject *ma = take(mask, NPY_UINT8, 2);
  PyArrayObject *aa = take(alphas, NPY_FLOAT, 2);
  PyArrayObject *ba = take(beta, NPY_FLOAT, 1);
  PyArrayObject *gma = take(gamma, NPY_FLOAT, 1);
  PyArrayObject *lsa = take(lam_soft, NPY_FLOAT, 1);
  PyArrayObject *lha = take(lam_hard, NPY_FLOAT, 1);
  PyArrayObject *pa = take(rollout_patch, NPY_FLOAT, 4);
  PyArrayObject *rra = take(rr, NPY_FLOAT, 1);
  PyArrayObject *dha = take(d_hat, NPY_FLOAT, 1);
  PyArrayObject *dta = take(dt, NPY_FLOAT, 1);
  PyArrayObject *Ha = take(H, NPY_INT32, 1);
  const int B = static_cast<int>(PyArray_DIM(o0a, 0));
  const int N = static_cast<int>(PyArray_DIM(Ca, 1));
  const int Hp = static_cast<int>(PyArray_DIM(pa, 2));
  const int Wp = static_cast<int>(PyArray_DIM(pa, 3));
  if (PyArray_DIM(o0a, 1) != 2 || PyArray_DIM(v0a, 0) != B || PyArray_DIM(ga, 0) != B ||
      PyArray_DIM(Ca, 0) != B || PyArray_DIM(Ca, 2) != 2 || PyArray_DIM(Ra, 0) != B ||
      PyArray_DIM(Ra, 1) != N || PyArray_DIM(ma, 0) != B || PyArray_DIM(ma, 1) != N ||
      PyArray_DIM(aa, 0) != B || PyArray_DIM(aa, 1) != N || PyArray_DIM(ba, 0) != B ||
      PyArray_DIM(gma, 0) != B || PyArray_DIM(lsa, 0) != B || PyArray_DIM(lha, 0) != B ||
      PyArray_DIM(pa, 0) != B || PyArray_DIM(pa, 1) != 6 || PyArray_DIM(rra, 0) != B ||
      PyArray_DIM(dha, 0) != B || PyArray_DIM(dta, 0) != B || PyArray_DIM(Ha, 0) != B)
    fail("pycvc.nav_integrate_surrogate_material: shape mismatch");
  MaterialExtArgs ext;
  try {
    ext.bind("nav_integrate_surrogate_material", B, Hp, Wp,
             static_cast<const int *>(PyArray_DATA(Ha)), ext_patch, ext_patch_of_step, ext_F,
             ext_J, ext_steer);
  } catch (const std::exception &x) {
    fail(x.what());
  }

  npy_intp d2[2] = {B, 2}, d1 = B;
  PyObject *oo = PyArray_SimpleNew(2, d2, NPY_FLOAT);
  PyObject *vo = PyArray_SimpleNew(2, d2, NPY_FLOAT);
  PyObject *mco = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
  PyObject *cro = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
  PyObject *hco = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
  PyObject *alo = PyArray_SimpleNew(1, &d1, NPY_FLOAT);
  if (!oo || !vo || !mco || !cro || !hco || !alo) {
    Py_XDECREF(oo);
    Py_XDECREF(vo);
    Py_XDECREF(mco);
    Py_XDECREF(cro);
    Py_XDECREF(hco);
    Py_XDECREF(alo);
    fail("pycvc.nav_integrate_surrogate_material: output alloc failed");
  }
  auto D = [](PyObject *o) {
    return static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(o)));
  };
  std::memcpy(D(oo), PyArray_DATA(o0a), sizeof(float) * 2 * B);
  std::memcpy(D(vo), PyArray_DATA(v0a), sizeof(float) * 2 * B);
  cvc::nav::surrogate_material_params p;
  p.margin_factor = static_cast<float>(margin_factor);
  p.mass = static_cast<float>(mass);
  p.d_hat_sdf = static_cast<float>(d_hat_sdf);
  p.k_sharp = static_cast<float>(k_sharp);
  Py_BEGIN_ALLOW_THREADS
  cvc::nav::integrate_surrogate_material(
      D(oo), D(vo), static_cast<const float *>(PyArray_DATA(ga)),
      static_cast<const float *>(PyArray_DATA(Ca)), static_cast<const float *>(PyArray_DATA(Ra)),
      static_cast<const std::uint8_t *>(PyArray_DATA(ma)),
      static_cast<const float *>(PyArray_DATA(aa)), static_cast<const float *>(PyArray_DATA(ba)),
      static_cast<const float *>(PyArray_DATA(gma)), static_cast<const float *>(PyArray_DATA(lsa)),
      static_cast<const float *>(PyArray_DATA(lha)), static_cast<const float *>(PyArray_DATA(pa)),
      static_cast<const float *>(PyArray_DATA(rra)), static_cast<const float *>(PyArray_DATA(dha)),
      static_cast<const float *>(PyArray_DATA(dta)),
      static_cast<const int *>(PyArray_DATA(Ha)), B, N, Hp, Wp, p, D(mco), D(cro), D(hco), D(alo),
      num_threads, ext.ptr());
  Py_END_ALLOW_THREADS
  for (PyArrayObject *h : hold)
    Py_DECREF(h);
  PyObject *tup = PyTuple_Pack(6, oo, vo, mco, cro, hco, alo);
  Py_DECREF(oo);
  Py_DECREF(vo);
  Py_DECREF(mco);
  Py_DECREF(cro);
  Py_DECREF(hco);
  Py_DECREF(alo);
  return tup;
}

// The material rollout on the kinematic bicycle (cvc::nav::integrate_bicycle_material,
// P8b) and its VJP: the arrays the surrogate takes, with the start heading th0 (B,)
// and signed speed sp0 (B,) in place of v0, plus the vehicle limits. Shared argument
// handling for the two entry points below; every check runs before the GIL is
// released.
struct BikeRolloutArgs {
  std::vector<PyArrayObject *> hold;
  int B = 0, N = 0, Hp = 0, Wp = 0;
  const float *o0, *th0, *sp0, *goal, *C, *R, *alphas, *beta, *gamma, *lam_soft, *lam_hard,
      *patch, *rr, *d_hat, *dt;
  const std::uint8_t *mask;
  const int *H;
  cvc::nav::surrogate_material_params p;
  cvc::nav::bicycle_material_params v;

  BikeRolloutArgs() = default;
  BikeRolloutArgs(const BikeRolloutArgs &) = delete;
  BikeRolloutArgs &operator=(const BikeRolloutArgs &) = delete;
  ~BikeRolloutArgs() {
    for (PyArrayObject *h : hold)
      Py_DECREF(h);
  }

  PyArrayObject *take(const char *who, PyObject *o, int typ, int nd) {
    PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
    if (!a)
      throw std::invalid_argument(std::string("pycvc.") + who +
                                  ": an input array had the wrong dtype/rank");
    hold.push_back(a);
    return a;
  }

  void bind(const char *who, PyObject *o0_, PyObject *th0_, PyObject *sp0_, PyObject *goal_,
            PyObject *C_, PyObject *R_, PyObject *mask_, PyObject *alphas_, PyObject *beta_,
            PyObject *gamma_, PyObject *lam_soft_, PyObject *lam_hard_, PyObject *patch_,
            PyObject *rr_, PyObject *d_hat_, PyObject *dt_, PyObject *H_, double margin_factor,
            double mass, double d_hat_sdf, double k_sharp, double L, double delta_max,
            double a_max, double a_lat_max, double k_steer, double vmax, int allow_reverse) {
    PyArrayObject *o0a = take(who, o0_, NPY_FLOAT, 2), *tha = take(who, th0_, NPY_FLOAT, 1),
                  *spa = take(who, sp0_, NPY_FLOAT, 1), *ga = take(who, goal_, NPY_FLOAT, 2),
                  *Ca = take(who, C_, NPY_FLOAT, 3), *Ra = take(who, R_, NPY_FLOAT, 2),
                  *ma = take(who, mask_, NPY_UINT8, 2), *aa = take(who, alphas_, NPY_FLOAT, 2),
                  *ba = take(who, beta_, NPY_FLOAT, 1), *gma = take(who, gamma_, NPY_FLOAT, 1),
                  *lsa = take(who, lam_soft_, NPY_FLOAT, 1),
                  *lha = take(who, lam_hard_, NPY_FLOAT, 1),
                  *pa = take(who, patch_, NPY_FLOAT, 4), *rra = take(who, rr_, NPY_FLOAT, 1),
                  *dha = take(who, d_hat_, NPY_FLOAT, 1), *dta = take(who, dt_, NPY_FLOAT, 1),
                  *Ha = take(who, H_, NPY_INT32, 1);
    B = static_cast<int>(PyArray_DIM(o0a, 0));
    N = static_cast<int>(PyArray_DIM(Ca, 1));
    Hp = static_cast<int>(PyArray_DIM(pa, 2));
    Wp = static_cast<int>(PyArray_DIM(pa, 3));
    if (PyArray_DIM(o0a, 1) != 2 || PyArray_DIM(tha, 0) != B || PyArray_DIM(spa, 0) != B ||
        PyArray_DIM(ga, 0) != B || PyArray_DIM(Ca, 0) != B || PyArray_DIM(Ca, 2) != 2 ||
        PyArray_DIM(Ra, 0) != B || PyArray_DIM(Ra, 1) != N || PyArray_DIM(ma, 0) != B ||
        PyArray_DIM(ma, 1) != N || PyArray_DIM(aa, 0) != B || PyArray_DIM(aa, 1) != N ||
        PyArray_DIM(ba, 0) != B || PyArray_DIM(gma, 0) != B || PyArray_DIM(lsa, 0) != B ||
        PyArray_DIM(lha, 0) != B || PyArray_DIM(pa, 0) != B || PyArray_DIM(pa, 1) != 6 ||
        PyArray_DIM(rra, 0) != B || PyArray_DIM(dha, 0) != B || PyArray_DIM(dta, 0) != B ||
        PyArray_DIM(Ha, 0) != B)
      throw std::invalid_argument(std::string("pycvc.") + who + ": shape mismatch");
    auto F = [](PyArrayObject *a) { return static_cast<const float *>(PyArray_DATA(a)); };
    o0 = F(o0a);
    th0 = F(tha);
    sp0 = F(spa);
    goal = F(ga);
    C = F(Ca);
    R = F(Ra);
    mask = static_cast<const std::uint8_t *>(PyArray_DATA(ma));
    alphas = F(aa);
    beta = F(ba);
    gamma = F(gma);
    lam_soft = F(lsa);
    lam_hard = F(lha);
    patch = F(pa);
    rr = F(rra);
    d_hat = F(dha);
    dt = F(dta);
    H = static_cast<const int *>(PyArray_DATA(Ha));
    p.margin_factor = static_cast<float>(margin_factor);
    p.mass = static_cast<float>(mass);
    p.d_hat_sdf = static_cast<float>(d_hat_sdf);
    p.k_sharp = static_cast<float>(k_sharp);
    v.L = static_cast<float>(L);
    v.delta_max = static_cast<float>(delta_max);
    v.a_max = static_cast<float>(a_max);
    v.a_lat_max = static_cast<float>(a_lat_max);
    v.k_steer = static_cast<float>(k_steer);
    v.vmax = static_cast<float>(vmax);
    v.allow_reverse = allow_reverse != 0;
    cvc::nav::validate(v);
  }
};

static PyObject *pycvc_new_f32(int nd, npy_intp *dims) {
  PyObject *o = PyArray_SimpleNew(nd, dims, NPY_FLOAT);
  if (!o)
    throw std::runtime_error("pycvc: output alloc failed");
  return o;
}

static float *pycvc_f32(PyObject *o) {
  return static_cast<float *>(PyArray_DATA(reinterpret_cast<PyArrayObject *>(o)));
}

// Returns fresh (oT (B,2), thT (B,), spT (B,), min_clear, cum_risk, hard_count,
// arc_length (B,)) f32. GIL released.
PyObject *nav_integrate_bicycle_material(
    PyObject *o0, PyObject *th0, PyObject *sp0, PyObject *goal, PyObject *C, PyObject *R,
    PyObject *mask, PyObject *alphas, PyObject *beta, PyObject *gamma, PyObject *lam_soft,
    PyObject *lam_hard, PyObject *rollout_patch, PyObject *rr, PyObject *d_hat, PyObject *dt,
    PyObject *H, double margin_factor, double mass, double d_hat_sdf, double k_sharp, double L,
    double delta_max, double a_max, double a_lat_max, double k_steer, double vmax,
    int allow_reverse, int num_threads = 0, PyObject *ext_patch = nullptr,
    PyObject *ext_patch_of_step = nullptr, PyObject *ext_F = nullptr, PyObject *ext_J = nullptr,
    int ext_steer = 1) {
  BikeRolloutArgs a;
  a.bind("nav_integrate_bicycle_material", o0, th0, sp0, goal, C, R, mask, alphas, beta, gamma,
         lam_soft, lam_hard, rollout_patch, rr, d_hat, dt, H, margin_factor, mass, d_hat_sdf,
         k_sharp, L, delta_max, a_max, a_lat_max, k_steer, vmax, allow_reverse);
  MaterialExtArgs ext;
  ext.bind("nav_integrate_bicycle_material", a.B, a.Hp, a.Wp, a.H, ext_patch, ext_patch_of_step,
           ext_F, ext_J, ext_steer);
  npy_intp d2[2] = {a.B, 2}, d1 = a.B;
  PyObject *out[7] = {nullptr};
  try {
    out[0] = pycvc_new_f32(2, d2);
    for (int k = 1; k < 7; ++k)
      out[k] = pycvc_new_f32(1, &d1);
  } catch (...) {
    for (PyObject *o : out)
      Py_XDECREF(o);
    throw;
  }
  std::memcpy(pycvc_f32(out[0]), a.o0, sizeof(float) * 2 * a.B);
  std::memcpy(pycvc_f32(out[1]), a.th0, sizeof(float) * a.B);
  std::memcpy(pycvc_f32(out[2]), a.sp0, sizeof(float) * a.B);
  Py_BEGIN_ALLOW_THREADS
  cvc::nav::integrate_bicycle_material(
      pycvc_f32(out[0]), pycvc_f32(out[1]), pycvc_f32(out[2]), a.goal, a.C, a.R, a.mask, a.alphas,
      a.beta, a.gamma, a.lam_soft, a.lam_hard, a.patch, a.rr, a.d_hat, a.dt, a.H, a.B, a.N, a.Hp,
      a.Wp, a.p, a.v, pycvc_f32(out[3]), pycvc_f32(out[4]), pycvc_f32(out[5]), pycvc_f32(out[6]),
      num_threads, ext.ptr());
  Py_END_ALLOW_THREADS
  PyObject *tup = PyTuple_Pack(7, out[0], out[1], out[2], out[3], out[4], out[5], out[6]);
  for (PyObject *o : out)
    Py_DECREF(o);
  return tup;
}

// The VJP: upstream grads g_oT (B,2), g_thT, g_spT, g_min_clear, g_cum_risk,
// g_arc_length (B,) -> fresh (g_alphas (B,N), g_beta, g_gamma, g_lam_soft,
// g_lam_hard (B,)) f32, and with an external force and want_g_fext a sixth, g_fext
// (B,steps,2): dL/dF_ext per step. GIL released.
PyObject *nav_integrate_bicycle_material_vjp(
    PyObject *o0, PyObject *th0, PyObject *sp0, PyObject *goal, PyObject *C, PyObject *R,
    PyObject *mask, PyObject *alphas, PyObject *beta, PyObject *gamma, PyObject *lam_soft,
    PyObject *lam_hard, PyObject *rollout_patch, PyObject *rr, PyObject *d_hat, PyObject *dt,
    PyObject *H, double margin_factor, double mass, double d_hat_sdf, double k_sharp, double L,
    double delta_max, double a_max, double a_lat_max, double k_steer, double vmax,
    int allow_reverse, PyObject *g_oT, PyObject *g_thT, PyObject *g_spT, PyObject *g_min_clear,
    PyObject *g_cum_risk, PyObject *g_arc_length, int num_threads = 0,
    PyObject *ext_patch = nullptr, PyObject *ext_patch_of_step = nullptr,
    PyObject *ext_F = nullptr, PyObject *ext_J = nullptr, int ext_steer = 1,
    int want_g_fext = 0) {
  const char *who = "nav_integrate_bicycle_material_vjp";
  BikeRolloutArgs a;
  a.bind(who, o0, th0, sp0, goal, C, R, mask, alphas, beta, gamma, lam_soft, lam_hard,
         rollout_patch, rr, d_hat, dt, H, margin_factor, mass, d_hat_sdf, k_sharp, L, delta_max,
         a_max, a_lat_max, k_steer, vmax, allow_reverse);
  MaterialExtArgs ext;
  ext.bind(who, a.B, a.Hp, a.Wp, a.H, ext_patch, ext_patch_of_step, ext_F, ext_J, ext_steer);
  const bool gf = want_g_fext && ext.on;
  PyArrayObject *go = a.take(who, g_oT, NPY_FLOAT, 2), *gth = a.take(who, g_thT, NPY_FLOAT, 1),
                *gsp = a.take(who, g_spT, NPY_FLOAT, 1), *gm = a.take(who, g_min_clear, NPY_FLOAT, 1),
                *gc = a.take(who, g_cum_risk, NPY_FLOAT, 1),
                *gar = a.take(who, g_arc_length, NPY_FLOAT, 1);
  if (PyArray_DIM(go, 0) != a.B || PyArray_DIM(go, 1) != 2 || PyArray_DIM(gth, 0) != a.B ||
      PyArray_DIM(gsp, 0) != a.B || PyArray_DIM(gm, 0) != a.B || PyArray_DIM(gc, 0) != a.B ||
      PyArray_DIM(gar, 0) != a.B)
    throw std::invalid_argument(std::string("pycvc.") + who + ": upstream grad shape mismatch");
  npy_intp dal[2] = {a.B, a.N}, d1 = a.B, dgf[3] = {a.B, ext.e.steps, 2};
  PyObject *out[6] = {nullptr};
  try {
    out[0] = pycvc_new_f32(2, dal);
    for (int k = 1; k < 5; ++k)
      out[k] = pycvc_new_f32(1, &d1);
    if (gf)
      out[5] = pycvc_new_f32(3, dgf);
  } catch (...) {
    for (PyObject *o : out)
      Py_XDECREF(o);
    throw;
  }
  std::memset(pycvc_f32(out[0]), 0, sizeof(float) * a.B * a.N);
  for (int k = 1; k < 5; ++k)
    std::memset(pycvc_f32(out[k]), 0, sizeof(float) * a.B);
  if (gf)
    std::memset(pycvc_f32(out[5]), 0, sizeof(float) * a.B * ext.e.steps * 2);
  auto F = [](PyArrayObject *x) { return static_cast<const float *>(PyArray_DATA(x)); };
  Py_BEGIN_ALLOW_THREADS
  cvc::nav::integrate_bicycle_material_vjp(
      a.o0, a.th0, a.sp0, a.goal, a.C, a.R, a.mask, a.alphas, a.beta, a.gamma, a.lam_soft,
      a.lam_hard, a.patch, a.rr, a.d_hat, a.dt, a.H, a.B, a.N, a.Hp, a.Wp, a.p, a.v, F(go), F(gth),
      F(gsp), F(gm), F(gc), F(gar), pycvc_f32(out[0]), pycvc_f32(out[1]), pycvc_f32(out[2]),
      pycvc_f32(out[3]), pycvc_f32(out[4]), num_threads, ext.ptr(),
      gf ? pycvc_f32(out[5]) : nullptr);
  Py_END_ALLOW_THREADS
  PyObject *tup = gf ? PyTuple_Pack(6, out[0], out[1], out[2], out[3], out[4], out[5])
                     : PyTuple_Pack(5, out[0], out[1], out[2], out[3], out[4]);
  for (PyObject *o : out)
    Py_XDECREF(o);
  return tup;
}

// ── torch-free material trainer (coef_energy_net + Adam, held server-side) ────
// A stateful handle: create from a .cvcnm checkpoint (the initial/warm-start
// weights matnet_export.py writes), drive it with numpy batches, save the
// trained weights. The dataset stays in Python; only the material_batch arrays
// cross into C++, where the whole loss+backward+Adam step runs GIL-free.
// `use_cuda` routes the four heavy ops (model forward/backward, rollout
// forward/VJP) through their device twins inside material_loss_and_grad. It is a
// REQUEST, not a guarantee: each op falls back to its host twin when the build has
// no CUDA, no device is present, or the batch exceeds a kernel's limits — so
// nav_material_trainer_cuda_active() reports what the handle will actually use.
// The Adam step stays on the host optimizer (material_adam), which owns the
// weights the .cvcnm save writes.
struct MaterialTrainer {
  cvc::nav::coef_energy_net model;
  cvc::nav::material_adam opt;
  cvc::nav::material_loss_config cfg;
  bool use_cuda = false;
  float last_eta = 0.0f; // the detached CVaR quantile the last step used
  MaterialTrainer(cvc::nav::coef_energy_net m, float grad_clip)
      : model(std::move(m)), opt(model, grad_clip) {}
};
static constexpr const char *kMaterialTrainerCapsule = "cvc.nav.material_trainer";
static void material_trainer_capsule_dtor(PyObject *cap) {
  delete static_cast<MaterialTrainer *>(PyCapsule_GetPointer(cap, kMaterialTrainerCapsule));
}
static MaterialTrainer *material_trainer_from(PyObject *cap) {
  auto *t = static_cast<MaterialTrainer *>(PyCapsule_GetPointer(cap, kMaterialTrainerCapsule));
  if (!t)
    throw std::invalid_argument("pycvc: not a material-trainer handle");
  return t;
}

// Marshals the 17 numpy arrays of a cvc::nav::material_batch, holding a reference
// to each for the duration of the call (released by the destructor, so a throw
// mid-validation cannot leak). Shared by the trainer's step (loss+backward) and
// loss (forward-only) entry points so their shape contracts cannot drift apart.
// Every check runs BEFORE the caller releases the GIL — a throw crossing
// Py_BEGIN_ALLOW_THREADS would leave the GIL unrestored.
struct MaterialBatchArgs {
  std::vector<PyArrayObject *> hold;
  cvc::nav::material_batch b;
  MaterialExtArgs ext; // the batch's external force, if any (b.ext)

  MaterialBatchArgs() = default;
  MaterialBatchArgs(const MaterialBatchArgs &) = delete;
  MaterialBatchArgs &operator=(const MaterialBatchArgs &) = delete;
  ~MaterialBatchArgs() {
    for (PyArrayObject *h : hold)
      Py_DECREF(h);
  }

  void bind(const char *who, int model_patch_size, int model_channels, PyObject *obs_feats,
            PyObject *obs_mask,
            PyObject *goal_feats, PyObject *risk_patch, PyObject *o0, PyObject *v0, PyObject *goal,
            PyObject *C, PyObject *R, PyObject *rollout_patch, PyObject *rr, PyObject *d_hat,
            PyObject *dt, PyObject *H, PyObject *o_tgt, PyObject *v_tgt, PyObject *gamma_o) {
    auto oops = [&](const std::string &msg) {
      throw std::invalid_argument(std::string("pycvc.") + who + ": " + msg);
    };
    auto take = [&](PyObject *o, int typ, int nd) -> PyArrayObject * {
      PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
          PyArray_FROMANY(o, typ, nd, nd, NPY_ARRAY_C_CONTIGUOUS));
      if (!a)
        oops("an input array had the wrong dtype/rank");
      hold.push_back(a);
      return a;
    };
    PyArrayObject *ofa = take(obs_feats, NPY_FLOAT, 3);
    PyArrayObject *oma = take(obs_mask, NPY_UINT8, 2);
    PyArrayObject *gfa = take(goal_feats, NPY_FLOAT, 2);
    PyArrayObject *rpa = take(risk_patch, NPY_FLOAT, 4);
    PyArrayObject *o0a = take(o0, NPY_FLOAT, 2);
    PyArrayObject *v0a = take(v0, NPY_FLOAT, 2);
    PyArrayObject *ga = take(goal, NPY_FLOAT, 2);
    PyArrayObject *Ca = take(C, NPY_FLOAT, 3);
    PyArrayObject *Ra = take(R, NPY_FLOAT, 2);
    PyArrayObject *rlpa = take(rollout_patch, NPY_FLOAT, 4);
    PyArrayObject *rra = take(rr, NPY_FLOAT, 1);
    PyArrayObject *dha = take(d_hat, NPY_FLOAT, 1);
    PyArrayObject *dta = take(dt, NPY_FLOAT, 1);
    PyArrayObject *Ha = take(H, NPY_INT32, 1);
    PyArrayObject *ota = take(o_tgt, NPY_FLOAT, 2);
    PyArrayObject *vta = take(v_tgt, NPY_FLOAT, 2);
    PyArrayObject *goa = take(gamma_o, NPY_FLOAT, 1);

    const int B = static_cast<int>(PyArray_DIM(o0a, 0));
    const int N = static_cast<int>(PyArray_DIM(Ca, 1));
    const int P = static_cast<int>(PyArray_DIM(rpa, 2));
    const int Hp = static_cast<int>(PyArray_DIM(rlpa, 2)),
              Wp = static_cast<int>(PyArray_DIM(rlpa, 3));
    if (PyArray_DIM(ofa, 0) != B || PyArray_DIM(ofa, 1) != N || PyArray_DIM(ofa, 2) != 6 ||
        PyArray_DIM(oma, 0) != B || PyArray_DIM(oma, 1) != N || PyArray_DIM(gfa, 0) != B ||
        PyArray_DIM(gfa, 1) != 4 || PyArray_DIM(rpa, 0) != B ||
        PyArray_DIM(rpa, 1) != model_channels ||
        PyArray_DIM(rpa, 3) != P || PyArray_DIM(o0a, 1) != 2 || PyArray_DIM(v0a, 0) != B ||
        PyArray_DIM(v0a, 1) != 2 || PyArray_DIM(ga, 0) != B || PyArray_DIM(ga, 1) != 2 ||
        PyArray_DIM(Ca, 0) != B || PyArray_DIM(Ca, 2) != 2 || PyArray_DIM(Ra, 0) != B ||
        PyArray_DIM(Ra, 1) != N || PyArray_DIM(rlpa, 0) != B || PyArray_DIM(rlpa, 1) != 6 ||
        PyArray_DIM(rra, 0) != B || PyArray_DIM(dha, 0) != B || PyArray_DIM(dta, 0) != B ||
        PyArray_DIM(Ha, 0) != B || PyArray_DIM(ota, 0) != B || PyArray_DIM(ota, 1) != 2 ||
        PyArray_DIM(vta, 0) != B || PyArray_DIM(vta, 1) != 2 || PyArray_DIM(goa, 0) != B)
      oops("batch shape mismatch");
    if (model_patch_size != P)
      oops("risk_patch P != model patch_size");

    auto FD = [](PyArrayObject *a) { return static_cast<const float *>(PyArray_DATA(a)); };
    b.B = B;
    b.N = N;
    b.P = P;
    b.Hp = Hp;
    b.Wp = Wp;
    b.obs_feats = FD(ofa);
    b.obs_mask = static_cast<const std::uint8_t *>(PyArray_DATA(oma));
    b.goal_feats = FD(gfa);
    b.risk_patch = FD(rpa);
    b.o0 = FD(o0a);
    b.v0 = FD(v0a);
    b.goal = FD(ga);
    b.C = FD(Ca);
    b.R = FD(Ra);
    b.rollout_patch = FD(rlpa);
    b.rr = FD(rra);
    b.d_hat = FD(dha);
    b.dt = FD(dta);
    b.H = static_cast<const int *>(PyArray_DATA(Ha));
    b.o_tgt = FD(ota);
    b.v_tgt = FD(vta);
    b.gamma_o = FD(goa);
  }

  // The batch's external force (MaterialExtArgs), after bind().
  void bind_ext(const char *who, PyObject *patch, PyObject *pos, PyObject *F, PyObject *J,
                int steer) {
    ext.bind(who, b.B, b.Hp, b.Wp, b.H, patch, pos, F, J, steer);
    b.ext = ext.ptr();
  }

  // gate_active (B,) u8 or None: the witness gate in training (material_batch::gate_active).
  void bind_gate(const char *who, PyObject *gate_active) {
    if (!gate_active || gate_active == Py_None)
      return;
    PyArrayObject *g = reinterpret_cast<PyArrayObject *>(
        PyArray_FROMANY(gate_active, NPY_UINT8, 1, 1, NPY_ARRAY_C_CONTIGUOUS));
    if (!g)
      throw std::invalid_argument(std::string("pycvc.") + who + ": gate_active must be (B,) u8");
    hold.push_back(g);
    if (PyArray_DIM(g, 0) != b.B)
      throw std::invalid_argument(std::string("pycvc.") + who + ": gate_active must be (B,)");
    b.gate_active = static_cast<const std::uint8_t *>(PyArray_DATA(g));
  }
};

PyObject *nav_material_trainer_create(const char *cvcnm_path, double grad_clip = 5.0,
                                      double w_traj = 1.0, double w_vel = 0.5, double w_fric = 0.1,
                                      double w_clear = 5e-3, double w_lreg = 0.01,
                                      double w_goal = 2.0, double w_len = 0.01, double w_risk = 1.0,
                                      double w_hard = 5.0, double cvar_alpha = 0.95,
                                      double w_multi = 0.5, double lam_soft_max = 5.0,
                                      double lam_hard_max = 10.0, double margin_factor = 0.5,
                                      double mass = 1.0, double d_hat_sdf = 3.0,
                                      double k_sharp = 5.0, double tau = 0.05, int ms_h = 3,
                                      double ms_dt_mult = 4.0, int use_cuda = 0,
                                      int ms_count = 1, double frac_lo = 0.9,
                                      double frac_hi = 0.9, unsigned long long seed = 0,
                                      int ms_semi_implicit = 1) {
  // L_multi start sampling (multi_start_params): the defaults are the legacy single
  // start, integrated with semi-implicit Euler (ms_semi_implicit = 0: explicit, the
  // material fork's order). Validated here, before any step releases the GIL — a throw from inside
  // the GIL-free step would leave it unrestored. Only the low 32 bits of `seed`
  // matter, as for torch.Generator.manual_seed.
  cvc::nav::multi_start_params ms;
  ms.ms_count = ms_count;
  ms.frac_lo = frac_lo;
  ms.frac_hi = frac_hi;
  ms.seed = static_cast<std::uint32_t>(seed);
  ms.semi_implicit = ms_semi_implicit != 0;
  cvc::nav::multi_start_fracs(ms, 0, nullptr); // range check only (B = 0 draws nothing)
  cvc::nav::coef_energy_net model = cvc::nav::coef_energy_net::load(cvcnm_path); // throws on bad
  auto *t = new MaterialTrainer(std::move(model), static_cast<float>(grad_clip));
  t->use_cuda = use_cuda != 0;
  auto &c = t->cfg;
  c.w_traj = (float)w_traj;
  c.w_vel = (float)w_vel;
  c.w_fric = (float)w_fric;
  c.w_clear = (float)w_clear;
  c.w_lreg = (float)w_lreg;
  c.w_goal = (float)w_goal;
  c.w_len = (float)w_len;
  c.w_risk = (float)w_risk;
  c.w_hard = (float)w_hard;
  c.cvar_alpha = (float)cvar_alpha;
  c.w_multi = (float)w_multi;
  c.lam_soft_max = (float)lam_soft_max;
  c.lam_hard_max = (float)lam_hard_max;
  c.rollout.margin_factor = (float)margin_factor;
  c.rollout.mass = (float)mass;
  c.rollout.d_hat_sdf = (float)d_hat_sdf;
  c.rollout.k_sharp = (float)k_sharp;
  c.multi.tau = (float)tau;
  c.multi.ms_h = ms_h;
  c.multi.ms_dt_mult = (float)ms_dt_mult;
  c.multi.ms_count = ms.ms_count;
  c.multi.frac_lo = ms.frac_lo;
  c.multi.frac_hi = ms.frac_hi;
  c.multi.seed = ms.seed;
  c.multi.semi_implicit = ms.semi_implicit;
  return PyCapsule_New(t, kMaterialTrainerCapsule, material_trainer_capsule_dtor);
}

// One training step over a padded batch. Arrays (C-contiguous): obs_feats
// (B,N,6) f32, obs_mask (B,N) u8, goal_feats (B,4) f32, risk_patch (B,C,P,P) f32 (C the
// model's risk channels: 2, or 3 for a belief net),
// o0/v0/goal/o_tgt/v_tgt (B,2) f32, C (B,N,2) f32, R (B,N) f32, rollout_patch
// (B,6,Hp,Wp) f32, rr/d_hat/dt/gamma_o (B,) f32, H (B,) i32. Applies Adam at lr;
// returns the scalar loss. ext_* is an external force in the rollouts (MaterialExtArgs:
// a caller's own force, as the deployed drive_step_material_ext adds it). gate_active (B,) u8
// (None = ungated) is the witness gate in training: each agent's lam_soft enters the rollouts
// times its bit (material_batch::gate_active). nav_material_trainer_risk_channels marks a
// pycvc that takes it.
PyObject *nav_material_trainer_step(PyObject *handle, PyObject *obs_feats, PyObject *obs_mask,
                                    PyObject *goal_feats, PyObject *risk_patch, PyObject *o0,
                                    PyObject *v0, PyObject *goal, PyObject *C, PyObject *R,
                                    PyObject *rollout_patch, PyObject *rr, PyObject *d_hat,
                                    PyObject *dt, PyObject *H, PyObject *o_tgt, PyObject *v_tgt,
                                    PyObject *gamma_o, double lr, int num_threads = 0,
                                    PyObject *ext_patch = nullptr,
                                    PyObject *ext_patch_of_step = nullptr,
                                    PyObject *ext_F = nullptr, PyObject *ext_J = nullptr,
                                    int ext_steer = 1, PyObject *gate_active = nullptr) {
  MaterialTrainer *t = material_trainer_from(handle);
  MaterialBatchArgs ba;
  ba.bind("nav_material_trainer_step", t->model.patch_size(), t->model.risk_channels(), obs_feats,
          obs_mask, goal_feats, risk_patch, o0, v0, goal, C, R, rollout_patch, rr, d_hat, dt, H,
          o_tgt, v_tgt, gamma_o);
  ba.bind_ext("nav_material_trainer_step", ext_patch, ext_patch_of_step, ext_F, ext_J,
              ext_steer);
  ba.bind_gate("nav_material_trainer_step", gate_active);
  // Per-call, like nav_material_trainer_loss: writing num_threads onto t->cfg
  // would make one threaded call change the default for every later step.
  cvc::nav::material_loss_config cfg = t->cfg;
  cfg.num_threads = num_threads;
  // Fresh multi-start draws each step: this handle's step k samples with seed + k
  // (mod 2^32), so a run is reproducible from (seed, step). A resumed run
  // continues the stream by creating its handle with seed + steps_done. (A
  // degenerate frac range draws nothing, so the seed is moot.)
  cfg.multi.seed = t->cfg.multi.seed + static_cast<std::uint32_t>(t->opt.steps());

  double L = 0.0;
  float eta = 0.0f;
  Py_BEGIN_ALLOW_THREADS
  cvc::nav::coef_energy_net::param_grads grads = t->model.zero_grads();
  L = cvc::nav::material_loss_and_grad(t->model, ba.b, cfg, grads, &eta, t->use_cuda);
  t->opt.step(t->model, grads, static_cast<float>(lr));
  Py_END_ALLOW_THREADS
  t->last_eta = eta; // read back via nav_material_trainer_last_eta
  return PyFloat_FromDouble(L);
}

// Forward-only loss over a batch — the VALIDATION entry point. Scores a held-out
// split without running the backward or touching the optimizer, so the weights and
// the Adam moments are unchanged. `frozen_eta` pins the detached CVaR quantile
// (pass NaN, the default, to compute it from this batch's own costs). The
// multi-start draw uses the handle's base seed, not the step's, so the same
// weights score the same batch identically at every point in a run.
PyObject *nav_material_trainer_loss(PyObject *handle, PyObject *obs_feats, PyObject *obs_mask,
                                    PyObject *goal_feats, PyObject *risk_patch, PyObject *o0,
                                    PyObject *v0, PyObject *goal, PyObject *C, PyObject *R,
                                    PyObject *rollout_patch, PyObject *rr, PyObject *d_hat,
                                    PyObject *dt, PyObject *H, PyObject *o_tgt, PyObject *v_tgt,
                                    PyObject *gamma_o, double frozen_eta, int num_threads = 0,
                                    PyObject *ext_patch = nullptr,
                                    PyObject *ext_patch_of_step = nullptr,
                                    PyObject *ext_F = nullptr, PyObject *ext_J = nullptr,
                                    int ext_steer = 1, PyObject *gate_active = nullptr) {
  MaterialTrainer *t = material_trainer_from(handle);
  MaterialBatchArgs ba;
  ba.bind("nav_material_trainer_loss", t->model.patch_size(), t->model.risk_channels(), obs_feats,
          obs_mask, goal_feats, risk_patch, o0, v0, goal, C, R, rollout_patch, rr, d_hat, dt, H,
          o_tgt, v_tgt, gamma_o);
  ba.bind_ext("nav_material_trainer_loss", ext_patch, ext_patch_of_step, ext_F, ext_J,
              ext_steer);
  ba.bind_gate("nav_material_trainer_loss", gate_active);
  cvc::nav::material_loss_config cfg = t->cfg; // don't publish num_threads onto the handle
  cfg.num_threads = num_threads;

  double L = 0.0;
  Py_BEGIN_ALLOW_THREADS
  L = cvc::nav::material_loss(t->model, ba.b, cfg, static_cast<float>(frozen_eta), t->use_cuda);
  Py_END_ALLOW_THREADS
  return PyFloat_FromDouble(L);
}

// What the handle will ACTUALLY use: true only when it was created with use_cuda
// and the build+device can serve it. Lets a caller log the real path rather than
// the request (material_loss_and_grad falls back silently per-op).
// The DETACHED CVaR quantile the last nav_material_trainer_step used. Feed it
// back as nav_material_trainer_loss's frozen_eta to reproduce the finite-
// difference workflow material_train.h documents (the FD must see the same
// quantile the analytic gradient did). 0.0 before the first step.
// The trainer's model's risk-patch channels (2, or 3 for a version-2 .cvcnm). Its presence also
// marks a pycvc whose nav_material_trainer_step / _loss take the trailing gate_active.
PyObject *nav_material_trainer_risk_channels(PyObject *handle) {
  return PyLong_FromLong(material_trainer_from(handle)->model.risk_channels());
}

PyObject *nav_material_trainer_last_eta(PyObject *handle) {
  return PyFloat_FromDouble(static_cast<double>(material_trainer_from(handle)->last_eta));
}

// Take the loss through the deployed kinematic bicycle instead of the point-mass
// surrogate (material_integrator::bicycle, P8b), with these vehicle limits in the
// batch's length units; enabled = 0 goes back to the surrogate. The bicycle starts
// each agent at speed |v0| heading along v0 (toward the goal when v0 is zero). It
// runs on the CPU even when the handle asked for CUDA (no device twin yet).
// Validated here, before any step releases the GIL.
PyObject *nav_material_trainer_set_bicycle(PyObject *handle, int enabled, double L = 0.035,
                                           double delta_max = 0.6, double a_max = 1.5,
                                           double a_lat_max = 1.0, double k_steer = 0.8,
                                           double vmax = 0.9, int allow_reverse = 1) {
  MaterialTrainer *t = material_trainer_from(handle);
  cvc::nav::bicycle_material_params v;
  v.L = (float)L;
  v.delta_max = (float)delta_max;
  v.a_max = (float)a_max;
  v.a_lat_max = (float)a_lat_max;
  v.k_steer = (float)k_steer;
  v.vmax = (float)vmax;
  v.allow_reverse = allow_reverse != 0;
  cvc::nav::validate(v); // throws std::invalid_argument
  t->cfg.integrator = enabled ? cvc::nav::material_integrator::bicycle
                              : cvc::nav::material_integrator::surrogate;
  t->cfg.bicycle = v;
  Py_RETURN_NONE;
}

// Take the loss through a vehicle simulation, the Jolt rollout (material_integrator::jolt;
// docs/NAV_TRAINING.md, "Training on Jolt"): `vehicle` ("humvee" or "roboracer") at wheelbase L
// in the batch's length units, with the controller's limits as nav_material_trainer_set_bicycle
// takes them. Every batch must take the step dt. The four-wheel model whose gradient the loss
// takes is calibrated here, before any step, on calib_agents vehicles driving calib_steps steps
// of the trainer's city at these limits (cvc::physics::use_jolt_rollout); hard_walls puts the
// patches' hard cells in Jolt as walls. Returns the calibration as nav_train_coef_mlp_jolt does.
// enabled = 0 goes back to the surrogate. CPU only, as the bicycle. Each step resets Jolt to its
// batch: the discs and hard cells as walls, every agent launched at its start speed.
PyObject *nav_material_trainer_set_jolt(PyObject *handle, int enabled,
                                        const char *vehicle = "humvee", double L = 0.35,
                                        double dt = 0.06, double delta_max = 0.6,
                                        double a_max = 0.3, double a_lat_max = 0.5,
                                        double k_steer = 0.8, double vmax = 0.9,
                                        int allow_reverse = 1, int calib_agents = 16,
                                        int calib_steps = 150, int hard_walls = 1) {
  MaterialTrainer *t = material_trainer_from(handle);
  if (!enabled) {
    t->cfg.integrator = cvc::nav::material_integrator::surrogate;
    t->cfg.plant.reset();
    Py_RETURN_NONE;
  }
  cvc::nav::bicycle_material_params v;
  v.L = (float)L;
  v.delta_max = (float)delta_max;
  v.a_max = (float)a_max;
  v.a_lat_max = (float)a_lat_max;
  v.k_steer = (float)k_steer;
  v.vmax = (float)vmax;
  v.allow_reverse = allow_reverse != 0;
  cvc::nav::validate(v); // throws std::invalid_argument
  const cvc::physics::vehicle_desc desc = pycvc_nav_jolt_vehicle(vehicle);
  if (!(dt > 0.0))
    throw std::invalid_argument("pycvc.nav_material_trainer_set_jolt: dt must be > 0");
  // The calibration's scene: the trainer's city at the batches' step and top speed.
  cvc::nav::training_scene sc = cvc::nav::city_scene(96);
  sc.dt = (float)dt;
  sc.vmax = v.vmax;
  cvc::nav::train_config tc;
  tc.veh_L = v.L;
  tc.veh_delta_max = v.delta_max;
  tc.veh_a_max = v.a_max;
  tc.veh_a_lat_max = v.a_lat_max;
  tc.veh_k_steer = v.k_steer;
  tc.veh_allow_reverse = v.allow_reverse;
  cvc::nav::dyn4_calibration cal;
  std::string err;
  Py_BEGIN_ALLOW_THREADS try {
    cal = cvc::physics::use_jolt_rollout(tc, sc, desc, calib_agents, calib_steps);
  } catch (const std::exception &e) {
    err = e.what();
  }
  Py_END_ALLOW_THREADS if (!err.empty()) throw std::runtime_error(
      "pycvc.nav_material_trainer_set_jolt: " + err);
  t->cfg.integrator = cvc::nav::material_integrator::jolt;
  t->cfg.bicycle = v;
  t->cfg.plant = tc.plant;
  t->cfg.dyn4 = tc.dyn4;
  t->cfg.ground_mu = tc.ground_mu;
  t->cfg.hard_walls = hard_walls != 0;
  return pycvc_nav_calibration_dict(cal);
}

// "surrogate", "bicycle" or "jolt": the rollout this handle's loss is taken through.
PyObject *nav_material_trainer_integrator(PyObject *handle) {
  const cvc::nav::material_integrator k = material_trainer_from(handle)->cfg.integrator;
  return PyUnicode_FromString(k == cvc::nav::material_integrator::bicycle ? "bicycle"
                              : k == cvc::nav::material_integrator::jolt  ? "jolt"
                                                                          : "surrogate");
}

PyObject *nav_material_trainer_cuda_active(PyObject *handle) {
  MaterialTrainer *t = material_trainer_from(handle);
  const bool on = t->use_cuda && cvc::nav::coef_energy_cuda_available() &&
                  cvc::nav::material_rollout_cuda_available();
  return PyBool_FromLong(on ? 1 : 0);
}

// Device probes, independent of any handle (so a caller can decide before it
// builds one). Always defined -- CPU-only builds link the `false` stubs.
PyObject *nav_material_cuda_available() {
  const bool on = cvc::nav::coef_energy_cuda_available() &&
                  cvc::nav::material_rollout_cuda_available() &&
                  cvc::nav::material_train_cuda_available();
  return PyBool_FromLong(on ? 1 : 0);
}

// Largest max(H) the device rollout VJP accepts; above it that one op falls back
// to the host adjoint. 0 on a CPU-only build.
PyObject *nav_material_cuda_max_horizon() {
  return PyLong_FromLong(cvc::nav::material_rollout_cuda_max_horizon());
}

PyObject *nav_material_trainer_save(PyObject *handle, const char *path) {
  MaterialTrainer *t = material_trainer_from(handle);
  t->model.save(path);
  Py_RETURN_NONE;
}

} // namespace pycvc

%}
