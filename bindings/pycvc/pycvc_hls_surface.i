// pycvc_hls_surface.i — a higher-order level set surface as a volume (inc/cvc/volume/hls_surface.h),
// the HLevelSet port (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V4): hls_surface on a
// geometry's points (VolumeRover2's HLS Surface) or a molecule's atoms (TexMol's T2), its result,
// and hls_surface_params with its parameter table (inc/cvc/volume/hls_surface_params.h), so it
// takes keywords:
//
//   g = pycvc.geometry(app); g.add_vertices(xyz)          # a flat [x, y, z, ...] list
//   r = pycvc.hls_surface(app, g, edge_length=0.8, max_dim=64)     # the GIL released meanwhile
//   r.field (a volume, larger outside), r.isovalue (its surface's level), r.source ("points")
//   m = pycvc.read_molecule(app, "1grl.pdb")
//   r = pycvc.hls_surface(app, m, dim=64, iterations=2)  # r.isovalue == -1.4
//
// pycvc.hls_surface_job(app, g_or_m, ...) is the same as a resumable job (pycvc_jobs.i). The
// stepper and the points- and atoms-vector overloads are not wrapped: a geometry or a molecule is
// how Python passes them. An enum field (scheme) takes its name as text.
%{
#include <cvc/mol/molecule.h>
#include <cvc/volume/hls_surface.h>
#include <cvc/volume/hls_surface_params.h>
%}

%naturalvar cvc::hls_surface_params::box;
%naturalvar cvc::hls_surface_params::dims;

// The result holds a volume, which has no default constructor, so neither has the result: SWIG
// must not make one, and returns it through its value wrapper.
%nodefaultctor cvc::hls_surface_result;
%feature("valuewrapper") cvc::hls_surface_result;

// The result's volume is a copy Python owns (it shares the voxels), and the source is its name.
%ignore cvc::hls_surface_result::field;
%ignore cvc::hls_surface_result::source;
%ignore cvc::hls_source;
%rename("$ignore", fullname=1) cvc::to_string(hls_source);
%extend cvc::hls_surface_result {
  cvc::volume field_copy() const { return $self->field; }
  std::string source_name() const { return cvc::to_string($self->source); }
  %pythoncode %{
    field = property(field_copy,
                     doc="The level-set function, larger outside: its isosurface at isovalue is "
                         "the surface.")
    source = property(source_name, doc="'points' or 'atoms': the method that made it.")
    def __repr__(self):
        return "<hls_surface_result: %s, %d inputs, %dx%dx%d, isovalue %g, %d iterations>" % (
            self.source, self.inputs, self.field.XDim(), self.field.YDim(), self.field.ZDim(),
            self.isovalue, self.iterations)
  %}
}

%ignore cvc::hls_surface_error;
%ignore cvc::hls_surface_stepper;
%ignore cvc::hls_atom;
%ignore cvc::hls_atoms;
%ignore cvc::hls_surface;      // wrapped below, with the app Python holds
%ignore cvc::hls_surface_job;  // pycvc_jobs.i wraps it the same way
%include "cvc/volume/hls_surface.h"
PYCVC_PARAM_TABLE(hls_surface_params, cvc::hls_surface_params)

// A surface takes a while: other Python threads run meanwhile. Bad input raises ValueError.
%define PYCVC_HLS_LONG(FN)
%exception FN {
  try {
    pycvc::gil_release pycvc_nogil;
    $action
  } catch (const cvc::hls_surface_error &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%enddef
PYCVC_HLS_LONG(_hls_surface_points)
PYCVC_HLS_LONG(_hls_surface_atoms)

%inline %{
cvc::hls_surface_result _hls_surface_points(std::shared_ptr<cvc::app> app, const cvc::geometry &g,
                                            const cvc::hls_surface_params &p) {
  if (!app)
    throw std::invalid_argument("hls_surface: app is None");
  return cvc::hls_surface(*app, g, p);
}
cvc::hls_surface_result _hls_surface_atoms(std::shared_ptr<cvc::app> app,
                                           const cvc::mol::molecule &m,
                                           const cvc::hls_surface_params &p) {
  if (!app)
    throw std::invalid_argument("hls_surface: app is None");
  return cvc::hls_surface(*app, m, p);
}
%}

%pythoncode %{
def hls_surface(app, data, params=None, **keywords):
    """The HLS surface of a geometry's points (Xu and Li's method, VolumeRover2's) or a molecule's
    atoms (TexMol's) as a volume: hls_surface(app, g, edge_length=0.8, max_dim=64) or
    hls_surface(app, m, dim=64, iterations=2), or with an hls_surface_params. The result's field
    is the level-set function, larger outside; its isovalue is the surface's level."""
    p = _params_from(hls_surface_params, params, keywords, "hls_surface")
    if isinstance(data, molecule):
        return _hls_surface_atoms(app, data, p)
    return _hls_surface_points(app, data, p)
%}
