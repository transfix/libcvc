// pycvc_level_set.i — level-set segmentation of a volume (inc/cvc/volume/level_set.h;
// docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V6): level_set_segmentation (VolumeRover2's
// MSLevelSet, HOLevelSet and MultiPhase segmentations), its result, and level_set_params with its
// parameter table (inc/cvc/volume/level_set_params.h), so it takes keywords:
//
//   r = pycvc.level_set_segmentation(app, v, iterations=15)       # the GIL released meanwhile
//   r.labels_array()               # each voxel's phase, a zero-copy uint8 numpy view
//   r.labels, r.fields             # the labels' volume; the level-set functions, positive inside
//   r.counts, r.means              # per phase
//   r = pycvc.level_set_segmentation(app, v, mode="multiphase", functions=2)   # 4 phases
//
// pycvc.level_set_job(app, v, ...) is the same as a resumable job (pycvc_jobs.i). The stepper is
// not wrapped. An enum field (mode) takes its name as text.
%{
#include <cvc/volume/level_set.h>
#include <cvc/volume/level_set_params.h>
%}

// The result holds volumes, which have no default constructor, so neither has the result.
%nodefaultctor cvc::level_set_result;
%feature("valuewrapper") cvc::level_set_result;

// The volumes are copies Python owns (they share the voxels), and the lists plain Python ones.
%ignore cvc::level_set_result::labels;
%ignore cvc::level_set_result::fields;
%ignore cvc::level_set_result::counts;
%ignore cvc::level_set_result::means;
%ignore cvc::level_set_result::mode;
%rename("$ignore", fullname=1) cvc::to_string(level_set_mode);
%extend cvc::level_set_result {
  cvc::volume labels_copy() const { return $self->labels; }
  // Zero-copy numpy view of the labels: shape (nz, ny, nx), uint8. The view pins the labels'
  // voxels, so it outlives the result.
  pycvc::ArrayView labels_array() {
    pycvc::ArrayView v;
    v.dtype = pycvc::DType::UInt8;
    v.writable = false;
    v.shape = {static_cast<long>($self->labels.ZDim()), static_cast<long>($self->labels.YDim()),
               static_cast<long>($self->labels.XDim())};
    v.data = $self->labels.data_ptr();
    v.owner = $self->labels.active_storage();
    return v;
  }
  int field_count() const { return int($self->fields.size()); }
  cvc::volume field_copy(int n) const { return $self->fields.at(std::size_t(n)); }
  int phase_count() const { return int($self->counts.size()); }
  double phase_voxels(int n) const { return double($self->counts.at(std::size_t(n))); }
  double phase_mean(int n) const { return $self->means.at(std::size_t(n)); }
  std::string mode_name() const { return cvc::to_string($self->mode); }
  %pythoncode %{
    labels = property(labels_copy, doc="Each voxel's phase, a volume of bytes: 1 inside and 0 "
                                       "outside, or 0 .. 2^functions - 1 for multiphase.")
    fields = property(lambda self: [self.field_copy(n) for n in range(self.field_count())],
                      doc="The level-set functions, positive inside: each one's isosurface at 0 "
                          "is its boundary.")
    counts = property(lambda self: [int(self.phase_voxels(n)) for n in range(self.phase_count())],
                      doc="Each phase's voxels.")
    means = property(lambda self: [self.phase_mean(n) for n in range(self.phase_count())],
                     doc="Each phase's mean value in the input (0 for an empty phase).")
    mode = property(mode_name, doc="'two_phase', 'higher_order' or 'multiphase'.")
    def __repr__(self):
        return "<level_set_result: %s, %d steps, voxels %s>" % (self.mode, self.iterations,
                                                                self.counts)
  %}
}

%ignore cvc::level_set_error;
%ignore cvc::level_set_stepper;
%ignore cvc::level_set_segmentation; // wrapped below, with the app Python holds
%ignore cvc::level_set_job;          // pycvc_jobs.i wraps it the same way
%include "cvc/volume/level_set.h"
PYCVC_PARAM_TABLE(level_set_params, cvc::level_set_params)

// A run takes a while: other Python threads run meanwhile. Bad input raises ValueError.
%exception _level_set_segmentation {
  try {
    pycvc::gil_release pycvc_nogil;
    $action
  } catch (const cvc::level_set_error &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}

%inline %{
cvc::level_set_result _level_set_segmentation(std::shared_ptr<cvc::app> app, const cvc::volume &v,
                                              const cvc::level_set_params &p) {
  if (!app)
    throw std::invalid_argument("level_set_segmentation: app is None");
  return cvc::level_set_segmentation(*app, v, p);
}
%}

%pythoncode %{
def level_set_segmentation(app, vol, params=None, **keywords):
    """Split a volume into regions of like values with level sets (VolumeRover2's MSLevelSet,
    HOLevelSet and MultiPhase segmentations): level_set_segmentation(app, v, iterations=15), or
    mode="multiphase", functions=2 for 4 phases, or with a level_set_params. The result's labels
    give each voxel's phase; its fields are the level-set functions."""
    return _level_set_segmentation(app, vol, _params_from(level_set_params, params, keywords,
                                                          "level_set_segmentation"))
%}
