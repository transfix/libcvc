// The conference room in 3D (H1 slice 6) — see inc/cvc/gl/ariadne/room_view.h.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/bind.h> // read_or: the main camera's track target
#include <cvc/ariadne/conference/room_avatar.h>
#include <cvc/ariadne/conference/room_entities.h>   // the entities' identities and pids
#include <cvc/ariadne/conference/room_intrinsics.h> // room_roster
#include <cvc/ariadne/conference/room_scene.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/holon_sync.h> // entity_playout
#include <cvc/ariadne/humanoid_pose.h> // humanoid_bones
#include <cvc/ariadne/humanoid_skin.h> // a humanoid drawn as a character
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/scene_world.h>    // the replica's world: its world on, its grounds
#include <cvc/ariadne/world_rules.h>    // vehicle_plant_floats
#include <cvc/ariadne/world_vehicles.h> // find_vehicle_model: a model look, found here
#include <cvc/gl/GeometryNode.h>        // a skin's mesh
#include <cvc/gl/GraphicsNode.h>
#include <cvc/gl/LodGraphicsNode.h> // lod_stats, make_view_params
#include <cvc/gl/LodPyramidCache.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/entity_view.h> // the entities at scale
#include <cvc/gl/ariadne/room_view.h>
#include <cvc/gl/ariadne/scene_realize.h>
#include <cvc/gl/ariadne/vehicle_view.h> // vehicle_scene_node
#include <cvc/image/image.h>             // a skin's texture
#include <cvc/physics/pose_tracker.h>    // pose_matrix
#include <cvc/world/world_geometry.h>    // a ground's terrain
#include <initializer_list>
#include <iterator> // std::next
#include <limits>
#include <set>
#include <utility>
#include <vtkRenderer.h>
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#endif

namespace cvc {
namespace gl {
namespace ariadne {

namespace {

namespace rs = cvc::ariadne::conference;

// An avatar marker: a box the size of its body (its person's, holon::avatar_body_of; 0.5 x 0.5
// x 1.7 m by default) standing on the pose (its base at the pose's z), with what it wears posed
// around it. Its visor: a dark slab across the front (+X in the avatar's frame) at head height,
// standing proud of the face so it reads from behind and the side too: its centre kVisorBelowTop
// under the body's top, on its front face.
constexpr float kVisorSize[3] = {0.14f, 0.40f, 0.16f};
constexpr double kVisorBelowTop = 0.32;
// A label floats this far above the body's top.
constexpr double kLabelAboveTop = 0.35;

// The LOD error budget until set_lod says otherwise: in the browser, the wasm profile, which spends
// less of a smaller triangle and fill-rate budget.
#ifdef __EMSCRIPTEN__
constexpr cvc::lod::quality_preset kDefaultLodPreset = cvc::lod::quality_preset::aggressive;
#else
constexpr cvc::lod::quality_preset kDefaultLodPreset = cvc::lod::quality_preset::balanced;
#endif

std::string visor_node_id(const std::string &pid) {
  return room_view::avatar_node_id(pid) + "_visor";
}

std::string part_node_id(const std::string &pid, std::size_t i) {
  return room_view::avatar_node_id(pid) + "_part" + std::to_string(i);
}

// Frames between re-reads of the avatar catalog and everyone's choice (as for the names).
constexpr int kLooksEvery = 15;

// A marker is re-posed only once its pose matrix has moved this far (any element: metres, or a
// rotation's cosines) from the one it shows: 0.1 mm, or under a hundredth of a degree. Less never
// shows, but every pose applied moves a shadow caster, and a moved caster re-bakes the shadow maps.
// A standing avatar's shown pose changes by rounding from frame to frame (under mouse look, held
// at the camera's heading, its rotation by 2e-16 and its position by up to 3e-8 m), so the room
// re-baked them -- and rebuilt every caster's shaders -- with nobody moving.
constexpr double kPoseEpsilon = 1e-4;

// Row-major 4x4 of a rotation quaternion and a translation.
void pose_matrix(const cvc::physics::quat &q, double tx, double ty, double tz, double m[16]) {
  const double w = q.w, x = q.x, y = q.y, z = q.z;
  m[0] = 1 - 2 * (y * y + z * z), m[1] = 2 * (x * y - w * z), m[2] = 2 * (x * z + w * y), m[3] = tx;
  m[4] = 2 * (x * y + w * z), m[5] = 1 - 2 * (x * x + z * z), m[6] = 2 * (y * z - w * x), m[7] = ty;
  m[8] = 2 * (x * z - w * y), m[9] = 2 * (y * z + w * x), m[10] = 1 - 2 * (x * x + y * y),
  m[11] = tz;
  m[12] = 0, m[13] = 0, m[14] = 0, m[15] = 1;
}

} // namespace

double swim_pitch(double pitch, cvc::ariadne::avatar_motion motion, double speed, double dt) {
  constexpr double kLying = 1.57079632679489661923, kTau = 0.25, kMoving = 0.4;
  const double target =
      motion == cvc::ariadne::avatar_motion::swimming && speed > kMoving ? kLying : 0.0;
  if (!(dt > 0.0) || !std::isfinite(pitch))
    return std::isfinite(pitch) ? pitch : target;
  return target + (pitch - target) * std::exp(-dt / kTau);
}

void avatar_marker_matrix(const cvc::physics::pose &feet, const cvc::ariadne::avatar_body &body,
                          double pitch, double m[16]) {
  // The facing (about +Z) and then the pitch about the body's own right-hand axis, +Y: its top
  // (+Z) turns toward its front (+X).
  const cvc::physics::quat &q = feet.rotation;
  const double c = std::cos(0.5 * pitch), s = std::sin(0.5 * pitch);
  const cvc::physics::quat r{q.w * c - q.y * s, q.x * c - q.z * s, q.y * c + q.w * s,
                             q.z * c + q.x * s};
  // Its centre: half its height up when upright; lying, half its width under the floating top.
  const double lying = std::sin(std::clamp(pitch, 0.0, 1.57079632679489661923));
  const double up = 0.5 * body.height + lying * (0.5 * body.height - 0.5 * body.width);
  pose_matrix(r, feet.position.x, feet.position.y, feet.position.z + up, m);
}

cvc::ariadne::avatar_intent intent_from_keys(bool forward, bool back, bool left, bool right,
                                             double yaw, double speed) {
  return intent_from_axes((forward ? 1.0 : 0.0) - (back ? 1.0 : 0.0),
                          (right ? 1.0 : 0.0) - (left ? 1.0 : 0.0), yaw, speed);
}

cvc::ariadne::avatar_intent intent_from_axes(double forward, double right, double yaw,
                                             double speed) {
  const double fx = std::cos(yaw), fy = std::sin(yaw);
  const double rx = fy, ry = -fx; // forward x up(0,0,1)
  const double f = std::isfinite(forward) ? std::clamp(forward, -1.0, 1.0) : 0.0;
  const double r = std::isfinite(right) ? std::clamp(right, -1.0, 1.0) : 0.0;
  double mx = f * fx + r * rx, my = f * fy + r * ry;
  const double ml = std::hypot(mx, my);
  cvc::ariadne::avatar_intent in;
  in.yaw = yaw;
  if (ml > 1e-9) {
    // As fast as pushed, never past `speed` (a diagonal of two keys is a full push).
    const double share = std::min(1.0, ml);
    mx *= speed * share / ml, my *= speed * share / ml;
    in.move = cvc::physics::vec3{mx, my, 0.0};
  }
  return in;
}

double heading_yaw(const double eye[3], const double focal[3]) {
  const double fx = focal[0] - eye[0], fy = focal[1] - eye[1];
  if (std::hypot(fx, fy) < 1e-9) // looking straight down (or up): no heading
    return 0.5 * 3.14159265358979323846;
  return std::atan2(fy, fx);
}

room_view::room_view(SceneRenderer &view, cvc::app &app, std::string room, std::string self_pid,
                     std::string bind_prefix)
    : _view(view), _app(app), _room(std::move(room)), _self(std::move(self_pid)),
      _prefix(std::move(bind_prefix)), _lod_cache(std::make_unique<LodPyramidCache>()),
      _lod_stats(std::make_unique<cvc::gl::lod_stats>()), _lod_preset(kDefaultLodPreset) {}

room_view::~room_view() {
  clear_world();
  clear_scene();
  while (!_avatars.empty())
    remove_marker(_avatars.begin()->first);
  for (const auto &kv : _entity_built)
    _view.scene().removeGraphics(entity_node_id(kv.first));
  for (const auto &kv : _entity_aliases) // the names, as far as they still name ours
    if (_view.scene().aliasTarget(kv.first) == kv.second)
      _view.scene().clearAlias(kv.first);
  _entity_tagged->clear(); // a holder of the list (AriRuntime's extras) sees no node of ours
  if (_entity_view && _view.scene().getGraphics(_entity_view->implicit_id()))
    _view.scene().removeGraphics(_entity_view->implicit_id()); // the entities at scale
  // _lod_cache goes with the members: it cancels its queued builds and waits for a running one.
}

std::vector<std::string> room_view::take_warnings() {
  std::vector<std::string> w;
  w.swap(_warnings);
  return w;
}

void room_view::set_lod(bool enabled, cvc::lod::quality_preset preset) {
  _lod_preset = preset;
  _view.scene().setLODEnabled(enabled);
}

const cvc::gl::lod_stats &room_view::lod_stats() const { return *_lod_stats; }

std::size_t room_view::lod_builds() const { return _lod_cache->builds(); }

void room_view::update(cvc::ariadne::holon &h, double wall_dt,
                       const cvc::ariadne::world_replica *world) {
  sync_scene();
  sync_world(world, wall_dt);
  // Builds that landed since the last frame reach their objects before this frame's selection.
  // Where builds have no thread this also runs one queued build, here, on the render thread.
  _lod_cache->poll();
  // A mesh over the build cap (the bunny on single-threaded wasm) or a failed build says so here.
  for (std::string &w : _lod_cache->take_warnings())
    _warnings.push_back(std::move(w));
  sync_avatars(h, wall_dt);
  sync_names();
  select_lod();
}

void room_view::select_lod() {
  vtkRenderer *r = _view.renderer();
  // Nothing to select without LOD objects. Nor before the renderer has a camera: make_view_params
  // never creates one, so it would select from the preset's default eye (the origin). The ladders
  // draw rung 0 until a selection is made.
  if (!_realized || _realized->lod_nodes.empty() || !r || !r->IsActiveCameraCreated()) {
    _lod_stats->reset();
    return;
  }
  SceneGraph &sg = _view.scene();
  const cvc::lod::view_params view = make_view_params(r, cvc::lod::preset_view(_lod_preset));
  // A rung switch is geometry appearing and disappearing: a shadow map baked every Nth frame must
  // be re-baked, or the old rung goes on casting.
  if (sg.selectLOD(view, _lod_stats.get()) > 0)
    sg.invalidateShadowBake();
}

void room_view::sync_names() {
  // Names change rarely (a join, a rename): re-read the roster a few times a second, not per frame.
  if (_names_age-- > 0)
    return;
  _names_age = 15;
  _names.clear();
  for (const rs::room_participant &p : rs::room_roster(_app, _room))
    _names[p.pid] = p.name;
}

void room_view::clear_scene() {
  SceneGraph &sg = _view.scene();
  for (const std::string &id : _scene_ids)
    sg.removeGraphics(id);
  _scene_ids.clear();
  _realized.reset(); // after the nodes: ~StageLighting removes a rig's own lights
}

void room_view::sync_scene() {
  const cvc::ariadne::section_stamp stamp = rs::scene_stamp(_app, _room);
  // Whose scene it is (set_host_document): the host's own document's, which the host draws.
  // Decided before the room draws anything, and kept once it has drawn: taking a drawn scene
  // down to leave it to the host would take the window's own rig lights with it (a rig's lights
  // go by fixed names) and leave the room's background, so a room that has drawn its scene goes
  // on drawing it (realized again when it changes, as any room's).
  bool host = false;
  if (!_host_sha256.empty() && !_drew_scene) {
    rs::room_world_source src;
    if (!rs::read_room_world_source(_app, _room, src))
      return; // not yet known: no scene until it is
    host = src.sha256 == _host_sha256;
  }
  if (stamp.same(_realized_stamp) && host == _host_draws_scene)
    return;
  clear_scene();
  _host_draws_scene = host;
  if (host) {
    _realized_stamp = stamp;
    return;
  }
  cvc::ariadne::Scene scene = rs::read_room_scene(_app, _room);
  for (cvc::ariadne::SceneNode &n : scene.nodes)
    n.id = object_node_id(n.id);
  for (cvc::ariadne::SceneLight &l : scene.lights)
    l.id = object_node_id(l.id);
  SceneGraph &sg = _view.scene();
  // Mesh objects become LOD ladders from the long-lived cache: a revision change re-realizes
  // every object, and the cache turns that into a re-attach rather than a rebuild.
  RealizeOptions options;
  options.lod = _lod_cache.get();
  _realized =
      std::make_unique<RealizedScene>(realize_scene(sg, scene, _prefix, &_warnings, options));
  _drew_scene = true;
  _scene_ids = _realized->created;
  for (const cvc::ariadne::SceneLight &l : scene.lights)
    if (l.rig.empty()) // a rig's lights belong to (and leave with) its StageLighting
      _scene_ids.push_back(l.id);
  // The background is a view property (as AriRuntime applies a document's).
  if (scene.has_background) {
    const float *t = scene.background_top, *b = scene.background_bottom;
    vtkRenderer *r = _view.renderer();
    if (scene.background_gradient && r) {
      r->SetGradientBackground(true);
      r->SetBackground(b[0], b[1], b[2]);  // bottom
      r->SetBackground2(t[0], t[1], t[2]); // top
    } else {
      if (r)
        r->SetGradientBackground(false);
      _view.setBackground(t[0], t[1], t[2]);
    }
  }
  _realized_stamp = stamp;
}

void room_view::clear_world() {
  SceneGraph &sg = _view.scene();
  for (const std::string &id : _world_ids)
    sg.removeGraphics(id);
  _world_ids.clear();
  _world_realized.reset();
  _world_key.clear();
}

void room_view::sync_world(const cvc::ariadne::world_replica *world, double wall_dt) {
  namespace ari = cvc::ariadne;
  const ari::SceneWorld *sw = world && world->ready() ? world->world() : nullptr;
  if (!sw) {
    if (_world_realized)
      clear_world();
    return;
  }
  SceneGraph &sg = _view.scene();
  // What is in the world on: a node of no world, or of that one (a water node's `world:`, its
  // ground, also makes it one of that world's nodes). Each generated world it runs is drawn from
  // the replica's dataset of it; a node the hosting document draws itself is left to it.
  const std::string &on = sw->world_on();
  const auto in_world = [&](const ari::SceneNode &n) { return n.world.empty() || n.world == on; };
  std::set<std::string> drawn_worlds;
  for (const ari::SceneNode &n : world->drawn_nodes())
    if (n.type == "generated_world" && in_world(n) && sw->generated_world(n.id))
      drawn_worlds.insert(n.id);
  const auto own = [&](const std::string &id) { return sg.getGraphics(id) != nullptr; };
  const auto copy_props = [](const ari::Value &from, ari::Value &to,
                             std::initializer_list<const char *> keys) {
    to.kind = ari::Value::Kind::Map;
    for (const char *k : keys)
      if (const ari::Value *v = from.find(k))
        to.entries.emplace_back(k, *v);
  };
  // What to draw, as a key (each frame) and, when the key moves, as the scene to realize.
  ari::Scene scene;
  RealizeOptions options;
  std::string key;
  const auto walk = [&](bool build) {
    key = std::to_string(world->world_revision()) + "|" + on;
    for (const ari::SceneNode &n : world->drawn_nodes()) {
      if (n.type == "generated_world") {
        if (!drawn_worlds.count(n.id))
          continue;
        if (own(n.id)) {
          key += "|own:" + n.id;
          continue;
        }
        const std::string path = "/" + world->dataset_path(n.id); // absolute: the replica's
        key += "|" + n.id + "=" + path;
        if (!build)
          continue;
        ari::SceneNode d;
        d.id = world_node_id(n.id);
        d.type = "geometry";
        d.source_data = path;
        copy_props(n.props, d.props, {"look", "water", "underside", "sway", "texture", "tint"});
        scene.nodes.push_back(std::move(d));
      } else if (n.type == "water") {
        // Over a generated world drawn here, on the terrain the replica's physics has.
        const std::string ground = n.props.str("ground");
        if (!in_world(n) || !drawn_worlds.count(ground) || own(ground) || own(n.id)) {
          key += "|not:" + n.id;
          continue;
        }
        std::uint64_t rev = 0;
        const std::shared_ptr<const cvc::world::world_geometry> g =
            sw->world_geometry(ground, &rev);
        std::shared_ptr<const cvc::height_field> terrain = g ? g->terrain() : nullptr;
        if (!terrain) {
          key += "|wait:" + n.id; // drawn once its ground has a terrain
          continue;
        }
        key += "|" + n.id + "@" + std::to_string(rev);
        if (!build)
          continue;
        ari::SceneNode d = n;
        d.id = world_node_id(n.id);
        d.body = ari::SceneBody{}; // the replica's physics has the sea; this one only draws it
        ari::Value props;
        props.kind = ari::Value::Kind::Map;
        for (const ari::Value::Entry &e : n.props.entries)
          if (e.first != "world" && e.first != "ground")
            props.entries.push_back(e);
        ari::Value w; // its ground, the drawn world (ground: alone names it, not world:)
        w.scalar = world_node_id(ground);
        props.entries.emplace_back("ground", std::move(w));
        d.props = std::move(props);
        options.height_fields[world_node_id(ground)] = std::move(terrain);
        scene.nodes.push_back(std::move(d));
      }
    }
  };
  walk(false);
  if (key != _world_key) {
    walk(true);
    clear_world();
    _world_key = key;
    if (!scene.nodes.empty()) {
      _world_realized =
          std::make_unique<RealizedScene>(realize_scene(sg, scene, _prefix, &_warnings, options));
      _world_ids = _world_realized->created;
    }
  }
  // Its frame: a dataset that (re)loaded drawn, the world going in a piece at a time with its LOD
  // for this camera, the water's waves at the shown time.
  if (_world_realized)
    tick_scene(*_world_realized, _view.renderer(), wall_dt);
}

bool room_view::world_busy() const {
  if (!_world_realized)
    return false;
  for (const auto &busy : _world_realized->pending_work)
    if (busy && busy())
      return true;
  return false;
}

int room_view::finish_world() { return _world_realized ? finish_scene_data(*_world_realized) : 0; }

void room_view::sync_avatars(cvc::ariadne::holon &h, double wall_dt) {
  SceneGraph &sg = _view.scene();
  // The participants to draw: one whose pose is not known yet (registered from the roster before
  // its first sample) has nowhere to stand but the placeholder origin, so it gets no marker.
  std::vector<std::string> pids;
  for (const std::string &pid : h.participants())
    if (h.pose_known(pid))
      pids.push_back(pid);
  for (const std::string &pid : h.people()) // the room's people (OW3), drawn as its avatars are
    if (h.pose_known(pid))
      pids.push_back(pid);
  const std::set<std::string> present(pids.begin(), pids.end());

  // Departed participants (or one re-registered pose-less under the same pid): drop their markers.
  std::vector<std::string> gone;
  for (const auto &kv : _avatars)
    if (!present.count(kv.first))
      gone.push_back(kv.first);
  for (const std::string &pid : gone) {
    remove_marker(pid);
    _heads.erase(pid);
    _swim.erase(pid);
  }
  const bool refresh_motions = _motions_age-- <= 0;
  if (refresh_motions)
    _motions_age = kLooksEvery;
  if (!present.count(_self))
    _have_self = false;

  sync_looks(pids);
  for (const std::string &pid : pids) {
    const bool self = (pid == _self);
    const std::string id = avatar_node_id(pid);
    const rs::avatar_look &look = _looks[pid];
    const bool known = _avatars.count(pid) != 0;
    // Its person's body: the room's archetype (its rules sections), or the one it picked.
    const cvc::ariadne::avatar_body body = h.avatar_body_of(pid);
    if (!known || _avatars[pid].key != look.key || !(_bodies[pid] == body))
      build_marker(pid, look, body); // new, it chose something else (or the catalog changed), or
                                     // its body changed
    if (!known) {
      if (self) {
        // Its first pose is where it starts, not a correction to ease out: drop the jump from the
        // placeholder it was predicted at before the first sample, so the marker appears there
        // instead of gliding in from the origin.
        h.take_correction(pid);
        _self_offset = cvc::physics::vec3{0.0, 0.0, 0.0};
      }
    }

    cvc::physics::pose p = h.display_pose(pid);
    if (self) {
      // Ease the local avatar's reconcile corrections: absorb each jump into an offset
      // (so the shown position does not move this frame), then decay the offset.
      const cvc::physics::vec3 c = h.take_correction(pid);
      _self_offset = _self_offset - c;
      const double k = wall_dt > 0.0 ? std::exp(-wall_dt / std::max(correction_tau, 1e-6)) : 1.0;
      _self_offset = cvc::physics::vec3{_self_offset.x * k, _self_offset.y * k, _self_offset.z * k};
      p.position = p.position + _self_offset;
      _self_pos[0] = p.position.x, _self_pos[1] = p.position.y, _self_pos[2] = p.position.z;
      _have_self = true;
    }
    // In the water (OW9d): its motion, its speed across from the shown pose's move, and the pitch
    // they ease it to.
    swim_shown &sw = _swim[pid];
    if (self) {
      cvc::ariadne::avatar_motion mo;
      if (h.motion(pid, mo))
        sw.motion = mo;
    } else if (refresh_motions) {
      cvc::ariadne::avatar_motion mo = cvc::ariadne::avatar_motion::walking;
      rs::read_avatar_motion(_app, _room, pid, mo);
      sw.motion = mo;
    }
    if (sw.have && wall_dt > 0.0) {
      const double dx = p.position.x - sw.last.x, dy = p.position.y - sw.last.y;
      const double now = std::sqrt(dx * dx + dy * dy) / wall_dt;
      sw.speed += (now - sw.speed) * std::min(1.0, wall_dt / 0.2);
    }
    sw.last = p.position;
    sw.have = true;
    // Our own: whether we ask to swim across (the waves carry a body treading water too).
    double across = sw.speed;
    if (self) {
      cvc::ariadne::avatar_intent in;
      across = h.intent(pid, in) ? std::sqrt(in.move.x * in.move.x + in.move.y * in.move.y) : 0.0;
    }
    sw.pitch = swim_pitch(sw.pitch, sw.motion, across, wall_dt);
    // A humanoid: its skeleton on the shown feet, in place of the box.
    cvc::ariadne::humanoid_pose joints;
    const bool skeleton = joints_of(h, pid, joints);
    bool skinned = false; // drawn as its archetype's character, its boxes hidden
    if (skeleton) {
      if (avatar_skeleton(pid) != joints.skeleton) {
        build_skeleton(pid, joints.skeleton, look); // drops the old one's entry first
        _skeletons[pid] = joints.skeleton;
      }
      if (const loaded_skin *skin = skin_of(h, pid); skin && skin->skin)
        skinned = draw_skin(pid, *skin, joints, p.position, look);
      else
        remove_skin(pid);
      const std::vector<cvc::ariadne::humanoid_bone> bones =
          skinned ? std::vector<cvc::ariadne::humanoid_bone>{}
                  : cvc::ariadne::humanoid_bones(joints, p.position);
      std::vector<std::array<double, 16>> &posed = _bones_posed[pid];
      for (std::size_t i = 0; i < bones.size() && i < posed.size(); ++i) {
        const cvc::ariadne::humanoid_bone &b = bones[i];
        double bm[16];
        pose_matrix(b.rotation, b.center.x, b.center.y, b.center.z, bm);
        bool bone_moved = false; // a NaN (never posed) counts as moved
        for (int k = 0; !bone_moved && k < 16; ++k)
          bone_moved = !(std::fabs(bm[k] - posed[i][k]) <= kPoseEpsilon);
        if (!bone_moved)
          continue;
        std::copy(bm, bm + 16, posed[i].begin());
        if (std::shared_ptr<GraphicsNode> g = sg.getGraphics(bone_node_id(pid, i)))
          g->setPoseMatrix(bm);
      }
    } else if (_skeletons.count(pid)) {
      remove_skeleton(pid); // a robot no longer: the box again
    }
    double m[16];
    // The box is centred on its origin: lifted by half its height to stand on the pose, or laid
    // forward at the surface while it swims.
    avatar_marker_matrix(p, body, sw.pitch, m);
    // The marker, visor and parts move together, or (within kPoseEpsilon of the pose they show)
    // not at all.
    const auto shown = _posed.find(pid);
    bool moved = shown == _posed.end();
    for (int i = 0; !moved && i < 16; ++i)
      moved = std::fabs(m[i] - shown->second[i]) > kPoseEpsilon;
    const std::vector<rs::avatar_part> &parts = _avatars[pid].parts;
    if (moved) {
      std::copy(m, m + 16, _posed[pid].begin());
      if (std::shared_ptr<GraphicsNode> node = sg.getGraphics(id))
        node->setPoseMatrix(m);
      // The visor and what it wears: the same rotation, each centre moved by its offset in the
      // avatar's frame (R * offset) -- the visor's from the box's centre, a part's from the feet.
      const auto place = [&](const std::string &node_id, const double off[3]) {
        if (std::shared_ptr<GraphicsNode> g = sg.getGraphics(node_id)) {
          double pm[16];
          std::copy(m, m + 16, pm);
          for (int r = 0; r < 3; ++r)
            pm[4 * r + 3] += m[4 * r] * off[0] + m[4 * r + 1] * off[1] + m[4 * r + 2] * off[2];
          g->setPoseMatrix(pm);
        }
      };
      const double visor[3] = {0.5 * body.width, 0.0, 0.5 * body.height - kVisorBelowTop};
      place(visor_node_id(pid), visor);
      for (std::size_t i = 0; i < parts.size(); ++i) {
        const double off[3] = {parts[i].pos[0], parts[i].pos[1],
                               parts[i].pos[2] - 0.5 * body.height};
        place(part_node_id(pid, i), off);
      }
    }
    // Shown or hidden: our own by set_self_visible, anyone driving (in a vehicle) not at all. A
    // rebuilt marker starts shown.
    const bool rider = _riders.count(pid) != 0;
    const bool visible = !rider && (!self || _self_visible);
    const auto show = [&](const std::string &node_id, bool on) {
      if (std::shared_ptr<GraphicsNode> g = sg.getGraphics(node_id); g && g->isVisible() != on)
        g->setVisible(on);
    };
    // A humanoid's box, visor and accessories stay hidden under its skeleton.
    show(id, visible && !skeleton);
    show(visor_node_id(pid), visible && !skeleton);
    for (std::size_t i = 0; i < parts.size(); ++i)
      show(part_node_id(pid, i), visible && !skeleton);
    if (skeleton) {
      for (std::size_t i = 0; i < _bones_posed[pid].size(); ++i)
        show(bone_node_id(pid, i), visible && !skinned);
      if (skinned)
        show(skin_node_id(pid), visible);
    }
    if (rider)
      _heads.erase(pid); // its vehicle carries the label
    else
      _heads[pid] = cvc::physics::vec3{p.position.x, p.position.y,
                                       p.position.z + body.height + kLabelAboveTop};
  }
}

void room_view::sync_looks(const std::vector<std::string> &pids) {
  const bool refresh = _looks_age-- <= 0;
  if (refresh) {
    _looks_age = kLooksEvery;
    const std::uint64_t rev = rs::avatar_catalog_revision(_app, _room);
    if (rev != _catalog_rev) {
      _catalog = rs::read_avatar_catalog(_app, _room);
      _catalog_rev = rev;
    }
  }
  std::map<std::string, rs::avatar_look> looks;
  for (const std::string &pid : pids) {
    const auto it = _looks.find(pid);
    if (!refresh && it != _looks.end()) {
      looks.emplace(pid, std::move(it->second));
      continue;
    }
    // A newcomer is resolved at once, so its marker is built as it chose rather than rebuilt.
    looks.emplace(pid,
                  rs::resolve_avatar_look(_catalog, rs::read_avatar_choice(_app, _room, pid), pid));
  }
  _looks.swap(looks);
}

void room_view::build_marker(const std::string &pid, const rs::avatar_look &look,
                             const cvc::ariadne::avatar_body &body) {
  remove_marker(pid);
  _bodies[pid] = body;
  cvc::ariadne::Scene one;
  cvc::ariadne::SceneNode n;
  n.id = avatar_node_id(pid);
  n.source_primitive = "box";
  n.box_size[0] = n.box_size[1] = static_cast<float>(body.width);
  n.box_size[2] = static_cast<float>(body.height);
  n.has_material = true;
  std::copy(look.body, look.body + 3, n.color);
  n.ambient = 0.3f;
  n.diffuse = 0.8f;
  one.nodes.push_back(n);
  cvc::ariadne::SceneNode v = n; // the visor: posed with the marker every frame
  v.id = visor_node_id(pid);
  v.box_size[0] = kVisorSize[0], v.box_size[1] = kVisorSize[1], v.box_size[2] = kVisorSize[2];
  std::copy(look.visor, look.visor + 3, v.color);
  one.nodes.push_back(v);
  for (std::size_t i = 0; i < look.parts.size(); ++i) {
    const rs::avatar_part &part = look.parts[i];
    cvc::ariadne::SceneNode p = n;
    p.id = part_node_id(pid, i);
    p.source_primitive = part.shape;
    if (part.shape == "sphere")
      p.sphere_radius = part.radius;
    else
      std::copy(part.size, part.size + 3, p.box_size);
    std::copy(part.color, part.color + 3, p.color);
    one.nodes.push_back(p);
  }
  realize_scene(_view.scene(), one, _prefix, &_warnings); // plain geometry nodes: nothing to keep
  _avatars[pid] = look;
}

bool room_view::joints_of(cvc::ariadne::holon &h, const std::string &pid,
                          cvc::ariadne::humanoid_pose &out) {
  // Its robot's, where it runs here (a host's local holon, a predicting client), else the relay's
  // blocks from the pose stream, played out with its root (eased between blocks every frame).
  if (!h.shown_humanoid_pose(pid, out))
    return false;
  // A block well behind the holon's clock is from before the rules changed: no robot now.
  constexpr double kStaleS = 2.0;
  const auto stale = static_cast<std::uint64_t>(std::llround(kStaleS / h.clock().fixed_dt()));
  return out.tick + stale >= h.tick();
}

void room_view::build_skeleton(const std::string &pid, const std::string &skeleton,
                               const rs::avatar_look &look) {
  remove_skeleton(pid);
  cvc::ariadne::humanoid_pose rest;
  rest.skeleton = skeleton;
  rest.joints.assign(static_cast<std::size_t>(cvc::ariadne::humanoid_joint_count(skeleton)), 0.0);
  const std::vector<cvc::ariadne::humanoid_bone> bones =
      cvc::ariadne::humanoid_bones(rest, cvc::physics::vec3{});
  cvc::ariadne::Scene one;
  for (std::size_t i = 0; i < bones.size(); ++i) {
    cvc::ariadne::SceneNode n;
    n.id = bone_node_id(pid, i);
    n.source_primitive = "box";
    n.box_size[0] = static_cast<float>(bones[i].size.x);
    n.box_size[1] = static_cast<float>(bones[i].size.y);
    n.box_size[2] = static_cast<float>(bones[i].size.z);
    n.has_material = true;
    const float *colour = bones[i].accent ? look.visor : look.body;
    std::copy(colour, colour + 3, n.color);
    n.ambient = 0.3f;
    n.diffuse = 0.8f;
    one.nodes.push_back(n);
  }
  realize_scene(_view.scene(), one, _prefix, &_warnings);
  // Unposed: each box is placed at the next pose (no shown matrix matches a NaN).
  _bones_posed[pid].assign(bones.size(), {});
  for (std::array<double, 16> &m : _bones_posed[pid])
    m.fill(std::numeric_limits<double>::quiet_NaN());
}

void room_view::remove_skeleton(const std::string &pid) {
  remove_skin(pid);
  const auto it = _bones_posed.find(pid);
  if (it != _bones_posed.end()) {
    for (std::size_t i = 0; i < it->second.size(); ++i)
      _view.scene().removeGraphics(bone_node_id(pid, i));
    _bones_posed.erase(it);
  }
  _skeletons.erase(pid);
}

const room_view::loaded_skin *room_view::skin_of(cvc::ariadne::holon &h, const std::string &pid) {
  // PID's person, as holon::avatar_body_of has it: its archetype's, or the room's first.
  const cvc::ariadne::world_rules &r = h.rules();
  const cvc::ariadne::avatar_archetype *a = r.find_avatar(h.archetype_of(pid));
  if (!a || !a->vehicle.empty())
    a = &r.avatar();
  if (a->skin.empty())
    return nullptr;
  const std::string key = a->skin + '\n' + a->skin_texture;
  if (const auto it = _skin_files.find(key); it != _skin_files.end())
    return &it->second;
  loaded_skin &l = _skin_files[key]; // tried once: one this host has not stays the boxes
  l.path = cvc::ariadne::find_avatar_skin(a->skin);
  std::string why;
  auto skin = std::make_shared<cvc::ariadne::humanoid_skin>();
  if (l.path.empty()) {
    _warnings.push_back("skin '" + a->skin + "' (archetype '" + a->id +
                        "') is not on this host: drawn as its robot");
  } else if (!cvc::ariadne::load_skn(l.path, *skin, why)) {
    _warnings.push_back("skin " + why + ": drawn as its robot");
    l.path.clear();
  } else {
    l.skin = std::move(skin);
  }
  if (l.skin && !a->skin_texture.empty()) {
    const std::string tex = cvc::ariadne::find_avatar_skin(a->skin_texture);
    if (tex.empty()) {
      _warnings.push_back("skin texture '" + a->skin_texture + "' is not on this host");
    } else if (l.skin->texcoords.empty()) {
      _warnings.push_back("skin '" + a->skin + "' has no texcoords for '" + a->skin_texture + "'");
    } else {
      try {
        l.texture = std::make_shared<const cvc::image>(cvc::read_image(_app, tex));
      } catch (const std::exception &e) {
        _warnings.push_back("skin texture " + tex + ": " + e.what());
      }
    }
  }
  return &l;
}

bool room_view::draw_skin(const std::string &pid, const loaded_skin &skin,
                          const cvc::ariadne::humanoid_pose &pose, const cvc::physics::vec3 &feet,
                          const cvc::ariadne::conference::avatar_look &look) {
  SceneGraph &sg = _view.scene();
  const auto it = _skins.find(pid);
  const bool built = it != _skins.end() && it->second.file == &skin;
  if (built) { // the same pose as shown: nothing to do
    const shown_skin &s = it->second;
    const auto same = [](const cvc::physics::vec3 &a, const cvc::physics::vec3 &b) {
      return std::fabs(a.x - b.x) <= kPoseEpsilon && std::fabs(a.y - b.y) <= kPoseEpsilon &&
             std::fabs(a.z - b.z) <= kPoseEpsilon;
    };
    const cvc::physics::quat &q = s.pose.pelvis_rotation, &q2 = pose.pelvis_rotation;
    bool moved = !same(s.feet, feet) || !same(s.pose.pelvis, pose.pelvis) ||
                 std::fabs(q.w - q2.w) > kPoseEpsilon || std::fabs(q.x - q2.x) > kPoseEpsilon ||
                 std::fabs(q.y - q2.y) > kPoseEpsilon || std::fabs(q.z - q2.z) > kPoseEpsilon ||
                 s.pose.joints.size() != pose.joints.size();
    for (std::size_t k = 0; !moved && k < pose.joints.size(); ++k)
      moved = std::fabs(s.pose.joints[k] - pose.joints[k]) > kPoseEpsilon;
    if (!moved)
      return true;
  }
  std::vector<double> xyz, normals;
  std::string why;
  if (!cvc::ariadne::pose_humanoid_skin(*skin.skin, pose, feet, xyz, normals, &why)) {
    if (!_skin_refused.count(skin.path)) {
      _skin_refused.insert(skin.path);
      _warnings.push_back("skin " + skin.path + ": " + why + ": drawn as its robot");
    }
    remove_skin(pid);
    return false;
  }
  if (built) {
    if (const auto node =
            std::dynamic_pointer_cast<GeometryNode>(sg.getGraphics(skin_node_id(pid)))) {
      node->updateVertices(xyz);
      node->updateNormals(normals);
    }
  } else {
    remove_skin(pid);
    const cvc::ariadne::humanoid_skin &k = *skin.skin;
    const std::size_t n = k.vertex_count();
    cvc::geometry g(_app);
    auto &pts = g.points();
    auto &nrm = g.normals();
    pts.reserve(n);
    nrm.reserve(n);
    for (std::size_t v = 0; v < n; ++v) {
      pts.push_back({xyz[3 * v], xyz[3 * v + 1], xyz[3 * v + 2]});
      nrm.push_back({normals[3 * v], normals[3 * v + 1], normals[3 * v + 2]});
    }
    const bool textured = skin.texture && k.texcoords.size() == 2 * n;
    if (textured) {
      g.uvs().reserve(n);
      for (std::size_t v = 0; v < n; ++v) // the skin's v runs down the image; the mesh's up
        g.uvs().push_back({k.texcoords[2 * v], 1.0 - k.texcoords[2 * v + 1]});
    }
    auto &tris = g.tris();
    tris.reserve(k.faces.size() / 3);
    for (std::size_t f = 0; f + 2 < k.faces.size(); f += 3)
      tris.push_back({static_cast<cvc::geometry::index_t>(k.faces[f]),
                      static_cast<cvc::geometry::index_t>(k.faces[f + 1]),
                      static_cast<cvc::geometry::index_t>(k.faces[f + 2])});
    const auto node = std::dynamic_pointer_cast<GeometryNode>(sg.addGraphics(skin_node_id(pid), g));
    if (!node) {
      sg.removeGraphics(skin_node_id(pid));
      return false;
    }
    node->setUseSingleColor(true);
    node->setColor(look.body[0], look.body[1], look.body[2]);
    node->setAmbient(0.3);
    node->setDiffuse(0.8);
    if (textured)
      node->setTexture(*skin.texture);
  }
  shown_skin &s = _skins[pid];
  s.file = &skin;
  s.pose = pose;
  s.feet = feet;
  return true;
}

void room_view::remove_skin(const std::string &pid) {
  if (_skins.erase(pid))
    _view.scene().removeGraphics(skin_node_id(pid));
}

std::string room_view::avatar_skin(const std::string &pid) const {
  const auto it = _skins.find(pid);
  return it == _skins.end() || !it->second.file ? std::string() : it->second.file->path;
}

std::string room_view::avatar_skeleton(const std::string &pid) const {
  const auto it = _skeletons.find(pid);
  return it == _skeletons.end() ? std::string() : it->second;
}

void room_view::remove_marker(const std::string &pid) {
  remove_skeleton(pid); // built again with the marker's look
  const auto it = _avatars.find(pid);
  if (it == _avatars.end())
    return;
  SceneGraph &sg = _view.scene();
  sg.removeGraphics(avatar_node_id(pid));
  sg.removeGraphics(visor_node_id(pid));
  for (std::size_t i = 0; i < it->second.parts.size(); ++i)
    sg.removeGraphics(part_node_id(pid, i));
  _avatars.erase(it);
  _bodies.erase(pid);
  _posed.erase(pid); // a marker built again starts unposed
}

bool room_view::avatar_look(const std::string &pid, rs::avatar_look &out) const {
  const auto it = _avatars.find(pid);
  if (it == _avatars.end())
    return false;
  out = it->second;
  return true;
}

namespace {

// An entity's size as its identity has it (its chassis box and wheels).
vehicle_shape entity_shape(const cvc::ariadne::conference::room_entity &e) {
  vehicle_shape shape;
  shape.length = e.size[0], shape.width = e.size[1], shape.height = e.size[2];
  shape.wheelbase = e.wheels[0] > 0.0 ? e.wheels[0] : 0.68 * e.size[0];
  shape.track = e.wheels[1] > 0.0 ? e.wheels[1] : 0.84 * e.size[1];
  shape.wheel_radius = e.wheels[2] > 0.0 ? e.wheels[2] : 0.0;
  return shape;
}

// A file look is the relay's model by its file's name: drawn from this host's own copy
// (find_vehicle_model: the cvcpkg packages it has), else as its box.
cvc::ariadne::vehicle_look entity_look(const cvc::ariadne::conference::room_entity &e) {
  cvc::ariadne::vehicle_look look;
  look.kind = "box";
  if (e.look.kind == "file" && !e.look.path.empty())
    if (const std::string local = cvc::ariadne::find_vehicle_model(e.look.path); !local.empty()) {
      look = e.look;
      look.path = local;
    }
  return look;
}

} // namespace

void room_view::update_entities(const cvc::ariadne::entity_playout &entities) {
  namespace rc = cvc::ariadne::conference;
  SceneGraph &sg = _view.scene();
  const std::vector<std::uint64_t> shown = entities.shown();
  const std::set<std::uint64_t> present(shown.begin(), shown.end());
  for (auto it = _entity_built.begin(); it != _entity_built.end();) {
    if (present.count(it->first)) {
      ++it;
      continue;
    }
    sg.removeGraphics(entity_node_id(it->first));
    _entity_posed.erase(it->first);
    _heads.erase(rc::entity_pid(it->first));
    _entity_names.erase(rc::entity_pid(it->first));
    it = _entity_built.erase(it);
    _entity_dirty = true;
  }
  // The entity view: the room's entities at scale, as a scene draws its own world's.
  if (!_models)
    _models = make_vehicle_model_cache();
  if (!_entity_view)
    _entity_view = std::make_unique<entity_view>("room_entities");
  if (entities.revision() != _entity_view_rev || _entity_view->pending_settled(_app, *_models)) {
    _entity_view_rev = entities.revision();
    std::vector<entity_draw_info> infos;
    for (const std::uint64_t id : shown) {
      const rc::room_entity *e = entities.find(id);
      if (!e)
        continue; // no identity yet: a node of its own
      // A boat as a car: its model fitted to its length overall, its keel on its hull's bottom (the
      // identity's fit_length and base_z); its box look the box, as its own node draws it here
      // (the relay sends no hull).
      entity_draw_info d;
      d.id = id;
      d.archetype = e->archetype;
      d.team = e->team;
      d.color = e->color;
      d.color2 = e->color2;
      d.look = entity_look(*e);
      d.shape = entity_shape(*e);
      d.base_z = e->base_z;
      d.fit_length = e->fit_length;
      cvc::physics::pose p;
      if (entities.pose(id, p)) {
        d.position = {p.position.x, p.position.y, p.position.z};
        d.has_position = true;
      }
      infos.push_back(std::move(d));
    }
    _entity_view->set_entities(sg, *_models, infos);
  }
  std::set<std::uint64_t> followed = followed_entity_ids(_app, _prefix);
  // The main camera following one by its name (entity_alias) follows it as by its node id.
  const std::string track = cvc::ariadne::read_or<std::string>(
      _app, cvc::ariadne::resolve_bind(_prefix, "viewers.main.camera.track.target"), "");
  const std::string head = entity_alias("");
  const std::string by_name = track.rfind(head, 0) == 0 ? track.substr(head.size()) : "";
  for (const rc::room_entity &e : entities.entities()) {
    if (!_self.empty() && e.driver == _self)
      followed.insert(e.id); // the vehicle this client drives
    if (!by_name.empty() && e.name == by_name)
      followed.insert(e.id);
  }
  _entity_view->promote(_view.renderer(), followed);
  for (const std::uint64_t id : shown) {
    rc::room_entity fallback;
    fallback.id = id;
    const rc::room_entity *found = entities.find(id);
    const rc::room_entity &e = found ? *found : fallback;
    const std::string node = entity_node_id(id);
    if (!_entity_view->drawn_as_node(id)) { // drawn by the entity view's meshes
      if (_entity_built.erase(id)) {
        sg.removeGraphics(node);
        _entity_dirty = true;
      }
      _entity_posed.erase(id);
      _heads.erase(rc::entity_pid(id));
      _entity_names.erase(rc::entity_pid(id));
      continue;
    }
    // What its node is built from: a change (its identity replicating, another archetype)
    // rebuilds it.
    char key[512];
    std::snprintf(key, sizeof key,
                  "%s|%.4g,%.4g,%.4g|%.4g,%.4g,%.4g|%.4g,%.4g,%.4g|%.4g,%.4g,%.4g|%s",
                  e.archetype.c_str(), e.color[0], e.color[1], e.color[2], e.color2[0], e.color2[1],
                  e.color2[2], e.size[0], e.size[1], e.size[2], e.wheels[0], e.wheels[1],
                  e.wheels[2], (e.look.path + "|" + std::to_string(e.fit_length)).c_str());
    const auto built = _entity_built.find(id);
    if (built == _entity_built.end() || built->second != key) {
      if (built != _entity_built.end())
        sg.removeGraphics(node);
      const vehicle_shape shape = entity_shape(e);
      const cvc::ariadne::vehicle_look look = entity_look(e);
      cvc::ariadne::Scene one;
      one.nodes.push_back(vehicle_scene_node(node, look, shape, e.color.data(), e.color2.data()));
      realize_scene(sg, one, _prefix, &_warnings);
      if (look.kind == "file" && look.fit) {
        if (!_models)
          _models = make_vehicle_model_cache();
        std::shared_ptr<GraphicsNode> group = sg.getGraphics(node);
        vehicle_shape fit = shape; // a boat's model spans its overall length, not its hull's box
        if (e.fit_length > 0.0)
          fit.length = e.fit_length;
        if (!group || !attach_vehicle_model(sg.appContext(), *_models, *group, node + "_mesh", look,
                                            fit, e.base_z, e.color.data(), &_warnings)) {
          sg.removeGraphics(node); // the model would not read: its box
          cvc::ariadne::vehicle_look box;
          box.kind = "box";
          cvc::ariadne::Scene again;
          again.nodes.push_back(
              vehicle_scene_node(node, box, shape, e.color.data(), e.color2.data()));
          realize_scene(sg, again, _prefix, &_warnings);
        }
      }
      _entity_built[id] = key;
      _entity_posed.erase(id); // a node built again starts unposed
      _entity_dirty = true;    // another node: the tagged list holds the old one
    }
    cvc::physics::pose p;
    if (!entities.pose(id, p))
      continue;
    double m[16];
    pose_matrix(p.rotation, p.position.x, p.position.y, p.position.z, m);
    const auto posed = _entity_posed.find(id);
    bool moved = posed == _entity_posed.end();
    for (int i = 0; !moved && i < 16; ++i)
      moved = std::fabs(m[i] - posed->second[i]) > kPoseEpsilon;
    if (moved) {
      std::copy(m, m + 16, _entity_posed[id].begin());
      if (std::shared_ptr<GraphicsNode> g = sg.getGraphics(node))
        g->setPoseMatrix(m);
    }
    const std::string pid = rc::entity_pid(id);
    _heads[pid] = cvc::physics::vec3{p.position.x, p.position.y,
                                     p.position.z + 0.5 * e.size[2] + kLabelAboveTop};
    _entity_names[pid] = e.name;
  }
  const std::vector<std::uint64_t> &posed = _entity_view->posed_ids();
  double m[16];
  for (std::size_t k = 0; k < posed.size(); ++k) {
    cvc::physics::pose p;
    if (!entities.pose(posed[k], p))
      continue;
    cvc::physics::pose_matrix(p, m);
    _entity_view->pose(k, m);
  }
  _entity_view->draw();
  sync_entity_addresses(entities);
}

void room_view::set_entity_tags(std::vector<std::string> tags) {
  if (tags == _entity_tags)
    return;
  _entity_tags = std::move(tags);
  _entity_dirty = true;
}

void room_view::sync_entity_addresses(const cvc::ariadne::entity_playout &entities) {
  namespace rc = cvc::ariadne::conference;
  SceneGraph &sg = _view.scene();
  // The names: entity:<name> on each own node's entity_<id> (the lower id of two of one name).
  std::map<std::string, std::string> aliases;
  for (const auto &kv : _entity_built) {
    const rc::room_entity *e = entities.find(kv.first);
    if (e && !e->name.empty())
      aliases.emplace(entity_alias(e->name), entity_node_id(kv.first));
  }
  for (const auto &kv : _entity_aliases) {
    const auto now = aliases.find(kv.first);
    // Gone, or another node's now; cleared only while it still names ours.
    if ((now == aliases.end() || now->second != kv.second) && sg.aliasTarget(kv.first) == kv.second)
      sg.clearAlias(kv.first);
  }
  for (const auto &kv : aliases)
    if (sg.aliasTarget(kv.first) != kv.second)
      sg.setAlias(kv.first, kv.second);
  _entity_aliases = std::move(aliases);
  // The tags: each own node's, with its team.
  for (const auto &kv : _entity_built) {
    const rc::room_entity *e = entities.find(kv.first);
    const int team = e ? e->team : 0;
    const auto was = _entity_teams.find(kv.first);
    if (was == _entity_teams.end() || was->second != team) {
      _entity_teams[kv.first] = team;
      _entity_dirty = true;
    }
  }
  for (auto it = _entity_teams.begin(); it != _entity_teams.end();)
    it = _entity_built.count(it->first) ? std::next(it) : _entity_teams.erase(it);
  if (!_entity_dirty)
    return;
  _entity_dirty = false;
  _entity_tagged->clear();
  if (_entity_tags.empty())
    return; // untagged: in every view, as before
  for (const auto &kv : _entity_built) {
    SceneTaggedNode t;
    t.id = entity_node_id(kv.first);
    t.tags = _entity_tags;
    t.tags.push_back("team" + std::to_string(_entity_teams[kv.first]));
    t.node = sg.getGraphics(t.id);
    _entity_tagged->push_back(std::move(t));
  }
}

entity_view_stats room_view::entity_stats() const {
  return _entity_view ? _entity_view->stats() : entity_view_stats{};
}

std::vector<std::uint64_t> room_view::entity_ids() const {
  std::vector<std::uint64_t> out;
  for (const auto &kv : _entity_built)
    out.push_back(kv.first);
  return out;
}

std::vector<std::string> room_view::avatar_pids() const {
  std::vector<std::string> out;
  for (const auto &kv : _avatars)
    out.push_back(kv.first);
  return out;
}

bool room_view::self_position(double out[3]) const {
  if (!_have_self)
    return false;
  out[0] = _self_pos[0], out[1] = _self_pos[1], out[2] = _self_pos[2];
  return true;
}

bool room_view::pick_ground(int x, int y, double ground_z, double out[3]) const {
  vtkRenderer *r = _view.renderer();
  if (!r)
    return false;
  // The pixel's ray: its points on the near (depth 0) and far (depth 1) planes, in world space.
  double ends[2][3];
  for (int i = 0; i < 2; ++i) {
    r->SetDisplayPoint(static_cast<double>(x), static_cast<double>(y), static_cast<double>(i));
    r->DisplayToWorld();
    const double *w = r->GetWorldPoint();
    if (std::fabs(w[3]) < 1e-12)
      return false;
    ends[i][0] = w[0] / w[3], ends[i][1] = w[1] / w[3], ends[i][2] = w[2] / w[3];
  }
  const double dz = ends[1][2] - ends[0][2];
  if (std::fabs(dz) < 1e-12) // parallel to the ground
    return false;
  const double t = (ground_z - ends[0][2]) / dz;
  if (t < 0.0) // the plane is behind the camera
    return false;
  for (int k = 0; k < 3; ++k)
    out[k] = ends[0][k] + t * (ends[1][k] - ends[0][k]);
  out[2] = ground_z;
  return true;
}

void room_view::draw_labels() const {
#ifdef CVC_ENABLE_IMGUI
  vtkRenderer *r = _view.renderer();
  if (!r || !ImGui::GetCurrentContext())
    return;
  const float h = ImGui::GetIO().DisplaySize.y;    // the window's height in display pixels
  ImDrawList *dl = ImGui::GetBackgroundDrawList(); // under the UI's windows
  for (const auto &kv : _heads) {
    if (kv.first == _self) // you are the gold one; your own name would only cover the view
      continue;
    const cvc::physics::vec3 &w = kv.second;
    r->SetWorldPoint(w.x, w.y, w.z, 1.0);
    r->WorldToDisplay();
    const double *d = r->GetDisplayPoint();
    if (d[2] < 0.0 || d[2] > 1.0) // behind the camera (or past the far plane)
      continue;
    std::string text = kv.first; // an avatar's roster name, an entity's own, else its pid
    if (const auto nm = _names.find(kv.first); nm != _names.end() && !nm->second.empty())
      text = nm->second;
    else if (const auto en = _entity_names.find(kv.first);
             en != _entity_names.end() && !en->second.empty())
      text = en->second;
    const ImVec2 sz = ImGui::CalcTextSize(text.c_str());
    // VTK's display origin is bottom-left, ImGui's top-left.
    const ImVec2 at(static_cast<float>(d[0]) - 0.5f * sz.x, h - static_cast<float>(d[1]) - sz.y);
    dl->AddText(ImVec2(at.x + 1.0f, at.y + 1.0f), IM_COL32(0, 0, 0, 200), text.c_str());
    dl->AddText(at, IM_COL32(255, 255, 255, 235), text.c_str());
  }
  // The get-in prompt: its text in a dark pill, a ring before it that fills as the key is held.
  if (!_prompt.empty()) {
    r->SetWorldPoint(_prompt_at.x, _prompt_at.y, _prompt_at.z, 1.0);
    r->WorldToDisplay();
    const double *d = r->GetDisplayPoint();
    if (d[2] >= 0.0 && d[2] <= 1.0) {
      const ImVec2 sz = ImGui::CalcTextSize(_prompt.c_str());
      const float ring = sz.y * 0.6f, pad = sz.y * 0.4f;
      const float w = 2.0f * ring + pad + sz.x;
      const ImVec2 at(static_cast<float>(d[0]) - 0.5f * w, h - static_cast<float>(d[1]) - sz.y);
      dl->AddRectFilled(ImVec2(at.x - pad, at.y - pad), ImVec2(at.x + w + pad, at.y + sz.y + pad),
                        IM_COL32(0, 0, 0, 170), sz.y);
      const ImVec2 c(at.x + ring, at.y + 0.5f * sz.y);
      dl->AddCircle(c, ring, IM_COL32(255, 255, 255, 90), 24, 2.0f);
      if (_prompt_progress > 0.0) {
        constexpr float kTop = -1.5707963f, kTurn = 6.2831853f;
        dl->PathArcTo(c, ring, kTop,
                      kTop + kTurn * static_cast<float>(std::min(_prompt_progress, 1.0)), 24);
        dl->PathStroke(IM_COL32(255, 215, 90, 255), 0, 3.0f);
      }
      dl->AddText(ImVec2(at.x + 2.0f * ring + pad, at.y), IM_COL32(255, 255, 255, 240),
                  _prompt.c_str());
    }
  }
#endif
}

} // namespace ariadne
} // namespace gl
} // namespace cvc
