// pycvc_mol.i — molecules (inc/cvc/mol/): the TexMol ports' cvc::mol, read and written, viewed,
// grouped, measured and blurred, with their parameter tables so each takes keywords:
//
//   m = pycvc.read_molecule(app, "1grl.pdb")                # or .cif; hydrogens=False, model=0
//   len(m.atoms), m.atoms[0].name, m.structures[0].type, m.bounds()
//   pycvc.write_molecule(app, m, "1grl.xyzr")               # .pdb .ent .pdb1 .pqr .xyzr .pts
//   v = pycvc.build_view(app, m, style="cartoon")           # the meshes cvcGL's molecule node draws
//   pycvc.chain_ids(m); pycvc.build_view(app, m, hidden_chains=["AA"])  # chains by whole name
//   v.cartoon.num_triangles(), v.atoms_drawn, v.radii
//   t = pycvc.torsions(m)                                   # radians, NaN where undefined
//   g = pycvc.build_group_tree(m); pycvc.flatten_atoms(g)   # TexMol's PDBParser tree and walk
//   d = pycvc.blur(app, m, resolution=2.0, blobbiness=-0.5) # a volume
//   q = pycvc.blur(app, m, function="charge")               # or the hydrophobicities; box=[...]
//   d, r, g, b = pycvc.blur_with_colors(app, m, color_by="chain")  # or colors=[(r, g, b), ...]
//   f = pycvc.ses(app, m, probe_radius=1.4, dims=[96, 96, 96])     # the SES at f = probe_radius
//   s = pycvc.surface(f)                    # its surface: s.mesh, s.area (A^2), s.volume (A^3)
//   s = pycvc.surface(d, isovalue=1.0, mesh=False)        # a blur's, measured only
//   pts = pycvc.read_f2d_points(app, "r.xyz")                      # TexMol's points
//   f = pycvc.make_f2d(m, pts, role="ligand")       # F2Dock's input: f.atoms, f.kinds; or points
//   pycvc.write_f2d(app, f, "r.f2d"); pycvc.write_molecule(app, f.atoms, "r_f2d.pqr") # as a list
//   pts = pycvc.skin_points(m, s.mesh, clash_distance=1.1)   # SkinGenerator: atoms, then the skin
//   g = pycvc.populate_skin(m, dims=[64, 64, 64], seed=1)    # AtomPopulator: g.points, g.boundary
//
// A docking run (cvc/mol/dock.h, dock_io.h; the F2Dock service of arisrvx runs it from here):
//
//   p = pycvc.dock_preset("enzyme", solutions=5000)       # dock_params, the preset's weights
//   i = pycvc.make_dock_input(p, receptor_f2d="r.f2d", ligand_f2d="l.f2d", output="r_out.txt")
//   pycvc.write_dock_input(app, i, "job.inp")             # or pycvc.dock_input_text(i), the text
//   r = pycvc.read_dock_results(app, "r_out.txt")         # the poses the engine found, best first
//   r = pycvc.dock_results_from_text(open("r_out.txt").read())          # or from what you hold
//   len(r.poses), r.poses[0].score, r.poses[0].transform, r.statistics.best_rmsd
//   posed = pycvc.apply_pose(ligand, r.poses[0])          # the ligand under the pose
//   pycvc.pose_rmsd(posed, bound_ligand)                  # how far a redocking run's pose is
//
// An enum keyword takes its name as text (style="cartoon", color_by="chain", radii=
// "solvent_enlarged"), or the constant (pycvc.view_style_cartoon). The long ones (read and write,
// build_view, torsions, build_group_tree, blur) release the GIL; pycvc_jobs.i has them as resumable
// jobs. A file that can't be read or written raises IOError, parameters that aren't valid
// ValueError. The steppers and the stream readers are not wrapped: a file name, or a molecule
// built in Python, is how Python passes one.
%{
#include <cvc/mol/blur.h>
#include <cvc/mol/dock.h>
#include <cvc/mol/dock_io.h>
#include <cvc/mol/f2d.h>
#include <cvc/mol/f2d_io.h>
#include <cvc/mol/groups.h>
#include <sstream>
#include <cvc/mol/molecule.h>
#include <cvc/mol/pockets.h>
#include <cvc/mol/ses.h>
#include <cvc/mol/skin.h>
#include <cvc/mol/surface.h>
#include <cvc/mol/surface_function.h>
#include <cvc/mol/torsions.h>
#include <cvc/mol/view.h>

namespace pycvc {
// (r, g, b) triples, flattened, as cvc::mol::rgb8s; ValueError unless whole and in 0..255.
inline std::vector<cvc::mol::rgb8> rgb8s(const std::vector<int> &flat) {
  if (flat.size() % 3 != 0)
    throw std::invalid_argument("colors: (r, g, b) triples, not " + std::to_string(flat.size()) +
                                " values");
  std::vector<cvc::mol::rgb8> out(flat.size() / 3);
  for (std::size_t i = 0; i < flat.size(); ++i) {
    if (flat[i] < 0 || flat[i] > 255)
      throw std::invalid_argument("colors: " + std::to_string(flat[i]) + " is not in 0..255");
    out[i / 3][i % 3] = static_cast<std::uint8_t>(flat[i]);
  }
  return out;
}
// An F2D record's kind by name, and back (ValueError for another name).
inline std::string f2d_kind_name(cvc::mol::f2d_kind k) {
  return k == cvc::mol::f2d_kind::interior ? "interior"
         : k == cvc::mol::f2d_kind::skin   ? "skin"
                                           : "exterior";
}
inline cvc::mol::f2d_kind f2d_kind_of(const std::string &name) {
  if (name == "interior")
    return cvc::mol::f2d_kind::interior;
  if (name == "exterior")
    return cvc::mol::f2d_kind::exterior;
  if (name == "skin")
    return cvc::mol::f2d_kind::skin;
  throw std::invalid_argument("'" + name + "' is not interior, exterior or skin");
}
// A complex type by name (ValueError for another name), for dock_preset.
inline cvc::mol::complex_type complex_type_of(const std::string &name) {
  cvc::mol::complex_type c{};
  if (!cvc::param_detail::enum_from_name(std::string_view(name), c))
    throw std::invalid_argument("'" + name +
                                "' is not antibody, enzyme, generic or unknown");
  return c;
}
} // namespace pycvc
%}

namespace std {
  %template(MolAtomVector) vector<cvc::mol::atom>;
  %template(MolStructureVector) vector<cvc::mol::secondary_structure>;
  %template(MolBondVector) vector<cvc::mol::bond>;
  %template(MolTraceVector) vector<cvc::mol::trace_residue>;
  %template(MolTorsionsVector) vector<cvc::mol::residue_torsions>;
  %template(MolGroupVector) vector<cvc::mol::group>;
  %template(MolF2dPointVector) vector<cvc::mol::f2d_point>;
  %template(MolDockPoseVector) vector<cvc::mol::dock_pose>;
}

// What Python has no use for or can't hold: the table's rows (string_view), the handler registry,
// the stream readers and writers, the steppers and jobs, the functions taking an app & (given
// below with the app pycvc.make_app() makes), and the arrays (given as lists below).
%ignore cvc::mol::residue_atom_info;
%ignore cvc::mol::residue_atom_table;
%ignore cvc::mol::find_residue_atom;
%ignore cvc::mol::molecule_file_error;
%ignore cvc::mol::molecule_file_io;
%ignore cvc::mol::molecule_handlers;
%ignore cvc::mol::molecule_read_extensions;
%ignore cvc::mol::molecule_write_extensions;
%ignore cvc::mol::read_molecule;
%ignore cvc::mol::write_molecule;
%ignore cvc::mol::read_pdb;
%ignore cvc::mol::read_pqr;
%ignore cvc::mol::read_xyzr;
%ignore cvc::mol::read_pts;
%ignore cvc::mol::write_pdb;
%ignore cvc::mol::write_pqr;
%ignore cvc::mol::write_xyzr;
%ignore cvc::mol::write_pts;
%ignore cvc::mol::blur_stepper;
%ignore cvc::mol::blur;
%ignore cvc::mol::blur_job;
%ignore cvc::mol::blur_weight;
%ignore cvc::mol::blur_with_colors;
%ignore cvc::mol::blur_with_colors_job;
%ignore cvc::mol::make_f2d;
%ignore cvc::mol::f2d_molecule::atoms;
%ignore cvc::mol::f2d_molecule::kinds;
%ignore cvc::mol::f2d_molecule::count;
%ignore cvc::mol::ses_stepper;
%ignore cvc::mol::ses;
%ignore cvc::mol::ses_job;
%ignore cvc::mol::sphere_patch_distance;
%ignore cvc::mol::ses_region;
%ignore cvc::mol::pocket_stepper;
%ignore cvc::mol::pockets;
%ignore cvc::mol::pockets_job;
// Copies Python owns (the %extend below): a member's own getter points into the result, so
// pockets(...).mesh would outlive the result it came from. `box` is a copy through %naturalvar
// with the other vectors, further down.
%ignore cvc::mol::pocket_result::mesh;
%ignore cvc::mol::pocket_result::shell;
%ignore cvc::mol::pocket_result::field;
%nodefaultctor cvc::mol::pocket_result;
%feature("valuewrapper") cvc::mol::pocket_result;
%ignore cvc::mol::surface_function_stepper;
%ignore cvc::mol::surface_function;
%ignore cvc::mol::surface_function_job;
// A copy Python owns (the %extend below): the member's own getter points into the result, so
// surface_function(...).surface would outlive it. `values` is a copy through %naturalvar.
%ignore cvc::mol::surface_function_result::surface;
%nodefaultctor cvc::mol::surface_function_result;
%feature("valuewrapper") cvc::mol::surface_function_result;
%ignore cvc::mol::surface_stepper;
%ignore cvc::mol::surface;
%ignore cvc::mol::surface_job;
// A copy Python owns (the %extend below): the member's own getter points into its surface, so
// surface(f).mesh would outlive the surface it came from.
%ignore cvc::mol::molecular_surface::mesh;
%ignore cvc::mol::skin_stepper;
%ignore cvc::mol::populate_stepper;
%ignore cvc::mol::skin_points;
%ignore cvc::mol::skin_points_job;
%ignore cvc::mol::populate_skin;
%ignore cvc::mol::populate_skin_job;
// Its cells are size_t, which has no Python list here; the %extend below gives them as ints.
%ignore cvc::mol::populated_skin::dims;
%ignore cvc::mol::populated_skin::boundary;
%ignore cvc::mol::populated_skin::skin;
%ignore cvc::mol::blur_colors;
%ignore cvc::mol::colored_density::density;
%ignore cvc::mol::colored_density::colors;
%nodefaultctor cvc::mol::colored_density;
// It has no default constructor (a volume needs its app): SWIG holds results in a wrapper.
%feature("valuewrapper") cvc::mol::colored_density;
%ignore cvc::mol::build_view_stepper;
%ignore cvc::mol::build_view;
%ignore cvc::mol::build_view_job;
%ignore cvc::mol::group_tree_stepper;
%ignore cvc::mol::group_tree_job;
%ignore cvc::mol::torsion_stepper;
%ignore cvc::mol::torsions_job;
%ignore cvc::mol::rgb8;
%ignore cvc::mol::element_color;
%ignore cvc::mol::chain_color;
%ignore cvc::mol::residue_color;
%ignore cvc::mol::structure_color;
%ignore cvc::mol::b_factor_color;
%ignore cvc::mol::atom_colors;
%ignore cvc::mol::dihedral;
%ignore cvc::mol::pick_sphere;
%ignore cvc::mol::nearest_drawn_atom;
%ignore cvc::mol::flatten_atoms;
%rename(flatten_atoms) pycvc_flatten_atoms;
%rename(blur_weight) pycvc_blur_weight; // a global flatten_atoms would meet cvc::mol's by ADL
%ignore cvc::mol::molecule::bounds;
%ignore cvc::mol::group::children;
%ignore cvc::mol::group::atoms;
%ignore cvc::mol::residue_torsions::nu;
%ignore cvc::mol::molecule_view::centers;
%ignore cvc::mol::molecule_view::radii;
%ignore cvc::mol::molecule_view::colors;
%ignore cvc::mol::molecule_view::spheres;
%ignore cvc::mol::molecule_view::sticks;
%ignore cvc::mol::molecule_view::cartoon;
%ignore cvc::mol::molecule_view::bounds;
%ignore cvc::mol::molecule_view::warnings;
// Lists reach Python as tuples, copies (the members' own getters hand out views).
%naturalvar cvc::mol::molecule::atoms;
%naturalvar cvc::mol::molecule::structures;
%naturalvar cvc::mol::molecule_view::sphere_atoms;
%naturalvar cvc::mol::molecule_view::bonds;
%naturalvar cvc::mol::molecule_view::cartoon_atoms;
%naturalvar cvc::mol::group_tree::groups;
%naturalvar cvc::mol::blur_params::dims;
%naturalvar cvc::mol::blur_params::box;
%naturalvar cvc::mol::ses_params::dims;
%naturalvar cvc::mol::ses_params::box;
%naturalvar cvc::mol::view_params::b_range;
%naturalvar cvc::mol::view_params::hidden_chains;
%naturalvar cvc::mol::molecule_view::chains;
%naturalvar cvc::mol::f2d_points::points;
%naturalvar cvc::mol::populated_skin::points;
%naturalvar cvc::mol::populated_skin::box;
%naturalvar cvc::mol::populate_params::dims;
%naturalvar cvc::mol::pocket_params::dims;
%naturalvar cvc::mol::pocket_params::box;
%naturalvar cvc::mol::pocket_result::box;
%naturalvar cvc::mol::surface_function_params::range;
%naturalvar cvc::mol::surface_function_result::values;

// Docking: the handlers, the streams and the app's own readers (given below with an app), the
// fixed-size arrays and the key lists (given as lists and dicts by the %extend below).
%ignore cvc::mol::dock_results_file_io;
%ignore cvc::mol::dock_input_file_io;
%ignore cvc::mol::dock_results_handlers;
%ignore cvc::mol::dock_input_handlers;
%ignore cvc::mol::read_dock_results;
%ignore cvc::mol::write_dock_results;
%ignore cvc::mol::read_dock_input;
%ignore cvc::mol::write_dock_input;
%ignore cvc::mol::apply_pose_to_points;
%ignore cvc::mol::dock_pose::transform;
%ignore cvc::mol::dock_pose::translation;
%ignore cvc::mol::dock_statistics::centers;
%ignore cvc::mol::dock_statistics::hits_in_range;
%ignore cvc::mol::dock_statistics::parameters;
%ignore cvc::mol::dock_inputs::extra;
%naturalvar cvc::mol::dock_results::poses;

// pycvc.view_params is cvc::lod's.
%rename(molecule_view_params) cvc::mol::view_params;

// Files: IOError for one that can't be read or written, ValueError for parameters.
%define PYCVC_MOL_FILE(FN)
%exception FN {
  try {
    pycvc::gil_release pycvc_nogil;
    $action
  } catch (const cvc::mol::molecule_file_error &e) {
    SWIG_exception(SWIG_IOError, e.what());
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%enddef

// The long ones: the GIL released, bad parameters ValueError.
%define PYCVC_MOL_LONG(FN)
%exception FN {
  try {
    pycvc::gil_release pycvc_nogil;
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}
%enddef

// A header's own calls take their map here: SWIG applies only a map it already has in hand when it
// parses the declaration. The calls written further down this file take theirs there.
PYCVC_MOL_FILE(cvc::mol::apply_pose)
PYCVC_MOL_FILE(cvc::mol::pose_rmsd)
PYCVC_MOL_LONG(cvc::mol::find_bonds)
PYCVC_MOL_LONG(cvc::mol::build_group_tree)
PYCVC_MOL_LONG(cvc::mol::torsions)

%include "cvc/mol/molecule.h"
%include "cvc/mol/blur.h"
%include "cvc/mol/view.h"
%include "cvc/mol/ses.h"
%include "cvc/mol/surface.h"
%include "cvc/mol/pockets.h"
%include "cvc/mol/surface_function.h"
%include "cvc/mol/f2d.h"
%include "cvc/mol/dock.h"
%include "cvc/mol/skin.h"
%include "cvc/mol/groups.h"
%include "cvc/mol/torsions.h"
PYCVC_PARAM_TABLE(molecule_read_params, cvc::mol::molecule_read_params)
PYCVC_PARAM_TABLE(blur_params, cvc::mol::blur_params)
PYCVC_PARAM_TABLE(ses_params, cvc::mol::ses_params)
PYCVC_PARAM_TABLE(surface_params, cvc::mol::surface_params)
PYCVC_PARAM_TABLE(pocket_params, cvc::mol::pocket_params)
PYCVC_PARAM_TABLE(surface_function_params, cvc::mol::surface_function_params)
PYCVC_PARAM_TABLE(f2d_params, cvc::mol::f2d_params)
PYCVC_PARAM_TABLE(dock_params, cvc::mol::dock_params)
PYCVC_PARAM_TABLE(skin_params, cvc::mol::skin_params)
PYCVC_PARAM_TABLE(populate_params, cvc::mol::populate_params)
PYCVC_PARAM_TABLE(molecule_view_params, cvc::mol::view_params)

%extend cvc::mol::molecule {
  std::vector<double> bounds_list(bool with_radii = false) const {
    const std::array<double, 6> b = $self->bounds(with_radii);
    return std::vector<double>(b.begin(), b.end());
  }
  %pythoncode %{
    def bounds(self, with_radii=False):
        """The atoms' box, xmin ymin zmin xmax ymax zmax: of their centres, or with `with_radii`
        of their spheres. All zero for no atoms."""
        return self.bounds_list(with_radii)

    def __repr__(self):
        return "<molecule %s: %d atoms, %d structures>" % (self.id or "-", len(self.atoms),
                                                           len(self.structures))
  %}
}

%extend cvc::mol::group {
  std::vector<int> children_list() const {
    return std::vector<int>($self->children.begin(), $self->children.end());
  }
  std::vector<int> atoms_list() const {
    return std::vector<int>($self->atoms.begin(), $self->atoms.end());
  }
  %pythoncode %{
    children = property(children_list, doc="Indices into the tree's groups, in order.")
    atoms = property(atoms_list, doc="A residue's atoms: indices into the molecule's, in order.")
  %}
}

%extend cvc::mol::residue_torsions {
  std::vector<double> nu_list() const {
    return std::vector<double>($self->nu.begin(), $self->nu.end());
  }
  %pythoncode %{
    nu = property(nu_list, doc="A nucleotide's sugar ring torsions nu0 .. nu4 (radians).")
  %}
}

// A coloured density's volumes are copies Python owns (a reference into the result would dangle
// once the result goes).
%extend cvc::mol::colored_density {
  cvc::volume density_copy() const { return $self->density; }
  cvc::volume red_copy() const { return $self->colors.red; }
  cvc::volume green_copy() const { return $self->colors.green; }
  cvc::volume blue_copy() const { return $self->colors.blue; }
  %pythoncode %{
    density = property(density_copy, doc="The density (float).")
    red = property(red_copy, doc="Each point's red, 0-255 (UChar), of the atom giving it most.")
    green = property(green_copy, doc="Each point's green, 0-255 (UChar).")
    blue = property(blue_copy, doc="Each point's blue, 0-255 (UChar).")
  %}
}

// F2D records: the molecule a copy Python owns, the kinds by name.
%extend cvc::mol::f2d_molecule {
  cvc::mol::molecule atoms_copy() const { return $self->atoms; }
  std::vector<std::string> kinds_list() const {
    std::vector<std::string> out;
    out.reserve($self->kinds.size());
    for (cvc::mol::f2d_kind k : $self->kinds)
      out.push_back(pycvc::f2d_kind_name(k));
    return out;
  }
  int count_of(const std::string &kind) const {
    return static_cast<int>($self->count(pycvc::f2d_kind_of(kind)));
  }
  %pythoncode %{
    atoms = property(atoms_copy, doc="The records, a molecule (write_molecule writes it).")
    kinds = property(kinds_list, doc="Each record's kind: interior, exterior or skin.")

    def count(self, kind):
        """How many records are of kind interior, exterior or skin."""
        return self.count_of(kind)

    def __len__(self):
        return self.size()

    def __repr__(self):
        return "<f2d_molecule: %d records, %d interior, %d skin>" % (
            self.size(), self.count("interior"), self.count("skin"))
  %}
}

%extend cvc::mol::f2d_points {
  %pythoncode %{
    def __len__(self):
        return len(self.points)

    def __repr__(self):
        return "<f2d_points: %d points>" % len(self.points)
  %}
}

// A transform of the wrong length is a parameter mistake, so ValueError, as the file and the long
// calls give it; written out rather than PYCVC_MOL_LONG because a twelve-number setter has no
// reason to drop the GIL.
%exception cvc::mol::dock_pose::set_transform {
  try {
    $action
  } catch (const std::invalid_argument &e) {
    SWIG_exception(SWIG_ValueError, e.what());
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  }
}

// A pose: its transform a list of twelve (row by row), its translation a list of three.
%extend cvc::mol::dock_pose {
  std::vector<double> transform_list() const {
    return std::vector<double>($self->transform.begin(), $self->transform.end());
  }
  std::vector<double> translation_list() const {
    const std::array<double, 3> t = $self->translation();
    return std::vector<double>(t.begin(), t.end());
  }
  void set_transform(const std::vector<double> &m) {
    if (m.size() != 12)
      throw std::invalid_argument("transform: twelve numbers, row by row, not " +
                                  std::to_string(m.size()));
    std::copy(m.begin(), m.end(), $self->transform.begin());
  }
  %pythoncode %{
    transform = property(transform_list, set_transform,
                         doc="The pose's 3x4 transform, row by row: x' = M x + t.")
    translation = property(translation_list, doc="The transform's translation, [x, y, z].")

    def __repr__(self):
        return "<dock_pose: rank %d, score %.5f, rmsd %.2f>" % (
            self.rank, self.score, self.rmsd)
  %}
}

// A run's statistics: the centres and the hit counts as lists, the echoed parameters as a dict.
%extend cvc::mol::dock_statistics {
  std::vector<double> centers_list() const {
    std::vector<double> out;
    for (const std::array<double, 3> &c : $self->centers)
      out.insert(out.end(), c.begin(), c.end());
    return out;
  }
  std::vector<int> hits_list() const {
    return std::vector<int>($self->hits_in_range.begin(), $self->hits_in_range.end());
  }
  std::vector<std::string> parameter_keys() const {
    std::vector<std::string> out;
    for (const auto &kv : $self->parameters)
      out.push_back(kv.first);
    return out;
  }
  %pythoncode %{
    @property
    def centers(self):
        """The second molecule's centre a conformation, [x, y, z] each."""
        flat = list(self.centers_list())
        return [flat[i:i + 3] for i in range(0, len(flat), 3)]

    @property
    def hits_in_range(self):
        """The good peaks in the first 1, 10, 100, 1000, 10000 and 100000 (-1: not said)."""
        return [int(n) for n in self.hits_list()]

    @property
    def parameters(self):
        """The parameters the run's header echoed, by F2Dock's own key."""
        return {k: self.parameter(k) for k in self.parameter_keys()}

    def __repr__(self):
        return "<dock_statistics: %d peaks, %d columns>" % (self.peaks, self.columns)
  %}
}

%extend cvc::mol::dock_results {
  %pythoncode %{
    def __len__(self):
        return len(self.poses)

    def pose(self, rank):
        """The pose whose rank (F2Dock's, not GB-Rerank's new_rank) is that, or None."""
        for p in self.poses:
            if p.rank == rank:
                return p
        return None

    def __repr__(self):
        return "<dock_results: %d poses%s>" % (
            len(self.poses), ", reranked" if self.reranked else "")
  %}
}

// The files a run names: the engine keys dock_params does not model as a dict.
%extend cvc::mol::dock_inputs {
  std::vector<std::string> extra_keys() const {
    std::vector<std::string> out;
    for (const auto &kv : $self->extra)
      out.push_back(kv.first);
    return out;
  }
  std::string extra_value(const std::string &key) const {
    for (const auto &kv : $self->extra)
      if (kv.first == key)
        return kv.second;
    return std::string();
  }
  void set_extra(const std::string &key, const std::string &value) {
    for (auto &kv : $self->extra)
      if (kv.first == key) {
        kv.second = value;
        return;
      }
    $self->extra.emplace_back(key, value);
  }
  %pythoncode %{
    @property
    def extra(self):
        """Any other engine key the run names (numFreq, blobbiness, ...), by its own key."""
        return {k: self.extra_value(k) for k in self.extra_keys()}

    def __repr__(self):
        return "<dock_inputs: %s, %s>" % (self.receptor_f2d or "no receptor",
                                          self.ligand_f2d or "no ligand")
  %}
}

%extend cvc::mol::dock_input {
  %pythoncode %{
    def __repr__(self):
        return "<dock_input: %r, %r>" % (self.params, self.inputs)
  %}
}

%extend cvc::mol::molecular_surface {
  cvc::geometry mesh_copy() const { return $self->mesh; }
  %pythoncode %{
    mesh = property(mesh_copy, doc="Triangles and normals facing out (none with mesh=False).")
  %}
}

%extend cvc::mol::pocket_result {
  cvc::geometry mesh_copy() const { return $self->mesh; }
  cvc::geometry shell_copy() const { return $self->shell; }
  cvc::volume field_copy() const { return $self->field; }
  %pythoncode %{
    mesh = property(mesh_copy, doc="The pockets' surfaces, facing out (none with mesh=False).")
    shell = property(shell_copy, doc="The dilation's edge, the closing's middle step.")
    field = property(field_copy, doc="max(V2 + distance, -V1): at most 0 on the pockets.")
  %}
}

%extend cvc::mol::surface_function_result {
  cvc::geometry surface_copy() const { return $self->surface; }
  %pythoncode %{
    surface = property(surface_copy,
                       doc="The surface given, with the values on its scalar channel and any "
                           "colours, normals and curvatures.")
  %}
}

%extend cvc::mol::populated_skin {
  // which: 0 the grid's points along x, y, z; 1 the boundary cells; 2 the skin's cells.
  std::vector<double> _numbers(int which) const {
    std::vector<double> out;
    if (which == 0)
      out.assign($self->dims.begin(), $self->dims.end());
    else if (which == 1)
      out.assign($self->boundary.begin(), $self->boundary.end());
    else
      out.assign($self->skin.begin(), $self->skin.end());
    return out;
  }
  %pythoncode %{
    @property
    def dims(self):
        """The grid's points along x, y and z."""
        return [int(n) for n in self._numbers(0)]

    @property
    def boundary(self):
        """The boundary cells, ascending (cell x + y (nx-1) + z (nx-1)(ny-1))."""
        return [int(n) for n in self._numbers(1)]

    @property
    def skin(self):
        """The cells that got a skin point, in the order they got it."""
        return [int(n) for n in self._numbers(2)]

    def __repr__(self):
        return "<populated_skin: %d skin points from %d boundary cells>" % (
            len(self._numbers(2)), len(self._numbers(1)))
  %}
}

// The view's parts are copies Python owns.
%extend cvc::mol::molecule_view {
  cvc::geometry spheres_copy() const { return $self->spheres; }
  cvc::geometry sticks_copy() const { return $self->sticks; }
  cvc::geometry cartoon_copy() const { return $self->cartoon; }
  std::vector<double> centers_list() const {
    return std::vector<double>($self->centers.begin(), $self->centers.end());
  }
  std::vector<double> radii_list() const {
    return std::vector<double>($self->radii.begin(), $self->radii.end());
  }
  std::vector<int> colors_list() const {
    std::vector<int> out;
    out.reserve(3 * $self->colors.size());
    for (const cvc::mol::rgb8 &c : $self->colors)
      out.insert(out.end(), {int(c[0]), int(c[1]), int(c[2])});
    return out;
  }
  std::vector<double> bounds_list() const {
    return std::vector<double>($self->bounds.begin(), $self->bounds.end());
  }
  std::vector<std::string> warnings_list() const { return $self->warnings; }
  %pythoncode %{
    spheres = property(spheres_copy, doc="Triangles: the spheres tessellated (with sphere_mesh).")
    sticks = property(sticks_copy, doc="Triangles: the bonds' cylinders.")
    cartoon = property(cartoon_copy, doc="Triangles: the cartoon.")
    centers = property(centers_list, doc="The spheres' centres, a flat [x, y, z, ...] list.")
    radii = property(radii_list, doc="The spheres' radii.")
    colors = property(colors_list, doc="The spheres' colours, a flat [r, g, b, ...] list (0-255).")
    bounds = property(bounds_list, doc="The view's box, xmin ymin zmin xmax ymax zmax.")
    warnings = property(warnings_list)

    def __repr__(self):
        return "<molecule_view: %d atoms, %d bonds, %d residues>" % (
            self.atoms_drawn, len(self.bonds), self.residues)
  %}
}

// The maps (defined above the headers) over the calls written in this file.
PYCVC_MOL_FILE(_read_molecule)
PYCVC_MOL_FILE(write_molecule)
PYCVC_MOL_LONG(_build_view)
PYCVC_MOL_LONG(_blur)
PYCVC_MOL_LONG(_blur_with_colors)
PYCVC_MOL_LONG(_ses)
PYCVC_MOL_LONG(_surface)
PYCVC_MOL_LONG(_pockets)
PYCVC_MOL_LONG(_surface_function)
PYCVC_MOL_LONG(_skin_points)
PYCVC_MOL_LONG(_populate_skin)
PYCVC_MOL_FILE(_make_f2d)
PYCVC_MOL_FILE(_f2d_points)
PYCVC_MOL_FILE(read_f2d)
PYCVC_MOL_FILE(write_f2d)
PYCVC_MOL_FILE(read_f2d_points)
PYCVC_MOL_FILE(write_f2d_points)
PYCVC_MOL_FILE(read_dock_results)
PYCVC_MOL_FILE(write_dock_results)
PYCVC_MOL_FILE(read_dock_input)
PYCVC_MOL_FILE(write_dock_input)
PYCVC_MOL_FILE(dock_results_from_text)
PYCVC_MOL_FILE(dock_results_text)
PYCVC_MOL_FILE(dock_input_from_text)
PYCVC_MOL_FILE(dock_input_text)
PYCVC_MOL_FILE(_dock_preset)
PYCVC_MOL_FILE(_posed_points)
PYCVC_MOL_LONG(pycvc_blur_weight)
PYCVC_MOL_LONG(dihedral)

%inline %{
cvc::mol::molecule _read_molecule(std::shared_ptr<cvc::app> app, const std::string &path,
                                  const cvc::mol::molecule_read_params &p) {
  if (!app)
    throw std::invalid_argument("read_molecule: app is None");
  return cvc::mol::read_molecule(*app, path, p);
}
// pycvc.write_molecule(app, m, path): the format by the path's extension.
void write_molecule(std::shared_ptr<cvc::app> app, const cvc::mol::molecule &m,
                    const std::string &path) {
  if (!app)
    throw std::invalid_argument("write_molecule: app is None");
  cvc::mol::write_molecule(*app, m, path);
}
std::vector<std::string> molecule_read_extensions(std::shared_ptr<cvc::app> app) {
  return app ? cvc::mol::molecule_read_extensions(*app) : std::vector<std::string>();
}
std::vector<std::string> molecule_write_extensions(std::shared_ptr<cvc::app> app) {
  return app ? cvc::mol::molecule_write_extensions(*app) : std::vector<std::string>();
}
cvc::mol::molecule_view _build_view(std::shared_ptr<cvc::app> app, const cvc::mol::molecule &m,
                                    const cvc::mol::view_params &p) {
  if (!app)
    throw std::invalid_argument("build_view: app is None");
  return cvc::mol::build_view(*app, m, p);
}
cvc::volume _blur(std::shared_ptr<cvc::app> app, const cvc::mol::molecule &m,
                  const cvc::mol::blur_params &p) {
  if (!app)
    throw std::invalid_argument("blur: app is None");
  return cvc::mol::blur(*app, m, p);
}
cvc::mol::colored_density _blur_with_colors(std::shared_ptr<cvc::app> app,
                                            const cvc::mol::molecule &m,
                                            const cvc::mol::blur_params &p,
                                            const std::vector<int> &colors) {
  if (!app)
    throw std::invalid_argument("blur_with_colors: app is None");
  return cvc::mol::blur_with_colors(*app, m, p, pycvc::rgb8s(colors));
}
cvc::volume _ses(std::shared_ptr<cvc::app> app, const cvc::mol::molecule &m,
                 const cvc::mol::ses_params &p) {
  if (!app)
    throw std::invalid_argument("ses: app is None");
  return cvc::mol::ses(*app, m, p);
}
cvc::mol::molecular_surface _surface(const cvc::volume &field,
                                     const cvc::mol::surface_params &p) {
  return cvc::mol::surface(field, p);
}
cvc::mol::pocket_result _pockets(std::shared_ptr<cvc::app> app,
                                 const cvc::geometry &surface,
                                 const cvc::mol::pocket_params &p) {
  if (!app)
    throw std::invalid_argument("pockets: app is None");
  return cvc::mol::pockets(*app, surface, p);
}
cvc::mol::surface_function_result _surface_function(std::shared_ptr<cvc::app> app,
                                                    const cvc::mol::molecule &m,
                                                    const cvc::geometry &surface,
                                                    const cvc::mol::surface_function_params &p) {
  if (!app)
    throw std::invalid_argument("surface_function: app is None");
  return cvc::mol::surface_function(*app, m, std::make_shared<const cvc::geometry>(surface), p);
}
cvc::mol::f2d_points _skin_points(const cvc::mol::molecule &m, const cvc::geometry &surface,
                                  const cvc::mol::skin_params &p) {
  return cvc::mol::skin_points(m, surface, p);
}
cvc::mol::populated_skin _populate_skin(const cvc::mol::molecule &m,
                                        const cvc::mol::populate_params &p) {
  return cvc::mol::populate_skin(m, p);
}
cvc::mol::f2d_molecule _make_f2d(const cvc::mol::molecule &m, const cvc::mol::f2d_points &pts,
                                 const cvc::mol::f2d_params &p) {
  return cvc::mol::make_f2d(m, pts, p);
}
// Points from Python's rows: their kinds ("I" or "E") and their x y z, flattened.
cvc::mol::f2d_points _f2d_points(const std::vector<std::string> &kinds,
                                 const std::vector<double> &xyz) {
  if (xyz.size() != 3 * kinds.size())
    throw std::invalid_argument("make_f2d: each point is (\"I\" or \"E\", x, y, z)");
  cvc::mol::f2d_points out;
  for (std::size_t i = 0; i < kinds.size(); ++i) {
    if (kinds[i] != "I" && kinds[i] != "E")
      throw std::invalid_argument("make_f2d: point " + std::to_string(i + 1) + "'s kind is '" +
                                  kinds[i] + "', not I or E");
    out.points.push_back({kinds[i] == "I", xyz[3 * i], xyz[3 * i + 1], xyz[3 * i + 2]});
  }
  return out;
}
// pycvc.read_f2d(app, path) and the rest: the app's F2D handlers (.f2d; points .xyz).
cvc::mol::f2d_molecule read_f2d(std::shared_ptr<cvc::app> app, const std::string &path) {
  if (!app)
    throw std::invalid_argument("read_f2d: app is None");
  return cvc::mol::read_f2d(*app, path);
}
void write_f2d(std::shared_ptr<cvc::app> app, const cvc::mol::f2d_molecule &f,
               const std::string &path) {
  if (!app)
    throw std::invalid_argument("write_f2d: app is None");
  cvc::mol::write_f2d(*app, f, path);
}
cvc::mol::f2d_points read_f2d_points(std::shared_ptr<cvc::app> app, const std::string &path) {
  if (!app)
    throw std::invalid_argument("read_f2d_points: app is None");
  return cvc::mol::read_f2d_points(*app, path);
}
void write_f2d_points(std::shared_ptr<cvc::app> app, const cvc::mol::f2d_points &p,
                      const std::string &path) {
  if (!app)
    throw std::invalid_argument("write_f2d_points: app is None");
  cvc::mol::write_f2d_points(*app, p, path);
}
// A docking run's files, through the app's handlers (.out: the pose table; .inp: its parameters).
cvc::mol::dock_results read_dock_results(std::shared_ptr<cvc::app> app, const std::string &path) {
  if (!app)
    throw std::invalid_argument("read_dock_results: app is None");
  return cvc::mol::read_dock_results(*app, path);
}
void write_dock_results(std::shared_ptr<cvc::app> app, const cvc::mol::dock_results &r,
                        const std::string &path) {
  if (!app)
    throw std::invalid_argument("write_dock_results: app is None");
  cvc::mol::write_dock_results(*app, r, path);
}
cvc::mol::dock_input read_dock_input(std::shared_ptr<cvc::app> app, const std::string &path) {
  if (!app)
    throw std::invalid_argument("read_dock_input: app is None");
  return cvc::mol::read_dock_input(*app, path);
}
void write_dock_input(std::shared_ptr<cvc::app> app, const cvc::mol::dock_input &in,
                      const std::string &path) {
  if (!app)
    throw std::invalid_argument("write_dock_input: app is None");
  cvc::mol::write_dock_input(*app, in, path);
}
// The same on text, for a service that holds the bytes and writes no file.
cvc::mol::dock_results dock_results_from_text(const std::string &text) {
  std::istringstream in(text);
  return cvc::mol::read_dock_results(in, "<text>");
}
std::string dock_results_text(const cvc::mol::dock_results &r) {
  std::ostringstream out;
  cvc::mol::write_dock_results(out, r);
  return out.str();
}
cvc::mol::dock_input dock_input_from_text(const std::string &text) {
  std::istringstream in(text);
  return cvc::mol::read_dock_input(in, "<text>");
}
std::string dock_input_text(const cvc::mol::dock_input &in) {
  std::ostringstream out;
  cvc::mol::write_dock_input(out, in);
  return out.str();
}
// pycvc.dock_preset(kind): `base` with that complex type's preset weights and peak count.
cvc::mol::dock_params _dock_preset(const cvc::mol::dock_params &base, const std::string &kind) {
  cvc::mol::dock_params p = base;
  p.complex = pycvc::complex_type_of(kind);
  cvc::mol::apply_complex_preset(p, p.complex);
  return p;
}
// pycvc.posed_points(xyz, pose): the points (x, y, z, x, y, z, ...) under the pose.
std::vector<double> _posed_points(const std::vector<double> &xyz,
                                  const cvc::mol::dock_pose &pose) {
  std::vector<double> out = xyz;
  cvc::mol::apply_pose_to_points(out, pose);
  return out;
}
// pycvc.blur_weight(atom, "charge"): the weight the atom's blob carries under that function.
double pycvc_blur_weight(const cvc::mol::atom &a, const std::string &function) {
  cvc::mol::blur_function f{};
  if (!cvc::param_detail::enum_from_name(std::string_view(function), f))
    throw std::invalid_argument("blur_weight: '" + function +
                                "' is not electron_density, atom_hydrophobicity, "
                                "residue_hydrophobicity or charge");
  return cvc::mol::blur_weight(a, f);
}
// pycvc.flatten_atoms(tree): the atoms in TexMol's walk order (indices into the molecule's).
std::vector<int> pycvc_flatten_atoms(const cvc::mol::group_tree &t) {
  const std::vector<std::size_t> order = cvc::mol::flatten_atoms(t);
  return std::vector<int>(order.begin(), order.end());
}
// pycvc.dihedral(a, b, c, d): the torsion of four points, each [x, y, z] (radians, IUPAC's sign).
double dihedral(const std::vector<double> &a, const std::vector<double> &b,
                const std::vector<double> &c, const std::vector<double> &d) {
  if (a.size() != 3 || b.size() != 3 || c.size() != 3 || d.size() != 3)
    throw std::invalid_argument("dihedral: each point is [x, y, z]");
  return cvc::mol::dihedral({a[0], a[1], a[2]}, {b[0], b[1], b[2]}, {c[0], c[1], c[2]},
                            {d[0], d[1], d[2]});
}
%}

%pythoncode %{
def read_molecule(app, path, params=None, **keywords):
    """The molecule in a file (.pdb .ent .pdb1 .cif .mmcif .pqr .xyzr .pts): read_molecule(app,
    path, model=0, hydrogens=False, radii="solvent_enlarged", ...) or a molecule_read_params."""
    return _read_molecule(app, path, _params_from(molecule_read_params, params, keywords,
                                                  "read_molecule"))


def build_view(app, molecule, params=None, hidden_chains=None, **keywords):
    """What cvcGL's molecule node draws (cvc::mol::build_view): build_view(app, m,
    style="cartoon", color_by="structure", sphere_mesh=True, ...) or with a molecule_view_params.
    hidden_chains leaves chains out, by their whole names as chain_ids gives them (["A", "AA"])."""
    p = _params_from(molecule_view_params, params, keywords, "build_view")
    if hidden_chains is not None:
        if isinstance(hidden_chains, str):
            raise TypeError("build_view: hidden_chains is a list of chain names, not a string")
        if params is not None:
            p = molecule_view_params.from_dict(params.to_dict())  # the caller's stays as it was
        p.hidden_chains = list(hidden_chains)
    return _build_view(app, molecule, p)


def blur(app, molecule, params=None, **keywords):
    """A molecule's density as a volume (cvc::mol::blur, TexMol's GOABlur): blur(app, m,
    resolution=2.0, blobbiness=-0.5) or with a blur_params."""
    return _blur(app, molecule, _params_from(blur_params, params, keywords, "blur"))


def ses(app, molecule, params=None, **keywords):
    """A molecule's solvent-excluded surface as a distance field (cvc::mol::ses, TexMol's
    SkinRegion2): its isosurface at probe_radius is the SES. ses(app, m, probe_radius=1.4,
    dims=[96, 96, 96]) or with a ses_params."""
    return _ses(app, molecule, _params_from(ses_params, params, keywords, "ses"))


def surface(field, params=None, **keywords):
    """A field's surface (cvc::mol::surface): a molecular_surface, its mesh (a geometry, its
    triangles facing out; empty with mesh=False), isovalue, area (A^2) and volume (A^3, where the
    field is at least the isovalue). surface(ses(app, m)) is TexMol's molecular surface, at the
    default isovalue 1.4 (the probe's); a blur's is at isovalue=1.0. mesh=True needs a build with
    isosurfacing (surface_meshing_available())."""
    return _surface(field, _params_from(surface_params, params, keywords, "surface"))


def pockets(app, surface, params=None, **keywords):
    """A molecule's pockets, by morphological closing of its surface (cvc::mol::pockets, TexMol's
    Pocket): a pocket_result, its mesh (their surfaces, facing out; empty with mesh=False), field,
    shell, area (A^2), volume (A^3, what the pockets hold), isovalue, box and clipped. The surface
    is grown by distance and shrunk back by it, so every cleft too narrow for a ball of that radius
    to back out of is bridged, and what the closing adds to the molecule is a pocket: a ball has
    none. pockets(app, surface(ses(app, m)).mesh, distance=4.0) or with a pocket_params. Needs a
    build with the distance fields and the isosurfacer (pockets_available()). texmol_quirks=True
    is TexMol's own chain, which is not this closing: it asks for clearance from the molecule and
    distance + 1.5 A of depth inside the dilation's edge, over a field of whole Angstroms (its
    minimum took ints), which makes the clearance 2 A (see cvc/mol/pockets.h)."""
    return _pockets(app, surface, _params_from(pocket_params, params, keywords, "pockets"))


def surface_function(app, m, surface, params=None, **keywords):
    """A number at every point of a molecular surface, and the colours for it
    (cvc::mol::surface_function, TexMol's Curvatures and ColorSurfaceByFunction). Gives a
    surface_function_result: surface (the one given, with the values on its scalar channel and any
    colours, normals and curvatures), values, min, max, low, high and flat. value= picks the number:
    "charge_density" (the default), "charge_average", "mean_curvature", "gaussian_curvature", "k1"
    or "k2". colormap= also colours the vertices. This is the molecule's curvature, not the mesh's
    (cvc::mesh_ops::compute_curvature fits a quadric to the triangles), signed as TexMol signed it:
    the normal is grad phi, which points into the molecule, so a ball of radius R has a mean
    curvature of -1/R. A PDB file's charges come
    from the residue-atom table, a PQR file's from the file. surface_function(app, m,
    surface(ses(app, m)).mesh, value="mean_curvature", colormap="turbo") or with a
    surface_function_params."""
    return _surface_function(app, m, surface,
                             _params_from(surface_function_params, params, keywords,
                                          "surface_function"))


def skin_points(molecule, surface, params=None, **keywords):
    """A receptor's skin points from its surface (cvc::mol::skin_points, TexMol's SkinGenerator):
    an f2d_points, the atoms' centres (I) then each vertex moved out along its normal (E) unless
    one taken lies within clash_distance. surface is a geometry with normals (surface(...).mesh)
    or faces to make them from. skin_points(m, mesh, probe_radius=1.1, band_width=0.6,
    clash_distance=1.1) or with a skin_params. make_f2d takes the points."""
    return _skin_points(molecule, surface,
                        _params_from(skin_params, params, keywords, "skin_points"))


def populate_skin(molecule, params=None, **keywords):
    """A receptor's skin points on a grid (cvc::mol::populate_skin, TexMol's AtomPopulator): a
    populated_skin, its points (the atoms, then a skin point at each boundary cell the shuffle
    kept), dims, box, boundary and skin (cells). populate_skin(m, probe_radius=1.4,
    dims=[64, 64, 64], seed=1) or with a populate_params; a seed gives the same points."""
    return _populate_skin(molecule,
                          _params_from(populate_params, params, keywords, "populate_skin"))


def make_f2d(molecule, points, params=None, **keywords):
    """F2Dock's input for a molecule and its points (cvc::mol::make_f2d, TexMol's
    F2DGenerator): an f2d_molecule, its records (atoms, a molecule) and their kinds (interior,
    exterior or skin). points is an f2d_points (read_f2d_points) or a list of ("I" or "E", x, y,
    z); role="receptor" or "ligand", skin_radius=1.1. write_f2d writes it as F2Dock's .f2d,
    write_molecule its atoms as a PQR."""
    if not isinstance(points, f2d_points):
        rows = [tuple(r) for r in points]
        if any(len(r) != 4 for r in rows):
            raise ValueError('make_f2d: each point is ("I" or "E", x, y, z)')
        points = _f2d_points([str(r[0]) for r in rows], [float(v) for r in rows for v in r[1:]])
    return _make_f2d(molecule, points, _params_from(f2d_params, params, keywords, "make_f2d"))


def dock_preset(kind="unknown", params=None, **keywords):
    """A docking run's parameters with a complex type's preset weights and peak count
    (cvc::mol::apply_complex_preset, F2DockClient's setDefaultsBasedOnComplexType): kind is
    "antibody", "enzyme", "generic" or "unknown". The keywords, or a dock_params, come over the
    preset: dock_preset("enzyme", solutions=5000, threads=8). dock_params() alone is F2Dock's
    own defaults."""
    p = _dock_preset(params if params is not None else dock_params(), kind)
    valid = dock_params.fields()
    for k, v in keywords.items():
        if k not in valid:
            raise TypeError("dock_preset: unknown keyword '%s'; valid: %s"
                            % (k, ", ".join(valid)))
        if isinstance(v, str):
            p.set_text(k, v)
        else:
            setattr(p, k, v)
    return p


def make_dock_input(params=None, files=None, **keywords):
    """A whole F2Dock run: a dock_input, its params (a dock_params) and inputs (the files it
    names). The keywords are the file names: receptor_f2d, ligand_f2d, receptor_pqr, ligand_pqr,
    receptor_quad, ligand_quad, rmsd_atoms, rotations_file, grid_file and output (the engine's
    outFile), or extra={"numFreq": "64"} for any other engine key. write_dock_input writes it as
    F2Dock's .inp, dock_input_text gives that text."""
    i = dock_input()
    if params is not None:
        i.params = params
    inputs = files if files is not None else dock_inputs()
    names = ("receptor_f2d", "ligand_f2d", "receptor_pqr", "ligand_pqr", "receptor_quad",
             "ligand_quad", "rmsd_atoms", "rotations_file", "grid_file", "output")
    for k, v in keywords.items():
        if k == "extra":
            for key, value in dict(v).items():
                inputs.set_extra(str(key), str(value))
            continue
        if k not in names:
            raise TypeError("make_dock_input: unknown file '%s'; valid: %s, extra"
                            % (k, ", ".join(names)))
        setattr(inputs, k, str(v))
    i.inputs = inputs
    return i


def posed_points(xyz, pose):
    """The points (x, y, z, x, y, z, ...) under a pose: x' = M x + t. A list a third as long
    raises ValueError."""
    return list(_posed_points([float(v) for v in xyz], pose))


def _flat_colors(colors):
    return [int(c) for rgb in (colors or []) for c in rgb]


def blur_with_colors(app, molecule, params=None, colors=None, **keywords):
    """The density and its colours: (density, red, green, blue), each point the colour of the atom
    giving it the most. blur_with_colors(app, m, color_by="chain"), or colors=[(r, g, b), ...] one
    per atom; the rest as blur's."""
    d = _blur_with_colors(app, molecule,
                          _params_from(blur_params, params, keywords, "blur_with_colors"),
                          _flat_colors(colors))
    return d.density, d.red, d.green, d.blue
%}
