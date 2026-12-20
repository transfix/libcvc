// pycvc_world.i — SWIG surface for the world's one representation (G4b of
// docs/roadmap/WORLD-GEOMETRY-ROADMAP.md). Python reads the same terrain, buildings
// and surfaces as the renderer, the physics world and the navigator do in C++:
//
//   city = pycvc.load_city_bundle(app, dir, land_cover=True)
//   field = city.terrain()              # a pycvc.height_field (a pycvc.geometry)
//   field.height(x, y)                  # the mesh's height: the triangle under (x, y)
//   field.heights()                     # numpy (rows, cols) float32, row 0 at min y
//   world = city.world()                # a pycvc.world_geometry
//   world.names(), world.item_geometry("buildings"), world.bounds()
//
// NOT a standalone module: %include'd by pycvc.i after cvc::geometry (height_field
// derives from it) and after pycvc_nav.i (land cover is cvc::nav's provider).
//
// SWIG APPROACH:
//  * The classes are DECLARED here by hand, as the subset Python gets, and every
//    call goes to the real libcvc headers (#included below). height_field.h has
//    vector-valued constructors, deleted operators and a protected write guard;
//    world_geometry and city_bundle hold shared_ptr<const geometry> and
//    std::function members. None of those marshal, and %ignore-ing them member by
//    member is brittle (an %ignore also swallows an %extend of the same name).
//  * height_field derives from geometry here as in C++, so a height field is a
//    pycvc.geometry: num_vertices(), num_triangles() and extents() work. Its mesh
//    follows the grid: vertices() is a read-only view, clear() clears both,
//    load() is refused, and the mesh editors (add_*, merge, ...) raise through the
//    C++ write guard. mesh() returns a plain pycvc.geometry COPY, for drawing or
//    editing.
//  * Arrays go in as any sequence or numpy array, and come back as numpy COPIES
//    (read-only; set_heights / set_height change the field).
//  * The world's items come back as copy-on-write copies (item_geometry, terrain):
//    the same arrays as the C++ objects, never a re-read file.

%{
#include <boost/any.hpp>
#include <cvc/ariadne/data.h>
#include <cvc/core/app.h>
#include <cvc/geometry/height_field.h>
#include <cvc/nav/land_cover.h>
#include <cvc/nav/world_planes.h> // nav_world_rasterize
#include <cvc/net/net_policy.h>
#include <cvc/state/state.h>
#include <cvc/world/city_bundle.h>
#include <cvc/world/world_geometry.h>
#include <cmath>
#include <limits>
#include <memory>
#include <string>

namespace pycvc_world {

// The object a dataset's output node holds (cvc/ariadne/data.h): `path` is the dataset (a store node
// or a document's link to one), `item` the output. Raises when it holds none of type T.
template <class T>
std::shared_ptr<const T> data_object(cvc::app &app, const std::string &path, const std::string &item,
                                     const char *what) {
  const std::string at = path + cvc::state::SEPARATOR + item;
  cvc::state *n = cvc::state::instance(app).findThroughLinks(at);
  if (n) {
    try {
      if (auto p = boost::any_cast<std::shared_ptr<const T>>(n->data()))
        return p;
    } catch (const boost::bad_any_cast &) {
    }
  }
  throw std::runtime_error(at + " holds no " + what + " (status: " +
                           cvc::ariadne::data_status(app, path) + ")");
}

// Any sequence or array of numbers as floats (float64 input is narrowed).
// None or null: empty.
std::vector<float> floats(PyObject *o, const char *what) {
  if (!o || o == Py_None)
    return {};
  PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
      PyArray_FROMANY(o, NPY_FLOAT, 0, 2, NPY_ARRAY_C_CONTIGUOUS | NPY_ARRAY_FORCECAST));
  if (!a) {
    PyErr_Clear();
    throw std::invalid_argument(std::string(what) + ": expected numbers (a sequence or array)");
  }
  const float *p = static_cast<const float *>(PyArray_DATA(a));
  std::vector<float> out(p, p + PyArray_SIZE(a));
  Py_DECREF(a);
  return out;
}

// Any sequence or array of numbers as doubles, with the array's shape.
std::vector<double> doubles(PyObject *o, const char *what, std::vector<long> &shape) {
  PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
      PyArray_FROMANY(o, NPY_DOUBLE, 0, 0, NPY_ARRAY_C_CONTIGUOUS | NPY_ARRAY_FORCECAST));
  if (!a) {
    PyErr_Clear();
    throw std::invalid_argument(std::string(what) + ": expected numbers (a sequence or array)");
  }
  shape.assign(PyArray_DIMS(a), PyArray_DIMS(a) + PyArray_NDIM(a));
  const double *p = static_cast<const double *>(PyArray_DATA(a));
  std::vector<double> out(p, p + PyArray_SIZE(a));
  Py_DECREF(a);
  return out;
}

// Surface ids (0..65535) from any sequence or array of integers. None: empty.
std::vector<cvc::face_material_t> ids(PyObject *o, const char *what) {
  if (!o || o == Py_None)
    return {};
  PyArrayObject *a = reinterpret_cast<PyArrayObject *>(
      PyArray_FROMANY(o, NPY_INT64, 0, 2, NPY_ARRAY_C_CONTIGUOUS));
  if (!a) {
    PyErr_Clear();
    throw std::invalid_argument(std::string(what) + ": expected integers (a sequence or array)");
  }
  const std::int64_t *p = static_cast<const std::int64_t *>(PyArray_DATA(a));
  const npy_intp n = PyArray_SIZE(a);
  std::vector<cvc::face_material_t> out;
  out.reserve(static_cast<size_t>(n));
  for (npy_intp i = 0; i < n; ++i) {
    if (p[i] < 0 || p[i] > 65535) {
      Py_DECREF(a);
      throw std::invalid_argument(std::string(what) + ": a surface id is outside 0..65535");
    }
    out.push_back(static_cast<cvc::face_material_t>(p[i]));
  }
  Py_DECREF(a);
  return out;
}

// A numpy copy of `values` with `shape`.
template <class T> pycvc::ArrayView copy_of(std::vector<T> values, std::vector<long> shape,
                                             pycvc::DType dtype) {
  auto owned = std::make_shared<std::vector<T>>(std::move(values));
  pycvc::ArrayView v;
  v.dtype = dtype;
  v.writable = false;
  v.shape = std::move(shape);
  v.data = owned->empty() ? nullptr : owned->data();
  v.owner = owned;
  return v;
}

const cvc::world::geometry_item &item(const cvc::world::world_geometry &w,
                                      const std::string &name) {
  const cvc::world::geometry_item *i = w.find(name);
  if (!i)
    throw std::invalid_argument("world_geometry: no item called '" + name + "'");
  return *i;
}

cvc::world::geometry_item placed(const std::string &name,
                                 std::shared_ptr<const cvc::geometry> geometry, int surface,
                                 const std::vector<double> &position,
                                 const std::vector<double> &rotation, int roles) {
  if (surface < 0 || surface > 65535)
    throw std::invalid_argument("world_geometry: surface id outside 0..65535");
  if (roles < 0 || roles > cvc::world::role_all)
    throw std::invalid_argument("world_geometry: roles must be a combination of 1, 2 and 4");
  if (!position.empty() && position.size() != 3)
    throw std::invalid_argument("world_geometry: position is (x, y, z)");
  if (!rotation.empty() && rotation.size() != 4)
    throw std::invalid_argument("world_geometry: rotation is a quaternion (w, x, y, z)");
  cvc::world::geometry_item i{name, std::move(geometry),
                              static_cast<std::uint16_t>(surface)};
  if (!position.empty())
    i.position = {{position[0], position[1], position[2]}};
  if (!rotation.empty())
    i.rotation = {{rotation[0], rotation[1], rotation[2], rotation[3]}};
  i.roles = static_cast<std::uint8_t>(roles);
  return i;
}

PyObject *surface_dict(const cvc::world::surface_class &c) {
  return Py_BuildValue(
      "{s:i,s:s,s:f,s:O,s:(fff),s:s,s:f,s:f,s:f,s:f}", "id", static_cast<int>(c.id), "name",
      c.name, "rho", static_cast<double>(c.rho), "hard", c.hard ? Py_True : Py_False, "albedo",
      static_cast<double>(c.albedo[0]), static_cast<double>(c.albedo[1]),
      static_cast<double>(c.albedo[2]), "rf_material", c.rf_material, "veg_density",
      static_cast<double>(c.veg_density), "mu", static_cast<double>(c.mu), "restitution",
      static_cast<double>(c.restitution), "rolling_resistance",
      static_cast<double>(c.rolling_resistance));
}

} // namespace pycvc_world
%}

// ── cvc::height_field ───────────────────────────────────────────────────────

namespace cvc {
class height_field : public geometry {
public:
  height_field();
  height_field(const height_field &other);
  int rows() const;
  int cols() const;
  int cell_rows() const;
  int cell_cols() const;
  double x0() const;
  double y0() const;
  double dx() const;
  double dy() const;
  double max_x() const;
  double max_y() const;
  // Sample (r, c)'s height; NaN for a hole.
  float height_at(int r, int c) const;
  unsigned short cell_material(int r, int c) const;
  void set_height(int r, int c, float h);
  void set_cell_material(int r, int c, unsigned short id);
  // The mesh's height at (x, y): the plane of the triangle under the point (each
  // cell split south-west to north-east, as the physics engine splits it). NaN
  // outside the grid or over a hole.
  double height(double x, double y) const;
  // The surface id of the cell under (x, y); 0 outside the grid.
  unsigned short material(double x, double y) const;
  // The mesh vertex of sample (r, c), or -1 for a hole.
  std::int64_t vertex_of(int r, int c) const;
  std::int64_t first_face_of(int r, int c) const;
};
} // namespace cvc

%extend cvc::height_field {
  // rows x cols samples (each at least 2), sample (r, c) at (x0 + c*dx, y0 + r*dy).
  // `heights`: rows*cols numbers, row 0 (min y) first, or a (rows, cols) array; None
  // for all zero. `cell_materials`: (rows-1)*(cols-1) surface ids, or None.
  height_field(int rows, int cols, double x0, double y0, double dx, double dy,
               PyObject *heights = nullptr, PyObject *cell_materials = nullptr) {
    return new cvc::height_field(rows, cols, x0, y0, dx, dy,
                                 pycvc_world::floats(heights, "height_field: heights"),
                                 pycvc_world::ids(cell_materials, "height_field: cell_materials"));
  }

  // The heights as a read-only numpy (rows, cols) float32 copy, row 0 at min y.
  pycvc::ArrayView heights() const {
    return pycvc_world::copy_of($self->heights(), {(long)$self->rows(), (long)$self->cols()},
                                pycvc::DType::Float32);
  }
  // The cell surface ids as a read-only numpy (rows-1, cols-1) uint16 copy (empty
  // when every cell is surface 0).
  pycvc::ArrayView cell_materials() const {
    const auto &m = $self->cell_materials();
    std::vector<long> shape{0};
    if (!m.empty())
      shape = {(long)$self->cell_rows(), (long)$self->cell_cols()};
    return pycvc_world::copy_of(std::vector<cvc::face_material_t>(m.begin(), m.end()), shape,
                                pycvc::DType::UInt16);
  }
  void set_heights(PyObject *heights) {
    $self->set_heights(pycvc_world::floats(heights, "height_field.set_heights"));
  }
  void set_cell_materials(PyObject *ids) {
    $self->set_cell_materials(pycvc_world::ids(ids, "height_field.set_cell_materials"));
  }

  // height(x, y) at many points in one call: xs and ys of one shape in, a float64
  // array of that shape out.
  pycvc::ArrayView heights_at(PyObject *xs, PyObject *ys) const {
    std::vector<long> sx, sy;
    const std::vector<double> x = pycvc_world::doubles(xs, "height_field.heights_at: xs", sx);
    const std::vector<double> y = pycvc_world::doubles(ys, "height_field.heights_at: ys", sy);
    if (x.size() != y.size())
      throw std::invalid_argument("height_field.heights_at: xs and ys differ in size");
    std::vector<double> h(x.size());
    for (size_t i = 0; i < x.size(); ++i)
      h[i] = $self->height(x[i], y[i]);
    return pycvc_world::copy_of(std::move(h), sx, pycvc::DType::Float64);
  }
  // The upward unit normal of the triangle under (x, y), as a tuple; NaNs where
  // height is NaN.
  PyObject *normal(double x, double y) const {
    const auto n = $self->normal(x, y);
    return Py_BuildValue("(ddd)", (double)n[0], (double)n[1], (double)n[2]);
  }
  // The cell (r, c) under (x, y), or None outside the grid.
  PyObject *cell_of(double x, double y) const {
    int r = 0, c = 0;
    if (!$self->cell_of(x, y, r, c))
      Py_RETURN_NONE;
    return Py_BuildValue("(ii)", r, c);
  }
  // (min_x, min_y, max_x, max_y): the grid's extent.
  PyObject *bounds2d() const {
    return Py_BuildValue("(dddd)", $self->x0(), $self->y0(), $self->max_x(), $self->max_y());
  }
  // The mesh as a plain, editable pycvc.geometry: the field's own triangles. What a
  // renderer draws. Its vertices are its own (pycvc.geometry.vertices() writes in
  // place), the other arrays are shared until written.
  cvc::geometry mesh() const {
    cvc::geometry g(*$self);
    g.points(); // detach the vertices: writes through g's view never reach the field
    return g;
  }

  // pycvc.geometry's in-place edits, made safe for a mesh that follows its grid:
  // vertices() is READ-ONLY (edit the heights, or a mesh() copy); clear() empties
  // the grid and the mesh together; load() is refused (read into a plain
  // pycvc.geometry). The mesh's other editors raise through the write guard.
  pycvc::ArrayView vertices() {
    cvc::geometry::points_ptr_t container = $self->points_ptr();
    pycvc::ArrayView v;
    v.dtype = pycvc::DType::Float64;
    v.writable = false;
    v.shape = {static_cast<long>(container->size()), 3};
    v.data = container->empty() ? nullptr : &(*container)[0][0];
    v.owner = std::shared_ptr<void>(container.get(), [container](void *) {});
    return v;
  }
  void clear() { $self->clear(); }
  void load(const std::string &path) {
    throw std::logic_error("height_field.load('" + path +
                           "'): the mesh follows the grid; read the file into a plain "
                           "pycvc.geometry, or build the grid with a loader");
  }
}

// ── cvc::world::world_geometry ──────────────────────────────────────────────

namespace cvc {
namespace world {
class world_geometry {
public:
  world_geometry();
};
} // namespace world
} // namespace cvc

%feature("kwargs") cvc::world::world_geometry::add_terrain;
%feature("kwargs") cvc::world::world_geometry::add_mesh;

%extend cvc::world::world_geometry {
  // Add a height field (a copy sharing its arrays). `surface` covers the cells with
  // no cell material; `roles` is render 1 | collide 2 | navigate 4.
  void add_terrain(const std::string &name, const cvc::height_field &field, int surface = 0,
                   int roles = 7) {
    $self->add(pycvc_world::placed(name, std::make_shared<cvc::height_field>(field), surface, {},
                                   {}, roles));
  }
  // Add a mesh (a copy sharing its arrays) at position (x, y, z) and rotation
  // (w, x, y, z).
  void add_mesh(const std::string &name, const cvc::geometry &mesh, int surface = 0,
                const std::vector<double> &position = std::vector<double>(),
                const std::vector<double> &rotation = std::vector<double>(), int roles = 7) {
    $self->add(pycvc_world::placed(name, std::make_shared<cvc::geometry>(mesh), surface, position,
                                   rotation, roles));
  }

  // The items' names, in order.
  std::vector<std::string> names() const {
    std::vector<std::string> out;
    for (const auto &i : $self->items())
      out.push_back(i.name);
    return out;
  }
  bool contains(const std::string &name) const { return $self->find(name) != nullptr; }
  // "height_field" or "mesh".
  std::string kind(const std::string &name) const {
    return pycvc_world::item(*$self, name).height_field() ? "height_field" : "mesh";
  }
  // The item's geometry: for a height field, its mesh. A copy sharing the arrays.
  cvc::geometry item_geometry(const std::string &name) const {
    return *pycvc_world::item(*$self, name).geometry;
  }
  // The item `name` as a height field, or the first height field when `name` is
  // empty. Raises when there is none.
  cvc::height_field terrain(const std::string &name = std::string()) const {
    std::shared_ptr<const cvc::height_field> f =
        name.empty() ? $self->terrain() : pycvc_world::item(*$self, name).height_field();
    if (!f)
      throw std::invalid_argument(name.empty() ? "world_geometry: no height field"
                                               : "world_geometry: '" + name +
                                                     "' is not a height field");
    return *f;
  }
  bool has_terrain() const { return $self->terrain() != nullptr; }
  int surface_of(const std::string &name) const { return pycvc_world::item(*$self, name).surface; }
  int roles_of(const std::string &name) const { return pycvc_world::item(*$self, name).roles; }
  PyObject *position_of(const std::string &name) const {
    const auto &p = pycvc_world::item(*$self, name).position;
    return Py_BuildValue("(ddd)", p[0], p[1], p[2]);
  }
  PyObject *rotation_of(const std::string &name) const {
    const auto &q = pycvc_world::item(*$self, name).rotation;
    return Py_BuildValue("(dddd)", q[0], q[1], q[2], q[3]);
  }

  // (min_x, min_y, min_z, max_x, max_y, max_z) of every item and volume, placement
  // applied; None when the world is empty.
  PyObject *bounds() const {
    const cvc::world::world_bounds b = $self->bounds();
    if (b.empty())
      Py_RETURN_NONE;
    return Py_BuildValue("(dddddd)", b.min[0], b.min[1], b.min[2], b.max[0], b.max[1], b.max[2]);
  }
  // Every surface id some face of some item uses, ascending.
  std::vector<unsigned long> surfaces_used() const {
    const auto used = $self->surfaces_used();
    return std::vector<unsigned long>(used.begin(), used.end());
  }

  // The surface table: one class per id, the same table every consumer reads.
  int surface_count() const { return static_cast<int>($self->surfaces().size()); }
  int surface_id(const std::string &name) const { return $self->surfaces().by_name(name); }
  // A surface class as a dict: id, name, rho, hard, albedo, rf_material,
  // veg_density, mu, restitution, rolling_resistance.
  PyObject *surface(int id) const {
    if (id < 0 || id >= static_cast<int>($self->surfaces().size()))
      throw std::invalid_argument("world_geometry.surface: no surface " + std::to_string(id));
    return pycvc_world::surface_dict($self->surfaces()[static_cast<std::uint16_t>(id)]);
  }

  // The volumes' names (water, snow, wind), in order.
  std::vector<std::string> volume_names() const {
    std::vector<std::string> out;
    for (const auto &v : $self->volumes())
      out.push_back(v.name);
    return out;
  }
  int __len__() const { return static_cast<int>($self->items().size()); }
}

// ── cvc::world::load_city_bundle ────────────────────────────────────────────

namespace cvc {
namespace world {
struct city_bundle {
  std::string dir;
  double min_x, min_y, max_x, max_y; // the terrain's extent
  std::string satellite;             // satellite.png's path, or empty
  bool buildings_loaded;
  std::string buildings_error; // why the buildings are missing, when they are
  bool land_cover_loaded;
};
} // namespace world
} // namespace cvc

%extend cvc::world::city_bundle {
  // The bundle's world: "terrain" and, when loaded, "buildings". A copy sharing the
  // geometry.
  cvc::world::world_geometry world() const { return $self->geometry; }
  // The terrain height field (a copy sharing its arrays).
  cvc::height_field terrain() const {
    const auto f = $self->geometry.terrain();
    if (!f)
      throw std::runtime_error("city_bundle: no terrain");
    return *f;
  }
  PyObject *bounds2d() const {
    return Py_BuildValue("(dddd)", $self->min_x, $self->min_y, $self->max_x, $self->max_y);
  }
}

%feature("kwargs") pycvc::load_city_bundle;

%inline %{
namespace pycvc {
// Load a city scene bundle (terrain.json, buildings.glb, land-cover masks) with
// the C++ loader (cvc::world::load_city_bundle): the terrain comes back row 0 at
// min y, flipped once from terrain.json's north-first rows, and the buildings z up
// and unlifted, exactly as the C++ demos, physics and navigator read them.
//   land_cover: classify the bundle's masks and imagery into the terrain's cell
//     surfaces (cvc::nav's provider);
//   terrain_rows: "north_first" (the bundles' own order) or "south_first";
//   buildings_up: "z" (the bundles) or "y" (a standard glTF).
// Raises when terrain.json is missing or malformed; missing buildings leave
// buildings_loaded False with the reason in buildings_error.
cvc::world::city_bundle load_city_bundle(std::shared_ptr<cvc::app> app, const std::string &dir,
                                         bool buildings = true,
                                         bool prefer_flat = false, bool land_cover = false,
                                         const std::string &terrain_rows = "north_first",
                                         const std::string &buildings_up = "z",
                                         const std::string &building_surface = "building_concrete",
                                         const std::string &terrain_surface = "dirt") {
  if (!app)
    throw std::invalid_argument("load_city_bundle: app is None");
  cvc::world::city_bundle_options o;
  o.buildings = buildings;
  o.prefer_flat = prefer_flat;
  if (terrain_rows == "north_first")
    o.terrain_rows = cvc::world::city_bundle_options::row_order::north_first;
  else if (terrain_rows == "south_first")
    o.terrain_rows = cvc::world::city_bundle_options::row_order::south_first;
  else
    throw std::invalid_argument("load_city_bundle: terrain_rows is 'north_first' or 'south_first'");
  if (buildings_up == "z")
    o.buildings_up = cvc::world::city_bundle_options::up_axis::z;
  else if (buildings_up == "y")
    o.buildings_up = cvc::world::city_bundle_options::up_axis::y;
  else
    throw std::invalid_argument("load_city_bundle: buildings_up is 'z' or 'y'");
  o.building_surface = building_surface;
  o.terrain_surface = terrain_surface;
  if (land_cover)
    o.land_cover = cvc::nav::land_cover_provider(*app, cvc::world::surface_registry::builtin());
  return cvc::world::load_city_bundle(*app, dir, o);
}

// terrain.json's grid size and extent alone, as a dict (rows, cols, min_x, min_y,
// max_x, max_y): what a reader of the bundle's other rasters lays them over.
PyObject *read_terrain_extent(const std::string &dir) {
  const cvc::world::terrain_extent e = cvc::world::read_terrain_extent(dir);
  return Py_BuildValue("{s:i,s:i,s:d,s:d,s:d,s:d}", "rows", e.rows, "cols", e.cols, "min_x",
                       e.min_x, "min_y", e.min_y, "max_x", e.max_x, "max_y", e.max_y);
}

// cvc::nav::rasterize: the grid a navigator plans on, from a world (a city_bundle's world(), say)
// over (min_x, min_y)-(max_x, max_y) at rows x cols samples, row 0 at min y. A dict of (rows, cols)
// arrays: occupancy (uint8 0/1, its obstacles dilated by `inflate` cells) and height (float32,
// the terrain's). The C++ demos' occupancy; no VTK.
PyObject *nav_world_rasterize(const cvc::world::world_geometry &world, int rows, int cols,
                              double min_x, double min_y, double max_x, double max_y,
                              int inflate = 0) {
  cvc::nav::world_planes p;
  {
    pycvc::gil_release nogil; // pycvc_lod.i's; a throw takes the GIL back on the way out
    p = cvc::nav::rasterize(world, rows, cols, min_x, min_y, max_x, max_y, inflate);
  }
  npy_intp dims[2] = {p.rows, p.cols};
  PyObject *occ = PyArray_SimpleNew(2, dims, NPY_UINT8);
  PyObject *height = PyArray_SimpleNew(2, dims, NPY_FLOAT32);
  if (!occ || !height) {
    Py_XDECREF(occ);
    Py_XDECREF(height);
    throw std::runtime_error("pycvc.nav_world_rasterize: alloc failed");
  }
  const std::size_t n = static_cast<std::size_t>(p.rows) * static_cast<std::size_t>(p.cols);
  if (p.occupancy.size() == n)
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(occ)), p.occupancy.data(), n);
  else
    std::memset(PyArray_DATA(reinterpret_cast<PyArrayObject *>(occ)), 0, n);
  if (p.height.size() == n)
    std::memcpy(PyArray_DATA(reinterpret_cast<PyArrayObject *>(height)), p.height.data(),
                n * sizeof(float));
  else
    std::memset(PyArray_DATA(reinterpret_cast<PyArrayObject *>(height)), 0, n * sizeof(float));
  return Py_BuildValue("{s:N,s:N}", "occupancy", occ, "height", height);
}
} // namespace pycvc
%}

%feature("kwargs") pycvc::data_load;
%feature("kwargs") pycvc::data_wait;
%feature("kwargs") pycvc::data_world;
%feature("kwargs") pycvc::data_height_field;
%feature("kwargs") pycvc::data_geometry;

%inline %{
namespace pycvc {
// Ariadne data (cvc/ariadne/data.h, docs/roadmap/ARIADNE_DATA_ROADMAP.md): datasets in the state
// tree, loaded once and shared by the documents and hosts of an app. `path` names a dataset: its
// store node ("data.<key>"), or a document's link to it ("<prefix>.data.<name>").

// Load `uri` (a file or directory, https://, cvcpkg://ORG/NAME[@VERSION], state://...) into the
// store, keeping `path` of an archive and decoding it with `decoder` (the data: block's as: files,
// bytes, text, json, mesh, heightfield, volume, city_bundle; "" picks one). With `name`,
// <prefix>.data.<name> links to it.
// Returns the store node; the load runs on a worker thread (data_wait).
std::string data_load(const std::shared_ptr<cvc::app> &app, const std::string &uri,
                      const std::string &path = "", const std::string &decoder = "",
                      const std::string &name = "", const std::string &prefix = "",
                      bool reload = false) {
  cvc::ariadne::DataSpec spec;
  spec.uri = uri;
  spec.path = path;
  spec.as = decoder;
  spec.name = name;
  auto store = cvc::ariadne::DataStore::of(*app);
  if (!name.empty())
    return store->bind(prefix, spec);
  return store->load(spec, reload);
}

// Let the app's https:// and cvcpkg:// data reach these origins ("https://cvcpkg.org"), when no
// document host turned the network on for it (a Python program loading data itself). A document
// host's --net-allow, or AriRuntime.enable_net_allow, does this for its documents.
void data_allow_network(const std::shared_ptr<cvc::app> &app,
                        const std::vector<std::string> &origins) {
  auto policy = std::make_shared<cvc::net::NetPolicy>();
  for (const std::string &o : origins) {
    std::string error;
    const auto origin = cvc::net::parse_origin_spec(o, &error);
    if (!origin)
      throw std::invalid_argument("data_allow_network: " + o + ": " + error);
    policy->allow(*origin);
  }
  cvc::ariadne::DataStore::of(*app)->set_network(policy);
}

// The dataset's status: idle, fetching, unpacking, decoding, ready or error ("" for none).
std::string data_status(const std::shared_ptr<cvc::app> &app, const std::string &path) {
  return cvc::ariadne::data_status(*app, path);
}

// Wait until the dataset is ready or has failed (`timeout` seconds; negative: as long as it takes):
// True when it is ready.
bool data_wait(const std::shared_ptr<cvc::app> &app, const std::string &path,
               double timeout = -1.0) {
  return cvc::ariadne::DataStore::of(*app)->wait(path, timeout);
}

// The paths of the dataset's files, and one file's bytes (None when it has no such file).
std::vector<std::string> data_files(const std::shared_ptr<cvc::app> &app, const std::string &path) {
  return cvc::ariadne::data_files(*app, path);
}
PyObject *data_file(const std::shared_ptr<cvc::app> &app, const std::string &path,
                    const std::string &file) {
  const cvc::ariadne::DataBytes b = cvc::ariadne::data_file(*app, path, file);
  if (!b)
    Py_RETURN_NONE;
  return PyBytes_FromStringAndSize(b->data(), static_cast<Py_ssize_t>(b->size()));
}

// What a decoder made, sharing its arrays with the scene that draws it: a city_bundle's world, its
// terrain's height field and its buildings' mesh (a mesh decoder's geometry).
cvc::world::world_geometry data_world(const std::shared_ptr<cvc::app> &app, const std::string &path,
                                      const std::string &item = "world") {
  return *pycvc_world::data_object<cvc::world::world_geometry>(*app, path, item, "world_geometry");
}
cvc::height_field data_height_field(const std::shared_ptr<cvc::app> &app, const std::string &path,
                                    const std::string &item = "terrain") {
  return *pycvc_world::data_object<cvc::height_field>(*app, path, item, "height_field");
}
cvc::geometry data_geometry(const std::shared_ptr<cvc::app> &app, const std::string &path,
                            const std::string &item = "geometry") {
  return *pycvc_world::data_object<cvc::geometry>(*app, path, item, "geometry");
}
} // namespace pycvc
%}

// ── generated worlds (cvc::world::generate_world, terrain_lab's world) ──────────
// The world the generated_world scene node draws, made in Python: its ground (a height_field) and
// the world for physics and nav (a world_geometry: the terrain to collide and navigate, the
// buildings to collide). generate_world is a pure function of its params and the building library,
// so the same world.* keys give the node's world exactly.
%{
#include <cvc/world/building_archetypes.h>
#include <cvc/world/generated_world.h>
#include <cvc/world/world_spec.h>
#include <map>
#include <sys/stat.h>
%}

%feature("kwargs") pycvc::generate_world;
%feature("kwargs") pycvc::find_building_library;
%newobject pycvc::generate_world;
%newobject pycvc::generate_world_from_spec;
%feature("kwargs") pycvc::world_spec;
%feature("compactdefaultargs") pycvc::world_spec;
%feature("kwargs") pycvc::generate_world_from_spec;
%feature("compactdefaultargs") pycvc::generate_world_from_spec;

%inline %{
namespace pycvc {

class generated_world {
public:
  // The world for physics and nav, and the ground (copies sharing their arrays).
  cvc::world::world_geometry world() const { return geometry_; }
  cvc::height_field terrain() const { return terrain_; }
  // The ground's height at (x, y), m: the terrain mesh's own surface.
  double height(double x, double y) const { return terrain_.height(x, y); }
  // The params it was made from (generated_world_params' fields) and what came out: buildings,
  // archetypes (whether they came from a building library), road_length (m), districts,
  // height_min and height_max (m).
  PyObject *info() const {
    const cvc::world::generated_world_params &p = params_;
    return Py_BuildValue(
        "{s:K,s:d,s:i,s:i,s:i,s:i,s:d,s:d,s:i,s:i,s:d,s:i,s:i,s:s,s:s,s:s,s:s,s:n,s:O,s:d,s:n,s:d,s:d}",
        "seed", (unsigned long long)p.seed, "half_m", p.half_m, "trees", p.trees, "rocks",
        p.rocks, "buildings", p.buildings, "tree_gen", p.tree_gen, "amp_m", p.amp_m,
        "water_level_m", p.water_level_m, "preset", p.preset, "ontology", p.ontology, "cell_m",
        p.cell_m, "max_terrain_n", p.max_terrain_n, "raster_n", p.raster_n, "terrain",
        p.terrain.c_str(), "city", p.city.c_str(), "terrain_file", p.terrain_file.c_str(),
        "edge", cvc::world::world_edge_name(p.edge), "building_count", (Py_ssize_t)building_count_, "archetypes", archetypes_ ? Py_True : Py_False,
        "road_length", road_length_, "districts", (Py_ssize_t)districts_, "height_min",
        height_min_, "height_max", height_max_);
  }

  // The theme's models (generated_world_params::theme): a list of dicts, one per placed copy:
  // asset (its name), kind ("building", "tree", ...), x, y, z (its bottom centre, m), yaw (rad)
  // and scale.
  PyObject *models() const {
    PyObject *out = PyList_New(0);
    for (const auto &m : models_) {
      if (m.asset < 0 || m.asset >= int(model_assets_.size()))
        continue;
      const cvc::world::model_asset &a = model_assets_[m.asset];
      PyObject *d = Py_BuildValue("{s:s,s:s,s:d,s:d,s:d,s:d,s:d}", "asset", a.name.c_str(), "kind",
                                  cvc::world::model_kind_name(a.kind), "x", m.x, "y", m.y, "z",
                                  m.z, "yaw", m.yaw, "scale", m.scale);
      PyList_Append(out, d);
      Py_DECREF(d);
    }
    return out;
  }

  // Its digest (docs/roadmap/WORLD_IDENTITY.md 2.3): {"digest": hex, "layers": [(name, hex), ...]},
  // for comparing with another client's world.
  PyObject *digest() const {
    PyObject *layers = PyList_New(0);
    for (const auto &[name, hex] : digest_.layers) {
      PyObject *t = Py_BuildValue("(ss)", name.c_str(), hex.c_str());
      PyList_Append(layers, t);
      Py_DECREF(t);
    }
    PyObject *d = Py_BuildValue("{s:s,s:O}", "digest", digest_.digest.c_str(), "layers", layers);
    Py_DECREF(layers);
    return d;
  }
  // The id of the spec it was made from (generate_world, generate_world_from_spec).
  std::string world_id() const { return world_id_; }

  // Only generate_world makes one.
  generated_world(const cvc::world::generated_world &w, std::string world_id = "")
      : world_id_(std::move(world_id)), digest_(cvc::world::world_digest(w)),
        geometry_(w.geometry()), terrain_(w.terrain ? *w.terrain : cvc::height_field()),
        params_(w.params), model_assets_(w.model_assets), models_(w.models),
        building_count_(w.building_count), archetypes_(w.archetypes),
        road_length_(w.road_length), districts_(w.districts), height_min_(w.height_min),
        height_max_(w.height_max) {}

private:
  std::string world_id_;
  cvc::world::world_digest_result digest_;
  cvc::world::world_geometry geometry_;
  cvc::height_field terrain_;
  cvc::world::generated_world_params params_;
  std::vector<cvc::world::model_asset> model_assets_;
  std::vector<cvc::world::generated_world::model_instance> models_;
  std::size_t building_count_ = 0;
  bool archetypes_ = false;
  double road_length_ = 0.0;
  std::size_t districts_ = 0;
  double height_min_ = 0.0, height_max_ = 0.0;
};

// A seed from Python, exactly (docs/roadmap/WORLD_IDENTITY.md F2): an int from 0 to 2^64 - 1, a
// float that is a whole number there, or its text.
std::uint64_t seed_from_py(PyObject *value) {
  if (PyLong_Check(value)) {
    const unsigned long long v = PyLong_AsUnsignedLongLong(value);
    if (PyErr_Occurred()) {
      PyErr_Clear();
      throw std::invalid_argument("world params: seed is from 0 to 18446744073709551615");
    }
    return v;
  }
  if (PyUnicode_Check(value))
    return cvc::world::world_seed_from_text(PyUnicode_AsUTF8(value));
  const double v = PyFloat_AsDouble(value);
  if (PyErr_Occurred()) {
    PyErr_Clear();
    throw std::invalid_argument("world params: seed is a number");
  }
  char text[64];
  std::snprintf(text, sizeof text, "%.17g", v);
  return cvc::world::world_seed_from_text(text);
}

// generated_world_params from a dict of its fields (generate_world's `params`), as a
// generated_world node takes its document's (WORLD_IDENTITY.md F5): a `preset` (its index or name)
// first quick-sets the counts, relief and water level, then the fields given win.
cvc::world::generated_world_params params_from_dict(PyObject *params) {
  cvc::world::generated_world_params p;
  if (params && params != Py_None) {
    if (!PyDict_Check(params))
      throw std::invalid_argument("world params: params is a dict");
    if (PyObject *preset = PyDict_GetItemString(params, "preset")) {
      if (PyUnicode_Check(preset)) {
        const std::string name = PyUnicode_AsUTF8(preset);
        p.preset = -1;
        for (int i = 0; i < 5; ++i)
          if (name == cvc::world::world_preset_name(i))
            p.preset = i;
        if (p.preset < 0)
          throw std::invalid_argument("world params: no preset " + name);
      } else {
        const double v = PyFloat_AsDouble(preset);
        if (PyErr_Occurred()) {
          PyErr_Clear();
          throw std::invalid_argument("world params: preset is a number or a name");
        }
        p.preset = static_cast<int>(v);
      }
      cvc::world::apply_world_preset(p);
    }
    PyObject *key = nullptr, *value = nullptr;
    Py_ssize_t pos = 0;
    while (PyDict_Next(params, &pos, &key, &value)) {
      if (!PyUnicode_Check(key))
        throw std::invalid_argument("world params: a param's name is a string");
      const std::string k = PyUnicode_AsUTF8(key);
      const auto num = [&]() {
        const double v = PyFloat_AsDouble(value);
        if (PyErr_Occurred()) {
          PyErr_Clear();
          throw std::invalid_argument("world params: " + k + " is a number");
        }
        return v;
      };
      const auto str = [&]() {
        if (!PyUnicode_Check(value))
          throw std::invalid_argument("world params: " + k + " is a string");
        return std::string(PyUnicode_AsUTF8(value));
      };
      if (k == "preset")
        continue; // first, above
      if (k == "seed")
        p.seed = seed_from_py(value);
      else if (k == "half" || k == "half_m")
        p.half_m = num();
      else if (k == "trees")
        p.trees = static_cast<int>(num());
      else if (k == "rocks")
        p.rocks = static_cast<int>(num());
      else if (k == "buildings")
        p.buildings = static_cast<int>(num());
      else if (k == "tree_gen")
        p.tree_gen = static_cast<int>(num());
      else if (k == "amp" || k == "amp_m")
        p.amp_m = num();
      else if (k == "water_level" || k == "water_level_m")
        p.water_level_m = num();
      else if (k == "ontology")
        p.ontology = static_cast<int>(num());
      else if (k == "cell_m")
        p.cell_m = num();
      else if (k == "max_terrain_n")
        p.max_terrain_n = static_cast<int>(num());
      else if (k == "raster_n")
        p.raster_n = static_cast<int>(num());
      else if (k == "terrain")
        p.terrain = str();
      else if (k == "city")
        p.city = str();
      else if (k == "terrain_file")
        p.terrain_file = str();
      else if (k == "theme")
        p.theme = str();
      else if (k == "edge") {
        p.edge = cvc::world::world_edge_from_name(str());
        if (p.edge < 0)
          throw std::invalid_argument("world params: edge is wall, shore or none");
      } else
        throw std::invalid_argument("world params: no param " + k);
    }
  }
  return p;
}

// Generate a world. `params` is a dict of generated_world_params' fields, by their names or the
// generated_world node's world.* keys (seed, half or half_m, trees, rocks, buildings, tree_gen,
// amp or amp_m, water_level or water_level_m, preset: its index or name, quick-setting the counts
// and relief first as the node does, ontology, cell_m, max_terrain_n, raster_n, terrain, city,
// terrain_file, edge: "wall", "shore" or "none", theme: a world theme by name, its models from
// app's catalog); a missing one keeps its default (the preset's), an unknown one is an error.
// `building_library` is a buildings.glb (or a directory holding one) of archetypes for the city,
// read with `app`'s model handlers (so app is then required); "" builds procedural massing
// (find_building_library gives the one every host finds). The world is its spec's (the params and
// the library and terrain_file by content): world_id() names it, as the node and the terrain lab
// would. The generators are `app`'s; without an app, the built-ins. Runs without the GIL; a big
// world takes seconds.
generated_world *generate_world(PyObject *params = nullptr,
                                const std::string &building_library = "",
                                std::shared_ptr<cvc::app> app = nullptr) {
  const cvc::world::generated_world_params p = params_from_dict(params);
  std::map<std::string, cvc::world::world_input> inputs;
  std::shared_ptr<const cvc::world::building_library> library;
  if (!building_library.empty()) {
    if (!app)
      throw std::invalid_argument(
          "generate_world: a building_library is read with an app's model handlers; pass app=");
    std::string path = building_library;
    struct stat st {};
    if (stat(path.c_str(), &st) == 0 && (st.st_mode & S_IFDIR))
      path += "/buildings.glb";
    const cvc::world::building_library_file L = cvc::world::building_library_at(*app, path);
    library = L.library;
    if (!L.empty())
      inputs[cvc::world::world_input_building_library] = L.input;
  }
  const std::shared_ptr<cvc::app> gen = app ? app : std::make_shared<cvc::app>();
  // The params as a spec has them (reals at millionths, half_m clamped), its terrain_file and its
  // theme's catalog assets by content: the same world the node makes of the same fields.
  for (auto &[name, in] : cvc::world::theme_asset_inputs(*gen, p.theme))
    inputs[name] = std::move(in);
  const cvc::world::world_spec spec = cvc::world::world_spec_of(p, inputs);
  cvc::world::generated_world_params made = cvc::world::world_params_of(spec);
  made.terrain_file = p.terrain_file;
  std::unique_ptr<cvc::world::generated_world> w;
  std::string error;
  Py_BEGIN_ALLOW_THREADS;
  try {
    w = std::make_unique<cvc::world::generated_world>(
        cvc::world::generate_world(*gen, made, library && !library->empty() ? library.get()
                                                                              : nullptr));
  } catch (const std::exception &e) {
    error = e.what();
  }
  Py_END_ALLOW_THREADS;
  if (!w)
    throw std::invalid_argument("generate_world: " + error);
  return new generated_world(*w, cvc::world::world_id(spec));
}

// The building library every host finds (WORLD_IDENTITY.md F4, world::building_library_search):
// `given` (a path) when it holds buildings, else $CVC_NAV_BUNDLE's, else the wasm mount's; read
// with `app`'s model handlers. "" when none holds any (procedural buildings).
std::string find_building_library(std::shared_ptr<cvc::app> app, const std::string &given = "") {
  if (!app)
    throw std::invalid_argument("find_building_library: pass app= (its model handlers read it)");
  return cvc::world::find_building_library(*app, given).path;
}

// ── a world's identity (docs/roadmap/WORLD_IDENTITY.md) ──

// The spec (cvc.world_spec/1 JSON, with each input's path as its hint) of the world `params` (a
// dict as generate_world takes) makes; `inputs` maps an input's name (building_library,
// terrain_file) to its file, hashed here. With `app`, a theme's assets in its catalog are inputs
// too, as generate_world(params, app=app) makes them.
std::string world_spec(PyObject *params = nullptr, PyObject *inputs = nullptr,
                       std::shared_ptr<cvc::app> app = nullptr) {
  std::map<std::string, cvc::world::world_input> in;
  if (inputs && inputs != Py_None) {
    if (!PyDict_Check(inputs))
      throw std::invalid_argument("world_spec: inputs is a dict of name: path");
    PyObject *key = nullptr, *value = nullptr;
    Py_ssize_t pos = 0;
    while (PyDict_Next(inputs, &pos, &key, &value)) {
      if (!PyUnicode_Check(key) || !PyUnicode_Check(value))
        throw std::invalid_argument("world_spec: inputs is a dict of name: path");
      in[PyUnicode_AsUTF8(key)] = cvc::world::file_input(PyUnicode_AsUTF8(value));
    }
  }
  const cvc::world::generated_world_params p = params_from_dict(params);
  if (app)
    for (auto &[name, input] : cvc::world::theme_asset_inputs(*app, p.theme))
      in[name] = std::move(input);
  return cvc::world::world_spec_json(cvc::world::world_spec_of(p, in));
}

// A spec's id (the SHA-256 of its canonical bytes) and its canonical bytes.
std::string world_id(const std::string &spec) {
  return cvc::world::world_id(cvc::world::world_spec_from_json(spec));
}
std::string world_spec_canonical(const std::string &spec) {
  return cvc::world::world_spec_canonical(cvc::world::world_spec_from_json(spec));
}

// The world of a spec: every input found (in `inputs`, a dict of name: path, else at its URI) and
// checked against its SHA-256. world_id() and digest() on the result. Runs without the GIL.
generated_world *generate_world_from_spec(const std::string &spec, PyObject *inputs = nullptr,
                                          std::shared_ptr<cvc::app> app = nullptr) {
  const cvc::world::world_spec s = cvc::world::world_spec_from_json(spec);
  std::map<std::string, std::string> paths;
  if (inputs && inputs != Py_None) {
    if (!PyDict_Check(inputs))
      throw std::invalid_argument("generate_world_from_spec: inputs is a dict of name: path");
    PyObject *key = nullptr, *value = nullptr;
    Py_ssize_t pos = 0;
    while (PyDict_Next(inputs, &pos, &key, &value)) {
      if (!PyUnicode_Check(key) || !PyUnicode_Check(value))
        throw std::invalid_argument("generate_world_from_spec: inputs is a dict of name: path");
      paths[PyUnicode_AsUTF8(key)] = PyUnicode_AsUTF8(value);
    }
  }
  const std::shared_ptr<cvc::app> gen = app ? app : std::make_shared<cvc::app>();
  std::unique_ptr<cvc::world::generated_world> w;
  std::string error;
  Py_BEGIN_ALLOW_THREADS;
  try {
    w = std::make_unique<cvc::world::generated_world>(cvc::world::generate_world(
        *gen, s, [&](const std::string &name, const cvc::world::world_input &in) {
          const auto it = paths.find(name);
          return it != paths.end() ? it->second : in.uri;
        }));
  } catch (const std::exception &e) {
    error = e.what();
  }
  Py_END_ALLOW_THREADS;
  if (!w)
    throw std::invalid_argument("generate_world_from_spec: " + error);
  return new generated_world(*w, cvc::world::world_id(s));
}

} // namespace pycvc
%}

// ── families, splits and sealed sets (docs/roadmap/WORLD_IDENTITY.md section 7) ──
// A family, a split and a manifest are their JSON text (cvc.world_family/1, cvc.world_split/1,
// cvc.world_manifest/1); a sealed store is the directory that holds it. A family may also be
// "cvc:<name>", one of libcvc's own (docs/roadmap/NAV_RUN_COLLECTIONS.md section 6):
//
//   pycvc.world_family_names()                     # ['city', 'dense800', 'lakes', ...]
//   pycvc.world_family_member_ids("cvc:town", 100000, 100031)
//   pycvc.world_spec_params(pycvc.world_family_member("cvc:town", 17))   # {'amp_m': 25, ...}
%{
#include <cvc/world/world_family.h>
#include <optional>

namespace pycvc {
namespace world_family_detail {
inline PyObject *string_list(const std::vector<std::string> &v) {
  PyObject *out = PyList_New(Py_ssize_t(v.size()));
  for (std::size_t i = 0; i < v.size(); ++i)
    PyList_SET_ITEM(out, Py_ssize_t(i), PyUnicode_FromString(v[i].c_str()));
  return out;
}
// A family from its JSON text, or one of libcvc's own by "cvc:<name>".
inline cvc::world::world_family family_of(const std::string &family) {
  if (cvc::world::is_world_family_name(family))
    return cvc::world::world_family_named(family);
  return cvc::world::world_family::from_json(family);
}
// JSON text as Python values (json.loads).
inline PyObject *json_loads(const std::string &text) {
  PyObject *json = PyImport_ImportModule("json");
  if (!json)
    throw std::runtime_error("pycvc: cannot import json");
  PyObject *out = PyObject_CallMethod(json, "loads", "s", text.c_str());
  Py_DECREF(json);
  if (!out)
    throw std::runtime_error("pycvc: json.loads failed");
  return out;
}
} // namespace world_family_detail
} // namespace pycvc
%}

%feature("kwargs") pycvc::world_split_members;
%feature("kwargs") pycvc::sealed_store_open;

%inline %{
namespace pycvc {

// libcvc's own families: their names, sorted; one's file as shipped (raises for a name libcvc
// does not ship); the name of a family id ("" when libcvc ships none); and each family as a dict
// (name, id, seeds (first, last), ranged and base: what `cvc terrain families` prints).
PyObject *world_family_names() {
  return world_family_detail::string_list(cvc::world::world_family_names());
}
std::string world_family_named(const std::string &name) {
  cvc::world::world_family_named(name); // raises, naming the ones there are
  return *cvc::world::world_family_text(name);
}
std::string world_family_name_of(const std::string &id) {
  return cvc::world::world_family_name_of(id);
}
PyObject *world_families() {
  const std::vector<cvc::world::world_family_entry> entries = cvc::world::world_family_entries();
  PyObject *out = PyList_New(Py_ssize_t(entries.size()));
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const cvc::world::world_family_entry &e = entries[i];
    PyList_SET_ITEM(out, Py_ssize_t(i),
                    Py_BuildValue("{s:s,s:s,s:(KK),s:s,s:s}", "name", e.name.c_str(), "id",
                                  e.id.c_str(), "seeds", (unsigned long long)e.first,
                                  (unsigned long long)e.last, "ranged", e.ranged.c_str(), "base",
                                  e.base.c_str()));
  }
  return out;
}

// A spec's params (cvc.world_spec/1 JSON in) as a dict of Python values: every effective
// parameter, reals as floats or ints as the spec writes them, enums by name (world_spec_params).
PyObject *world_spec_params(const std::string &spec) {
  const std::map<std::string, std::string> params =
      cvc::world::world_spec_params(cvc::world::world_spec_from_json(spec));
  std::string text = "{";
  for (const auto &[name, value] : params)
    text += (text.size() > 1 ? ",\"" : "\"") + name + "\":" + value;
  return world_family_detail::json_loads(text + "}");
}

// A family's id (the SHA-256 of its canonical bytes) and its canonical bytes.
std::string world_family_id(const std::string &family) {
  return world_family_detail::family_of(family).id();
}
std::string world_family_canonical(const std::string &family) {
  return world_family_detail::family_of(family).canonical();
}
// Its seed range: (first, last), inclusive.
PyObject *world_family_seeds(const std::string &family) {
  const cvc::world::world_family f = world_family_detail::family_of(family);
  return Py_BuildValue("(KK)", (unsigned long long)f.first(), (unsigned long long)f.last());
}
// Member i's spec (cvc.world_spec/1 JSON, with the inputs' URI hints): seed i, ranged params drawn.
std::string world_family_member(const std::string &family, unsigned long long i) {
  return cvc::world::world_spec_json(world_family_detail::family_of(family).member(i));
}
// The world ids of members first..last (inclusive), in order. Runs without the GIL.
PyObject *world_family_member_ids(const std::string &family, unsigned long long first,
                                  unsigned long long last) {
  const cvc::world::world_family f = world_family_detail::family_of(family);
  if (first > last || !f.contains(first) || !f.contains(last))
    throw std::out_of_range("world_family_member_ids: " + std::to_string(first) + ".." +
                            std::to_string(last) + " is not inside the family's seeds");
  std::vector<std::string> ids;
  {
    pycvc::gil_release nogil;
    for (unsigned long long i = first;; ++i) {
      ids.push_back(f.member_id(i));
      if (i == last)
        break;
    }
  }
  return world_family_detail::string_list(ids);
}

// A split's id and canonical bytes.
std::string world_split_id(const std::string &split) {
  return cvc::world::world_split_id(cvc::world::world_split_from_json(split));
}
std::string world_split_canonical(const std::string &split) {
  return cvc::world::world_split_canonical(cvc::world::world_split_from_json(split));
}
// A role's world ids (its index ranges' members, then its ids); `family` is the split's family's
// text or "cvc:<name>", needed when the role lists index ranges unless the split's family is one
// of libcvc's own. A sealed role raises: open its manifest from its sealed store. Runs without the
// GIL.
PyObject *world_split_members(const std::string &split, const std::string &role,
                              const std::string &family = "") {
  const cvc::world::world_split s = cvc::world::world_split_from_json(split);
  std::optional<cvc::world::world_family> f =
      family.empty() ? cvc::world::world_split_family(s) : world_family_detail::family_of(family);
  std::vector<std::string> ids;
  {
    pycvc::gil_release nogil;
    ids = cvc::world::world_split_members(s, role, f ? &*f : nullptr);
  }
  return world_family_detail::string_list(ids);
}
// Checks a split against its family's text: the ids match, every range is inside the seeds, and
// no listed world id is also a member some role's range holds. Raises otherwise.
void world_split_check(const std::string &split, const std::string &family) {
  const cvc::world::world_split s = cvc::world::world_split_from_json(split);
  const cvc::world::world_family f = world_family_detail::family_of(family);
  pycvc::gil_release nogil;
  cvc::world::world_split_check(s, f);
}

// A manifest's world ids, in order (each embedded spec checked against its id).
PyObject *world_manifest_ids(const std::string &manifest) {
  std::vector<std::string> ids;
  for (const auto &e : cvc::world::world_manifest_read(manifest))
    ids.push_back(e.id);
  return world_family_detail::string_list(ids);
}

// The sealed store in directory `store`: seal a manifest's text (returns its digest, the SHA-256
// of its bytes); open one for a campaign (returns its text, after logging the open; a campaign's
// second open raises unless again=True); the open log as a list of dicts (time, campaign, digest,
// user, host, outcome: "opened", "again" or "refused").
std::string sealed_store_seal(const std::string &store, const std::string &manifest) {
  return cvc::world::sealed_store(store).seal(manifest);
}
std::string sealed_store_open(const std::string &store, const std::string &digest,
                              const std::string &campaign, bool again = false) {
  return cvc::world::sealed_store(store).open(digest, campaign, again);
}
PyObject *sealed_store_log(const std::string &store) {
  const std::vector<cvc::world::sealed_open_entry> log = cvc::world::sealed_store(store).log();
  PyObject *out = PyList_New(Py_ssize_t(log.size()));
  for (std::size_t i = 0; i < log.size(); ++i) {
    const cvc::world::sealed_open_entry &e = log[i];
    PyList_SET_ITEM(out, Py_ssize_t(i),
                    Py_BuildValue("{s:s,s:s,s:s,s:s,s:s,s:s}", "time", e.time.c_str(), "campaign",
                                  e.campaign.c_str(), "digest", e.digest.c_str(), "user",
                                  e.user.c_str(), "host", e.host.c_str(), "outcome",
                                  e.outcome.c_str()));
  }
  return out;
}

} // namespace pycvc
%}

// ── the navigator's grid of a world (cvc::nav::world_grid) ───────────────────────
// A world as the navigator sees it: its occupancy walled at the edge, the terrain's height, the
// signed distance to anything blocked, and free points drawn the same way on every platform.
//
//   g = pycvc.nav_world_grid(world, 2.0)            # the terrain's extent, 2 m cells
//   g = pycvc.nav_world_grid(world, 2.0, half=300)  # a square 300 m either side of its centre
//   g = pycvc.nav_flat_grid(80.0, 1.0)              # an open walled square
//   occ, sdf = g.occupancy(), g.signed_distance()   # (rows, cols), row 0 at min y
//   starts = g.free_points(seed, n, clearance, min_sep)   # (n, 2), m
%{
#include <cvc/nav/world_grid.h>
%}

%feature("kwargs") pycvc::nav_world_grid;
%feature("kwargs") pycvc::nav_world_grid_extent;
%feature("kwargs") pycvc::nav_flat_grid;
%feature("kwargs") pycvc::world_grid::free_points;
%newobject pycvc::nav_world_grid;
%newobject pycvc::nav_world_grid_extent;
%newobject pycvc::nav_flat_grid;

%inline %{
namespace pycvc {

class world_grid {
public:
  int rows() const { return g_.rows; }
  int cols() const { return g_.cols; }
  double cell() const { return g_.cell(); }
  // (min_x, min_y, max_x, max_y), m.
  PyObject *bounds() const {
    return Py_BuildValue("(dddd)", g_.min_x, g_.min_y, g_.max_x, g_.max_y);
  }
  PyObject *center() const { return Py_BuildValue("(dd)", g_.center_x(), g_.center_y()); }
  // (rows, cols) uint8: 1 where blocked, the wall included.
  pycvc::ArrayView occupancy() const {
    return pycvc_world::copy_of(g_.occupancy, {(long)g_.rows, (long)g_.cols},
                                pycvc::DType::UInt8);
  }
  // (rows, cols) float32: the terrain's height (0 without one).
  pycvc::ArrayView height() const {
    return pycvc_world::copy_of(g_.height, {(long)g_.rows, (long)g_.cols}, pycvc::DType::Float32);
  }
  // (rows, cols) float32, m: positive in the free samples, negative in the blocked ones.
  pycvc::ArrayView signed_distance() const {
    return pycvc_world::copy_of(sdf(), {(long)g_.rows, (long)g_.cols}, pycvc::DType::Float32);
  }
  bool occupied(double x, double y) const { return g_.occupied(x, y); }
  std::size_t occupied_count() const { return g_.occupied_count(); }
  // n points at least `clearance` m from anything blocked and `min_sep` m apart, from `seed`:
  // (n, 2) float64, m.
  pycvc::ArrayView free_points(unsigned long long seed, int n, double clearance,
                               double min_sep = 0.0) const {
    const auto pts = cvc::nav::free_points(g_, sdf(), seed, n, clearance, min_sep);
    std::vector<double> flat;
    flat.reserve(2 * pts.size());
    for (const auto &p : pts) {
      flat.push_back(p[0]);
      flat.push_back(p[1]);
    }
    return pycvc_world::copy_of(std::move(flat), {(long)pts.size(), 2L}, pycvc::DType::Float64);
  }

  // Only nav_world_grid, nav_world_grid_extent and nav_flat_grid make one.
  explicit world_grid(cvc::nav::world_grid g) : g_(std::move(g)) {}

private:
  const std::vector<float> &sdf() const {
    if (sdf_.empty())
      sdf_ = cvc::nav::signed_distance(g_);
    return sdf_;
  }
  cvc::nav::world_grid g_;
  mutable std::vector<float> sdf_;
};

// The grid of `world` (a pycvc.world_geometry): `cell` m samples over its terrain, or with
// `half` > 0 a square that many metres either side of the terrain's centre. `inflate` dilates its
// obstacles by that many cells. Runs without the GIL.
world_grid *nav_world_grid(const cvc::world::world_geometry &world, double cell, double half = 0.0,
                           int inflate = 0) {
  cvc::nav::world_grid g;
  {
    pycvc::gil_release nogil;
    g = cvc::nav::make_grid(world, cell, half, inflate);
  }
  return new world_grid(std::move(g));
}
// The same over (min_x, min_y)-(max_x, max_y), cut to whole cells from its minimum corner.
world_grid *nav_world_grid_extent(const cvc::world::world_geometry &world, double min_x,
                                  double min_y, double max_x, double max_y, double cell,
                                  int inflate = 0) {
  cvc::nav::world_grid g;
  {
    pycvc::gil_release nogil;
    g = cvc::nav::make_grid(world, min_x, min_y, max_x, max_y, cell, inflate);
  }
  return new world_grid(std::move(g));
}
// An open square `half` m either side of the origin, walled at its edge.
world_grid *nav_flat_grid(double half, double cell) {
  return new world_grid(cvc::nav::flat_grid(half, cell));
}

} // namespace pycvc
%}
