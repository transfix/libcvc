/*
  Copyright 2007-2011 The University of Texas at Austin

        Authors: Joe Rivera <transfix@ices.utexas.edu>
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// world_models.cpp — see world_models.h.

#include <algorithm>
#include <cmath>
#include <cvc/ariadne/data.h>
#include <cvc/core/app.h>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/ariadne/world_models.h>
#include <cvc/lod/select.h>
#include <cvc/model/model.h>
#include <cvc/model/model_file_io.h>
#include <cvc/world/model_assets.h>
#include <exception>
#include <filesystem>
#include <map>
#include <mutex>
#include <vtkMatrix4x4.h>

namespace cvc {
namespace gl {
namespace ariadne {
namespace {

// The app's loaded meshes, keyed by LOD 0's path; held weakly, so a mesh lives as long as its
// instances do.
struct mesh_cache {
  static constexpr const char *app_slot = "cvc.gl.ariadne.model_meshes";
  std::mutex m;
  std::map<std::string, std::weak_ptr<model_mesh>> by_file;
};

// The asset's files: its own directory when its LOD 0 is there, else the catalog's entry's.
cvc::world::model_asset located(cvc::app &app, const cvc::world::model_asset &a) {
  std::error_code ec;
  if (!a.dir.empty() && std::filesystem::is_regular_file(a.path(0), ec))
    return a;
  cvc::world::model_asset found;
  if (cvc::world::model_catalog_of(app).find(a.name, found))
    return found;
  return a;
}

// After the rung's geometry is set (setRungStyle's order): a textured rung samples its texture, a
// far rung (bake_lods' vertex-coloured one) its per-vertex colours.
void style_model(GeometryNode &g, bool soft) {
  g.setUseSingleColor(false);
  g.setAmbient(soft ? 0.32 : 0.4);
  g.setDiffuse(soft ? 0.78 : 0.85);
  g.setSpecular(0.04);
}

} // namespace

cvc::geometry model_frame_to_world(cvc::geometry g) {
  for (auto &p : g.points()) {
    const double in[3] = {p[0], p[1], p[2]};
    double out[3];
    cvc::world::model_to_world(in, out);
    p[0] = out[0];
    p[1] = out[1];
    p[2] = out[2];
  }
  if (g.const_normals().size() == g.const_points().size())
    for (auto &n : g.normals()) {
      const double in[3] = {n[0], n[1], n[2]};
      double out[3];
      cvc::world::model_to_world(in, out);
      n[0] = out[0];
      n[1] = out[1];
      n[2] = out[2];
    }
  return g;
}

std::shared_ptr<model_mesh> load_model_mesh(cvc::app &app, const cvc::world::model_asset &asset,
                                            std::string *error) {
  const cvc::world::model_asset a = located(app, asset);
  // A fetched asset's files are in its dataset's store node; an installed one's on disk.
  const bool fetched = !a.data_node.empty();
  const std::string key =
      fetched && !a.lods.empty() ? a.data_node + "/" + a.lods[0].file : a.path(0);
  auto read_rung = [&](std::size_t k) {
    if (!fetched)
      return cvc::read_model(app, a.path(int(k)));
    const cvc::ariadne::DataBytes bytes = cvc::ariadne::data_file(app, a.data_node, a.lods[k].file);
    if (!bytes)
      throw std::runtime_error("not in its package");
    return cvc::read_model_from_memory(app, bytes->data(), bytes->size(),
                                       std::filesystem::path(a.lods[k].file).extension().string());
  };
  if (key.empty()) {
    if (error)
      *error = "model '" + a.name + "' has no LODs";
    return nullptr;
  }
  mesh_cache &cache = app.slot<mesh_cache>();
  {
    std::lock_guard<std::mutex> g(cache.m);
    if (auto hit = cache.by_file[key].lock())
      return hit;
  }
  auto mesh = std::make_shared<model_mesh>();
  mesh->name = a.name;
  for (std::size_t k = 0; k < a.lods.size(); ++k) {
    try {
      cvc::model m = read_rung(k);
      cvc::geometry geo = model_frame_to_world(m.merged());
      if (geo.num_tris() == 0)
        throw std::runtime_error("it has no triangles");
      if (geo.const_normals().size() != geo.const_points().size())
        geo.compute_normals();
      cvc::image tex;
      for (const auto &mat : m.materials)
        if (mat.has_base_color_texture()) {
          tex = mat.base_color_texture;
          break;
        }
      mesh->pyr.rungs.push_back(std::move(geo));
      // The sidecar's errors as they are: a package without the full model (a web one) starts its
      // ladder at a coarser rung, whose error is not 0.
      mesh->pyr.world_error_m.push_back(a.lods[k].world_error_m);
      mesh->textures.push_back(std::move(tex));
    } catch (const std::exception &e) {
      if (k == 0) {
        if (error)
          *error = "model '" + a.name + "': " + key + ": " + e.what();
        return nullptr;
      }
      break; // the ladder ends at the last rung that reads
    }
  }
  std::lock_guard<std::mutex> g(cache.m);
  std::weak_ptr<model_mesh> &slot = cache.by_file[key];
  if (auto raced = slot.lock()) // another job read it meanwhile: share that one
    return raced;
  slot = mesh;
  return mesh;
}

void model_instance_matrix(const cvc::world::generated_world::model_instance &m, double out[16]) {
  const double c = std::cos(m.yaw) * m.scale, s = std::sin(m.yaw) * m.scale;
  const double M[16] = {c, -s, 0, m.x, s, c, 0, m.y, 0, 0, m.scale, m.z, 0, 0, 0, 1};
  for (int i = 0; i < 16; ++i)
    out[i] = M[i];
}

namespace {

// a = a * b, row-major 4x4.
void mul_into(double a[16], const double b[16]) {
  double out[16];
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c)
      out[4 * r + c] = a[4 * r] * b[c] + a[4 * r + 1] * b[4 + c] + a[4 * r + 2] * b[8 + c] +
                       a[4 * r + 3] * b[12 + c];
  std::copy(out, out + 16, a);
}

// The world matrix of `n`, row-major: its local transforms up to the root, composed (what a
// GraphicsNode keeps as its world matrix).
void world_matrix_of(const GraphicsNode &n, double out[16]) {
  const double I[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  std::copy(I, I + 16, out);
  for (const GraphicsNode *p = &n; p; p = p->getParentNode()) {
    const vtkMatrix4x4 *t = p->getTransform();
    if (!t)
      continue;
    double T[16];
    for (int r = 0; r < 4; ++r)
      for (int c = 0; c < 4; ++c)
        T[4 * r + c] = t->GetElement(r, c);
    mul_into(T, out); // T * (what is below it)
    std::copy(T, T + 16, out);
  }
}

// `g` posed by the row-major `m` (a model instance's: a uniform scale, a yaw, a translation): its
// points moved, its normals turned (and kept unit).
void pose_geometry(cvc::geometry &g, const double m[16]) {
  for (auto &p : g.points()) {
    const double x = p[0], y = p[1], z = p[2];
    p[0] = m[0] * x + m[1] * y + m[2] * z + m[3];
    p[1] = m[4] * x + m[5] * y + m[6] * z + m[7];
    p[2] = m[8] * x + m[9] * y + m[10] * z + m[11];
  }
  if (g.const_normals().empty())
    return;
  for (auto &n : g.normals()) {
    const double x = n[0], y = n[1], z = n[2];
    double a = m[0] * x + m[1] * y + m[2] * z, b = m[4] * x + m[5] * y + m[6] * z,
           c = m[8] * x + m[9] * y + m[10] * z;
    const double len = std::sqrt(a * a + b * b + c * c);
    if (len > 0.0) {
      a /= len;
      b /= len;
      c /= len;
    }
    n[0] = a;
    n[1] = b;
    n[2] = c;
  }
}

} // namespace

model_batch::model_batch(GraphicsNode &parent, const std::string &name,
                         std::shared_ptr<model_mesh> mesh, bool soft)
    : _name(name), _mesh(std::move(mesh)), _soft(soft) {
  auto g = parent.createChild(name);
  g->setVisible(false);
  _group = g;
  const std::size_t n = _mesh ? _mesh->pyr.rungs.size() : 0;
  _rungs.resize(n);
  _dirty.assign(n, 0);
  if (n > 0) { // rung 0's extent: what each copy's distance is measured to, as a ladder's is
    const auto &pts = _mesh->pyr.rungs[0].const_points();
    for (std::size_t i = 0; i < pts.size(); ++i)
      for (int a = 0; a < 3; ++a) {
        if (i == 0 || pts[i][a] < _box[a])
          _box[a] = pts[i][a];
        if (i == 0 || pts[i][a] > _box[3 + a])
          _box[3 + a] = pts[i][a];
      }
  }
}

model_batch::~model_batch() = default;

void model_batch::add(const cvc::world::generated_world::model_instance &m) {
  if (_rungs.empty())
    return;
  copy c;
  model_instance_matrix(m, c.matrix);
  c.errors = _mesh->pyr.world_error_m;
  c.errors.resize(_rungs.size(), 0.0);
  for (double &e : c.errors)
    e *= m.scale; // a larger copy's error is larger by its scale
  _copies.push_back(std::move(c));
  _dirty[0] = 1;
}

int model_batch::select(const cvc::lod::view_params &view) {
  auto group = _group.lock();
  if (!group || _rungs.empty())
    return 0;
  double W[16];
  world_matrix_of(*group, W);
  const int n = static_cast<int>(_rungs.size());
  int changes = 0;
  for (copy &c : _copies) {
    // Its rung 0's extent in the world, as LodGraphicsNode::select measures its own: the eight
    // corners posed, an axis-aligned box around them, its centre and half diagonal.
    double M[16];
    std::copy(W, W + 16, M);
    mul_into(M, c.matrix);
    double mn[3] = {0, 0, 0}, mx[3] = {0, 0, 0};
    for (int ci = 0; ci < 8; ++ci) {
      const double in[3] = {_box[(ci & 1) ? 3 : 0], _box[((ci >> 1) & 1) ? 4 : 1],
                            _box[((ci >> 2) & 1) ? 5 : 2]};
      for (int a = 0; a < 3; ++a) {
        const double o =
            M[4 * a] * in[0] + M[4 * a + 1] * in[1] + M[4 * a + 2] * in[2] + M[4 * a + 3];
        if (ci == 0 || o < mn[a])
          mn[a] = o;
        if (ci == 0 || o > mx[a])
          mx[a] = o;
      }
    }
    const double centre[3] = {0.5 * (mn[0] + mx[0]), 0.5 * (mn[1] + mx[1]), 0.5 * (mn[2] + mx[2])};
    const double dx = mx[0] - mn[0], dy = mx[1] - mn[1], dz = mx[2] - mn[2];
    const double radius = 0.5 * std::sqrt(dx * dx + dy * dy + dz * dz);
    const double dist = cvc::lod::bound_distance_m(centre, radius, view);
    const int was = std::max(c.current, 0);
    c.current = cvc::lod::select_rung(dist, c.errors.data(), n, c.current, view);
    const int now = std::max(c.current, 0);
    if (now != was) {
      _dirty[static_cast<std::size_t>(was)] = 1;
      _dirty[static_cast<std::size_t>(now)] = 1;
      ++changes;
    }
  }
  settle();
  return changes;
}

int model_batch::settle() {
  int made = 0;
  for (std::size_t k = 0; k < _dirty.size(); ++k)
    if (_dirty[k]) {
      _dirty[k] = 0;
      make_rung(static_cast<int>(k));
      ++made;
    }
  return made;
}

void model_batch::make_rung(int k) {
  auto group = _group.lock();
  if (!group)
    return;
  const std::size_t kk = static_cast<std::size_t>(k);
  const cvc::geometry &src = _mesh->pyr.rungs[kk];
  std::size_t count = 0;
  for (const copy &c : _copies)
    count += std::max(c.current, 0) == k ? 1 : 0;
  std::shared_ptr<GeometryNode> node = _rungs[kk].lock();
  if (count == 0) { // no copy draws at it: no node (an empty mesh is a prop to walk all the same)
    if (node)
      group->removeGraphicsChild(node);
    _rungs[kk].reset();
    return;
  }
  cvc::geometry merged;
  merged.points().reserve(count * src.const_points().size());
  merged.tris().reserve(count * src.const_tris().size());
  for (const copy &c : _copies) {
    if (std::max(c.current, 0) != k)
      continue;
    cvc::geometry g = src; // the rung's arrays, shared until posed
    pose_geometry(g, c.matrix);
    merged.merge(g);
  }
  if (!node) {
    node = group->addGraphicsChild<GeometryNode>(_name + "_lod" + std::to_string(k));
    node->setGeometry(merged);
    style_model(*node, _soft);
    if (!_mesh->textures[kk].empty()) {
      node->setUseSingleColor(false);
      node->setTexture(_mesh->textures[kk], false);
    }
    _rungs[kk] = node;
    return;
  }
  node->setGeometry(merged);
  style_model(*node, _soft); // after setGeometry, as a ladder's rung style is
}

std::shared_ptr<GraphicsNode> model_batch::group() const { return _group.lock(); }

int model_batch::rung_of(std::size_t i) const {
  return i < _copies.size() ? std::max(_copies[i].current, 0) : -1;
}

std::shared_ptr<GeometryNode> model_batch::rung_node(int k) const {
  return k >= 0 && std::size_t(k) < _rungs.size() ? _rungs[std::size_t(k)].lock() : nullptr;
}

} // namespace ariadne
} // namespace gl
} // namespace cvc
