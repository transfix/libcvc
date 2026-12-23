#ifndef CVC_ARIADNE_SCENE_H
#define CVC_ARIADNE_SCENE_H

// Ariadne scene spec (roadmap §9). The backend-neutral DATA the loader parses from
// a .ari `scene:` block — the VTK scene declared in the same document as the
// widgets. It is pure data (no VTK): a GL backend realizes it into a live
// cvc::gl::SceneGraph (cvc::gl::ariadne::realize_scene); a non-GL backend ignores
// it. Every realized node is a cvc::state_object, so a node IS a state subtree and
// each prop a reactive state key (§9.1) — this struct just says what to create.

#include <cstdint>
#include <cvc/ariadne/principal.h>       // ScopePrincipal: a sandboxed document's node
#include <cvc/ariadne/scene_animation.h> // SceneAnimation (animations:)
#include <cvc/ariadne/value.h>
#include <cvc/ariadne/world_rules.h> // vehicle_archetype
#include <cvc/tf/model.h>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

// A transfer-function control point over the RAW value domain (mirrors
// cvc::volren::transfer_point, shared by volren + volslice). `value` is double to
// match the renderer's value domain; color is r,g,b,a in [0,1].
struct SceneTFPoint {
  double value = 0.0;
  float color[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

// A transfer function for a volume renderer. Empty ⇒ nothing drawn.
//
// Two forms. The legacy one (`points:`, `window:`, `auto_domain:`) is raw: coupled colour+opacity
// points in data units, which the realizer feeds to the renderer as before and converts into a
// model over the node's data range (or the window) only to seed the node's editable
// `<node>.transfer_function` key. The roadmap §10.1 form (`domain:`, `opacity_cubed:`,
// `resolution:`, `preset:`, `vinay:`, `color:`, `alpha:`, `isocontours:`) sets has_model and a
// normalized `model`, which the realizer's tf_binding lowers into the renderer's keys. With
// has_model the legacy `points` are ignored (the loader warns when both are given).
struct SceneTransferFunction {
  std::vector<SceneTFPoint> points;
  bool auto_domain = true; // bake over the volume's data range (vs an explicit window)
  bool has_window = false; // explicit value window instead of the data range
  double window_min = 0.0, window_max = 0.0; // raw value domain — double like the renderer
  bool has_model = false;
  cvc::tf::model model; // normalized; meaningful only with has_model
  bool empty() const { return !has_model && points.empty(); }
};

// One volren isosurface (mirrors cvc::volren::isosurface).
struct SceneIsosurface {
  double value = 0.0; // raw value domain — double like cvc::volren::isosurface::value
  float opacity = 1.0f;
  float color[3] = {1.0f, 1.0f, 1.0f};
  float shininess = 10.0f;
};

// A volren directional light (cvc::volren::render_settings::lights) — the SOFTWARE
// raycaster's own lights, SEPARATE from the scene `lights:` array (which drives VTK /
// StageLighting). `direction` points toward the light.
struct SceneVolRenLight {
  float color[3] = {1.0f, 1.0f, 1.0f};
  float direction[3] = {0.0f, 0.0f, 1.0f};
};

// `type: volren` settings. A non-blank render needs a non-empty `tf` OR a non-empty
// `isosurfaces` list, and (for a shaded surface) a light or ambient > 0.
struct SceneVolRen {
  bool shaded = true;
  bool unshaded = false;
  bool distance_field = false;
  int steps = 512;
  float ambient = 0.0f;
  float resolution_scale = 0.5f;
  std::string backend = "cpu"; // cpu | cuda | automatic
  // shadows: true | { enabled, strength }: the raycaster's own volumetric shadows (its lights cast
  // through the volume onto itself). A volume casts nothing into the scene's shadow maps.
  bool shadows = false;
  float shadow_strength = -1.0f; // < 0: the raycaster's default
  SceneTransferFunction tf;
  std::vector<SceneIsosurface> isosurfaces;
  std::vector<SceneVolRenLight> lights;
};

// `type: volslice` settings. Always unlit; needs a non-empty `tf` with opacity > 0.
struct SceneVolSlice {
  float quality = 0.5f;
  int max_planes = 1000;
  float near_plane = 0.0f;
  bool nearest_filter = false; // filter: nearest | linear
  bool opacity_correction = false;
  SceneTransferFunction tf;
};

// `type: volume` settings — the VTK GPU volume mapper (cvc::gl::VolumeNode), distinct from the
// SOFTWARE volren/volslice. A volume's colour comes from its transfer function; TF point values are
// ABSOLUTE scalar values (the VTK mapper takes the raw domain directly, so `auto_domain`/`window`
// from the shared TF vocabulary do NOT apply to a volume node). The lighting coefficients come from
// the node `material:` block (ambient/diffuse, plus specular when the material states it). Empty tf
// ⇒ the node keeps VolumeNode's default grayscale TF.
struct SceneVolume {
  bool has_shaded = false; // gate so an unset `shaded` keeps VolumeNode's tuned default
  bool shaded = true;
  SceneTransferFunction tf;
};

// One additive layer of a procedural heightfield (source: { heightfield: { layers: [...] } }).
// The surface height at (x,y) is the SUM of its layers' contributions. Two kinds:
//   dome — a radial Gaussian bump centered on the field: amplitude * exp(-(r/radius)²).
//   wave — a travelling sine along `direction`: amplitude * sin(2π·(d·dir)/wavelength + phase).
// (Mesh-level shape only — fine surface detail belongs in a fragment shader, not the grid.)
struct SceneHeightLayer {
  std::string kind;                  // "dome" | "wave"
  float amplitude = 1.0f;            // dome peak height / wave amplitude
  float radius = 1.0f;               // dome: Gaussian falloff radius (world units)
  float wavelength = 1.0f;           // wave: crest-to-crest distance (world units)
  float direction[2] = {1.0f, 0.0f}; // wave: travel direction in XY (normalized on use)
  float phase = 0.0f;                // wave: phase offset (radians)
};

// A height band for per-vertex heightfield colouring: the first band whose `max_height` is ≥ the
// vertex height wins (bands are tested in declared order, so author them low→high). Empty ⇒ no
// per-vertex colour (the node `material:` single colour applies instead).
struct SceneHeightColorBand {
  float max_height = 0.0f;
  float color[3] = {0.5f, 0.5f, 0.5f};
};

// A procedural heightfield geometry source (source: { heightfield: {...} }) — a flat grid in XY,
// centered on the origin, displaced in Z by the sum of `layers`, with world→[0,1]² UVs and (if
// `colors` is non-empty) per-vertex band colours. Normals are computed from the height gradient.
// The reusable terrain primitive: no asset, authored entirely in the document.
//
// With a `generator` the ground comes from a cvc::world terrain generator first (the layers add
// on top): `fbm` (the analytic relief), `dem` (an elevation .npy at `file`, anchored at 0 and
// stretched to `amp`), or one the host registered on its app
// (cvc::world::register_terrain_generator).
// source: { terrain: {...} } is the same source with the generator defaulting to fbm, the size to
// 1200 and the resolution to one vertex per 5 m (at most 2049).
struct SceneHeightfield {
  float size = 1.0f;   // world edge length (the grid spans [-size/2, size/2]² in XY)
  int resolution = 64; // grid vertices per edge (resolution² points, clamped ≥ 2)
  std::vector<SceneHeightLayer> layers;
  std::vector<SceneHeightColorBand> colors;
  std::string generator;           // a cvc::world terrain generator; empty = the layers alone
  std::string file;                // dem: the .npy (a URI, or a path relative to the document)
  double seed = 7.0;               // the generator's seed
  double amp = 90.0;               // its relief (metres)
  double water_level = 0.0;        // the water line from sea level (the island's rim sits below)
  std::string preset = "standard"; // fbm: standard | island (the dome) | ...
};

// A node's rigid body (`body:`), in the scene's physics world (ScenePhysics). The node's realized
// world pose places the body; physics then moves the node (a dynamic or kinematic body) or leaves
// it alone (static). `body: dynamic` / `body: static` is the scalar shorthand for the motion.
// The shape defaults to what the node draws: a heightfield collides as terrain (its own
// cvc::height_field, the triangles the renderer draws), a box or sphere primitive as that
// primitive, a plane as a thin slab under it, and any other mesh as its convex hull (dynamic) or
// itself (static). A non-unit node scale is baked into the shape.
struct SceneBody {
  bool present = false; // was a `body:` given?
  std::string
      motion; // dynamic | kinematic | static; empty = static for a heightfield, else dynamic
  std::string shape = "auto";             // auto | box | sphere | hull | mesh | terrain
  double mass = 0.0;                      // kg; 0 = density x the shape's volume
  double density = 1000.0;                // kg/m^3, when mass is 0
  std::string material;                   // a physics: material's name; empty = the default
  double velocity[3] = {0, 0, 0};         // m/s at the start
  double angular_velocity[3] = {0, 0, 0}; // rad/s at the start
  bool has_linear_damping = false;
  double linear_damping = 0.05;
  bool has_angular_damping = false;
  double angular_damping = 0.05;
};

// A named contact material in the scene's physics world (`physics: { materials: { ice: {...} } }`).
struct ScenePhysicsMaterial {
  std::string name;
  double friction = 1.0;    // Coulomb mu (combined with the other surface's by product)
  double restitution = 0.0; // 0 = no bounce, 1 = elastic
};

// The scene's physics world (`physics:`): a cvc::physics::world the bodies (SceneBody) live in,
// stepped on the scene clock. A scene with bodies and no `physics:` block gets the defaults; a
// physics scene drives app.world_clock() as if it declared `clock: {}`.
struct ScenePhysics {
  bool present = false;                     // was a `physics:` block given?
  double gravity[3] = {0.0, 0.0, -9.80665}; // m/s^2
  // Seconds per physics step. It is a whole number of the clock's quanta (1/120 s by default); 0 =
  // one quantum. Another value is rounded to the nearest whole number of quanta, with a warning.
  double fixed_dt = 0.0;
  std::string backend = "auto"; // auto (Jolt when built, else null) | jolt | null
  std::vector<ScenePhysicsMaterial> materials;
};

// The scene's worlds (`world:` on a node, and the scene's `world:` block; ARIADNE_WORLDS.md section
// 14, world_source). A node with `world: <name>` is part of the world called <name>: a generated
// world, a data bundle's city, a terrain, a flat ground. One world is on at a time, the state key
// <prefix>.scene.world.source: the nodes of the others are out of the physics world and not drawn.
// The world runtime publishes the world on under <prefix>.scene.world (scene_world.h).
struct SceneWorldSpec {
  bool present = false; // was a `world:` block given?
  std::string source;   // the world on at the start; "" = the first node's world
  double cell = 0.0;    // the navigator's grid of the world on, in m per sample; 0 = none
  double half = 0.0;    // that grid over a square half m either side of the centre; 0 = all of it
  // Step the world on a thread of its own where the host can (its local holon on a worker,
  // world_worker.h: arigl in a window, natively or in a browser with threads), as arigl's
  // --world-thread asks for any document; elsewhere on the frame's thread, as always.
  bool thread = false;
};

// A GLSL shader surface on a geometry node (§9 — shaders). The DSL face of GeometryNode's shader-
// replacement API (addVertexShaderReplacement / addFragmentShaderReplacement + the coordinate-
// shift-scale toggle): a node can either name a host-registered PRESET (an effect like a terrain
// bump or tree bark, whose GLSL — and any platform gate like the GLES normal-name difference —
// lives in C++ where it belongs) or splice raw GLSL at named VTK injection markers. Both compose
// (preset first, then the inline stages). This lets a demo that needed host C++ to shade its mesh
// be authored entirely in the .ari and run under the generic ariadne_hello host. GL-specific, so
// the realizer (cvcGL) applies it; the loader only carries it as neutral data.
struct SceneShaderStage {
  std::string at;   // the VTK marker to replace (e.g. "//VTK::Normal::Impl")
  std::string code; // the GLSL spliced in place of (and re-including) that marker
};
struct SceneShader {
  bool present = false;             // was a `shader:` block given?
  bool disable_coord_shift = false; // call GeometryNode::disableCoordinateShiftScale() first
                                    // (so vertexMC is world space — the bump/bark shaders need it)
  std::string preset;                     // a host-registered named effect (empty = none)
  std::vector<SceneShaderStage> vertex;   // vertex-shader replacements, applied in order
  std::vector<SceneShaderStage> fragment; // fragment-shader replacements, applied in order
};

// Clip planes on a scene node (§9 — clip). Every plane is in the node's OWN coordinates: the frame
// its geometry or volume is defined in, before its `transform:` (so the clip moves, turns and
// scales with the node). A plane keeps the side its normal points into. It clips the node AND
// everything below it, on top of any ancestor's clip (a `group` with a `clip:` is a clip region for
// its subtree). Realized onto cvc::gl::GraphicsNode::setClipPlanes / setClipChildren; each renderer
// honours at most a few planes (6 for a mesh, 8 for a volume — the nearest win), and VTK's
// low-memory mapper (the WebGL/GLES default) honours none.
struct SceneClipPlane {
  double origin[3] = {0.0, 0.0, 0.0}; // a point the plane passes through (before `offset`)
  double normal[3] = {0.0, 0.0, 1.0}; // the kept side (need not be unit length)
  // Slides the plane along its unit normal: it passes through origin + offset·n̂, keeping
  // n̂·(x − origin) ≥ offset. A literal, or — with offset_bind — the default while that key is
  // unset.
  double offset = 0.0;
  std::string offset_bind; // offset: <state path> | { bind: <path>, default: <d> } — a live cut
};
struct SceneClip {
  bool present = false; // was a `clip:` block given?
  // box: [minx, miny, minz, maxx, maxy, maxz] | { min: [..], max: [..] } — keep the inside.
  bool has_box = false;
  double box[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
  std::vector<SceneClipPlane> planes; // planes: [{ origin, normal, offset }] — after the box's six
  // children: true — also clip everything below this node to this node's own bounds (the extent of
  // its mesh / volume; GraphicsNode::setClipChildren). The node itself is not clipped by it.
  bool children = false;
};

// One scene node (§9.2/§9.3). `type` is geometry | volume | volren | volslice |
// group | light. Fields not meaningful to a type are simply unused.
struct SceneNode {
  std::string id;                // node name → <prefix>.graphics.root.children.<id>
  std::string type = "geometry"; // node kind
  std::string world;             // world: <name> — one of the scene's worlds (SceneWorldSpec)
  std::string source_file;       // source: { file: ... } (geometry/volume load path)
  std::string source_asset; // source: { asset: <id> } — a document asset (assets:), loaded once
  // source: { data: <name>, item: <output> } — a dataset of the document's data: block (data.h):
  // the node draws what it decoded and is rebuilt each time it loads again. `source_data` is the
  // bind path of its entry ("city" -> <prefix>.data.city; a leading '/' is the root's), and
  // `source_item` one output of it ("buildings"), empty for the whole (a world, a mesh, ...).
  std::string source_data;
  std::string source_item;
  // Document coverage (doc_coverage.h): the element of the document this node was parsed from, an
  // index into the app's document table; 0 with coverage off. A use:'s node has its prototype's.
  std::uint32_t origin = 0;

  // A built-in PROCEDURAL primitive as a geometry node's source, instead of source: { file }.
  // Empty = use source_file. "plane" = a flat quad with UP normals, spanning
  // [-plane_size/2, +plane_size/2]² at z=0 — a ground / shadow receiver that needs no asset.
  // "box" = a box centred on the origin, `box_size` its edge lengths (source: { box: { size: [x,
  // y, z] } } or { box: <edge> }). "sphere" = a UV sphere of `sphere_radius` about the origin
  // (source: { sphere: { radius } } or { sphere: <radius> }). Both carry outward normals.
  std::string source_primitive;
  float plane_size = 1.0f;                // "plane": full edge length
  float box_size[3] = {1.0f, 1.0f, 1.0f}; // "box": edge lengths
  float sphere_radius = 0.5f;             // "sphere": radius

  // A procedural HEIGHTFIELD as a geometry node's source: source: { heightfield: {...} }. When
  // present (has_heightfield), the realizer generates a displaced grid mesh and source_file /
  // source_primitive are ignored. The reusable terrain primitive (dome/wave layers + band colours).
  bool has_heightfield = false;
  SceneHeightfield heightfield;

  // A VOLUME computed as a signed distance field from a MESH (for volren/volslice), instead of
  // loading a pre-baked volume with source: { file }. `source: { sdf: { mesh: <uri>, dim: N } }` —
  // the realizer loads the mesh and runs cvc::sdf over an N³ grid framed to the mesh extents. Empty
  // = not an SDF source. Needs a CVC_ENABLE_SDF build (the realizer warns and skips the node
  // without it). This is how a demo turns a mesh (e.g. stanford.bunny) into a volume with no asset
  // file.
  std::string source_sdf_mesh;
  int sdf_dim = 64;
  // source: { sdf: { ..., algorithm: v1 | v2 | igl } } — which cvc::sdf implementation computes it
  // (lower-cased by the loader). v2 is the default; igl (winding-number sign, exact AABB distance)
  // needs a CVC_ENABLE_LIBIGL build and the realizer falls back to v2 with a warning without one.
  std::string sdf_algorithm = "v2";

  bool has_material = false;
  float color[3] = {0.8f, 0.8f, 0.9f};
  float ambient = 0.2f;
  float diffuse = 0.8f;
  bool use_single_color = true; // material: { single_color: false } to keep per-vertex colors
  bool has_specular = false;    // gate the specular pair so an unset material keeps GeometryNode's
  float specular = 0.25f;       //   defaults; both applied only when the material states specular
  float specular_power = 24.0f;
  // material: { pbr: true | { metallic, roughness, emissive, coat } } — physically based shading
  // (GeometryNode::setPBR) in place of the Phong keys above. `color`, `texture` and per-vertex
  // colours stay the base colour. metallic 0 (a dielectric) .. 1 (a metal); roughness 0 (a
  // mirror) .. 1 (matte); emissive the colour it glows with whatever lights it ([0, 0, 0]: none);
  // coat a clear coat's strength 0..1 and coat_roughness its roughness (`coat: 0.8` or
  // `coat: { strength, roughness }`). All clamped to 0..1.
  bool has_pbr = false;
  float pbr_metallic = 0.0f;
  float pbr_roughness = 0.5f;
  float pbr_emissive[3] = {0.0f, 0.0f, 0.0f};
  float pbr_coat = 0.0f;
  float pbr_coat_roughness = 0.0f;

  // material: { texture: <uri> } — an image sampled through the geometry's UVs (GeometryNode::
  // setTexture). Empty = untextured. Meaningful only for a geometry node whose mesh carries UVs
  // (e.g. a heightfield, or a loaded mesh with texcoords); a mesh with no UVs is unaffected.
  std::string material_texture;
  // material: { texture: { stream: <name> } } — the texture is a live stream instead (§5.4, "Live
  // textures"): the name is a stream token, or a state path, resolved as a bind is, that holds a
  // raster mirror (a relay's client has one). Any node that draws a mesh takes it; a raster stream
  // re-uploads only the rectangles that changed. Empty: no stream.
  std::string material_texture_stream;
  // material: { uv: { rotate, flip_u, flip_v, scale, offset } } — how the node's image texture
  // (material: texture, or a dataset's draped satellite image) sits in texture space. Applied to
  // the mesh's UVs in this order: flip_u / flip_v mirror the image (u -> 1 - u, v -> 1 - v);
  // rotate turns it that many degrees counter-clockwise on the surface (0, 90, 180 or 270, about
  // the image's centre); then uv * scale + offset. UV (0, 0) is the image's bottom-left corner.
  bool has_uv_transform = false;
  int uv_rotate = 0;
  bool uv_flip_u = false;
  bool uv_flip_v = false;
  float uv_scale[2] = {1.0f, 1.0f};
  float uv_offset[2] = {0.0f, 0.0f};
  // material: { opaque: true } — draw the node as opaque whatever its texture or colours hold
  // (vtkActor::SetForceOpaque). VTK otherwise scans a texture's every texel for alpha to decide
  // the pass, which on a large ground texture is a measurable share of a browser frame.
  bool material_opaque = false;
  // material: { opacity: <0..1> } — how opaque the node's meshes draw (1 solid, 0 gone). Below 1
  // they draw see-through, in the translucent pass even with opaque: true, as a viewport
  // override:'s opacity does. opacity: <state path>, or { bind: <path>, default: <0..1> }, follows
  // a state value instead (read without seeding, as visible: is): `opacity` is the value while
  // the key is unset. A volume node ignores it (its transfer function holds its opacity).
  bool has_opacity = false;
  float opacity = 1.0f;
  std::string opacity_bind;

  // casts_shadow: false — the node (and everything below it) receives shadows but casts none, so
  // it never forces a shadow re-bake (GraphicsNode::setCastsShadow). For a ground too big to
  // re-bake often, and for what moves every frame.
  bool has_casts_shadow = false;
  bool casts_shadow = true;
  // frame: true | first | always — a source: { data } node frames the main view's camera on what
  // its dataset drew: once, the first time it draws (true, first), or each time it draws again (a
  // reload, a replacement). Empty: the camera is left alone.
  std::string frame;

  // tags: [sim, debug] — the node's view tags (§9.5.1). A `viewport` widget that names tags in its
  // show: / hide: draws a tagged node only where they allow it; an untagged node is in every view.
  // Tags hold for the node's whole subtree, so a tagged child under a tagged parent is drawn only
  // where both are. The main view draws every node.
  std::vector<std::string> tags;

  // fit: bake a "stand this mesh on the ground" normalization INTO the loaded geometry — center it
  // in XY, sit its base on z=0, and scale its tallest extent to fit_height; optionally first rotate
  // a canonical Y-up mesh to Z-up. Geometry-only (a node transform composes on top). For placing a
  // mesh authored at an arbitrary origin/scale (e.g. the Stanford bunny) predictably on a ground.
  bool has_fit = false;
  float fit_height = 1.0f;
  bool fit_up_y = false; // fit: { up: y } — rotate the Y-up mesh +90° about X to Z-up first
  // fit: { up: x | y | z, flip: true }: the dataset's own up axis, turned to +z first (fit_up_y
  // is the `y` case, kept for code that sets it directly), then a half turn about x when flip
  // is set (a scan stored upside down).
  std::string fit_up = "z";
  bool fit_flip = false;

  // The directory of the .ari file that declared this node (empty for a document loaded from a
  // string). A custom realizer resolves a relative path in its own state keys against it.
  std::string base_dir;
  // Who the sandboxed document that declared it runs as (docs/roadmap/ARIADNE_SHELL.md 4.12,
  // sandbox.h), stamped by the loader with base_dir; null for a trusted one. Its model files are
  // read as a stranger's (model_read_options::untrusted), and a custom realizer checks a file its
  // state keys name as the mount's own files were checked (sandbox_uri_refusal,
  // sandbox_format_refusal).
  std::shared_ptr<const ScopePrincipal> sandbox;
  // SH17d-6 (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6) the scope of the sandbox process that decodes
  // the files its keys name (its `source:` file, its `sdf:` mesh, its `material:` texture): a mount
  // whose application runs in a process of its own, stamped by AppRuntime as it realizes the
  // mount's scene (stamp_scene_process). "" reads them here. The shell still fetches them; the
  // process parses them (set_scene_source_route).
  std::string process;

  bool has_transform = false;
  float position[3] = {0.0f, 0.0f, 0.0f};
  float rotation[3] = {0.0f, 0.0f, 0.0f}; // Euler degrees
  float scale[3] = {1.0f, 1.0f, 1.0f};

  bool has_volren = false; // volren: {...} present (type: volren)
  SceneVolRen volren;
  bool has_volslice = false; // volslice: {...} present (type: volslice)
  SceneVolSlice volslice;
  bool has_volume = false; // volume: {...} present (type: volume) — TF + shading for the VTK mapper
  SceneVolume volume;

  SceneShader shader; // shader: {...} — GLSL replacements / a named preset (geometry nodes)
  SceneClip clip;     // clip: {...} — half-spaces in the node's own coordinates (any node type)
  SceneBody body;     // body: {...} — a rigid body in the scene's physics world (geometry nodes)

  std::string visible_bind;    // visible: <state path> (or, later, an expression)
  bool visible_default = true; // initial visibility when no bind / before first read

  // on_pick: <action> — run when a press in an `input: pick` viewport lands on this node, or on a
  // descendant with no on_pick: of its own, and again on that press's drags and its release,
  // wherever they land (§5.18, Picking). A program, with the pick's fields in `event`, or a bare
  // name for a host handler. It runs in the document's scope, as on_key: does. Empty: none.
  std::string on_pick;

  // repeat: <count> — the node is a template, drawn as `count` copies beside one another (a
  // widget's repeat:, §3). The count is a whole number, a state key holding one (a list's length,
  // as host.set_table writes it), or a read-lane expression (it starts with '('); see
  // scene_repeat_count. Copy k is scene_node_instance(*this, k). A realizer adds and removes copies
  // as the count changes (cvcGL's tick_scene). Empty: a plain node.
  std::string repeat;

  // lod: { rungs: [ { error_m, nodes: [...] }, ... ], bounds: [...] } (§5.4, Level of detail): a
  // ladder whose rungs are groups of nodes, finest first -- a quadtree of tiles, each rung's nodes
  // the finer tiles. Rung k's world error is lod_errors[k], in this node's units; a rung with no
  // nodes draws nothing. Each rung's nodes are in `children`, their lod_rung set to their rung, so
  // whatever walks a node's children walks them too; a realizer draws only the chosen rung's, and
  // makes a rung's nodes when it is first chosen. Empty: none. (`lod: true` / `false`, a mesh's own
  // ladder, stays a scalar in props.)
  std::vector<double> lod_errors;
  bool lod_has_bounds = false;
  double lod_bounds[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0}; // min x, y, z, max x, y, z; its frame
  int lod_rung = -1; // a node that is its parent's rung k's: k; -1 an ordinary child

  // Every node key the built-in parser did NOT consume, as a neutral map — the
  // config bag a CUSTOM node type (registered via cvc::gl::ariadne::
  // register_scene_node_type) reads. Empty for the built-in types.
  Value props;

  std::vector<SceneNode> children; // nested nodes (…children.<id>.children.<child>)
};

// The state key a custom node's live controls bind. A node type whose keys are scene-wide
// (forest_trees' forest.*, wave_sea's sea.*, cloud_sky's sky.*, generated_world's world.*) moves
// them under its `keys:` prop when it has one, so a document can hold two of a type, each with
// its own panel: node_key(n, "forest.seed") is "forest.seed", or "north.seed" for `keys: north`.
inline std::string node_key(const SceneNode &n, const std::string &key) {
  const std::size_t dot = key.find('.');
  const std::string root = n.props.str("keys");
  if (dot == std::string::npos || root.empty())
    return key;
  return root + key.substr(dot);
}

// What a node's `repeat:` counts by (SceneNode::repeat).
struct SceneRepeatCount {
  enum class Kind { none, literal, key, expression };
  Kind kind = Kind::none;
  int literal = 0;  // Kind::literal: the count
  std::string text; // Kind::key: the state key (a bind path); Kind::expression: the expression
};

// The most copies one repeat: makes (a widget's repeat: has the same cap); a larger count is
// clamped to it.
constexpr int kSceneRepeatMax = 4096;

// `repeat` as a count: a whole number (a literal, clamped to kSceneRepeatMax; a negative one is 0),
// an expression when it starts with '(', and otherwise a state key. Empty: Kind::none.
SceneRepeatCount scene_repeat_count(const std::string &repeat);

// Copy `index` of the repeat: template `n`: `{i}` replaced by the index (0-based) in its id, its
// `visible:` and `material: { opacity }` binds, its tags, its sources (file, asset, data and item),
// its texture (an image or a stream), its clips' offset binds, its on_pick: and every string in its
// props, and in its children likewise. The copy's `repeat` is empty. A child that has a repeat: of
// its own is left as it is, so its copies number themselves, as a nested widget repeat's do.
SceneNode scene_node_instance(const SceneNode &n, int index);

// A scene light (§9.2). Either an explicit light (kind/pos/target/cone/intensity/
// color, or azimuth/elevation for a directional sun) or a named StageLighting preset
// rig. Realized by cvc::gl::ariadne::realize_scene into a cvc::gl::LightNode (or a
// StageLighting rig). A directional light uses azimuth/elevation (SceneGraph's sun),
// not pos/target — those drive spot/fill.
struct SceneLight {
  std::string id;
  std::string kind = "directional"; // directional | spot | fill
  float pos[3] = {0.0f, 0.0f, 0.0f};
  float target[3] = {0.0f, 0.0f, 0.0f};
  float cone = 45.0f;      // spot/fill cone angle (degrees)
  float azimuth = 0.0f;    // directional: 0 sits toward -Y, shining toward +Y; 90 toward +X
  float elevation = 45.0f; // directional: degrees above the horizon
  float intensity = 1.0f;
  float color[3] = {1.0f, 1.0f, 1.0f}; // light colour (default white)
  std::string rig; // rig: <preset> (StageLighting), mutually exclusive with the above

  // rig: TUNING (only meaningful when `rig` is set). Each has_* gates one StageLighting setter so
  // an unset knob keeps the preset's value — a faithful rig without re-typing the whole setup.
  bool has_stage = false; // stage: { center: [x,y,z], radius } — the aimed spot's target volume
  float stage_center[3] = {0.0f, 0.0f, 0.0f};
  float stage_radius = 1.0f;
  bool has_key = false; // key: { intensity, azimuth, elevation, cone } — the main light
  float key_intensity = 1.0f, key_azimuth = 0.0f, key_elevation = 45.0f, key_cone = 40.0f;
  bool has_fill = false;
  float fill = 0.5f; // fill: <intensity>
  bool has_back = false;
  float back = 0.5f; // back: <intensity>
  bool has_warmth = false;
  float warmth = 0.0f; // warmth: <0..1>
  bool has_environment = false;
  float environment = 0.0f; // environment: <intensity> (lifts what the cones miss)
  bool has_rig_ambient = false;
  float rig_ambient = 0.2f; // ambient: <0..1> (shadowed sides readable)
  // wash: <intensity> | { intensity, count, height } — the overhead downlight ring. 0 (or count 0)
  // removes it, and with it its shadow-map samplers: a rig over a whole city wants key + fill only.
  bool has_wash = false;
  float wash = 0.3f;
  int wash_count = 4;
  float wash_height = 1.8f; // multiples of the stage radius
  // sun: true — the key (and back) are the sun, directional over the whole world rather than spots
  // on the stage; the fill and the environment come from far off, as even as daylight.
  bool has_sun = false;
  bool sun = false;
};

// A simulation clock for the scene (§9 — time). Declares how the authoritative
// cvc::world_clock (app.world_clock(), inc/cvc/core/world_clock.h — *simulation* time, distinct
// from wall time and render cadence) is driven each frame and which state keys steer it. This is
// the declarative face of libcvc's time discipline: a `clock:` block makes the reusable
// sim_transport.ari (the Paused checkbox + Speed slider, binding sim.paused / sim.speed) actually
// pause and rate-scale the animation with NO host C++, and publishes the live world seconds to
// `time_key` (default sim.time) so widgets, Python or another scene can read one coherent clock.
// The key paths resolve with the SAME rule as widget binds (cvc::ariadne::resolve_bind against the
// host prefix), so a clock's `sim.speed` and a slider's `bind: sim.speed` are one key. Opt-in:
// without a `clock:` block the host leaves app.world_clock() untouched (unchanged behaviour).
struct SceneClock {
  bool present = false; // was a `clock:` block given? (gates driving — opt-in)
  double scale = 1.0;   // initial world-sec per wall-sec (seeds speed_key when it is still unset)
  bool paused = false;  // initial mode (seeds paused_key when it is still unset)
  // State-key bindings, resolved against the host prefix like widget binds. The defaults wire a
  // bare `clock: {}` straight to sim_transport.ari. An EMPTY key disables that lane: no steer from
  // speed_key/paused_key (the initial scale/paused stands), no publish to time_key/tick_key.
  std::string speed_key = "sim.speed";   // read each frame → world_clock scale (0 pauses)
  std::string paused_key = "sim.paused"; // read each frame → paused vs live mode
  std::string time_key = "sim.time";     // published each frame: world seconds (world_clock::t())
  std::string tick_key;                  // optional: published tick count (empty ⇒ not published)
  // The world's rate (ARIADNE_WORLDS.md section 18.9): ticks a second, a whole number from
  // cvc::kSimRateMin to cvc::kSimRateMax (cvc/core/sim_tick.h); 0, the default, is 120 Hz. The
  // clock's quantum, a physics step and the navigator's tick follow it (SceneWorld::
  // use_vehicle_clock), and a relay running the document runs its room at it, which its clients
  // follow (room_clock). A clock that has already ticked at another quantum keeps it, with a
  // warning.
  double hz = 0.0;
  // How far the world may fall behind its clock (s of world time at 1x, growing with the speed),
  // from one quantum to cvc::kSimCatchupMax: past it the clock lets the time go rather than run it
  // late, and the world runs slower than its speed. On the frame's thread it is the catch-up one
  // frame may run (the clock's stall guard: a stall's time past it is dropped, sim.dropped); on a
  // world stepped on a thread of its own (world_worker, arigl --world-thread), how far it may
  // trail the clock before the clock waits for it. 0, the default: the clock keeps the catch-up
  // its host gave it (cvc::kSimCatchup, 0.25 s, for a scene with vehicles or a rate), and a worker
  // allows cvc::kSimCatchup.
  double max_lag = 0.0;
};

// Where the shadow maps are spent (cvc::gl::SceneGraph::setShadowFocus). Unfocused, each light's
// map covers the whole scene: over a city a 4096 map is several metres a texel. Focused, it covers
// a sphere and the scene past it is lit unshadowed.
//   focus: { center: [x, y, z], radius: <r> }  — a fixed sphere
//   focus: camera                               — follow what the camera looks at, with the
//   focus: { follow: camera, min_radius, max_radius, per_distance, lead, lift, ground }
// Following, each frame the radius is min_radius + per_distance x (eye-to-focal distance), clamped
// to [min_radius, max_radius]; the centre is `lead` radii ahead of the focal point along the view's
// heading, `lift` above the `ground` node's heightfield there (or above the focal point's z).
struct SceneShadowFocus {
  bool present = false;
  bool follow_camera = false;
  double center[3] = {0.0, 0.0, 0.0};
  double radius = 0.0;
  double min_radius = 150.0;
  double max_radius = 600.0;
  double per_distance = 3.0;
  double lead = 0.5;
  double lift = 20.0;
  std::string ground; // a node id whose heightfield the centre sits on (empty: the focal z)
};

// A named camera (§9.5, `scene: cameras:`): a camera of its own at <prefix>.viewers.<id>.camera
// that `viewport` widgets bind with `camera: <id>`. Every viewport bound to it draws from it, so a
// drag in any of them moves them all. Framed on the scene the first time a viewport draws it.
struct SceneCamera {
  std::string id;
  std::string mode = "orbit"; // orbit | fly | map | track
  std::string track;          // the node a track camera follows
  bool has_azimuth = false, has_elevation = false;
  double azimuth = 0.0, elevation = 0.0; // where an orbit starts, degrees
  double zoom = 1.0;                     // on the framed distance (2: twice as close)
  // An authored viewpoint (§5.18, Cameras): where the eye is and what it looks at, in world
  // coordinates. Either one alone is taken with the framed pose's other; both together replace
  // azimuth, elevation and zoom.
  bool has_position = false, has_target = false;
  double position[3] = {0.0, 0.0, 0.0};
  double target[3] = {0.0, 0.0, 0.0};
  bool has_up = false;
  double up[3] = {0.0, 0.0, 1.0}; // the world's up axis the camera turns about (+z)
  double fov = 0.0;               // vertical field of view, degrees (0: the camera's own, 30)
  double near_clip = 0.0;         // a fixed near and far clipping distance (0: fitted)
  double far_clip = 0.0;
  bool orthographic = false; // parallel projection in orbit, fly and track
  double height = 0.0;       // orthographic: how tall the view is at the target (0: framed)
};

// A camera's viewpoint keys, shared by `scene: cameras:` entries and a viewport's own camera:
// `position` and `target` ([x, y, z], world coordinates), `up` ([x, y, z], not all 0), `fov`
// (degrees, 0 to 180), `near` and `far` (distances), `orthographic` and `height`, read from the
// map `v` into `cam`. A key `v` lacks, or a malformed vector, leaves `cam`'s as it is.
void read_scene_camera_viewpoint(const Value &v, SceneCamera &cam);

// A document asset (`assets:`): a mesh loaded once and drawn by every node, in any of the
// document's scenes, whose source is `{ asset: <id> }`. `source` holds what a node would: its
// source: and fit: (a file, a URI or a primitive), read and fitted the first time a node uses it.
struct SceneAsset {
  std::string id;
  SceneNode source;
};

// A document `data:` entry as the scene's nodes and looks name it (data.h's DataSpec, its source
// made absolute against the document's directory): a vehicle's `look: { data: NAME, file: ... }`
// and a boat's `model: { data: NAME, file: ... }` read their model out of its package.
struct SceneData {
  std::string name; // the entry's name
  std::string uri;  // its source: cvcpkg://ORG/NAME[@VERSION], https://..., a file or directory
  std::string path; // its `path:`, the directory inside the package its files are under
};

struct Scene {
  std::string id; // a `scenes:` entry's name ("" for the document's `scene:`)
  std::vector<SceneNode> nodes;
  // The document's assets (`assets:`), the same list in every scene: what `source: { asset }`
  // names.
  std::vector<SceneAsset> assets;
  std::vector<SceneData> data; // the document's data: entries (SceneData)
  // main_view: { show, hide } — the tags the MAIN view draws (the untagged nodes always), as a
  // viewport's show: / hide: do. For a document whose "scenes" are tagged groups in one scene.
  bool has_main_view = false;
  std::vector<std::string> main_show, main_hide;
  std::vector<SceneLight> lights;
  // entity_labels: { text, offset, color, backdrop, edge, size, scale, focus, fade } (a node's
  // label: keys, its text "{name}" by default), or true for the default look: each world
  // entity's label (cvc::gl::ariadne::apply_entity_label). Empty: none.
  Value entity_labels;
  std::vector<SceneCamera> cameras; // cameras: [...] — named cameras viewports bind
  // animations: [...] — keyframed tracks over the scene clock (scene_animation.h); a scene with any
  // runs on the scene clock, as `clock: {}` would make it.
  std::vector<SceneAnimation> animations;
  SceneClock clock; // §9 time: the simulation clock (clock.present gates it) — see SceneClock
  ScenePhysics physics; // physics: {...} — the world the nodes' bodies live in (see SceneBody)
  SceneWorldSpec world; // world: {...} — which of the nodes' worlds is on (see SceneWorldSpec)
  // wind: { speed, dir, gustiness, base } — the scene's one wind (scene_wind.h): it seeds the
  // live keys wind.speed (m/s), wind.dir (degrees, the way it blows, from +x toward +y) and
  // wind.gustiness, which the water, the clouds, the trees and the physics all read; base (m) is
  // the level its height profile is measured from.
  struct WindSpec {
    bool present = false;
    double speed = 5.0, dir = 0.0, gustiness = 0.25, base = 0.0;
  } wind;
  // The vehicles the document's top-level `world: vehicles:` offers (world_rules.h), which the
  // host copies in after the load: the world runtime spawns them into this scene's physics.
  std::vector<vehicle_archetype> vehicles;
  spawn_rules spawns;          // and where they start (world: spawns:)
  std::string vehicle_intents; // and a table of their intents (world: vehicles: intents:)
  std::string vehicle_poses;   // and of their poses (world: vehicles: poses:)
  // And the ones it starts with (world: vehicles: start:).
  std::vector<vehicle_start> vehicle_starts;
  // And the people it starts with (world: avatars: start:), whom the world runs (WorldPeople).
  std::vector<person_start> person_starts;
  bool has_shadows = false;
  bool shadows_enabled = false;
  bool has_shadow_resolution = false; // shadows: { resolution: <px> } — bigger = crisper map
  int shadow_resolution = 1024;
  bool has_shadow_interval = false; // shadows: { update_interval: <frames> } — 1 = bake every frame
  int shadow_interval = 1;
  bool has_shadow_softness = false; // shadows: { softness: <texels> } — the edge filter's radius
  double shadow_softness = 2.0;
  SceneShadowFocus shadow_focus; // shadows: { focus: ... } — where the shadow maps are spent
  bool has_chrome = false;    // chrome: <bool> — the SceneGraph diagnostic grid/axis/bbox chrome
  bool chrome_visible = true; // default on (the SceneGraph default); `chrome: false` strips it
  // background: [r,g,b] (a solid colour) OR { top: [r,g,b], bottom: [r,g,b] } (a vertical
  // gradient). A VIEW property (not the scene graph), applied by the host to the renderer.
  bool has_background = false;
  bool background_gradient = false; // false = solid (background_top); true = top→bottom gradient
  float background_top[3] = {0.09f, 0.10f, 0.12f};
  float background_bottom[3] = {0.02f, 0.02f, 0.03f};
  // environment: { sky, horizon, ground } — the light a pbr: material takes from all around
  // (SceneGraph::setEnvironment): straight up, at the horizon and straight down, colours 0..1.
  // A scene with a pbr: node lights it with the default environment when this is unset (or
  // `environment: true`); `environment: false` (or `none`) lights it with the lights alone.
  bool has_environment = false;
  bool environment_off = false;
  float environment_sky[3] = {0.50f, 0.53f, 0.60f};
  float environment_horizon[3] = {0.42f, 0.42f, 0.42f};
  float environment_ground[3] = {0.20f, 0.19f, 0.18f};
  bool any() const {
    return !nodes.empty() || !lights.empty() || has_shadows || has_chrome || has_background ||
           clock.present || physics.present || !animations.empty();
  }
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_SCENE_H
