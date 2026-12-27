#ifndef CVC_GL_ARIADNE_ROOM_VIEW_H
#define CVC_GL_ARIADNE_ROOM_VIEW_H

// The conference room in 3D (ARIADNE_CONFERENCE_ROADMAP.md §5g, H1 slice 6): the client side of
// the server-authoritative shared scene and the avatars.
//
//   * The room scene (conf.rooms.<room>.scene.*, cvc::ariadne::conference::room_scene) is realized
//     into the viewer's SceneGraph with realize_scene, and re-realized whenever its revision
//     changes. Its node and light ids are prefixed "room_" so they never collide with the hosting
//     document's own scene.
//   * One marker per participant of a CLIENT holon (cvc::ariadne::client_pump keeps the holon in
//     step with the replicated room), posed every frame at holon::display_pose: predicted for the
//     local avatar, a smooth walk between samples for a peer. A reconcile jump on the local avatar
//     (holon::take_correction) is eased out over `correction_tau`, so a server correction reads
//     as a glide rather than a jump. A participant whose pose is not known yet
//     (holon::pose_known: in the roster, no sample so far) has no marker and no label, rather
//     than one standing at the origin; the local avatar's marker appears at its first pose, not
//     gliding in from the origin it was predicted at before that.
//   * Each marker carries a dark visor on its front face, so its facing (the pose rotation, from
//     the participant's intent.yaw) reads at a glance; each peer's display name floats above it
//     (draw_labels, from the host's ImGuiOverlay scene-draw callback).
//   * Every marker is drawn as its participant chose to look (room_avatar.h: a colour and an
//     accessory from the relay's catalog, resolved the same way on every client), the local
//     avatar included: you see yourself as everyone else sees you. A changed choice or catalog
//     rebuilds the marker.
//   * A humanoid (humanoid@1, ARIADNE_WORLDS.md section 18.12) is drawn as its skeleton rather than
//     the box: the robot's links as boxes (humanoid_pose.h: humanoid_bones, the G1's kinematics
//     with no MuJoCo), in its look's colours (the head, hands and feet in the visor's), standing on
//     the shown pose. The joints are the holon's own robot's where it runs one (a host's local
//     holon, a client that predicts with it), else the joint blocks the relay sends in the pose
//     stream (about 30 Hz), played out a little behind as a peer's root is and eased between
//     blocks, so the limbs move every frame (holon::shown_humanoid_pose). A newest block 2 s
//     older than the holon's clock is a robot no longer (the room's rules changed): the box again.
//   * A swimmer (walker@2, ARIADNE_WORLDS.md section 18.10.3, OW9d) is drawn lying forward along
//     its facing while it swims across, upright while it wades or treads water: swim_pitch eases
//     the marker between the two, and avatar_marker_matrix lays it with its top where the floating
//     box's top is, a head just out. The local avatar's motion is its prediction's
//     (holon::motion), a peer's what the relay publishes (room_avatar.h: read_avatar_motion).
//   * A humanoid whose archetype names a skin (avatar_archetype::skin) is drawn as that character
//     rather than its robot's boxes, where this host has the file (find_avatar_skin): one mesh
//     carried by the robot's bodies on the same joints (humanoid_skin.h: pose_humanoid_skin),
//     coloured by the skin's texture, else its look's body colour. A skin this host has not, or one
//     that will not load or pose, is the boxes, with a warning (once).
//   * Third-person controls: intent_from_keys turns held WASD / arrow keys into forward / back /
//     strafe relative to the avatar's FACING; the host turns the avatar by a click on the scene
//     (pick_ground -> face that point). self_position is where the host keeps the orbit centre.
//   * The room's mesh objects (a URI source with enough triangles to gain from it; see
//     RealizeOptions) are realized as LOD ladders: full detail at once, the coarser rungs once a
//     background build lands, and each frame one rung per object, chosen from the view's camera
//     (SceneGraph::selectLOD). Their pyramids are kept for the room_view's whole life, so a
//     re-realize on a revision change attaches them again without rebuilding, and one asset shown
//     by many objects is built once. The default room's plane and box are a handful of triangles:
//     there, LOD does nothing.
//   * The relay's world (ARIADNE_WORLDS.md section 18.10, OW9e): given the client's world_replica
//     (holon_sync.h), the generated worlds and the sea the relay's document runs are drawn too, not
//     only simulated. A generated_world node of the world on is a `source: { data }` node on the
//     replica's own dataset of it (world_replica::dataset_path: the world its physics stands on,
//     drawn with the generated world's renderer, world_nodes.h, with no second copy) carrying the
//     node's look, water and underside; a water node is the document's, without its body (the
//     replica's physics has the sea), over the terrain the replica's physics has. Their ids are
//     prefixed "room_world_". The water keeps the relay's sea and time once the host shows them
//     (show_relay_seas, under the same bind prefix), so the waves drawn are the waves the holon
//     floats on. A node the hosting document draws itself (its own node of the same id: a client
//     of terrain_lab running terrain_lab) is left to it. Drawn again when the replica builds
//     another document, switches world, or its ground changes (a Regenerate).
//
// Owner/render thread, like the SceneGraph it draws into.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cvc/ariadne/avatar_sim.h>             // avatar_intent
#include <cvc/ariadne/conference/room_avatar.h> // avatar_catalog, avatar_look
#include <cvc/ariadne/humanoid_pose.h>          // humanoid_pose: a humanoid's skeleton
#include <cvc/ariadne/humanoid_skin.h>          // humanoid_skin: a character over it
#include <cvc/ariadne/section.h>                // section_stamp
#include <cvc/gl/ariadne/entity_view.h>         // the entities at scale
#include <cvc/gl/ariadne/scene_tagged.h>        // entity_tagged: the entities' nodes, tagged
#include <cvc/lod/select.h>                     // quality_preset
#include <cvc/physics/types.h>      // vec3
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace cvc {
class app;
class image;
namespace ariadne {
class entity_playout;
class holon;
class world_replica;
} // namespace ariadne
namespace gl {
class SceneRenderer;
class LodPyramidCache;
struct lod_stats;
namespace ariadne {
struct RealizedScene;
struct vehicle_model_cache; // vehicle_view.h: the models it fits

// The local avatar's intent from the held movement keys, relative to its facing YAW (radians about
// +Z from +X, Z-up): W/S walk forward/back along the facing, A/D strafe left/right of it (right is
// forward x up). Diagonals are normalized (never faster than `speed`); opposing keys cancel. The
// intent carries `yaw`, so the avatar keeps facing it while it walks or strafes.
cvc::ariadne::avatar_intent intent_from_keys(bool forward, bool back, bool left, bool right,
                                             double yaw, double speed);
// The same from a stick (control_resolver::walk_axes): FORWARD and RIGHT shares in [-1, 1], the
// walk as fast as the stick is pushed (a full push, or a key, at `speed`; never faster).
cvc::ariadne::avatar_intent intent_from_axes(double forward, double right, double yaw,
                                             double speed);

// A swimmer's pitch (radians: 0 upright, pi/2 lying forward), eased toward lying while MOTION is
// swimming at SPEED over 0.4 m/s across, toward upright otherwise, by 1 - e^(-DT/0.25 s) of the way
// each call. SPEED is what it asks for (our own avatar's intent) or, for a peer, how fast its shown
// pose moves: over what a floating body drifts with the waves, well under a swimmer's 1 m/s.
double swim_pitch(double pitch, cvc::ariadne::avatar_motion motion, double speed, double dt);
// The row-major pose matrix of an avatar's marker (the box, centred on its origin) whose feet are
// at FEET, of BODY, pitched forward about its right by PITCH: upright, its centre half its height
// up; lying, its top where an upright floating box's top is (its centre half its width under it).
void avatar_marker_matrix(const cvc::physics::pose &feet, const cvc::ariadne::avatar_body &body,
                          double pitch, double m[16]);

// The camera's heading on a Z-up ground as a yaw (radians about +Z from +X): the view direction
// (eye -> focal) flattened onto the ground. A camera looking straight down has none: +Y (pi/2).
double heading_yaw(const double eye[3], const double focal[3]);

// The room's entities (room_entities.h: the vehicles the relay's document runs), drawn by
// update_entities from a client's playout of them (holon_sync.h).
class room_view {
public:
  // Draws ROOM's scene and SELF_PID's view of the avatars into `view`'s SceneGraph. BIND_PREFIX is
  // the state prefix realize_scene resolves binds against (the host's, e.g. sg.getStatePrefix()).
  room_view(SceneRenderer &view, cvc::app &app, std::string room, std::string self_pid,
            std::string bind_prefix);
  // Removes every node it created, then waits for the LOD build still running, if any (queued
  // ones are cancelled).
  ~room_view();
  room_view(const room_view &) = delete;
  room_view &operator=(const room_view &) = delete;

  // Once per frame, after client_pump advanced the holon: re-realize the room scene if its
  // revision changed, hand finished LOD builds to the objects waiting for them, add/remove avatar
  // markers to match the holon's participants and pose them, then choose each LOD object's rung
  // from the camera as it stands now (so call it before rendering the frame). wall_dt (seconds)
  // paces the correction easing. With WORLD (the replica client_pump pumped this frame), the
  // relay's generated worlds and sea are drawn as well, and ticked (see the header); without it,
  // or until it is ready, none are.
  void update(cvc::ariadne::holon &h, double wall_dt,
              const cvc::ariadne::world_replica *world = nullptr);
  // The relay's world as drawn: the "room_world_" node ids it realized (none without a ready
  // replica), and whether its generated worlds are still going in (their dataset's job, a piece at
  // a time).
  const std::vector<std::string> &world_ids() const { return _world_ids; }
  bool world_busy() const;
  // Run its generated worlds' drawing to its end now (tests, a snapshot that waits for a settled
  // frame). Returns how many show a world.
  int finish_world();

  // Per-frame LOD for the room's mesh objects. ENABLED is the view SceneGraph's own switch
  // (SceneGraph::setLODEnabled), so it covers every LOD node of that scene: off pins each one to
  // rung 0, full detail -- the A/B toggle. update() runs the selection pass either way; while off,
  // the pass is what holds the pin. PRESET is the screen-error budget (cvc::lod::preset_view).
  // Until this is called the switch is as the host left it (on, by default) and the preset is
  // balanced natively, aggressive under Emscripten (the wasm profile).
  void set_lod(bool enabled, cvc::lod::quality_preset preset);

  // What the last update()'s LOD selection did (SceneGraph::selectLOD's stats: the rung histogram,
  // the rung changes, drawn vs full-detail triangles). All zero when that update had no LOD object
  // to select, or no camera to select from yet.
  const cvc::gl::lod_stats &lod_stats() const;

  // LOD pyramid builds started over this view's life: one per distinct mesh, however many objects
  // show it and however often the scene is re-realized.
  std::size_t lod_builds() const;

  // Where the local avatar is shown (the eased display position, at the marker's feet). False
  // until the holon has the local avatar with a known pose.
  bool self_position(double out[3]) const;
  // Show or hide our own avatar (the box, its visor and what it wears). A third-person camera that
  // comes inside it -- looking straight up from just above the floor -- hides it rather than show
  // its inside. Shown by default; applied from the next update().
  void set_self_visible(bool visible) { _self_visible = visible; }
  // The participants who are driving a vehicle (ARIADNE_WORLDS.md section 18.6): their pose is the
  // vehicle's, so their markers are hidden (they are in it) and carry no name. Applied from the
  // next update().
  void set_riders(std::set<std::string> pids) { _riders = std::move(pids); }
  // The document the host draws itself, by the SHA-256 of its bytes (conference::file_sha256): a
  // world link's. When the room's world_source has the same SHA-256, the relay built the room's
  // scene from that document (it is the scene's only writer), so the host already draws all of
  // it: the room draws none of its scene (objects, lights, lighting rigs, background, chrome).
  // Decided at each update() until the room first draws its scene: while the room has no
  // world_source yet, no scene is drawn, so the first scene drawn is already the right one.
  // Once it has drawn one it goes on drawing the room's scene, whatever the document: taking it
  // down would take the host's own rig lights with it (they share names) and leave the room's
  // background. A server program's read scope must therefore send world_source with the scene
  // (ARIADNE.md 9.8.5), or the room draws no scene. "" (the default): the room draws its scene.
  // Its avatars and entities are drawn either way.
  void set_host_document(const std::string &sha256) {
    if (sha256 != _host_sha256) {
      _host_sha256 = sha256;
      if (!_drew_scene) // decided again at the next update(); a drawn scene is not touched
        _realized_stamp = {};
    }
  }
  // Whether the room's scene is the host's own document's, which the room does not draw
  // (set_host_document).
  bool host_draws_scene() const { return _host_draws_scene; }
  // How many of the room's entities are drawn as nodes of their own now.
  std::size_t entity_nodes() const { return _entity_built.size(); }

  // The get-in prompt (section 18.6) over a vehicle: TEXT ("E  Drive humvee") at world point AT,
  // with a ring that fills as the key is held (PROGRESS in [0, 1]); empty text shows none. Drawn
  // by draw_labels.
  void set_prompt(std::string text, double progress, const cvc::physics::vec3 &at) {
    _prompt = std::move(text);
    _prompt_progress = progress;
    _prompt_at = at;
  }

  // The point on the horizontal plane z = GROUND_Z under display pixel (X, Y) (VTK display
  // coordinates, origin bottom-left, as CameraController::takeClick reports). False when the ray
  // through the pixel misses the plane (parallel to it, or the plane is behind the camera).
  bool pick_ground(int x, int y, double ground_z, double out[3]) const;

  // Draw each peer's display name above its marker, into the current ImGui frame's background
  // draw list -- over the 3D view, under the UI's windows (call it from inside the frame, e.g.
  // ImGuiOverlay::setSceneDrawCallback, which runs even while the panels are hidden). Names come
  // from the room roster; a peer with no name shows its pid. Skips markers behind the camera. A
  // no-op without CVC_ENABLE_IMGUI.
  void draw_labels() const;

  // The stamp of the room scene currently realized (rev 0 = none yet). It re-realizes when the
  // tree's is not the same(): a new revision, or a restarted relay's under a new epoch.
  const cvc::ariadne::section_stamp &realized_stamp() const { return _realized_stamp; }

  // Non-fatal realize warnings since the last call (a missing mesh, ...), then cleared.
  std::vector<std::string> take_warnings();

  // The pids that have an avatar marker right now, in pid order.
  std::vector<std::string> avatar_pids() const;

  // Once per frame, after the playout's pump: each entity it shows drawn as its vehicle (the box
  // look of vehicle_view: chassis, cabin and four wheels, sized from its identity, in its two
  // colours), built again when its identity changes, posed where the playout shows it (the
  // chassis's centre, its heading), with its name among draw_labels'. An entity with no identity
  // yet is drawn with the defaults until its identity replicates. Past 32 of them they are drawn
  // at scale, as a scene draws its own world's (entity_view.h, the implicit layer under
  // `room_entities`): one mesh per archetype, the nearest 8 and the one this client drives (or a
  // camera follows) promoted to nodes of their own.
  void update_entities(const cvc::ariadne::entity_playout &entities);
  // Each entity drawn as a node of its own is addressed by its name too: update_entities keeps
  // the SceneGraph alias "entity:<name>" (entity_alias, SceneGraph::setAlias) on its
  // entity_<id> node, so a camera's track: "entity:ALPHA 1" follows that vehicle across the
  // relay's rebuilds of its world, which give it another id. The alias goes when the node goes
  // (the entity leaves, or is drawn at scale again) or the entity takes another name; of two
  // entities with one name, the lower id has it. Past 32 entities, one the main camera's
  // track.target names this way is promoted to a node of its own, as entity_<id> is.
  static std::string entity_alias(const std::string &name) { return "entity:" + name; }
  // The view tags its entities' own nodes carry (default none: they are untagged, in every
  // viewport, and override: reaches them only by id). With TAGS, each entity_<id> node is listed
  // in entity_tagged with TAGS plus "team<N>", its team (team0 when it has none set), for a
  // host to hand to AriRuntime::set_scene_extras: a viewport's show: / hide: and override: then
  // reach them by tag. The batch drawn at scale (`room_entities`, past 32 of them) is never
  // tagged: a transform: override would scale the batch, the positions in it too.
  void set_entity_tags(std::vector<std::string> tags);
  // The entities' own nodes with their tags ({id: entity_<id>, tags, node}), none without
  // set_entity_tags; built again when the nodes or their teams change, and emptied when this view
  // goes (the list outlives it only as long as a holder keeps it).
  std::shared_ptr<const std::vector<SceneTaggedNode>> entity_tagged() const {
    return _entity_tagged;
  }
  // The entities drawn as nodes of their own right now, by id.
  std::vector<std::uint64_t> entity_ids() const;
  // What the entity view drew in the last update_entities.
  entity_view_stats entity_stats() const;
  static std::string entity_node_id(std::uint64_t id) { return "entity_" + std::to_string(id); }

  // The look PID's marker was last built with (its body colour, its accessory's parts); false if
  // PID has no marker.
  bool avatar_look(const std::string &pid, cvc::ariadne::conference::avatar_look &out) const;
  // The skeleton PID is drawn as ("g1"), or "" while it is drawn as its box.
  std::string avatar_skeleton(const std::string &pid) const;
  static std::string bone_node_id(const std::string &pid, std::size_t i) {
    return avatar_node_id(pid) + "_bone" + std::to_string(i);
  }
  // The skin file PID is drawn with (its archetype's, as found here), or "" while it is not.
  std::string avatar_skin(const std::string &pid) const;
  static std::string skin_node_id(const std::string &pid) { return avatar_node_id(pid) + "_skin"; }

  // The SceneGraph node ids room_view uses, for hosts and tests.
  static std::string object_node_id(const std::string &id) { return "room_" + id; }
  static std::string world_node_id(const std::string &id) { return "room_world_" + id; }
  static std::string avatar_node_id(const std::string &pid) { return "avatar_" + pid; }

  // Seconds over which a local reconcile correction is eased out (1/e).
  double correction_tau = 0.12;

private:
  void sync_scene();
  void clear_scene();
  void sync_world(const cvc::ariadne::world_replica *world, double wall_dt);
  void clear_world();
  void sync_avatars(cvc::ariadne::holon &h, double wall_dt);
  void sync_looks(const std::vector<std::string> &pids);
  void build_marker(const std::string &pid, const cvc::ariadne::conference::avatar_look &look,
                    const cvc::ariadne::avatar_body &body);
  void remove_marker(const std::string &pid);
  // humanoid@1: PID's joints this frame (holon::shown_humanoid_pose, while they are fresh), and
  // its skeleton's boxes, built in LOOK's colours and removed.
  bool joints_of(cvc::ariadne::holon &h, const std::string &pid, cvc::ariadne::humanoid_pose &out);
  void build_skeleton(const std::string &pid, const std::string &skeleton,
                      const cvc::ariadne::conference::avatar_look &look);
  void remove_skeleton(const std::string &pid);
  // humanoid@1: the skin PID's archetype names, found here and loaded once for every pid that
  // wears it (null: none, or one this host has not or that would not load; the boxes); and PID's
  // skin mesh, drawn on POSE at FEET (false, and none, when it will not pose there).
  struct loaded_skin {
    std::string path; // "" none here
    std::shared_ptr<const cvc::ariadne::humanoid_skin> skin;
    std::shared_ptr<const cvc::image> texture; // null: the look's body colour
  };
  const loaded_skin *skin_of(cvc::ariadne::holon &h, const std::string &pid);
  bool draw_skin(const std::string &pid, const loaded_skin &skin,
                 const cvc::ariadne::humanoid_pose &pose, const cvc::physics::vec3 &feet,
                 const cvc::ariadne::conference::avatar_look &look);
  void remove_skin(const std::string &pid);
  void sync_names();
  void select_lod();

  SceneRenderer &_view;
  cvc::app &_app;
  std::string _room, _self, _prefix;
  cvc::ariadne::section_stamp _realized_stamp;
  std::unique_ptr<RealizedScene> _realized; // owns the scene's light rigs while shown
  std::vector<std::string> _scene_ids;      // the realized room nodes + lights, to remove
  // The relay's world as drawn (sync_world): its realized nodes, their ids and what they were
  // realized from (the replica's document, world on, nodes and grounds' revisions).
  std::unique_ptr<RealizedScene> _world_realized;
  std::vector<std::string> _world_ids;
  std::string _world_key;
  // The mesh objects' pyramids, across re-realizes. It holds the nodes weakly and starts its build
  // thread only when the first mesh needs a build.
  std::unique_ptr<LodPyramidCache> _lod_cache;
  std::unique_ptr<cvc::gl::lod_stats> _lod_stats; // the last update's selection
  cvc::lod::quality_preset _lod_preset;
  std::map<std::string, cvc::ariadne::conference::avatar_look>
      _avatars;                    // pid -> look it was built with
  // pid -> the body its marker was built with (holon::avatar_body_of: its person's, a G1's among
  // people).
  std::map<std::string, cvc::ariadne::avatar_body> _bodies;
  // pid -> the pose matrix its marker shows (sync_avatars re-poses it only once it has moved).
  std::map<std::string, std::array<double, 16>> _posed;
  // pid -> the skeleton it is drawn as, and its boxes' pose matrices as shown.
  std::map<std::string, std::string> _skeletons;
  std::map<std::string, std::vector<std::array<double, 16>>> _bones_posed;
  // The skins archetypes have named (by file and texture), as found and loaded here; and pid ->
  // the one it is drawn with and the pose it shows (re-posed only once that moves).
  std::map<std::string, loaded_skin> _skin_files;
  struct shown_skin {
    const loaded_skin *file = nullptr;
    cvc::ariadne::humanoid_pose pose;
    cvc::physics::vec3 feet;
  };
  std::map<std::string, shown_skin> _skins;
  std::set<std::string> _skin_refused; // skin files that would not pose: warned of once
  // What each participant wears: the room's catalog (re-read when its revision moves) and each
  // pid's resolved look, re-read a few times a second like the names.
  cvc::ariadne::conference::avatar_catalog _catalog;
  std::uint64_t _catalog_rev = 0;
  std::map<std::string, cvc::ariadne::conference::avatar_look> _looks;
  int _looks_age = 0;                               // frames until _looks is re-read
  std::map<std::string, std::string> _names;        // pid -> display name (the roster), for labels
  std::map<std::string, cvc::physics::vec3> _heads; // pid -> where its label goes (world)
  int _names_age = 0;                               // frames until _names is re-read
  cvc::physics::vec3 _self_offset{0.0, 0.0, 0.0};   // easing offset on the local avatar
  // How each avatar is drawn in the water (swim_pitch): its motion (a peer's re-read with the
  // looks), its pitch, and its speed across from the shown pose's frame-to-frame move.
  struct swim_shown {
    cvc::ariadne::avatar_motion motion = cvc::ariadne::avatar_motion::walking;
    double pitch = 0.0, speed = 0.0;
    cvc::physics::vec3 last{0.0, 0.0, 0.0};
    bool have = false;
  };
  std::map<std::string, swim_shown> _swim;
  int _motions_age = 0; // frames until the peers' motions are re-read
  bool _have_self = false;
  bool _self_visible = true; // set_self_visible
  std::string _host_sha256;  // set_host_document
  bool _host_draws_scene = false; // host_draws_scene: the room's scene is the host's document's
  bool _drew_scene = false;       // the room has drawn its scene: the host decision is kept
  std::set<std::string> _riders; // set_riders
  std::string _prompt;           // set_prompt
  double _prompt_progress = 0.0;
  cvc::physics::vec3 _prompt_at{0.0, 0.0, 0.0};
  double _self_pos[3] = {0.0, 0.0, 0.0};
  std::vector<std::string> _warnings;
  // The entities drawn: id -> the identity its node was built with (a change rebuilds it), the pose
  // matrix it shows, and its name for the labels (under its entity pid in _heads).
  std::map<std::uint64_t, std::string> _entity_built;
  std::map<std::uint64_t, std::array<double, 16>> _entity_posed;
  std::map<std::string, std::string> _entity_names;
  // Their names as SceneGraph aliases (entity_alias -> entity_<id>), as last set; the tags their
  // nodes carry, each one's team as tagged, and the tagged list (rebuilt when _entity_dirty).
  std::map<std::string, std::string> _entity_aliases;
  std::vector<std::string> _entity_tags;
  std::map<std::uint64_t, int> _entity_teams;
  std::shared_ptr<std::vector<SceneTaggedNode>> _entity_tagged =
      std::make_shared<std::vector<SceneTaggedNode>>();
  bool _entity_dirty = false;
  void sync_entity_addresses(const cvc::ariadne::entity_playout &entities);
  // The vehicle models fitted for the entities (made with the first one that has a model look).
  std::shared_ptr<vehicle_model_cache> _models;
  // The entities at scale (entity_view.h), made again when the playout's revision moves.
  std::unique_ptr<entity_view> _entity_view;
  std::uint64_t _entity_view_rev = ~std::uint64_t(0);
};

} // namespace ariadne
} // namespace gl
} // namespace cvc

#endif // CVC_GL_ARIADNE_ROOM_VIEW_H
