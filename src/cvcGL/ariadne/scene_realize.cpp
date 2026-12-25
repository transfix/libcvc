#include <algorithm>
#include <array>
#include <boost/any.hpp>
#include <boost/property_tree/json_parser.hpp> // the sdf generator's params
#include <boost/property_tree/ptree.hpp>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cvc/ariadne/bind.h>
#include <cvc/ariadne/data.h>    // source: { data } — a dataset of the document's data: block
#include <cvc/ariadne/doc_coverage.h> // ACV-5 a scene node, realized as it is made
#include <cvc/ariadne/principal.h>    // SH17d-6e a sandboxed caller's generator file
#include <cvc/ariadne/sandbox.h> // sandbox_builtin_mesh: a sandboxed SDF's bunny is no file
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/scene_animation.h>
#include <cvc/ariadne/scene_geometry.h> // a node's mesh from data (core)
#include <cvc/ariadne/scene_wind.h>     // the scene's one wind (O14)
#include <cvc/ariadne/scene_world.h>    // the scene's world: physics and bodies (core)
#include <cvc/ariadne/uri.h> // §13.4 resolve a node source: URI to a local path (temp-file bridge)
#include <cvc/ariadne/web_loading.h>    // report_loading: a page's loading screen
#include <cvc/ariadne/world_people.h>   // its people: their goal keys
#include <cvc/ariadne/world_vehicles.h> // its vehicles: their intents key
#include <cvc/core/app.h>
#include <cvc/core/scene_clocks.h> // a mounted scene's own clock (ARIADNE_SHELL.md 4.4)
#include <cvc/core/world_clock.h> // §9 time: tick_scene drives app.world_clock() for a clock: scene
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/geometry_file_io.h>
#include <cvc/geometry/height_field.h> // a heightfield source is the world's own cvc::height_field
#include <cvc/geometry/mesh_ops.h>     // mesh_ops_available() — source.sdf.algorithm: igl
#include <cvc/geometry/simplify.h>     // generate: mesh decimates with it
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/GraphicsNode.h>
#include <cvc/gl/LabelLayer.h> // label: and entity_labels: (scene_labels.h)
#include <cvc/gl/LightNode.h>
#include <cvc/gl/LodGraphicsNode.h> // RealizeOptions::lod: a mesh node as a LOD ladder
#include <cvc/gl/LodGroupNode.h>    // lod: { rungs }: a ladder of subtrees
#include <cvc/gl/LodPyramidCache.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/StageLighting.h>
#include <cvc/gl/VolRenNode.h>
#include <cvc/gl/VolSliceNode.h>
#include <cvc/gl/VolumeNode.h>
#include <cvc/gl/ariadne/entity_view.h> // the world's vehicles at scale (FL2)
#include <cvc/gl/ariadne/mesh_nodes.h>  // molecule_mesh: a molecule file's surface (mesh generator)
#include <cvc/gl/ariadne/node_data.h>   // a node's data on the state tree, followed
#include <cvc/gl/ariadne/scene_labels.h>
#include <cvc/gl/ariadne/scene_realize.h>
#include <cvc/gl/ariadne/stream_texture_binding.h> // material: { texture: { stream } }
#include <cvc/gl/ariadne/tf_binding.h>    // every volume node's editable transfer-function model
#include <cvc/gl/ariadne/vehicle_view.h>  // the world's vehicles, drawn on their chassis
#include <cvc/gl/ariadne/world_nodes.h>   // a world dataset, drawn with the world renderer
#include <cvc/gl/physics_scene_binding.h> // body: the nodes physics moves
#include <cvc/gl/state_publisher.h>       // a copy's published pose lands before it goes
#include <cvc/gl/world_geometry_nodes.h>  // a dataset's world_geometry, drawn
#include <cvc/image/image.h>              // cvc::read_image — material: { texture: <uri> }
#include <cvc/model/model.h>              // a clip: track poses its node's model
#include <cvc/physics/world.h>            // physics: the scene's rigid-body world
#include <cvc/physics/world_geometry.h>   // ... and its bodies (a data node's body:)
#include <cvc/state/state.h>
#include <cvc/utility/algorithm.h> // cvc::sdf — source: { sdf: { mesh:, dim: } } volume source
#include <cvc/volren/settings.h>
#include <cvc/volslice/settings.h>
#include <cvc/volume/bounding_box.h>
#include <cvc/volume/volume.h>
#include <cvc/world/generated_world.h> // source.heightfield.generator: a cvc::world terrain
#include <exception>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream> // a frame request
#include <stdexcept>
#include <vtkCamera.h>
#include <vtkMatrix4x4.h>
#include <vtkRenderer.h>
#include <vtkSmartPointer.h>

namespace cvc {
namespace gl {
namespace ariadne {

// A repeat: node (§5.4) as realized. Copy k is the template with `{i}` = k
// (cvc::ariadne::scene_node_instance), realized as any node is, beside the others under `parent`
// (the graphics root at the top level). Each copy records what it added to the RealizedScene, so
// it takes that with it when the count drops.
struct SceneRepeatBinding {
  cvc::ariadne::SceneNode spec; // the template, as declared
  cvc::ariadne::SceneRepeatCount source;
  std::string key; // Kind::key: the count's state path, resolved
  cvc::state_key kept; // `key`, kept resolved between frames (bind_key)
  bool top_level = true;
  std::weak_ptr<GraphicsNode> parent; // the copies' parent, below the top level
  struct Copy {
    std::shared_ptr<const cvc::ariadne::SceneNode> spec; // held as long as the copy is
    std::weak_ptr<GraphicsNode> node; // expired: it did not realize (a warning said why)
    std::vector<std::weak_ptr<GraphicsNode>> nodes; // its RealizedScene::nodes entries
    std::set<std::string> visibility, clip;         // its bindings' target paths
    std::size_t ticks_begin = 0, ticks_end = 0;     // its custom_ticks
    std::vector<std::string> created;               // the top-level graphics it made
    std::vector<std::pair<std::string, std::shared_ptr<const cvc::height_field>>> fields;
    std::vector<std::shared_ptr<SceneRepeatBinding>> nested; // the repeat: nodes made in it
  };
  std::vector<Copy> copies;
  bool live = true; // false once its copies went with an outer copy of theirs
  std::set<std::string> warned;
};

// A scene's animation as it plays (animations:, scene_animation.h): its playhead, moved by the
// scene clock's step, and its state keys, <prefix>.animations.<id>.time, .playing and .speed:
// written as it plays and read each frame, so a script seeks, plays, pauses or changes its speed.
// What it wrote last is kept as text, so a value it reads back that differs is a script's.
struct SceneAnimationBinding {
  cvc::ariadne::SceneAnimation anim;
  cvc::ariadne::SceneAnimationPlayhead head;
  std::string time_path, playing_path, speed_path;
  cvc::state_key time_key, playing_key, speed_key;
  std::string time_written, playing_written;
  double last_world = std::numeric_limits<double>::quiet_NaN(); // the clock when it last moved
  double applied = std::numeric_limits<double>::quiet_NaN();    // the time its tracks were set at
  // What each track moves: the nodes it names (found again when the scene's nodes change), or the
  // state key it writes and what it wrote there last.
  struct Target {
    std::vector<std::weak_ptr<GraphicsNode>> nodes;
    std::size_t found_among = static_cast<std::size_t>(-1); // RealizedScene::nodes' size then
    std::string state_path;
    cvc::state_key state_key;
    std::string written;
    // A clip: track: the model its node draws, the clip, and the node's fit:; what it posed last
    // (the points the nodes take, flattened); whether it has said why a node was not posed.
    std::shared_ptr<const cvc::model> model;
    int clip = -1;
    bool fitted = false;
    cvc::ariadne::SceneFit fit;
    std::vector<double> xyz, normal_xyz;
    std::set<const GraphicsNode *> refused;
  };
  std::vector<Target> targets; // one per track
};

namespace {

void warn(std::vector<std::string> *w, const std::string &m) {
  if (w)
    w->push_back(m);
}

// §13.4: resolve a node's source: URI to a local path a reader (read_geometry / cvc::volume) can
// open — file:// in place, any other scheme spilled to an owned temp file. On failure, warn with
// the node id and return an unset ResolvedFile (ok=false); the caller returns early. The returned
// object must stay alive for the whole read (it owns any temp file). A relative path is the
// declaring document's (n.base_dir), or else the working directory's (resolve_node_file).
cvc::ariadne::ResolvedFile resolve_source(cvc::app &app, const cvc::ariadne::SceneNode &n,
                                          std::vector<std::string> *warnings) {
  cvc::ariadne::ResolvedFile rf =
      cvc::ariadne::resolve_node_file(app, n.source_file, n.base_dir, n.sandbox != nullptr);
  if (!rf.ok)
    warn(warnings, "ari: scene node '" + n.id + "': " + rf.error);
  return rf;
}

// A body a node declared (`body:`), recorded while the nodes are realized and added once they all
// are (a body on a terrain needs the terrain's field).
struct pending_body {
  const cvc::ariadne::SceneNode *spec = nullptr; // into the Scene realize_scene was given
  std::shared_ptr<GraphicsNode> node;
};

// --- custom scene node types and shader presets (§ extensibility) ------------
// An app's registered custom scene node types and named GLSL shader presets (the DSL
// `shader: { preset: <name> }`): a document realized on another app sees neither.
struct scene_extensions {
  static constexpr const char *app_slot = "cvc.gl.ariadne.scene-extensions";
  std::mutex m;
  std::map<std::string, NodeRealizer> node_types;
  std::set<std::string> reads_data; // NodeTypeOptions::reads_data
  std::map<std::string, ShaderPreset> shader_presets;
};
NodeRealizer find_node_type(cvc::app &app, const std::string &type) {
  scene_extensions &x = app.slot<scene_extensions>();
  std::lock_guard<std::mutex> lock(x.m);
  const auto it = x.node_types.find(type);
  return it != x.node_types.end() ? it->second : NodeRealizer{};
}
ShaderPreset find_shader_preset(cvc::app &app, const std::string &name) {
  scene_extensions &x = app.slot<scene_extensions>();
  std::lock_guard<std::mutex> lock(x.m);
  const auto it = x.shader_presets.find(name);
  return it != x.shader_presets.end() ? it->second : ShaderPreset{};
}
// Whether `app`'s custom `type` reads its own source: { data } (NodeTypeOptions::reads_data).
bool type_reads_data(cvc::app &app, const std::string &type) {
  scene_extensions &x = app.slot<scene_extensions>();
  std::lock_guard<std::mutex> lock(x.m);
  return x.reads_data.count(type) != 0;
}
bool is_builtin_scene_type(const std::string &t) {
  return t == "geometry" || t == "volume" || t == "volren" || t == "volslice" || t == "group";
}

// Apply a node's `shader:` block to a GeometryNode (GL-specific — the loader only carried it as
// data): the coordinate-shift-scale toggle, then a named preset of the node's app (warn if
// unknown), then the inline vertex/fragment splices. A node with no shader is a no-op.
void apply_shader(GeometryNode &g, const cvc::ariadne::SceneNode &n,
                  std::vector<std::string> *warnings) {
  const cvc::ariadne::SceneShader &sh = n.shader;
  if (!sh.present)
    return;
  if (sh.disable_coord_shift)
    g.disableCoordinateShiftScale();
  if (!sh.preset.empty()) {
    const ShaderPreset preset = find_shader_preset(g.app(), sh.preset);
    if (preset)
      preset(g);
    else
      warn(warnings, "ari: scene node '" + n.id + "': unknown shader preset '" + sh.preset + "'");
  }
  for (const cvc::ariadne::SceneShaderStage &st : sh.vertex)
    g.addVertexShaderReplacement(st.at, st.code);
  for (const cvc::ariadne::SceneShaderStage &st : sh.fragment)
    g.addFragmentShaderReplacement(st.at, st.code);
}

// Apply the shared GraphicsNode transform. Material is GeometryNode-only, handled by
// the caller before this; visibility is handled by apply_visibility below.
void apply_transform(GraphicsNode &node, const cvc::ariadne::SceneNode &n) {
  if (n.has_transform) {
    node.setPosition(n.position[0], n.position[1], n.position[2]);
    node.setRotation(n.rotation[0], n.rotation[1], n.rotation[2]);
    node.setScale(n.scale[0], n.scale[1], n.scale[2]);
  }
}

// Set the node's initial visibility, and — for a bound node — record a binding the
// host will poll. Visibility is driven through the node's OWN `.visible` state key
// (not a direct setVisible), so cvc::state stays authoritative (§9.1) and the node's
// state_object machinery performs the actor flip. `bind_prefix` matches the widget
// Runtime's prefix so a `visible:`/`bind:` pair on the same path share one key.
void apply_visibility(GraphicsNode &node, const cvc::ariadne::SceneNode &n, cvc::app &app,
                      const std::string &bind_prefix,
                      std::vector<cvc::ariadne::SceneVisibilityBinding> &binds) {
  const std::string target = node.stateName("visible");
  if (n.visible_bind.empty()) {
    // Literal `visible: true|false` (or default): write the node key once.
    cvc::ariadne::write<int>(app, target, n.visible_default ? 1 : 0);
    return;
  }
  // Bound `visible: <path>` — resolve, set the node's OWN key from the live source
  // (falling back to the node default while the source is unset), and record the
  // binding for per-frame sync. Read the source WITHOUT seeding it: the scene bind is
  // a follower, so the widget that owns the key (its `def:`) is the sole seeder — the
  // node default never pre-empts it in the shared key.
  const std::string source = cvc::ariadne::resolve_bind(bind_prefix, n.visible_bind);
  const int v0 = cvc::ariadne::read_bool_or(app, source, n.visible_default ? 1 : 0); // visible=bool
  cvc::ariadne::write<int>(app, target, v0);
  binds.push_back({source, target, n.visible_default});
}

// Apply a node's `clip:` block (§9 clip). Every plane is in the node's OWN coordinates (where its
// geometry / volume is defined, before `transform:`): GraphicsNode::setClipPlanes takes them as
// given and keeps them in that frame, so the clip moves, turns and scales with the node. The box's
// six faces come first, then `planes:`. A bound `offset:` is read now -- WITHOUT seeding, a
// follower like `visible:` -- and recorded as a SceneClipBinding that tick_scene re-reads every
// frame. A plane it cannot use (a zero normal, an inverted box) is warned about and dropped.
void apply_clip(GraphicsNode &node, const cvc::ariadne::SceneNode &n, cvc::app &app,
                const std::string &bind_prefix, std::vector<cvc::ariadne::SceneClipBinding> &binds,
                std::vector<std::string> *warnings) {
  const cvc::ariadne::SceneClip &c = n.clip;
  if (!c.present)
    return;
  using BoundPlane = cvc::ariadne::SceneClipBinding::Plane;
  std::vector<BoundPlane> planes;
  if (c.has_box) {
    const double *b = c.box;
    if (b[0] > b[3] || b[1] > b[4] || b[2] > b[5]) {
      warn(warnings, "ari: scene node '" + n.id + "': clip.box has min > max on an axis — ignored");
    } else {
      for (const GraphicsNode::ClipPlane &f :
           GraphicsNode::boxClipPlanes(cvc::bounding_box(b[0], b[1], b[2], b[3], b[4], b[5]))) {
        BoundPlane q;
        for (int k = 0; k < 3; ++k) {
          q.origin[k] = f.origin[k];
          q.normal[k] = f.normal[k];
        }
        planes.push_back(q);
      }
    }
  }
  bool bound = false;
  for (std::size_t i = 0; i < c.planes.size(); ++i) {
    const cvc::ariadne::SceneClipPlane &p = c.planes[i];
    const double len = std::sqrt(p.normal[0] * p.normal[0] + p.normal[1] * p.normal[1] +
                                 p.normal[2] * p.normal[2]);
    if (!(len > 0.0) || !std::isfinite(len)) {
      warn(warnings, "ari: scene node '" + n.id + "': clip.planes[" + std::to_string(i) +
                         "] has a zero normal — ignored");
      continue;
    }
    BoundPlane q;
    for (int k = 0; k < 3; ++k) {
      q.origin[k] = p.origin[k];
      q.normal[k] = p.normal[k] / len;
    }
    q.offset = p.offset;
    if (!p.offset_bind.empty()) {
      q.offset_source = cvc::ariadne::resolve_bind(bind_prefix, p.offset_bind);
      bound = true;
    }
    planes.push_back(q);
  }
  // Apply now, bound offsets at their live value, so the first frame is already right.
  std::vector<GraphicsNode::ClipPlane> local;
  for (const BoundPlane &q : planes) {
    const double d = q.offset_source.empty()
                         ? q.offset
                         : cvc::ariadne::read_or<double>(app, q.offset_source, q.offset);
    GraphicsNode::ClipPlane cp;
    for (int k = 0; k < 3; ++k) {
      cp.origin[k] = q.origin[k] + (std::isfinite(d) ? d : q.offset) * q.normal[k];
      cp.normal[k] = q.normal[k];
    }
    local.push_back(cp);
  }
  node.setClipPlanes(local);
  if (bound)
    binds.push_back({node.stateName("clip_planes"), planes, std::string()});
  if (c.children)
    node.setClipChildren(true);
}

// Say when a node's renderer cannot honour what clips it (its own planes and every ancestor's --
// the ancestors are realized first, so the count is final here). Only for the built-in types that
// draw, plus any node that reports a cap: a group clips nothing of its own.
void warn_clip_capability(GraphicsNode &node, const cvc::ariadne::SceneNode &n,
                          std::vector<std::string> *warnings) {
  const int count = node.clipPlaneCount();
  if (count == 0)
    return;
  int cap = node.maxClipPlanes();
  // A ladder draws nothing itself: its rungs, its children, are what its planes clip.
  if (auto *lod = dynamic_cast<LodGraphicsNode *>(&node))
    if (const std::shared_ptr<GeometryNode> r = lod->rung(std::max(0, lod->activeRung())))
      cap = r->maxClipPlanes();
  const bool draws = n.type == "geometry" || n.type == "volume" || n.type == "volren" ||
                     n.type == "volslice" || cap > 0;
  if (!draws)
    return;
  if (cap == 0)
    warn(warnings, "ari: scene node '" + n.id + "' is clipped (" + std::to_string(count) +
                       " plane(s)) but its renderer has no clip-plane support (VTK's low-memory "
                       "mapper, the WebGL/GLES default) — it draws unclipped");
  else if (count > cap)
    warn(warnings, "ari: scene node '" + n.id + "' is clipped by " + std::to_string(count) +
                       " planes but its renderer honours " + std::to_string(cap) +
                       "; the nearest " + std::to_string(cap) +
                       " apply (its own first, then its parent's, ...)");
}

// The backend-neutral SceneVolRen's per-volume settings (cvc::volren::volume_settings). Warns
// (never throws) on configs that render blank.
cvc::volren::volume_settings volren_volume_settings(const cvc::ariadne::SceneVolRen &v,
                                                    const std::string &id,
                                                    std::vector<std::string> *warnings) {
  cvc::volren::volume_settings vs;
  vs.shaded = v.shaded;
  vs.unshaded = v.unshaded;
  vs.distance_field = v.distance_field;
  // The DSL `window` is a TF-DOMAIN statement (as volslice honors it), NOT a density
  // clip. volren's window_min/max is a sample cull, and its only TF-domain knob is
  // tf_auto_domain (data range vs control-point extent) — so DON'T bind `window` to
  // the cull (that would silently delete voxels and diverge from volslice). With
  // has_window the loader sets auto_domain=false, so volren bakes the TF over its
  // control-point extent; author the domain via the control-point values. An explicit
  // arbitrary TF window for volren needs a tf_domain field in cvc::volren — a follow-up.
  vs.tf_auto_domain = v.tf.auto_domain;
  if (!v.tf.has_model) // the model form reaches the renderer through its tf_binding instead
    for (const auto &p : v.tf.points)
      vs.tf.add({p.value, p.color[0], p.color[1], p.color[2], p.color[3]});
  for (const auto &s : v.isosurfaces) {
    cvc::volren::isosurface iso;
    iso.value = s.value;
    iso.opacity = s.opacity;
    iso.color = {s.color[0], s.color[1], s.color[2]};
    iso.shininess = s.shininess;
    vs.isosurfaces.push_back(iso);
  }
  // Blank when there is no isosurface AND (no TF, or neither media pass is enabled).
  const bool no_iso = v.isosurfaces.empty() && !(v.tf.has_model && !v.tf.model.isocontours.empty());
  const bool no_tf = v.tf.has_model ? cvc::tf::transparent(v.tf.model) : v.tf.points.empty();
  if (no_iso && (no_tf || !(v.shaded || v.unshaded)))
    warn(warnings,
         "ari: volren node '" + id +
             "' has nothing to render (no isosurfaces, and its transfer_function is empty or "
             "both shaded and unshaded are off); it renders blank");
  else if (v.shaded && v.lights.empty() && v.ambient == 0.0f)
    warn(warnings,
         "ari: volren node '" + id +
             "' is shaded with no lights and ambient 0; the surface reads as a black silhouette");
  return vs;
}

// The SceneVolRen's renderer-wide settings (resolution, steps, lights, shadows, backend), on `vn`.
void configure_volren_render(VolRenNode &vn, const cvc::ariadne::SceneVolRen &v) {
  vn.setResolutionScale(v.resolution_scale);
  cvc::volren::render_settings rs = vn.renderConfig();
  rs.ambient = v.ambient;
  rs.steps = v.steps;
  for (const auto &l : v.lights) {
    cvc::volren::light lt;
    lt.color = {l.color[0], l.color[1], l.color[2]};
    lt.direction = {l.direction[0], l.direction[1], l.direction[2]};
    rs.lights.push_back(lt);
  }
  rs.shadows.enabled = v.shadows;
  if (v.shadow_strength >= 0.0f)
    rs.shadows.strength = v.shadow_strength;
  vn.setRenderConfig(rs);
  if (v.backend == "cuda")
    vn.setBackend(cvc::volren::backend::cuda);
  else if (v.backend == "automatic")
    vn.setBackend(cvc::volren::backend::automatic);
  else
    vn.setBackend(cvc::volren::backend::cpu);
}

// Translate the backend-neutral SceneVolRen into cvc::volren settings + apply them to
// a freshly created VolRenNode drawing `vol`. Warns (never throws) on configs that render blank.
void configure_volren(VolRenNode &vn, const cvc::ariadne::SceneVolRen &v, const cvc::volume &vol,
                      const std::string &id, std::vector<std::string> *warnings) {
  vn.addVolume(vol, volren_volume_settings(v, id, warnings));
  configure_volren_render(vn, v);
}

// Translate SceneVolSlice into cvc::volslice settings + apply. Warns on an empty TF.
void configure_volslice(VolSliceNode &vn, const cvc::ariadne::SceneVolSlice &v,
                        const cvc::volume &vol, const std::string &id,
                        std::vector<std::string> *warnings) {
  vn.setVolume(vol);
  cvc::volslice::render_settings s;
  s.slices.quality = v.quality;
  s.slices.max_planes = v.max_planes;
  s.slices.near_plane = v.near_plane;
  s.filter = v.nearest_filter ? cvc::volslice::interpolation::nearest
                              : cvc::volslice::interpolation::linear;
  s.opacity_correction = v.opacity_correction;
  s.tf_auto_domain = v.tf.auto_domain;
  if (v.tf.has_window) {
    s.window_min = v.tf.window_min;
    s.window_max = v.tf.window_max;
  }
  if (!v.tf.has_model) // the model form reaches the renderer through its tf_binding instead
    for (const auto &p : v.tf.points)
      s.tf.add({p.value, p.color[0], p.color[1], p.color[2], p.color[3]});
  if (v.tf.has_model ? cvc::tf::transparent(v.tf.model) : v.tf.points.empty())
    warn(warnings,
         "ari: volslice node '" + id + "' has an empty transfer_function; it renders blank");
  vn.setConfig(s);
}

// Feed a SceneTransferFunction to a VolumeNode (the VTK GPU mapper). Point values are ABSOLUTE
// scalar values — the mapper takes the raw domain directly, so auto_domain/window don't apply (see
// SceneVolume). VolumeNode::setTransferFunction wants two flat tables: colour [scalar,r,g,b,...]
// and opacity [scalar,a,...].
void apply_volume_transfer_function(cvc::gl::VolumeNode &vn,
                                    const cvc::ariadne::SceneTransferFunction &tf) {
  std::vector<double> colorTable, opacityTable;
  colorTable.reserve(tf.points.size() * 4);
  opacityTable.reserve(tf.points.size() * 2);
  for (const auto &p : tf.points) {
    colorTable.push_back(p.value);
    colorTable.push_back(p.color[0]);
    colorTable.push_back(p.color[1]);
    colorTable.push_back(p.color[2]);
    opacityTable.push_back(p.value);
    opacityTable.push_back(p.color[3]);
  }
  vn.setTransferFunction(colorTable, opacityTable);
}

// --- the editable transfer-function model (tf_binding) -------------------------------------------
//
// Every volume-type node gets a tf_binding whose model key is <node>.transfer_function, so a
// `tf_editor` bound to graphics.root.children.<id>.transfer_function drives it. The seed is what
// the node already draws: the document's model form (lowered by the binding at attach), or the
// legacy points / isosurfaces / default, which the realizer has already handed the renderer above
// -- those are seed_is_applied, so an existing document renders exactly as before until an edit.

// What a node with no transfer function draws (nothing but its isosurfaces).
cvc::tf::model transparent_model() {
  cvc::tf::model m = cvc::tf::model::default_model();
  m.alpha = {{0.0, 0.0f}, {1.0, 0.0f}};
  m.isocontours.clear();
  m.normalize();
  return m;
}

// The legacy coupled points (raw data values) as a model over [lo, hi], exact inside it: the
// endpoints are the piecewise-linear TF sampled there (held past the outer points, as every
// renderer samples it), so normalize() never invents an endpoint and points outside the span only
// shape it through those samples.
cvc::tf::model model_from_points(const std::vector<cvc::ariadne::SceneTFPoint> &points, double lo,
                                 double hi, bool explicit_domain) {
  std::vector<cvc::ariadne::SceneTFPoint> p(points);
  std::stable_sort(p.begin(), p.end(),
                   [](const cvc::ariadne::SceneTFPoint &a, const cvc::ariadne::SceneTFPoint &b) {
                     return a.value < b.value;
                   });
  const auto sample = [&p](double v, double out[4]) {
    const auto hi_it =
        std::upper_bound(p.begin(), p.end(), v,
                         [](double x, const cvc::ariadne::SceneTFPoint &q) { return x < q.value; });
    if (hi_it == p.begin() || hi_it == p.end()) {
      const cvc::ariadne::SceneTFPoint &q = hi_it == p.begin() ? p.front() : p.back();
      for (int c = 0; c < 4; ++c)
        out[c] = q.color[c];
      return;
    }
    const cvc::ariadne::SceneTFPoint &a = *(hi_it - 1), &b = *hi_it;
    const double t = (v - a.value) / (b.value - a.value);
    for (int c = 0; c < 4; ++c)
      out[c] = a.color[c] + (b.color[c] - a.color[c]) * t;
  };
  std::vector<double> flat;
  const auto push = [&flat](double v, const double c[4]) {
    flat.insert(flat.end(), {v, c[0], c[1], c[2], c[3]});
  };
  double c[4];
  sample(lo, c);
  push(lo, c);
  for (const cvc::ariadne::SceneTFPoint &q : p)
    if (q.value > lo && q.value < hi) {
      const double qc[4] = {q.color[0], q.color[1], q.color[2], q.color[3]};
      push(q.value, qc);
    }
  sample(hi, c);
  push(hi, c);
  cvc::tf::model m = cvc::tf::from_coupled_points(flat, lo, hi);
  m.domain.automatic = !explicit_domain;
  if (explicit_domain) {
    m.domain.min = lo;
    m.domain.max = hi;
  }
  m.normalize();
  return m;
}

void widen(double &lo, double &hi) {
  if (!(hi > lo))
    hi = lo + 1.0;
}

// volren: the document's model, else the legacy points over the domain volren bakes them over --
// the data range (auto_domain, an `auto` model), or the points' own extent (auto_domain: false,
// an explicit model; the TF is held past it) -- so the first unrelated edit lowers the very TF
// volren drew. A legacy `window:` plays no part: configure_volren ignores it (the loader turns it
// into auto_domain: false), so seeding over it would show, and the first edit would draw, a TF
// held at the window's edges that volren never drew. Points at one value with auto_domain: false
// give volren no extent to bake over -- it draws them transparent -- and so seed a transparent
// model. The isosurfaces become isocontours with their colour/opacity as overrides and their
// shininess kept by id.
tf_binding_options volren_tf_options(const cvc::ariadne::SceneVolRen &v, const cvc::volume &vol,
                                     const std::string &id, std::vector<std::string> *warnings) {
  tf_binding_options o;
  double vlo = vol.min(), vhi = vol.max();
  widen(vlo, vhi);
  const cvc::ariadne::SceneTransferFunction &tf = v.tf;
  if (tf.has_model) {
    o.seed = tf.model;
  } else if (!tf.points.empty() && tf.auto_domain) {
    o.seed = model_from_points(tf.points, vlo, vhi, false);
    o.seed_is_applied = true;
  } else if (!tf.points.empty()) {
    const auto mm =
        std::minmax_element(tf.points.begin(), tf.points.end(),
                            [](const cvc::ariadne::SceneTFPoint &a,
                               const cvc::ariadne::SceneTFPoint &b) { return a.value < b.value; });
    o.seed = mm.second->value > mm.first->value
                 ? model_from_points(tf.points, mm.first->value, mm.second->value, true)
                 : transparent_model();
    o.seed_is_applied = true;
  } else {
    o.seed = transparent_model();
    o.seed_is_applied = true;
  }
  double lo = 0.0, hi = 1.0;
  cvc::tf::effective_domain(o.seed, true, vlo, vhi, lo, hi);
  for (const cvc::ariadne::SceneIsosurface &s : v.isosurfaces) {
    cvc::tf::isocontour ic;
    ic.id = o.seed.next_isocontour_id();
    const double t = cvc::tf::to_normalized(s.value, lo, hi);
    if (!(t >= 0.0 && t <= 1.0))
      warn(warnings, "ari: volren node '" + id + "': isosurface " + std::to_string(s.value) +
                         " lies outside its transfer-function domain [" + std::to_string(lo) +
                         ", " + std::to_string(hi) + "]; an editor shows it clamped to the edge");
    ic.at = std::clamp(t, 0.0, 1.0);
    ic.has_rgb = true;
    ic.r = s.color[0];
    ic.g = s.color[1];
    ic.b = s.color[2];
    ic.has_opacity = true;
    ic.opacity = s.opacity;
    o.shininess[ic.id] = s.shininess;
    o.seed.isocontours.push_back(ic);
  }
  o.seed.normalize();
  return o;
}

// volslice: the document's model, else the legacy points over the window (an explicit domain:
// the legacy window spans the LUT, so the TF is held past it) or over the data range (`auto`) --
// VolSliceNode::effectiveWindow's choice. Either way the TF stays fixed in data units, as the
// legacy renderer keeps it: a window written later is only the LUT's span (the binding's range is
// the data range, so a moved window re-lowers nothing), and the binding never writes back over a
// window someone else changed (tf_binding.h).
tf_binding_options volslice_tf_options(const cvc::ariadne::SceneVolSlice &v,
                                       const cvc::volume &vol) {
  tf_binding_options o;
  const cvc::ariadne::SceneTransferFunction &tf = v.tf;
  if (tf.has_model) {
    o.seed = tf.model;
  } else if (!tf.points.empty()) {
    const bool expl = tf.has_window && tf.window_max > tf.window_min;
    double lo = expl ? tf.window_min : vol.min(), hi = expl ? tf.window_max : vol.max();
    widen(lo, hi);
    o.seed = model_from_points(tf.points, lo, hi, expl);
    o.seed_is_applied = true;
  } else {
    o.seed = transparent_model();
    o.seed_is_applied = true;
  }
  return o;
}

// A volren whose source: names data on the state tree ({ data | state | node }; node_data.h): the
// node raycasts the volume the app holds, its voxels shared, and follows it. The first volume is
// added with the document's settings; each later one replaces its voxels, the settings (the
// transfer function's lowering included) kept. The transfer function's seed is made on the first
// volume's range, since the document's isosurfaces are values.
std::shared_ptr<VolRenNode> realize_followed_volren(SceneGraph &sg,
                                                    const cvc::ariadne::SceneNode &n,
                                                    GraphicsNode *parent, RealizedScene &out,
                                                    const NodeDataSource &src,
                                                    std::vector<std::string> *warnings) {
  cvc::app &app = sg.appContext();
  if (n.has_fit)
    warn(warnings, "ari: scene node '" + n.id +
                       "' (volren): fit: places a volume the node reads itself; a data: entry's "
                       "volume is placed where it is made (an sdf generator's fit:) -- ignored");
  GraphicsNode *pr = parent ? parent : sg.getGraphicsRoot().get();
  if (!parent && sg.hasGraphics(n.id)) // last-wins parity with sg.addGraphics (see volren)
    sg.removeGraphics(n.id);
  std::shared_ptr<VolRenNode> vn = pr->addGraphicsChild<VolRenNode>(n.id);
  if (!vn)
    return nullptr;
  if (!parent)
    sg.registerGraphics(n.id, vn);
  if (cvc::state &key = vn->getState("source.volume"); key.value().empty())
    key.value(src.path); // a reload over a live tree keeps where a program pointed it
  const cvc::volren::volume_settings vs = volren_volume_settings(n.volren, n.id, warnings);
  configure_volren_render(*vn, n.volren);

  auto follower = std::make_shared<VolumeFollower>(vn, out.bind_prefix);
  std::weak_ptr<VolRenNode> weak = vn;
  const auto take = [weak, follower, vs]() {
    if (!follower->tick())
      return;
    const std::shared_ptr<VolRenNode> node = weak.lock();
    if (!node)
      return;
    const std::shared_ptr<const cvc::volume> &vol = follower->volume();
    if (!vol)
      node->getState("source.status")
          .value(std::string("error: a volren raycasts a volume in memory, not a file read "
                             "plane by plane"));
    else if (node->volumeCount() == 0)
      node->addVolume(*vol, vs);
    else
      node->setVolume(0, *vol);
  };
  take(); // a volume already on the tree is taken now, so the scene frames on it
  out.custom_ticks.push_back([take](vtkRenderer *) { take(); });

  tf_binding_options opt;
  opt.volume_source = [follower]() { return follower->volume(); };
  opt.seed_from_volume = [v = n.volren, id = n.id, ap = &app](const cvc::volume &vol,
                                                              tf_binding_options &o) {
    std::vector<std::string> w;
    tf_binding_options seeded = volren_tf_options(v, vol, id, &w);
    o.seed = std::move(seeded.seed);
    o.seed_is_applied = seeded.seed_is_applied;
    o.shininess = std::move(seeded.shininess);
    for (const std::string &m : w)
      ap->log(1, m + "\n");
  };
  const std::shared_ptr<const cvc::volume> now = follower->volume();
  attach_transfer_function(out, vn, tf_target::volren, now ? *now : cvc::volume(app), opt,
                           warnings);
  out.volren_ticks.push_back(vn); // needs a per-frame tick() (tick_scene)
  wait_for_datasets(out, app, vn, {src});
  return vn;
}

// volume (VTK): the document's model, else the legacy points (absolute values, so an explicit
// domain) over the node's data range, else VolumeNode's default ramp -- black -> white, opacity
// 0 -> 1 over the data range, an `auto` domain re-fitted to a reloaded volume like VolumeNode's own
// default. That shape, not the tables VTK holds now: on a degenerate (empty or constant) volume
// VolumeNode makes its ramp invisible (top opacity 0), and a seed copied from it would lower as
// EMPTY tables over the real volume a host loads later (setVolume), blanking the ramp VolumeNode
// re-fits there. The degenerate volume draws nothing either way (opacity 0 at its one value).
tf_binding_options volume_tf_options(const cvc::ariadne::SceneTransferFunction &tf,
                                     VolumeNode &vn) {
  tf_binding_options o;
  double lo = cvc::ariadne::read_or<double>(vn.app(), vn.stateName("data_min"), 0.0);
  double hi = cvc::ariadne::read_or<double>(vn.app(), vn.stateName("data_max"), 1.0);
  widen(lo, hi);
  if (tf.has_model) {
    o.seed = tf.model;
  } else if (!tf.points.empty()) {
    o.seed = model_from_points(tf.points, lo, hi, true);
    o.seed_is_applied = true;
  } else {
    o.seed = cvc::tf::from_tables({lo, 0.0, 0.0, 0.0, hi, 1.0, 1.0, 1.0}, {lo, 0.0, hi, 1.0}, lo,
                                  hi); // VolumeNode::setDefaultTransferFunction's ramp
    o.seed.domain.automatic = true;
    o.seed_is_applied = true;
  }
  return o;
}

// material: { texture: { stream: <name> } } on `g`: a LiveTextureBinding, looking for the name as
// written (a stream token) and resolved against the bind prefix (a document's own stream, or a
// mirror under its root). It subscribes on the first tick the source is live, so the producer may
// start after the scene.
std::shared_ptr<LiveTextureBinding> live_texture(cvc::app &app, const std::string &name,
                                                 const std::string &bind_prefix,
                                                 const std::shared_ptr<GeometryNode> &g) {
  std::vector<std::string> sources{name};
  const std::string resolved = cvc::ariadne::resolve_bind(bind_prefix, name);
  if (resolved != name)
    sources.push_back(resolved);
  return std::make_shared<LiveTextureBinding>(app, std::move(sources),
                                              std::weak_ptr<GeometryNode>(g));
}

// The shared tail's part of it: a node that draws a mesh (a built-in geometry node, or a custom
// type whose realizer returns one) takes a live texture through its UVs.
void bind_live_texture(SceneGraph &sg, const cvc::ariadne::SceneNode &n,
                       const std::shared_ptr<GraphicsNode> &node, const std::string &bind_prefix,
                       RealizedScene &out, std::vector<std::string> *warnings) {
  if (n.material_texture_stream.empty() || !n.source_data.empty()) // a data node binds its terrain
    return;
  std::shared_ptr<GeometryNode> g = std::dynamic_pointer_cast<GeometryNode>(node);
  if (!g || n.type == "group") { // a top-level group is an empty GeometryNode: no mesh to wear it
    warn(warnings, "ari: scene node '" + n.id +
                       "': texture: { stream } needs a node that draws a "
                       "mesh; a '" +
                       n.type + "' node draws none of its own");
    return;
  }
  const cvc::geometry *geom = g->getGeometry();
  if (geom && geom->uvs().empty())
    warn(warnings, "ari: scene node '" + n.id +
                       "': its mesh has no UVs, so its stream texture "
                       "shows one texel");
  if (n.type != "geometry") // the built-in geometry node turned its UVs already
    apply_uv_transform(*g, n);
  std::shared_ptr<LiveTextureBinding> b =
      live_texture(sg.appContext(), n.material_texture_stream, bind_prefix, g);
  out.custom_ticks.push_back([b](vtkRenderer *) { b->tick(); });
}

// Realize one node under `parent` (null = a top-level node parented to the graphics
// root). A nested node is created via parent->createChild/addGraphicsChild, which
// gives it the hierarchical state path `{parent}.children.{id}` AND makes its
// `transform:` a LOCAL transform composed with the parent's world transform — so a
// child moves/rotates/scales relative to its parent (§9 local transforms). Top-level
// nodes go through sg.addGraphics (registered in the name map + null-graphic removal
// + the volume-rendering hookup).
bool read_node_geometry_and_field(SceneGraph &sg, const cvc::ariadne::SceneNode &n,
                                  cvc::geometry &geom,
                                  std::shared_ptr<const cvc::height_field> &field,
                                  std::vector<std::string> *warnings);

void transform_uvs(cvc::geometry::uvs_t &uvs, const cvc::ariadne::SceneNode &n); // below

// A geometry node's `lod:` (§5.4, Level of detail): 1 for `lod: true`, 0 for `lod: false`, -1 when
// it says neither. The key stays in the node's props, where a custom type (entity_layer,
// swarm_layer) reads a `lod:` of its own.
int node_lod_request(const cvc::ariadne::SceneNode &n, std::vector<std::string> *warnings) {
  const cvc::ariadne::Value *v = n.props.find("lod");
  if (!v)
    return -1;
  if (!v->is_scalar()) { // lod: { rungs } is a ladder of subtrees (n.lod_errors), made elsewhere
    if (n.lod_errors.empty())
      warn(warnings,
           "ari: scene node '" + n.id + "': lod: takes true, false or { rungs } -- ignored");
    return -1;
  }
  return v->as_bool(false) ? 1 : 0;
}

// RealizeOptions::lod: whether geometry node `n`, whose mesh is `geom`, realizes as a LOD ladder.
// A node that asks for one with `lod: true` and cannot be one is told why.
bool lod_eligible(const cvc::ariadne::SceneNode &n, const cvc::geometry &geom,
                  const RealizeOptions &options, std::vector<std::string> *warnings) {
  const int asked = node_lod_request(n, warnings);
  if (!options.lod || asked == 0 || (asked < 0 && !options.lod_auto))
    return false;
  // A mesh only: a file, a URI or an asset. A primitive is a handful of triangles, and a
  // heightfield is the terrain bodies collide with and custom nodes sample (out.height_fields).
  // Nothing a ladder cannot carry: a live texture stream binds to one GeometryNode, a body is made
  // from the node's own GeometryNode (realize_physics), a `model:` draws in place of the node's own
  // mesh, and children would nest under a node whose rungs come and go. Its texture, shader and
  // clip it can: every rung is styled as the node's own GeometryNode would be, and its planes clip
  // its rungs, its children.
  const char *why = nullptr;
  if (n.has_heightfield)
    why = "a heightfield is not laddered";
  else if (!n.source_primitive.empty())
    why = "a primitive is not laddered";
  else if (n.source_file.empty() && n.source_asset.empty())
    why = "it draws no mesh";
  else if (!n.material_texture_stream.empty())
    why = "its texture is a live stream";
  else if (n.body.present)
    why = "it has a body";
  else if (n.props.find("model"))
    why = "a model: draws in its place";
  else if (!n.children.empty())
    why = "it has children";
  const std::uint64_t tris = geom.num_tris() + 2 * geom.num_quads();
  if (!why && asked > 0 && tris < 64)
    why = "it has fewer than 64 triangles";
  if (why) {
    if (asked > 0)
      warn(warnings, std::string("ari: scene node '") + n.id + "': lod: true, but " + why +
                         " -- drawn without levels of detail");
    return false;
  }
  return asked > 0 || tris >= options.lod_min_tris;
}

// A geometry node realized as a LOD ladder, created where its GeometryNode would have been: under
// `parent`, or at the top level with sg.addGraphics' last-wins registration. Every rung is styled
// as the node's own GeometryNode would be: its material, its texture, its shader, its opacity and
// opaque flag. The texture is read once, here; the first rung wears it and the others share its
// vtkTexture, so the GPU holds one copy. The UV transform is applied to `geom` before its ladder is
// built, so every rung has it. The cache shows `geom` at once and adds the coarser rungs when they
// are built.
std::shared_ptr<LodGraphicsNode> realize_lod_geometry(SceneGraph &sg,
                                                      const cvc::ariadne::SceneNode &n,
                                                      cvc::geometry geom, GraphicsNode *parent,
                                                      LodPyramidCache &cache,
                                                      std::vector<std::string> *warnings) {
  std::shared_ptr<LodGraphicsNode> lod;
  if (parent) {
    lod = parent->addGraphicsChild<LodGraphicsNode>(n.id);
  } else {
    if (sg.hasGraphics(n.id)) // last-wins parity with sg.addGraphics (see volren)
      sg.removeGraphics(n.id);
    lod = sg.getGraphicsRoot()->addGraphicsChild<LodGraphicsNode>(n.id);
    sg.registerGraphics(n.id, lod); // name-map parity + grid enclosure for a top-level node
  }
  std::shared_ptr<const cvc::image> texture;
  if (!n.material_texture.empty()) {
    cvc::ariadne::ResolvedFile tex = cvc::ariadne::resolve_node_file(
        sg.appContext(), n.material_texture, n.base_dir, n.sandbox != nullptr);
    if (!tex.ok) {
      warn(warnings, "ari: scene node '" + n.id + "': texture " + tex.error);
    } else {
      try {
        texture = std::make_shared<const cvc::image>(cvc::ariadne::read_scene_source_picture(
            sg.appContext(), n, "texture", n.material_texture, tex));
      } catch (const std::exception &e) {
        warn(warnings,
             "ari: scene node '" + n.id + "': texture '" + n.material_texture + "': " + e.what());
      }
    }
  }
  if (n.has_uv_transform && !geom.const_uvs().empty())
    transform_uvs(geom.uvs(), n); // copy-on-write: only the UVs are new
  // A shader preset the app lacks is said once, here, not once a rung.
  if (n.shader.present && !n.shader.preset.empty() &&
      !has_shader_preset(sg.appContext(), n.shader.preset))
    warn(warnings,
         "ari: scene node '" + n.id + "': unknown shader preset '" + n.shader.preset + "'");
  // Set before the first rung exists, so no rung ever draws unstyled. The style lives as long as
  // the node and the Scene may not (a room scene is read into a temporary): it holds a copy.
  const std::weak_ptr<LodGraphicsNode> self = lod;
  lod->setRungStyle([spec = n, texture, self](GeometryNode &g) {
    apply_node_material(g, spec);
    if (texture) {
      const std::shared_ptr<LodGraphicsNode> ladder = self.lock();
      const std::shared_ptr<GeometryNode> first =
          ladder && ladder->rungCount() > 0 ? ladder->rung(0) : nullptr;
      if (first && first.get() != &g && first->hasTexture())
        g.shareTexture(first);
      else
        g.setTexture(*texture);
    }
    apply_mesh_keys(g, spec, nullptr); // shader splices, opacity, opaque, casts_shadow
  });
  cache.attach(lod, geom);
  return lod;
}

// A node with lod: { rungs } (§5.4, Level of detail): a LodGroupNode where its group would be, its
// ladder and bounds set; its rungs' nodes are made by realize_lod_rung.
std::shared_ptr<LodGroupNode> realize_lod_group(SceneGraph &sg, const cvc::ariadne::SceneNode &n,
                                                GraphicsNode *parent,
                                                std::vector<std::string> *warnings) {
  if (!n.source_file.empty() || !n.source_asset.empty() || !n.source_primitive.empty() ||
      n.has_heightfield)
    warn(warnings, "ari: scene node '" + n.id +
                       "': a node with lod: rungs draws its rungs, not a source of its own (put "
                       "that in a rung)");
  if (n.body.present)
    warn(warnings, "ari: scene node '" + n.id + "': a node with lod: rungs has no body");
  std::shared_ptr<LodGroupNode> g;
  if (parent) {
    g = parent->addGraphicsChild<LodGroupNode>(n.id);
  } else {
    if (sg.hasGraphics(n.id)) // last-wins parity with sg.addGraphics
      sg.removeGraphics(n.id);
    g = sg.getGraphicsRoot()->addGraphicsChild<LodGroupNode>(n.id);
    sg.registerGraphics(n.id, g);
  }
  g->setRungErrors(n.lod_errors);
  if (n.lod_has_bounds) {
    const double *b = n.lod_bounds;
    g->setBounds(cvc::bounding_box(b[0], b[1], b[2], b[3], b[4], b[5]));
  }
  return g;
}

// The geometry of a `source: { asset: <id> }` node: the asset's, read and fitted the first time a
// node asks (a copy-on-write copy, so every node on it shares the buffers).
bool asset_geometry(SceneGraph &sg, const cvc::ariadne::SceneNode &n,
                    const std::vector<cvc::ariadne::SceneAsset> &assets, SceneAssetCache &cache,
                    cvc::geometry &geom, std::vector<std::string> *warnings) {
  const std::string &id = n.source_asset;
  auto hit = cache.geometry.find(id);
  if (hit != cache.geometry.end()) {
    geom = hit->second;
    return true;
  }
  if (cache.failed.count(id))
    return false;
  const cvc::ariadne::SceneAsset *asset = nullptr;
  for (const cvc::ariadne::SceneAsset &a : assets)
    if (a.id == id)
      asset = &a;
  if (!asset) {
    warn(warnings,
         "ari: scene node '" + n.id + "': no asset '" + id + "' in the document's assets:");
    cache.failed.insert(id);
    return false;
  }
  cvc::geometry g;
  std::shared_ptr<const cvc::height_field> field;
  if (!read_node_geometry_and_field(sg, asset->source, g, field, warnings)) {
    cache.failed.insert(id);
    return false;
  }
  ++cache.reads;
  cache.geometry[id] = g;
  geom = g;
  return true;
}

void realize_repeat(SceneGraph &sg, const cvc::ariadne::SceneNode &n, RealizedScene &out,
                    GraphicsNode *parent, const RealizeOptions &options,
                    std::vector<std::string> *warnings,
                    const std::vector<cvc::ariadne::SceneAsset> &assets);

// A geometry node's `model:` (node_model_look: `{ data: NAME, file: FILE }`, a file or a model's
// name): the model fitted into the box its own geometry spans, in place of that geometry once it
// is ready (set_boxed_model). Its body is made from its own geometry once every node is realized
// (realize_physics), so the model goes in from a scene tick, never before: a crate floats as its
// box and is drawn as the crate. While the model's package loads the node draws its own geometry,
// and it keeps it when the model cannot be had (a warning says why, at realize).
void draw_node_model(SceneGraph &sg, const cvc::ariadne::SceneNode &n,
                     const cvc::ariadne::Value &model, const std::shared_ptr<GeometryNode> &node,
                     RealizedScene &out, std::vector<std::string> *warnings) {
  const cvc::ariadne::vehicle_look look = node_model_look(
      model, out.data, "ari: scene node '" + n.id + "'", "its own geometry", warnings);
  const cvc::geometry *geom = node->getGeometry();
  if (look.kind.empty() || !geom || geom->const_points().empty())
    return;
  std::array<double, 3> lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
  for (const auto &v : geom->const_points())
    for (int k = 0; k < 3; ++k) {
      lo[k] = std::min(lo[k], static_cast<double>(v[k]));
      hi[k] = std::max(hi[k], static_cast<double>(v[k]));
    }
  if (!out.vehicle_models)
    out.vehicle_models = make_vehicle_model_cache();
  // Its package starts loading now; a model that cannot be had says so now.
  if (boxed_model_state(sg.appContext(), *out.vehicle_models, look, lo, hi, warnings) ==
      vehicle_model_status::failed)
    return;
  const std::weak_ptr<GeometryNode> held = node;
  auto done = std::make_shared<bool>(false);
  out.scene_ticks.push_back([held, done, look, lo, hi](vtkRenderer *, RealizedScene &scene,
                                                       const cvc::world_clock::step_result &) {
    const std::shared_ptr<GeometryNode> g = held.lock();
    if (*done || !g || !scene.sg || !scene.vehicle_models)
      return;
    cvc::app &app = scene.sg->appContext();
    const vehicle_model_status now = boxed_model_state(app, *scene.vehicle_models, look, lo, hi);
    if (now == vehicle_model_status::pending)
      return;
    *done = true; // failed: it keeps its own geometry
    if (now == vehicle_model_status::ready)
      set_boxed_model(app, *scene.vehicle_models, *g, look, lo, hi);
  });
}

void realize_lod_rung(SceneGraph &sg, RealizedScene &out, const cvc::ariadne::SceneNode &spec,
                      LodGroupNode &g, int k, const std::string &bind_prefix,
                      const RealizeOptions &options, std::vector<std::string> *warnings,
                      const std::vector<cvc::ariadne::SceneAsset> &assets); // below

void realize_node(SceneGraph &sg, const cvc::ariadne::SceneNode &n, const std::string &bind_prefix,
                  RealizedScene &out, GraphicsNode *parent, std::vector<pending_body> &bodies,
                  const RealizeOptions &options, std::vector<std::string> *warnings,
                  const std::vector<cvc::ariadne::SceneAsset> &assets) {
  if (!n.repeat.empty()) { // §5.4 a template: its copies are the nodes, beside one another
    realize_repeat(sg, n, out, parent, options, warnings, assets);
    return;
  }
  std::shared_ptr<GraphicsNode> node;
  // A volren views the volume the app holds when its source: names one on the state tree (data,
  // state or node), and follows it (node_data.h); it is no generic data node.
  const NodeDataSource followed =
      n.type == "volren" ? volume_data_source(sg, out, n) : NodeDataSource{};

  if (!n.lod_errors.empty()) { // lod: { rungs }: a ladder of subtrees, its rungs made below
    node = realize_lod_group(sg, n, parent, warnings);
  } else if (!n.source_data.empty() && !followed && !type_reads_data(sg.appContext(), n.type)) {
    // source: { data: <name> } — an empty group now; sync_scene_data draws the dataset into it
    // once it is loaded, and again each time it changes.
    node = parent ? parent->createChild(n.id) : sg.addGraphics(n.id);
    if (node) {
      SceneDataBinding b;
      b.spec = n;
      b.path = cvc::ariadne::resolve_bind(bind_prefix, n.source_data[0] == '/'
                                                           ? n.source_data
                                                           : std::string(cvc::ariadne::kDataRoot) +
                                                                 "." + n.source_data);
      b.group = node;
      if (!n.frame.empty()) // the main view's camera (CameraController::viewerStatePath)
        b.frame_key = cvc::ariadne::resolve_bind(bind_prefix, "viewers.main.camera.frame");
      // A world dataset draws with the world renderer, its job and install in flight until the
      // world is in (a settled frame waits for it).
      b.world = make_data_world_view(sg, n, node, bind_prefix);
      out.pending_work.push_back([view = std::weak_ptr<DataWorldView>(b.world)]() {
        const std::shared_ptr<DataWorldView> v = view.lock();
        return v && data_world_busy(*v);
      });
      cvc::ariadne::DataStore::of(sg.appContext())->touch(b.path); // a lazy dataset loads now
      out.data_nodes.push_back(std::move(b));
    }
  } else if (n.type == "geometry") {
    cvc::geometry geom;
    std::shared_ptr<const cvc::height_field> field;
    if (!n.source_asset.empty()) {
      if (!options.assets || !asset_geometry(sg, n, assets, *options.assets, geom, warnings))
        return;
    } else if (!read_node_geometry_and_field(sg, n, geom, field, warnings)) {
      return;
    }
    if (field)
      out.height_fields[n.id] = field; // the grid this node draws, for bodies and custom nodes
    if (lod_eligible(n, geom, options, warnings)) {
      std::shared_ptr<LodGraphicsNode> lod =
          realize_lod_geometry(sg, n, geom, parent, *options.lod, warnings);
      out.lod_nodes.push_back(lod);
      node = lod;
    } else {
      std::shared_ptr<GeometryNode> g =
          parent ? parent->createChild<GeometryNode>(n.id, geom)
                 : std::dynamic_pointer_cast<GeometryNode>(sg.addGraphics(n.id, geom));
      if (g)
        apply_node_material(*g, n);
      // An asset's nodes draw from its first node's VTK arrays (copy-on-write).
      if (g && !n.source_asset.empty() && options.assets) {
        std::weak_ptr<GeometryNode> &donor = options.assets->donors[n.source_asset];
        if (std::shared_ptr<GeometryNode> d = donor.lock())
          g->shareArraysFrom(d);
        else
          donor = g;
      }
      // A heightfield's per-vertex band colours are there to be shown: switch the node to
      // per-vertex colour (overriding the material single-colour default) when the field supplied
      // them.
      if (g && n.has_heightfield && !n.heightfield.colors.empty())
        g->setUseSingleColor(false);
      // material: { texture: <uri> } — resolve the URI (a relative path the document's, else the
      // working directory's), read the image (in the node's sandbox process when it has one,
      // SH17d-6), sample it through the mesh's UVs. Warn (never throw) on an unresolved URI or an
      // unreadable image so the rest of the scene still realizes; a mesh with no UVs simply shows
      // the texture's (0,0) texel.
      if (g && !n.material_texture.empty()) {
        cvc::ariadne::ResolvedFile tex = cvc::ariadne::resolve_node_file(
            sg.appContext(), n.material_texture, n.base_dir, n.sandbox != nullptr);
        if (!tex.ok) {
          warn(warnings, "ari: scene node '" + n.id + "': texture " + tex.error);
        } else {
          try {
            g->setTexture(cvc::ariadne::read_scene_source_picture(sg.appContext(), n, "texture",
                                                                  n.material_texture, tex));
          } catch (const std::exception &e) {
            warn(warnings, "ari: scene node '" + n.id + "': texture '" + n.material_texture +
                               "': " + e.what());
          }
        }
        apply_uv_transform(*g, n); // material: { uv: ... } orients the image
      } else if (g && !n.material_texture_stream.empty()) {
        apply_uv_transform(*g, n); // the live texture's orientation (bind_live_texture binds it)
      }
      node = g;
    }
  } else if (n.type == "volume") {
    if (n.source_file.empty()) {
      warn(warnings, "ari: scene node '" + n.id + "' (volume) has no source.file");
      return;
    }
    cvc::ariadne::ResolvedFile src = resolve_source(sg.appContext(), n, warnings);
    if (!src.ok)
      return;
    std::shared_ptr<VolumeNode> vnode;
    try {
      // Read here, or in the node's sandbox process (SH17d-6); throws on a bad file.
      cvc::volume vol =
          cvc::ariadne::read_scene_source_volume(sg.appContext(), n, "source", n.source_file, src);
      if (parent) {
        // Nested: local transform composes with the parent. createChild -> setVolume
        // sets the default grayscale TF, enough to render a single volume. Multi-volume
        // compositing across a NESTED volume isn't toggled here (SceneGraph's
        // updateVolumeRendering is private) — a documented follow-up; a lone nested
        // volume renders fine.
        vnode = parent->createChild<VolumeNode>(n.id, vol);
      } else {
        vnode = sg.addGraphics(n.id, vol); // sets a default grayscale transfer function -> renders
      }
    } catch (const std::exception &e) {
      warn(warnings, "ari: scene node '" + n.id + "': " + e.what());
      return;
    }
    node = vnode;
    if (vnode) {
      // A volume's colour comes from its transfer function (the `volume:` block), not a single
      // actor colour, so `color[3]` has no analog here. The lighting coefficients come from the
      // node `material:` block. Each is applied only when stated, so an unstyled volume keeps
      // VolumeNode's tuned defaults.
      if (n.has_material) {
        vnode->setAmbient(n.ambient);
        vnode->setDiffuse(n.diffuse);
        if (n.has_specular) {
          vnode->setSpecular(n.specular);
          vnode->setSpecularPower(n.specular_power);
        }
      }
      if (n.has_volume) {
        if (n.volume.has_shaded)
          vnode->setShading(n.volume.shaded);
        if (!n.volume.tf.has_model && !n.volume.tf.points.empty())
          apply_volume_transfer_function(*vnode, n.volume.tf);
      }
      if (const cvc::volume *v = vnode->getVolume())
        attach_transfer_function(out, vnode, tf_target::volume, *v,
                                 volume_tf_options(n.volume.tf, *vnode), warnings);
    }
  } else if (n.type == "volren" && followed) {
    node = realize_followed_volren(sg, n, parent, out, followed, warnings);
    if (!node)
      return;
  } else if (n.type == "volren") {
    if (n.source_file.empty() && n.source_sdf_mesh.empty()) {
      warn(warnings, "ari: scene node '" + n.id +
                         "' (volren) has no source (data, state, node, file or sdf)");
      return;
    }
    std::shared_ptr<VolRenNode> vn;
    try {
      cvc::volume vol = load_node_volume(sg, n, warnings); // file, or an SDF of a mesh
      // No sg.addGraphics overload for VolRenNode: create under the parent (or root).
      GraphicsNode *pr = parent ? parent : sg.getGraphicsRoot().get();
      // Last-wins parity with sg.addGraphics: registerGraphics only reassigns the name
      // map, so a same-named top-level node must be unlinked first or it leaks + double
      // renders. Done only after the load succeeded, so a bad file can't drop a live node.
      if (!parent && sg.hasGraphics(n.id))
        sg.removeGraphics(n.id);
      vn = pr->addGraphicsChild<VolRenNode>(n.id);
      if (!parent)
        sg.registerGraphics(n.id, vn); // name-map parity + grid enclosure for a top-level node
      configure_volren(*vn, n.volren, vol, n.id, warnings);
      attach_transfer_function(out, vn, tf_target::volren, vol,
                               volren_tf_options(n.volren, vol, n.id, warnings), warnings);
    } catch (const std::exception &e) {
      warn(warnings, "ari: scene node '" + n.id + "': " + e.what());
      return;
    }
    out.volren_ticks.push_back(vn); // needs a per-frame tick() (tick_scene)
    node = vn;
  } else if (n.type == "volslice") {
    if (n.source_file.empty() && n.source_sdf_mesh.empty()) {
      warn(warnings, "ari: scene node '" + n.id + "' (volslice) has no source (file or sdf)");
      return;
    }
    std::shared_ptr<VolSliceNode> vn;
    try {
      cvc::volume vol = load_node_volume(sg, n, warnings);
      GraphicsNode *pr = parent ? parent : sg.getGraphicsRoot().get();
      if (!parent && sg.hasGraphics(n.id)) // last-wins parity with sg.addGraphics (see volren)
        sg.removeGraphics(n.id);
      vn = pr->addGraphicsChild<VolSliceNode>(n.id);
      if (!parent)
        sg.registerGraphics(n.id, vn);
      configure_volslice(*vn, n.volslice, vol, n.id, warnings);
      attach_transfer_function(out, vn, tf_target::volslice, vol,
                               volslice_tf_options(n.volslice, vol), warnings);
    } catch (const std::exception &e) {
      warn(warnings, "ari: scene node '" + n.id + "': " + e.what());
      return;
    }
    out.volslice_ticks.push_back(vn); // needs a per-frame tick() + depth sort (tick_scene)
    node = vn;
  } else if (n.type == "group") {
    node = parent ? parent->createChild(n.id) // empty nested hierarchy node
                  : sg.addGraphics(n.id);
  } else {
    // Not a built-in type — a CUSTOM realizer the scene's app registered
    // (register_scene_node_type)?
    const NodeRealizer realizer = find_node_type(sg.appContext(), n.type);
    if (realizer) {
      node = realizer(sg, n, parent, out, warnings); // reads n.props; may push out.custom_ticks
      if (!node)
        return; // realizer declined (it warns for itself if useful)
    } else {
      // light node type is a follow-up (SceneNode lacks the light fields — declare
      // lights in the `lights:` array). The spec still parses/round-trips.
      warn(
          warnings,
          "ari: scene node '" + n.id + "' type '" + n.type +
              "' not realized (no built-in or registered realizer; a 'light' node is a follow-up)");
      return;
    }
  }

  if (!node)
    return;
  apply_transform(*node, n); // the node's LOCAL transform (composed with the parent's)
  apply_visibility(*node, n, sg.appContext(), bind_prefix, out.visibility);
  apply_scene_label(sg, node, n, out, warnings); // label: over the node
  if (n.has_casts_shadow) // receives shadows either way; a non-caster never forces a re-bake
    node->setCastsShadow(n.casts_shadow);
  // shader: { preset | vertex | fragment } — the declarative GLSL surface — and material.opaque.
  // Applied in the shared tail (not just the built-in geometry branch) so a CUSTOM node type whose
  // realizer returns a GeometryNode (e.g. an L-system forest wanting `shader: { preset: bark }`)
  // is shaded too. A non-geometry node (volume/group) silently ignores them.
  if (auto *g = dynamic_cast<GeometryNode *>(node.get()))
    apply_mesh_keys(*g, n, warnings);
  if (n.type ==
      "geometry") // model: drawn in place of its own geometry (a custom type reads its own)
    if (const cvc::ariadne::Value *model = n.props.find("model"))
      if (auto g = std::dynamic_pointer_cast<GeometryNode>(node))
        draw_node_model(sg, n, *model, g, out, warnings);
  if (!n.opacity_bind.empty()) { // material: { opacity: <path> }: synced each frame
    SceneOpacityBinding ob;
    ob.source = cvc::ariadne::resolve_bind(bind_prefix, n.opacity_bind);
    ob.fallback = n.opacity;
    ob.node = node;
    if (!n.source_data.empty()) // its SceneDataBinding, pushed above with the node
      ob.data = static_cast<int>(out.data_nodes.size()) - 1;
    out.opacity.push_back(std::move(ob));
  }
  apply_clip(*node, n, sg.appContext(), bind_prefix, out.clip, warnings); // own coordinates
  warn_clip_capability(*node, n, warnings);
  bind_live_texture(sg, n, node, bind_prefix, out, warnings); // material: { texture: { stream } }
  if (n.body.present && n.source_data.empty()) // a data node's come with its dataset
    bodies.push_back({&n, node});              // added once every node exists (realize_physics)
  if (n.origin) [[unlikely]] // ACV-5 (PLAN 2.2) built: its source read and the node made
    if (cvc::ariadne::coverage_tables *t = cvc::ariadne::exec_coverage(sg.appContext()))
      t->doc.realized(n.origin);
  out.nodes.push_back({n.id, n.tags, node, true, n.on_pick});

  // Children nest UNDER this node, so each child's transform is local to it. A rung's are made
  // with their rung: the coarsest with nodes now, drawn until a view chooses (always, on a host
  // that does not choose); the finer ones when tick_scene first chooses them.
  for (const auto &c : n.children)
    if (c.lod_rung < 0)
      realize_node(sg, c, bind_prefix, out, node.get(), bodies, options, warnings, assets);
  if (const auto g = std::dynamic_pointer_cast<LodGroupNode>(node)) {
    int coarsest = -1;
    for (const auto &c : n.children)
      coarsest = std::max(coarsest, c.lod_rung);
    if (coarsest >= 0) {
      realize_lod_rung(sg, out, n, *g, coarsest, bind_prefix, options, warnings, assets);
      g->activate(coarsest);
    }
    out.lod_groups.push_back({g, std::make_shared<const cvc::ariadne::SceneNode>(n)});
  }
}

// Rung k of a lod: { rungs } node: its nodes made under the node, then held in the rung (attached
// only while it is the one drawn). A repeat: among them draws its copies as ever, beside the rung.
void realize_lod_rung(SceneGraph &sg, RealizedScene &out, const cvc::ariadne::SceneNode &spec,
                      LodGroupNode &g, int k, const std::string &bind_prefix,
                      const RealizeOptions &options, std::vector<std::string> *warnings,
                      const std::vector<cvc::ariadne::SceneAsset> &assets) {
  const std::vector<std::shared_ptr<GraphicsNode>> before = g.getGraphicsChildren();
  std::vector<pending_body> bodies; // the loader leaves a rung's nodes none
  for (const auto &c : spec.children)
    if (c.lod_rung == k)
      realize_node(sg, c, bind_prefix, out, &g, bodies, options, warnings, assets);
  for (const std::shared_ptr<GraphicsNode> &child : g.getGraphicsChildren())
    if (std::find(before.begin(), before.end(), child) == before.end())
      g.addToRung(k, child);
  g.markRealized(k);
}

// --- level of detail (§5.4) ---------------------------------------------------------------------

// Where rung k's cvcpkg:// files stand, each package's fetch started if it never was: the worst of
// them (failed, then fetching, then in), the first failure's reason in `error`. What it would make
// now: its nodes and theirs, but of a ladder among them only the coarsest rung it makes at once.
cvc::ariadne::ScenePackageState rung_packages(cvc::app &app, const cvc::ariadne::SceneNode &spec,
                                              int k, std::string &error) {
  using St = cvc::ariadne::ScenePackageState;
  St worst = St::in;
  std::function<void(const cvc::ariadne::SceneNode &)> walk =
      [&](const cvc::ariadne::SceneNode &n) {
        for (const std::string *uri : {&n.source_file, &n.material_texture}) {
          if (uri->empty())
            continue;
          std::string why;
          const St st = cvc::ariadne::scene_package_state(app, *uri, &why);
          if (st == St::failed && worst != St::failed) {
            worst = St::failed;
            error = why;
          } else if (st == St::fetching && worst == St::in) {
            worst = St::fetching;
          }
        }
        int coarsest = -1;
        for (const auto &c : n.children)
          coarsest = std::max(coarsest, c.lod_rung);
        for (const auto &c : n.children)
          if (c.lod_rung < 0 || c.lod_rung == coarsest)
            walk(c);
      };
  for (const auto &c : spec.children)
    if (c.lod_rung == k)
      walk(c);
  return worst;
}

// The rung a ladder draws when `want` is not made yet: `want` once its packages are in; while one
// is still being fetched, the one drawn now; and past a rung whose package failed, the finest
// coarser one that is made or whose packages are in (each failure said once).
int rung_to_draw(RealizedScene &r, const cvc::ariadne::SceneNode &spec, LodGroupNode &node,
                 int want, int drawn) {
  using St = cvc::ariadne::ScenePackageState;
  for (int k = want; k < node.rungCount(); ++k) {
    if (node.rungRealized(k))
      return k;
    std::string error;
    const St st = rung_packages(*r.app, spec, k, error);
    if (st == St::in)
      return k;
    if (st == St::fetching)
      return drawn;
    if (r.lod_package_failures.insert(spec.id + "#" + std::to_string(k)).second)
      r.app->log(1, "ari: scene node '" + spec.id + "': lod: rung " + std::to_string(k) +
                        " is not drawn: its package failed (" + error + ")\n");
  }
  return drawn;
}

// A ladder's node keys: lod.rung (0 the finest) and lod.rungs, written when they change.
void publish_lod(RealizedScene &r, const std::shared_ptr<GraphicsNode> &node, int rung, int rungs) {
  std::pair<int, int> &said =
      r.lod_published.try_emplace(std::weak_ptr<GraphicsNode>(node), -2, -2).first->second;
  if (!r.app || said == std::make_pair(rung, rungs))
    return;
  if (said.first != rung)
    cvc::ariadne::write<int>(*r.app, node->stateName("lod.rung"), rung);
  if (said.second != rungs)
    cvc::ariadne::write<int>(*r.app, node->stateName("lod.rungs"), rungs);
  said = {rung, rungs};
}

// RealizeOptions::lod_select: the scene's ladders, each at the rung its distance from this
// renderer's camera affords (LodGraphicsNode::select, with its hysteresis), the pyramids that
// finished building since the last frame attached first. Each ladder's node keys lod.rung and
// lod.rungs say what it draws. A switch re-bakes the shadow maps, as room_view's pass does.
void select_scene_lod(RealizedScene &r, vtkRenderer *renderer) {
  if (r.lod_cache)
    r.lod_cache->poll();
  if ((r.lod_nodes.empty() && r.lod_groups.empty()) || !renderer || !renderer->GetActiveCamera())
    return;
  const cvc::lod::view_params view =
      make_view_params(renderer, cvc::lod::preset_view(r.lod_preset));
  bool changed = false;
  for (auto it = r.lod_nodes.begin(); it != r.lod_nodes.end();) {
    const std::shared_ptr<LodGraphicsNode> node = it->lock();
    if (!node) {
      it = r.lod_nodes.erase(it);
      continue;
    }
    const int before = node->selectedRung();
    const int rung = node->select(view);
    changed = changed || (before >= 0 && rung != before);
    publish_lod(r, node, rung, node->rungCount());
    ++it;
  }
  // lod: { rungs }: the rung each one wants, made the first time it is wanted (a frame's work, as a
  // repeat: copy's), then drawn in place of the one before.
  for (std::size_t i = 0; i < r.lod_groups.size();) {
    const std::shared_ptr<LodGroupNode> node = r.lod_groups[i].node.lock();
    if (!node || !r.sg) {
      r.lod_groups.erase(r.lod_groups.begin() + static_cast<std::ptrdiff_t>(i));
      continue;
    }
    // One that cannot be seen (hidden, or in a rung put away) is not chosen for, so it makes and
    // fetches nothing; it keeps the rung it had.
    if (!node->drawn()) {
      ++i;
      continue;
    }
    const int before = node->selectedRung();
    int rung = node->want(view);
    // A rung whose packages are still being fetched waits (the one drawn now stays meanwhile); one
    // whose package failed gives way to the finest coarser rung that can be drawn.
    if (rung >= 0 && !node->rungRealized(rung) && r.app)
      rung = rung_to_draw(r, *r.lod_groups[i].spec, *node, rung, before);
    if (rung >= 0 && !node->rungRealized(rung)) {
      std::vector<std::string> warns;
      const std::shared_ptr<const cvc::ariadne::SceneNode> spec = r.lod_groups[i].spec;
      realize_lod_rung(*r.sg, r, *spec, *node, rung, r.bind_prefix, r.options, &warns, r.assets);
      if (r.app)
        for (const std::string &w : warns)
          r.app->log(1, w + "\n");
    }
    const int now = rung >= 0 ? node->activate(rung) : before;
    changed = changed || (before >= 0 && now != before);
    publish_lod(r, node, now, node->rungCount());
    ++i;
  }
  std::erase_if(r.lod_published, [](const auto &kv) { return kv.first.expired(); }); // copies gone
  if (changed && r.sg)
    r.sg->invalidateShadowBake();
}

// --- repeat: (§5.4) ------------------------------------------------------------------------------

// A repeat: node is counted every frame: each of its warnings is given once.
void warn_once(SceneRepeatBinding &b, std::vector<std::string> *warnings, const std::string &m) {
  if (b.warned.insert(m).second)
    warn(warnings, m);
}

// A state value as a count: an integer, or a number truncated; anything else (unset included) 0.
long long count_of(const std::string &v) {
  try {
    std::size_t used = 0;
    const long long n = std::stoll(v, &used);
    if (used == v.size())
      return n;
  } catch (const std::exception &) {
  }
  try {
    const double d = std::stod(v);
    if (std::isfinite(d) && d > -9.2e18 && d < 9.2e18)
      return static_cast<long long>(d);
  } catch (const std::exception &) {
  }
  return 0;
}

// How many copies `b` draws now: its number, its key's value, or its expression on the document's
// read lane (options.count), clamped to 0..kSceneRepeatMax.
int repeat_count(RealizedScene &out, SceneRepeatBinding &b, std::vector<std::string> *warnings) {
  using Kind = cvc::ariadne::SceneRepeatCount::Kind;
  long long n = 0;
  switch (b.source.kind) {
  case Kind::none:
    return 0;
  case Kind::literal:
    return b.source.literal;
  case Kind::key:
    if (out.app)
      n = count_of(cvc::ariadne::read_or<std::string>(
          cvc::ariadne::kept_key(b.kept, *out.app, b.key), std::string()));
    break;
  case Kind::expression:
    if (!out.options.count) {
      warn_once(b, warnings,
                "ari: scene node '" + b.spec.id + "': repeat: " + b.source.text +
                    " is an expression, and this host counts none (no document runtime); no "
                    "copies");
      return 0;
    }
    n = out.options.count(b.source.text);
    break;
  }
  if (n < 0)
    n = 0;
  if (n > cvc::ariadne::kSceneRepeatMax) {
    warn_once(b, warnings,
              "ari: scene node '" + b.spec.id + "': repeat: count " + std::to_string(n) +
                  " is clamped to " + std::to_string(cvc::ariadne::kSceneRepeatMax));
    n = cvc::ariadne::kSceneRepeatMax;
  }
  return static_cast<int>(n);
}

// Three comma-separated numbers (a node's position / rotation / scale key) into out[3].
bool parse_triple(const std::string &v, float out[3]) {
  std::istringstream in(v);
  double x, y, z;
  char c1, c2;
  if (!(in >> x >> c1 >> y >> c2 >> z) || c1 != ',' || c2 != ',' || !(in >> std::ws).eof())
    return false; // three numbers and nothing after them, as the node reads its keys
  if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
    return false;
  out[0] = static_cast<float>(x);
  out[1] = static_cast<float>(y);
  out[2] = static_cast<float>(z);
  return true;
}

// A copy made at run time starts at the pose its node's keys already hold (a program that placed
// it before it existed, or an earlier copy of that index), rather than its template's transform:.
void keep_pose(cvc::app &app, const std::string &path, cvc::ariadne::SceneNode &copy) {
  const auto held = [&](const char *leaf, float out[3]) {
    cvc::state *s = cvc::ariadne::read_node(app, path + cvc::state::SEPARATOR + leaf);
    return s && parse_triple(s->value(), out);
  };
  float p[3], r[3], k[3];
  const bool hp = held("position", p);
  const bool hr = held("rotation", r);
  const bool hs = held("scale", k);
  if (!hp && !hr && !hs)
    return;
  copy.has_transform = true;
  for (int j = 0; j < 3; ++j) {
    if (hp)
      copy.position[j] = p[j];
    if (hr)
      copy.rotation[j] = r[j];
    if (hs)
      copy.scale[j] = k[j];
  }
}

bool same_node(const std::weak_ptr<GraphicsNode> &a, const std::weak_ptr<GraphicsNode> &b) {
  return !a.owner_before(b) && !b.owner_before(a);
}

// Copy `b.copies.size()` of `b`: realized as any node is, recording what it added to `out`. With
// `run_time` (a count that grew), it starts at the pose its keys hold (keep_pose). False when its
// parent has gone.
bool add_copy(SceneGraph &sg, RealizedScene &out, SceneRepeatBinding &b, bool run_time,
              std::vector<std::string> *warnings) {
  std::shared_ptr<GraphicsNode> parent;
  if (!b.top_level && !(parent = b.parent.lock()))
    return false;
  const int k = static_cast<int>(b.copies.size());
  auto spec =
      std::make_shared<cvc::ariadne::SceneNode>(cvc::ariadne::scene_node_instance(b.spec, k));
  if (run_time) {
    GraphicsNode *under = parent ? parent.get() : sg.getGraphicsRoot().get();
    if (under)
      keep_pose(sg.appContext(), under->getState().fullName() + ".children." + spec->id, *spec);
  }
  SceneRepeatBinding::Copy c;
  c.spec = spec;
  const std::size_t nodes0 = out.nodes.size(), vis0 = out.visibility.size(),
                    clip0 = out.clip.size(), repeats0 = out.repeats.size();
  c.ticks_begin = out.custom_ticks.size();
  std::set<std::string> top0;
  for (const auto &kv : sg.getAllGraphics())
    top0.insert(kv.first);
  const std::map<std::string, std::shared_ptr<const cvc::height_field>> fields0 = out.height_fields;
  std::vector<pending_body> bodies; // the loader leaves a copy none (its world is built once)
  realize_node(sg, *spec, out.bind_prefix, out, parent.get(), bodies, out.options, warnings,
               out.assets);
  c.ticks_end = out.custom_ticks.size();
  if (out.nodes.size() > nodes0 && out.nodes[nodes0].id == spec->id)
    c.node = out.nodes[nodes0].node;
  for (std::size_t j = nodes0; j < out.nodes.size(); ++j)
    c.nodes.push_back(out.nodes[j].node);
  for (std::size_t j = vis0; j < out.visibility.size(); ++j)
    c.visibility.insert(out.visibility[j].target_path);
  for (std::size_t j = clip0; j < out.clip.size(); ++j)
    c.clip.insert(out.clip[j].target_path);
  for (std::size_t j = repeats0; j < out.repeats.size(); ++j)
    c.nested.push_back(out.repeats[j]);
  for (const auto &kv : sg.getAllGraphics())
    if (!top0.count(kv.first)) {
      c.created.push_back(kv.first);
      if (std::find(out.created.begin(), out.created.end(), kv.first) == out.created.end())
        out.created.push_back(kv.first);
    }
  for (const auto &kv : out.height_fields) {
    const auto was = fields0.find(kv.first);
    if (was == fields0.end() || was->second != kv.second)
      c.fields.emplace_back(kv.first, kv.second);
  }
  b.copies.push_back(std::move(c));
  return true;
}

void remove_copies(SceneGraph &sg, RealizedScene &out, SceneRepeatBinding &b, std::size_t keep);

// The last copy of `b` goes, and everything it added to `out` with it: the repeat: nodes inside it
// first, then its entries, then its node (its custom_ticks before the node they serve).
void remove_last_copy(SceneGraph &sg, RealizedScene &out, SceneRepeatBinding &b) {
  SceneRepeatBinding::Copy &c = b.copies.back();
  for (const std::shared_ptr<SceneRepeatBinding> &inner : c.nested)
    if (inner->live) {
      remove_copies(sg, out, *inner, 0);
      inner->live = false;
    }
  const auto mine = [&c](const std::weak_ptr<GraphicsNode> &w) {
    for (const std::weak_ptr<GraphicsNode> &n : c.nodes)
      if (same_node(n, w))
        return true;
    return false;
  };
  std::erase_if(out.nodes, [&](const RealizedScene::TaggedNode &t) { return mine(t.node); });
  std::erase_if(out.volren_ticks, [&](const std::weak_ptr<VolRenNode> &w) {
    return w.expired() || mine(std::weak_ptr<GraphicsNode>(w.lock()));
  });
  std::erase_if(out.volslice_ticks, [&](const std::weak_ptr<VolSliceNode> &w) {
    return w.expired() || mine(std::weak_ptr<GraphicsNode>(w.lock()));
  });
  std::erase_if(out.lod_nodes, [&](const std::weak_ptr<LodGraphicsNode> &w) {
    return w.expired() || mine(std::weak_ptr<GraphicsNode>(w.lock()));
  });
  // Its data bindings go; a bound opacity names a data node by its index, so the indices of the
  // ones after them move down with them.
  std::vector<int> moved(out.data_nodes.size(), -1);
  {
    std::size_t kept = 0;
    for (std::size_t j = 0; j < out.data_nodes.size(); ++j) {
      if (mine(out.data_nodes[j].group))
        continue;
      moved[j] = static_cast<int>(kept);
      if (kept != j)
        out.data_nodes[kept] = std::move(out.data_nodes[j]);
      ++kept;
    }
    out.data_nodes.erase(out.data_nodes.begin() + static_cast<std::ptrdiff_t>(kept),
                         out.data_nodes.end());
  }
  std::erase_if(out.opacity, [&](const SceneOpacityBinding &o) { return mine(o.node); });
  for (SceneOpacityBinding &o : out.opacity)
    if (o.data >= 0)
      o.data =
          o.data < static_cast<int>(moved.size()) ? moved[static_cast<std::size_t>(o.data)] : -1;
  std::erase_if(out.visibility, [&](const cvc::ariadne::SceneVisibilityBinding &v) {
    return c.visibility.count(v.target_path) != 0;
  });
  std::erase_if(out.clip, [&](const cvc::ariadne::SceneClipBinding &v) {
    return c.clip.count(v.target_path) != 0;
  });
  for (const auto &[id, field] : c.fields)
    if (auto it = out.height_fields.find(id); it != out.height_fields.end() && it->second == field)
      out.height_fields.erase(it);
  // Its custom_ticks, [begin, end): every other copy's range past it moves down, and a copy's
  // range around it (an outer copy's) shrinks.
  const std::size_t b0 = c.ticks_begin, e0 = std::min(c.ticks_end, out.custom_ticks.size());
  if (e0 > b0) {
    const std::size_t len = e0 - b0;
    out.custom_ticks.erase(out.custom_ticks.begin() + static_cast<std::ptrdiff_t>(b0),
                           out.custom_ticks.begin() + static_cast<std::ptrdiff_t>(e0));
    for (const std::shared_ptr<SceneRepeatBinding> &other : out.repeats)
      for (SceneRepeatBinding::Copy &o : other->copies) {
        if (&o == &c)
          continue;
        if (o.ticks_begin >= e0) {
          o.ticks_begin -= len;
          o.ticks_end -= len;
        } else if (o.ticks_begin <= b0 && o.ticks_end >= e0) {
          o.ticks_end -= len;
        }
      }
  }
  if (std::shared_ptr<GraphicsNode> node = c.node.lock()) {
    if (b.top_level) {
      if (sg.hasGraphics(c.spec->id) && sg.getGraphics(c.spec->id) == node)
        sg.removeGraphics(c.spec->id);
    } else if (std::shared_ptr<GraphicsNode> parent = b.parent.lock()) {
      parent->removeGraphicsChild(node);
    }
  }
  for (const std::string &id : c.created) { // its top-level graphics (a custom type's beside it)
    if (id != c.spec->id && sg.hasGraphics(id))
      sg.removeGraphics(id);
    std::erase(out.created, id);
  }
  b.copies.pop_back();
}

// `b`'s copies past the first `keep` go, the last first. The poses they published wait in the
// scene's publisher, which writes them on its own thread: flushed now, they land before the copies
// go, never over what a program writes for the next copy of that index.
void remove_copies(SceneGraph &sg, RealizedScene &out, SceneRepeatBinding &b, std::size_t keep) {
  if (b.copies.size() > keep)
    sg.publisher().flush();
  while (b.copies.size() > keep)
    remove_last_copy(sg, out, b);
}

void realize_repeat(SceneGraph &sg, const cvc::ariadne::SceneNode &n, RealizedScene &out,
                    GraphicsNode *parent, const RealizeOptions &options,
                    std::vector<std::string> *warnings,
                    const std::vector<cvc::ariadne::SceneAsset> &assets) {
  if (out.repeats.empty()) { // what the copies a count adds later are realized with
    out.options = options;
    out.assets = assets;
  }
  auto b = std::make_shared<SceneRepeatBinding>();
  b->spec = n;
  b->source = cvc::ariadne::scene_repeat_count(n.repeat);
  if (b->source.kind == cvc::ariadne::SceneRepeatCount::Kind::key)
    b->key = cvc::ariadne::resolve_bind(out.bind_prefix, b->source.text);
  b->top_level = parent == nullptr;
  if (parent)
    b->parent = std::static_pointer_cast<GraphicsNode>(parent->shared_from_this());
  if (n.body.present || !n.world.empty())
    warn(warnings, "ari: scene node '" + n.id +
                       "': body: and world: are not supported on a repeat: node; its copies "
                       "have neither");
  b->spec.body = cvc::ariadne::SceneBody{};
  b->spec.world.clear();
  out.repeats.push_back(b);
  const int count = repeat_count(out, *b, warnings);
  for (int k = 0; k < count; ++k)
    if (!add_copy(sg, out, *b, /*run_time=*/false, warnings))
      break;
}

} // namespace

int sync_scene_repeats(RealizedScene &realized, std::vector<std::string> *warnings) {
  if (realized.repeats.empty() || !realized.sg)
    return 0;
  SceneGraph &sg = *realized.sg;
  int changed = 0;
  // By index: a copy that grows may add repeat: nodes of its own (they count themselves as they
  // are made); one whose outer copy went is dropped after the pass.
  for (std::size_t j = 0; j < realized.repeats.size(); ++j) {
    std::shared_ptr<SceneRepeatBinding> b = realized.repeats[j];
    if (!b->live)
      continue;
    if (!b->top_level && b->parent.expired()) { // its parent went another way
      remove_copies(sg, realized, *b, 0);
      b->live = false;
      continue;
    }
    const std::size_t want = static_cast<std::size_t>(repeat_count(realized, *b, warnings));
    const std::size_t had = b->copies.size();
    if (want < had)
      remove_copies(sg, realized, *b, want);
    while (b->copies.size() < want)
      if (!add_copy(sg, realized, *b, /*run_time=*/true, warnings))
        break;
    changed += static_cast<int>(want > had ? want - had : had - want);
  }
  std::erase_if(realized.repeats,
                [](const std::shared_ptr<SceneRepeatBinding> &b) { return !b->live; });
  return changed;
}

namespace {

LightNode::Kind light_kind(const std::string &k) {
  if (k == "spot")
    return LightNode::Kind::Spot;
  if (k == "fill")
    return LightNode::Kind::Fill;
  return LightNode::Kind::Directional; // default + anything unrecognized
}

// Map the DSL's snake_case rig name to a StageLighting preset. Mapped explicitly —
// StageLighting::presetName() is hyphenated ("three-point"), so it would NOT match a
// `.ari` `rig: three_point`; do not "simplify" this into presetName().
StageLighting::Preset preset_from(const std::string &r) {
  if (r == "overhead")
    return StageLighting::Preset::Overhead;
  if (r == "dramatic")
    return StageLighting::Preset::Dramatic;
  if (r == "flat")
    return StageLighting::Preset::Flat;
  return StageLighting::Preset::ThreePoint; // "three_point" + default
}

void realize_light(SceneGraph &sg, const cvc::ariadne::SceneLight &l, RealizedScene &out,
                   std::vector<std::string> *warnings) {
  if (!l.rig.empty()) {
    // A named StageLighting rig — a whole lighting SETUP, not one light. The rig must outlive the
    // render loop: ~StageLighting removes its lights, so RealizedScene owns it (the host keeps
    // RealizedScene alive).
    auto rig = std::make_unique<StageLighting>(sg);
    // Aim the rig: an explicit stage: { center, radius } (a TIGHT cone on the subject → a crisp
    // shadow map), else frame the realized geometry (lights are excluded from the bounds).
    if (l.has_stage) {
      rig->setStage(l.stage_center[0], l.stage_center[1], l.stage_center[2], l.stage_radius);
    } else {
      const cvc::bounding_box bb = sg.computeGraphicsBounds();
      if (!bb.isNull())
        rig->frameBounds(bb.minx, bb.miny, bb.minz, bb.maxx, bb.maxy, bb.maxz);
    }
    rig->applyPreset(preset_from(l.rig));
    // Optional per-knob tuning ON TOP of the preset (each gated so an unset knob keeps the preset).
    if (l.has_sun)
      rig->setSun(l.sun);
    if (l.has_key)
      rig->setKey(l.key_intensity, l.key_azimuth, l.key_elevation, l.key_cone);
    if (l.has_fill)
      rig->setFill(l.fill);
    if (l.has_back)
      rig->setBack(l.back);
    if (l.has_warmth)
      rig->setWarmth(l.warmth);
    if (l.has_environment)
      rig->setEnvironment(l.environment);
    if (l.has_rig_ambient)
      rig->setAmbient(l.rig_ambient);
    if (l.has_wash)
      rig->setWash(l.wash, l.wash > 0.0f ? l.wash_count : 0, l.wash_height);
    // applyPreset commits its baseline; the setters above need an explicit apply() to take effect.
    if (l.has_key || l.has_fill || l.has_back || l.has_warmth || l.has_environment ||
        l.has_rig_ambient || l.has_wash || l.has_stage || l.has_sun)
      rig->apply();
    out.rigs.push_back(std::move(rig));
    return;
  }
  auto ln = sg.addLight(l.id);
  if (!ln) {
    warn(warnings, "ari: scene light '" + l.id + "' could not be created");
    return;
  }
  const LightNode::Kind kind = light_kind(l.kind);
  ln->setKind(kind); // FIRST: gates setCone's per-kind clamp
  ln->setColor(l.color[0], l.color[1], l.color[2]);
  ln->setIntensity(l.intensity);
  if (kind == LightNode::Kind::Directional) {
    ln->setDirection(l.azimuth, l.elevation); // a sun (SceneGraph's azimuth); no pos/target
  } else {
    ln->setPosition(l.pos[0], l.pos[1], l.pos[2]);
    ln->setTarget(l.target[0], l.target[1], l.target[2]);
    ln->setCone(l.cone);
  }
}

} // namespace

// --- helpers shared with custom node realizers (scene_realize.h) -------------

// `fit:` — bake a "stand this mesh on the ground" normalization into `raw`: optionally rotate a
// canonical Y-up mesh +90° about X to Z-up ((x,y,z)->(x,-z,y), a proper rotation so winding and
// normals stay valid), centre it in XY, sit its base on z=0, and scale its tallest extent to
// `height`. Returns a fresh geometry (points/normals/tris/colours), leaving `raw` untouched. This
// is the general form of bunny_shadow.cpp's stand_bunny — placing an arbitrarily-authored mesh
// predictably on a ground plane.
cvc::geometry fit_to_ground(const cvc::geometry &raw, bool up_y, float height) {
  return fit_to_ground(raw, up_y ? 'y' : 'z', false, height);
}

// The rest are core libcvc's (cvc/ariadne/scene_geometry.h), so a headless host builds the same
// bodies a window draws.
void turn_up_point(char up, bool flip, const double in[3], double out[3]) {
  cvc::ariadne::turn_up_point(up, flip, in, out);
}

char fit_up_axis(const cvc::ariadne::SceneNode &n) { return cvc::ariadne::fit_up_axis(n); }

cvc::geometry turn_up(const cvc::geometry &raw, char up, bool flip) {
  return cvc::ariadne::turn_up(raw, up, flip);
}

cvc::geometry fit_to_ground(const cvc::geometry &raw, char up, bool flip, float height) {
  return cvc::ariadne::fit_to_ground(raw, up, flip, height);
}

// The mesh a `type: geometry` node declares: core libcvc reads it (read_scene_node_geometry).
namespace {

bool read_node_geometry_and_field(SceneGraph &sg, const cvc::ariadne::SceneNode &n,
                                  cvc::geometry &geom,
                                  std::shared_ptr<const cvc::height_field> &field,
                                  std::vector<std::string> *warnings) {
  return cvc::ariadne::read_scene_node_geometry(sg.appContext(), n, geom, field, warnings);
}

} // namespace

bool read_node_geometry(SceneGraph &sg, const cvc::ariadne::SceneNode &n, cvc::geometry &geom,
                        std::vector<std::string> *warnings) {
  std::shared_ptr<const cvc::height_field> field;
  return read_node_geometry_and_field(sg, n, geom, field, warnings);
}

namespace {
// The node's uv block on `uvs`: flips, quarter turns (the image counter-clockwise on the surface,
// so the coordinates clockwise about the centre), then scale and offset.
void transform_uvs(cvc::geometry::uvs_t &uvs, const cvc::ariadne::SceneNode &n) {
  for (auto &uv : uvs) {
    double u = n.uv_flip_u ? 1.0 - uv[0] : uv[0];
    double v = n.uv_flip_v ? 1.0 - uv[1] : uv[1];
    for (int turn = 0; turn < n.uv_rotate / 90; ++turn) {
      const double du = u - 0.5, dv = v - 0.5;
      u = 0.5 + dv;
      v = 0.5 - du;
    }
    uv[0] = u * n.uv_scale[0] + n.uv_offset[0];
    uv[1] = v * n.uv_scale[1] + n.uv_offset[1];
  }
}
} // namespace

void apply_uv_transform(GeometryNode &g, const cvc::ariadne::SceneNode &n) {
  if (!n.has_uv_transform || !g.getGeometry() || g.getGeometry()->const_uvs().empty())
    return;
  cvc::geometry mesh = *g.getGeometry(); // copy-on-write: only its UVs are new
  transform_uvs(mesh.uvs(), n);
  g.setGeometry(mesh);
}

void apply_node_material(GeometryNode &g, const cvc::ariadne::SceneNode &n) {
  if (!n.has_material)
    return;
  g.setUseSingleColor(n.use_single_color);
  g.setColor(n.color[0], n.color[1], n.color[2]);
  if (n.has_pbr) { // physically based: the Phong keys do not apply
    g.setMetallic(n.pbr_metallic);
    g.setRoughness(n.pbr_roughness);
    g.setEmissive(n.pbr_emissive[0], n.pbr_emissive[1], n.pbr_emissive[2]);
    g.setCoat(n.pbr_coat, n.pbr_coat_roughness);
    g.setPBR(true);
  } else {
    g.setAmbient(n.ambient);
    g.setDiffuse(n.diffuse);
    if (n.has_specular) {
      g.setSpecular(n.specular);
      g.setSpecularPower(n.specular_power);
    }
  }
  if (n.has_opacity) // see-through below 1, even when forced opaque (GeometryNode::setForceOpaque)
    g.setOpacity(n.opacity);
}

// A dim³ signed-distance-field volume of a mesh, framed like the volume demos' bunny_sdf: the grid
// spans the mesh extents padded 10% (cubic). Lets a volren/volslice node declare
// `source: { sdf: { mesh:, dim: } }` instead of a pre-baked volume file.
cvc::volume sdf_volume_of_mesh(cvc::app &app, const cvc::geometry &mesh, int dim,
                               cvc::sdf_algorithm algorithm) {
#if CVC_ENABLE_SDF
  const cvc::bounding_box e = mesh.extents();
  const double ext = std::max({e.maxx - e.minx, e.maxy - e.miny, e.maxz - e.minz});
  const double half = ext * 1.1 * 0.5;
  const double cx = 0.5 * (e.minx + e.maxx), cy = 0.5 * (e.miny + e.maxy),
               cz = 0.5 * (e.minz + e.maxz);
  const cvc::bounding_box bbox(cx - half, cy - half, cz - half, cx + half, cy + half, cz + half);
  const int d = dim > 0 ? dim : 64;
  return cvc::sdf(app, mesh, cvc::dimension(d, d, d), bbox, algorithm);
#else
  (void)app;
  (void)mesh;
  (void)dim;
  (void)algorithm;
  throw std::runtime_error("source: { sdf } needs a CVC_ENABLE_SDF build");
#endif
}

cvc::volume sdf_volume_from_mesh(cvc::app &app, const std::string &mesh_uri, int dim,
                                 bool apply_fit, bool fit_up_y, float fit_height,
                                 cvc::sdf_algorithm algorithm) {
  return sdf_volume_from_mesh(app, mesh_uri, dim, apply_fit, fit_up_y ? 'y' : 'z', false,
                              fit_height, algorithm);
}

cvc::volume sdf_volume_from_mesh(cvc::app &app, const std::string &mesh_uri, int dim,
                                 bool apply_fit, char fit_up, bool fit_flip, float fit_height,
                                 cvc::sdf_algorithm algorithm, bool untrusted) {
#if CVC_ENABLE_SDF
  cvc::geometry mesh = cvc::ariadne::read_scene_mesh_file(app, mesh_uri, untrusted);
  if (apply_fit) // stand/centre/scale the mesh before the SDF, so the volume is framed like it
    mesh = fit_to_ground(mesh, fit_up, fit_flip, fit_height);
  return sdf_volume_of_mesh(app, mesh, dim, algorithm);
#else
  (void)app;
  (void)mesh_uri;
  (void)dim;
  (void)apply_fit;
  (void)fit_up;
  (void)fit_flip;
  (void)fit_height;
  (void)algorithm;
  (void)untrusted;
  throw std::runtime_error("source: { sdf } needs a CVC_ENABLE_SDF build");
#endif
}

namespace {

// SH17d-6e the mesh a generator's params name, for a request of an application in a process of
// its own (DataSpec::process): resolved here as a scene node's file is (resolve_node_file, against
// the document's directory) and parsed in that process (read_scene_source_mesh), a molecule's
// surface made there with `molecule`'s params (read_scene_source_molecule). What the generator
// does with it after, simplifying, fitting, its SDF, is done here. Its errors are the generator's.
// A sandboxed caller's request (data-generate sets DataSpec::sandbox) keeps its principal across:
// its file is resolved in its own directory only, and the process reads it as a stranger's, as it
// reads a sandboxed document's scene sources.
cvc::geometry generator_mesh_in_process(cvc::ariadne::DataDecode &d, const std::string &generator,
                                        const std::string &mesh,
                                        const molecule_surface_spec *molecule) {
  const std::string at = "generate: " + generator + ": ";
  const cvc::ariadne::ResolvedFile f =
      cvc::ariadne::resolve_node_file(d.app, mesh, d.spec.base, !d.spec.sandbox.empty());
  if (!f.ok)
    throw std::runtime_error(at + "mesh " + f.error);
  cvc::ariadne::SceneSourceOrigin o;
  o.node = d.node; // its store node, "data.<key>"
  o.process = d.spec.process;
  if (!d.spec.sandbox.empty()) {
    auto who = std::make_shared<cvc::ariadne::ScopePrincipal>();
    who->principal = d.spec.sandbox;
    o.sandbox = std::move(who);
  }
  try {
    if (!molecule)
      return cvc::ariadne::read_scene_source_mesh(d.app, o, "mesh", mesh, f);
    cvc::ariadne::MoleculeSurfaceParams p;
    p.blobbiness = molecule->blobbiness;
    p.resolution = molecule->resolution;
    p.isovalue = molecule->isovalue;
    p.hydrogens = molecule->hydrogens;
    return cvc::ariadne::read_scene_source_molecule(d.app, o, "mesh", mesh, f, p);
  } catch (const std::exception &e) {
    throw std::runtime_error(at + e.what());
  }
}

} // namespace

void register_sdf_data_generator(cvc::app &app) {
  cvc::ariadne::register_data_generator(app, "sdf", [](cvc::ariadne::DataDecode &d) {
    namespace pt = boost::property_tree;
    pt::ptree j;
    try {
      std::istringstream in(d.spec.params.empty() ? std::string("{}") : d.spec.params);
      pt::read_json(in, j);
    } catch (const std::exception &e) {
      throw std::runtime_error(std::string("generate: sdf: params are not a JSON object: ") +
                               e.what());
    }
    const std::string given = j.get<std::string>("mesh", "");
    std::string mesh = given;
    if (mesh.empty())
      throw std::runtime_error("generate: sdf: params need a mesh (a mesh URI or a file)");
    if (!d.spec.base.empty() && d.spec.base.find("://") == std::string::npos) {
      std::error_code ec; // a file beside the document; an embedded mesh's name stays as it is
      const std::filesystem::path beside = std::filesystem::path(d.spec.base) / mesh;
      if (std::filesystem::path(mesh).is_relative() && std::filesystem::exists(beside, ec))
        mesh = beside.string();
    }
    const int dim = j.get<int>("dim", 64);
    if (dim < 2 || dim > 1024)
      throw std::runtime_error("generate: sdf: dim " + std::to_string(dim) +
                               " is not between 2 and 1024");
    const std::string alg = j.get<std::string>("algorithm", "v2");
    cvc::sdf_algorithm algorithm = cvc::SDF_V2;
    if (alg == "v1")
      algorithm = cvc::SDF_V1;
    else if (alg == "igl")
      algorithm = cvc::mesh_ops_available() ? cvc::SDF_IGL : cvc::SDF_V2;
    else if (alg != "v2")
      throw std::runtime_error("generate: sdf: algorithm '" + alg + "' is not v1, v2 or igl");
    const boost::optional<pt::ptree &> fit = j.get_child_optional("fit");
    const std::string up = fit ? fit->get<std::string>("up", "z") : std::string("z");
    const char fit_up = up == "y" ? 'y' : up == "x" ? 'x' : 'z';
    const bool flip = fit && (fit->get<std::string>("flip", "false") == "true" ||
                              fit->get<std::string>("flip", "0") == "1");
    const float height = fit ? fit->get<float>("height", 1.0f) : 1.0f;
    std::shared_ptr<const cvc::volume> vol;
    if (!d.spec.process.empty()) { // SH17d-6e parsed in its process, its SDF made here
      cvc::geometry m = generator_mesh_in_process(d, "sdf", given, nullptr);
      if (fit)
        m = fit_to_ground(m, fit_up, flip, height);
      vol = std::make_shared<const cvc::volume>(sdf_volume_of_mesh(d.app, m, dim, algorithm));
    } else {
      vol = std::make_shared<const cvc::volume>(sdf_volume_from_mesh(
          d.app, mesh, dim, static_cast<bool>(fit), fit_up, flip, height, algorithm));
    }
    d.out("volume").value(std::string("volume"));
    d.out("volume").data(boost::any(std::move(vol)));
    return std::vector<cvc::archive::file>(); // its output written: no files to decode
  });
}

void register_mesh_data_generator(cvc::app &app) {
  cvc::ariadne::register_data_generator(app, "mesh", [](cvc::ariadne::DataDecode &d) {
    namespace pt = boost::property_tree;
    pt::ptree j;
    try {
      std::istringstream in(d.spec.params.empty() ? std::string("{}") : d.spec.params);
      pt::read_json(in, j);
    } catch (const std::exception &e) {
      throw std::runtime_error(std::string("generate: mesh: params are not a JSON object: ") +
                               e.what());
    }
    const std::string given = j.get<std::string>("mesh", "");
    std::string mesh = given;
    if (mesh.empty())
      throw std::runtime_error("generate: mesh: params need a mesh (a mesh URI or a file)");
    if (!d.spec.base.empty() && d.spec.base.find("://") == std::string::npos) {
      std::error_code ec; // a file beside the document; an embedded mesh's name stays as it is
      const std::filesystem::path beside = std::filesystem::path(d.spec.base) / mesh;
      if (std::filesystem::path(mesh).is_relative() && std::filesystem::exists(beside, ec))
        mesh = beside.string();
    }
    const long triangles = j.get<long>("triangles", 0);
    if (triangles < 0)
      throw std::runtime_error("generate: mesh: triangles " + std::to_string(triangles) +
                               " is negative");
    // A molecule file: its blur map's isosurface, as mesh_lab makes it (TexMol's defaults).
    cvc::geometry g;
    if (is_molecule_path(d.app, mesh)) {
      molecule_surface_spec ms;
      ms.blobbiness = j.get<double>("blobbiness", ms.blobbiness);
      ms.resolution = j.get<double>("resolution", ms.resolution);
      ms.isovalue = j.get<double>("isovalue", ms.isovalue);
      ms.hydrogens = j.get<std::string>("hydrogens", "false") == "true" ||
                     j.get<std::string>("hydrogens", "0") == "1";
      if (!(ms.resolution > 0.0))
        throw std::runtime_error("generate: mesh: resolution must be positive");
      // SH17d-6e made in its process when the request has one
      g = d.spec.process.empty() ? molecule_mesh(d.app, mesh, ms)
                                 : generator_mesh_in_process(d, "mesh", given, &ms);
    } else if (!d.spec.process.empty()) { // SH17d-6e parsed in its process
      g = generator_mesh_in_process(d, "mesh", given, nullptr);
    } else {
      g = cvc::read_geometry(d.app, mesh);
    }
    if (triangles > 0 && g.const_tris().size() > std::size_t(triangles)) {
      cvc::simplify_params sp;
      sp.target_tris = std::uint64_t(triangles);
      g = cvc::simplify(g, sp);
    }
    if (const boost::optional<pt::ptree &> fit = j.get_child_optional("fit")) {
      const std::string up = fit->get<std::string>("up", "z");
      const bool flip = fit->get<std::string>("flip", "false") == "true" ||
                        fit->get<std::string>("flip", "0") == "1";
      g = fit_to_ground(g,
                        up == "y"   ? 'y'
                        : up == "x" ? 'x'
                                    : 'z',
                        flip, fit->get<float>("height", 1.0f));
    }
    d.out("geometry").value(std::string("geometry"));
    d.out("geometry")
        .data(boost::any(std::shared_ptr<const cvc::geometry>(
            std::make_shared<const cvc::geometry>(std::move(g)))));
    return std::vector<cvc::archive::file>(); // its output written: no files to decode
  });
}

// The volume a volren/volslice (or custom) node draws: loaded from `source: { file }`, or computed
// as the SDF of a mesh (`source: { sdf: { mesh:, dim:, algorithm: } }`). Throws on failure — the
// caller's try/catch warns and skips the node.
cvc::volume load_node_volume(SceneGraph &sg, const cvc::ariadne::SceneNode &n,
                             std::vector<std::string> *warnings) {
  if (!n.source_sdf_mesh.empty()) {
    // algorithm: v1 | v2 (the default) | igl. igl (fast winding-number sign + exact AABB distance)
    // needs a CVC_ENABLE_LIBIGL build; without one it falls back to v2 and says so.
    cvc::sdf_algorithm alg = cvc::SDF_V2;
    if (n.sdf_algorithm == "v1") {
      alg = cvc::SDF_V1;
    } else if (n.sdf_algorithm == "igl") {
      if (cvc::mesh_ops_available())
        alg = cvc::SDF_IGL;
      else
        warn(warnings, "ari: scene node '" + n.id +
                           "': source.sdf.algorithm 'igl' needs a CVC_ENABLE_LIBIGL build — using "
                           "v2");
    } else if (!n.sdf_algorithm.empty() && n.sdf_algorithm != "v2") {
      warn(warnings, "ari: scene node '" + n.id + "': source.sdf.algorithm '" + n.sdf_algorithm +
                         "' is not v1, v2 or igl — using v2");
    }
    // The mesh: a relative path the document's, else the working directory's (resolve_node_file);
    // a name no file has (stanford.bunny) is left to the geometry handlers as it is. A sandboxed
    // document's (ARIADNE_SHELL.md 4.12) is its own directory's or nothing, but for the built-in
    // bunny, and is read as a stranger's.
    const bool sandboxed = n.sandbox != nullptr;
    std::string mesh = n.source_sdf_mesh;
    cvc::ariadne::ResolvedFile file = cvc::ariadne::resolve_node_file(
        sg.appContext(), mesh, n.base_dir, sandboxed); // alive for the read
    std::error_code ec;
    if (file.ok && (std::filesystem::exists(file.path, ec) ||
                    (sandboxed && !cvc::ariadne::sandbox_builtin_mesh(mesh))))
      mesh = file.path;
    if (!n.process.empty() && file.ok && mesh == file.path) {
      // SH17d-6 the mesh's file parsed in the node's sandbox process; its SDF made here, as below.
      cvc::geometry g =
          cvc::ariadne::read_scene_source_mesh(sg.appContext(), n, "sdf", n.source_sdf_mesh, file);
      if (n.has_fit)
        g = fit_to_ground(g, cvc::ariadne::fit_up_axis(n), n.fit_flip, n.fit_height);
      return sdf_volume_of_mesh(sg.appContext(), g, n.sdf_dim, alg);
    }
    return sdf_volume_from_mesh(sg.appContext(), mesh, n.sdf_dim, n.has_fit,
                                cvc::ariadne::fit_up_axis(n), n.fit_flip, n.fit_height, alg,
                                sandboxed);
  }
  cvc::ariadne::ResolvedFile src = resolve_source(sg.appContext(), n, warnings);
  if (!src.ok)
    throw std::runtime_error("unresolved source");
  return cvc::ariadne::read_scene_source_volume(sg.appContext(), n, "source", n.source_file, src);
}

namespace {

// The scene's world, built by core libcvc (cvc::ariadne::SceneWorld) from the nodes that declared a
// body: their specs, their world matrices from the spec (as a headless host composes them, so both
// make the same world), the meshes the nodes already hold, the terrains' grids, the colliders a
// custom node makes (out.colliders: a water's), the dataset a custom node puts (out.body_data: a
// generated world's) and the data nodes' datasets (their bodies
// come once a dataset is ready, at the world's sync). The moving bodies are bound to their nodes so
// tick_scene draws them where physics has them. Problems warn (naming the node) and leave that body
// out; nothing here throws.
void realize_physics(SceneGraph &sg, const cvc::ariadne::Scene &scene,
                     const std::vector<pending_body> &pending, RealizedScene &out,
                     const std::string &stats_key, std::vector<std::string> *warnings) {
  std::map<const cvc::ariadne::SceneNode *, std::array<double, 16>> matrices;
  cvc::ariadne::scene_world_matrices(scene, matrices);
  std::vector<cvc::ariadne::SceneBodyInput> inputs;
  std::map<std::string, std::shared_ptr<GraphicsNode>> nodes;
  for (const pending_body &p : pending) {
    cvc::ariadne::SceneBodyInput in;
    in.spec = p.spec;
    auto m = matrices.find(p.spec);
    if (m != matrices.end())
      in.world = m->second;
    if (auto d = out.body_data.find(p.spec->id); d != out.body_data.end()) {
      in.data_path = d->second; // a dataset the node puts (a generated world's)
    } else if (auto c = out.colliders.find(p.spec->id); c != out.colliders.end() && c->second) {
      in.colliders = c->second; // a custom node's own colliders (a water's)
    } else {
      auto gnode = std::dynamic_pointer_cast<GeometryNode>(p.node);
      if (gnode && gnode->getGeometry()) // a copy-on-write copy: the buffers are shared
        in.geometry = std::make_shared<const cvc::geometry>(*gnode->getGeometry());
    }
    inputs.push_back(std::move(in));
    nodes[p.spec->id] = p.node;
  }
  for (const SceneDataBinding &b : out.data_nodes) // a dataset's bodies come with the dataset
    if (b.spec.body.present) {
      cvc::ariadne::SceneBodyInput in;
      in.spec = &b.spec;
      for (const auto &m : matrices) // the node's matrix, by id (the binding holds a copy)
        if (m.first->id == b.spec.id)
          in.world = m.second;
      in.data_path = b.path;
      inputs.push_back(std::move(in));
    }
  // On the scene's clock: a mounted document's own (ARIADNE_SHELL.md 4.4), else the app's.
  cvc::ariadne::SceneWorld::use_vehicle_clock(out.scene_world_clock(), scene, warnings);
  out.world =
      cvc::ariadne::SceneWorld::build(sg.appContext(), scene.physics, inputs, out.height_fields,
                                      stats_key, warnings, out.own_world_clock());
  if (!out.world)
    return;
  out.physics = &out.world->world();
  out.physics_binding = std::make_unique<physics_scene_binding>(*out.physics);
  for (const cvc::ariadne::SceneWorldBody &b : out.world->bodies()) {
    out.bodies.emplace_back(b.node, b.id);
    if (b.moves) // a static body never moves: the node stays as realized
      out.physics_binding->bind(b.id, nodes[b.node], b.body_from_visual.data());
  }
  out.body_nodes = std::move(nodes);
}

} // namespace

namespace {
// ---- animations: (scene_animation.h) ------------------------------------------------------------

// The nodes a track names: every realized node with its id; for a path a/b/c, the c under the b
// under each node a.
std::vector<std::weak_ptr<GraphicsNode>> animated_nodes(const RealizedScene &r,
                                                        const std::string &name) {
  std::vector<std::weak_ptr<GraphicsNode>> out;
  std::vector<GraphicsNode *> seen;
  const std::size_t slash = name.find('/');
  const std::string head = name.substr(0, slash);
  for (const RealizedScene::TaggedNode &tagged : r.nodes) {
    if (tagged.id != head)
      continue;
    std::shared_ptr<GraphicsNode> n = tagged.node.lock();
    for (std::size_t at = slash; n && at != std::string::npos;) {
      const std::size_t next = name.find('/', at + 1);
      n = n->findChildByName(name.substr(at + 1, next == std::string::npos ? next : next - at - 1));
      at = next;
    }
    if (n && std::find(seen.begin(), seen.end(), n.get()) == seen.end()) {
      seen.push_back(n.get());
      out.push_back(n);
    }
  }
  return out;
}

// A node track's value on one node.
void set_animated_key(GraphicsNode &n, const std::string &key, const std::vector<double> &v) {
  if (key == "position") {
    n.setPosition(v[0], v[1], v[2]);
  } else if (key == "rotation") {
    n.setRotation(v[0], v[1], v[2]);
  } else if (key == "scale") {
    n.setScale(v[0], v[1], v[2]);
  } else if (key == "visible") {
    n.setVisible(v[0] > 0.5);
  } else { // color or opacity: the node's mesh, or each rung of its LOD ladder
    const auto set = [&](GraphicsNode *g) {
      auto *mesh = dynamic_cast<GeometryNode *>(g);
      if (!mesh)
        return;
      if (key == "color")
        mesh->setColor(std::clamp(v[0], 0.0, 1.0), std::clamp(v[1], 0.0, 1.0),
                       std::clamp(v[2], 0.0, 1.0));
      else
        mesh->setOpacity(std::clamp(v[0], 0.0, 1.0));
    };
    set(&n);
    if (auto *lod = dynamic_cast<LodGraphicsNode *>(&n))
      for (int k = 0; k < lod->rungCount(); ++k)
        set(lod->rung(k).get());
  }
}

// Numbers as a state value: one as it is, several joined by commas (as a node's position key).
std::string animation_text(const std::vector<double> &v) {
  std::string s;
  char buf[32];
  for (std::size_t k = 0; k < v.size(); ++k) {
    std::snprintf(buf, sizeof buf, "%.9g", v[k]);
    s += (k ? "," : "") + std::string(buf);
  }
  return s;
}

std::string key_text(cvc::state_key &key) {
  try {
    cvc::state *s = key.find();
    return s ? s->value() : std::string();
  } catch (const std::exception &) {
    return std::string();
  }
}

bool truthy(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s == "1" || s == "true" || s == "yes" || s == "on";
}

// A clip: track at `time`: its node's model posed that far into its clip, fitted as the node's
// mesh was, and drawn by every node the track names. A node whose mesh is not the model's (another
// vertex count: a LOD ladder, a model: in its place) is left as it is, said once.
void pose_clip_track(RealizedScene &r, const cvc::ariadne::SceneAnimationTrack &tr,
                     SceneAnimationBinding::Target &tg, double time) {
  if (!tg.model || tg.clip < 0)
    return;
  bool stale = tg.found_among != r.nodes.size();
  for (const std::weak_ptr<GraphicsNode> &w : tg.nodes)
    stale = stale || w.expired();
  if (stale) {
    tg.nodes = animated_nodes(r, tr.node);
    tg.found_among = r.nodes.size();
  }
  cvc::geometry::points_t points;
  cvc::geometry::normals_t normals;
  tg.model->posed(tg.clip, time, points, normals);
  if (tg.fitted) {
    cvc::ariadne::apply_scene_fit(tg.fit, points, normals, tg.xyz, tg.normal_xyz);
  } else {
    tg.xyz.resize(points.size() * 3);
    for (std::size_t i = 0; i < points.size(); ++i)
      for (int a = 0; a < 3; ++a)
        tg.xyz[3 * i + a] = points[i][a];
    tg.normal_xyz.resize(normals.size() * 3);
    for (std::size_t i = 0; i < normals.size(); ++i)
      for (int a = 0; a < 3; ++a)
        tg.normal_xyz[3 * i + a] = normals[i][a];
  }
  for (const std::weak_ptr<GraphicsNode> &w : tg.nodes) {
    const std::shared_ptr<GraphicsNode> n = w.lock();
    auto *mesh = dynamic_cast<GeometryNode *>(n.get());
    const cvc::geometry *g =
        mesh && !dynamic_cast<LodGraphicsNode *>(n.get()) ? mesh->getGeometry() : nullptr;
    if (!g || g->num_points() * 3 != tg.xyz.size()) {
      if (n && tg.refused.insert(n.get()).second && r.app)
        r.app->log(1, "ari: scene node '" + tr.node + "': its mesh is not its model's (" +
                          std::to_string(g ? g->num_points() : 0) + " points, the model " +
                          std::to_string(tg.xyz.size() / 3) + "): clip '" + tr.clip +
                          "' does not pose it\n");
      continue;
    }
    mesh->updateVertices(tg.xyz);
    if (!tg.normal_xyz.empty() && g->const_normals().size() * 3 == tg.normal_xyz.size())
      mesh->updateNormals(tg.normal_xyz);
  }
}

// Set what each track moves to its value at the playhead.
void apply_animation(RealizedScene &r, SceneAnimationBinding &b) {
  std::vector<double> v;
  for (std::size_t i = 0; i < b.anim.tracks.size() && i < b.targets.size(); ++i) {
    const cvc::ariadne::SceneAnimationTrack &tr = b.anim.tracks[i];
    SceneAnimationBinding::Target &tg = b.targets[i];
    if (!tr.clip.empty()) {
      pose_clip_track(r, tr, tg, b.head.time);
      continue;
    }
    cvc::ariadne::sample_track(tr, b.head.time, v);
    if (v.empty())
      continue;
    if (!tr.state.empty()) {
      const std::string text = animation_text(v);
      if (text != tg.written && r.app) {
        cvc::ariadne::write<std::string>(
            cvc::ariadne::kept_key(tg.state_key, *r.app, tg.state_path), text);
        tg.written = text;
      }
      continue;
    }
    bool stale = tg.found_among != r.nodes.size();
    for (const std::weak_ptr<GraphicsNode> &w : tg.nodes)
      stale = stale || w.expired();
    if (stale) { // the scene's nodes changed (a repeat: copy came or went): find them again
      tg.nodes = animated_nodes(r, tr.node);
      tg.found_among = r.nodes.size();
    }
    if (static_cast<int>(v.size()) < cvc::ariadne::node_key_width(tr.key))
      continue;
    for (const std::weak_ptr<GraphicsNode> &w : tg.nodes)
      if (std::shared_ptr<GraphicsNode> n = w.lock())
        set_animated_key(*n, tr.key, v);
  }
}

// Write the playhead's time and whether it plays to the animation's keys, where they changed.
void publish_animation(cvc::app &app, SceneAnimationBinding &b) {
  const std::string time = animation_text({b.head.time});
  if (time != b.time_written) {
    cvc::ariadne::write<std::string>(cvc::ariadne::kept_key(b.time_key, app, b.time_path), time);
    b.time_written = time;
  }
  const std::string playing = b.head.playing ? "1" : "0";
  if (playing != b.playing_written) {
    cvc::ariadne::write<std::string>(cvc::ariadne::kept_key(b.playing_key, app, b.playing_path),
                                     playing);
    b.playing_written = playing;
  }
}

// Whether a declared node, at any depth, has the id `head` (or an id a repeat: fills in later).
bool declares_node(const std::vector<cvc::ariadne::SceneNode> &nodes, const std::string &head) {
  for (const cvc::ariadne::SceneNode &n : nodes)
    if (n.id == head || n.id.find('{') != std::string::npos || declares_node(n.children, head))
      return true;
  return false;
}

// The node a path names as the document declares it: its last segment's id, at any depth.
const cvc::ariadne::SceneNode *declared_node(const std::vector<cvc::ariadne::SceneNode> &nodes,
                                             const std::string &id) {
  for (const cvc::ariadne::SceneNode &n : nodes) {
    if (n.id == id)
      return &n;
    if (const cvc::ariadne::SceneNode *c = declared_node(n.children, id))
      return c;
  }
  return nullptr;
}

// A clip: track's model (read from the file its node's source: names), its clip and the node's
// fit:. False, with a warning, when there is no such node, model or clip.
bool bind_clip(cvc::app &app, const cvc::ariadne::Scene &scene, const std::string &animation,
               const cvc::ariadne::SceneAnimationTrack &tr, SceneAnimationBinding::Target &tg,
               std::vector<std::string> *warnings) {
  const std::string at = "ari: scene animation '" + animation + "': clip '" + tr.clip + "'";
  const std::size_t slash = tr.node.rfind('/');
  const cvc::ariadne::SceneNode *n =
      declared_node(scene.nodes, slash == std::string::npos ? tr.node : tr.node.substr(slash + 1));
  if (!n)
    return false; // said: no node to move
  auto model = std::make_shared<cvc::model>();
  std::vector<std::string> why;
  if (!cvc::ariadne::read_scene_node_model(app, *n, *model, &why)) {
    for (const std::string &w : why) // its own warning, under this one's "ari: "
      warn(warnings, at + ": " + (w.rfind("ari: ", 0) == 0 ? w.substr(5) : w));
    return false;
  }
  tg.clip = model->find_clip(tr.clip);
  if (tg.clip < 0) {
    std::string names;
    for (const cvc::model::clip &c : model->clips)
      names += (names.empty() ? "" : ", ") + (c.name.empty() ? std::string("(unnamed)") : c.name);
    warn(warnings, at + ": node '" + n->id + "''s model has no such clip" +
                       (names.empty() ? std::string(" (it has none)") : " (it has " + names + ")"));
    return false;
  }
  if (n->has_fit) { // posed points take the fit the node's mesh was drawn with
    tg.fit = cvc::ariadne::scene_fit(model->merged(), cvc::ariadne::fit_up_axis(*n), n->fit_flip,
                                     n->fit_height);
    tg.fitted = true;
  }
  tg.model = std::move(model);
  return true;
}

// The scene's animations, bound to the keys under `bind_prefix` and set at their start: a scene
// with any runs on the scene clock (tick_scene drives it, as for `clock: {}`).
void realize_animations(RealizedScene &out, const cvc::ariadne::Scene &scene,
                        const std::string &bind_prefix, std::vector<std::string> *warnings) {
  if (scene.animations.empty() || !out.app)
    return;
  out.clock.present = true;
  for (const cvc::ariadne::SceneAnimation &a : scene.animations) {
    auto b = std::make_shared<SceneAnimationBinding>();
    b->anim = a;
    const std::string base = "animations." + a.id;
    b->time_path = cvc::ariadne::resolve_bind(bind_prefix, base + ".time");
    b->playing_path = cvc::ariadne::resolve_bind(bind_prefix, base + ".playing");
    b->speed_path = cvc::ariadne::resolve_bind(bind_prefix, base + ".speed");
    b->head.playing = a.autoplay;
    b->last_world = out.scene_world_clock().t(); // the first frame moves it by that frame's step
    b->targets.resize(a.tracks.size());
    double clips_end = 0.0;
    for (std::size_t i = 0; i < a.tracks.size(); ++i) {
      const cvc::ariadne::SceneAnimationTrack &tr = a.tracks[i];
      if (!tr.state.empty())
        b->targets[i].state_path = cvc::ariadne::resolve_bind(bind_prefix, tr.state);
      else if (!declares_node(scene.nodes, tr.node.substr(0, tr.node.find('/'))))
        warn(warnings, "ari: scene animation '" + a.id + "': no node '" + tr.node + "' to move");
      if (!tr.clip.empty() && bind_clip(*out.app, scene, a.id, tr, b->targets[i], warnings))
        clips_end = std::max(clips_end, b->targets[i].model->clips[b->targets[i].clip].duration);
    }
    if (!(b->anim.duration > 0.0) && clips_end > b->anim.length())
      b->anim.duration = clips_end; // as long as its longest clip
    cvc::ariadne::write<std::string>(cvc::ariadne::kept_key(b->speed_key, *out.app, b->speed_path),
                                     animation_text({a.speed}));
    publish_animation(*out.app, *b);
    apply_animation(out, *b); // the start pose, playing or not
    b->applied = b->head.time;
    out.animations.push_back(std::move(b));
  }
}

// Each animation one frame on: a script's writes to its keys taken first (a seek, play or pause, a
// speed), then its playhead moved by the scene clock's step, published, and its tracks set.
void tick_scene_animations(RealizedScene &r, const cvc::world_clock::step_result &step) {
  if (!r.app || r.animations.empty())
    return;
  cvc::world_clock &wc = r.scene_world_clock();
  const double now = wc.t() + step.alpha * wc.fixed_dt(); // between quanta, as a body is posed
  for (const std::shared_ptr<SceneAnimationBinding> &bp : r.animations) {
    SceneAnimationBinding &b = *bp;
    const double len = b.anim.length();
    double speed = cvc::ariadne::read_or<double>(
        cvc::ariadne::kept_key(b.speed_key, *r.app, b.speed_path), b.anim.speed);
    if (!std::isfinite(speed))
      speed = b.anim.speed;
    const std::string time = key_text(cvc::ariadne::kept_key(b.time_key, *r.app, b.time_path));
    if (!time.empty() && time != b.time_written) { // a seek
      try {
        const double t = std::stod(time);
        if (std::isfinite(t))
          b.head.time = std::clamp(t, 0.0, std::max(0.0, len));
      } catch (const std::exception &) {
      }
    }
    const std::string playing =
        key_text(cvc::ariadne::kept_key(b.playing_key, *r.app, b.playing_path));
    if (!playing.empty() && playing != b.playing_written) { // played or paused
      const bool play = truthy(playing);
      // A once animation played again from the end it stopped at starts over.
      if (play && !b.head.playing && b.anim.loop == cvc::ariadne::SceneAnimation::loop_mode::once) {
        if (speed >= 0.0 && b.head.time >= len)
          b.head.time = 0.0;
        else if (speed < 0.0 && b.head.time <= 0.0)
          b.head.time = len;
      }
      b.head.playing = play;
    }
    const double dt = std::isnan(b.last_world) || now < b.last_world ? 0.0 : now - b.last_world;
    b.last_world = now;
    cvc::ariadne::advance_animation(b.anim, speed, dt, b.head);
    publish_animation(*r.app, b);
    if (b.head.time != b.applied) {
      apply_animation(r, b);
      b.applied = b.head.time;
    }
  }
}
} // namespace

namespace {
// Whether a node, at any depth, has a pbr: material.
bool scene_has_pbr(const std::vector<cvc::ariadne::SceneNode> &nodes) {
  for (const cvc::ariadne::SceneNode &n : nodes)
    if ((n.has_material && n.has_pbr) || scene_has_pbr(n.children))
      return true;
  return false;
}
} // namespace

RealizedScene realize_scene(SceneGraph &sg, const cvc::ariadne::Scene &scene,
                            const std::string &bind_prefix, std::vector<std::string> *warnings) {
  return realize_scene(sg, scene, bind_prefix, warnings, RealizeOptions());
}

RealizedScene realize_scene(SceneGraph &sg, const cvc::ariadne::Scene &scene,
                            const std::string &bind_prefix, std::vector<std::string> *warnings,
                            const RealizeOptions &options) {
  RealizedScene out;
  // §9 time: carry the app + the scene's clock declaration so tick_scene can drive
  // app.world_clock() each frame (a no-op unless the scene declared a `clock:` block).
  out.app = &sg.appContext();
  out.sg = &sg;
  out.bind_prefix = bind_prefix;
  out.clock = scene.clock;
  out.world_thread = scene.world.thread;
  out.followed_tick = out.scene_world_clock().tick(); // a follower's first step counts from here
  out.cameras = scene.cameras; // what viewport widgets bind by id (scene_views.cpp)
  out.has_main_view = scene.has_main_view;
  out.main_show = scene.main_show;
  out.main_hide = scene.main_hide;
  out.entity_labels = scene.entity_labels;
  out.data = scene.data;
  out.height_fields = options.height_fields; // the host's grounds, before a node names one
  if (options.lod_select) {                  // tick_scene selects the ladders' rungs (§5.4)
    out.lod_cache = options.lod;
    out.lod_select = true;
    out.lod_preset = options.lod_preset;
  }
  if (!scene.entity_labels.empty()) // the labels' layer now, so it is this scene's (out.created)
    LabelLayerNode::of(sg);
  // The scene's one wind (O14): its keys before any node reads its wind (scene_wind.h).
  cvc::ariadne::seed_scene_wind(sg.appContext(), scene, bind_prefix);
  // Resolve the clock's key paths to absolute state paths now, with the host bind prefix — the SAME
  // rule widget binds use (resolve_bind) — so the clock and a sim_transport slider on `sim.speed`
  // land on one key. Resolved once here (like the visibility bindings), so tick_scene stays prefix-
  // free. An empty key resolves to empty (stays "not bound").
  out.clock.speed_key = cvc::ariadne::resolve_bind(bind_prefix, scene.clock.speed_key);
  out.clock.paused_key = cvc::ariadne::resolve_bind(bind_prefix, scene.clock.paused_key);
  out.clock.time_key = cvc::ariadne::resolve_bind(bind_prefix, scene.clock.time_key);
  out.clock.tick_key = cvc::ariadne::resolve_bind(bind_prefix, scene.clock.tick_key);
  out.created.reserve(scene.nodes.size());
  // The assets' geometry: the caller's cache (shared across a document's scenes), or one for this
  // scene alone.
  RealizeOptions opts = options;
  if (!opts.assets) { // kept with the scene: a repeat: copy made later reads its assets there too
    out.own_assets = std::make_shared<SceneAssetCache>();
    opts.assets = out.own_assets.get();
  }
  out.options = opts; // what a repeat: copy or a lod: rung made later is realized with
  out.assets = scene.assets;
  std::set<std::string> present; // the top-level graphics before this scene's
  for (const auto &kv : sg.getAllGraphics())
    present.insert(kv.first);
  std::vector<pending_body> bodies;
  // The scene's rate before its nodes are made (ARIADNE_WORLDS.md section 18.9): a custom node
  // that steps on the clock (a swarm) takes its quantum as it is made, physics or not.
  // realize_physics' own call then finds the clock on it already.
  if (scene.clock.hz > 0.0)
    cvc::ariadne::SceneWorld::use_vehicle_clock(out.scene_world_clock(), scene, warnings);
  for (const auto &n : scene.nodes) {
    // A browser page's loading screen names the node being made (a world's own steps say more).
    cvc::ariadne::report_loading(sg.appContext(), "Building the scene: " + n.id);
    realize_node(sg, n, bind_prefix, out, /*parent=*/nullptr, bodies, opts, warnings, scene.assets);
    if (n.repeat.empty()) // a repeat: template's copies are created as they are made
      out.created.push_back(n.id);
  }
  sync_scene_opacity(out); // a bound opacity's first value, read as visible: reads its own
  // A custom node type may add top-level graphics beside its own node (forest_trees' needles).
  // They are this scene's too, so whoever clears it -- a host loading another document -- removes
  // them with the rest.
  for (const auto &kv : sg.getAllGraphics())
    if (!present.count(kv.first) &&
        std::find(out.created.begin(), out.created.end(), kv.first) == out.created.end())
      out.created.push_back(kv.first);
  // physics: and the nodes' body:s, once every node (and every terrain field) exists. A physics
  // scene runs on the scene clock, so it drives app.world_clock() as `clock: {}` would. A scene
  // with worlds (`world:` on its nodes) has one too: it keeps the worlds that are off out, and
  // writes the scene.world keys their nodes' visible: follow.
  if (scene.physics.present || !bodies.empty() || cvc::ariadne::scene_has_world(scene)) {
    cvc::ariadne::report_loading(sg.appContext(), "Building the scene: its physics");
    realize_physics(sg, scene, bodies, out,
                    opts.physics_key.empty()
                        ? std::string()
                        : cvc::ariadne::resolve_bind(bind_prefix, opts.physics_key),
                    warnings);
    if (out.world) {
      out.world->bind_worlds(scene, cvc::ariadne::resolve_bind(bind_prefix, "scene.world"),
                             warnings);
      out.world->bind_vehicles(scene.vehicles, cvc::ariadne::resolve_bind(bind_prefix, "vehicles"),
                               cvc::ariadne::resolve_bind(bind_prefix, "entities"), scene.spawns,
                               cvc::ariadne::resolve_bind(bind_prefix, "spawns"));
      out.world->bind_boats(scene, bind_prefix, warnings); // boat nodes: their boats run here
      // The vehicles' tables, and the ones the world starts with (as SceneWorld::from_scene does
      // for a headless world).
      if (cvc::ariadne::WorldVehicles *v = out.world->vehicles()) {
        v->set_intents_key(cvc::ariadne::resolve_bind(bind_prefix, scene.vehicle_intents));
        v->set_poses_key(cvc::ariadne::resolve_bind(bind_prefix, scene.vehicle_poses));
        cvc::ariadne::report_loading(sg.appContext(), "Building the scene: its vehicles");
        v->spawn_starts(scene.vehicle_starts, warnings);
      }
      // Its people (world: avatars: start:, OW3), whom a holon that runs this world walks.
      out.world->bind_people(scene.person_starts, cvc::ariadne::avatar_swim{}.swim_depth, warnings);
      if (cvc::ariadne::WorldPeople *people = out.world->people())
        people->set_keys(&sg.appContext(), cvc::ariadne::resolve_bind(bind_prefix, "people"));
      out.world->bind_wind(scene, bind_prefix); // the scene's wind pushes its bodies (O14)
      out.world->bind_weather(scene, bind_prefix); // the rain's friction, in the steps (O20)
    }
    if (out.physics)
      out.clock.present = true;
  }
  // Lights run AFTER the nodes so a StageLighting rig can frame the realized geometry.
  // Batch the whole loop: setPosition fires transformChanged, not lightsChanged, and
  // addLight applies the (still-origin) light set before we move it — so one
  // endLightBatch() applyLights() reading each light's now-current world position is
  // both the perf win and the correctness fix (no stale positions baked).
  if (!scene.lights.empty()) {
    sg.beginLightBatch();
    for (const auto &l : scene.lights)
      realize_light(sg, l, out, warnings);
    sg.endLightBatch();
  }
  if (scene.has_shadows) {
    const bool applied = sg.setShadowsEnabled(scene.shadows_enabled);
    // setShadowsEnabled returns false ONLY when there is no renderer yet — so warn only when the
    // document actually REQUESTED shadows (enabled: false + no renderer is not an error).
    if (scene.shadows_enabled) {
      if (!applied) {
        warn(warnings, "ari: shadows requested but the renderer has no shadow target yet");
      } else {
        // Bigger map = crisper shadow; update_interval 1 = bake every frame (a static scene has no
        // lag). Only meaningful once shadows are actually on.
        if (scene.has_shadow_resolution)
          sg.setShadowResolution(scene.shadow_resolution);
        if (scene.has_shadow_interval)
          sg.setShadowUpdateInterval(scene.shadow_interval);
        if (scene.has_shadow_softness)
          sg.setShadowSoftness(scene.shadow_softness);
        // A fixed focus is set once; a camera-following one each frame by tick_scene.
        const cvc::ariadne::SceneShadowFocus &f = scene.shadow_focus;
        if (f.present && f.follow_camera)
          out.shadow_focus = f;
        else if (f.present && f.radius > 0.0)
          sg.setShadowFocus(f.center[0], f.center[1], f.center[2], f.radius);
      }
    }
  }
  if (scene.has_chrome) // strip/show the SceneGraph diagnostic chrome (grid/axis/bbox)
    sg.setDiagnosticChromeVisible(scene.chrome_visible);
  realize_animations(out, scene, bind_prefix, warnings); // once every node they move exists
  // The light from all round, for the pbr: materials: the scene's environment:, or the default
  // one when it has a pbr: node and no environment: (environment: false lights them with the
  // lights alone).
  if (scene.environment_off) {
    sg.setImageBasedLighting(false);
  } else if (scene.has_environment || scene_has_pbr(scene.nodes)) {
    double sky[3], horizon[3], ground[3];
    for (int c = 0; c < 3; ++c) {
      sky[c] = scene.environment_sky[c];
      horizon[c] = scene.environment_horizon[c];
      ground[c] = scene.environment_ground[c];
    }
    sg.setEnvironment(sky, horizon, ground);
    sg.setImageBasedLighting(true);
  }
  return out;
}

cvc::world_clock_keys scene_clock_keys(const cvc::ariadne::SceneClock &clock) {
  return cvc::ariadne::scene_clock_keys(clock);
}

namespace {

// What a data node draws: its source: { item }, else the first of the dataset's world, geometry,
// terrain and volume it has.
boost::any dataset_object(cvc::state &root, const std::string &store, const std::string &item,
                          std::string *found) {
  const std::vector<std::string> keys =
      item.empty() ? std::vector<std::string>{"world", "geometry", "terrain", "volume"}
                   : std::vector<std::string>{item};
  for (const std::string &k : keys)
    if (cvc::state *s = root.findDescendant(store + cvc::state::SEPARATOR + k)) {
      boost::any a = s->data();
      if (!a.empty()) {
        *found = k;
        return a;
      }
    }
  return boost::any();
}

// Drape the dataset's aerial image (a city bundle's satellite.png, decoded at <store>.satellite)
// over `g`, the node drawing the terrain `field`: each vertex's UV is its place in the field's
// extent, the image north up (UV (0, 0), its bottom-left, at the field's south-west corner), then
// turned as the node's material: { uv } says. False when the dataset has no image.
// UVs over the field's extent on `g` (UV (0, 0) at its south-west corner), turned by the node's
// material: { uv }: what a draped image, or a live texture, samples. False without a mesh.
bool drape_uvs(GeometryNode &g, const cvc::height_field &field, const cvc::ariadne::SceneNode &n);

bool drape_satellite(cvc::state &root, const std::string &store, GeometryNode &g,
                     const cvc::height_field &field, const cvc::ariadne::SceneNode &n) {
  cvc::state *s = root.findDescendant(store + cvc::state::SEPARATOR + "satellite");
  std::shared_ptr<const cvc::image> img;
  if (s) {
    try {
      img = boost::any_cast<std::shared_ptr<const cvc::image>>(s->data());
    } catch (const boost::bad_any_cast &) {
    }
  }
  if (!img || img->empty() || !g.getGeometry())
    return false;
  if (!drape_uvs(g, field, n))
    return false;
  g.setTexture(*img);
  return true;
}

bool drape_uvs(GeometryNode &g, const cvc::height_field &field, const cvc::ariadne::SceneNode &n) {
  if (!g.getGeometry())
    return false;
  cvc::geometry mesh = *g.getGeometry(); // copy-on-write: only its UVs are new
  const double x0 = field.x0(), y0 = field.y0();
  const double w = field.max_x() - x0, h = field.max_y() - y0;
  if (w <= 0.0 || h <= 0.0)
    return false;
  const auto &p = mesh.const_points();
  cvc::geometry::uvs_t uvs(p.size());
  for (std::size_t i = 0; i < p.size(); ++i) {
    uvs[i][0] = (p[i][0] - x0) / w;
    uvs[i][1] = (p[i][1] - y0) / h; // v = 1: north, the image's top row
  }
  transform_uvs(uvs, n);
  mesh.uvs() = std::move(uvs);
  g.setGeometry(mesh);
  return true;
}

// A mesh's axis-aligned bounds, min then max, into `out`.
void mesh_bounds(const cvc::geometry &g, double out[6]) {
  const auto lo = g.min_point(), hi = g.max_point();
  for (int k = 0; k < 3; ++k) {
    out[k] = lo[k];
    out[3 + k] = hi[k];
  }
}

// `tint: satellite` on a data node: each vertex of the meshes it drew other than the terrain (a
// city's buildings) coloured by the dataset's aerial image under it, over a grey floor so shaded
// facades still read (0.30 + 0.70 x the photo; 0.32 + 0.68 for blue), as the nav demos tinted
// Austin. The image spans the terrain `field` north up. False when the dataset has no image.
bool tint_from_satellite(cvc::state &root, const std::string &store,
                         const std::vector<std::shared_ptr<GraphicsNode>> &drawn,
                         const std::string &terrain_id, const cvc::height_field &field) {
  cvc::state *s = root.findDescendant(store + cvc::state::SEPARATOR + "satellite");
  std::shared_ptr<const cvc::image> img;
  if (s) {
    try {
      img = boost::any_cast<std::shared_ptr<const cvc::image>>(s->data());
    } catch (const boost::bad_any_cast &) {
    }
  }
  if (!img || img->empty())
    return false;
  const cvc::image rgba = img->converted(cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
  const int W = rgba.width(), H = rgba.height();
  const unsigned char *px = rgba.data();
  const double x0 = field.x0(), y0 = field.y0();
  const double w = field.max_x() - x0, h = field.max_y() - y0;
  if (!px || W <= 0 || H <= 0 || w <= 0.0 || h <= 0.0)
    return false;
  for (const std::shared_ptr<GraphicsNode> &c : drawn) {
    auto gn = std::dynamic_pointer_cast<GeometryNode>(c);
    if (!gn || c->getName() == terrain_id || !gn->getGeometry())
      continue;
    cvc::geometry mesh = *gn->getGeometry(); // copy-on-write: only its colours are new
    const auto &p = mesh.const_points();
    cvc::geometry::colors_t cols(p.size());
    for (std::size_t i = 0; i < p.size(); ++i) {
      const double u = std::clamp((p[i][0] - x0) / w, 0.0, 1.0);
      const double v = std::clamp((p[i][1] - y0) / h, 0.0, 1.0);
      const int ix = std::min(W - 1, static_cast<int>(u * W));
      const int iy = std::min(H - 1, static_cast<int>((1.0 - v) * H)); // row 0: north
      const unsigned char *q = px + (static_cast<std::size_t>(iy) * W + ix) * 4;
      cols[i] = {0.30 + 0.70 * q[0] / 255.0, 0.30 + 0.70 * q[1] / 255.0,
                 0.32 + 0.68 * q[2] / 255.0};
    }
    mesh.colors() = std::move(cols);
    gn->setGeometry(mesh);
    gn->setUseSingleColor(false);
  }
  return true;
}

// A data node's terrain: its live texture (material: { texture: { stream } }) through UVs over the
// field, or else the dataset's aerial image.
void drape_terrain(RealizedScene &r, SceneDataBinding &b, const std::string &store,
                   const std::shared_ptr<GeometryNode> &terrain, const cvc::height_field &field) {
  if (b.spec.material_texture_stream.empty()) {
    drape_satellite(cvc::state::instance(*r.app), store, *terrain, field, b.spec);
    return;
  }
  drape_uvs(*terrain, field, b.spec);
  b.texture = live_texture(*r.app, b.spec.material_texture_stream, r.bind_prefix, terrain);
}

// The children of a data node's group, from the dataset `store`: replaces what it drew before.
// `bounds` (min then max) gets what it drew, and the return says whether it drew anything with
// bounds (a volume does not frame).
bool draw_dataset(RealizedScene &r, SceneDataBinding &b, const std::string &store,
                  std::vector<std::string> *warnings, double bounds[6]) {
  std::shared_ptr<GraphicsNode> group = b.group.lock();
  if (!group || !r.sg || !r.app)
    return false;
  bool has_bounds = false;
  for (const std::shared_ptr<GraphicsNode> &c : b.drawn)
    group->removeGraphicsChild(c);
  b.drawn.clear();
  r.height_fields.erase(b.spec.id);

  const cvc::ariadne::SceneNode &n = b.spec;
  std::string key;
  const boost::any obj = dataset_object(cvc::state::instance(*r.app), store, n.source_item, &key);
  using world_ptr = std::shared_ptr<const cvc::world::world_geometry>;
  using geometry_ptr = std::shared_ptr<const cvc::geometry>;
  using field_ptr = std::shared_ptr<const cvc::height_field>;
  using volume_ptr = std::shared_ptr<const cvc::volume>;
  const world_ptr *w = boost::any_cast<world_ptr>(&obj);
  // A world draws with the world renderer, but for a terrain that takes a live texture: the plain
  // draw below binds that to the terrain's mesh.
  const bool renderer = w && b.world && n.material_texture_stream.empty();
  if (b.world && !renderer)
    data_world_clear(*b.world); // what it drew before goes
  if (renderer) {
    // The world's ground and bounds now, from the dataset; what it draws comes off the frame
    // thread (data_world_load), and the world drawn before stays until the new one is in.
    if (std::shared_ptr<const cvc::height_field> t = (*w)->terrain())
      r.height_fields[n.id] = t;
    const cvc::world::world_bounds wb = (*w)->bounds();
    if (!wb.empty()) {
      for (int k = 0; k < 3; ++k) {
        bounds[k] = wb.min[k];
        bounds[3 + k] = wb.max[k];
      }
      has_bounds = true;
    }
    data_world_load(*b.world, store);
  } else if (w) {
    b.drawn = cvc::gl::add_world_geometry(*r.sg, **w, n.id + "_", group);
    const cvc::world::world_bounds wb = (*w)->bounds();
    if (!wb.empty()) {
      for (int k = 0; k < 3; ++k) {
        bounds[k] = wb.min[k];
        bounds[3 + k] = wb.max[k];
      }
      has_bounds = true;
    }
    if (std::shared_ptr<const cvc::height_field> t = (*w)->terrain()) {
      r.height_fields[n.id] = t;
      for (const std::shared_ptr<GraphicsNode> &c : b.drawn) // the terrain wears the aerial image
        if (auto gn = std::dynamic_pointer_cast<GeometryNode>(c);
            gn && c->getName() == n.id + "_terrain")
          drape_terrain(r, b, store, gn, *t);
      if (n.props.str("tint") == "satellite") // and the buildings its colours
        tint_from_satellite(cvc::state::instance(*r.app), store, b.drawn, n.id + "_terrain", *t);
    }
  } else if (const field_ptr *f = boost::any_cast<field_ptr>(&obj)) {
    auto terrain =
        group->createChild<GeometryNode>(n.id + "_" + key, static_cast<const cvc::geometry &>(**f));
    b.drawn.push_back(terrain);
    r.height_fields[n.id] = *f;
    mesh_bounds(**f, bounds);
    has_bounds = true;
    if (terrain)
      drape_terrain(r, b, store, terrain, **f);
  } else if (const geometry_ptr *g = boost::any_cast<geometry_ptr>(&obj)) {
    b.drawn.push_back(group->createChild<GeometryNode>(n.id + "_" + key, **g));
    mesh_bounds(**g, bounds);
    has_bounds = true;
  } else if (const volume_ptr *v = boost::any_cast<volume_ptr>(&obj)) {
    b.drawn.push_back(group->createChild<VolumeNode>(n.id + "_" + key, **v));
  } else if (n.source_item.empty() || !obj.empty()) {
    warn(warnings,
         "ari: scene node '" + n.id + "': the dataset " + store + " has " +
             (n.source_item.empty() ? "nothing to draw (a world, geometry, terrain or volume)"
                                    : "a " + n.source_item +
                                          " that is not a world, geometry, "
                                          "terrain or volume"));
    return false;
  } else {
    // An output the dataset does not hold yet, which a program puts there later (data-put: a
    // component's result, such as tight_cocone's surface): nothing drawn until it is in, and no
    // warning, since the put raises the rev and draws it.
    return false;
  }
  // Its bodies are the scene world's to make (SceneWorld::sync, as a headless host's are).
  if (n.body.present && !r.world)
    warn(warnings, "ari: scene node '" + n.id +
                       "': body: needs the scene's physics: block for a "
                       "dataset's bodies");
  // The node's look, on what it drew: a material when the document gives one (else a world keeps
  // its surfaces' colours), shadows, an opaque pass. The terrain is drawn opaque, its aerial image
  // included: no per-texel alpha scan.
  for (const std::shared_ptr<GraphicsNode> &c : b.drawn) {
    const bool ground = c->getName() == n.id + "_terrain";
    if (n.has_casts_shadow)
      c->setCastsShadow(n.casts_shadow);
    if (auto *gn = dynamic_cast<GeometryNode *>(c.get())) {
      if (n.has_material)
        apply_node_material(*gn, n);
      if (n.material_opaque || ground)
        gn->setForceOpaque(true);
    }
  }
  return has_bounds;
}

} // namespace

void sync_scene_opacity(RealizedScene &realized) {
  if (!realized.app)
    return;
  for (SceneOpacityBinding &b : realized.opacity) {
    const std::shared_ptr<GraphicsNode> node = b.node.lock();
    if (!node)
      continue;
    double a = cvc::ariadne::read_or<double>(cvc::ariadne::kept_key(b.key, *realized.app, b.source),
                                             b.fallback);
    a = std::isfinite(a) ? std::clamp(a, 0.0, 1.0) : b.fallback;
    // GeometryNode::setOpacity writes the node's opacity key, which an unchanged value leaves be.
    auto set = [a](GraphicsNode *g) {
      if (auto *mesh = dynamic_cast<GeometryNode *>(g))
        mesh->setOpacity(a);
    };
    set(node.get());
    if (auto *lod = dynamic_cast<LodGraphicsNode *>(node.get()))
      for (int k = 0; k < lod->rungCount(); ++k)
        set(lod->rung(k).get());
    if (b.data >= 0 && b.data < static_cast<int>(realized.data_nodes.size()))
      for (const std::shared_ptr<GraphicsNode> &c : realized.data_nodes[b.data].drawn)
        set(c.get());
  }
}

int sync_scene_data(RealizedScene &realized, std::vector<std::string> *warnings) {
  if (!realized.app || realized.data_nodes.empty())
    return 0;
  cvc::app &app = *realized.app;
  cvc::state &root = cvc::state::instance(app);
  int rebuilt = 0;
  for (SceneDataBinding &b : realized.data_nodes) {
    cvc::state *node = cvc::ariadne::kept_key(b.data_key, app, b.path).find();
    if (!node)
      continue;
    // The store's name and its keys, again only when the node or the tree's shape changed.
    if (node != b.store_node || node->structureEpoch() != b.store_epoch) {
      b.store_node = node;
      b.store_epoch = node->structureEpoch();
      b.store = node->fullName();
      b.status_key = cvc::state_key(app, b.store + cvc::state::SEPARATOR + "status");
      b.rev_key = cvc::state_key(app, b.store + cvc::state::SEPARATOR + "rev");
    }
    const std::string &store = b.store;
    cvc::state *status = b.status_key.find();
    if (!status || status->value() != "ready")
      continue;
    cvc::state *rev = b.rev_key.find();
    const std::string r = rev ? rev->value() : std::string();
    if (store == b.drawn_target && r == b.drawn_rev)
      continue;
    b.drawn_target = store; // first: a dataset that cannot be drawn is not retried every frame
    b.drawn_rev = r;
    double bounds[6];
    const bool drew = draw_dataset(realized, b, store, warnings, bounds);
    ++rebuilt;
    // frame: the main view's camera on what it drew (CameraController's frame request)
    if (drew && !b.frame_key.empty() && (b.spec.frame == "always" || !b.framed)) {
      std::ostringstream req;
      req.precision(17);
      for (int k = 0; k < 6; ++k)
        req << (k ? " " : "") << bounds[k];
      root(b.frame_key).value(req.str());
      b.framed = true;
    }
  }
  return rebuilt;
}

int finish_scene_data(RealizedScene &realized) {
  int shown = 0;
  for (SceneDataBinding &b : realized.data_nodes)
    if (b.world && data_world_finish(*b.world))
      ++shown;
  return shown;
}

bool restart_scene_world(RealizedScene &realized, std::vector<std::string> *warnings) {
  if (!realized.world)
    return false;
  realized.physics_binding.reset(); // it holds the old bodies' poses
  realized.world->restart(warnings);
  realized.physics = &realized.world->world();
  realized.physics_binding = std::make_unique<physics_scene_binding>(*realized.physics);
  realized.bodies.clear();
  for (const cvc::ariadne::SceneWorldBody &b : realized.world->bodies()) {
    realized.bodies.emplace_back(b.node, b.id);
    auto node = realized.body_nodes.find(b.node);
    if (b.moves && node != realized.body_nodes.end() && node->second) {
      try {
        realized.physics_binding->bind(b.id, node->second, b.body_from_visual.data());
      } catch (const std::exception &e) {
        if (warnings)
          warnings->push_back("ari: scene node '" + b.node + "': " + e.what());
      }
    }
  }
  return true;
}

cvc::world_clock &RealizedScene::scene_world_clock() const {
  return cvc::scene_clock(*app, bind_prefix);
}

cvc::world_clock *RealizedScene::own_world_clock() const {
  if (!app)
    return nullptr;
  cvc::world_clock &c = cvc::scene_clock(*app, bind_prefix);
  return &c == &app->world_clock() ? nullptr : &c;
}

cvc::world_clock::step_result tick_scene(RealizedScene &realized, vtkRenderer *renderer,
                                         double wall_dt) {
  { // a repeat: whose count changed adds or removes copies this frame, before they are drawn
    std::vector<std::string> warns;
    sync_scene_repeats(realized, &warns);
    if (realized.app)
      for (const std::string &w : warns)
        realized.app->log(1, w + "\n");
  }
  sync_scene_data(realized);    // a data node whose dataset (re)loaded draws it this frame
  sync_scene_opacity(realized); // bound material opacities, on what was just drawn too
  for (SceneDataBinding &d : realized.data_nodes) {
    if (d.texture) // a data node's terrain's live texture
      d.texture->tick();
    if (d.world) { // a world dataset's drawing: its job, its install, its LOD for this camera
      data_world_set_air(*d.world, realized.world ? realized.world->wind() : nullptr); // F4
      data_world_tick(*d.world, renderer);
    }
  }
  cvc::world_clock::step_result clock_step;
  // §9 time — drive the authoritative simulation clock FIRST, so every ticker below (and any
  // custom_tick reading app.world_clock().t()) sees ONE coherent world time for this frame. Opt-in:
  // only when the scene declared a `clock:` block, so a scene without one leaves app.world_clock()
  // entirely untouched (prior behaviour, and no surprise double-advance when several scenes share
  // an app — the one driver is the host that owns the clock: scene). The other scenes on that
  // clock follow it (follow_clock, set by the host), so it runs once a frame however many share it.
  if (realized.clock.present && realized.app) {
    cvc::world_clock &wc = realized.scene_world_clock();
    if (realized.follow_clock) {
      // Another scene drove the clock this frame: this one takes the quanta it ran since this
      // scene's last frame, and where it stands between quanta. A clock sent back (a restart, a
      // seek) runs none, and the next frame counts from there.
      const std::uint64_t now = wc.tick();
      clock_step.first_tick = std::min(realized.followed_tick, now);
      clock_step.steps = static_cast<int>(
          std::min<std::uint64_t>(now - clock_step.first_tick, std::numeric_limits<int>::max()));
      const double q = wc.fixed_dt();
      clock_step.alpha = q > 0.0 ? std::clamp(wc.pending_seconds() / q, 0.0, 1.0) : 0.0;
      if (clock_step.alpha >= 1.0)
        clock_step.alpha = std::nextafter(1.0, 0.0); // [0, 1), as the clock reports it
    } else {
      if (!realized.clock_driver)
        realized.clock_driver = std::make_unique<cvc::ariadne::SceneClockDriver>(
            *realized.app, realized.clock, realized.own_world_clock());
      // Wall delta: a caller-injected fixed dt (deterministic offscreen capture) when
      // non-negative, else real elapsed since the last tick (real-time animation, no crawl under a
      // slow frame rate). Pull, advance, push.
      // A world on a worker that has fallen behind holds the clock this frame: it runs slower than
      // its speed, as a world too heavy for this thread would, rather than further behind.
      // A mounted scene whose world the user holds in the background, drawn nowhere, holds too
      // (ARIADNE_SHELL.md 4.4).
      const bool held = realized.held ||
                        (realized.world_worker && wall_dt < 0.0 && realized.world_worker->behind());
      clock_step = held ? realized.clock_driver->hold() : realized.clock_driver->drive(wall_dt);
    }
    realized.followed_tick = wc.tick();
  }

  // physics: step the world by the quanta the clock just ran, then pose the moving bodies' nodes
  // between the last two states, before the tickers (a custom tick may read a body's node).
  if (realized.physics_binding && realized.world && realized.app) {
    cvc::world_clock &wc = realized.scene_world_clock();
    try {
      cvc::gl::physics_scene_binding &view = *realized.physics_binding;
      if (realized.world_worker) {
        // D3: the worker steps it (and captures its poses); this thread publishes what it ran,
        // under the frame's lock (AriRuntime::frame), with the world's syncs. On the frame's thread
        // (OW7e) the holon takes here the steps follow() would.
        if (!realized.world_worker->threaded())
          realized.world_worker->catch_up();
        if (const std::string failed = realized.world_worker->error(); !failed.empty())
          throw std::runtime_error(failed);
        realized.world->publish_due();
      } else {
        realized.world->follow(wc, [&view] { view.tracker().capture(); });
      }
      update_entity_view(realized, renderer);  // the entity layers, and who is promoted
      sync_vehicle_markers(realized, nullptr); // spawned, removed or placed again: drawn again
      pose_vehicle_wheels(realized);           // each wheel where its plant has it
      sync_spawn_markers(realized, nullptr);   // the spawn points, as edited
      view.present(wc, clock_step.alpha);
    } catch (const std::exception &e) {
      // A clock whose quantum changed under the world (pose_tracker::follow refuses it): stop
      // stepping rather than throw out of every frame.
      realized.app->log(1, std::string("ari: physics stopped: ") + e.what() + "\n");
      realized.physics_binding.reset();
      // Its storms' gust front stops with it (the water and the trees take the wind as authored).
      cvc::ariadne::write_scene_wind_front(*realized.app, realized.bind_prefix, 0.0, 0.0);
    }
  }

  // §9 clip: bound `offset:`s -> the nodes' clip_planes keys, before the tickers (a volren node
  // reads its planes in tick()).
  if (realized.app)
    cvc::ariadne::sync_scene_clip(*realized.app, realized.clip);

  // animations: each playhead moved by the clock's step and its tracks set, before the tickers
  // (a custom tick may read a node an animation moved).
  tick_scene_animations(realized, clock_step);

  // shadows: { focus: camera }: the maps on a sphere `lead` radii ahead of the focal point, the
  // radius growing with the camera's distance from it (tight behind a chase camera, wide over an
  // overview). SceneGraph re-bakes only once the sphere has moved a fiftieth of its radius.
  if (realized.shadow_focus.follow_camera && realized.sg && renderer)
    if (vtkCamera *cam = renderer->GetActiveCamera()) {
      const cvc::ariadne::SceneShadowFocus &f = realized.shadow_focus;
      double e[3], c[3];
      cam->GetPosition(e);
      cam->GetFocalPoint(c);
      const double dx = c[0] - e[0], dy = c[1] - e[1], dz = c[2] - e[2];
      const double r =
          std::clamp(f.min_radius + f.per_distance * std::sqrt(dx * dx + dy * dy + dz * dz),
                     f.min_radius, std::max(f.min_radius, f.max_radius));
      const double h = std::hypot(dx, dy);
      const double cx = c[0] + (h > 1e-9 ? f.lead * r * dx / h : 0.0);
      const double cy = c[1] + (h > 1e-9 ? f.lead * r * dy / h : 0.0);
      double cz = c[2];
      if (const auto it = realized.height_fields.find(f.ground);
          !f.ground.empty() && it != realized.height_fields.end() && it->second) {
        const cvc::height_field &hf = *it->second;
        const double gz =
            hf.height(std::clamp(cx, hf.x0(), hf.max_x()), std::clamp(cy, hf.y0(), hf.max_y()));
        if (!std::isnan(gz))
          cz = gz;
      }
      realized.sg->setShadowFocus(cx, cy, cz + f.lift, r);
    }

  for (const std::weak_ptr<VolRenNode> &w : realized.volren_ticks)
    if (std::shared_ptr<VolRenNode> n = w.lock())
      n->tick();

  // Lock the slice nodes once: keep the shared_ptrs alive across the sort, and hand
  // depthSortSliceProps the raw pointers it wants. The sort only matters (and only
  // runs) when ≥2 slice nodes share the renderer.
  std::vector<std::shared_ptr<VolSliceNode>> alive;
  std::vector<VolSliceNode *> raw;
  for (const std::weak_ptr<VolSliceNode> &w : realized.volslice_ticks)
    if (std::shared_ptr<VolSliceNode> n = w.lock()) {
      n->tick();
      raw.push_back(n.get());
      alive.push_back(std::move(n));
    }
  if (renderer && raw.size() >= 2)
    VolSliceNode::depthSortSliceProps(renderer, raw);

  // Custom node types that registered a per-frame closure (register_scene_node_type).
  for (const std::function<void(vtkRenderer *)> &t : realized.custom_ticks)
    if (t)
      t(renderer);
  for (const auto &t : realized.scene_ticks)
    if (t)
      t(renderer, realized, clock_step);
  // Level of detail last, once everything that moves a node this frame has moved it.
  if (realized.lod_select)
    select_scene_lod(realized, renderer);
  return clock_step;
}

void register_scene_node_type(cvc::app &app, const std::string &type, NodeRealizer realizer) {
  register_scene_node_type(app, type, std::move(realizer), NodeTypeOptions());
}

void register_scene_node_type(cvc::app &app, const std::string &type, NodeRealizer realizer,
                              const NodeTypeOptions &options) {
  if (!realizer || is_builtin_scene_type(type)) // built-ins own their dispatch
    return;
  scene_extensions &x = app.slot<scene_extensions>();
  std::lock_guard<std::mutex> lock(x.m);
  x.node_types[type] = std::move(realizer);
  if (options.reads_data)
    x.reads_data.insert(type);
  else
    x.reads_data.erase(type);
}

bool has_scene_node_type(cvc::app &app, const std::string &type) {
  return static_cast<bool>(find_node_type(app, type));
}

std::vector<std::string> scene_node_types(cvc::app &app) {
  scene_extensions &x = app.slot<scene_extensions>();
  std::lock_guard<std::mutex> lock(x.m);
  std::vector<std::string> out;
  for (const auto &kv : x.node_types)
    out.push_back(kv.first);
  return out;
}

void apply_mesh_keys(GeometryNode &g, const cvc::ariadne::SceneNode &n,
                     std::vector<std::string> *warnings) {
  if (n.has_casts_shadow)
    g.setCastsShadow(n.casts_shadow);
  if (n.shader.present)
    apply_shader(g, n, warnings);
  if (n.has_opacity)
    g.setOpacity(n.opacity);
  if (n.material_opaque) // no per-texel alpha scan to pick the pass (while not see-through)
    g.setForceOpaque(true);
}

void register_shader_preset(cvc::app &app, const std::string &name, ShaderPreset preset) {
  if (name.empty() || !preset)
    return;
  scene_extensions &x = app.slot<scene_extensions>();
  std::lock_guard<std::mutex> lock(x.m);
  x.shader_presets[name] = std::move(preset);
}

bool has_shader_preset(cvc::app &app, const std::string &name) {
  return static_cast<bool>(find_shader_preset(app, name));
}

namespace {
// The low-memory mapper (WebGL2's, or any build's under CVCGL_LOWMEM_MAPPER=force) spells the
// view-space normal differently: its normalVCVSOutput is the varying, and the lighting reads the
// renormalized normalizedNormalVCVSOutput. So the normal-perturbing bump presets target the name
// the node's own mapper uses.
std::string fsNormal(const GeometryNode &node) {
  return node.usesLowMemoryMapper() ? "normalizedNormalVCVSOutput" : "normalVCVSOutput";
}

// Value-noise fBm ground detail; perturbs the fragment normal by the height gradient (Mikkelsen's
// tangent-free method). Needs vertexMC in world space (disableCoordinateShiftScale).
const char *GROUND_GLSL =
    "float ghash(vec2 p){ return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }\n"
    "float gnoise(vec2 p){\n"
    "  vec2 i = floor(p), f = fract(p); f = f*f*(3.0-2.0*f);\n"
    "  float a=ghash(i), b=ghash(i+vec2(1.,0.)), c=ghash(i+vec2(0.,1.)), d=ghash(i+vec2(1.,1.));\n"
    "  return mix(mix(a,b,f.x), mix(c,d,f.x), f.y);\n"
    "}\n"
    "float groundH(vec3 p){\n"
    "  vec2 q = p.xy * 0.35;\n"
    "  float f = 0.0, a = 0.5, fr = 1.0;\n"
    "  for (int i = 0; i < 5; i++){ f += a*gnoise(q*fr); a *= 0.5; fr *= 2.03; }\n"
    "  return f;\n"
    "}\n";
const char *BARK_GLSL =
    "float bhash(vec2 p){ return fract(sin(dot(p, vec2(41.3, 289.1))) * 43758.5); }\n"
    "float bnoise(vec2 p){\n"
    "  vec2 i = floor(p), f = fract(p); f = f*f*(3.0-2.0*f);\n"
    "  return mix(mix(bhash(i), bhash(i+vec2(1,0)), f.x),\n"
    "             mix(bhash(i+vec2(0,1)), bhash(i+vec2(1,1)), f.x), f.y);\n"
    "}\n"
    "float barkH(vec3 nrm, float z){\n"
    "  float ang = atan(nrm.y, nrm.x);\n"
    "  float f = 0.0;\n"
    "  f += 0.6*sin(ang*10.0 + 1.5*sin(z*0.7));\n"
    "  f += 0.3*sin(ang*23.0 + z*0.4);\n"
    "  f += 0.3*bnoise(vec2(ang*4.0, z*1.2));\n"
    "  return f;\n"
    "}\n";
} // namespace

void register_default_shader_presets(cvc::app &app) {
  // "terrain_bump": value-noise fBm ground detail (the demo's addTerrainBump).
  register_shader_preset(app, "terrain_bump", [](GeometryNode &node) {
    node.disableCoordinateShiftScale(); // vertexMC in the shader becomes world xy
    const std::string FS_NORMAL = fsNormal(node);
    node.addVertexShaderReplacement("//VTK::Normal::Dec", "//VTK::Normal::Dec\nout vec3 gCoord;");
    node.addVertexShaderReplacement("//VTK::PositionVC::Impl",
                                    "//VTK::PositionVC::Impl\n  gCoord = vertexMC.xyz;");
    node.addFragmentShaderReplacement(
        "//VTK::Normal::Dec", std::string("//VTK::Normal::Dec\nin vec3 gCoord;\n") + GROUND_GLSL);
    node.addFragmentShaderReplacement("//VTK::Normal::Impl",
                                      std::string("//VTK::Normal::Impl\n"
                                                  "  {\n"
                                                  "    float h = groundH(gCoord);\n"
                                                  "    vec3 sS = dFdx(vertexVC.xyz);\n"
                                                  "    vec3 sT = dFdy(vertexVC.xyz);\n"
                                                  "    vec3 vn = ") +
                                          FS_NORMAL +
                                          ";\n"
                                          "    vec3 R1 = cross(sT, vn), R2 = cross(vn, sS);\n"
                                          "    float det = dot(sS, R1);\n"
                                          "    vec3 sg = sign(det) * (dFdx(h)*R1 + dFdy(h)*R2);\n"
                                          "    " +
                                          FS_NORMAL + " = normalize(abs(det)*vn - 1.4*sg);\n  }\n");
  });
  // "bark": vertical-furrow tree bark (the demo's addBark).
  register_shader_preset(app, "bark", [](GeometryNode &node) {
    node.disableCoordinateShiftScale();
    const std::string FS_NORMAL = fsNormal(node);
    node.addVertexShaderReplacement("//VTK::Normal::Dec",
                                    "//VTK::Normal::Dec\nout vec3 bNrm;\nout vec3 bPos;");
    node.addVertexShaderReplacement(
        "//VTK::PositionVC::Impl",
        "//VTK::PositionVC::Impl\n  bNrm = normalMC; bPos = vertexMC.xyz;");
    node.addFragmentShaderReplacement(
        "//VTK::Normal::Dec",
        std::string("//VTK::Normal::Dec\nin vec3 bNrm;\nin vec3 bPos;\n") + BARK_GLSL);
    node.addFragmentShaderReplacement(
        "//VTK::Normal::Impl",
        std::string("//VTK::Normal::Impl\n"
                    "  {\n"
                    "    float h = barkH(normalize(bNrm), bPos.z);\n"
                    "    vec3 sS = dFdx(vertexVC.xyz), sT = dFdy(vertexVC.xyz), vn = ") +
            FS_NORMAL +
            ";\n"
            "    vec3 R1 = cross(sT, vn), R2 = cross(vn, sS);\n"
            "    float det = dot(sS, R1);\n"
            "    vec3 sg = sign(det) * (dFdx(h)*R1 + dFdy(h)*R2);\n"
            "    " +
            FS_NORMAL + " = normalize(abs(det)*vn - 1.2*sg);\n  }\n");
  });
}

bool verify_scene_customs(cvc::app &app, const cvc::ariadne::LoadResult &loaded,
                          std::vector<std::string> *errors) {
  bool ok = true;
  for (const cvc::ariadne::CustomRequirement &req : loaded.customs) {
    if (req.kind != cvc::ariadne::CustomRequirement::Kind::Node)
      continue; // widget/block customs are checked by the loader at load time
    if (has_scene_node_type(app, req.name))
      continue;
    if (req.required) {
      ok = false;
      if (errors)
        errors->push_back("ari: requires custom node '" + req.name +
                          "' which is not registered on this system");
    } else if (errors) {
      errors->push_back("ari: optional custom node '" + req.name +
                        "' is not registered — it will be skipped");
    }
  }
  return ok;
}

} // namespace ariadne
} // namespace gl
} // namespace cvc
