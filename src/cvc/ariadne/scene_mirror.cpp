/*
  Copyright 2026 The University of Texas at Austin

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

// scene_mirror.cpp -- the retained neutral node tree (scene_mirror.h).

#include <algorithm>
#include <cmath>
#include <cvc/ariadne/scene_mirror.h>
#include <cvc/geometry/geometry.h>
#include <limits>
#include <unordered_map>
#include <utility>

namespace cvc {
namespace ariadne {

const char *mirror_kind_name(mirror_kind k) {
  switch (k) {
  case mirror_kind::group:
    return "group";
  case mirror_kind::mesh:
    return "mesh";
  case mirror_kind::instances:
    return "instances";
  case mirror_kind::lines:
    return "lines";
  case mirror_kind::points:
    return "points";
  }
  return "?";
}

std::array<double, 16> mirror_identity() {
  return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
}

std::array<double, 16> mirror_multiply(const std::array<double, 16> &a,
                                       const std::array<double, 16> &b) {
  std::array<double, 16> o{};
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c) {
      double s = 0.0;
      for (int k = 0; k < 4; ++k)
        s += a[4 * r + k] * b[4 * k + c];
      o[4 * r + c] = s;
    }
  return o;
}

std::array<double, 16> mirror_trs(const float position[3], const float rotation_deg[3],
                                  const float scale[3]) {
  // R = Rz(rz) Ry(ry) Rx(rx) on column vectors (ARIADNE_SPEC.md 9.2), then S along the node's own
  // axes: M = T R S.
  constexpr double kDeg = 3.14159265358979323846 / 180.0;
  const double cx = std::cos(rotation_deg[0] * kDeg), sx = std::sin(rotation_deg[0] * kDeg);
  const double cy = std::cos(rotation_deg[1] * kDeg), sy = std::sin(rotation_deg[1] * kDeg);
  const double cz = std::cos(rotation_deg[2] * kDeg), sz = std::sin(rotation_deg[2] * kDeg);
  const double R[3][3] = {{cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx},
                          {sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx},
                          {-sy, cy * sx, cy * cx}};
  std::array<double, 16> m = mirror_identity();
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c)
      m[4 * r + c] = R[r][c] * scale[c];
    m[4 * r + 3] = position[r];
  }
  return m;
}

std::array<double, 16> mirror_yaw_pose(double x, double y, double z, double heading, double scale) {
  const double c = std::cos(heading) * scale, s = std::sin(heading) * scale;
  return {c, -s, 0.0, x, s, c, 0.0, y, 0.0, 0.0, scale, z, 0.0, 0.0, 0.0, 1.0};
}

std::array<double, 16> mirror_quat_pose(const std::array<double, 3> &p,
                                        const std::array<double, 4> &q) {
  const double w = q[0], x = q[1], y = q[2], z = q[3];
  return {1 - 2 * (y * y + z * z),
          2 * (x * y - w * z),
          2 * (x * z + w * y),
          p[0],
          2 * (x * y + w * z),
          1 - 2 * (x * x + z * z),
          2 * (y * z - w * x),
          p[1],
          2 * (x * z - w * y),
          2 * (y * z + w * x),
          1 - 2 * (x * x + y * y),
          p[2],
          0.0,
          0.0,
          0.0,
          1.0};
}

mirror_material mirror_material_of(const SceneNode &n) {
  // As cvcGL's GeometryNode starts (its colour, VTK's ambient 0 and diffuse 1, specular 0.3 at 20,
  // each vertex's own colour where the mesh has them) and then apply_node_material.
  mirror_material m;
  m.color = {0.8f, 0.8f, 0.9f};
  m.ambient = 0.0f;
  m.diffuse = 1.0f;
  m.specular = 0.3f;
  m.specular_power = 20.0f;
  m.vertex_colors = true;
  if (n.has_material) {
    m.vertex_colors = !n.use_single_color;
    m.color = {n.color[0], n.color[1], n.color[2]};
    if (n.has_pbr) {
      m.pbr = true;
      m.metallic = n.pbr_metallic;
      m.roughness = n.pbr_roughness;
      m.emissive = {n.pbr_emissive[0], n.pbr_emissive[1], n.pbr_emissive[2]};
      m.coat = n.pbr_coat;
      m.coat_roughness = n.pbr_coat_roughness;
    } else {
      m.ambient = n.ambient;
      m.diffuse = n.diffuse;
      if (n.has_specular) {
        m.specular = n.specular;
        m.specular_power = n.specular_power;
      }
    }
    if (n.has_opacity)
      m.opacity = std::clamp(n.opacity, 0.0f, 1.0f);
  }
  m.opaque = n.material_opaque;
  if (n.has_casts_shadow)
    m.casts_shadow = n.casts_shadow;
  m.texture = n.material_texture;
  if (n.shader.present)
    m.shader = n.shader.preset;
  return m;
}

struct SceneMirror::impl {
  std::unordered_map<mirror_id, mirror_node> nodes;
  std::vector<mirror_id> roots;
  std::vector<mirror_id> order; // every node, in the order added (find's)
  mirror_id next = 1;
  std::uint64_t rev = 0;
  // Removed since the last drain: (id, name), children before parents.
  std::vector<std::pair<mirror_id, std::string>> removed;
  Scene stage;
  bool stage_dirty = false;
  std::map<std::string, camera_view> cameras;
  std::vector<std::string> cameras_dirty;

  void erase_subtree(mirror_id id) {
    auto it = nodes.find(id);
    if (it == nodes.end())
      return;
    const std::vector<mirror_id> kids = it->second.children;
    for (mirror_id c : kids)
      erase_subtree(c);
    it = nodes.find(id);
    removed.emplace_back(id, it->second.name);
    nodes.erase(it);
  }
};

SceneMirror::SceneMirror() : _impl(std::make_unique<impl>()) {}
SceneMirror::~SceneMirror() = default;

mirror_id SceneMirror::add(mirror_id parent, const std::string &name, mirror_kind kind,
                           const std::string &type) {
  impl &m = *_impl;
  if (parent && !m.nodes.count(parent))
    parent = 0;
  const mirror_id id = m.next++;
  mirror_node &n = m.nodes[id];
  n.id = id;
  n.parent = parent;
  n.name = name;
  n.type = type;
  n.kind = kind;
  n.dirty = mirror_dirty::all;
  if (parent)
    m.nodes[parent].children.push_back(id);
  else
    m.roots.push_back(id);
  m.order.push_back(id);
  ++m.rev;
  return id;
}

void SceneMirror::remove(mirror_id id) {
  impl &m = *_impl;
  const auto it = m.nodes.find(id);
  if (it == m.nodes.end())
    return;
  const mirror_id parent = it->second.parent;
  if (parent) {
    if (const auto p = m.nodes.find(parent); p != m.nodes.end()) {
      auto &c = p->second.children;
      c.erase(std::remove(c.begin(), c.end(), id), c.end());
    }
  } else {
    m.roots.erase(std::remove(m.roots.begin(), m.roots.end(), id), m.roots.end());
  }
  m.erase_subtree(id);
  m.order.erase(std::remove_if(m.order.begin(), m.order.end(),
                               [&m](mirror_id k) { return !m.nodes.count(k); }),
                m.order.end());
  ++m.rev;
}

void SceneMirror::clear() {
  impl &m = *_impl;
  const std::vector<mirror_id> roots = m.roots;
  for (mirror_id r : roots)
    remove(r);
  m.stage = Scene{};
  m.stage_dirty = false;
  m.cameras.clear();
  m.cameras_dirty.clear();
  ++m.rev;
}

const mirror_node *SceneMirror::node(mirror_id id) const {
  const auto it = _impl->nodes.find(id);
  return it == _impl->nodes.end() ? nullptr : &it->second;
}

mirror_node *SceneMirror::edit(mirror_id id, std::uint32_t what) {
  const auto it = _impl->nodes.find(id);
  if (it == _impl->nodes.end())
    return nullptr;
  if (what) {
    it->second.dirty |= what;
    ++_impl->rev;
  }
  return &it->second;
}

mirror_id SceneMirror::find(const std::string &name) const {
  for (mirror_id id : _impl->order)
    if (const auto it = _impl->nodes.find(id); it != _impl->nodes.end() && it->second.name == name)
      return id;
  return 0;
}

const std::vector<mirror_id> &SceneMirror::roots() const { return _impl->roots; }
std::size_t SceneMirror::size() const { return _impl->nodes.size(); }

void SceneMirror::set_local(mirror_id id, const std::array<double, 16> &m) {
  const mirror_node *n = node(id);
  if (n && n->local != m)
    edit(id, mirror_dirty::transform)->local = m;
}

void SceneMirror::set_visible(mirror_id id, bool on) {
  const mirror_node *n = node(id);
  if (n && n->visible != on)
    edit(id, mirror_dirty::visible)->visible = on;
}

void SceneMirror::set_material(mirror_id id, const mirror_material &m) {
  const mirror_node *n = node(id);
  if (n && !(n->material == m))
    edit(id, mirror_dirty::material)->material = m;
}

void SceneMirror::set_tags(mirror_id id, const std::vector<std::string> &tags) {
  const mirror_node *n = node(id);
  if (n && n->tags != tags)
    edit(id, mirror_dirty::tags)->tags = tags;
}

std::array<double, 16> SceneMirror::world(mirror_id id) const {
  std::vector<const mirror_node *> chain;
  for (const mirror_node *n = node(id); n; n = n->parent ? node(n->parent) : nullptr)
    chain.push_back(n);
  std::array<double, 16> w = mirror_identity();
  for (auto it = chain.rbegin(); it != chain.rend(); ++it)
    w = mirror_multiply(w, (*it)->local);
  return w;
}

bool SceneMirror::shown(mirror_id id) const {
  for (const mirror_node *n = node(id); n; n = n->parent ? node(n->parent) : nullptr)
    if (!n->visible)
      return false;
  return node(id) != nullptr;
}

bool SceneMirror::bounds(double out[6]) const {
  double b[6] = {std::numeric_limits<double>::max(),    std::numeric_limits<double>::max(),
                 std::numeric_limits<double>::max(),    std::numeric_limits<double>::lowest(),
                 std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest()};
  bool any = false;
  const auto take = [&](const std::array<double, 16> &w, double x, double y, double z) {
    const double p[3] = {w[0] * x + w[1] * y + w[2] * z + w[3],
                         w[4] * x + w[5] * y + w[6] * z + w[7],
                         w[8] * x + w[9] * y + w[10] * z + w[11]};
    for (int k = 0; k < 3; ++k) {
      b[k] = std::min(b[k], p[k]);
      b[k + 3] = std::max(b[k + 3], p[k]);
    }
    any = true;
  };
  for (const auto &[id, n] : _impl->nodes) {
    if (n.kind == mirror_kind::group || !shown(id))
      continue;
    const std::array<double, 16> w = world(id);
    switch (n.kind) {
    case mirror_kind::mesh:
      if (n.mesh.geometry && !n.mesh.geometry->const_points().empty()) {
        const cvc::bounding_box e = n.mesh.geometry->extents();
        for (int c = 0; c < 8; ++c)
          take(w, c & 1 ? e.maxx : e.minx, c & 2 ? e.maxy : e.miny, c & 4 ? e.maxz : e.minz);
      }
      break;
    case mirror_kind::instances:
      for (std::size_t i = 0; i < n.instances.count && 16 * i + 15 < n.instances.poses.size(); ++i)
        take(w, n.instances.poses[16 * i + 3], n.instances.poses[16 * i + 7],
             n.instances.poses[16 * i + 11]);
      break;
    case mirror_kind::lines:
      for (std::size_t i = 0; i + 2 < n.lines.points.size(); i += 3)
        take(w, n.lines.points[i], n.lines.points[i + 1], n.lines.points[i + 2]);
      break;
    case mirror_kind::points:
      for (std::size_t i = 0; i + 2 < n.points.points.size(); i += 3)
        take(w, n.points.points[i], n.points.points[i + 1], n.points.points[i + 2]);
      break;
    case mirror_kind::group:
      break;
    }
  }
  if (any)
    std::copy(b, b + 6, out);
  return any;
}

void SceneMirror::set_stage(const Scene &scene) {
  Scene s = scene;
  s.nodes.clear();
  _impl->stage = std::move(s);
  _impl->stage_dirty = true;
  ++_impl->rev;
}

const Scene &SceneMirror::stage() const { return _impl->stage; }

void SceneMirror::set_camera(const std::string &viewer, const camera_view &view) {
  impl &m = *_impl;
  const auto it = m.cameras.find(viewer);
  const auto same = [](const camera_view &a, const camera_view &b) {
    return std::equal(a.eye, a.eye + 3, b.eye) && std::equal(a.focal, a.focal + 3, b.focal) &&
           std::equal(a.up, a.up + 3, b.up) && a.mode == b.mode && a.fov == b.fov &&
           a.parallel == b.parallel && a.parallel_scale == b.parallel_scale &&
           a.clip_near == b.clip_near && a.clip_far == b.clip_far;
  };
  if (it != m.cameras.end() && same(it->second, view))
    return;
  m.cameras[viewer] = view;
  if (std::find(m.cameras_dirty.begin(), m.cameras_dirty.end(), viewer) == m.cameras_dirty.end())
    m.cameras_dirty.push_back(viewer);
  ++m.rev;
}

const std::map<std::string, camera_view> &SceneMirror::cameras() const { return _impl->cameras; }

void SceneMirror::drain(visitor &v) {
  impl &m = *_impl;
  if (m.stage_dirty) {
    m.stage_dirty = false;
    v.stage(m.stage);
  }
  std::vector<std::pair<mirror_id, std::string>> removed;
  removed.swap(m.removed);
  for (const auto &[id, name] : removed)
    v.removed(id, name);
  // Parents before children: a walk from the roots.
  std::vector<mirror_id> stack(m.roots.rbegin(), m.roots.rend());
  while (!stack.empty()) {
    const mirror_id id = stack.back();
    stack.pop_back();
    const auto it = m.nodes.find(id);
    if (it == m.nodes.end())
      continue;
    mirror_node &n = it->second;
    if (n.dirty) {
      const std::uint32_t what = n.dirty;
      n.dirty = 0;
      v.changed(n, what);
    }
    for (auto c = n.children.rbegin(); c != n.children.rend(); ++c)
      stack.push_back(*c);
  }
  std::vector<std::string> cams;
  cams.swap(m.cameras_dirty);
  for (const std::string &viewer : cams)
    if (const auto it = m.cameras.find(viewer); it != m.cameras.end())
      v.camera({viewer, it->second});
}

std::uint64_t SceneMirror::revision() const { return _impl->rev; }

SceneMirror::stats SceneMirror::count() const {
  stats s;
  for (const auto &[id, n] : _impl->nodes) {
    ++s.nodes;
    switch (n.kind) {
    case mirror_kind::group:
      ++s.groups;
      break;
    case mirror_kind::mesh:
      ++s.meshes;
      if (n.mesh.geometry)
        s.triangles += n.mesh.geometry->num_tris() + 2 * n.mesh.geometry->num_quads();
      break;
    case mirror_kind::instances:
      ++s.instance_nodes;
      s.instances += n.instances.count;
      break;
    case mirror_kind::lines:
      ++s.lines;
      s.line_segments += n.lines.segments.size() / 2;
      break;
    case mirror_kind::points:
      ++s.points;
      s.markers += n.points.points.size() / 3;
      break;
    }
  }
  return s;
}

void SceneMirror::for_each(const std::function<void(const mirror_node &)> &fn) const {
  std::vector<mirror_id> stack(_impl->roots.rbegin(), _impl->roots.rend());
  while (!stack.empty()) {
    const mirror_id id = stack.back();
    stack.pop_back();
    const auto it = _impl->nodes.find(id);
    if (it == _impl->nodes.end())
      continue;
    fn(it->second);
    for (auto c = it->second.children.rbegin(); c != it->second.children.rend(); ++c)
      stack.push_back(*c);
  }
}

} // namespace ariadne
} // namespace cvc
