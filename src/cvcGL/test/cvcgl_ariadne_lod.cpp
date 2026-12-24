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

// cvcgl_ariadne_lod -- a document's textured, shaded and clipped meshes as LOD ladders
// (ARIADNE.md 5.4, Level of detail):
//
//   1. `lod:` on a geometry node: with RealizeOptions::lod_auto off (arigl's documents) only a
//      node that says `lod: true` is a ladder, below lod_min_tris too; `lod: false` keeps one
//      whole whatever the host does; a node that asks and cannot be one is told why.
//   2. Every rung is styled as the node's own GeometryNode would be: its material, its texture
//      (one vtkTexture shared by every rung), its shader splices, its opacity, and its clip (the
//      ladder's planes clip its rungs). Its uv: block reaches every rung.
//   3. RealizeOptions::lod_select: tick_scene polls the cache and picks each ladder's rung from the
//      renderer's camera, writing the node's lod.rung and lod.rungs keys on a change.
//   4. LodGraphicsNode::select scales a ladder's mesh-unit errors by the node's world scale, so a
//      node its transform scales switches where its size on screen says.
//   5. Offscreen: the textured, shaded ladder draws the picture the whole mesh draws, at several
//      distances, coarser as it goes; and a field of them far off draws a fraction of the
//      triangles (the frame times are printed). Skipped when the build cannot rasterise.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cvc/ariadne/bind.h> // read_or
#include <cvc/ariadne/data.h> // DataStore: a rung's cvcpkg:// package
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/value.h>
#include <cvc/core/app.h>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/LodGraphicsNode.h>
#include <cvc/gl/LodGroupNode.h>
#include <cvc/gl/LodPyramidCache.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/scene_realize.h>
#include <cvc/image/image.h>
#include <cvc/net/http_client.h> // a registry in memory (section 7)
#include <cvc/state/state.h>
#include <cvc/state/state_blob_store.h> // sha256_hex
#include <cvc/utility/archive.h>        // pack_tar, gzip
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <vtkActor.h>
#include <vtkProperty.h>
#include <vtkRenderer.h>
#include <vtkShaderProperty.h>
#include <vtkTexture.h>

#if defined(_WIN32)
#include <process.h>
#define CVC_GETPID() ::_getpid()
#else
#include <unistd.h>
#define CVC_GETPID() ::getpid()
#endif

namespace {
// pi: MSVC's <cmath> has no M_PI unless _USE_MATH_DEFINES comes before it.
constexpr double kPi = 3.14159265358979323846;

// An environment variable set for the test (unset when null).
void set_env(const char *name, const char *value) {
#ifdef _WIN32
  _putenv_s(name, value ? value : "");
#else
  if (value)
    ::setenv(name, value, 1);
  else
    ::unsetenv(name);
#endif
}
} // namespace

using cvc::ariadne::Scene;
using cvc::ariadne::SceneNode;
using cvc::ariadne::Value;
using cvc::gl::GeometryNode;
using cvc::gl::LodGraphicsNode;
using cvc::gl::LodPyramidCache;
using cvc::gl::SceneGraph;
using cvc::gl::SceneRenderer;
namespace gla = cvc::gl::ariadne;

namespace {

int g_failed = 0;
void chk(bool ok, const std::string &what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok)
    ++g_failed;
}

// A unit UV sphere as an ASCII PLY with its texture coordinates (u east from -180, v north from the
// south pole), NLON x NLAT segments: 2 * NLON * (NLAT - 1) triangles.
void write_uv_sphere(const std::string &path, int nlon, int nlat) {
  std::ofstream f(path);
  const int nv = (nlon + 1) * (nlat + 1);
  std::vector<std::array<int, 3>> faces;
  const int row = nlon + 1;
  for (int j = 0; j < nlat; ++j)
    for (int i = 0; i < nlon; ++i) {
      const int a = j * row + i, b = a + 1, c = a + row, d = c + 1;
      if (j != 0)
        faces.push_back({a, c, b});
      if (j != nlat - 1)
        faces.push_back({b, c, d});
    }
  f << "ply\nformat ascii 1.0\nelement vertex " << nv
    << "\nproperty float x\nproperty float y\nproperty float z\nproperty float nx\n"
       "property float ny\nproperty float nz\nproperty float s\nproperty float t\nelement face "
    << faces.size() << "\nproperty list uchar int vertex_indices\nend_header\n";
  for (int j = 0; j <= nlat; ++j) {
    const double lat = kPi / 2 - kPi * j / nlat;
    for (int i = 0; i <= nlon; ++i) {
      const double lon = -kPi + 2 * kPi * i / nlon;
      const double x = std::cos(lat) * std::cos(lon), y = std::cos(lat) * std::sin(lon),
                   z = std::sin(lat);
      f << x << ' ' << y << ' ' << z << ' ' << x << ' ' << y << ' ' << z << ' ' << double(i) / nlon
        << ' ' << 1.0 - double(j) / nlat << '\n';
    }
  }
  for (const auto &t : faces)
    f << "3 " << t[0] << ' ' << t[1] << ' ' << t[2] << '\n';
}

// A checkerboard of two colours, 8 squares a side: a texture whose loss would show.
cvc::image checker(int n) {
  cvc::image img(n, n);
  unsigned char *p = img.data();
  for (int y = 0; y < n; ++y)
    for (int x = 0; x < n; ++x) {
      const bool a = ((x * 8 / n) + (y * 8 / n)) % 2 == 0;
      unsigned char *q = p + 4 * (y * n + x);
      q[0] = a ? 230 : 30;
      q[1] = a ? 180 : 60;
      q[2] = a ? 40 : 200;
      q[3] = 255;
    }
  return img;
}

void set_prop(SceneNode &n, const std::string &key, const std::string &value) {
  n.props.kind = Value::Kind::Map;
  Value v;
  v.scalar = value;
  n.props.entries.emplace_back(key, v);
}

// The sphere, textured, its material and (with `shaded`) a fragment splice that tints it.
SceneNode sphere_node(const std::string &id, const std::string &mesh, const std::string &tex,
                      bool shaded) {
  SceneNode n;
  n.id = id;
  n.type = "geometry";
  n.source_file = mesh;
  n.has_material = true;
  n.color[0] = n.color[1] = n.color[2] = 1.0f;
  n.ambient = 0.35f;
  n.diffuse = 0.75f;
  n.material_texture = tex;
  if (shaded) {
    n.shader.present = true;
    cvc::ariadne::SceneShaderStage st;
    st.at = "//VTK::Light::Impl";
    st.code = "//VTK::Light::Impl\n  fragOutput0.rgb *= vec3(1.0, 0.92, 0.85);\n";
    n.shader.fragment.push_back(st);
  }
  return n;
}

int replacements(const std::shared_ptr<GeometryNode> &g) {
  vtkActor *a = g ? vtkActor::SafeDownCast(g->prop()) : nullptr;
  return a && a->GetShaderProperty() ? a->GetShaderProperty()->GetNumberOfShaderReplacements() : 0;
}

vtkTexture *texture_of(const std::shared_ptr<GeometryNode> &g) {
  vtkActor *a = g ? vtkActor::SafeDownCast(g->prop()) : nullptr;
  return a ? a->GetTexture() : nullptr;
}

// Pump a deferred cache until it has nothing left to build.
void build_all(LodPyramidCache &cache) {
  for (int i = 0; i < 16 && cache.in_flight() > 0; ++i)
    cache.poll();
}

int read_int(cvc::app &app, const std::string &key, int dflt) {
  return cvc::ariadne::read_or<int>(app, key, dflt);
}

struct frame_stats {
  long lit = 0; // pixels brighter than the background
  double mean[3] = {0, 0, 0};
};
frame_stats stats_of(const std::vector<unsigned char> &px) {
  frame_stats s;
  for (std::size_t i = 0; i + 2 < px.size(); i += 3)
    if (px[i] + px[i + 1] + px[i + 2] > 30) {
      ++s.lit;
      for (int k = 0; k < 3; ++k)
        s.mean[k] += px[i + k];
    }
  for (double &m : s.mean)
    m = s.lit ? m / s.lit : 0.0;
  return s;
}

// The share of pixels whose colour differs by more than `tol` (summed over the channels).
double differing(const std::vector<unsigned char> &a, const std::vector<unsigned char> &b,
                 int tol) {
  if (a.size() != b.size() || a.empty())
    return 1.0;
  long n = 0, d = 0;
  for (std::size_t i = 0; i + 2 < a.size(); i += 3, ++n)
    if (std::abs(a[i] - b[i]) + std::abs(a[i + 1] - b[i + 1]) + std::abs(a[i + 2] - b[i + 2]) > tol)
      ++d;
  return n ? double(d) / n : 1.0;
}

// A registry and download server in memory for cvcpkg://cy-pca/scene-tiny (as ariadne_data_test's),
// whose download waits until the test lets it go, so a fetch in flight can be seen.
class GatedRegistry : public cvc::net::HttpClient {
public:
  std::string archive, sha;
  std::atomic<bool> open{false};
  std::atomic<int> missing{0}; // asks for a package it does not have
  cvc::net::HttpResponse send(const cvc::net::HttpRequest &req) override {
    cvc::net::HttpResponse r;
    r.ok = true;
    if (req.url.find("/v1/packages/scene-tiny/latest") != std::string::npos) {
      r.status = 200;
      r.body =
          std::string(R"({"name": "scene-tiny", "version": "1.0.0+cvc.1", "sha256": ")") + sha +
          R"(", "size_bytes": )" + std::to_string(archive.size()) +
          R"(, "archive_url": "/v1/download/scene-tiny-1.0.0+cvc.1-any-noarch-none-none.tar.zst"})";
    } else if (req.url.find("/v1/download/scene-tiny-") != std::string::npos) {
      for (int i = 0; i < 1000 && !open; ++i) // at most 10 s
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      r.status = 200;
      r.body = archive;
    } else {
      if (req.url.find("/v1/packages/missing-pkg/") != std::string::npos)
        ++missing;
      r.status = 404;
    }
    return r;
  }
};
class ToGated : public cvc::net::HttpClient {
public:
  explicit ToGated(GatedRegistry &r) : r_(r) {}
  cvc::net::HttpResponse send(const cvc::net::HttpRequest &req) override { return r_.send(req); }

private:
  GatedRegistry &r_;
};

} // namespace

int main() {
  cvc::app app;
  const std::string tag = std::to_string(CVC_GETPID());
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("cvcgl_ariadne_lod_" + tag);
  std::filesystem::create_directories(dir);
  const std::string mesh = (dir / "sphere.ply").string();
  const std::string tex = (dir / "checker.png").string();
  write_uv_sphere(mesh, 96, 48); // 9024 triangles: under lod_min_tris
  cvc::write_image(app, checker(256), tex);

  std::printf("== 1. lod: opts a node in (lod_auto off), or out, and says why it cannot ==\n");
  {
    LodPyramidCache cache(cvc::lod::pyramid_params(), LodPyramidCache::default_max_build_tris(),
                          cvc::lane_mode::deferred);
    gla::RealizeOptions opts;
    opts.lod = &cache;
    opts.lod_auto = false;
    SceneGraph sg(app, "lodopt");
    Scene scene;
    scene.nodes.push_back(sphere_node("plain", mesh, tex, true)); // says nothing: whole
    SceneNode asks = sphere_node("asks", mesh, tex, true);
    set_prop(asks, "lod", "true");
    scene.nodes.push_back(asks);
    SceneNode no = sphere_node("no", mesh, tex, false);
    set_prop(no, "lod", "false");
    scene.nodes.push_back(no);
    SceneNode box; // asks, but a primitive
    box.id = "box";
    box.type = "geometry";
    box.source_primitive = "box";
    set_prop(box, "lod", "true");
    scene.nodes.push_back(box);
    std::vector<std::string> warnings;
    auto realized = gla::realize_scene(sg, scene, "lodopt", &warnings, opts);
    auto is_lod = [&](const char *id) {
      return std::dynamic_pointer_cast<LodGraphicsNode>(sg.getGraphics(id)) != nullptr;
    };
    chk(!is_lod("plain") && is_lod("asks") && !is_lod("no") && !is_lod("box"),
        "with lod_auto off, only lod: true makes a ladder (9024 triangles, under lod_min_tris)");
    bool told = false;
    for (const std::string &w : warnings)
      told = told ||
             (w.find("'box'") != std::string::npos && w.find("primitive") != std::string::npos);
    chk(told && warnings.size() == 1, "a primitive that asks is told why it is drawn whole");
    chk(realized.lod_nodes.size() == 1, "one ladder in lod_nodes");

    // With lod_auto on (a relay room), lod: false still keeps a mesh whole.
    LodPyramidCache cache2(cvc::lod::pyramid_params(), LodPyramidCache::default_max_build_tris(),
                           cvc::lane_mode::deferred);
    gla::RealizeOptions autoOpts;
    autoOpts.lod = &cache2;
    autoOpts.lod_min_tris = 1000;
    SceneGraph sg2(app, "lodauto");
    Scene s2;
    s2.nodes.push_back(sphere_node("auto", mesh, tex, true));
    SceneNode off = sphere_node("off", mesh, tex, true);
    set_prop(off, "lod", "false");
    s2.nodes.push_back(off);
    auto r2 = gla::realize_scene(sg2, s2, "lodauto", nullptr, autoOpts);
    chk(std::dynamic_pointer_cast<LodGraphicsNode>(sg2.getGraphics("auto")) &&
            !std::dynamic_pointer_cast<LodGraphicsNode>(sg2.getGraphics("off")),
        "with lod_auto on, a textured, shaded mesh is a ladder and lod: false keeps one whole");
    (void)r2;
  }

  std::printf(
      "== 2. every rung wears the texture (shared), the shader, the opacity and the clip ==\n");
  {
    LodPyramidCache cache(cvc::lod::pyramid_params(), LodPyramidCache::default_max_build_tris(),
                          cvc::lane_mode::deferred);
    gla::RealizeOptions opts;
    opts.lod = &cache;
    opts.lod_auto = false;
    SceneGraph sg(app, "lodstyle");
    Scene scene;
    SceneNode n = sphere_node("globe", mesh, tex, true);
    set_prop(n, "lod", "true");
    n.has_opacity = true;
    n.opacity = 0.8f;
    n.clip.present = true;
    cvc::ariadne::SceneClipPlane cut; // keeps z >= -0.5
    cut.origin[2] = -0.5;
    n.clip.planes.push_back(cut);
    n.has_uv_transform = true;
    n.uv_flip_u = true;
    scene.nodes.push_back(n);
    std::vector<std::string> warnings;
    auto realized = gla::realize_scene(sg, scene, "lodstyle", &warnings, opts);
    sg.processEvents();
    auto lod = std::dynamic_pointer_cast<LodGraphicsNode>(sg.getGraphics("globe"));
    chk(lod != nullptr && warnings.empty(), "the textured, shaded, clipped node is a ladder");
    if (lod) {
      build_all(cache);
      sg.processEvents();
      chk(lod->rungCount() > 2, "its coarser rungs are built (" + std::to_string(lod->rungCount()) +
                                    " rungs, " + std::to_string(lod->rungTriangles(0)) + " to " +
                                    std::to_string(lod->rungTriangles(lod->rungCount() - 1)) +
                                    " triangles)");
      bool textured = true, shared = true, shaded = true, opacity = true, clipped = true,
           uvs = true;
      vtkTexture *t0 = texture_of(lod->rung(0));
      for (int k = 0; k < lod->rungCount(); ++k) {
        const std::shared_ptr<GeometryNode> g = lod->rung(k);
        textured = textured && g->hasTexture();
        shared = shared && t0 && texture_of(g) == t0;
        shaded = shaded && replacements(g) >= 1;
        vtkActor *a = vtkActor::SafeDownCast(g->prop());
        opacity = opacity && a && std::abs(a->GetProperty()->GetOpacity() - 0.8) < 1e-6;
        clipped = clipped && g->clipPlaneCount() >= 1;
        // flip_u reached the rung: where the file has u 0.25 (longitude -90, the point
        // (0, -1, 0)) the rung has 0.75, and none has the file's own
        if (const cvc::geometry *m = g->getGeometry()) {
          bool unflipped = false, flipped = false, near = false;
          for (std::size_t i = 0; i < m->const_points().size() && i < m->const_uvs().size(); ++i) {
            const auto &p = m->const_points()[i];
            if (std::abs(p[0]) < 1e-4 && p[1] < -0.9999 && std::abs(p[2]) < 1e-4) {
              near = true;
              unflipped = unflipped || std::abs(m->const_uvs()[i][0] - 0.25) < 1e-3;
              flipped = flipped || std::abs(m->const_uvs()[i][0] - 0.75) < 1e-3;
            }
          }
          uvs = uvs && !unflipped && (flipped || !near);
        }
      }
      chk(textured, "every rung has the texture");
      chk(shared, "every rung samples one vtkTexture (the GPU holds one copy)");
      chk(shaded, "every rung has the node's fragment splice");
      chk(opacity, "every rung has the node's opacity");
      chk(clipped, "the ladder's clip plane clips every rung");
      chk(uvs, "the uv: block (flip_u) reached every rung");
    }
    (void)realized;
  }

  std::printf("== 3. tick_scene selects the rungs and says which (lod_select) ==\n");
  {
    LodPyramidCache cache(cvc::lod::pyramid_params(), LodPyramidCache::default_max_build_tris(),
                          cvc::lane_mode::deferred);
    gla::RealizeOptions opts;
    opts.lod = &cache;
    opts.lod_auto = false;
    opts.lod_select = true;
    SceneGraph sg(app, "lodsel");
    sg.setDiagnosticChromeVisible(false);
    Scene scene;
    SceneNode n = sphere_node("globe", mesh, tex, true);
    set_prop(n, "lod", "true");
    scene.nodes.push_back(n);
    auto realized = gla::realize_scene(sg, scene, "lodsel", nullptr, opts);
    SceneRenderer sr(sg, 320, 240, /*offscreen=*/true);
    auto lod = std::dynamic_pointer_cast<LodGraphicsNode>(sg.getGraphics("globe"));
    std::vector<int> picked;
    for (double d : {1.15, 30.0, 300.0}) { // 0.15 radii off the surface, then far
      sr.setCamera(d, 0, 0, 0, 0, 0, 0, 0, 1, 40.0, 0.05, 2000.0);
      for (int i = 0; i < 4; ++i) // the build lands on a poll, then the selection settles
        gla::tick_scene(realized, sr.renderer(), 1.0 / 60);
      picked.push_back(lod ? lod->selectedRung() : -1);
    }
    const std::string key = lod ? lod->stateName("lod.rung") : std::string();
    chk(lod && lod->rungCount() > 2, "the cache was polled by tick_scene");
    chk(picked.size() == 3 && picked[0] == 0 && picked[1] > picked[0] && picked[2] >= picked[1],
        "near, rung 0; further, coarser (" + std::to_string(picked[0]) + ", " +
            std::to_string(picked[1]) + ", " + std::to_string(picked[2]) + ")");
    chk(lod && read_int(app, key, -9) == picked[2] &&
            read_int(app, lod->stateName("lod.rungs"), -9) == lod->rungCount(),
        "the node's lod.rung and lod.rungs keys say what it draws");
  }

  std::printf("== 4. a scaled node coarsens where its size on screen says ==\n");
  {
    cvc::lod::mesh_pyramid pyr;
    cvc::geometry g(app);
    pyr.rungs = {g, g, g};
    pyr.world_error_m = {0.0, 0.01, 0.05};
    SceneGraph sg(app, "lodscale");
    auto unit = sg.getGraphicsRoot()->addGraphicsChild<LodGraphicsNode>("unit");
    auto big = sg.getGraphicsRoot()->addGraphicsChild<LodGraphicsNode>("big");
    // the same ladder; one of them ten times the size, both at the origin's distance
    const cvc::geometry tri = [&] {
      cvc::geometry t(app);
      t.points() = {{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}};
      t.tris() = {{0, 1, 2}};
      return t;
    }();
    pyr.rungs = {tri, tri, tri};
    unit->setPyramid(pyr);
    big->setPyramid(pyr);
    big->setScale(10.0, 10.0, 10.0);
    sg.processEvents();
    chk(std::abs(big->worldScale() - 10.0) < 1e-9 && std::abs(unit->worldScale() - 1.0) < 1e-9,
        "worldScale is the transform's scale");
    cvc::lod::view_params v = cvc::lod::preset_view(cvc::lod::quality_preset::balanced);
    v.viewport_h_px = 800;
    v.tan_half_fov = std::tan(20.0 * kPi / 180.0);
    bool finer = false, never_coarser = true;
    for (double d = 5.0; d < 5000.0; d *= 1.25) {
      v.eye[0] = d + 10.0; // outside both
      unit->setRung(-1);
      big->setRung(-1);
      const int a = unit->select(v), b = big->select(v);
      never_coarser = never_coarser && b <= a;
      finer = finer || b < a;
    }
    chk(never_coarser && finer, "the ten-times node is never coarser than the unit one at a "
                                "distance, and finer at some");
  }

  std::printf(
      "== 5. offscreen: the ladder draws the whole mesh's picture, at several distances ==\n");
  {
    // A control first: can this build rasterise at all?
    SceneGraph csg(app, "lodctl");
    csg.setDiagnosticChromeVisible(false);
    Scene cs;
    cs.nodes.push_back(sphere_node("c", mesh, tex, false));
    auto cr = gla::realize_scene(csg, cs, "lodctl");
    SceneRenderer csr(csg, 64, 64, true);
    csr.setBackground(0, 0, 0);
    csr.setCamera(4, 0, 0, 0, 0, 0, 0, 0, 1, 40.0, 0.05, 100.0);
    const bool raster = stats_of(csr.frameRGB()).lit > 0;
    (void)cr;
    if (!raster) {
      std::printf("skip  this build cannot rasterise offscreen\n");
    } else {
      auto make = [&](const char *prefix, bool ladder, LodPyramidCache *cache, SceneGraph &sg) {
        Scene s;
        SceneNode n = sphere_node("globe", mesh, tex, true);
        if (ladder)
          set_prop(n, "lod", "true");
        s.nodes.push_back(n);
        gla::RealizeOptions o;
        o.lod = cache;
        o.lod_auto = false;
        o.lod_select = cache != nullptr;
        return gla::realize_scene(sg, s, prefix, nullptr, o);
      };
      LodPyramidCache cache(cvc::lod::pyramid_params(), LodPyramidCache::default_max_build_tris(),
                            cvc::lane_mode::deferred);
      SceneGraph lsg(app, "lodpic"), psg(app, "plainpic");
      lsg.setDiagnosticChromeVisible(false);
      psg.setDiagnosticChromeVisible(false);
      auto lr = make("lodpic", true, &cache, lsg);
      auto pr = make("plainpic", false, nullptr, psg);
      SceneRenderer lsr(lsg, 256, 256, true), psr(psg, 256, 256, true);
      lsr.setBackground(0, 0, 0);
      psr.setBackground(0, 0, 0);
      auto lod = std::dynamic_pointer_cast<LodGraphicsNode>(lsg.getGraphics("globe"));
      int last = -1;
      bool alike = true, coarser = true;
      for (double d : {2.5, 8.0, 25.0, 80.0}) {
        for (SceneRenderer *r : {&lsr, &psr})
          r->setCamera(d * 0.6, -d * 0.8, d * 0.2, 0, 0, 0, 0, 0, 1, 40.0, 0.05, 2000.0);
        for (int i = 0; i < 4; ++i)
          gla::tick_scene(lr, lsr.renderer(), 1.0 / 60);
        gla::tick_scene(pr, psr.renderer(), 1.0 / 60);
        const std::vector<unsigned char> a = lsr.frameRGB(), b = psr.frameRGB();
        const int rung = lod ? lod->selectedRung() : -1;
        const double diff = differing(a, b, 60);
        const frame_stats sa = stats_of(a);
        std::printf("      at %5.1f radii: rung %d (%llu triangles), %ld lit px, %.3f differ, "
                    "mean (%.0f %.0f %.0f)\n",
                    d, rung, lod ? (unsigned long long)lod->rungTriangles(std::max(0, rung)) : 0ull,
                    sa.lit, diff, sa.mean[0], sa.mean[1], sa.mean[2]);
        alike = alike && sa.lit > 0 && diff < 0.02;
        coarser = coarser && rung >= last;
        last = rung;
      }
      chk(alike, "at every distance the ladder's picture is the whole mesh's (under 2% of pixels "
                 "differ)");
      chk(coarser && last > 0, "it draws coarser rungs as the camera backs off");

      // Frame time: 64 of them far off, laddered and whole.
      auto field = [&](const char *prefix, bool ladder, LodPyramidCache *cache, SceneGraph &sg) {
        Scene s;
        for (int i = 0; i < 64; ++i) {
          SceneNode n = sphere_node("s" + std::to_string(i), mesh, tex, true);
          if (ladder)
            set_prop(n, "lod", "true");
          n.has_transform = true;
          n.position[0] = float(3 * (i % 8));
          n.position[1] = float(3 * (i / 8));
          s.nodes.push_back(n);
        }
        gla::RealizeOptions o;
        o.lod = cache;
        o.lod_auto = false;
        o.lod_select = cache != nullptr;
        return gla::realize_scene(sg, s, prefix, nullptr, o);
      };
      SceneGraph fl(app, "lodfield"), fp(app, "plainfield");
      fl.setDiagnosticChromeVisible(false);
      fp.setDiagnosticChromeVisible(false);
      auto flr = field("lodfield", true, &cache, fl);
      auto fpr = field("plainfield", false, nullptr, fp);
      SceneRenderer flsr(fl, 480, 270, true), fpsr(fp, 480, 270, true);
      for (SceneRenderer *r : {&flsr, &fpsr})
        r->setCamera(10.5, -160, 40, 10.5, 10.5, 0, 0, 0, 1, 40.0, 0.5, 2000.0);
      auto time_frames = [](SceneRenderer &r, gla::RealizedScene &rs, int n) {
        for (int i = 0; i < 4; ++i) { // warm: shaders compiled, rungs chosen and uploaded
          gla::tick_scene(rs, r.renderer(), 1.0 / 60);
          r.render();
        }
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < n; ++i) {
          gla::tick_scene(rs, r.renderer(), 1.0 / 60);
          r.render();
        }
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                   .count() /
               n;
      };
      const double msL = time_frames(flsr, flr, 30), msP = time_frames(fpsr, fpr, 30);
      std::uint64_t drawn = 0, full = 0;
      for (const auto &w : flr.lod_nodes)
        if (auto l = w.lock()) {
          drawn += l->rungTriangles(std::max(0, l->selectedRung()));
          full += l->rungTriangles(0);
        }
      std::printf("      64 spheres far off: %.2f ms a frame laddered, %.2f ms whole; %llu of %llu "
                  "triangles drawn\n",
                  msL, msP, (unsigned long long)drawn, (unsigned long long)full);
      chk(full > 0 && drawn * 4 < full, "far off, the ladders draw under a quarter of the "
                                        "triangles");
    }
  }

  std::printf(
      "== 6. lod: { rungs }: a quadtree of subtrees, each rung made when first chosen ==\n");
  {
    // tile: rung 0 its four quarters (q0 a ladder of its own: rung 0 four eighths, rung 1 itself),
    // rung 1 itself whole, rung 2 nothing. Each quarter a small textured sphere.
    auto ball = [&](const std::string &id, float x, float y, float r) {
      SceneNode n = sphere_node(id, mesh, tex, false);
      n.has_transform = true;
      n.position[0] = x;
      n.position[1] = y;
      n.scale[0] = n.scale[1] = n.scale[2] = r;
      return n;
    };
    SceneNode tile;
    tile.id = "tile";
    tile.type = "group";
    tile.lod_errors = {0.0, 0.02, 2.0};
    SceneNode q0;
    q0.id = "q0";
    q0.type = "group";
    q0.lod_errors = {0.0, 0.01};
    q0.has_transform = true;
    q0.position[0] = -0.5f;
    q0.position[1] = -0.5f;
    q0.lod_rung = 0;
    for (int i = 0; i < 4; ++i) {
      SceneNode e =
          ball("e" + std::to_string(i), (i % 2) * 0.5f - 0.25f, (i / 2) * 0.5f - 0.25f, 0.2f);
      e.lod_rung = 0;
      q0.children.push_back(e);
    }
    SceneNode q0self = ball("q0self", 0.0f, 0.0f, 0.45f);
    q0self.lod_rung = 1;
    q0.children.push_back(q0self);
    tile.children.push_back(q0);
    for (int i = 1; i < 4; ++i) {
      SceneNode q =
          ball("q" + std::to_string(i), (i % 2) * 1.0f - 0.5f, (i / 2) * 1.0f - 0.5f, 0.45f);
      q.lod_rung = 0;
      if (i == 1)
        q.visible_default = false; // its own visible: false, kept through every switch
      tile.children.push_back(q);
    }
    SceneNode whole = ball("whole", 0.0f, 0.0f, 0.95f);
    whole.lod_rung = 1;
    tile.children.push_back(whole);
    SceneNode always; // no rung: always drawn
    always.id = "always";
    always.type = "group";
    tile.children.push_back(always);

    gla::RealizeOptions opts;
    opts.lod_select = true; // no cache: no mesh ladders, only this one
    SceneGraph sg(app, "lodtree");
    sg.setDiagnosticChromeVisible(false);
    Scene scene;
    scene.nodes.push_back(tile);
    std::vector<std::string> warnings;
    auto realized = gla::realize_scene(sg, scene, "lodtree", &warnings, opts);
    auto g = std::dynamic_pointer_cast<cvc::gl::LodGroupNode>(sg.getGraphics("tile"));
    auto attached = [](const std::shared_ptr<cvc::gl::GraphicsNode> &parent,
                       const std::string &id) {
      if (!parent)
        return false;
      for (const auto &c : parent->getGraphicsChildren())
        if (c->getName() == id)
          return true;
      return false;
    };
    chk(g && warnings.empty(), "the tile is a LodGroupNode");
    if (g) {
      chk(g->rungCount() == 3 && g->rungRealized(1) && !g->rungRealized(0) &&
              g->selectedRung() == 1,
          "at first its coarsest rung with nodes is made and drawn, the finer one not made");
      chk(attached(g, "whole") && !attached(g, "q2") && attached(g, "always"),
          "the whole tile is drawn, its quarters do not exist yet, a child of no rung is there");
      SceneRenderer sr(sg, 320, 240, /*offscreen=*/true);
      auto look = [&](double ex, double ey, double ez) {
        sr.setCamera(ex, ey, ez, ex, ey, 0, 0, 1, 0, 40.0, 0.01, 2000.0);
        for (int i = 0; i < 3; ++i)
          gla::tick_scene(realized, sr.renderer(), 1.0 / 60);
      };
      look(-0.5, -0.5, 0.8); // close over q0
      auto q0n = std::dynamic_pointer_cast<cvc::gl::LodGroupNode>(
          g->rungNodes(0).empty() ? nullptr : g->rungNodes(0)[0]);
      chk(g->selectedRung() == 0 && g->rungRealized(0) && attached(g, "q2") &&
              !attached(g, "whole"),
          "near, the quarters are made and drawn and the whole tile is put away");
      chk(q0n && q0n->getName() == "q0" && q0n->selectedRung() == 0 && attached(q0n, "e3"),
          "q0, a ladder of its own made with its rung, draws its eighths this close");
      bool q1hidden = false;
      for (const auto &c : g->getGraphicsChildren())
        if (c->getName() == "q1")
          q1hidden = !c->isVisible();
      chk(q1hidden, "q1's own visible: false holds in a rung");
      std::shared_ptr<GeometryNode> e3;
      if (q0n)
        for (const auto &c : q0n->getGraphicsChildren())
          if (c->getName() == "e3")
            e3 = std::dynamic_pointer_cast<GeometryNode>(c);
      chk(e3 && e3->hasTexture(), "a rung made late reads its texture then");
      look(0.0, 0.0, 60.0); // back off
      chk(g->selectedRung() == 1 && attached(g, "whole") && !attached(g, "q2") &&
              g->rungRealized(0),
          "further, the whole tile again; the quarters kept, put away");
      look(0.0, 0.0, 1500.0); // far off
      chk(g->selectedRung() == 2 && !attached(g, "whole") && !attached(g, "q0") &&
              attached(g, "always"),
          "far off, its empty rung: nothing of it drawn but the child of no rung");
      look(-0.5, -0.5, 0.8); // and back
      bool q1still = false;
      for (const auto &c : g->getGraphicsChildren())
        if (c->getName() == "q1")
          q1still = !c->isVisible();
      chk(g->selectedRung() == 0 && q1still, "near again: the quarters come back as they were");
      chk(read_int(app, g->stateName("lod.rung"), -9) == 0 &&
              read_int(app, g->stateName("lod.rungs"), -9) == 3,
          "its lod.rung and lod.rungs keys say what it draws");
    }
  }

  std::printf(
      "== 7. a rung's cvcpkg:// texture: it waits for its package, then draws with it ==\n");
  {
    const std::string cache = (dir / "cache").string();
    set_env("CVC_DATA_CACHE", cache.c_str());
    set_env("CVCPKG_URL", "https://registry.test/");
    std::ifstream png(tex, std::ios::binary);
    const std::string png_bytes((std::istreambuf_iterator<char>(png)),
                                std::istreambuf_iterator<char>());
    auto registry = std::make_unique<GatedRegistry>(); // outlives the app and its loads
    registry->archive =
        cvc::archive::gzip(cvc::archive::pack_tar({{"share/tiles/fine.png", png_bytes}}));
    registry->sha =
        cvc::sha256_hex(reinterpret_cast<const unsigned char *>(registry->archive.data()),
                        registry->archive.size());
    {
      cvc::app app2;
      cvc::net::set_http_client(app2, std::make_unique<ToGated>(*registry));
      cvc::ariadne::DataStore::of(app2)->set_network(nullptr);
      SceneNode tile;
      tile.id = "tile";
      tile.type = "group";
      tile.lod_errors = {0.0, 0.05};
      SceneNode fine =
          sphere_node("fine", mesh, "cvcpkg://cy-pca/scene-tiny/share/tiles/fine.png", false);
      fine.lod_rung = 0;
      tile.children.push_back(fine);
      SceneNode coarse = sphere_node("coarse", mesh, tex, false);
      coarse.lod_rung = 1;
      tile.children.push_back(coarse);
      gla::RealizeOptions opts;
      opts.lod_select = true;
      SceneGraph sg(app2, "lodpkg");
      sg.setDiagnosticChromeVisible(false);
      Scene scene;
      scene.nodes.push_back(tile);
      auto realized = gla::realize_scene(sg, scene, "lodpkg", nullptr, opts);
      auto g = std::dynamic_pointer_cast<cvc::gl::LodGroupNode>(sg.getGraphics("tile"));
      SceneRenderer sr(sg, 320, 240, /*offscreen=*/true);
      sr.setCamera(1.6, 0, 0, 0, 0, 0, 0, 0, 1, 40.0, 0.01, 2000.0);
      for (int i = 0; i < 5; ++i)
        gla::tick_scene(realized, sr.renderer(), 1.0 / 60);
      chk(g && g->selectedRung() == 1 && !g->rungRealized(0),
          "near, while its package is being fetched, the finer rung waits and the coarser draws");
      registry->open = true;
      for (int i = 0; i < 500 && g && g->selectedRung() != 0; ++i) {
        gla::tick_scene(realized, sr.renderer(), 1.0 / 60);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
      std::shared_ptr<GeometryNode> f;
      if (g)
        for (const auto &c : g->getGraphicsChildren())
          if (c->getName() == "fine")
            f = std::dynamic_pointer_cast<GeometryNode>(c);
      chk(g && g->selectedRung() == 0 && f && f->hasTexture(),
          "once it is in, the finer rung is made and drawn, wearing the package's texture");

      // A package the registry does not have: asked for once, not every frame, and its rung gives
      // way to the finest coarser one that can be drawn (here its own tile, not the empty group
      // made at first).
      SceneNode lad;
      lad.id = "lad";
      lad.type = "group";
      lad.lod_errors = {0.0, 0.05, 50.0};
      SceneNode gone =
          sphere_node("gone", mesh, "cvcpkg://cy-pca/missing-pkg/share/x/fine.png", false);
      gone.lod_rung = 0;
      lad.children.push_back(gone);
      SceneNode own = sphere_node("own", mesh, tex, false);
      own.lod_rung = 1;
      lad.children.push_back(own);
      SceneNode none;
      none.id = "none";
      none.type = "group";
      none.lod_rung = 2;
      lad.children.push_back(none);
      SceneGraph sg3(app2, "lodgone");
      Scene s3;
      s3.nodes.push_back(lad);
      auto r3 = gla::realize_scene(sg3, s3, "lodgone", nullptr, opts);
      auto l = std::dynamic_pointer_cast<cvc::gl::LodGroupNode>(sg3.getGraphics("lad"));
      SceneRenderer sr3(sg3, 320, 240, /*offscreen=*/true);
      sr3.setCamera(1.6, 0, 0, 0, 0, 0, 0, 0, 1, 40.0, 0.01, 2000.0);
      for (int i = 0; i < 60; ++i) {
        gla::tick_scene(r3, sr3.renderer(), 1.0 / 60);
        if (i % 10 == 0)
          std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
      chk(l && l->selectedRung() == 1 && l->rungRealized(1) && !l->rungRealized(0),
          "its package failed: the ladder draws its own tile, the finest rung it can");
      chk(registry->missing.load() >= 1 && registry->missing.load() <= 2,
          "the missing package was asked for " + std::to_string(registry->missing.load()) +
              " time(s) in 60 frames, not every frame");
    }
    set_env("CVC_DATA_CACHE", nullptr);
    set_env("CVCPKG_URL", nullptr);
  }

  std::printf("== 8. a ladder's distance in its own frame; a hidden or put-away one is not chosen "
              "for ==\n");
  {
    SceneGraph sg(app, "lodframe");
    auto g = sg.getGraphicsRoot()->addGraphicsChild<cvc::gl::LodGroupNode>("thin");
    g->setRungErrors({0.0, 0.01});
    g->setBounds(cvc::bounding_box(-10, -0.1, -0.1, 10, 0.1, 0.1)); // a thin box ...
    g->setRotation(0, 0, 45); // ... turned: its world box is wide
    sg.processEvents();
    cvc::lod::view_params v = cvc::lod::preset_view(cvc::lod::quality_preset::balanced);
    v.viewport_h_px = 800;
    v.tan_half_fov = std::tan(20.0 * kPi / 180.0);
    const double c = std::cos(kPi / 4), sn = std::sin(kPi / 4);
    auto at = [&](double x, double y) { // a point of the box's own frame, in the world
      v.eye[0] = c * x - sn * y;
      v.eye[1] = sn * x + c * y;
      v.eye[2] = 0.0;
    };
    at(0.0, 8.0); // 8 off its side: inside a sphere round its world box, far from the box itself
    chk(g->want(v) == 1, "8 units off a thin box's side it wants its coarse rung");
    at(9.5, 0.3);
    chk(g->want(v) == 0, "just off its end it wants its finest");
    chk(g->drawn(), "shown and in the graph: drawn");
    g->setVisible(false);
    chk(!g->drawn(), "hidden: not drawn, so not chosen for");
    g->setVisible(true);
    auto inner = g->addGraphicsChild<cvc::gl::LodGroupNode>("inner");
    chk(inner->drawn(), "a ladder under it: drawn");
    g->removeGraphicsChild(inner); // as a rung put away
    chk(!inner->drawn(), "put away (no parent up to the root): not drawn");

    // In a realized scene: a hidden ladder makes nothing when the camera comes near.
    SceneNode tile;
    tile.id = "hid";
    tile.type = "group";
    tile.visible_default = false;
    tile.lod_errors = {0.0, 0.05};
    SceneNode fine = sphere_node("fine", mesh, tex, false);
    fine.lod_rung = 0;
    tile.children.push_back(fine);
    SceneNode coarse = sphere_node("coarse", mesh, tex, false);
    coarse.lod_rung = 1;
    tile.children.push_back(coarse);
    gla::RealizeOptions opts;
    opts.lod_select = true;
    SceneGraph sg2(app, "lodhidden");
    Scene scene;
    scene.nodes.push_back(tile);
    auto realized = gla::realize_scene(sg2, scene, "lodhidden", nullptr, opts);
    sg2.processEvents();
    auto h = std::dynamic_pointer_cast<cvc::gl::LodGroupNode>(sg2.getGraphics("hid"));
    SceneRenderer sr(sg2, 160, 120, /*offscreen=*/true);
    sr.setCamera(1.3, 0, 0, 0, 0, 0, 0, 0, 1, 40.0, 0.01, 100.0);
    for (int i = 0; i < 3; ++i)
      gla::tick_scene(realized, sr.renderer(), 1.0 / 60);
    chk(h && h->selectedRung() == 1 && !h->rungRealized(0),
        "a hidden ladder, the camera near: its finer rung is not made");
  }

  std::filesystem::remove_all(dir);
  std::printf("\n%s: %d failed\n", g_failed ? "FAIL" : "PASS", g_failed);
  return g_failed ? 1 : 0;
}
