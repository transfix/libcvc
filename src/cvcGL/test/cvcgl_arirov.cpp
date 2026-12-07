// cvcgl_arirov — arirov (cvc://apps/arirov/main.ari, docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md
// §5, AR1) through AriRuntime, as arigl runs it, with a scripted run of each tool on a fixture
// (§5.3):
//   - the app loads without warnings: the data browser empty, no current dataset, the main view
//     empty, the Jobs window's rows there;
//   - a volume, a surface and contours open into datasets (arirov-load, the app's way in for a
//     script), each listed with its kind, and the first of each kind current: data.volume holds
//     the volume itself (one pointer with the dataset's, the main view's raycast and the volume
//     grid's), data.geometry the surface, and the contour tiler's node reads the contours;
//   - rename, show and hide (the main view's node follows the row), save (through the app's
//     encoders) and close (the dataset and its memory go; another of its kind is current);
//   - each data tool's run (filters, material classes, Tight Cocone, pockets and tunnels,
//     secondary structures) ends in a new dataset named for the tool and its input, and a filtered
//     volume is made current in place of its input;
//   - each node tool on the same fixtures: GenSeg (the volume grid's segmentation, its seeds a
//     point-classes file), the contour tiler on the current contours, the skeleton (mesh_lab) and
//     the LBIE mesh (fe_lab) on files of their own.
// Offscreen; skips where nothing rasterises unless CVC_REQUIRE_RENDER=1.

#include "streaming_test_util.h"

#include <boost/any.hpp>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/data.h>
#include <cvc/core/app.h>
#include <cvc/geometry/contours.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/geometry_file_io.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#include <cvc/state/state.h>
#include <cvc/volume/point_classes.h>
#include <cvc/volume/volume.h>
#include <cvc/volume/volume_file_io.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using cvcgl_test::check;

namespace {

constexpr int kWidth = 1280, kHeight = 800;
constexpr double kDt = 1.0 / 30.0;
constexpr double kPi = 3.14159265358979323846;

std::string val(cvc::app &app, const std::string &path) {
  cvc::state *s = cvc::state::instance(app).findThroughLinks(path);
  return s ? s->value() : std::string();
}

template <class T> std::shared_ptr<const T> held_at(cvc::app &app, const std::string &path) {
  cvc::state *s = cvc::state::instance(app).findThroughLinks(path);
  if (!s)
    return nullptr;
  const boost::any d = s->data();
  if (const auto *p = boost::any_cast<std::shared_ptr<const T>>(&d))
    return *p;
  return nullptr;
}

// The fixtures, in a directory of their own: a ball's density (24^3, 0 outside, up to 200 at its
// centre), a ball's surface (a UV sphere), contours (two circles a slice apart, then a smaller one)
// and GenSeg's seeds (one point inside the ball, one outside).
struct Fixtures {
  fs::path dir;
  std::string volume, surface, contours, seeds;
  explicit Fixtures(cvc::app &app) {
    dir = fs::temp_directory_path() / ("cvcgl_arirov_" + std::to_string(std::rand()));
    fs::create_directories(dir);
    cvc::volume v(app, cvc::dimension(24, 24, 24), cvc::Float);
    for (int z = 0; z < 24; ++z)
      for (int y = 0; y < 24; ++y)
        for (int x = 0; x < 24; ++x) {
          const double r = std::sqrt((x - 11.5) * (x - 11.5) + (y - 11.5) * (y - 11.5) +
                                     (z - 11.5) * (z - 11.5));
          v(x, y, z, r < 8.0 ? 200.0 * (1.0 - r / 10.0) : 0.0);
        }
    volume = (dir / "ball.rawiv").generic_string();
    cvc::writeVolumeFile(app, v, volume);

    cvc::geometry g(app);
    const int lat = 10, lon = 16;
    g.points().push_back({{0.0, 0.0, 10.0}});
    for (int i = 1; i < lat; ++i)
      for (int j = 0; j < lon; ++j) {
        const double th = kPi * i / lat, ph = 2.0 * kPi * j / lon;
        g.points().push_back({{10.0 * std::sin(th) * std::cos(ph),
                               10.0 * std::sin(th) * std::sin(ph), 10.0 * std::cos(th)}});
      }
    g.points().push_back({{0.0, 0.0, -10.0}});
    const auto at = [&](int i, int j) {
      return static_cast<unsigned int>(1 + (i - 1) * lon + (j % lon));
    };
    const unsigned int south = static_cast<unsigned int>(g.points().size() - 1);
    for (int j = 0; j < lon; ++j) {
      g.tris().push_back({{0u, at(1, j), at(1, j + 1)}});
      for (int i = 1; i < lat - 1; ++i) {
        g.tris().push_back({{at(i, j), at(i + 1, j), at(i + 1, j + 1)}});
        g.tris().push_back({{at(i, j), at(i + 1, j + 1), at(i, j + 1)}});
      }
      g.tris().push_back({{at(lat - 1, j), south, at(lat - 1, j + 1)}});
    }
    surface = (dir / "ball.off").generic_string();
    cvc::write_geometry(app, g, surface);

    cvc::contour_stack c;
    const auto circle = [](double r) {
      std::vector<double> xy;
      for (int k = 0; k < 24; ++k)
        xy.insert(xy.end(), {r * std::cos(2 * kPi * k / 24), r * std::sin(2 * kPi * k / 24)});
      return xy;
    };
    c.add(0, "cell", circle(6.0));
    c.add(1, "cell", circle(5.0));
    c.add(2, "cell", circle(3.0));
    contours = (dir / "cell.cvcc").generic_string();
    cvc::write_contours(app, c, contours);

    cvc::point_classes pc;
    pc.add("ball", 12, 12, 12);
    pc.add("outside", 1, 1, 1);
    pc.add("outside", 22, 22, 22);
    seeds = (dir / "seeds.vgr").generic_string();
    cvc::write_point_classes(app, pc, seeds);
  }
  ~Fixtures() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

std::string dsl_string(const std::string &s) { return "\"" + s + "\""; }

} // namespace

int main() {
  const bool require = std::getenv("CVC_REQUIRE_RENDER") != nullptr;
#ifndef CVC_ENABLE_IMGUI
  std::printf("SKIP: no ImGui\n");
  return require ? 1 : 0;
#else
  const fs::path src = fs::path(__FILE__).parent_path().parent_path().parent_path();
  const fs::path doc = src / "cvc" / "ariadne" / "apps" / "arirov" / "main.ari";
  cvc::app app;
  app.properties("system.log_verbosity", "0");
  {
    cvc::app probe;
    if (!cvcgl_test::renderAvailable(probe))
      return cvcgl_test::finish("cvcgl_arirov");
  }
  cvc::gl::SceneGraph sg(app, "rov");
  sg.setDiagnosticChromeVisible(false);
  cvc::gl::SceneRenderer view(sg, kWidth, kHeight, /*offscreen=*/true, "main");
  cvc::gl::CameraController cam(view);
  cvc::gl::ImGuiOverlay ui(view);
  if (!ui.enabled()) {
    std::printf("SKIP: no ImGui overlay\n");
    return require ? 1 : 0;
  }
  ui.attachCamera(cam);
  ui.setVisible(true);
  ui.setFixedDeltaTime(static_cast<float>(kDt));

  cvc::gl::ariadne::AriRuntime rt(view, cam, ui);
  rt.add_component_path((src / "cvc" / "ariadne").string());
  for (const std::string &w : rt.load(doc.string()))
    check(false, "arirov loads without warnings", w);

  const std::string p = sg.getStatePrefix() + ".";
  const auto key = [&](const std::string &k) { return val(app, p + k); };
  const auto step_until = [&](const std::function<bool()> &done, double seconds) {
    const auto t0 = std::chrono::steady_clock::now();
    while (!done()) {
      if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() > seconds)
        return false;
      rt.step(kDt);
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    rt.step(kDt);
    return true;
  };
  const auto run = [&](const std::string &program) {
    rt.run_program(program);
    rt.step(kDt);
    rt.step(kDt);
  };
  const auto rows = [&] { return std::atoi(key("app.sets.count").c_str()); };
  const auto row = [&](int i, const std::string &f) {
    return key("app.sets." + std::to_string(i) + "." + f);
  };
  // The row named NAME, or -1.
  const auto row_named = [&](const std::string &name) {
    for (int i = 0; i < rows(); ++i)
      if (row(i, "name") == name)
        return i;
    return -1;
  };
  const auto store = cvc::ariadne::DataStore::of(app);

  rt.step(kDt);
  check(rows() == 0, "it opens with no datasets");
  check(key("app.current.volume").empty() && key("app.current.geometry").empty(),
        "and nothing current");
  check(store->resolve(p + "data.volume").empty(), "the volume tools have no input yet");
  check(key("app.jobs.count") == "10", "the Jobs window lists every tool");
  for (const char *out : {"vf_out", "mc_out", "tc_out", "pt_out", "ss_out"})
    check(key(std::string("data.") + out + ".status") == "ready",
          std::string("the output dataset ") + out + " is there");

  // ---- opening ------------------------------------------------------------------------------
  Fixtures fx(app);
  run("(arirov-load " + dsl_string(fx.volume) + ")");
  run("(arirov-load " + dsl_string(fx.surface) + ")");
  run("(arirov-load " + dsl_string(fx.contours) + ")");
  check(rows() == 3, "three datasets listed", key("app.sets.count"));
  step_until([&] { return row(0, "kind") != "" && row(1, "kind") != "" && row(2, "kind") != ""; },
             120);
  check(row(0, "name") == "ball" && row(0, "kind") == "volume", "the volume, by its file's name",
        row(0, "name") + " " + row(0, "kind") + " " + key("data.d0.error"));
  check(row(1, "kind") == "geometry" && row(1, "name") == "ball 2", "the surface, named apart",
        row(1, "name") + " " + row(1, "kind") + " " + key("data.d1.error"));
  check(row(2, "kind") == "contours", "the contours", row(2, "kind") + " " + key("data.d2.error"));
  check(key("app.current.volume") == "d0" && key("app.current.geometry") == "d1" &&
            key("app.current.contours") == "d2",
        "the first of each kind is current");
  const auto ball = held_at<cvc::volume>(app, p + "data.d0.volume");
  check(ball && held_at<cvc::volume>(app, p + "data.volume.volume") == ball,
        "data.volume holds the current volume itself: no copy");
  step_until(
      [&] { return held_at<cvc::volume>(app, p + "graphics.root.children.render.volume") == ball; },
      30);
  check(held_at<cvc::volume>(app, p + "graphics.root.children.render.volume") == ball,
        "the main view's raycast shows it", key("graphics.root.children.render.source.status"));
  check(held_at<cvc::volume>(app, p + "graphics.root.children.grid.grid.volume") == ball,
        "so does the volume grid");
  check(held_at<cvc::geometry>(app, p + "data.geometry.geometry") ==
            held_at<cvc::geometry>(app, p + "data.d1.geometry"),
        "data.geometry holds the current surface itself");
  check(held_at<cvc::contour_stack>(app, p + "data.contours.contours") ==
            held_at<cvc::contour_stack>(app, p + "data.d2.contours"),
        "data.contours, which the contour tiler's node follows, holds the current contours");

  // ---- rename, show and hide, save ----------------------------------------------------------
  run("(arirov-rename \"d1\" \"sphere\")");
  check(row(1, "name") == "sphere" && key("app.pick.geometry") == "sphere",
        "Rename changes the label, and the current surface's combo follows");
  run("(arirov-rename \"d1\" \"ball\")");
  check(row(1, "name") == "ball 2", "a name taken is made apart", row(1, "name"));
  run("(state-set \"app.sets.1.shown\" \"0\")");
  check(key("app.slot.1.shown") == "0", "the main view's node follows the row's Show");
  run("(state-set \"app.sets.1.shown\" \"1\")");
  run("(arirov-save \"d1\" " + dsl_string((fx.dir / "saved.off").generic_string()) + ")");
  check(fs::exists(fx.dir / "saved.off"), "Save writes the surface through the mesh encoder",
        key("app.ui.alert_text"));
  run("(arirov-save \"d0\" " + dsl_string((fx.dir / "saved.rawiv").generic_string()) + ")");
  check(fs::exists(fx.dir / "saved.rawiv"), "and the volume", key("app.ui.alert_text"));

  // ---- the data tools -----------------------------------------------------------------------
  // Each run ends in a new dataset (the component's step puts the result in its output dataset,
  // and the app takes it from there).
  const auto ran = [&](const std::string &what, const std::string &program, const std::string &job,
                       const std::string &name, int new_rows, double seconds) {
    const int before = rows();
    run(program);
    const bool done = step_until([&] { return rows() >= before + new_rows; }, seconds);
    check(done, what + ": its result is a dataset of its own",
          key(job + ".status") + " " + key("app.status"));
    const int i = row_named(name);
    check(i >= 0, what + ": named '" + name + "'", i >= 0 ? "" : row(rows() - 1, "name"));
    return i;
  };
  int f = ran("Filters",
              "(begin (state-set \"volume_filters.radius\" \"1\") "
              "(volume-filters-run \"volume_filters\" \"volume\"))",
              "volume_filters.job", "filtered ball", 1, 300);
  if (f >= 0) {
    const std::string slot = row(f, "slot");
    check(row(f, "kind") == "volume" && key("app.current.volume") == slot,
          "the filtered volume is current, in place of its input");
    check(row(0, "shown") == "0", "and its input is hidden in the main view");
    check(held_at<cvc::volume>(app, p + "data.volume.volume") ==
              held_at<cvc::volume>(app, p + "data." + slot + ".volume"),
          "the volume tools now take it");
  }
  ran("Material classes", "(material-classes-run \"material_classes\" \"volume\")",
      "material_classes", "material classes of filtered ball", 1, 300);
  int tc = ran("Tight Cocone", "(tight-cocone-run \"tight_cocone\" \"geometry\" \"geometry\")",
               "tight_cocone", "Tight Cocone of ball 2", 1, 300);
  if (tc >= 0) {
    const auto made = held_at<cvc::geometry>(app, p + "data." + row(tc, "slot") + ".geometry");
    check(made && !made->const_tris().empty(), "Tight Cocone's surface has triangles");
  }
  ran("Pockets and tunnels", "(pocket-tunnel-run \"pocket_tunnel\" \"geometry\" \"geometry\")",
      "pocket_tunnel", "pockets of ball 2", 1, 300);
  ran("Secondary structures",
      "(secondary-structures-run \"secondary_structures\" \"geometry\" \"geometry\")",
      "secondary_structures", "helices of ball 2", 3, 300);
  check(row_named("sheets of ball 2") >= 0 && row_named("skeleton of ball 2") >= 0,
        "Secondary structures: its sheets and skeleton too");

  // ---- the node tools -----------------------------------------------------------------------
  const std::string grid = "graphics.root.children.grid.grid.";
  run("(begin (data-load \"seeds\" " + dsl_string(fx.seeds) + " \"point_classes\") (state-set \"" +
      grid + "source.points\" \"data.seeds.classes\"))");
  step_until([&] { return key("data.seeds.status") == "ready"; }, 60);
  run("(state-set \"" + grid + "request\" \"segment\")");
  const bool segmented = step_until(
      [&] { return key(grid + "busy") == "0" && !key(grid + "segment.info.labelled").empty(); },
      300);
  check(segmented, "GenSeg segments the current volume from its seeds",
        key(grid + "status") + " " + key(grid + "segment.warnings"));

  const std::string tiler = "graphics.root.children.contours.tiler.";
  step_until([&] { return std::atoi(key(tiler + "info.contours").c_str()) > 0; }, 60);
  run("(state-set \"" + tiler + "request\" \"tile\")");
  const bool tiled = step_until(
      [&] {
        return key(tiler + "busy") == "0" && std::atoi(key(tiler + "info.triangles").c_str()) > 0;
      },
      300);
  check(tiled, "the contour tiler tiles the current contours", key(tiler + "status"));

  if (sg.getGraphics("mesh")) {
    const std::string mesh = "graphics.root.children.mesh.mesh_ops.";
    run("(begin (state-set \"" + mesh + "source.file\" " + dsl_string(fx.surface) +
        ") (state-set \"" + mesh + "request\" \"load\"))");
    step_until([&] { return std::atoi(key(mesh + "stats.faces").c_str()) > 0; }, 120);
    run("(state-set \"" + mesh + "request\" \"skeleton\")");
    const bool skeleton = step_until(
        [&] {
          return key(mesh + "skeleton.busy") == "0" && !key(mesh + "skeleton.info.points").empty();
        },
        300);
    check(skeleton, "the skeleton of the mesh tools' mesh", key(mesh + "skeleton.status"));
  } else {
    std::printf("  (no mesh_lab in this build: the skeleton is not run)\n");
  }
  if (sg.getGraphics("domain")) {
    const std::string fe = "graphics.root.children.domain.fe.";
    run("(begin (state-set \"" + fe + "source.type\" \"volume\") (state-set \"" + fe +
        "source.file\" " + dsl_string(fx.volume) + ") (state-set \"" + fe +
        "mesh.isovalue\" \"100\") "
        "(state-set \"" +
        fe + "mesh.inside\" \"above\") (state-set \"" + fe + "request\" \"load\"))");
    step_until([&] { return key(fe + "busy") == "0" && key(fe + "status") != ""; }, 120);
    run("(state-set \"" + fe + "request\" \"mesh\")");
    const bool meshed = step_until(
        [&] { return key(fe + "busy") == "0" && std::atoi(key(fe + "stats.tets").c_str()) > 0; },
        300);
    check(meshed || key(fe + "status").find("CVC_ENABLE_MESHER") != std::string::npos,
          "LBIE meshes the volume", key(fe + "status"));
  } else {
    std::printf("  (no fe_lab in this build: LBIE is not run)\n");
  }

  // ---- close --------------------------------------------------------------------------------
  const int count = rows();
  const std::string current = key("app.current.volume");
  const std::string made = store->resolve(p + "data." + current);
  run("(arirov-close " + dsl_string(current) + ")");
  check(rows() == count - 1, "Close takes the row away");
  check(store->resolve(p + "data." + current).empty(), "and the dataset");
  check(!cvc::state::instance(app).findDescendantShared(made), "and its memory: a result's node");
  check(key("app.current.volume") == "d0", "the first other volume is current in its place",
        key("app.current.volume"));
  check(held_at<cvc::volume>(app, p + "data.volume.volume") == ball, "and the tools take it");
  run("(arirov-close \"d2\")");
  check(key("app.current.contours").empty() && store->resolve(p + "data.contours").empty(),
        "the last contours closed: the tiler's input goes");

  for (int i = 0; i < 4; ++i)
    rt.step(kDt);
  return cvcgl_test::finish("cvcgl_arirov");
#endif
}
