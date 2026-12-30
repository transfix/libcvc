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

// mirror_scene_adapter.cpp -- the SceneAdapter that keeps a SceneMirror (mirror_scene_adapter.h).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cvc/ariadne/bind.h>
#include <cvc/ariadne/camera_rig.h>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/mirror_scene_adapter.h>
#include <cvc/ariadne/scene_generated_world.h> // dataset_world: a data node's items
#include <cvc/ariadne/scene_geometry.h>
#include <cvc/ariadne/scene_world.h>
#include <cvc/core/app.h>
#include <cvc/core/world_clock.h>
#include <cvc/geometry/geometry.h>
#include <cvc/physics/pose_binding.h>
#include <cvc/state/state.h>
#include <cvc/state/state_object.h>
#include <cvc/world/surface.h>
#include <cvc/world/world_geometry.h>
#include <map>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace cvc {
namespace ariadne {

namespace {

void warn(std::vector<std::string> *w, const std::string &m) {
  if (w)
    w->push_back(m);
}

// Numbers joined by commas (a node's pose keys, §9.2); false on anything else.
bool comma_numbers(const std::string &s, std::vector<double> &out) {
  out.clear();
  std::stringstream in(s);
  std::string part;
  while (std::getline(in, part, ',')) {
    try {
      std::size_t used = 0;
      const double d = std::stod(part, &used);
      if (part.find_first_not_of(" \t", used) != std::string::npos || !std::isfinite(d))
        return false;
      out.push_back(d);
    } catch (const std::exception &) {
      return false;
    }
  }
  return !out.empty();
}

// The inverse of a row-major affine matrix (its last row 0 0 0 1).
std::array<double, 16> affine_inverse(const std::array<double, 16> &m) {
  const double a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9],
               i = m[10];
  const double A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
  const double det = a * A + b * B + c * C;
  if (std::fabs(det) < 1e-300)
    return mirror_identity();
  const double s = 1.0 / det;
  const double r[9] = {A * s, -(b * i - c * h) * s, (b * f - c * e) * s,
                       B * s, (a * i - c * g) * s,  -(a * f - c * d) * s,
                       C * s, -(a * h - b * g) * s, (a * e - b * d) * s};
  std::array<double, 16> o = mirror_identity();
  for (int row = 0; row < 3; ++row) {
    for (int col = 0; col < 3; ++col)
      o[4 * row + col] = r[3 * row + col];
    o[4 * row + 3] = -(r[3 * row] * m[3] + r[3 * row + 1] * m[7] + r[3 * row + 2] * m[11]);
  }
  return o;
}

// A node subtree's keys (§9.1): every change under <scope>.graphics.root, by its path below it,
// for the owner's thread to apply on its next tick.
class node_keys : public cvc::state_object<node_keys> {
public:
  node_keys(cvc::app &app, const std::string &path, std::function<void(const std::string &)> on)
      : cvc::state_object<node_keys>(app, path), on_(std::move(on)) {
    this->setInstanceThreading(false); // on the writer's thread: it only queues
  }

protected:
  void handleStateChanged(const std::string &child) override {
    if (on_)
      on_(child);
  }

private:
  std::function<void(const std::string &)> on_;
};

} // namespace

struct MirrorSceneAdapter::impl {
  cvc::app &app;
  SceneMirror mirror;
  std::map<std::string, mirror_realizer> types;
  double fixed_dt = -1.0;
  std::string prefix, root_path;
  const Scene *scene = nullptr; // during realize()
  std::unique_ptr<SceneWorld> world;
  std::unique_ptr<SceneClockDriver> clock;
  std::unique_ptr<physics::pose_binding> poses;
  std::vector<std::shared_ptr<mirror_driver>> drivers;
  std::vector<std::string> viewers{"main"};
  std::map<std::string, std::unique_ptr<CameraRig>> rigs;
  std::map<std::string, double> aspects;
  std::vector<SceneVisibilityBinding> visibility;
  std::unordered_map<std::string, mirror_id> by_path; // "children.a.children.b" -> its node
  std::unique_ptr<node_keys> keys;
  std::mutex queue_m;
  std::vector<std::string> queued; // changed keys below root_path
  long frame = 0;
  std::chrono::steady_clock::time_point last{};
  bool main_shown = true;
  bool realized = false;

  explicit impl(cvc::app &a) : app(a) {}

  // A mirror node's place in the world, posed by its body.
  struct body_target : physics::pose_binding::target {
    SceneMirror *mirror = nullptr;
    mirror_id id = 0;
    bool expired() const override { return !mirror->node(id); }
    void pose(const double w[16]) override {
      const mirror_node *n = mirror->node(id);
      if (!n)
        return;
      std::array<double, 16> world;
      std::copy(w, w + 16, world.begin());
      mirror->set_local(
          id, n->parent ? mirror_multiply(affine_inverse(mirror->world(n->parent)), world) : world);
    }
  };

  mirror_id realize_node(MirrorSceneAdapter &self, const SceneNode &n, mirror_id parent,
                         const std::string &path, std::vector<std::string> *warns);
  mirror_id realize_builtin(const SceneNode &n, mirror_id parent, std::vector<std::string> *warns,
                            std::shared_ptr<mirror_driver> &driver);
  void finish_node(const SceneNode &n, mirror_id id, const std::string &path);
  void apply_keys();
  void reset() {
    keys.reset();
    for (auto &[name, rig] : rigs)
      rig.reset();
    rigs.clear();
    drivers.clear();
    poses.reset();
    clock.reset();
    world.reset();
    visibility.clear();
    by_path.clear();
    {
      std::lock_guard<std::mutex> lk(queue_m);
      queued.clear();
    }
    mirror.clear();
    frame = 0;
    last = {};
    realized = false;
  }
};

// A dataset's world (a data node: `source: { data: city }`), drawn as its items once it is ready
// and again each time it loads again.
struct dataset_driver : mirror_driver {
  std::string node_name, path, item, rev;
  std::string frame, frame_key; // frame: the main view's camera on what it drew, once or always
  bool framed = false;
  mirror_id id = 0;
  std::vector<mirror_id> parts;
  mirror_material base;
  void tick(mirror_frame &f) override {
    cvc::state &root = cvc::state::instance(f.app);
    cvc::state *node = root.findThroughLinks(path);
    if (!node)
      return;
    const std::string store = node->fullName();
    cvc::state *status = root.findDescendant(store + cvc::state::SEPARATOR + "status");
    if (!status || status->value() != "ready")
      return;
    cvc::state *r = root.findDescendant(store + cvc::state::SEPARATOR + "rev");
    const std::string now = r ? r->value() : std::string("0");
    if (now == rev)
      return;
    rev = now;
    for (mirror_id p : parts)
      f.mirror.remove(p);
    parts.clear();
    const std::shared_ptr<const cvc::world::world_geometry> w = dataset_world(f.app, store);
    if (!w)
      return;
    for (const cvc::world::geometry_item &it : w->items()) {
      if (!it.geometry || (!item.empty() && it.name != item))
        continue;
      const mirror_id p = f.mirror.add(id, node_name + "_" + it.name, mirror_kind::mesh, "data");
      mirror_node *pn = f.mirror.edit(p, 0);
      pn->mesh.geometry = it.geometry;
      pn->local = mirror_quat_pose(it.position, it.rotation);
      pn->material = base;
      const auto &sc = w->surfaces()[it.surface];
      if (it.geometry->const_colors().empty())
        pn->material.color = {sc.albedo[0], sc.albedo[1], sc.albedo[2]};
      parts.push_back(p);
    }
    // frame: as cvcGL's data node asks it, the main camera on the items' world box.
    double box[6] = {1e300, 1e300, 1e300, -1e300, -1e300, -1e300};
    for (mirror_id p : parts) {
      const mirror_node *pn = f.mirror.node(p);
      const std::array<double, 16> m = f.mirror.world(p);
      for (const auto &q : pn->mesh.geometry->const_points())
        for (int k = 0; k < 3; ++k) {
          const double v =
              m[4 * k] * q[0] + m[4 * k + 1] * q[1] + m[4 * k + 2] * q[2] + m[4 * k + 3];
          box[k] = std::min(box[k], v);
          box[k + 3] = std::max(box[k + 3], v);
        }
    }
    if (box[0] <= box[3] && !frame_key.empty() && (frame == "always" || !framed)) {
      std::ostringstream req;
      req.precision(17);
      for (int k = 0; k < 6; ++k)
        req << (k ? " " : "") << box[k];
      cvc::state::instance(f.app)(frame_key).value(req.str());
      framed = true;
    }
  }
};

mirror_id MirrorSceneAdapter::impl::realize_builtin(const SceneNode &n, mirror_id parent,
                                                    std::vector<std::string> *warns,
                                                    std::shared_ptr<mirror_driver> &driver) {
  const bool has_source = !n.source_primitive.empty() || n.has_heightfield ||
                          !n.source_file.empty() || !n.source_asset.empty();
  if (n.type == "group" || (n.type == "geometry" && !has_source && n.source_data.empty())) {
    return mirror.add(parent, n.id, mirror_kind::group, n.type);
  }
  if (n.type != "geometry") {
    warn(warns, "ari: scene node '" + n.id + "' (" + n.type +
                    "): this renderer draws no node of its type; left out");
    return 0;
  }
  if (!n.source_data.empty()) { // a dataset: its items as they load
    const mirror_id id = mirror.add(parent, n.id, mirror_kind::group, "data");
    auto d = std::make_shared<dataset_driver>();
    d->node_name = n.id;
    d->id = id;
    d->path = resolve_bind(prefix, n.source_data[0] == '/' ? n.source_data
                                                           : std::string("data.") + n.source_data);
    d->item = n.source_item;
    d->base = mirror_material_of(n);
    d->frame = n.frame;
    if (!n.frame.empty())
      d->frame_key = resolve_bind(prefix, "viewers.main.camera.frame");
    DataStore::of(app)->touch(d->path); // a lazy dataset loads now
    driver = d;
    return id;
  }
  cvc::geometry geom(app);
  std::shared_ptr<const cvc::height_field> field;
  if (!read_scene_node_geometry(app, n, geom, field, warns))
    return 0;
  const mirror_id id = mirror.add(parent, n.id, mirror_kind::mesh, n.type);
  mirror_node *mn = mirror.edit(id, 0);
  mn->mesh.geometry = std::make_shared<const cvc::geometry>(std::move(geom));
  mn->mesh.uri = !n.source_file.empty() ? n.source_file : n.source_asset;
  mn->material = mirror_material_of(n);
  return id;
}

void MirrorSceneAdapter::impl::finish_node(const SceneNode &n, mirror_id id,
                                           const std::string &path) {
  mirror_node *mn = mirror.edit(id, 0);
  if (!mn)
    return;
  if (n.has_transform)
    mn->local = mirror_multiply(mn->local, mirror_trs(n.position, n.rotation, n.scale));
  mn->tags = n.tags;
  mn->props = n.props;
  if (n.visible_bind.empty()) {
    mn->visible = n.visible_default;
  } else {
    // §9.1: followed each frame, never seeded; the node takes its default until the key is set.
    mn->visible = n.visible_default;
    SceneVisibilityBinding b;
    b.source_path = resolve_bind(prefix, n.visible_bind);
    b.target_path = root_path + cvc::state::SEPARATOR + path + cvc::state::SEPARATOR + "visible";
    b.default_visible = n.visible_default;
    visibility.push_back(std::move(b));
  }
  by_path[path] = id;
}

mirror_id MirrorSceneAdapter::impl::realize_node(MirrorSceneAdapter &self, const SceneNode &n,
                                                 mirror_id parent, const std::string &path,
                                                 std::vector<std::string> *warns) {
  if (!n.repeat.empty())
    warn(warns, "ari: scene node '" + n.id + "': repeat: is drawn once by this renderer");
  std::shared_ptr<mirror_driver> driver;
  mirror_id id = 0;
  if (const auto t = types.find(n.type); t != types.end()) {
    mirror_context ctx{app, mirror, self, *scene, prefix, world.get(), warns};
    id = t->second(ctx, n, parent, driver);
  } else {
    id = realize_builtin(n, parent, warns, driver);
  }
  if (!id)
    return 0; // left out, with its children (§9.1)
  finish_node(n, id, path);
  if (driver)
    drivers.push_back(driver);
  for (const SceneNode &c : n.children) {
    const std::string cpath = path + ".children." + c.id;
    if (driver) {
      const mirror_id g = mirror.add(id, c.id, mirror_kind::group, c.type);
      if (driver->adopt(c, g, warns)) {
        finish_node(c, g, cpath);
        continue;
      }
      mirror.remove(g);
    }
    realize_node(self, c, id, cpath, warns);
  }
  return id;
}

void MirrorSceneAdapter::impl::apply_keys() {
  std::vector<std::string> keys_now;
  {
    std::lock_guard<std::mutex> lk(queue_m);
    keys_now.swap(queued);
  }
  if (keys_now.empty())
    return;
  std::sort(keys_now.begin(), keys_now.end());
  keys_now.erase(std::unique(keys_now.begin(), keys_now.end()), keys_now.end());
  std::vector<double> v;
  for (const std::string &k : keys_now) {
    const std::size_t dot = k.rfind('.');
    if (dot == std::string::npos)
      continue;
    const std::string leaf = k.substr(dot + 1);
    const auto it = by_path.find(k.substr(0, dot));
    if (it == by_path.end())
      continue;
    const mirror_id id = it->second;
    const mirror_node *n = mirror.node(id);
    if (!n)
      continue;
    const std::string value = read_or<std::string>(app, root_path + "." + k, "");
    if (leaf == "visible") {
      if (value == "1" || value == "true")
        mirror.set_visible(id, true);
      else if (value == "0" || value == "false")
        mirror.set_visible(id, false);
      continue;
    }
    std::array<double, 16> m = n->local;
    if (leaf == "matrix") {
      if (comma_numbers(value, v) && v.size() == 16)
        std::copy(v.begin(), v.end(), m.begin());
    } else if (leaf == "position") {
      if (comma_numbers(value, v) && v.size() == 3) {
        m[3] = v[0];
        m[7] = v[1];
        m[11] = v[2];
      }
    } else if (leaf == "rotation" || leaf == "scale") {
      if (!comma_numbers(value, v) || v.size() != 3)
        continue;
      // §9.2: a new rotation keeps the scale (the columns' lengths), a new scale the rotation.
      double s[3];
      for (int c = 0; c < 3; ++c)
        s[c] = std::sqrt(m[c] * m[c] + m[4 + c] * m[4 + c] + m[8 + c] * m[8 + c]);
      const float pos[3] = {static_cast<float>(m[3]), static_cast<float>(m[7]),
                            static_cast<float>(m[11])};
      if (leaf == "rotation") {
        const float rot[3] = {static_cast<float>(v[0]), static_cast<float>(v[1]),
                              static_cast<float>(v[2])};
        const float sc[3] = {static_cast<float>(s[0]), static_cast<float>(s[1]),
                             static_cast<float>(s[2])};
        m = mirror_trs(pos, rot, sc);
      } else {
        for (int c = 0; c < 3; ++c) {
          const double k2 = s[c] > 1e-300 ? v[c] / s[c] : 0.0;
          for (int r = 0; r < 3; ++r)
            m[4 * r + c] *= k2;
        }
      }
    } else {
      continue;
    }
    mirror.set_local(id, m);
  }
}

MirrorSceneAdapter::MirrorSceneAdapter(cvc::app &app) : _impl(std::make_unique<impl>(app)) {
  register_mirror_node_types(*this);
}

MirrorSceneAdapter::~MirrorSceneAdapter() { _impl->reset(); }

SceneMirror &MirrorSceneAdapter::mirror() { return _impl->mirror; }
const SceneMirror &MirrorSceneAdapter::mirror() const { return _impl->mirror; }

void MirrorSceneAdapter::register_node_type(const std::string &type, mirror_realizer realizer) {
  _impl->types[type] = std::move(realizer);
}

bool MirrorSceneAdapter::has_node_type(const std::string &type) const {
  return _impl->types.count(type) != 0;
}

void MirrorSceneAdapter::set_fixed_dt(double seconds) { _impl->fixed_dt = seconds; }

void MirrorSceneAdapter::add_viewer(const std::string &viewer) {
  impl &m = *_impl;
  if (std::find(m.viewers.begin(), m.viewers.end(), viewer) != m.viewers.end())
    return;
  m.viewers.push_back(viewer);
  if (m.realized) {
    auto rig =
        std::make_unique<CameraRig>(m.app, resolve_bind(m.prefix, "viewers." + viewer + ".camera"));
    SceneMirror *mirror = &m.mirror;
    rig->set_node_lookup([mirror](const std::string &name, double out[3]) {
      const mirror_id id = mirror->find(name);
      if (!id)
        return false;
      const std::array<double, 16> w = mirror->world(id);
      out[0] = w[3];
      out[1] = w[7];
      out[2] = w[11];
      return true;
    });
    rig->set_bounds_lookup([mirror](double out[6]) { return mirror->bounds(out); });
    if (const auto a = m.aspects.find(viewer); a != m.aspects.end())
      rig->set_aspect(a->second);
    m.rigs[viewer] = std::move(rig);
  }
}

CameraRig *MirrorSceneAdapter::camera(const std::string &viewer) const {
  const auto it = _impl->rigs.find(viewer);
  return it == _impl->rigs.end() ? nullptr : it->second.get();
}

void MirrorSceneAdapter::set_aspect(const std::string &viewer, double aspect) {
  _impl->aspects[viewer] = aspect;
  if (CameraRig *r = camera(viewer))
    r->set_aspect(aspect);
}

const std::string &MirrorSceneAdapter::prefix() const { return _impl->prefix; }
physics::pose_binding *MirrorSceneAdapter::poses() const { return _impl->poses.get(); }
long MirrorSceneAdapter::frame() const { return _impl->frame; }

bool MirrorSceneAdapter::verify(const LoadResult &loaded, std::vector<std::string> *errors) {
  (void)loaded;
  (void)errors;
  return true; // a node it cannot draw is left out with a warning (realize), as cvcGL's are
}

void MirrorSceneAdapter::realize(const Scene &scene, const std::string &prefix,
                                 std::vector<std::string> *warns) {
  impl &m = *_impl;
  m.reset();
  m.prefix = prefix;
  m.root_path = resolve_bind(prefix, "graphics.root");
  m.scene = &scene;
  // The world, as AppRuntime builds one with no adapter (SceneWorld::from_scene): its physics, its
  // worlds, its vehicles and their starts, on the scene's clock.
  m.world = SceneWorld::from_scene(m.app, scene, prefix, resolve_bind(prefix, "physics"), warns);
  if (m.world || scene.clock.present) {
    SceneClock c = scene.clock;
    c.speed_key = resolve_bind(prefix, c.speed_key);
    c.paused_key = resolve_bind(prefix, c.paused_key);
    c.time_key = resolve_bind(prefix, c.time_key);
    c.tick_key = resolve_bind(prefix, c.tick_key);
    m.clock = std::make_unique<SceneClockDriver>(m.app, c);
  }
  if (m.world)
    m.poses = std::make_unique<physics::pose_binding>(m.world->world());
  m.mirror.set_stage(scene);
  for (const SceneNode &n : scene.nodes)
    m.realize_node(*this, n, 0, "children." + n.id, warns);
  // The moving bodies' nodes, posed by their bodies from here on.
  if (m.world && m.poses)
    for (const SceneWorldBody &b : m.world->bodies()) {
      if (!b.moves)
        continue;
      const mirror_id id = m.mirror.find(b.node);
      if (!id)
        continue;
      auto t = std::make_shared<impl::body_target>();
      t->mirror = &m.mirror;
      t->id = id;
      m.poses->bind(b.id, t, b.body_from_visual.data());
    }
  // The nodes' keys (§9.1): a program, a script or a host moves or hides a node by writing them.
  m.keys = std::make_unique<node_keys>(m.app, m.root_path, [&m](const std::string &child) {
    std::lock_guard<std::mutex> lk(m.queue_m);
    m.queued.push_back(child);
  });
  m.realized = true;
  const std::vector<std::string> viewers = m.viewers;
  m.viewers.clear();
  for (const std::string &v : viewers)
    add_viewer(v);
  mirror_frame f{m.app, m.mirror, *this, m.world.get(), m.poses.get(), 0, 0.0};
  for (const auto &d : m.drivers)
    d->realized(f);
  m.scene = nullptr;
}

void MirrorSceneAdapter::clear() { _impl->reset(); }
void MirrorSceneAdapter::no_scene() { _impl->reset(); }
void MirrorSceneAdapter::show_main_view(bool on) { _impl->main_shown = on; }
bool MirrorSceneAdapter::main_view_shown() const { return _impl->main_shown; }

void MirrorSceneAdapter::sync_visibility(cvc::app &app) {
  sync_scene_visibility(app, _impl->visibility);
}

bool MirrorSceneAdapter::restart(std::vector<std::string> *warns) {
  if (!_impl->world)
    return false;
  _impl->world->restart(warns);
  return true;
}

SceneWorld *MirrorSceneAdapter::scene_world() const { return _impl->world.get(); }

void MirrorSceneAdapter::tick() {
  impl &m = *_impl;
  if (!m.realized)
    return;
  ++m.frame;
  const auto now = std::chrono::steady_clock::now();
  double dt = m.fixed_dt;
  if (dt < 0.0)
    dt = m.last.time_since_epoch().count() == 0
             ? 0.0
             : std::chrono::duration<double>(now - m.last).count();
  m.last = now;
  // The clock: a fixed dt when set (a deterministic run), else real time (SceneClockDriver).
  cvc::world_clock::step_result step{};
  if (m.clock)
    step = m.clock->drive(m.fixed_dt >= 0.0 ? m.fixed_dt : -1.0);
  // The world stepped by the quanta the clock ran, then its moving bodies posed between its last
  // two states, before the nodes' ticks (a tick may read a body's node), as cvcGL's tick_scene.
  if (m.world && m.poses) {
    cvc::world_clock &wc = m.app.world_clock();
    try {
      physics::pose_binding &p = *m.poses;
      m.world->follow(wc, [&p] { p.tracker().capture(); });
      for (const std::string &w : m.world->take_warnings())
        m.app.log(1, w + "\n");
      p.present(wc, step.alpha);
    } catch (const std::exception &e) {
      m.app.log(1, std::string("ari: physics stopped: ") + e.what() + "\n");
      m.poses.reset();
    }
  }
  m.apply_keys(); // after the bodies: a key written this frame wins, as a node hears it last
  mirror_frame f{m.app, m.mirror, *this, m.world.get(), m.poses.get(), m.frame, dt};
  for (const auto &d : m.drivers)
    d->tick(f);
  for (auto &[viewer, rig] : m.rigs)
    m.mirror.set_camera(viewer, rig->update(dt));
}

} // namespace ariadne
} // namespace cvc
