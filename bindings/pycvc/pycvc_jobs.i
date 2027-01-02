// pycvc_jobs.i — cvc::result_job<R> (inc/cvc/core/result_job.h), wrapped once, generically
// (docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.4, §1.9). A port's job function returns
// std::unique_ptr<cvc::result_job<R>>; PYCVC_RESULT_JOB(pyname, R) gives that job to Python:
//
//   job = pycvc.contour_tree_job(vol, pycvc.contour_tree_options(max_dim=64))
//   while not job.step(4096):          # the GIL is released inside each step
//       print(job.phase(), job.progress())
//   tree = job.result()                # or job.take_result()
//
// The members: step(budget) (true once done; budget 0 runs to the end), done(), cancel() (from any
// thread), cancelled(), phase(), progress() (in [0, 1], never falling), status(), failed(),
// error(), has_result(), result(), take_result(), work_ms(), max_step_ms() and steps(). result()
// raises ValueError or RuntimeError with the stepper's own message after a failure, and
// RuntimeError before the job is done, after a cancel, and once the result was taken. job.run()
// steps it to the end, calling progress(phase, fraction) after each step when given, and returns
// the result.
//
// result() hands Python a copy, which it owns: a reference into the job would dangle once the job
// is gone (pycvc.contour_tree_job(vol).run() drops its job at once) or its result taken.
// take_result() moves the result out, with no copy.
//
// SWIG cannot read result_job.h's C++20 concepts, so the class's members are declared here as the
// header has them: this is the real cvc::result_job<R>, not a facade. The one difference: result(),
// a const R & in C++, is declared by value, so that SWIG copies it.

%{
#include <cvc/core/result_job.h>
#include <cvc/volume/volume_jobs.h>
#include <stdexcept>
%}

namespace cvc {
template <class R> class result_job {
public:
  virtual ~result_job();
  bool step(std::size_t budget);
  bool done() const;
  void cancel();
  bool cancelled() const;
  const char *phase() const;
  double progress() const;
  std::string status() const;
  bool failed() const;
  std::string error() const;
  bool has_result() const;
  R result() const; // a const R & in C++: by value here, so Python owns a copy
  R take_result();
  double work_ms() const;
  double max_step_ms() const;
  std::size_t steps() const;

protected:
  result_job();
};
} // namespace cvc

%define PYCVC_RESULT_JOB(PYNAME, R)
%unique_ptr(cvc::result_job< R >)
// A step runs the routine: other Python threads go on meanwhile.
%exception cvc::result_job< R >::step {
  try {
    pycvc::gil_release pycvc_nogil;
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%exception cvc::result_job< R >::result {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  } catch (const cvc::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%exception cvc::result_job< R >::take_result {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  } catch (const cvc::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%template(PYNAME) cvc::result_job< R >;
%extend cvc::result_job< R > {
  %pythoncode %{
    def run(self, budget=4096, progress=None):
        """Step to the end (`budget` units a step), calling progress(phase, fraction) after each
        step when given; return the result."""
        while not self.step(budget):
            if progress is not None:
                progress(self.phase(), self.progress())
        return self.result()

    def __repr__(self):
        return "<%s %s>" % (type(self).__name__, self.status())
  %}
}
%enddef

// The volume jobs (cvc/volume/volume_jobs.h): the contour tree (pycvc_contour_tree.i wraps the
// tree and its options) and the resize.
PYCVC_RESULT_JOB(result_job_contour_tree, cvc::contour_tree)
PYCVC_RESULT_JOB(result_job_volume, cvc::volume)
%exception cvc::contour_tree_job {
  try {
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
// cvc::dimension is opaque to Python (pycvc.i), so the resize takes nx, ny, nz, as
// volume.resample does.
%ignore cvc::resize_job;
%include "cvc/volume/volume_jobs.h"
%exception resize_job {
  try {
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  } catch (const cvc::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
// pycvc.resize_job(vol, nx, ny, nz): cvc::resize_job(vol, cvc::dimension(nx, ny, nz)).
std::unique_ptr<cvc::result_job<cvc::volume>> resize_job(const cvc::volume &src, unsigned long nx,
                                                         unsigned long ny, unsigned long nz) {
  return cvc::resize_job(src, cvc::dimension(nx, ny, nz));
}
%}
// The volume filters as a job (cvc/volume/volume_filter.h; pycvc_volume_filter.i wraps the
// parameters): pycvc.volume_filter_job(vol, filter="gdtv", gdtv_iterations=3) or
// (vol, pycvc.volume_filter_params(...)). Its result is a cvc::volume Python owns (the C++ job's is
// a shared pointer to a const volume, which nodes share).
%exception _volume_filter_job {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::volume>> _volume_filter_job(const cvc::volume &vol,
                                                                 const cvc::volume_filter_params &p) {
  return cvc::make_result_job<cvc::volume>(
      std::make_unique<cvc::volume_filter_stepper>(std::make_shared<const cvc::volume>(vol), p),
      [](cvc::volume_filter_stepper &s) { return cvc::volume(*s.take()); });
}
%}
%pythoncode %{
def volume_filter_job(vol, params=None, **keywords):
    """filter_volume as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    return _volume_filter_job(vol, _params_from(volume_filter_params, params, keywords,
                                                "volume_filter_job"))
%}
// The seeded segmentation job (cvc/volume/segmentation.h; pycvc_segmentation.i wraps the result
// and its parameters): pycvc.segment_seeded_job(vol, seeds, t_low=0.1, ...) or
// (vol, seeds, pycvc.seeded_segmentation_params(...)).
PYCVC_RESULT_JOB(result_job_seeded_segmentation, cvc::seeded_segmentation)
%exception _segment_seeded_job {
  try {
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::seeded_segmentation>>
_segment_seeded_job(const cvc::volume &vol, const cvc::point_classes &seeds,
                    const cvc::seeded_segmentation_params &p) {
  return cvc::segment_seeded_job(vol, seeds, p);
}
%}
%pythoncode %{
def segment_seeded_job(vol, seeds, params=None, **keywords):
    """segment_seeded as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    return _segment_seeded_job(vol, seeds,
                               _seeded_segmentation_params(params, keywords, "segment_seeded_job"))
%}
// EM material classification as a job (cvc/volume/material_classes.h; pycvc_material_classes.i
// wraps the result and its parameters): pycvc.material_job(vol, classes=4, ...) or
// (vol, pycvc.material_params(...)). The job holds its own copy of the volume (sharing voxels).
PYCVC_RESULT_JOB(result_job_material_classes, cvc::material_classes)
%exception _material_job {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::material_classes>>
_material_job(const cvc::volume &vol, const cvc::material_params &p) {
  return cvc::material_job(std::make_shared<const cvc::volume>(vol), p);
}
%}
%pythoncode %{
def material_job(vol, params=None, **keywords):
    """classify_materials as a resumable job: step(budget), progress(), phase(), cancel(),
    result()."""
    return _material_job(vol, _params_from(material_params, params, keywords, "material_job"))
%}

// The paper's seeds as a job: pycvc.critical_point_seeds_job(vol, cp_feature_threshold=0.3, ...).
PYCVC_RESULT_JOB(result_job_point_classes, cvc::point_classes)
%exception _critical_point_seeds_job {
  try {
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::point_classes>>
_critical_point_seeds_job(const cvc::volume &vol, const cvc::seeded_segmentation_params &p) {
  return cvc::critical_point_seeds_job(vol, p);
}
%}
%pythoncode %{
def critical_point_seeds_job(vol, params=None, **keywords):
    """critical_point_seeds as a resumable job: step(budget), progress(), phase(), cancel(),
    result()."""
    return _critical_point_seeds_job(vol, _seeded_segmentation_params(params, keywords,
                                                                     "critical_point_seeds_job"))
%}
// The skeleton job (cvc/geometry/skeleton.h; pycvc_skeleton.i wraps the result and its
// parameters): pycvc.skeletonize_job(g, robust=True, ...) or (g, pycvc.skeleton_params(...)).
PYCVC_RESULT_JOB(result_job_skeleton, cvc::skeleton)
%exception _skeletonize_job {
  try {
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::skeleton>> _skeletonize_job(const cvc::geometry &g,
                                                                 const cvc::skeleton_params &p) {
  return cvc::skeletonize_job(g, p);
}
%}
%pythoncode %{
def skeletonize_job(geom, params=None, **keywords):
    """skeletonize as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    if params is None:
        params = skeleton_params(**keywords)
    elif keywords:
        raise TypeError("skeletonize_job: pass a skeleton_params or keywords, not both")
    return _skeletonize_job(geom, params)
%}
// The Tight Cocone job (cvc/geometry/tight_cocone.h; pycvc_tight_cocone.i wraps the result and its
// parameters): pycvc.tight_cocone_job(g, robust=True, ...) or (g, pycvc.tight_cocone_params(...)).
PYCVC_RESULT_JOB(result_job_tight_cocone_result, cvc::tight_cocone_result)
%exception _tight_cocone_job {
  try {
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::tight_cocone_result>>
_tight_cocone_job(const cvc::geometry &g, const cvc::tight_cocone_params &p) {
  return cvc::tight_cocone_job(g, p);
}
%}
%pythoncode %{
def tight_cocone_job(geom, params=None, **keywords):
    """tight_cocone as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    if params is None:
        params = tight_cocone_params(**keywords)
    elif keywords:
        raise TypeError("tight_cocone_job: pass a tight_cocone_params or keywords, not both")
    return _tight_cocone_job(geom, params)
%}
// The PocketTunnel job (cvc/geometry/pocket_tunnel.h; pycvc_pocket_tunnel.i wraps the result and its
// parameters): pycvc.pocket_tunnel_job(g, pockets=5, ...) or (g, pycvc.pocket_tunnel_params(...)).
PYCVC_RESULT_JOB(result_job_pocket_tunnels, cvc::pocket_tunnels)
%exception _pocket_tunnel_job {
  try {
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::pocket_tunnels>>
_pocket_tunnel_job(const cvc::geometry &g, const cvc::pocket_tunnel_params &p) {
  return cvc::pocket_tunnel_job(g, p);
}
%}
%pythoncode %{
def pocket_tunnel_job(geom, params=None, **keywords):
    """pocket_tunnel as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    return _pocket_tunnel_job(geom, _params_from(pocket_tunnel_params, params, keywords,
                                                 "pocket_tunnel_job"))
%}
// The surface curation job (cvc/geometry/surface_curation.h; pycvc_surface_curation.i wraps the
// result and its parameters): pycvc.surface_curation_job(g, pockets=1, ...) or
// (g, pycvc.surface_curation_params(...)).
PYCVC_RESULT_JOB(result_job_surface_curation_result, cvc::surface_curation_result)
%exception _surface_curation_job {
  try {
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::surface_curation_result>>
_surface_curation_job(const cvc::geometry &g, const cvc::surface_curation_params &p) {
  return cvc::surface_curation_job(g, p);
}
%}
%pythoncode %{
def surface_curation_job(geom, params=None, **keywords):
    """surface_curation as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    return _surface_curation_job(geom, _params_from(surface_curation_params, params, keywords,
                                                    "surface_curation_job"))
%}
// The super-secondary structures job (cvc/geometry/super_secondary.h; pycvc_super_secondary.i
// wraps the result and its parameters): pycvc.super_secondary_job(g, segments=5, ...) or
// (g, pycvc.super_secondary_params(...)).
PYCVC_RESULT_JOB(result_job_super_secondary_result, cvc::super_secondary_result)
%exception _super_secondary_job {
  try {
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::super_secondary_result>>
_super_secondary_job(const cvc::geometry &g, const cvc::super_secondary_params &p) {
  return cvc::super_secondary_job(g, p);
}
%}
%pythoncode %{
def super_secondary_job(geom, params=None, **keywords):
    """super_secondary_structures as a resumable job: step(budget), progress(), phase(), cancel(),
    result()."""
    return _super_secondary_job(geom, _params_from(super_secondary_params, params, keywords,
                                                   "super_secondary_job"))
%}
// The tiler job (cvc/geometry/tiler.h; pycvc_tiler.i wraps the result and its parameters):
// pycvc.tile_contours_job(stack, curation_delta=0.01, ...) or (stack, pycvc.tile_params(...)).
PYCVC_RESULT_JOB(result_job_tile_result, cvc::tile_result)
%exception _tile_contours_job {
  try {
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::tile_result>>
_tile_contours_job(const cvc::contour_stack &stack, const cvc::tile_params &p) {
  return cvc::tile_contours_job(stack, p);
}
%}
%pythoncode %{
def tile_contours_job(stack, params=None, **keywords):
    """tile_contours as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    return _tile_contours_job(stack, _tile_params(params, keywords, "tile_contours_job"))
%}
// Each class's surface of a label volume (cvc/volume/class_surfaces.h; pycvc_volume_grid_segment.i
// wraps the result and its parameters): pycvc.class_surfaces_job(labels, smoothing=6, ...).
PYCVC_RESULT_JOB(result_job_class_surface_result, cvc::class_surface_result)
%exception _class_surfaces_job {
  try {
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::class_surface_result>>
_class_surfaces_job(const cvc::volume &labels, const cvc::class_surface_params &p) {
  return cvc::class_surfaces_job(labels, p);
}
%}
%pythoncode %{
def class_surfaces_job(labels, params=None, **keywords):
    """class_surfaces as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    return _class_surfaces_job(labels, _class_surface_params(params, keywords,
                                                             "class_surfaces_job"))
%}
// The volume_grid Segmentation tab's run (cvc/volume/volume_grid_segment.h): segment_seeded,
// then class_surfaces on its labels, as one job with one progress:
// pycvc.volume_grid_segment_job(vol, seeds, t_low=0.2, mesh={"smoothing": 6}, surfaces=True).
PYCVC_RESULT_JOB(result_job_volume_grid_segment_result, cvc::volume_grid_segment_result)
%exception _volume_grid_segment_job {
  try {
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::volume_grid_segment_result>>
_volume_grid_segment_job(const cvc::volume &vol, const cvc::point_classes &seeds,
                         const cvc::seeded_segmentation_params &p,
                         const cvc::class_surface_params &mesh, bool surfaces) {
  return cvc::make_result_job(
      std::make_unique<cvc::volume_grid_segment_stepper>(vol, seeds, p, mesh, surfaces));
}
%}
%pythoncode %{
def volume_grid_segment_job(vol, seeds, params=None, mesh=None, surfaces=True, **keywords):
    """The volume_grid's segment run as a resumable job: segment_seeded (a
    seeded_segmentation_params, or its fields as keywords), then (with surfaces) class_surfaces on
    the labels (mesh: a class_surface_params or a dict of its fields). result() is a
    volume_grid_segment_result: .segmentation and .surfaces."""
    p = _seeded_segmentation_params(params, keywords, "volume_grid_segment_job")
    if mesh is None:
        m = class_surface_params()
    elif isinstance(mesh, dict):
        m = _class_surface_params(None, mesh, "volume_grid_segment_job")
    else:
        m = mesh
    return _volume_grid_segment_job(vol, seeds, p, m, bool(surfaces))
%}
// A volume grid's contours tiled (cvc/volume/volume_grid_contours.h; pycvc_volume_grid_contours.i
// wraps the result): pycvc.tile_grid_contours_job(contours, curation_delta=0.01, ...).
PYCVC_RESULT_JOB(result_job_grid_tile_result, cvc::grid_tile_result)
%exception _tile_grid_contours_job {
  try {
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::grid_tile_result>>
_tile_grid_contours_job(const cvc::grid_contours &c, const cvc::tile_params &p) {
  return cvc::tile_grid_contours_job(c, p);
}
%}
%pythoncode %{
def tile_grid_contours_job(contours, params=None, **keywords):
    """tile_grid_contours as a resumable job: step(budget), progress(), phase(), cancel(),
    result()."""
    return _tile_grid_contours_job(contours,
                                   _tile_params(params, keywords, "tile_grid_contours_job"))
%}
// The molecule jobs (cvc/mol/; pycvc_mol.i wraps the results and their parameters):
// pycvc.build_view_job(app, m, style="cartoon"), blur_job(app, m, resolution=2.0),
// blur_with_colors_job(app, m, color_by="chain"), ses_job(app, m, dims=[64, 64, 64]),
// surface_job(field, isovalue=1.4), skin_points_job(m, mesh), populate_skin_job(m, seed=1),
// torsions_job(m) and group_tree_job(m). Each copies the molecule; build_view_job and blur_job keep
// the app alive for as long as the job lives.
%{
namespace pycvc {
// A stepper that holds an app & beside the app it holds: declared first, the app outlives it.
template <class S> struct app_stepper {
  std::shared_ptr<cvc::app> app;
  S s;
  template <class... A>
  explicit app_stepper(std::shared_ptr<cvc::app> a, A &&...args)
      : app(std::move(a)), s(*app, std::forward<A>(args)...) {}
  bool step(std::size_t budget) { return s.step(budget); }
  bool done() const { return s.done(); }
  const char *phase() const { return s.phase(); }
  double progress() const { return s.progress(); }
  std::string status() const { return s.status(); }
  void cancel() { s.cancel(); }
  auto take() { return s.take(); }
};
// blur_stepper whose result is the density and its colours.
struct colored_blur_stepper {
  cvc::mol::blur_stepper s;
  colored_blur_stepper(cvc::app &a, const cvc::mol::molecule &m, const cvc::mol::blur_params &p,
                       std::vector<cvc::mol::rgb8> colors)
      : s(a, m, p, colors) {
    if (p.color_by.empty() && colors.empty())
      throw std::invalid_argument("blur_with_colors_job: no color_by and no colors");
  }
  bool step(std::size_t budget) { return s.step(budget); }
  bool done() const { return s.done(); }
  const char *phase() const { return s.phase(); }
  double progress() const { return s.progress(); }
  std::string status() const { return s.status(); }
  void cancel() { s.cancel(); }
  cvc::mol::colored_density take() {
    cvc::volume density = s.take();
    return cvc::mol::colored_density{std::move(density), s.take_colors()};
  }
};
} // namespace pycvc
%}
PYCVC_RESULT_JOB(result_job_molecule_view, cvc::mol::molecule_view)
PYCVC_RESULT_JOB(result_job_colored_density, cvc::mol::colored_density)
PYCVC_RESULT_JOB(result_job_residue_torsions, std::vector<cvc::mol::residue_torsions>)
PYCVC_RESULT_JOB(result_job_group_tree, cvc::mol::group_tree)
PYCVC_RESULT_JOB(result_job_molecular_surface, cvc::mol::molecular_surface)
PYCVC_RESULT_JOB(result_job_f2d_points, cvc::mol::f2d_points)
PYCVC_RESULT_JOB(result_job_populated_skin, cvc::mol::populated_skin)
%exception _skin_points_job {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%exception _populate_skin_job {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%exception _surface_job {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%exception _build_view_job {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%exception _ses_job {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%exception _blur_with_colors_job {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%exception _blur_job {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::mol::molecule_view>>
_build_view_job(std::shared_ptr<cvc::app> app, const cvc::mol::molecule &m,
                const cvc::mol::view_params &p) {
  if (!app)
    throw std::invalid_argument("build_view_job: app is None");
  return cvc::make_result_job(std::make_unique<pycvc::app_stepper<cvc::mol::build_view_stepper>>(
      std::move(app), std::make_shared<const cvc::mol::molecule>(m), p));
}
std::unique_ptr<cvc::result_job<cvc::volume>> _blur_job(std::shared_ptr<cvc::app> app,
                                                        const cvc::mol::molecule &m,
                                                        const cvc::mol::blur_params &p) {
  if (!app)
    throw std::invalid_argument("blur_job: app is None");
  return cvc::make_result_job(
      std::make_unique<pycvc::app_stepper<cvc::mol::blur_stepper>>(std::move(app), m, p));
}
std::unique_ptr<cvc::result_job<cvc::mol::colored_density>>
_blur_with_colors_job(std::shared_ptr<cvc::app> app, const cvc::mol::molecule &m,
                      const cvc::mol::blur_params &p, const std::vector<int> &colors) {
  if (!app)
    throw std::invalid_argument("blur_with_colors_job: app is None");
  return cvc::make_result_job(std::make_unique<pycvc::app_stepper<pycvc::colored_blur_stepper>>(
      std::move(app), m, p, pycvc::rgb8s(colors)));
}
std::unique_ptr<cvc::result_job<cvc::volume>> _ses_job(std::shared_ptr<cvc::app> app,
                                                       const cvc::mol::molecule &m,
                                                       const cvc::mol::ses_params &p) {
  if (!app)
    throw std::invalid_argument("ses_job: app is None");
  return cvc::make_result_job(
      std::make_unique<pycvc::app_stepper<cvc::mol::ses_stepper>>(std::move(app), m, p));
}
// pycvc.surface_job(field): cvc::mol::surface as a resumable job (it holds the field's voxels).
std::unique_ptr<cvc::result_job<cvc::mol::molecular_surface>>
_surface_job(const cvc::volume &field, const cvc::mol::surface_params &p) {
  return cvc::mol::surface_job(field, p);
}
// pycvc.skin_points_job(m, mesh) and populate_skin_job(m): the skin points as resumable jobs (each
// copies the molecule, and the mesh's arrays are shared until written).
std::unique_ptr<cvc::result_job<cvc::mol::f2d_points>>
_skin_points_job(const cvc::mol::molecule &m, const cvc::geometry &surface,
                 const cvc::mol::skin_params &p) {
  return cvc::mol::skin_points_job(m, surface, p);
}
std::unique_ptr<cvc::result_job<cvc::mol::populated_skin>>
_populate_skin_job(const cvc::mol::molecule &m, const cvc::mol::populate_params &p) {
  return cvc::mol::populate_skin_job(m, p);
}
// pycvc.torsions_job(m): cvc::mol::torsions as a resumable job.
std::unique_ptr<cvc::result_job<std::vector<cvc::mol::residue_torsions>>>
torsions_job(const cvc::mol::molecule &m) {
  return cvc::mol::torsions_job(std::make_shared<const cvc::mol::molecule>(m));
}
// pycvc.group_tree_job(m): cvc::mol::build_group_tree as a resumable job.
std::unique_ptr<cvc::result_job<cvc::mol::group_tree>> group_tree_job(const cvc::mol::molecule &m) {
  return cvc::mol::group_tree_job(std::make_shared<const cvc::mol::molecule>(m));
}
%}
%pythoncode %{
def build_view_job(app, molecule, params=None, **keywords):
    """build_view as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    return _build_view_job(app, molecule, _params_from(molecule_view_params, params, keywords,
                                                       "build_view_job"))


def blur_job(app, molecule, params=None, **keywords):
    """blur as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    return _blur_job(app, molecule, _params_from(blur_params, params, keywords, "blur_job"))


def ses_job(app, molecule, params=None, **keywords):
    """ses as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    return _ses_job(app, molecule, _params_from(ses_params, params, keywords, "ses_job"))


def surface_job(field, params=None, **keywords):
    """surface as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    return _surface_job(field, _params_from(surface_params, params, keywords, "surface_job"))


def skin_points_job(molecule, surface, params=None, **keywords):
    """skin_points as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    return _skin_points_job(molecule, surface,
                            _params_from(skin_params, params, keywords, "skin_points_job"))


def populate_skin_job(molecule, params=None, **keywords):
    """populate_skin as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    return _populate_skin_job(molecule,
                              _params_from(populate_params, params, keywords,
                                           "populate_skin_job"))


def blur_with_colors_job(app, molecule, params=None, colors=None, **keywords):
    """blur_with_colors as a resumable job; its result() has density, red, green and blue."""
    return _blur_with_colors_job(app, molecule,
                                 _params_from(blur_params, params, keywords,
                                              "blur_with_colors_job"),
                                 _flat_colors(colors))
%}
// The SecondaryStructures job (cvc/geometry/secondary_structures.h; pycvc_secondary_structures.i
// wraps the result and its parameters): pycvc.find_secondary_structures_job(app, g, helix_count=10)
// or (app, g, pycvc.secondary_params(...)). The stepper holds the app beside it (app_stepper).
PYCVC_RESULT_JOB(result_job_secondary_structures, cvc::secondary_structures)
%exception _find_secondary_structures_job {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::secondary_structures>>
_find_secondary_structures_job(std::shared_ptr<cvc::app> app, const cvc::geometry &g,
                               const cvc::secondary_params &p) {
  if (!app)
    throw std::invalid_argument("find_secondary_structures_job: app is None");
  return cvc::make_result_job(
      std::make_unique<pycvc::app_stepper<cvc::secondary_stepper>>(std::move(app), g, p));
}
%}
%pythoncode %{
def find_secondary_structures_job(app, surface, params=None, **keywords):
    """find_secondary_structures as a resumable job: step(budget), progress(), phase(), cancel(),
    result()."""
    return _find_secondary_structures_job(app, surface,
                                          _params_from(secondary_params, params, keywords,
                                                       "find_secondary_structures_job"))
%}
// The level-set segmentation's job (cvc/volume/level_set.h; pycvc_level_set.i wraps the result and
// its parameters): pycvc.level_set_job(app, v, iterations=15).
PYCVC_RESULT_JOB(result_job_level_set_result, cvc::level_set_result)
%exception _level_set_job {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::level_set_result>>
_level_set_job(std::shared_ptr<cvc::app> app, const cvc::volume &v,
               const cvc::level_set_params &p) {
  if (!app)
    throw std::invalid_argument("level_set_job: app is None");
  return cvc::make_result_job(
      std::make_unique<pycvc::app_stepper<cvc::level_set_stepper>>(std::move(app), v, p));
}
%}
%pythoncode %{
def level_set_job(app, vol, params=None, **keywords):
    """level_set_segmentation as a resumable job: step(budget), progress(), phase(), cancel(),
    result()."""
    return _level_set_job(app, vol, _params_from(level_set_params, params, keywords,
                                                 "level_set_job"))
%}
// The HLS surface job (cvc/volume/hls_surface.h; pycvc_hls_surface.i wraps the result and its
// parameters): pycvc.hls_surface_job(app, g, edge_length=0.8) for a geometry's points or
// (app, m, dim=64) for a molecule's atoms. The stepper holds the app beside it (app_stepper).
PYCVC_RESULT_JOB(result_job_hls_surface_result, cvc::hls_surface_result)
%exception _hls_surface_points_job {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%exception _hls_surface_atoms_job {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%inline %{
std::unique_ptr<cvc::result_job<cvc::hls_surface_result>>
_hls_surface_points_job(std::shared_ptr<cvc::app> app, const cvc::geometry &g,
                        const cvc::hls_surface_params &p) {
  if (!app)
    throw std::invalid_argument("hls_surface_job: app is None");
  return cvc::make_result_job(
      std::make_unique<pycvc::app_stepper<cvc::hls_surface_stepper>>(std::move(app), g, p));
}
std::unique_ptr<cvc::result_job<cvc::hls_surface_result>>
_hls_surface_atoms_job(std::shared_ptr<cvc::app> app, const cvc::mol::molecule &m,
                       const cvc::hls_surface_params &p) {
  if (!app)
    throw std::invalid_argument("hls_surface_job: app is None");
  return cvc::make_result_job(
      std::make_unique<pycvc::app_stepper<cvc::hls_surface_stepper>>(std::move(app), m, p));
}
%}
%pythoncode %{
def hls_surface_job(app, data, params=None, **keywords):
    """hls_surface as a resumable job: step(budget), progress(), phase(), cancel(), result()."""
    p = _params_from(hls_surface_params, params, keywords, "hls_surface_job")
    if isinstance(data, molecule):
        return _hls_surface_atoms_job(app, data, p)
    return _hls_surface_points_job(app, data, p)
%}
