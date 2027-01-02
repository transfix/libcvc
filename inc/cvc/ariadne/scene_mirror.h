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

// scene_mirror.h -- an Ariadne scene as a retained, renderer-neutral node tree, for a renderer
// that is not cvcGL (an Unreal backend, a test).
//
// The tree holds what a renderer needs to draw each node and nothing of how: a mesh's buffers (a
// cvc::geometry, or a URI the renderer loads itself), its transform, its material, whether it is
// shown and its view tags; an instance array (a swarm's agents, a fleet's vehicles) with one pose
// and colour each and the look every instance shares (a template mesh, or a vehicle look: a model
// file, or a model in parts with its wheels' poses); lines (trails, a path); points (a map's
// markers). The scene's lights, background, shadows and cameras ride beside it.
//
// It is filled and read on one thread, its owner (the thread that ticks the MirrorSceneAdapter):
// a node that changes is marked dirty in what changed, and drain() hands the renderer each change
// once, removals first, then parents before children. Nothing here locks.
#ifndef __CVC_ARIADNE_SCENE_MIRROR_H__
#define __CVC_ARIADNE_SCENE_MIRROR_H__

#include <array>
#include <cstdint>
#include <cvc/ariadne/camera_rig.h>
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/world_rules.h>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class geometry;

namespace ariadne {

// A node's handle; 0 is none (the root's parent).
using mirror_id = std::uint64_t;

enum class mirror_kind : std::uint8_t {
  group,     // children and a transform, nothing drawn of its own
  mesh,      // triangles (and lines) in the node's frame
  instances, // one look, drawn once per instance at its pose
  lines,     // line segments (trails, a path), in the node's frame
  points,    // markers (a map's dots and rally points), in the node's frame
};
const char *mirror_kind_name(mirror_kind k);

// What changed on a node since the last drain(), one bit each.
namespace mirror_dirty {
enum : std::uint32_t {
  added = 1u << 0,     // new: everything below is to be read
  transform = 1u << 1, // local
  visible = 1u << 2,
  material = 1u << 3,
  geometry = 1u << 4,  // mesh (the geometry, its URI or its texture)
  instances = 1u << 5, // the instances' poses (and their count)
  colors = 1u << 6,    // the instances' colours or hidden flags
  wheels = 1u << 7,    // the instances' wheels
  look = 1u << 8,      // the instances' look
  lines = 1u << 9,
  points = 1u << 10,
  tags = 1u << 11,
  all = (1u << 12) - 1u,
};
} // namespace mirror_dirty

// A picture made at run time (a swarm's fog under its city): RGBA8, row 0 the image's top.
struct mirror_texture {
  int width = 0, height = 0;
  std::vector<std::uint8_t> rgba; // [4 width height]
};

struct mirror_material {
  std::array<float, 3> color{0.8f, 0.8f, 0.9f};
  bool vertex_colors = false; // each vertex's own colour (the mesh's), not `color`
  float opacity = 1.0f;
  bool opaque = false; // material: { opaque: true }: drawn opaque whatever its opacity
  // Phong, as libcvc's renderer lights it (and as a PBR renderer may read it: ambient as how much
  // the node glows in its own colour, diffuse and specular as its reflectance).
  float ambient = 0.2f, diffuse = 0.8f, specular = 0.0f, specular_power = 1.0f;
  // PBR, when the document gives it.
  bool pbr = false;
  float metallic = 0.0f, roughness = 0.5f;
  std::array<float, 3> emissive{0.0f, 0.0f, 0.0f};
  float coat = 0.0f, coat_roughness = 0.0f;
  bool lit = true;           // false: flat, never shaded (a map's markers)
  bool casts_shadow = true;  // receives shadows either way
  std::string texture;       // a file (resolved) or a URI the renderer reads; "" none
  std::string shader;        // a named shader preset (terrain_bump): the renderer's own, if any
  double depth_offset = 0.0; // > 0: drawn over what is coplanar with it (a trail on its road)
  bool operator==(const mirror_material &) const = default;
};

struct mirror_mesh {
  // The triangles (or lines) in the node's frame, with their colours, normals and UVs where the
  // geometry has them.
  std::shared_ptr<const cvc::geometry> geometry;
  // Or a mesh the renderer reads itself: a file, an asset, a cvcpkg:// URI (and the file in it).
  std::string uri, subpath;
  // A picture made here, in place of material.texture (UVs from the geometry).
  std::shared_ptr<const mirror_texture> texture;
};

// A vehicle's size, as its physics has it (physics::vehicle_desc): its chassis box, its wheels.
struct mirror_vehicle_size {
  double length = 4.84, width = 2.18, height = 0.9; // the chassis box (m)
  double wheelbase = 3.3, track = 1.82, wheel_radius = 0.45;
  double axle_x = 0.0; // the axles' middle, ahead of the chassis box's centre (m)
  double base_z = 0.0; // the model's base below the instance's origin (<= 0)
};

// What every instance of an instances node looks like.
struct mirror_look {
  enum class kind : std::uint8_t {
    mesh,    // `mesh`, in each instance's frame (forward +x, up +z)
    vehicle, // `vehicle` (a model file, an asset, or a model in parts with its rig), fitted to
             // `size` as vehicle_view.h's vehicle_look_mesh_of fits it: up +z, nose +x, its base
             // at size.base_z, `size.length` long
  };
  kind k = kind::mesh;
  mirror_mesh mesh;
  vehicle_look vehicle;
  std::string name; // the look's name as the document gives it (humvee, arrow, a file)
  mirror_vehicle_size size;
};

struct mirror_instances {
  mirror_look look;
  std::size_t count = 0;
  // Each instance's frame in the node's, row-major 4x4 ([16 count]): a translation, a rotation
  // and (a swarm's agents, drawn at the swarm's vehicle length) a uniform scale.
  std::vector<double> poses;
  std::vector<float> colors;        // [3 count] each instance's colour; empty: the material's
  std::vector<float> colors2;       // [3 count] a second colour (a vehicle's trim); may be empty
  std::vector<std::uint8_t> hidden; // [count] 1: not drawn (a goal reached); empty: all shown
  std::vector<std::uint64_t> ids;   // [count] each instance's entity id (an entity layer's)
  // Each instance's wheels in its own frame, `wheels_per` of them ([count wheels_per 6]): x, y, z
  // of the wheel's centre, its steer (rad, about +z), its spin (rad, about its axle, +y) and
  // whether it touches the ground (1 or 0). Drawn at Rz(steer) Ry(spin), as vehicle_view poses a
  // model in parts' wheels.
  int wheels_per = 0;
  std::vector<double> wheels;
};

struct mirror_lines {
  std::vector<double> points;          // [3 m] in the node's frame
  std::vector<float> colors;           // [3 m] each point's
  std::vector<std::uint32_t> segments; // [2 s] pairs of points
  double width = 1.0;                  // pixels, or a tube's diameter in pixels when `tubes`
  bool tubes = false;                  // drawn as lit tubes rather than flat lines
};

struct mirror_points {
  enum class glyph : std::uint8_t {
    pentagon, // a flat pentagon `size` in radius, turned by its heading
    disc,     // a flat disc `size` in radius in a dark ring 1.3 times wider
  };
  glyph g = glyph::pentagon;
  std::vector<double> points;  // [3 m] in the node's frame
  std::vector<float> colors;   // [3 m]
  std::vector<float> headings; // [m] rad about +z; empty: none
  double size = 1.0;           // world units
};

struct mirror_node {
  mirror_id id = 0, parent = 0;
  std::string name; // the scene node's id; a part a node makes: "<id>_<part>"
  std::string type; // the scene node's type: (geometry, group, nav_swarm, swarm_layer, ...)
  mirror_kind kind = mirror_kind::group;
  std::array<double, 16> local{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; // row-major
  bool visible = true;           // its own; a hidden parent hides it too
  std::vector<std::string> tags; // its view tags (§9.1); a parent's hold for it too
  Value props; // the scene node's own options (a data node's `tint:`), for what a renderer reads
  mirror_material material;
  mirror_mesh mesh;
  mirror_instances instances;
  mirror_lines lines;
  mirror_points points;
  std::vector<mirror_id> children;
  std::uint32_t dirty = 0;
};

// A view's camera as its keys have it now (camera_rig.h): what the renderer's camera shows.
struct mirror_camera {
  std::string viewer; // main, or another viewer's name (a minimap's)
  camera_view view;
};

class SceneMirror {
public:
  SceneMirror();
  ~SceneMirror();
  SceneMirror(const SceneMirror &) = delete;
  SceneMirror &operator=(const SceneMirror &) = delete;

  // A new node under `parent` (0: a top-level node), marked added.
  mirror_id add(mirror_id parent, const std::string &name, mirror_kind kind,
                const std::string &type = std::string());
  // A node and everything under it, reported once to the next drain().
  void remove(mirror_id id);
  // Every node, and the stage and cameras (a scene cleared).
  void clear();

  const mirror_node *node(mirror_id id) const;
  // A node to change, marked dirty in `what` (mirror_dirty bits). Null when there is none.
  mirror_node *edit(mirror_id id, std::uint32_t what);
  // The first node by its name, in the order they were added; 0 none.
  mirror_id find(const std::string &name) const;
  const std::vector<mirror_id> &roots() const;
  std::size_t size() const;

  // The setters each mark what they change, and only when it changed.
  void set_local(mirror_id id, const std::array<double, 16> &m);
  void set_visible(mirror_id id, bool on);
  void set_material(mirror_id id, const mirror_material &m);
  void set_tags(mirror_id id, const std::vector<std::string> &tags);

  // A node's frame in the world (its ancestors' locals times its own), row-major.
  std::array<double, 16> world(mirror_id id) const;
  // Shown: it and every ancestor visible.
  bool shown(mirror_id id) const;
  // The bounds of every shown mesh, line and instance origin {min x, y, z, max x, y, z}; false when
  // there is nothing.
  bool bounds(double out[6]) const;

  // The scene's stage: its lights, background, environment, shadows, clock and cameras (a Scene
  // with no nodes), as realized. A renderer reads it on the stage() call that follows.
  void set_stage(const Scene &scene);
  const Scene &stage() const;
  // A view's camera now.
  void set_camera(const std::string &viewer, const camera_view &view);
  const std::map<std::string, camera_view> &cameras() const;

  // What a renderer gets from drain(), each change once, on the owner's thread.
  struct visitor {
    virtual ~visitor() = default;
    virtual void stage(const Scene &scene) { (void)scene; }
    // A node gone, with everything under it (each child reported before its parent).
    virtual void removed(mirror_id id, const std::string &name) {
      (void)id;
      (void)name;
    }
    // A node added or changed: `what` the mirror_dirty bits (added: all of it). Parents first.
    virtual void changed(const mirror_node &n, std::uint32_t what) {
      (void)n;
      (void)what;
    }
    virtual void camera(const mirror_camera &c) { (void)c; }
  };
  // Hand `v` what changed since the last drain, and clear it: the stage, removals, then the nodes
  // that changed (parents before children), then the cameras that moved.
  void drain(visitor &v);
  // Bumps on every change; a renderer that drains each frame needs it only to skip a frame.
  std::uint64_t revision() const;

  // Counts, for a test or a readout.
  struct stats {
    std::size_t nodes = 0, groups = 0, meshes = 0, instance_nodes = 0, lines = 0, points = 0;
    std::size_t instances = 0, triangles = 0, line_segments = 0, markers = 0;
  };
  stats count() const;
  // Every node, parents before children.
  void for_each(const std::function<void(const mirror_node &)> &fn) const;

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

// Row-major 4x4 helpers the realizers share.
std::array<double, 16> mirror_identity();
std::array<double, 16> mirror_multiply(const std::array<double, 16> &a,
                                       const std::array<double, 16> &b);
// A scene node's transform: (§9.2) position + Rz Ry Rx (degrees) S.
std::array<double, 16> mirror_trs(const float position[3], const float rotation_deg[3],
                                  const float scale[3]);
// T(x, y, z) Rz(heading) S(scale).
std::array<double, 16> mirror_yaw_pose(double x, double y, double z, double heading,
                                       double scale = 1.0);
// T(position) R(quaternion w, x, y, z).
std::array<double, 16> mirror_quat_pose(const std::array<double, 3> &position,
                                        const std::array<double, 4> &wxyz);
// A scene node's material: as libcvc's renderer reads it.
mirror_material mirror_material_of(const SceneNode &n);

} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_SCENE_MIRROR_H__
