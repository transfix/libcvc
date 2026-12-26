/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Where a node that works in metres draws in its scene (the water and the cloud_sky,
// docs/ARIADNE.md): the node's own frame and units, and an anchor that keeps its patch under the
// camera.
//
//   - node: sea
//     type: water
//     metres_per_unit: 6378137      # one of the node's units is this many metres; default 1
//     anchor: tangent               # none (default), camera or tangent
//     radii: [1, 1, 0.99664719]     # tangent: the body's ellipsoid, in the node's units
//     anchor_step: 500              # m the camera's sub-point goes before the anchor follows it
//
// The water's waves and the clouds are worked out in metres on a flat plane, Z up: the waves'
// tiles, the clouds' cells, the wind, the fog and every distance the two read. NodeFrame says
// where that plane is:
//   - the node's transform (position, rotation, scale, and its parents'), as on any node;
//   - metres_per_unit, the metres in one of the node's units;
//   - the anchor: none (the plane is the node's z = 0 about its origin), camera (its origin
//     follows the camera's foot on that plane, anchor_step metres at a time, so the patch stays
//     under the camera and its coordinates stay small for float precision), or tangent (the
//     node's origin is a body's centre and radii its ellipsoid: the plane is the one tangent to it
//     at the camera's sub-point, x east and y north of the body's +z pole).
// The node's meshes go under `frame`, a child of the node's group whose transform is the anchor's
// place and turn and 1 / metres_per_unit, so they are in the plane's metres. The camera, the sun
// and the view are brought into those metres (point, dir, view_to_local) each frame (update).
// `pattern` is the plane's own coordinate at the frame's origin, in metres: a pattern drawn on the
// plane (the waves' tiles, the clouds' cells, their noise) is offset by it, so it stays where it
// was as the anchor moves (in tangent mode along the camera's ground track, the plane's east and
// north carried from each anchor to the next).

#ifndef CVC_GL_ARIADNE_NODE_FRAME_H
#define CVC_GL_ARIADNE_NODE_FRAME_H

#include <array>
#include <memory>
#include <string>
#include <vector>
#include <vtkMatrix4x4.h>
#include <vtkNew.h>

class vtkRenderer;

namespace cvc {
namespace ariadne {
struct SceneNode;
}
namespace gl {
class GraphicsNode;
class SceneGraph;
namespace ariadne {

struct NodeFrame {
  enum class Anchor { none, camera, tangent };
  // the props (read)
  double mpu = 1.0; // metres_per_unit
  Anchor anchor = Anchor::none;
  std::array<double, 3> radii{1.0, 1.0, 1.0}; // tangent: the body's semi-axes, node units
  double step_m = 500.0;                      // anchor_step
  // the graph (build): the node's group, which takes its transform, and the frame under it
  std::weak_ptr<GraphicsNode> node, frame;
  // The anchor: the frame's origin in the node's units and its axes there (the node's own but in
  // tangent mode); the plane's coordinate at it (metres, unwrapped); whether it is placed; how
  // many times it has moved.
  double origin[3] = {0.0, 0.0, 0.0};
  double ex[3] = {1.0, 0.0, 0.0}, ey[3] = {0.0, 1.0, 0.0}, ez[3] = {0.0, 0.0, 1.0};
  double pattern[2] = {0.0, 0.0};
  bool placed = false;
  long moves = 0;
  // In tangent mode the body's surface near the anchor, in the frame's metres: it lies
  // bend(x, y) = bend[0] x^2 + bend[1] y^2 + bend[2] x y below the plane (its second fundamental
  // form: bend[0] = k_east / 2, bend[1] = k_north / 2, bend[2] = the east-north twist; a WGS 84
  // spheroid's 1 / 2N, 1 / 2M and 0), its normal (dbend/dx, dbend/dy, 1). To second order in the
  // distance from the anchor, which is under a millimetre within 40 km of it on the earth and keeps
  // float precision where the ellipsoid's own equation, at 6378 km, cannot. 0 elsewhere: flat.
  double bend[3] = {0.0, 0.0, 0.0};
  // After update(): the frame's metres -> the world, and back.
  vtkNew<vtkMatrix4x4> toWorld, toLocal;

  // metres_per_unit:, anchor:, radii: and anchor_step: from the node (a warning for a value it
  // cannot use, which keeps its default). `type` names the node's type in the warnings.
  void read(const cvc::ariadne::SceneNode &n, const std::string &type,
            std::vector<std::string> *warnings);
  // The node's group under `parent` (at the top of sg without one) named `id`, and the frame
  // under it, placed at the anchor's start. Returns the group.
  std::shared_ptr<GraphicsNode> build(SceneGraph &sg, GraphicsNode *parent, const std::string &id);
  // This frame's matrices, the anchor moved first when the renderer's camera has gone past
  // anchor_step from it. Without a renderer (or a camera) the anchor stays. True when the frame
  // moved in the world since the last call (a new anchor, or the node's own transform changed).
  bool update(vtkRenderer *ren);
  // The camera's eye and focal point in the frame's metres (false without a camera).
  bool camera(vtkRenderer *ren, double eye[3], double focal[3]) const;
  // A world point into the frame's metres; a world direction into them, made unit length; one of
  // the frame's directions into view coordinates, unit length.
  void point(const double w[3], double l[3]) const;
  void dir(const double w[3], double l[3]) const;
  void dir_to_view(vtkRenderer *ren, const double l[3], double v[3]) const;
  // View coordinates -> the frame's metres (the receivers' cloudVCWC), row-major.
  void view_to_local(vtkRenderer *ren, double m[16]) const;
  // True when the frame's axes are the world's (no turn, no mirror; any scale or move): the node
  // is drawn as it was before frames, so a world azimuth is the frame's.
  bool plain() const;
  // True when the frame is the world itself in metres: plain, unmoved and unscaled, no anchor.
  bool world_metres() const;
  // World units in one of the frame's metres (the cube root of its scale's determinant).
  double world_per_metre() const;
};

// v wrapped into [0, period), and into [-period / 2, period / 2) (period > 0).
double frame_wrap(double v, double period);
double frame_wrap_centred(double v, double period);

// The renderer's first switched-on directional scene light, as the unit direction toward it in
// world coordinates; false (and `d` untouched) without one.
bool scene_sun(vtkRenderer *ren, double d[3]);

} // namespace ariadne
} // namespace gl
} // namespace cvc

#endif // CVC_GL_ARIADNE_NODE_FRAME_H
