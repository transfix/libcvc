// pycvc_material_classes.i — EM material classification of a volume (inc/cvc/volume/
// material_classes.h; docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V11b): classify_materials
// on a volume, its result, and material_params with its parameter table, so it takes keywords:
//
//   m = pycvc.classify_materials(ct)                      # the GIL released meanwhile
//   m.classes                     # [{"mean", "sigma", "weight", "lo", "hi", "member_lo",
//                                 #   "member_hi", "voxels", "role"}, ...], darkest first
//   m.role_ranges                 # [{"role": "lung", "lo": ..., "hi": ...}, ...] with CT roles
//   m.labels_array()              # each voxel's class, a zero-copy uint8 numpy view (z, y, x)
//   m.role_labels_array()         # with CT roles, each voxel's role index, the same in any scan
//                                 # (pycvc.material_role_name(i): 0 air, 1 lung, ... 6 bone)
//   m.labels, m.roles, m.init, m.iterations, m.converged, m.histogram, m.class_at(value)
//   pycvc.classify_materials(ct, classes=4, mixing="global", roles="none")
//
// An enum field (init, mixing, roles) takes its name as text. pycvc.material_job(vol, ...) is the
// same as a resumable job (pycvc_jobs.i). Bad input (an empty volume, bad parameters) raises
// ValueError. Included after pycvc_segmentation.i, whose _params_from it uses.

%{
#include <cvc/volume/material_classes.h>
%}

%ignore cvc::material_stepper;
%ignore cvc::material_job; // pycvc_jobs.i wraps it
%ignore cvc::material_classes::classes;
%ignore cvc::material_classes::labels;
%ignore cvc::material_classes::role_labels;
%ignore cvc::material_classes::role_ranges;
%ignore cvc::material_classes::initial_means;
%ignore cvc::material_classes::histogram;
%ignore cvc::material_classes::membership;
%ignore cvc::material_class;
%ignore cvc::material_role_range;

%exception cvc::classify_materials {
  try {
    pycvc::gil_release pycvc_nogil;
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%rename(_classify_materials) cvc::classify_materials;

%include "cvc/volume/material_classes.h"
PYCVC_PARAM_TABLE(material_params, cvc::material_params)

%extend cvc::material_classes {
  // The labels: a UChar volume sharing the result's voxels.
  cvc::volume labels_copy() const { return *$self->labels; }
  // Zero-copy numpy view of the labels: shape (nz, ny, nx), uint8. It pins the labels' voxels,
  // so it outlives the result.
  pycvc::ArrayView labels_array() {
    pycvc::ArrayView v;
    const cvc::volume &l = *$self->labels;
    v.dtype = pycvc::DType::UInt8;
    v.writable = false;
    v.shape = {static_cast<long>(l.ZDim()), static_cast<long>(l.YDim()),
               static_cast<long>(l.XDim())};
    v.data = l.data_ptr();
    v.owner = l.active_storage();
    return v;
  }
  bool has_role_labels() const { return bool($self->role_labels); }
  // With CT roles, each voxel's role index (0 air .. 6 bone; material_role_name(i) names it).
  // Without CT roles these raise RuntimeError; the role_labels property is None instead.
  cvc::volume role_labels_copy() const {
    if (!$self->role_labels)
      throw std::invalid_argument("material_classes: no role labels without CT roles");
    return *$self->role_labels;
  }
  pycvc::ArrayView role_labels_array() {
    if (!$self->role_labels)
      throw std::invalid_argument("material_classes: no role labels without CT roles");
    pycvc::ArrayView v;
    const cvc::volume &l = *$self->role_labels;
    v.dtype = pycvc::DType::UInt8;
    v.writable = false;
    v.shape = {static_cast<long>(l.ZDim()), static_cast<long>(l.YDim()),
               static_cast<long>(l.XDim())};
    v.data = l.data_ptr();
    v.owner = l.active_storage();
    return v;
  }
  PyObject *classes_list() const {
    PyObject *out = PyList_New(static_cast<Py_ssize_t>($self->classes.size()));
    for (std::size_t k = 0; k < $self->classes.size(); ++k) {
      const cvc::material_class &c = $self->classes[k];
      PyObject *d = Py_BuildValue(
          "{s:d,s:d,s:d,s:d,s:d,s:d,s:d,s:K,s:s}", "mean", c.mean, "sigma", c.sigma, "weight",
          c.weight, "lo", c.lo, "hi", c.hi, "member_lo", c.member_lo, "member_hi", c.member_hi,
          "voxels", static_cast<unsigned long long>(c.voxels), "role", c.role.c_str());
      PyList_SET_ITEM(out, static_cast<Py_ssize_t>(k), d);
    }
    return out;
  }
  PyObject *role_ranges_list() const {
    PyObject *out = PyList_New(static_cast<Py_ssize_t>($self->role_ranges.size()));
    for (std::size_t k = 0; k < $self->role_ranges.size(); ++k) {
      const cvc::material_role_range &r = $self->role_ranges[k];
      PyList_SET_ITEM(out, static_cast<Py_ssize_t>(k),
                      Py_BuildValue("{s:s,s:d,s:d}", "role", r.role.c_str(), "lo", r.lo, "hi",
                                    r.hi));
    }
    return out;
  }
  PyObject *doubles(int which) const {
    const std::vector<double> &v = which == 0 ? $self->initial_means : $self->histogram;
    PyObject *out = PyList_New(static_cast<Py_ssize_t>(v.size()));
    for (std::size_t i = 0; i < v.size(); ++i)
      PyList_SET_ITEM(out, static_cast<Py_ssize_t>(i), PyFloat_FromDouble(v[i]));
    return out;
  }
  %pythoncode %{
    labels = property(labels_copy, doc="The labels: a UChar volume, each voxel's class.")
    role_labels = property(lambda self: self.role_labels_copy() if self.has_role_labels()
                           else None, doc="With CT roles, each voxel's role index; else None.")
    classes = property(classes_list, doc="Per class (darkest first), its Gaussian, ranges, voxels "
                                         "and role, as dicts.")
    role_ranges = property(role_ranges_list, doc="Per role, the values its classes cover.")
    initial_means = property(lambda self: self.doubles(0), doc="Where the EM started.")
    histogram = property(lambda self: self.doubles(1), doc="The histogram's counts per bin.")
    def __repr__(self):
        return "<material_classes: %d classes, roles %r>" % (len(self.classes), self.roles)
  %}
}

%pythoncode %{
def classify_materials(vol, params=None, **keywords):
    """The materials of a volume by EM: classify_materials(vol, material_params(...)) or
    classify_materials(vol, classes=..., mixing=..., roles=..., ...) with the params' fields as
    keywords. With CT roles (a volume in HU, or hu_slope / hu_intercept saying how to get there)
    each class is named air, lung, fat, soft_tissue, contrast, bone, ...; role_ranges groups them."""
    return _classify_materials(vol, _params_from(material_params, params, keywords,
                                                 "classify_materials"))
%}
