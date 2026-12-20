/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_HUMANOID_SKIN_H__
#define __CVC_ARIADNE_HUMANOID_SKIN_H__

#include <cstdint>
#include <cvc/ariadne/humanoid_pose.h>
#include <cvc/physics/types.h>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

// ----------------
// A humanoid avatar's skin (humanoid@1, ARIADNE_WORLDS.md section 18.12)
// ----------------
// A character drawn over a humanoid's bodies in place of its boxes: a mesh whose every vertex is
// carried by one or more of the skeleton's bodies, weighted (linear blend skinning). It comes in
// MuJoCo's SKN file, which cy-pca/mujoco-characters writes (`mjchar skin`: a rigged character,
// a Meshy export or its test rig, bound to the G1), and MuJoCo itself loads as the same skin
// (MJCF <skin file=...>). Nothing here needs MuJoCo: a client poses it from the joint block, with
// the skeleton's kinematics (cvc::physics::g1_body_poses), as it poses the boxes.
//
// SKN, little-endian: int32 vertex, texcoord, face and bone counts; float32 vertices (3 each),
// texcoords (2 each); int32 faces (3 vertex indices each); then each bone's body name (40 bytes,
// NUL padded), float32 bind position (3) and rotation (4, w x y z), int32 vertex count, int32
// vertex indices and float32 weights. The vertices are the character at its bind pose, and each
// bone's bind pose is its body's pose there, in one frame (the world the robot stood in).
struct humanoid_skin {
  struct bone {
    std::string body; // the skeleton's body ("pelvis", "left_knee_link", ...)
    cvc::physics::vec3 bind_position;
    cvc::physics::quat bind_rotation;
    std::vector<std::int32_t> vertices;
    std::vector<float> weights;
  };
  std::vector<float> vertices;     // 3 a vertex: at the bind pose
  std::vector<float> texcoords;    // 2 a vertex (u, v from the image's top), or none
  std::vector<std::int32_t> faces; // 3 vertex indices a triangle
  std::vector<bone> bones;
  std::size_t vertex_count() const { return vertices.size() / 3; }
};

// BYTES as an SKN file, each vertex's weights scaled to sum to 1 (as MuJoCo loads a skin). False,
// with WHY, for anything that is not one: a short or long file, a count out of range, a face or a
// bone's vertex index past the vertices, a number that is not finite, a bind rotation of no
// length, a vertex no bone carries. OUT is untouched then.
bool read_skn(const std::string &bytes, humanoid_skin &out, std::string &why);
// The file at PATH, read as read_skn.
bool load_skn(const std::string &path, humanoid_skin &out, std::string &why);
// SKIN as an SKN file's bytes (read_skn's inverse, to float precision). A body name of 40 bytes or
// more throws std::invalid_argument.
std::string encode_skn(const humanoid_skin &skin);

// Where this host's copy of the skin NAME is (an archetype's `skin:`, a file name such as
// "unitree_g1_mannequin.skn"; ".skn" is added to a name without an extension; a skin's texture,
// "mannequin_basecolor.png", is found the same way): NAME itself when it is a file; else in
// CVC_AVATAR_SKINS (a folder: a page sets it to where its document's files land); else in
// share/mujoco-characters/skins of the prefixes in CVC_PREFIX, CVCPKG_PREFIX and CONDA_PREFIX, then
// of the folder above this program's. Empty when none has it: the avatar is drawn as its boxes.
std::string find_avatar_skin(const std::string &name);

// SKIN posed on POSE standing on FEET (its pelvis at FEET + pose.pelvis): each vertex where its
// bones carry it, the weighted sum over them of the bone's motion from its bind pose
// (R (R_bind^-1 (v - p_bind)) + p, R and p the body's pose now), as MuJoCo's own skinning is;
// and each vertex's normal, the unit sum of its triangles' area-weighted normals. XYZ and NORMALS
// get 3 numbers a vertex. False (both untouched) for a skeleton this build does not know, the
// wrong number of joints, or a bone on a body the skeleton has not (WHY says which).
bool pose_humanoid_skin(const humanoid_skin &skin, const humanoid_pose &pose,
                        const cvc::physics::vec3 &feet, std::vector<double> &xyz,
                        std::vector<double> &normals, std::string *why = nullptr);

} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_HUMANOID_SKIN_H__
