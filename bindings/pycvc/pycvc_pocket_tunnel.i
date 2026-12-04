// pycvc_pocket_tunnel.i — the pockets, tunnels and voids of a surface
// (inc/cvc/geometry/pocket_tunnel.h), the VolumeRover and TexMol PocketTunnel port
// (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §3, T5b): pocket_tunnel on a geometry's points, its
// result, and pocket_tunnel_params with its parameter table (inc/cvc/geometry/pocket_tunnel_params.h),
// so it takes keywords:
//
//   g = pycvc.geometry(app); g.add_vertices(xyz)      # a flat [x, y, z, ...] list, or a mesh read
//   r = pycvc.pocket_tunnel(g, pockets=5, tunnels=2)  # the GIL released meanwhile
//   r.features[0].kind, r.features[0].mouths, r.features[0].volume, r.surface.num_triangles()
//
// pycvc.pocket_tunnel_job(g, ...) is the same as a resumable job (pycvc_jobs.i). The stepper and
// the points-vector overloads are not wrapped: a geometry is how Python passes points.
%{
#include <cvc/geometry/pocket_tunnel.h>
#include <cvc/geometry/pocket_tunnel_params.h>
%}

namespace std {
  %template(PocketFeatureVector) vector<cvc::pocket_feature>;
}

// A feature's kind as its name ("pocket", "tunnel" or "void"), not the enum's number.
%ignore cvc::pocket_kind;
%ignore cvc::pocket_feature::kind;
%rename("$ignore", fullname=1) cvc::to_string(pocket_kind);
%extend cvc::pocket_feature {
  std::string kind_name() const { return cvc::to_string($self->kind); }
  %pythoncode %{
    kind = property(kind_name, doc="'pocket' (one mouth), 'tunnel' (more) or 'void' (none).")
    def __repr__(self):
        return "<pocket_feature: %s, %d mouths, volume %g, %d cells, shown %d>" % (
            self.kind, self.mouths, self.volume, self.cells, self.shown)
  %}
}

// The result's parts are copies Python owns: the member variables' own getters would hand out
// views into the struct, which dangle once it is collected.
%ignore cvc::pocket_tunnels::surface;
%ignore cvc::pocket_tunnels::feature_of_tri;
%ignore cvc::pocket_tunnels::tri_on_surface;
%ignore cvc::pocket_tunnels::features;
%ignore cvc::pocket_tunnels::warnings;
%extend cvc::pocket_tunnels {
  cvc::geometry surface_copy() const { return $self->surface; }
  std::vector<int> feature_of_tri_copy() const { return $self->feature_of_tri; }
  std::vector<int> tri_on_surface_copy() const {
    return std::vector<int>($self->tri_on_surface.begin(), $self->tri_on_surface.end());
  }
  std::vector<cvc::pocket_feature> features_copy() const { return $self->features; }
  std::vector<std::string> warnings_copy() const { return $self->warnings; }
  %pythoncode %{
    surface = property(surface_copy,
                       doc="The shown features' boundary facets over every input point, coloured.")
    feature_of_tri = property(feature_of_tri_copy,
                              doc="Per surface triangle: the feature it bounds (into features).")
    tri_on_surface = property(tri_on_surface_copy,
                              doc="Per surface triangle: 1 when the colour rule counts it on the "
                                  "surface, 0 for a mouth's.")
    features = property(features_copy,
                        doc="Every cluster outside the surface, the largest volume first.")
    warnings = property(warnings_copy, doc="What the legacy code printed or did silently.")
    def __repr__(self):
        return ("<pocket_tunnels: %d tunnels, %d pockets, %d voids; %d triangles over %d points, "
                "%d warnings>" % (self.tunnels, self.pockets, self.voids,
                                  self.surface.num_triangles(), self.points, len(self.warnings)))
  %}
}

%ignore cvc::pocket_tunnel_error;
%ignore cvc::pocket_tunnel_stepper;
%ignore cvc::pocket_tunnel_stepper_access;
%ignore cvc::pocket_tunnel_stepper_for;
%rename("$ignore", fullname=1) cvc::pocket_tunnel(const std::vector<std::array<double, 3>> &,
                                                  const pocket_tunnel_params &);
%rename("$ignore", fullname=1) cvc::pocket_tunnel(const std::vector<std::array<double, 3>> &);
%ignore cvc::pocket_tunnel_job;  // pycvc_jobs.i wraps the geometry overload

// A run takes a while: other Python threads run meanwhile. Bad input raises ValueError.
%exception cvc::pocket_tunnel {
  try {
    pycvc::gil_release pycvc_nogil;
    $action
  } catch (const cvc::pocket_tunnel_error &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%rename(_pocket_tunnel) cvc::pocket_tunnel;
%include "cvc/geometry/pocket_tunnel.h"
PYCVC_PARAM_TABLE(pocket_tunnel_params, cvc::pocket_tunnel_params)

%pythoncode %{
def pocket_tunnel(geom, params=None, **keywords):
    """The pockets, tunnels and voids of a surface (only its points are read):
    pocket_tunnel(g, pocket_tunnel_params(...)) or pocket_tunnel(g, pockets=5, ...) with
    pocket_tunnel_params' fields as keywords."""
    return _pocket_tunnel(geom, _params_from(pocket_tunnel_params, params, keywords,
                                             "pocket_tunnel"))
%}
