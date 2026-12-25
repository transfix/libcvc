/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The geometry a scene node's `source:` declares, built from data alone: the plane, box and sphere
// primitives, a procedural heightfield (the world's own cvc::height_field), or a mesh file / URI
// with its `fit:` applied. No renderer: a headless host builds a scene's physics bodies from these
// (scene_world.h), and cvcGL draws the same meshes, so a body and the mesh a window shows are one
// surface.

#ifndef __CVC_ARIADNE_SCENE_GEOMETRY_H__
#define __CVC_ARIADNE_SCENE_GEOMETRY_H__

#include <cvc/ariadne/uri.h> // ResolvedFile
#include <cvc/geometry/geometry.h>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cvc {

struct contour_read_params;
struct contour_stack;
class height_field;
class image;
struct model;
class volume;

namespace mol {
struct molecule;
}

namespace ariadne {

struct Scene;
struct SceneNode;
struct SceneHeightfield;
struct ScopePrincipal;

// A flat quad over [-size/2, size/2]^2 at z = 0 with up normals: `source: { plane: { size } }`.
cvc::geometry make_plane_geometry(float size);
// A box centred on the origin with edge lengths `size`, a normal per face: `source: { box }`.
cvc::geometry make_box_geometry(const float size[3]);
// A UV sphere about the origin: `source: { sphere: { radius } }`.
cvc::geometry make_sphere_geometry(float radius);

// A procedural heightfield (`source: { heightfield: {...} }`): a res x res grid over
// [-size/2, size/2]^2 displaced in z by its generator's terrain (`dem_path`: a resolved file for a
// `file` generator) and its dome / wave layers, with UVs and band colours on the mesh. The
// generator is the app's (cvc::world::register_terrain_generator). Throws cvc::geometry_error for
// a size that is not > 0, std::invalid_argument for an unknown generator.
std::shared_ptr<cvc::height_field> make_height_field(cvc::app &app, const SceneHeightfield &hf,
                                                     const std::string &dem_path = std::string());
// SH17d-6d the same for the dem generator from its DEM's samples (dem_from_bytes' volume, named
// `name` in errors) in place of its file: the built-in dem generator's ground
// (cvc::world::dem_terrain), as a sandbox process read it. Throws std::runtime_error for another
// generator or a volume that is not such samples.
std::shared_ptr<cvc::height_field> make_height_field(cvc::app &app, const SceneHeightfield &hf,
                                                     const cvc::volume &dem,
                                                     const std::string &name);

// `fit:` -- stand a mesh on the ground: turn the dataset's up axis (`x`, `y` or `z`) to +z, a half
// turn about x when `flip`, centre it in XY, sit its base on z = 0 and scale its tallest extent to
// `height`. Returns a fresh geometry (points, normals, colours, tris).
cvc::geometry fit_to_ground(const cvc::geometry &raw, char up, bool flip, float height);
// That placement as numbers: the turn to +z, then each point p made (p - (cx, cy, z0)) * scale.
struct SceneFit {
  char up = 'z';
  bool flip = false;
  double cx = 0.0, cy = 0.0, z0 = 0.0, scale = 1.0;
};
// The placement fit_to_ground gives `raw`.
SceneFit scene_fit(const cvc::geometry &raw, char up, bool flip, float height);
// `points` (and `normals`) placed by `fit`, flattened x, y, z (normals turned only).
void apply_scene_fit(const SceneFit &fit, const cvc::geometry::points_t &points,
                     const cvc::geometry::normals_t &normals, std::vector<double> &xyz,
                     std::vector<double> &normal_xyz);
// That rotation alone: points and normals turned, everything else copied.
cvc::geometry turn_up(const cvc::geometry &raw, char up, bool flip);
void turn_up_point(char up, bool flip, const double in[3], double out[3]);
// A node's `fit: { up }` as one of 'x', 'y', 'z' (SceneNode::fit_up_y wins: it is the `y` case).
char fit_up_axis(const SceneNode &node);

// A file a node's keys name (its `source:` file, the mesh of an `sdf` source, a `material:`
// texture) resolved as ARIADNE_SPEC.md 9.3 says: a relative path against `base_dir`, the directory
// of the document that declared the node (SceneNode::base_dir); when no file is there, against the
// working directory. Another scheme resolves as resolve_to_file does. Keep the result alive for the
// whole read (it may own a temp file). `sandboxed` (a sandboxed document's node,
// SceneNode::sandbox, docs/roadmap/ARIADNE_SHELL.md 4.12): against `base_dir` only, never the
// working directory, whose files the sandbox never checked.
ResolvedFile resolve_node_file(cvc::app &app, const std::string &uri, const std::string &base_dir,
                               bool sandboxed = false);

// cvcpkg://ORG/NAME[@VERSION]/PATH (ARIADNE.md 5.4, Files in packages): a file in a cvcpkg data
// package, fetched through the data store as a data: entry's package is (its registry, its sha256
// checked, its archive cached by that hash). `package` is cvcpkg://ORG/NAME[@VERSION], `path` the
// file's path in the archive. False for any other uri.
bool scene_package_ref(const std::string &uri, std::string &package, std::string &path);
// Where a node's cvcpkg:// file's package stands, its fetch started if it never was: in (or not a
// cvcpkg:// uri), still being fetched, or failed (`error` says why). A failed package stays failed
// for the run: it is not fetched again until DataStore::reload.
enum class ScenePackageState { in, fetching, failed };
ScenePackageState scene_package_state(cvc::app &app, const std::string &uri,
                                      std::string *error = nullptr);
// Whether a node's cvcpkg:// file can be read now (in, or failed). True for any other uri.
bool scene_package_ready(cvc::app &app, const std::string &uri);
// The file, written once under the data cache by the package's hash: `wait` waits for the package
// (natively; a browser's frame cannot), else a package still being fetched is an error that says
// so. resolve_node_file calls it for a cvcpkg:// uri.
ResolvedFile scene_package_file(cvc::app &app, const std::string &uri, bool wait);

// The mesh a node's `source:` declares (a heightfield, a primitive, or a file / URI read and
// fitted), and for a heightfield its grid in `field` (left empty otherwise). A file is read with
// ctx's geometry handlers. Warns, naming the node, and returns false when there is no usable
// source.
bool read_scene_node_geometry(cvc::app &ctx, const SceneNode &node, cvc::geometry &geom,
                              std::shared_ptr<const cvc::height_field> &field,
                              std::vector<std::string> *warnings);

// A mesh file as a scene node reads it: with ctx's geometry handlers, or, for a sandboxed
// document's node (`untrusted`: SceneNode::sandbox, docs/roadmap/ARIADNE_SHELL.md 4.12), as a
// stranger's model where its format reads from memory (.glb): from its bytes, no texture file read
// beside it or elsewhere, an embedded one only as PNG or JPEG (model_read_options::untrusted).
// read_scene_node_geometry and a custom node's sources (cvcGL's mesh_lab) read through it. Throws
// what the reader throws.
cvc::geometry read_scene_mesh_file(cvc::app &ctx, const std::string &path, bool untrusted);

// The model a node's `source:` file / URI holds (ctx's model handlers), its node tree, clips, skins
// and morph targets with it: what read_scene_node_geometry draws as model::merged(), fitted. Warns,
// naming the node, and returns false for a node with no file or one no handler reads.
bool read_scene_node_model(cvc::app &ctx, const SceneNode &node, cvc::model &model,
                           std::vector<std::string> *warnings);

// SH17d-6 (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6) the files a scene node's keys name, parsed in
// the sandbox process of the mount whose application declared it, when that application runs in
// one. The shell resolves and fetches each file as it would to read it (resolve_node_file, with the
// sandbox's checks), and the process parses it with the same readers. What comes back is checked
// whole before the shell builds anything from it.
//
// What a node asks of its process: the file `key` names (its `source:` file, its `sdf:` mesh or its
// `material:` texture), decoded `as` a mesh (a model merged, as read_scene_mesh_file reads it), a
// volume or a picture.
//
// SH17d-6c: or "molecule_surface", a molecule file's surface (molecule_surface_from_bytes) as a
// mesh, made with `params` (molecule_surface_params_json): mesh_lab's molecule source.
//
// SH17d-6d: or "model", the node's model for its clips (scene_model_from_bytes), or "dem", a
// heightfield's DEM (`key` "heightfield") as its samples (dem_from_bytes): a volume.
//
// Or "contour_stack", contour_lab's contours (read_scene_source_contours), read with `params`
// (contour_read_params_json) from the file and the files its format reads beside it (`beside`).
struct SceneSourceAsk {
  std::string node; // the node's id
  std::string key;  // "source", "sdf", "texture" or "heightfield"
  // "mesh", "volume", "picture", "molecule_surface", "model", "dem" or "contour_stack"
  std::string as;
  std::string uri;                          // as the node wrote it
  std::string name;                         // the file's name, which picks its reader
  std::shared_ptr<const std::string> bytes; // the file, as the shell fetched it
  std::string sandbox;                      // its document's principal; "" for a trusted one
  // molecule_surface's or contour_stack's, as JSON; "" for the others
  std::string params;
  // contour_stack's: each file read beside it, by name, as the shell fetched it (a Reconstruct
  // series' section files); none for the others
  std::vector<std::pair<std::string, std::shared_ptr<const std::string>>> beside;
};
// What it decoded to: the one it was asked for.
struct SceneSourceDecoded {
  std::shared_ptr<const cvc::geometry> mesh;          // a mesh or a molecule_surface
  std::shared_ptr<const cvc::volume> volume;          // a volume or a dem
  std::shared_ptr<const cvc::image> picture;          // a picture
  std::shared_ptr<const cvc::model> model;            // a model
  std::shared_ptr<const cvc::contour_stack> contours; // a contour_stack
};
// A scope's route: on the caller's thread (it may block); throws std::runtime_error saying why
// there is no answer (its process stopped, the reader's own error, what was refused of its reply).
using SceneSourceRoute =
    std::function<SceneSourceDecoded(cvc::app &app, const SceneSourceAsk &ask)>;
// The nodes stamped with `scope` (SceneNode::process) have their files parsed through `route`. The
// Runtime sets one as a mount's process starts, beside the data store's and the image cache's; an
// empty route forgets it. A node whose scope has no route fails ("its sandbox process is not
// running"): it is never read here instead. Thread-safe, per app.
void set_scene_source_route(cvc::app &app, const std::string &scope, SceneSourceRoute route);
// Every node of `scene` (and each one's children) stamped with `scope` (SceneNode::process): what
// AppRuntime does to a mount's scene before it is realized, when the mount's application runs in a
// process of its own.
void stamp_scene_process(Scene &scene, const std::string &scope);

// The object behind the file `f` that node `n`'s `key` names (`uri` as written, `f` resolved from
// it and alive while this runs). A node with no process: read here, as the scene readers read it
// (read_scene_mesh_file; cvc::volume's readers; read_image). Otherwise the file's bytes go to its
// scope's route; a built-in mesh (sandbox_builtin_mesh: stanford.bunny), which has no file, is made
// here either way. Throws what the reader throws, or the route's reason.
cvc::geometry read_scene_source_mesh(cvc::app &app, const SceneNode &n, const std::string &key,
                                     const std::string &uri, const ResolvedFile &f);
cvc::volume read_scene_source_volume(cvc::app &app, const SceneNode &n, const std::string &key,
                                     const std::string &uri, const ResolvedFile &f);
cvc::image read_scene_source_picture(cvc::app &app, const SceneNode &n, const std::string &key,
                                     const std::string &uri, const ResolvedFile &f);

// SH17d-6c who asks for a file, where no SceneNode is at hand: mesh_lab's, fe_lab's and
// contour_lab's source.* keys, which their programs may rewrite after the node is built. The
// node's id, its scope (SceneNode::process: "" reads here) and its document's principal
// (SceneNode::sandbox).
struct SceneSourceOrigin {
  std::string node;
  std::string process;
  std::shared_ptr<const ScopePrincipal> sandbox;
};
SceneSourceOrigin scene_source_origin(const SceneNode &n);
// As read_scene_source_mesh and _volume, for an origin.
cvc::geometry read_scene_source_mesh(cvc::app &app, const SceneSourceOrigin &o,
                                     const std::string &key, const std::string &uri,
                                     const ResolvedFile &f);
cvc::volume read_scene_source_volume(cvc::app &app, const SceneSourceOrigin &o,
                                     const std::string &key, const std::string &uri,
                                     const ResolvedFile &f);

// A molecule's surface as mesh_lab makes it: the isosurface at `isovalue` of its blur map
// (cvc::mol::blur, TexMol's GOABlur) with this blobbiness and grid spacing, of its heavy atoms
// unless `hydrogens`. The defaults are TexMol's: near the van der Waals surface.
struct MoleculeSurfaceParams {
  double blobbiness = -2.3442;
  double resolution = 1.0;
  double isovalue = 1.0;
  bool hydrogens = false;
};
// As JSON ({"blobbiness": ..., "resolution": ..., "isovalue": ..., "hydrogens": true|false}), and
// back: a key not given keeps its default. Throws std::runtime_error for text that is not such an
// object, a key given that is not what it names, or a resolution that is not positive.
std::string molecule_surface_params_json(const MoleculeSurfaceParams &p);
MoleculeSurfaceParams molecule_surface_params_from_json(const std::string &json);
// m's surface (its atoms as read: hydrogens are dropped as the file is read). Throws
// std::runtime_error when it is empty (saying where the density peaks), and on a build without
// CVC_ENABLE_MESHER.
cvc::geometry molecule_blur_surface(cvc::app &app, const cvc::mol::molecule &m,
                                    const MoleculeSurfaceParams &p);
// The surface of the molecule file `name` holds (`bytes`): a .pdb, .ent, .pdb1, .cif, .mmcif, .pqr
// or .xyzr read from memory. Any other name is refused: a sandbox process reads no other molecule.
cvc::geometry molecule_surface_from_bytes(cvc::app &app, const std::string &name,
                                          const std::string &bytes, const MoleculeSurfaceParams &p);
// The surface of the molecule file `f` that origin `o`'s `key` names: read here with app's molecule
// handlers (cvc::mol::read_molecule) when o has no process, else made in o's process
// ("molecule_surface"). Throws as read_scene_source_mesh does.
cvc::geometry read_scene_source_molecule(cvc::app &app, const SceneSourceOrigin &o,
                                         const std::string &key, const std::string &uri,
                                         const ResolvedFile &f, const MoleculeSurfaceParams &p);

// SH17d-6d a node's model, for its clips, and a heightfield's DEM, from its process.
//
// The model the file `name` holds (`bytes`), as a node's clips read it: a format that reads from
// memory (.glb) read so (`untrusted`: a sandboxed document's, model_read_options::untrusted), any
// other format a mesh reader reads from memory (.off) as one mesh. Any other name is refused.
cvc::model scene_model_from_bytes(cvc::app &app, const std::string &name, const std::string &bytes,
                                  bool untrusted);
// The model behind the file `f` that origin `o`'s `key` names: read here as read_scene_node_model
// reads it when o has no process (or names a built-in mesh), else read in o's process ("model")
// and checked whole (cvc.model.v1: every index, one node tree, what it draws). Its pictures do not
// cross: the node draws read_scene_source_mesh's mesh and is posed with this.
cvc::model read_scene_source_model(cvc::app &app, const SceneSourceOrigin &o,
                                   const std::string &key, const std::string &uri,
                                   const ResolvedFile &f);
// A DEM's samples, the 2-D .npy `name` holds (`bytes`; cvc::world::read_npy_bytes), as a
// one-slice float volume: cols x rows x 1, x a column, y a row, row 0 first. Throws
// std::runtime_error for bytes that are not such a .npy, a grid under 2 x 2, or a sample that is
// not finite.
cvc::volume dem_from_bytes(cvc::app &app, const std::string &name, const std::string &bytes);
// The DEM behind the file `f` (a heightfield's `file:`): read here when o has no process, else
// read in o's process ("dem") and checked whole.
cvc::volume read_scene_source_dem(cvc::app &app, const SceneSourceOrigin &o, const std::string &key,
                                  const std::string &uri, const ResolvedFile &f);
// The samples of a DEM read so (dem_from_bytes's volume), as cvc::world::read_npy returns them:
// rows x cols, row 0 first. Throws std::runtime_error for a volume that is no such grid of floats.
std::vector<float> dem_samples(const cvc::volume &dem, int &rows, int &cols);

// contour_lab's contours, from its process.
//
// Read params as JSON (each field's name and its value as text, param_get_text), and back: a field
// not given keeps its default. Throws std::runtime_error for text that is not such an object, an
// unknown field, or params that are not valid (params_validate).
std::string contour_read_params_json(const cvc::contour_read_params &p);
cvc::contour_read_params contour_read_params_from_json(const std::string &json);
// The contours in the file `f` that origin `o`'s `key` names (`uri` as written), read with `p`:
// here with app's contour handlers (cvc::read_contours) when o has no process, else read in o's
// process ("contour_stack") from its bytes and those of the files its format reads beside it
// (cvc::contour_files_beside, each in its directory, as `f` is), and checked whole
// (cvc.contours.v1). A cvcpkg:// file's other files (a Reconstruct series' sections, here a Tiling
// configuration's slices too) are its package's, not those beside its copy in the data cache.
// Throws as read_scene_source_mesh does.
cvc::contour_stack read_scene_source_contours(cvc::app &app, const SceneSourceOrigin &o,
                                              const std::string &key, const std::string &uri,
                                              const ResolvedFile &f,
                                              const cvc::contour_read_params &p);

// A node's local transform (`transform: { position, rotation, scale }`) as a row-major 4x4:
// T * Rz * Ry * Rx * S, so a point is scaled along the node's own axes, turned (degrees, about the
// parent's x, then y, then z), then moved, as the scene graph's setRotation and setScale make it.
// Identity without a transform.
void scene_node_local_matrix(const SceneNode &node, double out[16]);

// a * b, row-major 4x4.
void multiply_matrix4(const double a[16], const double b[16], double out[16]);

} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_SCENE_GEOMETRY_H__
