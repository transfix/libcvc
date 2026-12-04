// pycvc_secondary_structures.i — a protein's helices and sheets from its density map's isosurface
// (inc/cvc/geometry/secondary_structures.h), the VolumeRover and TexMol SecondaryStructures port
// (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §3, T5b): find_secondary_structures on a surface,
// select_secondary_structures again on the skeleton a run kept, the result, and secondary_params
// with its parameter table (inc/cvc/geometry/secondary_structures_params.h), so both take keywords:
//
//   s = pycvc.find_secondary_structures(app, surface, helix_count=10)   # the GIL released
//   [h.length for h in s.helices], [sh.area for sh in s.sheets], s.helix_geometry.num_triangles()
//   t = pycvc.select_secondary_structures(app, s.skeleton, helix_min_length=8)   # quick
//
// Both take the app (pycvc.make_app()) the result's geometries belong to.
// pycvc.find_secondary_structures_job(app, surface, ...) is the same as a resumable job
// (pycvc_jobs.i). The stepper is not wrapped; the skeleton graph is opaque to Python but for its
// sizes: it is what select reads.
%{
#include <cvc/geometry/secondary_structures.h>
#include <cvc/geometry/secondary_structures_params.h>

namespace pycvc {
// Points as a flat [x, y, z, ...] list.
inline std::vector<double> flat_points(const std::vector<std::array<double, 3>> &p) {
  std::vector<double> out;
  out.reserve(3 * p.size());
  for (const auto &q : p)
    out.insert(out.end(), q.begin(), q.end());
  return out;
}
} // namespace pycvc
%}

namespace std {
  %template(SecondaryHelixVector) vector<cvc::secondary_helix>;
  %template(SecondarySheetVector) vector<cvc::secondary_sheet>;
}

%ignore cvc::secondary_helix::start;
%ignore cvc::secondary_helix::end;
%ignore cvc::secondary_helix::points;
%extend cvc::secondary_helix {
  std::vector<double> start_copy() const { return {$self->start[0], $self->start[1], $self->start[2]}; }
  std::vector<double> end_copy() const { return {$self->end[0], $self->end[1], $self->end[2]}; }
  std::vector<double> points_copy() const { return pycvc::flat_points($self->points); }
  %pythoncode %{
    start = property(start_copy, doc="The axis's start, [x, y, z].")
    end = property(end_copy, doc="The axis's end, [x, y, z].")
    points = property(points_copy, doc="The skeleton points it was fitted to, [x, y, z, ...].")
    def __repr__(self):
        return "<secondary_helix: length %g, radius %g>" % (self.length, self.radius)
  %}
}
%extend cvc::secondary_sheet {
  %pythoncode %{
    def __repr__(self):
        return "<secondary_sheet: area %g, %d polygons, component %d>" % (
            self.area, self.polygons, self.component)
  %}
}

// The skeleton graph: what select reads, opaque but for its sizes.
%ignore cvc::secondary_skeleton::edge;
%ignore cvc::secondary_skeleton::face;
%ignore cvc::secondary_skeleton::points;
%ignore cvc::secondary_skeleton::edges;
%ignore cvc::secondary_skeleton::faces;
%ignore cvc::secondary_skeleton::component_area;
%extend cvc::secondary_skeleton {
  std::size_t num_points() const { return $self->points.size(); }
  std::size_t num_edges() const { return $self->edges.size(); }
  std::size_t num_faces() const { return $self->faces.size(); }
  std::vector<double> component_areas() const { return $self->component_area; }
  %pythoncode %{
    def __repr__(self):
        return "<secondary_skeleton: %d points, %d edges, %d polygons>" % (
            self.num_points(), self.num_edges(), self.num_faces())
  %}
}

// The result's parts are copies Python owns: the member variables' own getters would hand out
// views into the struct, which dangle once it is collected.
%ignore cvc::secondary_structures::helices;
%ignore cvc::secondary_structures::sheets;
%ignore cvc::secondary_structures::helix_geometry;
%ignore cvc::secondary_structures::helix_of_tri;
%ignore cvc::secondary_structures::sheet_geometry;
%ignore cvc::secondary_structures::sheet_of_tri;
%ignore cvc::secondary_structures::skeleton_geometry;
%ignore cvc::secondary_structures::helix_widths;
%ignore cvc::secondary_structures::sheet_widths;
%ignore cvc::secondary_structures::skeleton;
%ignore cvc::secondary_structures::warnings;
%extend cvc::secondary_structures {
  std::vector<cvc::secondary_helix> helices_copy() const { return $self->helices; }
  std::vector<cvc::secondary_sheet> sheets_copy() const { return $self->sheets; }
  cvc::geometry helix_geometry_copy() const { return $self->helix_geometry; }
  std::vector<int> helix_of_tri_copy() const { return $self->helix_of_tri; }
  cvc::geometry sheet_geometry_copy() const { return $self->sheet_geometry; }
  std::vector<int> sheet_of_tri_copy() const { return $self->sheet_of_tri; }
  cvc::geometry skeleton_geometry_copy() const { return $self->skeleton_geometry; }
  std::vector<double> helix_widths_copy() const { return $self->helix_widths; }
  std::vector<double> sheet_widths_copy() const { return $self->sheet_widths; }
  cvc::secondary_skeleton skeleton_copy() const { return $self->skeleton; }
  std::vector<std::string> warnings_copy() const { return $self->warnings; }
  %pythoncode %{
    helices = property(helices_copy, doc="The helices, the longest first.")
    sheets = property(sheets_copy, doc="The sheets, the largest first.")
    helix_geometry = property(helix_geometry_copy,
                              doc="Triangles: each helix a closed cylinder, magenta.")
    helix_of_tri = property(helix_of_tri_copy, doc="Per helix_geometry triangle: its helix.")
    sheet_geometry = property(sheet_geometry_copy,
                              doc="Triangles: the sheets' polygons, a colour per sheet.")
    sheet_of_tri = property(sheet_of_tri_copy, doc="Per sheet_geometry triangle: its sheet.")
    skeleton_geometry = property(skeleton_geometry_copy,
                                 doc="Lines: every edge of the skeleton graph.")
    helix_widths = property(helix_widths_copy,
                            doc="The widths of the U2 edges that can be helices (a histogram's).")
    sheet_widths = property(sheet_widths_copy, doc="The widths of every polygon (a histogram's).")
    skeleton = property(skeleton_copy,
                        doc="The skeleton graph: select_secondary_structures reads it.")
    warnings = property(warnings_copy, doc="What the legacy code printed or did silently.")
    def __repr__(self):
        return "<secondary_structures: %d helices (of %d), %d sheets (of %d), %d warnings>" % (
            len(self.helices), self.helix_candidates, len(self.sheets), self.sheet_candidates,
            len(self.warnings))
  %}
}

%ignore cvc::secondary_error;
%ignore cvc::secondary_stepper;
%ignore cvc::find_secondary_structures; // given below with the app pycvc.make_app() makes
%ignore cvc::select_secondary_structures;
%ignore cvc::find_secondary_structures_job; // pycvc_jobs.i wraps it
%include "cvc/geometry/secondary_structures.h"
PYCVC_PARAM_TABLE(secondary_params, cvc::secondary_params)

// A run takes a while: other Python threads run meanwhile. Bad input raises ValueError.
%define PYCVC_SECONDARY_LONG(FN)
%exception FN {
  try {
    pycvc::gil_release pycvc_nogil;
    $action
  } catch (const cvc::secondary_error &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%enddef
PYCVC_SECONDARY_LONG(_find_secondary_structures)
PYCVC_SECONDARY_LONG(_select_secondary_structures)

%inline %{
cvc::secondary_structures _find_secondary_structures(std::shared_ptr<cvc::app> app,
                                                     const cvc::geometry &surface,
                                                     const cvc::secondary_params &p) {
  if (!app)
    throw std::invalid_argument("find_secondary_structures: app is None");
  return cvc::find_secondary_structures(*app, surface, p);
}
cvc::secondary_structures _select_secondary_structures(std::shared_ptr<cvc::app> app,
                                                       const cvc::secondary_skeleton &skeleton,
                                                       const cvc::secondary_params &p) {
  if (!app)
    throw std::invalid_argument("select_secondary_structures: app is None");
  return cvc::select_secondary_structures(*app, skeleton, p);
}
%}

%pythoncode %{
def find_secondary_structures(app, surface, params=None, **keywords):
    """A protein's helices and sheets from its map's isosurface (the vertices its triangles use,
    or all of its points when it has none): find_secondary_structures(app, g,
    secondary_params(...)) or find_secondary_structures(app, g, helix_count=10, ...) with
    secondary_params' fields as keywords."""
    return _find_secondary_structures(app, surface,
                                      _params_from(secondary_params, params, keywords,
                                                   "find_secondary_structures"))


def select_secondary_structures(app, skeleton, params=None, **keywords):
    """The helices and sheets again from the skeleton a run kept (result.skeleton), with other
    parameters: what the legacy GUI did when a slider moved. Only the helix_* and sheet_* fields
    matter."""
    return _select_secondary_structures(app, skeleton,
                                        _params_from(secondary_params, params, keywords,
                                                     "select_secondary_structures"))
%}
