/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// model_gltf_fixtures.h -- glTF 2.0 files built in code for the tests: a model with a clip over its
// nodes and a morph target (clip_gltf), a skinned one (skin_gltf) and a building library
// (buildings_gltf). Each stands alone (its buffer a data: URI), so it reads from memory as
// ".gltf". model_test reads them; the sandbox's readers test reads them in a sandbox process.
#ifndef CVC_TESTS_MODEL_GLTF_FIXTURES_H
#define CVC_TESTS_MODEL_GLTF_FIXTURES_H

#include <cstddef>
#include <string>

namespace cvc_test {

inline std::string base64(const std::string &in) {
  static const char *k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const auto byte = [&](std::size_t i) {
    return static_cast<unsigned int>(static_cast<unsigned char>(in[i]));
  };
  std::string out;
  std::size_t i = 0;
  for (; i + 2 < in.size(); i += 3) {
    const unsigned int v = (byte(i) << 16) | (byte(i + 1) << 8) | byte(i + 2);
    out += k[(v >> 18) & 63];
    out += k[(v >> 12) & 63];
    out += k[(v >> 6) & 63];
    out += k[v & 63];
  }
  if (i + 1 == in.size()) {
    const unsigned int v = byte(i) << 16;
    out += k[(v >> 18) & 63];
    out += k[(v >> 12) & 63];
    out += "==";
  } else if (i + 2 == in.size()) {
    const unsigned int v = (byte(i) << 16) | (byte(i + 1) << 8);
    out += k[(v >> 18) & 63];
    out += k[(v >> 12) & 63];
    out += k[(v >> 6) & 63];
    out += '=';
  }
  return out;
}

// A glTF buffer built view by view: each add() pads to 4 bytes, appends the bytes, and makes a
// bufferView and an accessor over them (`meta`: the accessor's other keys).
struct gltf_bin {
  std::string bin, views, accessors;
  int n = 0;
  int add(const void *p, std::size_t bytes, const std::string &meta) {
    while (bin.size() % 4)
      bin.push_back('\0');
    const std::size_t off = bin.size();
    bin.append(static_cast<const char *>(p), bytes);
    views += std::string(n ? "," : "") + "{\"buffer\": 0, \"byteOffset\": " + std::to_string(off) +
             ", \"byteLength\": " + std::to_string(bytes) + "}";
    accessors +=
        std::string(n ? "," : "") + "{\"bufferView\": " + std::to_string(n) + ", " + meta + "}";
    return n++;
  }
  std::string tail() {
    while (bin.size() % 4)
      bin.push_back('\0');
    return "\"bufferViews\": [" + views + "], \"accessors\": [" + accessors +
           "], \"buffers\": [{\"byteLength\": " + std::to_string(bin.size()) +
           ", \"uri\": \"data:application/octet-stream;base64," + base64(bin) + "\"}]";
  }
};

inline constexpr double kHalf = 0.70710678118654752; // sin and cos of 45 degrees

// One clip, "act", over four nodes under a root, each drawing a triangle (0,0,0) (1,0,0) (0,1,0):
// `mover` slides from 0 to (4,0,0) over 2 s; `spinner` turns a quarter about z over 1 s; `stepper`
// (authored at (0,10,0)) jumps to (0,0,5) at 1 s (STEP); `blobber` draws a mesh whose one morph
// target lifts its third point 1 along z, at rest weight 0.25, its weight going 0 to 1 over 1 s.
inline std::string clip_gltf() {
  gltf_bin b;
  const float pos[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
  const unsigned short idx[3] = {0, 1, 2};
  const float lift[9] = {0, 0, 0, 0, 0, 0, 0, 0, 1};
  const float t2[2] = {0, 2}, t1[2] = {0, 1};
  const float slide[6] = {0, 0, 0, 4, 0, 0};
  const float turn[8] = {0, 0, 0, 1, 0, 0, static_cast<float>(kHalf), static_cast<float>(kHalf)};
  const float jump[6] = {0, 0, 0, 0, 0, 5};
  const float weights[2] = {0, 1};
  const int a_pos = b.add(
      pos, sizeof pos,
      R"("componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0])");
  const int a_idx =
      b.add(idx, sizeof idx, R"("componentType": 5123, "count": 3, "type": "SCALAR")");
  const int a_lift = b.add(
      lift, sizeof lift,
      R"("componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [0, 0, 1])");
  const int a_t2 =
      b.add(t2, sizeof t2,
            R"("componentType": 5126, "count": 2, "type": "SCALAR", "min": [0], "max": [2])");
  const int a_slide =
      b.add(slide, sizeof slide, R"("componentType": 5126, "count": 2, "type": "VEC3")");
  const int a_t1 =
      b.add(t1, sizeof t1,
            R"("componentType": 5126, "count": 2, "type": "SCALAR", "min": [0], "max": [1])");
  const int a_turn =
      b.add(turn, sizeof turn, R"("componentType": 5126, "count": 2, "type": "VEC4")");
  const int a_jump =
      b.add(jump, sizeof jump, R"("componentType": 5126, "count": 2, "type": "VEC3")");
  const int a_w =
      b.add(weights, sizeof weights, R"("componentType": 5126, "count": 2, "type": "SCALAR")");
  const auto s = [](int v) { return std::to_string(v); };
  return R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
 "nodes": [
  {"name": "root", "children": [1, 2, 3, 4]},
  {"name": "mover", "mesh": 0},
  {"name": "spinner", "mesh": 0},
  {"name": "stepper", "translation": [0, 10, 0], "mesh": 0},
  {"name": "blobber", "mesh": 1}],
 "meshes": [
  {"name": "tri", "primitives": [{"attributes": {"POSITION": )" +
         s(a_pos) + R"(}, "indices": )" + s(a_idx) + R"(}]},
  {"name": "blob", "weights": [0.25], "primitives": [{"attributes": {"POSITION": )" +
         s(a_pos) + R"(}, "indices": )" + s(a_idx) + R"(, "targets": [{"POSITION": )" + s(a_lift) +
         R"(}]}]}],
 "animations": [{"name": "act",
  "channels": [{"sampler": 0, "target": {"node": 1, "path": "translation"}},
               {"sampler": 1, "target": {"node": 2, "path": "rotation"}},
               {"sampler": 2, "target": {"node": 3, "path": "translation"}},
               {"sampler": 3, "target": {"node": 4, "path": "weights"}}],
  "samplers": [{"input": )" +
         s(a_t2) + R"(, "output": )" + s(a_slide) + R"(},
               {"input": )" +
         s(a_t1) + R"(, "output": )" + s(a_turn) + R"(},
               {"input": )" +
         s(a_t1) + R"(, "output": )" + s(a_jump) + R"(, "interpolation": "STEP"},
               {"input": )" +
         s(a_t1) + R"(, "output": )" + s(a_w) + R"(}]}],
 )" + b.tail() +
         "}";
}

// A bar of two triangles, (0,0,0) (1,0,0) at its foot on joint j0 and (0,2,0) (1,2,0) at its head
// on joint j1, j1 one up j0. The clip "bend" turns j1 a quarter about z over 1 s, so the head
// swings about (0,1,0).
inline std::string skin_gltf() {
  gltf_bin b;
  const float pos[12] = {0, 0, 0, 1, 0, 0, 0, 2, 0, 1, 2, 0};
  const unsigned short idx[6] = {0, 1, 2, 1, 3, 2};
  const unsigned char joints[16] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
  const float weights[16] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
  const float ibm[32] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0,  0, 1,  // j0 at the origin
                         1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1, 0, 1}; // j1 one up
  const float t1[2] = {0, 1};
  const float turn[8] = {0, 0, 0, 1, 0, 0, static_cast<float>(kHalf), static_cast<float>(kHalf)};
  const int a_pos = b.add(
      pos, sizeof pos,
      R"("componentType": 5126, "count": 4, "type": "VEC3", "min": [0, 0, 0], "max": [1, 2, 0])");
  const int a_idx =
      b.add(idx, sizeof idx, R"("componentType": 5123, "count": 6, "type": "SCALAR")");
  const int a_j =
      b.add(joints, sizeof joints, R"("componentType": 5121, "count": 4, "type": "VEC4")");
  const int a_w =
      b.add(weights, sizeof weights, R"("componentType": 5126, "count": 4, "type": "VEC4")");
  const int a_ibm = b.add(ibm, sizeof ibm, R"("componentType": 5126, "count": 2, "type": "MAT4")");
  const int a_t1 =
      b.add(t1, sizeof t1,
            R"("componentType": 5126, "count": 2, "type": "SCALAR", "min": [0], "max": [1])");
  const int a_turn =
      b.add(turn, sizeof turn, R"("componentType": 5126, "count": 2, "type": "VEC4")");
  const auto s = [](int v) { return std::to_string(v); };
  return R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
 "nodes": [
  {"name": "root", "children": [1, 3]},
  {"name": "j0", "children": [2]},
  {"name": "j1", "translation": [0, 1, 0]},
  {"name": "bar", "mesh": 0, "skin": 0}],
 "skins": [{"joints": [1, 2], "inverseBindMatrices": )" +
         s(a_ibm) + R"(, "skeleton": 1}],
 "meshes": [{"name": "bar", "primitives": [{"attributes": {"POSITION": )" +
         s(a_pos) + R"(, "JOINTS_0": )" + s(a_j) + R"(, "WEIGHTS_0": )" + s(a_w) +
         R"(}, "indices": )" + s(a_idx) + R"(}]}],
 "animations": [{"name": "bend",
  "channels": [{"sampler": 0, "target": {"node": 2, "path": "rotation"}}],
  "samplers": [{"input": )" +
         s(a_t1) + R"(, "output": )" + s(a_turn) + R"(}]}],
 )" + b.tail() +
         "}";
}

// A building library (cvc::world::load_building_library): three meshes, each a tetrahedron on its
// own node. Two are building "b1"'s, its walls and its roof (an archetype is the meshes named up
// to their last '_'), the third building "b2"'s.
inline std::string buildings_gltf() {
  gltf_bin b;
  const float walls[12] = {0, 0, 0, 8, 0, 0, 0, 6, 0, 0, 0, 10};
  const float roof[12] = {0, 0, 10, 8, 0, 10, 0, 6, 10, 4, 3, 13};
  const float body[12] = {0, 0, 0, 5, 0, 0, 0, 5, 0, 2, 2, 20};
  const unsigned short idx[12] = {0, 2, 1, 0, 1, 3, 1, 2, 3, 2, 0, 3};
  const auto positions = [&b](const float *p, const std::string &bounds) {
    return b.add(p, 12 * sizeof(float),
                 R"("componentType": 5126, "count": 4, "type": "VEC3", )" + bounds);
  };
  const int a_walls = positions(walls, R"("min": [0, 0, 0], "max": [8, 6, 10])");
  const int a_roof = positions(roof, R"("min": [0, 0, 10], "max": [8, 6, 13])");
  const int a_body = positions(body, R"("min": [0, 0, 0], "max": [5, 5, 20])");
  const int a_idx =
      b.add(idx, sizeof idx, R"("componentType": 5123, "count": 12, "type": "SCALAR")");
  const auto mesh = [a_idx](const std::string &name, int a) {
    return R"({"name": ")" + name + R"(", "primitives": [{"attributes": {"POSITION": )" +
           std::to_string(a) + R"(}, "indices": )" + std::to_string(a_idx) + "}]}";
  };
  return R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0, 1, 2]}],
 "nodes": [{"name": "b1_walls", "mesh": 0}, {"name": "b1_roof", "mesh": 1},
           {"name": "b2_body", "mesh": 2}],
 "meshes": [)" +
         mesh("b1_walls", a_walls) + ", " + mesh("b1_roof", a_roof) + ", " +
         mesh("b2_body", a_body) + "],\n " + b.tail() + "}";
}

} // namespace cvc_test

#endif // CVC_TESTS_MODEL_GLTF_FIXTURES_H
