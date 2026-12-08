// pycvc_surface_curation.i — a surface with all but its largest pockets and tunnels filled
// (inc/cvc/geometry/surface_curation.h), the VolumeRover Curation port
// (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V2): surface_curation on a geometry's points,
// its result, and surface_curation_params with its parameter table
// (inc/cvc/geometry/surface_curation_params.h), so it takes keywords:
//
//   g = pycvc.geometry(app); g.add_vertices(xyz)      # a flat [x, y, z, ...] list, or a mesh read
//   r = pycvc.surface_curation(g, pockets=1, tunnels=0)  # the GIL released meanwhile
//   r.surface.num_triangles(), r.features[0].kind, r.features[0].kept, r.filled
//
// pycvc.surface_curation_job(g, ...) is the same as a resumable job (pycvc_jobs.i). The stepper
// and the points-vector overloads are not wrapped: a geometry is how Python passes points.
%{
#include <cvc/geometry/surface_curation.h>
#include <cvc/geometry/surface_curation_params.h>
%}

namespace std {
  %template(CurationFeatureVector) vector<cvc::curation_feature>;
}

// A feature's kind as its name ("pocket", "tunnel" or "void"), not the enum's number.
%ignore cvc::curation_feature_kind;
%ignore cvc::curation_feature::kind;
%rename("$ignore", fullname=1) cvc::to_string(curation_feature_kind);
%extend cvc::curation_feature {
  std::string kind_name() const { return cvc::to_string($self->kind); }
  %pythoncode %{
    kind = property(kind_name, doc="'pocket' (one mouth), 'tunnel' (more) or 'void' (none).")
    def __repr__(self):
        return "<curation_feature: %s, %d mouths, volume %g, %d cells, %s>" % (
            self.kind, self.mouths, self.volume, self.cells, "kept" if self.kept else "filled")
  %}
}

// The result's parts are copies Python owns: the member variables' own getters would hand out
// views into the struct, which dangle once it is collected.
%ignore cvc::surface_curation_result::surface;
%ignore cvc::surface_curation_result::point_index;
%ignore cvc::surface_curation_result::features;
%ignore cvc::surface_curation_result::warnings;
%extend cvc::surface_curation_result {
  cvc::geometry surface_copy() const { return $self->surface; }
  std::vector<unsigned long> point_index_copy() const {
    return std::vector<unsigned long>($self->point_index.begin(), $self->point_index.end());
  }
  std::vector<cvc::curation_feature> features_copy() const { return $self->features; }
  std::vector<std::string> warnings_copy() const { return $self->warnings; }
  %pythoncode %{
    surface = property(surface_copy,
                       doc="The curated surface: triangles, facing out, over the input points it "
                           "uses.")
    point_index = property(point_index_copy,
                           doc="Per surface point: its index in the input points.")
    features = property(features_copy,
                        doc="Every cluster outside Tight Cocone's surface, the largest volume "
                            "first, each kept or filled.")
    warnings = property(warnings_copy, doc="What the legacy code printed or did silently.")
    def __repr__(self):
        return ("<surface_curation_result: %d of %d features filled (%d tunnels, %d pockets, %d "
                "voids); %d triangles over %d of %d points, %d warnings>" % (
                    self.filled, len(self.features), self.tunnels, self.pockets, self.voids,
                    self.surface.num_triangles(), len(self.point_index), self.points,
                    len(self.warnings)))
  %}
}

%ignore cvc::surface_curation_error;
%ignore cvc::surface_curation_stepper;
%ignore cvc::surface_curation_stepper_access;
%rename("$ignore", fullname=1) cvc::surface_curation(const std::vector<std::array<double, 3>> &,
                                                     const surface_curation_params &);
%rename("$ignore", fullname=1) cvc::surface_curation(const std::vector<std::array<double, 3>> &);
%ignore cvc::surface_curation_job;  // pycvc_jobs.i wraps the geometry overload

// A run takes a while: other Python threads run meanwhile. Bad input raises ValueError.
%exception cvc::surface_curation {
  try {
    pycvc::gil_release pycvc_nogil;
    $action
  } catch (const cvc::surface_curation_error &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%rename(_surface_curation) cvc::surface_curation;
%include "cvc/geometry/surface_curation.h"
PYCVC_PARAM_TABLE(surface_curation_params, cvc::surface_curation_params)

%pythoncode %{
def surface_curation(geom, params=None, **keywords):
    """A surface with all but its largest pockets and tunnels filled (only its points are read):
    surface_curation(g, surface_curation_params(...)) or surface_curation(g, pockets=1, ...) with
    surface_curation_params' fields as keywords. The result's surface is new; g is not changed."""
    return _surface_curation(geom, _params_from(surface_curation_params, params, keywords,
                                                "surface_curation"))
%}
