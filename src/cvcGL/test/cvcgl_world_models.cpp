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

// cvcgl_world_models -- a generated world's theme models, drawn (cvc/gl/ariadne/world_models.h):
//
//   * the glTF frame (+Y up, front +Z) turns into the world's (+Z up, front +Y), points and
//     normals, and an instance's matrix scales, yaws and translates;
//   * an asset's LODs read from its glbs into one ladder, with the sidecar's errors, cached on
//     the app by file; a missing coarse rung ends the ladder, a missing LOD 0 is an error;
//   * a world's copies of an asset are a model_batch: each chooses its rung by its own distance,
//     its errors scaled with it, as a ladder posed where it is would; the copies at a rung are one
//     mesh of them posed, made again only when a copy comes or goes, and none at a rung is no node.
//
// Headless: a bare scene graph, nothing rendered. NOT assert() (Release builds drop it).

#include "../../cvc/tests/temp_path.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cvc/ariadne/world_model_packages.h>
#include <cvc/core/app.h>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/ariadne/world_models.h>
#include <cvc/lod/select.h>
#include <cvc/world/model_assets.h>
#include <cvc/world/world_theme.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#include <vtkNew.h>
#include <vtkRenderer.h>

namespace fs = std::filesystem;
using cvc::gl::SceneGraph;
namespace gla = cvc::gl::ariadne;

namespace {

int g_failures = 0;
void check_impl(bool ok, const char *expr, int line) {
  if (!ok) {
    std::printf("  FAIL line %d: %s\n", line, expr);
    ++g_failures;
  }
}
#define CHECK(cond) check_impl(static_cast<bool>(cond), #cond, __LINE__)

// A glb of `tris` triangles of a unit box (+Y up, base at y = 0), with uvs, no material.
void write_box_glb(const fs::path &p, int tris) {
  const float pos[8][3] = {{-0.5f, 0, -0.5f}, {0.5f, 0, -0.5f}, {-0.5f, 1, -0.5f}, {0.5f, 1, -0.5f},
                           {-0.5f, 0, 0.5f},  {0.5f, 0, 0.5f},  {-0.5f, 1, 0.5f},  {0.5f, 1, 0.5f}};
  float uv[8][2];
  for (int i = 0; i < 8; ++i) {
    uv[i][0] = pos[i][0] + 0.5f;
    uv[i][1] = pos[i][2] + 0.5f;
  }
  const std::uint32_t faces[12][3] = {{0, 1, 3}, {0, 3, 2}, {4, 6, 7}, {4, 7, 5},
                                      {0, 4, 5}, {0, 5, 1}, {2, 3, 7}, {2, 7, 6},
                                      {0, 2, 6}, {0, 6, 4}, {1, 5, 7}, {1, 7, 3}};
  std::vector<unsigned char> bin(sizeof pos + sizeof uv + 12u * tris);
  std::memcpy(bin.data(), pos, sizeof pos);
  std::memcpy(bin.data() + sizeof pos, uv, sizeof uv);
  std::memcpy(bin.data() + sizeof pos + sizeof uv, faces, 12u * tris);
  const std::size_t ib = 12u * tris;
  std::string js =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,"
      "\"TEXCOORD_0\":1},\"indices\":2}]}],\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":8,\"type\":\"VEC3\","
      "\"min\":[-0.5,0,-0.5],\"max\":[0.5,1,0.5]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":8,\"type\":\"VEC2\"},"
      "{\"bufferView\":2,\"componentType\":5125,\"count\":" +
      std::to_string(3 * tris) +
      ",\"type\":\"SCALAR\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":96},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":64},"
      "{\"buffer\":0,\"byteOffset\":160,\"byteLength\":" +
      std::to_string(ib) + "}],\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) + "}]}";
  while (js.size() % 4)
    js += ' ';
  while (bin.size() % 4)
    bin.push_back(0);
  std::ofstream out(p, std::ios::binary);
  auto u32 = [&out](std::uint32_t v) { out.write(reinterpret_cast<const char *>(&v), 4); };
  u32(0x46546C67);
  u32(2);
  u32(std::uint32_t(12 + 8 + js.size() + 8 + bin.size()));
  u32(std::uint32_t(js.size()));
  u32(0x4E4F534A);
  out.write(js.data(), std::streamsize(js.size()));
  u32(std::uint32_t(bin.size()));
  u32(0x004E4942);
  out.write(reinterpret_cast<const char *>(bin.data()), std::streamsize(bin.size()));
}

// An asset directory: Box.glb (12 triangles), Box.lod1.glb (2), Box.asset.json.
fs::path box_asset(const std::string &tag, bool with_lod1 = true) {
  const fs::path d = cvc_test::process_temp_path("cvcgl_world_models_" + tag);
  std::error_code ec;
  fs::remove_all(d, ec);
  fs::create_directories(d);
  write_box_glb(d / "Box.glb", 12);
  if (with_lod1)
    write_box_glb(d / "Box.lod1.glb", 2);
  std::ofstream(d / "Box.asset.json")
      << "{\"schema\": \"cvc-model-asset/1\", \"name\": \"Box\", \"kind\": \"building\","
         " \"bounds\": {\"min\": [-0.5, 0, -0.5], \"max\": [0.5, 1, 0.5]}, \"lods\": ["
         "{\"file\": \"Box.glb\", \"triangles\": 12, \"world_error_m\": 0},"
         "{\"file\": \"Box.lod1.glb\", \"triangles\": 2, \"world_error_m\": 0.5}]}";
  return d;
}

cvc::lod::view_params view_at(double x, double y, double z) {
  cvc::lod::view_params v = cvc::lod::preset_view(cvc::lod::quality_preset::balanced);
  v.eye[0] = x;
  v.eye[1] = y;
  v.eye[2] = z;
  return v;
}

void test_frames(cvc::app &app) {
  std::printf("frames\n");
  cvc::geometry g(app);
  g.points().push_back({1.0, 2.0, 3.0});
  g.normals().push_back({0.0, 0.0, 1.0}); // glTF's front
  const cvc::geometry w = gla::model_frame_to_world(g);
  CHECK(w.const_points()[0][0] == -1.0 && w.const_points()[0][1] == 3.0 &&
        w.const_points()[0][2] == 2.0);
  CHECK(w.const_normals()[0][1] == 1.0); // the world's front, +Y
  cvc::world::generated_world::model_instance m;
  m.x = 10.0;
  m.y = -4.0;
  m.z = 2.0;
  m.yaw = 0.5 * 3.14159265358979323846;
  m.scale = 2.0;
  double M[16];
  gla::model_instance_matrix(m, M);
  // (1, 0, 1) scaled by 2, turned a quarter about +Z, moved: (10, -2, 4).
  const double p[3] = {1.0, 0.0, 1.0};
  double q[3];
  for (int r = 0; r < 3; ++r)
    q[r] = M[4 * r] * p[0] + M[4 * r + 1] * p[1] + M[4 * r + 2] * p[2] + M[4 * r + 3];
  CHECK(std::fabs(q[0] - 10.0) < 1e-9 && std::fabs(q[1] + 2.0) < 1e-9 &&
        std::fabs(q[2] - 4.0) < 1e-9);
}

void test_loading(cvc::app &app) {
  std::printf("loading\n");
  const fs::path d = box_asset("load");
  const cvc::world::model_asset a = cvc::world::read_model_asset((d / "Box.asset.json").string());
  std::string why;
  std::shared_ptr<gla::model_mesh> mesh = gla::load_model_mesh(app, a, &why);
  if (!mesh && why.find("handler") != std::string::npos) {
    std::printf("  SKIP: no glb reader in this build (%s)\n", why.c_str());
    return;
  }
  CHECK(mesh != nullptr);
  if (!mesh)
    return;
  CHECK(mesh->name == "Box");
  CHECK(mesh->pyr.rungs.size() == 2);
  CHECK(mesh->pyr.world_error_m.size() == 2);
  CHECK(mesh->pyr.world_error_m[0] == 0.0 && mesh->pyr.world_error_m[1] == 0.5);
  CHECK(mesh->textures.size() == 2);
  if (mesh->pyr.rungs.size() == 2) {
    CHECK(mesh->pyr.rungs[0].num_tris() == 12);
    CHECK(mesh->pyr.rungs[1].num_tris() == 2);
    // In the world frame: glTF's height (+Y, 0..1) is the world's z.
    const cvc::bounding_box bb = mesh->pyr.rungs[0].extents();
    CHECK(std::fabs(bb.minz) < 1e-6 && std::fabs(bb.maxz - 1.0) < 1e-6);
    CHECK(mesh->pyr.rungs[0].const_normals().size() == mesh->pyr.rungs[0].const_points().size());
  }
  CHECK(gla::load_model_mesh(app, a) == mesh); // cached by file

  // A missing coarse rung ends the ladder; a missing LOD 0 is an error.
  const fs::path d1 = box_asset("nolod1", false);
  const cvc::world::model_asset b = cvc::world::read_model_asset((d1 / "Box.asset.json").string());
  std::shared_ptr<gla::model_mesh> one = gla::load_model_mesh(app, b);
  CHECK(one && one->pyr.rungs.size() == 1);
  cvc::world::model_asset gone = b;
  gone.name = "Gone";
  gone.lods[0].file = "Missing.glb";
  why.clear();
  CHECK(gla::load_model_mesh(app, gone, &why) == nullptr);
  CHECK(!why.empty());
  std::error_code ec;
  fs::remove_all(d, ec);
  fs::remove_all(d1, ec);
}

// The copies a rung mesh draws: each `per` points of it, their centres.
std::vector<std::array<double, 3>> copy_centres(const cvc::gl::GeometryNode *n, std::size_t per) {
  std::vector<std::array<double, 3>> out;
  const cvc::geometry *g = n ? n->getGeometry() : nullptr;
  if (!g || per == 0)
    return out;
  const auto &pts = g->const_points();
  for (std::size_t c = 0; (c + 1) * per <= pts.size(); ++c) {
    std::array<double, 3> m{0.0, 0.0, 0.0};
    for (std::size_t k = 0; k < per; ++k)
      for (int a = 0; a < 3; ++a)
        m[a] += pts[c * per + k][a] / double(per);
    out.push_back(m);
  }
  return out;
}

void test_batches(cvc::app &app) {
  std::printf("batches\n");
  const fs::path d = box_asset("inst");
  const cvc::world::model_asset a = cvc::world::read_model_asset((d / "Box.asset.json").string());
  std::shared_ptr<gla::model_mesh> mesh = gla::load_model_mesh(app, a);
  if (!mesh) {
    std::printf("  SKIP: the asset did not read\n");
    return;
  }
  const std::size_t per0 = mesh->pyr.rungs[0].const_points().size(),
                    per1 = mesh->pyr.rungs[1].const_points().size();
  vtkNew<vtkRenderer> ren;
  SceneGraph sg(app, "models");
  sg.setRenderer(ren);
  auto group = sg.addGraphics("group");
  // From an eye at the origin, a rung of error e is affordable past switch_radius_m(e): a copy
  // of scale 1 two such radii off draws its coarser rung, one of scale 3 (three times the error)
  // its finest.
  const cvc::lod::view_params origin = view_at(0.0, 0.0, 0.5);
  const double r1 = cvc::lod::switch_radius_m(0.5, origin);
  CHECK(r1 > 1.0);
  cvc::world::generated_world::model_instance small, big, near;
  small.x = 2.0 * r1;
  big.y = 2.0 * r1;
  big.scale = 3.0;
  big.yaw = 0.5 * 3.14159265358979323846;
  near.x = 2.0;
  near.y = 2.0;
  gla::model_batch b(*group, "box", mesh, true);
  std::shared_ptr<cvc::gl::GraphicsNode> g = b.group();
  CHECK(g && !g->isVisible()); // hidden until the world swaps in
  b.add(small);
  b.add(big);
  b.add(near);
  CHECK(b.size() == 3);
  // Before a choice every copy is at rung 0, as a ladder is: one mesh of all three.
  CHECK(b.settle() == 1);
  CHECK(b.rung_node(0) && !b.rung_node(1));
  if (auto n0 = b.rung_node(0)) {
    CHECK(n0->getGeometry()->num_tris() == 3 * mesh->pyr.rungs[0].num_tris());
    const auto c = copy_centres(n0.get(), per0);
    CHECK(c.size() == 3 && std::fabs(c[0][0] - 2.0 * r1) < 1.0 &&
          std::fabs(c[1][1] - 2.0 * r1) < 2.0);
  }
  CHECK(group->getGraphicsChildren().size() == 1 && g->getGraphicsChildren().size() == 1);
  g->setVisible(true);
  // Each by its own distance and size: the small one far off coarser, the big one and the near one
  // at full detail; one copy changed rung, so both rungs are made, a mesh each.
  CHECK(b.select(origin) == 1);
  CHECK(b.rung_of(0) == 1 && b.rung_of(1) == 0 && b.rung_of(2) == 0);
  std::shared_ptr<cvc::gl::GeometryNode> n0 = b.rung_node(0), n1 = b.rung_node(1);
  CHECK(n0 && n1);
  if (n0 && n1) {
    CHECK(n0->getGeometry()->num_tris() == 2 * mesh->pyr.rungs[0].num_tris());
    CHECK(n1->getGeometry()->num_tris() == mesh->pyr.rungs[1].num_tris());
    const auto c1 = copy_centres(n1.get(), per1);
    CHECK(c1.size() == 1 && std::fabs(c1[0][0] - 2.0 * r1) < 1.0 && std::fabs(c1[0][1]) < 1.0);
    // The big one posed: three times the box, turned, at its place; its normals unit.
    const cvc::geometry *g0 = n0->getGeometry();
    double lo = 1e30, hi = -1e30;
    for (std::size_t i = 0; i < per0; ++i) {
      lo = std::min(lo, g0->const_points()[i][2]);
      hi = std::max(hi, g0->const_points()[i][2]);
    }
    CHECK(std::fabs(hi - lo - 3.0) < 1e-6); // scale 3: three metres tall
    bool unit = g0->const_normals().size() == g0->const_points().size();
    for (const auto &nv : g0->const_normals())
      unit = unit && std::fabs(nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2] - 1.0) < 1e-9;
    CHECK(unit);
  }
  // Nothing changed: no mesh made again.
  const cvc::geometry *before = n0 ? n0->getGeometry() : nullptr;
  CHECK(b.select(origin) == 0);
  CHECK(b.rung_node(0) == n0 && (!n0 || n0->getGeometry() == before));
  // Far off, all three coarser: rung 0 has no node, rung 1 all three.
  CHECK(b.select(view_at(0.0, -1.0e7, 0.5)) == 2);
  CHECK(!b.rung_node(0) && b.rung_node(1));
  if (auto m1 = b.rung_node(1))
    CHECK(m1->getGeometry()->num_tris() == 3 * mesh->pyr.rungs[1].num_tris());
  CHECK(g->getGraphicsChildren().size() == 1);

  // A batch under a moved group measures its copies where the group puts them: a copy at its
  // origin, the group 100 km east, is near an eye there and far from one at the origin.
  auto moved = sg.addGraphics("moved");
  const double east[16] = {1, 0, 0, 1.0e5, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  moved->setTransform(east);
  gla::model_batch e(*moved, "box", mesh, true);
  e.add(cvc::world::generated_world::model_instance{});
  e.select(view_at(1.0e5, -2.0, 1.0));
  CHECK(e.rung_of(0) == 0);
  e.select(view_at(0.0, -2.0, 1.0));
  CHECK(e.rung_of(0) == 1);
  std::error_code ec;
  fs::remove_all(d, ec);
}

// A fetched package (a web edition: its ladder starts at a coarser rung): the theme's package is a
// directory, loaded into the data store; the loader reads its rungs from memory, with the
// sidecar's errors, the top one too.
void test_fetched(cvc::app &app) {
  std::printf("fetched\n");
  const cvc_test::TempPath d("cvcgl_world_models_web");
  std::error_code ec;
  fs::remove_all(d, ec);
  fs::create_directories(d);
  write_box_glb(d / "WebBox.lod1.glb", 12);
  write_box_glb(d / "WebBox.lod2.glb", 2);
  std::ofstream(d / "WebBox.asset.json")
      << "{\"schema\": \"cvc-model-asset/1\", \"name\": \"WebBox\", \"kind\": \"building\","
         " \"bounds\": {\"min\": [-0.5, 0, -0.5], \"max\": [0.5, 1, 0.5]}, \"lods\": ["
         "{\"file\": \"WebBox.lod1.glb\", \"triangles\": 12, \"world_error_m\": 0.05},"
         "{\"file\": \"WebBox.lod2.glb\", \"triangles\": 2, \"world_error_m\": 0.5}]}";
  cvc::world::world_theme t;
  t.name = "web";
  t.buildings.resize(1);
  t.buildings[0].asset = "WebBox";
  t.buildings[0].package = d.generic_string();
  cvc::ariadne::model_package_fetch f(app, t);
  CHECK(f.pending() == 1);
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (!f.poll() && std::chrono::steady_clock::now() < until)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  for (const std::string &e : f.errors())
    std::printf("  fetch: %s\n", e.c_str());
  CHECK(f.pending() == 0 && f.fetched() == 1);
  fs::remove_all(d, ec); // the files are in the data store now: nothing is read from disk
  cvc::world::model_asset a;
  CHECK(cvc::world::model_catalog_of(app).find("WebBox", a));
  CHECK(!a.data_node.empty());
  std::string why;
  std::shared_ptr<gla::model_mesh> mesh = gla::load_model_mesh(app, a, &why);
  if (!mesh && why.find("handler") != std::string::npos) {
    std::printf("  SKIP: no glb reader in this build (%s)\n", why.c_str());
    return;
  }
  CHECK(mesh != nullptr);
  if (!mesh)
    return;
  CHECK(mesh->pyr.rungs.size() == 2);
  CHECK(mesh->pyr.world_error_m.size() == 2 && mesh->pyr.world_error_m[0] == 0.05 &&
        mesh->pyr.world_error_m[1] == 0.5);
  if (mesh->pyr.rungs.size() == 2)
    CHECK(mesh->pyr.rungs[0].num_tris() == 12 && mesh->pyr.rungs[1].num_tris() == 2);
  CHECK(gla::load_model_mesh(app, a) == mesh); // cached by its store node and file
}

} // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  cvc::app app;
  test_frames(app);
  test_loading(app);
  test_batches(app);
  test_fetched(app);
  std::printf("%s: cvcgl_world_models (%d check%s failed)\n", g_failures == 0 ? "PASS" : "FAIL",
              g_failures, g_failures == 1 ? "" : "s");
  return g_failures == 0 ? 0 : 1;
}
