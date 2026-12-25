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

// world_models.h — a generated world's theme models (cvc::world::generated_world::models), drawn.
//
// Each model asset (cvc/world/model_assets.h) is read once into a LOD ladder in the world frame:
// rung k is the asset's LOD k glb (read with the app's model handlers, merged, turned from glTF's
// +Y up to the world's +Z up by model_to_world) with its base-colour texture, and its switch error
// the asset's world_error_m. A world's copies of an asset are one model_batch: each copy chooses
// its own rung from its distance, as a LodGraphicsNode would, so only the copies near the camera
// draw at full resolution; and the copies at a rung are drawn together, as one mesh of them posed,
// so a town of fifty models is a draw per asset and rung in use, not fifty (each its own draw, and
// in the shadows' too, they held a browser's frame to 30 fps).

#ifndef CVC_GL_ARIADNE_WORLD_MODELS_H
#define CVC_GL_ARIADNE_WORLD_MODELS_H

#include <cvc/geometry/geometry.h>
#include <cvc/image/image.h>
#include <cvc/lod/pyramid.h>
#include <cvc/world/generated_world.h>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace lod {
struct view_params;
}
namespace gl {
class GeometryNode;
class GraphicsNode;
namespace ariadne {

// One asset, ready to draw.
struct model_mesh {
  std::string name;
  cvc::lod::mesh_pyramid pyr;       // rungs in the world frame, world_error_m from the asset
  std::vector<cvc::image> textures; // per rung: its base colour (empty: none)
};

// A mesh in glTF's frame (+Y up, front +Z) turned into the world's (+Z up, front +Y), points and
// normals (cvc::world::model_to_world).
cvc::geometry model_frame_to_world(cvc::geometry g);

// The asset's ladder, read from its files: its own directory, else the app's catalog's entry of
// its name (a world read from a bundle knows its assets by name). Cached on the app by file: every
// world of the app that draws the asset shares one. A rung whose file cannot be read ends the
// ladder there; null (and `error` set) when LOD 0 cannot be read. Thread-safe: a world's job reads
// its models off the frame thread.
std::shared_ptr<model_mesh> load_model_mesh(cvc::app &app, const cvc::world::model_asset &asset,
                                            std::string *error = nullptr);

// The row-major 4x4 transform of an instance: scale, yaw about +Z, then translate.
void model_instance_matrix(const cvc::world::generated_world::model_instance &m, double out[16]);

// A world's copies of one asset, drawn: a group under its parent holding a GeometryNode per rung
// in use (<name>_lod<k>), each the copies whose choice is that rung, posed by their transforms and
// merged into one mesh with the rung's texture. Each copy chooses its rung as a LodGraphicsNode
// posed by its transform would (its rungs' errors scaled with it, the same hysteresis); a rung's
// mesh is made again only when a copy comes to it or leaves it. Frame thread.
class model_batch {
public:
  // The group <name> under `parent`, hidden, holding nothing yet. `soft` is the world's look.
  model_batch(GraphicsNode &parent, const std::string &name, std::shared_ptr<model_mesh> mesh,
              bool soft);
  ~model_batch();
  model_batch(const model_batch &) = delete;
  model_batch &operator=(const model_batch &) = delete;

  // A copy, at rung 0 until it first chooses (select).
  void add(const cvc::world::generated_world::model_instance &m);
  // Each copy's rung for `view`, then the rungs whose copies changed made again (settle). Returns
  // how many copies changed rung.
  int select(const cvc::lod::view_params &view);
  // The rungs whose copies changed made again: drawn as they are now (rung 0 for a copy that has
  // not chosen yet). Returns how many rung meshes were made or removed.
  int settle();

  // Its group (null once the scene let it go): what is shown, hidden and retired.
  std::shared_ptr<GraphicsNode> group() const;
  const std::string &name() const { return _name; }
  std::size_t size() const { return _copies.size(); }
  // Copy i's rung: its last choice, 0 before one.
  int rung_of(std::size_t i) const;
  // Rung k's node, null while no copy draws at it.
  std::shared_ptr<GeometryNode> rung_node(int k) const;
  const model_mesh &mesh() const { return *_mesh; }

private:
  struct copy {
    double matrix[16];          // row-major: the instance's transform (model_instance_matrix)
    std::vector<double> errors; // the asset's rungs' errors, scaled with the copy
    int current = -1;           // its choice (-1: none yet, drawn at rung 0)
  };
  void make_rung(int k);

  std::weak_ptr<GraphicsNode> _group;
  std::string _name;
  std::shared_ptr<model_mesh> _mesh;
  bool _soft = true;
  double _box[6] = {0, 0, 0, 0, 0, 0}; // rung 0's extent, xmin xmax ymin ymax zmin zmax
  std::vector<copy> _copies;
  std::vector<std::weak_ptr<GeometryNode>> _rungs; // per rung: its node, while copies draw at it
  std::vector<char> _dirty;                        // per rung: its copies changed
};

} // namespace ariadne
} // namespace gl
} // namespace cvc

#endif // CVC_GL_ARIADNE_WORLD_MODELS_H
