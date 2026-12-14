/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/humanoid_skin.h>
#include <cvc/core/process.h> // find_avatar_skin: beside the program
#include <cvc/physics/walk_policy.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace cvc {
namespace ariadne {

namespace {

namespace ph = cvc::physics;

// A reader over the file's bytes that refuses to run past its end.
struct cursor {
  const std::string &b;
  std::size_t at = 0;
  bool has(std::size_t n) const { return n <= b.size() && at <= b.size() - n; }
  std::int32_t i32() {
    std::uint32_t u = 0;
    for (int k = 0; k < 4; ++k)
      u |= static_cast<std::uint32_t>(static_cast<unsigned char>(b[at + k])) << (8 * k);
    at += 4;
    std::int32_t v;
    std::memcpy(&v, &u, 4);
    return v;
  }
  float f32() {
    const std::int32_t i = i32();
    float f;
    std::memcpy(&f, &i, 4);
    return f;
  }
};

constexpr std::int32_t kMaxCount = 1 << 24; // 16 M vertices, faces or bone entries: past any skin
constexpr std::size_t kBodyName = 40;

std::array<double, 9> matrix(const ph::quat &q) {
  const double w = q.w, x = q.x, y = q.y, z = q.z;
  return {1 - 2 * (y * y + z * z), 2 * (x * y - w * z),     2 * (x * z + w * y),
          2 * (x * y + w * z),     1 - 2 * (x * x + z * z), 2 * (y * z - w * x),
          2 * (x * z - w * y),     2 * (y * z + w * x),     1 - 2 * (x * x + y * y)};
}

ph::quat unit(const ph::quat &q) {
  const double n = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
  return {q.w / n, q.x / n, q.y / n, q.z / n};
}

ph::quat mul(const ph::quat &a, const ph::quat &b) {
  return {
      a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
      a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}

} // namespace

bool read_skn(const std::string &bytes, humanoid_skin &out, std::string &why) {
  cursor c{bytes};
  if (!c.has(16)) {
    why = "an SKN file starts with four counts; this one is " + std::to_string(bytes.size()) +
          " bytes";
    return false;
  }
  const std::int32_t nv = c.i32(), nt = c.i32(), nf = c.i32(), nb = c.i32();
  if (nv <= 0 || nt < 0 || nf <= 0 || nb <= 0 || nv > kMaxCount || nt > kMaxCount ||
      nf > kMaxCount || nb > kMaxCount) {
    why = "counts out of range (vertices " + std::to_string(nv) + ", texcoords " +
          std::to_string(nt) + ", faces " + std::to_string(nf) + ", bones " + std::to_string(nb) +
          ")";
    return false;
  }
  if (nt != 0 && nt != nv) {
    why = "texcoords for " + std::to_string(nt) + " of " + std::to_string(nv) + " vertices";
    return false;
  }
  humanoid_skin s;
  const auto floats = [&](std::size_t n, std::vector<float> &v) {
    if (!c.has(4 * n))
      return false;
    v.resize(n);
    for (float &f : v)
      f = c.f32();
    return true;
  };
  if (!floats(3 * static_cast<std::size_t>(nv), s.vertices) ||
      !floats(2 * static_cast<std::size_t>(nt), s.texcoords) ||
      !c.has(12 * static_cast<std::size_t>(nf))) {
    why = "the file ends inside its vertices, texcoords or faces";
    return false;
  }
  for (const float f : s.vertices)
    if (!std::isfinite(f)) {
      why = "a vertex is not a finite number";
      return false;
    }
  s.faces.resize(3 * static_cast<std::size_t>(nf));
  for (std::int32_t &i : s.faces) {
    i = c.i32();
    if (i < 0 || i >= nv) {
      why = "a face names vertex " + std::to_string(i) + " of " + std::to_string(nv);
      return false;
    }
  }
  s.bones.resize(static_cast<std::size_t>(nb));
  for (humanoid_skin::bone &b : s.bones) {
    if (!c.has(kBodyName + 4 * 7 + 4)) {
      why = "the file ends inside its bones";
      return false;
    }
    const char *name = bytes.data() + c.at;
    b.body.assign(name, std::find(name, name + kBodyName, '\0'));
    c.at += kBodyName;
    b.bind_position = {c.f32(), c.f32(), c.f32()};
    const double w = c.f32(), x = c.f32(), y = c.f32(), z = c.f32();
    if (!(std::isfinite(b.bind_position.x) && std::isfinite(b.bind_position.y) &&
          std::isfinite(b.bind_position.z)) ||
        !(w * w + x * x + y * y + z * z > 1e-12)) {
      why = "bone '" + b.body + "' has no bind pose";
      return false;
    }
    b.bind_rotation = unit(ph::quat{w, x, y, z});
    const std::int32_t n = c.i32();
    if (n < 0 || n > nv || !c.has(8 * static_cast<std::size_t>(n))) {
      why = "bone '" + b.body + "' has " + std::to_string(n) + " vertices, past the file";
      return false;
    }
    b.vertices.resize(static_cast<std::size_t>(n));
    for (std::int32_t &i : b.vertices) {
      i = c.i32();
      if (i < 0 || i >= nv) {
        why =
            "bone '" + b.body + "' names vertex " + std::to_string(i) + " of " + std::to_string(nv);
        return false;
      }
    }
    if (!floats(static_cast<std::size_t>(n), b.weights)) {
      why = "the file ends inside bone '" + b.body + "''s weights";
      return false;
    }
    for (const float f : b.weights)
      if (!std::isfinite(f)) {
        why = "bone '" + b.body + "' has a weight that is not a finite number";
        return false;
      }
  }
  if (c.at != bytes.size()) {
    why = std::to_string(bytes.size() - c.at) + " bytes past the last bone";
    return false;
  }
  // Each vertex's weights scaled to sum to 1, as MuJoCo does when it loads a skin; one no bone
  // carries is refused.
  std::vector<double> total(static_cast<std::size_t>(nv), 0.0);
  for (const humanoid_skin::bone &b : s.bones)
    for (std::size_t j = 0; j < b.vertices.size(); ++j)
      total[static_cast<std::size_t>(b.vertices[j])] += b.weights[j];
  for (std::size_t v = 0; v < total.size(); ++v)
    if (!(total[v] > 0.0)) {
      why = "vertex " + std::to_string(v) + " has no bone carrying it";
      return false;
    }
  for (humanoid_skin::bone &b : s.bones)
    for (std::size_t j = 0; j < b.vertices.size(); ++j)
      b.weights[j] =
          static_cast<float>(b.weights[j] / total[static_cast<std::size_t>(b.vertices[j])]);
  out = std::move(s);
  return true;
}

bool load_skn(const std::string &path, humanoid_skin &out, std::string &why) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    why = path + ": cannot be read";
    return false;
  }
  const std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (!read_skn(bytes, out, why)) {
    why = path + ": " + why;
    return false;
  }
  return true;
}

std::string encode_skn(const humanoid_skin &skin) {
  std::string b;
  const auto i32 = [&b](std::int32_t v) {
    std::uint32_t u;
    std::memcpy(&u, &v, 4);
    for (int k = 0; k < 4; ++k)
      b.push_back(static_cast<char>((u >> (8 * k)) & 0xff));
  };
  const auto f32 = [&i32](double d) {
    const float f = static_cast<float>(d);
    std::int32_t v;
    std::memcpy(&v, &f, 4);
    i32(v);
  };
  i32(static_cast<std::int32_t>(skin.vertex_count()));
  i32(static_cast<std::int32_t>(skin.texcoords.size() / 2));
  i32(static_cast<std::int32_t>(skin.faces.size() / 3));
  i32(static_cast<std::int32_t>(skin.bones.size()));
  for (const float f : skin.vertices)
    f32(f);
  for (const float f : skin.texcoords)
    f32(f);
  for (const std::int32_t i : skin.faces)
    i32(i);
  for (const humanoid_skin::bone &bn : skin.bones) {
    if (bn.body.size() >= kBodyName)
      throw std::invalid_argument("body name too long for SKN: " + bn.body);
    std::string name = bn.body;
    name.resize(kBodyName, '\0');
    b += name;
    for (const double d :
         {bn.bind_position.x, bn.bind_position.y, bn.bind_position.z, bn.bind_rotation.w,
          bn.bind_rotation.x, bn.bind_rotation.y, bn.bind_rotation.z})
      f32(d);
    i32(static_cast<std::int32_t>(bn.vertices.size()));
    for (const std::int32_t i : bn.vertices)
      i32(i);
    for (const float w : bn.weights)
      f32(w);
  }
  return b;
}

std::string find_avatar_skin(const std::string &name) {
  namespace fs = std::filesystem;
  if (name.empty())
    return std::string();
  std::error_code ec;
  const auto is_file = [&](const fs::path &p) { return fs::is_regular_file(p, ec); };
  fs::path file(name);
  if (file.extension().empty())
    file += ".skn";
  if (is_file(file))
    return file.string();
  const fs::path leaf = file.filename();
  if (const char *d = std::getenv("CVC_AVATAR_SKINS"); d && *d && is_file(fs::path(d) / leaf))
    return (fs::path(d) / leaf).string();
  std::vector<fs::path> prefixes;
  for (const char *v : {"CVC_PREFIX", "CVCPKG_PREFIX", "CONDA_PREFIX"})
    if (const char *e = std::getenv(v); e && *e)
      prefixes.emplace_back(e);
  const fs::path self = cvc::process::self_path();
  if (!self.empty())
    prefixes.push_back(self.parent_path().parent_path());
  for (const fs::path &prefix : prefixes) {
    const fs::path p = prefix / "share" / "mujoco-characters" / "skins" / leaf;
    if (is_file(p))
      return p.string();
  }
  return std::string();
}

bool pose_humanoid_skin(const humanoid_skin &skin, const humanoid_pose &pose, const ph::vec3 &feet,
                        std::vector<double> &xyz, std::vector<double> &normals, std::string *why) {
  const auto fail = [why](const std::string &w) {
    if (why)
      *why = w;
    return false;
  };
  if (pose.skeleton != "g1")
    return fail("skeleton '" + pose.skeleton + "' is not one this build knows");
  if (pose.joints.size() != static_cast<std::size_t>(ph::g1_joint_count))
    return fail("the G1 has " + std::to_string(ph::g1_joint_count) + " joints, not " +
                std::to_string(pose.joints.size()));
  ph::g1_joints q{};
  std::copy(pose.joints.begin(), pose.joints.end(), q.begin());
  const std::array<ph::g1_body_pose, ph::g1_body_count> bodies =
      ph::g1_body_poses(feet + pose.pelvis, pose.pelvis_rotation, q);
  // Each bone's motion from its bind pose: v -> M v + t, M = R R_bind^-1, t = p - M p_bind.
  struct motion {
    std::array<double, 9> m;
    ph::vec3 t;
  };
  std::vector<motion> moves;
  moves.reserve(skin.bones.size());
  for (const humanoid_skin::bone &b : skin.bones) {
    int body = -1;
    for (int k = 0; k < ph::g1_body_count && body < 0; ++k)
      if (b.body == ph::g1_body_name(k))
        body = k;
    if (body < 0)
      return fail("bone '" + b.body + "' is no body of the G1");
    const ph::g1_body_pose &now = bodies[static_cast<std::size_t>(body)];
    const ph::quat inv{b.bind_rotation.w, -b.bind_rotation.x, -b.bind_rotation.y,
                       -b.bind_rotation.z};
    motion mv;
    mv.m = matrix(unit(mul(now.rotation, inv)));
    const ph::vec3 &p = b.bind_position;
    const std::array<double, 9> &m = mv.m;
    mv.t = now.position - ph::vec3{m[0] * p.x + m[1] * p.y + m[2] * p.z,
                                   m[3] * p.x + m[4] * p.y + m[5] * p.z,
                                   m[6] * p.x + m[7] * p.y + m[8] * p.z};
    moves.push_back(mv);
  }
  const std::size_t n = skin.vertex_count();
  std::vector<double> out(3 * n, 0.0);
  for (std::size_t i = 0; i < skin.bones.size(); ++i) {
    const humanoid_skin::bone &b = skin.bones[i];
    const motion &mv = moves[i];
    for (std::size_t j = 0; j < b.vertices.size(); ++j) {
      const std::size_t v = static_cast<std::size_t>(b.vertices[j]);
      const double w = b.weights[j];
      const double x = skin.vertices[3 * v], y = skin.vertices[3 * v + 1],
                   z = skin.vertices[3 * v + 2];
      out[3 * v] += w * (mv.m[0] * x + mv.m[1] * y + mv.m[2] * z + mv.t.x);
      out[3 * v + 1] += w * (mv.m[3] * x + mv.m[4] * y + mv.m[5] * z + mv.t.y);
      out[3 * v + 2] += w * (mv.m[6] * x + mv.m[7] * y + mv.m[8] * z + mv.t.z);
    }
  }
  std::vector<double> nrm(3 * n, 0.0);
  for (std::size_t f = 0; f + 2 < skin.faces.size(); f += 3) {
    const std::size_t a = static_cast<std::size_t>(skin.faces[f]),
                      b = static_cast<std::size_t>(skin.faces[f + 1]),
                      c = static_cast<std::size_t>(skin.faces[f + 2]);
    const double ux = out[3 * b] - out[3 * a], uy = out[3 * b + 1] - out[3 * a + 1],
                 uz = out[3 * b + 2] - out[3 * a + 2];
    const double vx = out[3 * c] - out[3 * a], vy = out[3 * c + 1] - out[3 * a + 1],
                 vz = out[3 * c + 2] - out[3 * a + 2];
    const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
    for (const std::size_t k : {a, b, c}) {
      nrm[3 * k] += nx;
      nrm[3 * k + 1] += ny;
      nrm[3 * k + 2] += nz;
    }
  }
  for (std::size_t v = 0; v < n; ++v) {
    const double l = std::sqrt(nrm[3 * v] * nrm[3 * v] + nrm[3 * v + 1] * nrm[3 * v + 1] +
                               nrm[3 * v + 2] * nrm[3 * v + 2]);
    if (l > 0.0)
      for (int k = 0; k < 3; ++k)
        nrm[3 * v + k] /= l;
  }
  xyz = std::move(out);
  normals = std::move(nrm);
  return true;
}

} // namespace ariadne
} // namespace cvc
