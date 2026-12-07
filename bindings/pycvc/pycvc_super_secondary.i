// pycvc_super_secondary.i — a shape's inside split into segments by the stable manifolds of the
// distance function's maxima inside its surface (inc/cvc/geometry/super_secondary.h), the
// VolumeRover SuperSecondaryStructures port (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4,
// V3): super_secondary_structures on a geometry's points, its result, and super_secondary_params
// with its parameter table (inc/cvc/geometry/super_secondary_params.h), so it takes keywords:
//
//   g = pycvc.geometry(app); g.add_vertices(xyz)          # a flat [x, y, z, ...] list, or a mesh read
//   r = pycvc.super_secondary_structures(g, segments=5)   # the GIL released meanwhile
//   r.segments[0].num_triangles(), r.features[0].volume, r.surface.num_triangles()
//
// pycvc.super_secondary_job(g, ...) is the same as a resumable job (pycvc_jobs.i). The stepper and
// the points-vector overloads are not wrapped: a geometry is how Python passes points.
%{
#include <cvc/geometry/super_secondary.h>
#include <cvc/geometry/super_secondary_params.h>
%}

// std::vector<cvc::geometry> is pycvc_lod.i's GeometryVector, included before this.
namespace std {
  %template(SuperSecondarySegmentVector) vector<cvc::super_secondary_segment>;
}

%ignore cvc::super_secondary_segment::color;
%extend cvc::super_secondary_segment {
  std::vector<double> color_copy() const {
    return std::vector<double>($self->color.begin(), $self->color.end());
  }
  %pythoncode %{
    color = property(color_copy, doc="Its geometry's colour, [r, g, b].")
    def __repr__(self):
        return "<super_secondary_segment: volume %g, %d cells, %d maxima, shown %d>" % (
            self.volume, self.cells, self.maxima, self.shown)
  %}
}

// The result's parts are copies Python owns: the member variables' own getters would hand out
// views into the struct, which dangle once it is collected.
%ignore cvc::super_secondary_result::surface;
%ignore cvc::super_secondary_result::point_index;
%ignore cvc::super_secondary_result::segments;
%ignore cvc::super_secondary_result::segment_point_index;
%ignore cvc::super_secondary_result::features;
%ignore cvc::super_secondary_result::warnings;
%extend cvc::super_secondary_result {
  cvc::geometry surface_copy() const { return $self->surface; }
  std::vector<unsigned long> point_index_copy() const {
    return std::vector<unsigned long>($self->point_index.begin(), $self->point_index.end());
  }
  std::vector<cvc::geometry> segments_copy() const { return $self->segments; }
  std::vector<unsigned long> segment_point_index_of(int k) const {
    const std::vector<std::size_t> &v = $self->segment_point_index.at(std::size_t(k));
    return std::vector<unsigned long>(v.begin(), v.end());
  }
  std::vector<cvc::super_secondary_segment> features_copy() const { return $self->features; }
  std::vector<std::string> warnings_copy() const { return $self->warnings; }
  %pythoncode %{
    surface = property(surface_copy,
                       doc="Tight Cocone's watertight surface, facing out, over the input points "
                           "it uses.")
    point_index = property(point_index_copy,
                           doc="Per surface point: its index in the input points.")
    segments = property(segments_copy,
                        doc="The largest segments, the largest first: each its boundary facets, "
                            "facing out, in its colour.")
    features = property(features_copy,
                        doc="Every segment, the largest volume first.")
    warnings = property(warnings_copy, doc="What the legacy code printed or did silently.")
    def __repr__(self):
        return ("<super_secondary_result: %d segments, %d shown; %d surface triangles over %d "
                "of %d points, %d warnings>" % (
                    len(self.features), len(self.segments), self.surface.num_triangles(),
                    len(self.point_index), self.points, len(self.warnings)))
  %}
}

%ignore cvc::super_secondary_error;
%ignore cvc::super_secondary_stepper;
%ignore cvc::super_secondary_stepper_access;
%rename("$ignore", fullname=1) cvc::super_secondary_structures(
    const std::vector<std::array<double, 3>> &, const super_secondary_params &);
%rename("$ignore", fullname=1) cvc::super_secondary_structures(
    const std::vector<std::array<double, 3>> &);
%ignore cvc::super_secondary_job;  // pycvc_jobs.i wraps the geometry overload

// A run takes a while: other Python threads run meanwhile. Bad input raises ValueError.
%exception cvc::super_secondary_structures {
  try {
    pycvc::gil_release pycvc_nogil;
    $action
  } catch (const cvc::super_secondary_error &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%rename(_super_secondary_structures) cvc::super_secondary_structures;
%include "cvc/geometry/super_secondary.h"
PYCVC_PARAM_TABLE(super_secondary_params, cvc::super_secondary_params)

%pythoncode %{
def super_secondary_structures(geom, params=None, **keywords):
    """A shape's inside split into segments (only the geometry's points are read):
    super_secondary_structures(g, super_secondary_params(...)) or
    super_secondary_structures(g, segments=5, ...) with super_secondary_params' fields as
    keywords. The result's geometries are new; g is not changed."""
    return _super_secondary_structures(geom, _params_from(super_secondary_params, params, keywords,
                                                          "super_secondary_structures"))
%}
