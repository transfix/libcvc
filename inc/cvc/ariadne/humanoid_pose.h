/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_HUMANOID_POSE_H__
#define __CVC_ARIADNE_HUMANOID_POSE_H__

#include <cstdint>
#include <cvc/physics/types.h>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

// ----------------
// A humanoid avatar's joint block (humanoid@1, ARIADNE_WORLDS.md section 18.12)
// ----------------
// What a client needs, beside the avatar's root in the pose stream (its feet: the box's), to draw
// a humanoid's body: its pelvis's pose and its joints' angles, tagged with the skeleton they are
// of. Clients do the forward kinematics. The relay sends it in the pose stream itself, as an
// optional block in the participant's entries (pose_entry::joints, pose_stream.h), at most about
// 30 times a second to each viewer; a reader that does not know the block reads the root as
// before.
//
// The block is bytes: the skeleton's name's length (one byte) and its name, then little-endian
// int16s: the pelvis's offset from the feet in millimetres (x, y, z, world axes), its rotation's
// components times 32767 (w, x, y, z), then each joint's angle over its range, -32767 at its low
// end and 32767 at its high one (about 9e-5 rad a step for the G1's widest joint). 75 bytes for
// the G1. It carries no tick: it is at its snapshot's (pose_snapshot::server_tick).

struct humanoid_pose {
  std::string skeleton = "g1"; // "g1": the Menagerie's G1, 29 joints in g1_joint_name's order
  std::uint64_t tick = 0;      // the holon's tick it was taken at
  cvc::physics::vec3 pelvis;   // the pelvis's position less the feet's, world axes (m)
  cvc::physics::quat pelvis_rotation; // world
  std::vector<double> joints;         // rad
};

// The skeletons this build knows: "g1". Its joint count, and joint i's range (rad); 0 joints for
// an unknown skeleton.
int humanoid_joint_count(const std::string &skeleton);
bool humanoid_joint_range(const std::string &skeleton, int i, double &lo, double &hi);

// The block. Encoding clamps an angle to its joint's range and an offset to +-32.767 m; it throws
// std::invalid_argument for an unknown skeleton or the wrong number of joints. Decoding leaves
// OUT's tick as it was, and returns false (OUT untouched) for anything that is not a block of a
// skeleton this build knows.
std::string encode_humanoid_pose(const humanoid_pose &pose);
bool decode_humanoid_pose(const std::string &bytes, humanoid_pose &out);

// A humanoid drawn as boxes (humanoid_bones): a box's centre and rotation in the world, its size
// (m, along its own x, y and z), and whether it takes a look's accent colour (the head, hands and
// feet: a visor's) rather than its body colour.
struct humanoid_bone {
  cvc::physics::vec3 center;
  cvc::physics::quat rotation;
  cvc::physics::vec3 size;
  bool accent = false;
};
// The boxes POSE is drawn with, standing on FEET (its pelvis at FEET + pose.pelvis): for the G1,
// each of its links from joint to joint, rigid in the link's frame (cvc::physics::g1_body_poses,
// the kinematics with no MuJoCo), and its pelvis, torso, head, hands and feet as blocks the size of
// the Menagerie's meshes. Empty for a skeleton this build does not know or the wrong number of
// joints. A skeleton's boxes are always the same, in the same order and of the same sizes
// (humanoid_bone_count of them), so a client builds them once and poses them each frame.
std::vector<humanoid_bone> humanoid_bones(const humanoid_pose &pose,
                                          const cvc::physics::vec3 &feet);
std::size_t humanoid_bone_count(const std::string &skeleton);

} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_HUMANOID_POSE_H__
