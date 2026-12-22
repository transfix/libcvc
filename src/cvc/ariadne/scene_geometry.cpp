/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A scene node's geometry from data alone (scene_geometry.h). Moved from cvcGL's scene realizer so
// a headless host builds the same bodies a window draws.

#include <algorithm>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cvc/ariadne/data.h>    // a cvcpkg:// file: its package through the data store
#include <cvc/ariadne/sandbox.h> // sandbox_builtin_mesh: a built-in mesh is made here
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/scene_geometry.h>
#include <cvc/ariadne/uri.h> // a node's source: URI to a local path (temp-file bridge)
#include <cvc/core/app.h>
#include <cvc/core/param_table.h>
#include <cvc/geometry/contours.h>
#include <cvc/geometry/geometry_file_io.h>
#include <cvc/geometry/height_field.h>
#include <cvc/image/image.h>
#include <cvc/model/model.h>
#include <cvc/model/model_file_io.h>
#include <cvc/mol/blur.h>
#include <cvc/mol/molecule.h>
#include <cvc/state/state.h>       // a package's store node: its status, sha256 and error
#include <cvc/utility/algorithm.h> // cvc::iso: a molecule's surface
#include <cvc/volume/volume.h>
#include <cvc/world/generated_world.h> // source.heightfield.generator: a cvc::world terrain
#include <cvc/world/npy.h>             // a DEM's samples, read from memory
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional> // std::hash: a package with no sha256 yet
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace cvc {
namespace ariadne {

namespace {

void warn(std::vector<std::string> *w, const std::string &m) {
  if (w)
    w->push_back(m);
}

// SH17d-6 the app's scene-source routes, by the scope whose nodes they decode.
struct scene_source_routes {
  static constexpr const char *app_slot = "cvc.ariadne.scene-source-routes";
  std::mutex m;
  std::map<std::string, SceneSourceRoute> routes;
};

// A resolved file's bytes, as the shell fetched it.
std::shared_ptr<const std::string> file_bytes(const std::string &path) {
  std::ifstream in(std::filesystem::path(path), std::ios::binary);
  if (!in)
    throw std::runtime_error("cannot read '" + path + "'");
  std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return std::make_shared<const std::string>(std::move(bytes));
}

// Origin o's file `f`, which its `key` names (`uri` as written), decoded `as` in its process
// (molecule_surface's or contour_stack's `params`, as JSON; contour_stack's files `beside` it).
SceneSourceDecoded decode_in_process(
    cvc::app &app, const SceneSourceOrigin &o, const std::string &key, const std::string &as,
    const std::string &uri, const ResolvedFile &f, const std::string &params = std::string(),
    std::vector<std::pair<std::string, std::shared_ptr<const std::string>>> beside = {}) {
  SceneSourceRoute route;
  {
    scene_source_routes &r = app.slot<scene_source_routes>();
    std::lock_guard<std::mutex> l(r.m);
    const auto it = r.routes.find(o.process);
    if (it != r.routes.end())
      route = it->second;
  }
  if (!route)
    throw std::runtime_error("its sandbox process is not running");
  SceneSourceAsk ask;
  ask.node = o.node;
  ask.key = key;
  ask.as = as;
  ask.uri = uri;
  ask.name = std::filesystem::path(f.path).filename().string();
  ask.bytes = file_bytes(f.path);
  ask.sandbox = o.sandbox ? o.sandbox->principal : std::string();
  ask.params = params;
  ask.beside = std::move(beside);
  return route(app, ask);
}

std::string lower_ext(const std::string &name) {
  std::string ext = std::filesystem::path(name).extension().string();
  for (char &c : ext)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return ext;
}

std::string number_text(double x) {
  char b[32];
  std::snprintf(b, sizeof b, "%.17g", x);
  return b;
}

// §13.4: resolve a node's source: URI to a local path a reader (read_geometry / cvc::volume) can
// open — file:// in place, any other scheme spilled to an owned temp file. A relative path is the
// declaring document's (resolve_node_file). On failure, warn with the node id and return an unset
// ResolvedFile (ok=false); the caller returns early. The returned object must stay alive for the
// whole read (it owns any temp file).
ResolvedFile resolve_source(cvc::app &app, const SceneNode &n, std::vector<std::string> *warnings) {
  ResolvedFile rf = resolve_node_file(app, n.source_file, n.base_dir, n.sandbox != nullptr);
  if (!rf.ok)
    warn(warnings, "ari: scene node '" + n.id + "': " + rf.error);
  return rf;
}

// A sandboxed document's model file (SceneNode::sandbox, ARIADNE_SHELL.md 4.12), read as a
// stranger's: from its bytes where its format reads from memory (.glb), so no texture file beside
// it or elsewhere on the disk is read, and an embedded one only as PNG or JPEG
// (model_read_options::untrusted). Empty for a format that does not read so (.off: libcvc's own
// reader, which reads no texture), which the caller reads by its path.
std::optional<cvc::model> read_untrusted_model(cvc::app &app, const std::string &path) {
  std::string ext = std::filesystem::path(path).extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (ext == ".off" || !cvc::can_read_model_from_memory(ext))
    return std::nullopt;
  std::ifstream in(path, std::ios::binary);
  if (!in)
    throw std::runtime_error("cannot read '" + path + "'");
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  cvc::model_read_options options;
  options.untrusted = true;
  return cvc::read_model_from_memory(app, bytes.data(), bytes.size(), ext, options);
}

} // namespace

bool scene_package_ref(const std::string &uri, std::string &package, std::string &path) {
  constexpr std::string_view kScheme = "cvcpkg://"; // read-only: no static string to build
  if (uri.compare(0, kScheme.size(), kScheme) != 0)
    return false;
  const std::string rest = uri.substr(kScheme.size());
  const std::size_t org = rest.find('/');
  if (org == std::string::npos || org == 0)
    return false;
  const std::size_t name = rest.find('/', org + 1);
  if (name == std::string::npos || name == org + 1 || name + 1 >= rest.size())
    return false;
  package = std::string(kScheme) + rest.substr(0, name);
  path = rest.substr(name + 1);
  return true;
}

namespace {
// A cvcpkg:// file's package as a data: entry: its files, fetched, checked and cached by its hash.
// Its fetch is started only when its store node has never been loaded: DataStore::load starts one
// that failed again, and a failed package (a 404, a bad sum) asked for every frame would be fetched
// every frame. It stays failed for the run (DataStore::reload fetches it again).
std::string package_node(cvc::app &app, const std::string &package) {
  DataSpec spec;
  spec.uri = package;
  spec.as = "files";
  const std::string node = std::string(kDataRoot) + "." + data_key(spec);
  const std::string status = data_status(app, node);
  if (status.empty() || status == "idle")
    return DataStore::of(app)->load(spec);
  return node;
}
std::string node_value(cvc::app &app, const std::string &key) {
  try {
    return cvc::state::instance(app)(key).value();
  } catch (const std::exception &) {
    return std::string();
  }
}
// The files of package node `node` (data_files), each by its path in the archive with its bytes
// (data_file; null where it holds none), in one pass rather than a search per file.
std::vector<std::pair<std::string, DataBytes>> package_files(cvc::app &app,
                                                             const std::string &node) {
  std::vector<std::pair<std::string, DataBytes>> out;
  cvc::state *files =
      cvc::state::instance(app).findThroughLinks(node + cvc::state::SEPARATOR + "files");
  if (!files)
    return out;
  int count = 0;
  try {
    count = std::stoi(files->value());
  } catch (const std::exception &) {
    return out;
  }
  for (int i = 0; i < count; ++i) {
    cvc::state &e = (*files)(std::to_string(i));
    DataBytes bytes;
    try {
      bytes = boost::any_cast<DataBytes>(e.data());
    } catch (const boost::bad_any_cast &) {
    }
    out.emplace_back(e.value(), std::move(bytes));
  }
  return out;
}
} // namespace

ScenePackageState scene_package_state(cvc::app &app, const std::string &uri, std::string *error) {
  std::string package, path;
  if (!scene_package_ref(uri, package, path))
    return ScenePackageState::in;
  const std::string node = package_node(app, package);
  const std::string status = data_status(app, node);
  if (status == "ready")
    return ScenePackageState::in;
  if (status == "error") {
    if (error)
      *error = package + ": " + node_value(app, node + ".error");
    return ScenePackageState::failed;
  }
  return ScenePackageState::fetching;
}

bool scene_package_ready(cvc::app &app, const std::string &uri) {
  return scene_package_state(app, uri) != ScenePackageState::fetching;
}

ResolvedFile scene_package_file(cvc::app &app, const std::string &uri, bool wait) {
  namespace fs = std::filesystem;
  ResolvedFile rf;
  std::string package, path;
  if (!scene_package_ref(uri, package, path)) {
    rf.error = "'" + uri + "' is not cvcpkg://ORG/NAME[@VERSION]/PATH";
    return rf;
  }
  const fs::path rel = fs::path(path).lexically_normal();
  if (rel.is_absolute() || rel.empty() || *rel.begin() == "..") {
    rf.error = "'" + uri + "': the path inside the package climbs out of it";
    return rf;
  }
  const std::string node = package_node(app, package);
  std::string status = data_status(app, node);
  if (wait && status != "ready" && status != "error") {
    DataStore::of(app)->wait(node, 120.0);
    status = data_status(app, node);
  }
  if (status == "error") {
    rf.error = "'" + uri + "': " + node_value(app, node + ".error");
    return rf;
  }
  if (status != "ready") {
    rf.error = "'" + uri + "': its package is still being fetched";
    return rf;
  }
  const DataBytes bytes = data_file(app, node, path);
  if (!bytes) {
    rf.error = "'" + uri + "': " + package + " has no " + path;
    return rf;
  }
  // The file, written once beside the package's cache (or under the temp directory where there is
  // none, as in a browser), by the archive's hash: the same package version is the same file.
  std::string sha = node_value(app, node + ".sha256");
  if (sha.empty())
    sha = std::to_string(std::hash<std::string>()(package));
  std::error_code ec;
  const std::string cache = data_cache_dir();
  const fs::path dir =
      (cache.empty() ? fs::temp_directory_path(ec) / "cvc-data" : fs::path(cache)) / "files" / sha;
  const fs::path out = dir / rel;
  if (!fs::exists(out, ec) || fs::file_size(out, ec) != bytes->size()) {
    fs::create_directories(out.parent_path(), ec);
    const fs::path tmp = out.string() + ".part";
    {
      std::ofstream f(tmp, std::ios::binary);
      f.write(bytes->data(), static_cast<std::streamsize>(bytes->size()));
      if (!f) {
        rf.error = "'" + uri + "': cannot write " + out.string();
        return rf;
      }
    }
    fs::rename(tmp, out, ec);
    if (ec) {
      rf.error = "'" + uri + "': cannot write " + out.string() + ": " + ec.message();
      return rf;
    }
  }
  rf.ok = true;
  rf.path = out.string();
  return rf;
}

ResolvedFile resolve_node_file(cvc::app &app, const std::string &uri, const std::string &base_dir,
                               bool sandboxed) {
  // cvcpkg://ORG/NAME[@VERSION]/PATH: a file in a data package. Natively the realize waits for its
  // package as an https:// file's does; in a browser a frame cannot wait, so one still being
  // fetched is not drawn yet (a lod: rung holds until its packages are in: scene_package_ready).
  if (std::string package, path; scene_package_ref(uri, package, path)) {
#ifdef __EMSCRIPTEN__
    return scene_package_file(app, uri, /*wait=*/false);
#else
    return scene_package_file(app, uri, /*wait=*/true);
#endif
  }
  ResolvedFile rf = resolve_to_file(app, uri, base_dir);
  // ARIADNE_SHELL.md 4.12 a sandboxed document's file is in its own directory or nowhere: the
  // sandbox checked the path there, not the working directory's.
  if (rf.ok && !base_dir.empty() && !sandboxed) {
    std::error_code ec;
    if (!std::filesystem::exists(rf.path, ec)) { // not beside the document: the working directory's
      ResolvedFile cwd = resolve_to_file(app, uri);
      if (cwd.ok && std::filesystem::exists(cwd.path, ec))
        rf = std::move(cwd);
    }
  }
  return rf;
}

// A flat quad with UP normals spanning [-size/2, +size/2]² at z=0 — the built-in `plane` primitive
// (source: { plane: { size } }): a ground / shadow receiver that needs no asset. Colour comes from
// the node's material (single-colour), so no per-vertex colours are baked. Its UVs span [0, 1]²,
// UV (0, 0) at the -x, -y corner, as a heightfield's do, so a texture covers it, north up.
cvc::geometry make_plane_geometry(float size) {
  cvc::geometry g;
  const double h = 0.5 * static_cast<double>(size);
  const double v[4][3] = {{-h, -h, 0}, {h, -h, 0}, {h, h, 0}, {-h, h, 0}};
  const double uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
  for (int k = 0; k < 4; ++k) {
    g.points().push_back({v[k][0], v[k][1], v[k][2]});
    g.normals().push_back({0, 0, 1});
    g.uvs().push_back({uv[k][0], uv[k][1]});
  }
  g.tris().push_back({0, 1, 2});
  g.tris().push_back({0, 2, 3});
  return g;
}

// A box centred on the origin with edge lengths `size` (source: { box: { size } }): 24 vertices so
// each face keeps its own outward normal, 12 triangles wound counter-clockwise seen from outside.
cvc::geometry make_box_geometry(const float size[3]) {
  cvc::geometry g;
  const double h[3] = {0.5 * size[0], 0.5 * size[1], 0.5 * size[2]};
  // Per face: the outward axis, its sign, and two in-face axes u, v with u x v outward, so the
  // corners (-,-), (+,-), (+,+), (-,+) in (u, v) run counter-clockwise seen from outside.
  const int faces[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 2, 0}, {1, 0, 2}, {2, 0, 1}, {2, 1, 0}};
  const double corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
  for (int f = 0; f < 6; ++f) {
    const int a = faces[f][0], u = faces[f][1], v = faces[f][2];
    const double sign = (f % 2 == 0) ? 1.0 : -1.0;
    const auto base = static_cast<unsigned>(g.points().size());
    for (const auto &c : corners) {
      double p[3], n[3] = {0, 0, 0};
      p[a] = sign * h[a];
      p[u] = c[0] * h[u];
      p[v] = c[1] * h[v];
      n[a] = sign;
      g.points().push_back({p[0], p[1], p[2]});
      g.normals().push_back({n[0], n[1], n[2]});
    }
    g.tris().push_back({base, base + 1, base + 2});
    g.tris().push_back({base, base + 2, base + 3});
  }
  return g;
}

// A UV sphere of `radius` about the origin (source: { sphere: { radius } }), outward normals,
// counter-clockwise seen from outside, no degenerate triangles at the poles.
cvc::geometry make_sphere_geometry(float radius) {
  constexpr double kPi = 3.141592653589793;
  constexpr unsigned kRings = 16, kSegments = 24;
  cvc::geometry g;
  const double r = static_cast<double>(radius);
  for (unsigned i = 0; i <= kRings; ++i) {
    const double th = kPi * i / kRings; // from the north pole
    for (unsigned j = 0; j <= kSegments; ++j) {
      const double ph = 2.0 * kPi * j / kSegments;
      const double n[3] = {std::sin(th) * std::cos(ph), std::sin(th) * std::sin(ph), std::cos(th)};
      g.points().push_back({r * n[0], r * n[1], r * n[2]});
      g.normals().push_back({n[0], n[1], n[2]});
    }
  }
  const unsigned row = kSegments + 1;
  for (unsigned i = 0; i < kRings; ++i)
    for (unsigned j = 0; j < kSegments; ++j) {
      const unsigned a = i * row + j, b = a + row; // b: the same longitude, one ring south
      if (i != 0)
        g.tris().push_back({a, b, a + 1});
      if (i + 1 != kRings)
        g.tris().push_back({a + 1, b, b + 1});
    }
  return g;
}

namespace {

// The cvc::world terrain params a heightfield's generator takes.
cvc::world::generated_world_params terrain_params(const SceneHeightfield &hf) {
  cvc::world::generated_world_params p;
  p.half_m = 0.5 * static_cast<double>(hf.size);
  p.seed = static_cast<std::uint64_t>(std::max(0.0, hf.seed));
  p.amp_m = hf.amp;
  p.water_level_m = hf.water_level;
  p.preset = cvc::world::world_preset_from_name(hf.preset);
  p.terrain = hf.generator;
  return p;
}

// The grid over `ground` (none: flat), its layers added.
std::shared_ptr<cvc::height_field>
height_field_over(const SceneHeightfield &hf,
                  std::shared_ptr<const cvc::world::terrain_source> ground) {
  constexpr double kTwoPi = 6.283185307179586;
  const int res = std::max(2, hf.resolution);
  const double half = 0.5 * static_cast<double>(hf.size);
  const double step = static_cast<double>(hf.size) / (res - 1);

  const auto height_at = [&](double x, double y) {
    double h = ground ? ground->sample(x, y) : 0.0;
    for (const SceneHeightLayer &L : hf.layers) {
      if (L.kind == "dome") {
        const double r = std::sqrt(x * x + y * y);
        const double rr = (L.radius > 0.0f) ? (r / L.radius) : 0.0;
        h += L.amplitude * std::exp(-rr * rr);
      } else if (L.kind == "wave") {
        double dx = L.direction[0], dy = L.direction[1];
        const double dl = std::sqrt(dx * dx + dy * dy);
        if (dl > 1e-9) {
          dx /= dl;
          dy /= dl;
        }
        const double d = x * dx + y * dy;
        const double wl = (L.wavelength != 0.0f) ? L.wavelength : 1.0;
        h += L.amplitude * std::sin(kTwoPi * d / wl + L.phase);
      }
    }
    return h;
  };
  const auto band_color = [&](double z) -> cvc::geometry::color_t {
    const float *col =
        hf.colors.back().color; // bands authored low->high; last = the "above all" cap
    for (const SceneHeightColorBand &b : hf.colors)
      if (z <= b.max_height) {
        col = b.color;
        break;
      }
    return {col[0], col[1], col[2]};
  };

  std::vector<float> heights(static_cast<std::size_t>(res) * res);
  // Each sample is a pure function of its position (a generated ground is a few million fBm
  // samples at a 2049 grid): the rows fill in parallel.
#ifdef CVC_USING_OPENMP
#pragma omp parallel for schedule(static)
#endif
  for (int j = 0; j < res; ++j)
    for (int i = 0; i < res; ++i)
      heights[static_cast<std::size_t>(j) * res + i] =
          static_cast<float>(height_at(-half + i * step, -half + j * step));
  auto field =
      std::make_shared<cvc::height_field>(res, res, -half, -half, step, step, std::move(heights));
  // UVs and band colours, one per vertex. The mesh's points and triangles follow the grid; these
  // attributes are the node's to set.
  const double inv = 1.0 / (res - 1);
  auto &uvs = field->uvs();
  uvs.resize(field->num_points());
  for (int j = 0; j < res; ++j)
    for (int i = 0; i < res; ++i)
      uvs[static_cast<std::size_t>(field->vertex_of(j, i))] = {i * inv, j * inv};
  if (!hf.colors.empty()) {
    auto &colors = field->colors();
    colors.resize(field->num_points());
    for (int j = 0; j < res; ++j)
      for (int i = 0; i < res; ++i)
        colors[static_cast<std::size_t>(field->vertex_of(j, i))] =
            band_color(field->height_at(j, i));
  }
  return field;
}

} // namespace

// A procedural heightfield (source: { heightfield: {...} }), the reusable terrain primitive, as
// the world's own cvc::height_field: a res x res grid over [-size/2, size/2]^2 in XY (row 0 at -y),
// displaced in Z by the sum of the dome/wave layers. The field's mesh is what the node draws, so
// the renderer, a body resting on it and a forest planted on it see one surface: each cell split
// south-west to north-east, normals from the grid. World->[0,1]^2 UVs and optional per-vertex
// band colours ride on the mesh. All CPU, no asset. With a generator the ground starts as that
// cvc::world terrain (`dem_path`: its resolved .npy) and the layers add on top. Throws
// cvc::geometry_error for a size that is not > 0, std::invalid_argument for an unknown generator.
std::shared_ptr<cvc::height_field> make_height_field(cvc::app &app, const SceneHeightfield &hf,
                                                     const std::string &dem_path) {
  std::shared_ptr<const cvc::world::terrain_source> ground;
  if (!hf.generator.empty()) {
    cvc::world::generated_world_params p = terrain_params(hf);
    p.terrain_file = dem_path;
    ground = cvc::world::make_terrain(app, p);
  }
  return height_field_over(hf, std::move(ground));
}

// SH17d-6d the dem generator's ground from its samples, read in a sandbox process.
std::shared_ptr<cvc::height_field> make_height_field(cvc::app &, const SceneHeightfield &hf,
                                                     const cvc::volume &dem,
                                                     const std::string &name) {
  if (hf.generator != "dem")
    throw std::runtime_error("a DEM's samples make the dem generator's ground, not the '" +
                             hf.generator + "' generator's");
  int rows = 0, cols = 0;
  std::vector<float> samples = dem_samples(dem, rows, cols);
  return height_field_over(
      hf, cvc::world::dem_terrain(terrain_params(hf), std::move(samples), rows, cols, name));
}

// Up axis y: (x, y, z) -> (x, -z, y), +90 degrees about x. Up axis x: the cyclic (x, y, z) ->
// (y, z, x). Flip: a half turn about x, (x, y, z) -> (x, -y, -z). All proper rotations, so
// winding and normals stay valid.
void turn_up_point(char up, bool flip, const double in[3], double out[3]) {
  const double x = in[0], y = in[1], z = in[2];
  if (up == 'y') {
    out[0] = x;
    out[1] = -z;
    out[2] = y;
  } else if (up == 'x') {
    out[0] = y;
    out[1] = z;
    out[2] = x;
  } else {
    out[0] = x;
    out[1] = y;
    out[2] = z;
  }
  if (flip) {
    out[1] = -out[1];
    out[2] = -out[2];
  }
}

char fit_up_axis(const SceneNode &n) {
  if (n.fit_up_y || n.fit_up == "y")
    return 'y';
  return n.fit_up == "x" ? 'x' : 'z';
}

cvc::geometry turn_up(const cvc::geometry &raw, char up, bool flip) {
  cvc::geometry g;
  g.copy(raw, true);
  if ((up != 'x' && up != 'y') && !flip)
    return g;
  for (auto &p : g.points()) {
    const double in[3] = {p[0], p[1], p[2]};
    double o[3];
    turn_up_point(up, flip, in, o);
    p = {{o[0], o[1], o[2]}};
  }
  for (auto &v : g.normals()) {
    const double in[3] = {v[0], v[1], v[2]};
    double o[3];
    turn_up_point(up, flip, in, o);
    v = {{o[0], o[1], o[2]}};
  }
  return g;
}

SceneFit scene_fit(const cvc::geometry &raw, char up, bool flip, float height) {
  SceneFit f;
  f.up = up;
  f.flip = flip;
  double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
  for (const auto &p : raw.points()) {
    const double in[3] = {p[0], p[1], p[2]};
    double w[3];
    turn_up_point(up, flip, in, w);
    for (int k = 0; k < 3; ++k) {
      lo[k] = std::min(lo[k], w[k]);
      hi[k] = std::max(hi[k], w[k]);
    }
  }
  const double ext = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});
  f.scale = ext > 0 ? static_cast<double>(height) / ext : 1.0;
  f.cx = 0.5 * (lo[0] + hi[0]);
  f.cy = 0.5 * (lo[1] + hi[1]);
  f.z0 = lo[2];
  return f;
}

void apply_scene_fit(const SceneFit &fit, const cvc::geometry::points_t &points,
                     const cvc::geometry::normals_t &normals, std::vector<double> &xyz,
                     std::vector<double> &normal_xyz) {
  xyz.resize(points.size() * 3);
  for (std::size_t i = 0; i < points.size(); ++i) {
    const double in[3] = {points[i][0], points[i][1], points[i][2]};
    double w[3];
    turn_up_point(fit.up, fit.flip, in, w);
    xyz[3 * i] = (w[0] - fit.cx) * fit.scale;
    xyz[3 * i + 1] = (w[1] - fit.cy) * fit.scale;
    xyz[3 * i + 2] = (w[2] - fit.z0) * fit.scale;
  }
  normal_xyz.resize(normals.size() * 3);
  for (std::size_t i = 0; i < normals.size(); ++i) {
    const double in[3] = {normals[i][0], normals[i][1], normals[i][2]};
    turn_up_point(fit.up, fit.flip, in, &normal_xyz[3 * i]);
  }
}

cvc::geometry fit_to_ground(const cvc::geometry &raw, char up, bool flip, float height) {
  const auto &P = raw.points();
  const auto &N = raw.normals();
  const auto &C = raw.colors();
  const auto rot = [up, flip](double x, double y, double z, double o[3]) {
    const double in[3] = {x, y, z};
    turn_up_point(up, flip, in, o);
  };
  const SceneFit f = scene_fit(raw, up, flip, height);
  const double s = f.scale, cx = f.cx, cy = f.cy;
  cvc::geometry g;
  for (std::size_t i = 0; i < P.size(); ++i) {
    double w[3];
    rot(P[i][0], P[i][1], P[i][2], w);
    g.points().push_back({(w[0] - cx) * s, (w[1] - cy) * s, (w[2] - f.z0) * s});
    if (i < N.size()) {
      double nn[3];
      rot(N[i][0], N[i][1], N[i][2], nn); // a proper rotation preserves unit length
      g.normals().push_back({nn[0], nn[1], nn[2]});
    }
    if (i < C.size())
      g.colors().push_back(C[i]);
  }
  for (const auto &t : raw.tris())
    g.tris().push_back(t);
  return g;
}

cvc::geometry read_scene_mesh_file(cvc::app &ctx, const std::string &path, bool untrusted) {
  if (untrusted)
    if (std::optional<cvc::model> m = read_untrusted_model(ctx, path))
      return m->merged();
  return cvc::read_geometry(ctx, path);
}

bool read_scene_node_geometry(cvc::app &ctx, const SceneNode &n, cvc::geometry &geom,
                              std::shared_ptr<const cvc::height_field> &field,
                              std::vector<std::string> *warnings) {
  if (n.has_heightfield) {
    // A procedural displaced grid, no asset: the world's own height field, drawn as its mesh.
    try {
      ResolvedFile dem; // alive while the field is made (a fetched URI's temp file)
      // SH17d-6d under a process, a DEM's .npy is read there. Another generator would read its
      // file here (cvc::world terrain generators take a path): refused. With none, it is unread.
      const std::string &gen = n.heightfield.generator;
      const bool there = !n.process.empty() && !n.heightfield.file.empty() && gen == "dem";
      if (!n.process.empty() && !n.heightfield.file.empty() && !gen.empty() && gen != "dem")
        throw std::runtime_error("its '" + gen +
                                 "' generator's file is not read in its sandbox process (only "
                                 "the dem generator's .npy is)");
      if (!n.heightfield.file.empty()) {
        dem = resolve_to_file(ctx, n.heightfield.file, n.base_dir);
        if (!dem.ok)
          throw std::runtime_error("file " + dem.error);
      }
      std::shared_ptr<cvc::height_field> f =
          there ? make_height_field(ctx, n.heightfield,
                                    read_scene_source_dem(ctx, scene_source_origin(n),
                                                          "heightfield", n.heightfield.file, dem),
                                    n.heightfield.file)
                : make_height_field(ctx, n.heightfield, dem.path);
      geom = *f;
      field = f;
    } catch (const std::exception &e) {
      warn(warnings, "ari: scene node '" + n.id + "': heightfield: " + e.what());
      return false;
    }
  } else if (n.source_primitive == "plane") {
    geom = make_plane_geometry(n.plane_size); // a procedural ground quad — no asset
  } else if (n.source_primitive == "box") {
    geom = make_box_geometry(n.box_size);
  } else if (n.source_primitive == "sphere") {
    geom = make_sphere_geometry(n.sphere_radius);
  } else {
    if (n.source_file.empty()) {
      warn(warnings, "ari: scene node '" + n.id + "' (" + n.type +
                         ") has no source (a file/URI or a { plane } primitive)");
      return false;
    }
    ResolvedFile src = resolve_source(ctx, n, warnings);
    if (!src.ok)
      return false;
    try {
      geom = read_scene_source_mesh(ctx, n, "source", n.source_file, src);
    } catch (const std::exception &e) {
      warn(warnings, "ari: scene node '" + n.id + "': " + e.what());
      return false;
    }
  }
  if (n.has_fit) {
    // `fit:` — bake center/ground/scale (and optional Y-up→Z-up) into a LOADED mesh. A built-in
    // primitive is already canonically placed + sized (source.plane.size), and up:y would rotate
    // the ground quad into a vertical wall — so ignore fit on a primitive and say so.
    if (n.has_heightfield)
      warn(warnings, "ari: scene node '" + n.id +
                         "': `fit` is ignored on a heightfield (already centered on z=0; size it "
                         "via source.heightfield.size)");
    else if (n.source_primitive.empty())
      geom = fit_to_ground(geom, fit_up_axis(n), n.fit_flip, n.fit_height);
    else
      warn(warnings, "ari: scene node '" + n.id + "': `fit` is ignored on the built-in '" +
                         n.source_primitive +
                         "' primitive (already placed and sized; size it via source." +
                         n.source_primitive + ")");
  }
  return true;
}

bool read_scene_node_model(cvc::app &ctx, const SceneNode &n, cvc::model &model,
                           std::vector<std::string> *warnings) {
  if (n.source_file.empty() || !n.source_primitive.empty() || n.has_heightfield) {
    warn(warnings, "ari: scene node '" + n.id + "' draws no model file");
    return false;
  }
  ResolvedFile src = resolve_source(ctx, n, warnings);
  if (!src.ok)
    return false;
  try {
    model = read_scene_source_model(ctx, scene_source_origin(n), "source", n.source_file, src);
  } catch (const std::exception &e) {
    warn(warnings, "ari: scene node '" + n.id + "': " + e.what());
    return false;
  }
  return true;
}

void set_scene_source_route(cvc::app &app, const std::string &scope, SceneSourceRoute route) {
  scene_source_routes &r = app.slot<scene_source_routes>();
  std::lock_guard<std::mutex> l(r.m);
  if (route)
    r.routes[scope] = std::move(route);
  else
    r.routes.erase(scope);
}

void stamp_scene_process(Scene &scene, const std::string &scope) {
  const auto stamp = [&scope](auto &self, std::vector<SceneNode> &nodes) -> void {
    for (SceneNode &n : nodes) {
      n.process = scope;
      self(self, n.children);
    }
  };
  stamp(stamp, scene.nodes);
  for (SceneAsset &a : scene.assets) {
    a.source.process = scope;
    stamp(stamp, a.source.children);
  }
}

SceneSourceOrigin scene_source_origin(const SceneNode &n) {
  SceneSourceOrigin o;
  o.node = n.id;
  o.process = n.process;
  o.sandbox = n.sandbox;
  return o;
}

cvc::geometry read_scene_source_mesh(cvc::app &app, const SceneSourceOrigin &o,
                                     const std::string &key, const std::string &uri,
                                     const ResolvedFile &f) {
  // A built-in mesh (stanford.bunny) is made, not read: it has no file, and nothing to parse.
  if (o.process.empty() || sandbox_builtin_mesh(uri))
    return read_scene_mesh_file(app, f.path, o.sandbox != nullptr);
  const SceneSourceDecoded d = decode_in_process(app, o, key, "mesh", uri, f);
  if (!d.mesh)
    throw std::runtime_error("its sandbox process sent no mesh");
  return *d.mesh;
}

cvc::geometry read_scene_source_mesh(cvc::app &app, const SceneNode &n, const std::string &key,
                                     const std::string &uri, const ResolvedFile &f) {
  return read_scene_source_mesh(app, scene_source_origin(n), key, uri, f);
}

cvc::volume read_scene_source_volume(cvc::app &app, const SceneSourceOrigin &o,
                                     const std::string &key, const std::string &uri,
                                     const ResolvedFile &f) {
  if (o.process.empty())
    return cvc::volume(app, f.path); // reads on construct; throws on a bad file
  const SceneSourceDecoded d = decode_in_process(app, o, key, "volume", uri, f);
  if (!d.volume)
    throw std::runtime_error("its sandbox process sent no volume");
  return *d.volume;
}

cvc::volume read_scene_source_volume(cvc::app &app, const SceneNode &n, const std::string &key,
                                     const std::string &uri, const ResolvedFile &f) {
  return read_scene_source_volume(app, scene_source_origin(n), key, uri, f);
}

std::string molecule_surface_params_json(const MoleculeSurfaceParams &p) {
  return "{\"blobbiness\": " + number_text(p.blobbiness) +
         ", \"resolution\": " + number_text(p.resolution) +
         ", \"isovalue\": " + number_text(p.isovalue) +
         ", \"hydrogens\": " + (p.hydrogens ? "true" : "false") + "}";
}

MoleculeSurfaceParams molecule_surface_params_from_json(const std::string &json) {
  namespace pt = boost::property_tree;
  pt::ptree j;
  try {
    std::istringstream in(json.empty() ? std::string("{}") : json);
    pt::read_json(in, j);
  } catch (const std::exception &e) {
    throw std::runtime_error(std::string("a molecule surface's params are not a JSON object: ") +
                             e.what());
  }
  // A key given must be what it names: a number (or, for hydrogens, true or false).
  const auto number = [&j](const char *key, double otherwise) {
    const boost::optional<pt::ptree &> v = j.get_child_optional(key);
    if (!v)
      return otherwise;
    const boost::optional<double> x = v->get_value_optional<double>();
    if (!x)
      throw std::runtime_error(std::string("a molecule surface's ") + key + " '" + v->data() +
                               "' is not a number");
    return *x;
  };
  MoleculeSurfaceParams p;
  p.blobbiness = number("blobbiness", p.blobbiness);
  p.resolution = number("resolution", p.resolution);
  p.isovalue = number("isovalue", p.isovalue);
  if (const boost::optional<pt::ptree &> v = j.get_child_optional("hydrogens")) {
    const std::string h = v->data();
    if (h != "true" && h != "false" && h != "1" && h != "0")
      throw std::runtime_error("a molecule surface's hydrogens '" + h + "' is not true or false");
    p.hydrogens = h == "true" || h == "1";
  }
  if (!(p.resolution > 0.0) || !std::isfinite(p.resolution))
    throw std::runtime_error("a molecule surface's resolution must be positive");
  if (!std::isfinite(p.blobbiness) || !std::isfinite(p.isovalue))
    throw std::runtime_error("a molecule surface's blobbiness and isovalue must be numbers");
  return p;
}

cvc::geometry molecule_blur_surface(cvc::app &app, const cvc::mol::molecule &m,
                                    const MoleculeSurfaceParams &p) {
#ifdef CVC_ENABLE_MESHER
  cvc::mol::blur_params bp;
  bp.blobbiness = p.blobbiness;
  bp.resolution = p.resolution;
  const cvc::volume v = cvc::mol::blur(app, m, bp);
  cvc::geometry g = cvc::iso(v, p.isovalue);
  if (g.const_tris().empty()) {
    double peak = 0.0;
    for (std::uint64_t z = 0; z < v.ZDim(); ++z)
      for (std::uint64_t y = 0; y < v.YDim(); ++y)
        for (std::uint64_t x = 0; x < v.XDim(); ++x)
          peak = std::max(peak, v(x, y, z));
    const auto text = [](double x) {
      char b[32];
      std::snprintf(b, sizeof b, "%.6g", x);
      return std::string(b);
    };
    throw std::runtime_error("the molecule's surface at isovalue " + text(p.isovalue) +
                             " is empty: its density peaks at " + text(peak));
  }
  return g;
#else
  (void)app;
  (void)m;
  (void)p;
  throw std::runtime_error("this build has no isosurfacing (CVC_ENABLE_MESHER), so it can't make "
                           "a molecule's surface");
#endif
}

cvc::geometry molecule_surface_from_bytes(cvc::app &app, const std::string &name,
                                          const std::string &bytes,
                                          const MoleculeSurfaceParams &p) {
  cvc::mol::molecule_read_params rp;
  rp.hydrogens = p.hydrogens;
  const std::string ext = lower_ext(name);
  std::istringstream in(bytes);
  cvc::mol::molecule m;
  if (ext == ".pqr")
    m = cvc::mol::read_pqr(in, rp, name);
  else if (ext == ".cif" || ext == ".mmcif")
    m = cvc::mol::read_mmcif(in, rp, name);
  else if (ext == ".xyzr")
    m = cvc::mol::read_xyzr(in, name);
  else if (ext == ".pdb" || ext == ".ent" || ext == ".pdb1")
    m = cvc::mol::read_pdb(in, rp, name);
  else
    throw std::runtime_error("'" + name +
                             "' is not a molecule file a sandbox process reads (.pdb, .ent, "
                             ".pdb1, .cif, .mmcif, .pqr or .xyzr)");
  if (m.empty())
    throw std::runtime_error(name + " holds no atoms");
  return molecule_blur_surface(app, m, p);
}

cvc::geometry read_scene_source_molecule(cvc::app &app, const SceneSourceOrigin &o,
                                         const std::string &key, const std::string &uri,
                                         const ResolvedFile &f, const MoleculeSurfaceParams &p) {
  if (o.process.empty()) {
    cvc::mol::molecule_read_params rp;
    rp.hydrogens = p.hydrogens;
    return molecule_blur_surface(app, cvc::mol::read_molecule(app, f.path, rp), p);
  }
  const SceneSourceDecoded d =
      decode_in_process(app, o, key, "molecule_surface", uri, f, molecule_surface_params_json(p));
  if (!d.mesh)
    throw std::runtime_error("its sandbox process sent no mesh");
  return *d.mesh;
}

cvc::model scene_model_from_bytes(cvc::app &app, const std::string &name, const std::string &bytes,
                                  bool untrusted) {
  const std::string ext = lower_ext(name);
  if (ext != ".off" && cvc::can_read_model_from_memory(ext)) { // .off: libcvc's own reader
    cvc::model_read_options options;
    options.untrusted = untrusted;
    return cvc::read_model_from_memory(app, bytes.data(), bytes.size(), ext, options);
  }
  if (cvc::can_read_geometry_from_memory(app, name)) {
    cvc::model m;
    m.meshes.emplace_back();
    m.meshes.back().geom = cvc::read_geometry_from_memory(app, bytes.data(), bytes.size(), name);
    return m;
  }
  throw std::runtime_error("'" + name + "' is not a model a sandbox process reads");
}

cvc::model read_scene_source_model(cvc::app &app, const SceneSourceOrigin &o,
                                   const std::string &key, const std::string &uri,
                                   const ResolvedFile &f) {
  if (o.process.empty() || sandbox_builtin_mesh(uri)) {
    std::optional<cvc::model> untrusted;
    if (o.sandbox) // a sandboxed document's: a stranger's model
      untrusted = read_untrusted_model(app, f.path);
    return untrusted ? std::move(*untrusted) : cvc::read_model(app, f.path);
  }
  const SceneSourceDecoded d = decode_in_process(app, o, key, "model", uri, f);
  if (!d.model)
    throw std::runtime_error("its sandbox process sent no model");
  return *d.model;
}

cvc::volume dem_from_bytes(cvc::app &app, const std::string &name, const std::string &bytes) {
  int rows = 0, cols = 0;
  const std::vector<float> h = cvc::world::read_npy_bytes(
      reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size(), rows, cols, name);
  if (rows < 2 || cols < 2)
    throw std::runtime_error("a DEM needs at least 2 x 2 samples: " + name);
  for (const float v : h)
    if (!std::isfinite(v))
      throw std::runtime_error("a DEM's samples must be finite (no NaN no-data): " + name);
  return cvc::volume(app, reinterpret_cast<const unsigned char *>(h.data()),
                     cvc::dimension(cols, rows, 1), cvc::Float,
                     cvc::bounding_box(0, 0, 0, cols - 1, rows - 1, 0));
}

std::vector<float> dem_samples(const cvc::volume &dem, int &rows, int &cols) {
  if (dem.ZDim() != 1 || dem.voxelType() != cvc::Float || dem.XDim() < 2 || dem.YDim() < 2 ||
      dem.XDim() > 0x7fffffffu || dem.YDim() > 0x7fffffffu)
    throw std::runtime_error("a DEM of " + std::to_string(dem.XDim()) + " x " +
                             std::to_string(dem.YDim()) + " x " + std::to_string(dem.ZDim()) + " " +
                             dem.voxelTypeStr() + " samples, not a grid of floats");
  cols = static_cast<int>(dem.XDim());
  rows = static_cast<int>(dem.YDim());
  std::vector<float> samples(static_cast<std::size_t>(rows) * static_cast<std::size_t>(cols));
  std::memcpy(samples.data(), *dem, samples.size() * sizeof(float));
  return samples;
}

std::string contour_read_params_json(const cvc::contour_read_params &p) {
  namespace pt = boost::property_tree;
  pt::ptree j;
  for (const std::string &name : cvc::param_names<cvc::contour_read_params>()) {
    std::string text;
    cvc::param_get_text(p, name, text);
    j.put(pt::ptree::path_type(name, '\0'), text); // a name is one key, whatever it holds
  }
  std::ostringstream out;
  pt::write_json(out, j, false);
  return out.str();
}

cvc::contour_read_params contour_read_params_from_json(const std::string &json) {
  namespace pt = boost::property_tree;
  pt::ptree j;
  try {
    std::istringstream in(json.empty() ? std::string("{}") : json);
    pt::read_json(in, j);
  } catch (const std::exception &e) {
    throw std::runtime_error(std::string("contours' read params are not a JSON object: ") +
                             e.what());
  }
  std::map<std::string, std::string> values;
  for (const auto &[name, v] : j) {
    if (!v.empty())
      throw std::runtime_error("contours' read param '" + name + "' is not a value");
    values[name] = v.data();
  }
  const cvc::param_result<cvc::contour_read_params> r =
      cvc::params_from_strings<cvc::contour_read_params>(values);
  if (!r.ok())
    throw std::runtime_error("contours' read params: " + r.message());
  return r.value;
}

cvc::contour_stack read_scene_source_contours(cvc::app &app, const SceneSourceOrigin &o,
                                              const std::string &key, const std::string &uri,
                                              const ResolvedFile &f,
                                              const cvc::contour_read_params &p) {
  // A file in a package (cvcpkg://): its format's other files are the package's, not the files
  // beside its one copy in the data cache (scene_package_file writes only the file asked for).
  std::string package, inside;
  const bool packaged = scene_package_ref(uri, package, inside);
  const std::string main = std::filesystem::path(inside).lexically_normal().generic_string();
  std::vector<std::pair<std::string, DataBytes>> files; // a package's, by path in its archive
  if (packaged)
    files = package_files(app, package_node(app, package));
  if (o.process.empty()) {
    if (!packaged || !cvc::can_read_contours_from_memory(app, main))
      return cvc::read_contours(app, f.path, p);
    cvc::contour_files_in_memory in_memory;
    for (const auto &[name, bytes] : files)
      if (bytes)
        in_memory.emplace(name, *bytes);
    return cvc::read_contours_from_memory(app, in_memory, main, p);
  }
  // The files its format reads beside it (a Reconstruct series' sections): a package's from the
  // package, its sha256 checked as the file's was; else each fetched as `f` was, a sandboxed
  // document's in its own directory.
  std::vector<std::pair<std::string, std::shared_ptr<const std::string>>> beside;
  if (packaged) {
    std::vector<std::string> names;
    for (const auto &kv : files)
      names.push_back(kv.first);
    for (const std::string &path : cvc::contour_files_beside(app, main, names)) {
      const auto it = std::find_if(files.begin(), files.end(),
                                   [&path](const auto &kv) { return kv.first == path; });
      beside.emplace_back(std::filesystem::path(path).filename().string(), it->second);
    }
  } else {
    const std::string dir = std::filesystem::path(f.path).parent_path().generic_string();
    for (const std::string &path : cvc::contour_files_beside(app, f.path)) {
      const std::string name = std::filesystem::path(path).filename().string();
      const std::string why =
          o.sandbox ? sandbox_uri_refusal(*o.sandbox, name, dir) : std::string();
      if (!why.empty())
        throw std::runtime_error(why);
      beside.emplace_back(name, file_bytes(path));
    }
  }
  const SceneSourceDecoded d = decode_in_process(app, o, key, "contour_stack", uri, f,
                                                 contour_read_params_json(p), std::move(beside));
  if (!d.contours)
    throw std::runtime_error("its sandbox process sent no contours");
  return *d.contours;
}

cvc::volume read_scene_source_dem(cvc::app &app, const SceneSourceOrigin &o, const std::string &key,
                                  const std::string &uri, const ResolvedFile &f) {
  if (o.process.empty())
    return dem_from_bytes(app, f.path, *file_bytes(f.path));
  const SceneSourceDecoded d = decode_in_process(app, o, key, "dem", uri, f);
  if (!d.volume)
    throw std::runtime_error("its sandbox process sent no DEM");
  return *d.volume;
}

cvc::image read_scene_source_picture(cvc::app &app, const SceneNode &n, const std::string &key,
                                     const std::string &uri, const ResolvedFile &f) {
  if (n.process.empty())
    return cvc::read_image(app, f.path);
  const SceneSourceDecoded d =
      decode_in_process(app, scene_source_origin(n), key, "picture", uri, f);
  if (!d.picture)
    throw std::runtime_error("its sandbox process sent no picture");
  return *d.picture;
}

void multiply_matrix4(const double a[16], const double b[16], double out[16]) {
  double r[16];
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) {
      double s = 0.0;
      for (int k = 0; k < 4; ++k)
        s += a[i * 4 + k] * b[k * 4 + j];
      r[i * 4 + j] = s;
    }
  std::copy(r, r + 16, out);
}

void scene_node_local_matrix(const SceneNode &n, double out[16]) {
  for (int k = 0; k < 16; ++k)
    out[k] = (k % 5 == 0) ? 1.0 : 0.0;
  if (!n.has_transform)
    return;
  // Rz * Ry * Rx, as vtkTransform's RotateZ, RotateY, RotateX build it (pre-multiplied).
  constexpr double kDeg = 3.141592653589793 / 180.0;
  const auto rot = [](int axis, double rad, double m[16]) {
    for (int k = 0; k < 16; ++k)
      m[k] = (k % 5 == 0) ? 1.0 : 0.0;
    const double c = std::cos(rad), s = std::sin(rad);
    const int a = (axis + 1) % 3, b = (axis + 2) % 3;
    m[a * 4 + a] = c;
    m[a * 4 + b] = -s;
    m[b * 4 + a] = s;
    m[b * 4 + b] = c;
  };
  double rz[16], ry[16], rx[16], r[16];
  rot(2, n.rotation[2] * kDeg, rz);
  rot(1, n.rotation[1] * kDeg, ry);
  rot(0, n.rotation[0] * kDeg, rx);
  multiply_matrix4(rz, ry, r);
  multiply_matrix4(r, rx, r);
  // R S: scaled along the node's own axes, then turned (each column of the rotation scaled), as
  // the scene graph's setScale makes it.
  const double s[3] = {n.scale[0], n.scale[1], n.scale[2]};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      out[i * 4 + j] = r[i * 4 + j] * s[j];
  out[3] = n.position[0];
  out[7] = n.position[1];
  out[11] = n.position[2];
}

} // namespace ariadne
} // namespace cvc
