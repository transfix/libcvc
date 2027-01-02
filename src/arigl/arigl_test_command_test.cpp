// `arigl test` end to end (docs/ARIADNE.md "Testing a document"): a document's tests: block run
// offscreen in a window, its scene realized and its ImGui widgets drawn, in arigl's line and TAP
// forms; a failing test failing the run; and tests that start a scene node's job and wait for its
// result, frames going on between their steps: a volume_grid's segmentation of a small volume the
// test writes, and (with libigl) a mesh_lab's decimation of the built-in bunny. The arigl binary
// is run as a launcher would (ari_run.h, with ARI_BINARY naming arigl). Skips where nothing
// renders, unless CVC_REQUIRE_RENDER is set. And a shipped demo's own tests: the HLS surfaces'.

#include "../ari/ari_run.h"

#include <cmath>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/state/state_exec/coverage_file.h> // ACV-5 arigl test --coverage
#include <cvc/volume/point_classes.h>
#include <cvc/volume/volume.h>
#include <cvc/volume/volume_file_io.h>
#include <filesystem>
#include <gtest/gtest.h>
#include <string>

namespace fs = std::filesystem;
using ari_test::AriRun;
using ari_test::quoted;
using ari_test::TempDir;

namespace {

AriRun arigl(const std::string &args) { return ari_test::ari(args); }

bool has(const AriRun &r, const std::string &text) {
  return r.output.find(text) != std::string::npos;
}

// Why arigl cannot run a test here ("" when it can): no yaml-cpp, or (with `gl`) no GL to render
// with.
std::string cannot_test(bool gl = true) {
  const AriRun r = arigl("info");
  if (r.status != 0)
    return "arigl info failed: " + r.output;
  if (!has(r, ".ari loader (yaml-cpp)        yes"))
    return "arigl has no yaml-cpp";
  if (gl && !has(r, "GL rendering                  yes"))
    return "nothing renders here";
  return "";
}

// Whether arigl draws its widgets with ImGui (cvcGL built with it): `arigl info` names its backend.
bool draws_with_imgui() { return has(arigl("info"), ", backend imgui"); }

#define REQUIRE_ARIGL()                                                                            \
  do {                                                                                             \
    const std::string why = cannot_test();                                                         \
    if (!why.empty()) {                                                                            \
      if (std::getenv("CVC_REQUIRE_RENDER"))                                                       \
        FAIL() << why;                                                                             \
      GTEST_SKIP() << why;                                                                         \
    }                                                                                              \
  } while (0)

// A document with a scene (the built-in bunny), a window with a slider, and `extra` after them.
std::string scene_doc(const std::string &extra) {
  return "meta: {min_libcvc: 4.0.0}\n"
         "requires: [gl.scene]\n"
         "windows:\n"
         "  - window: Panel\n"
         "    id: panel\n"
         "    children:\n"
         "      - slider_int: Count\n"
         "        bind: count\n"
         "        lo: 1\n"
         "        hi: 9\n"
         "        def: 4\n"
         "scene:\n"
         "  nodes:\n"
         "    - node: bunny\n"
         "      type: geometry\n"
         "      source: { file: stanford.bunny }\n" +
         extra;
}

} // namespace

// The scene realized and the window drawn: what ari test cannot give a document (its scene: is
// dropped, and requires: gl.scene fails the load there). A slider seeds its def the first time it
// is drawn, which in arigl is ImGui's draw.
TEST(AriglTest, PassingDocumentWithItsScene) {
  REQUIRE_ARIGL();
  TempDir dir;
  // The slider's test comes first: the first test starts after a frame that drew the widgets.
  std::string tests = "tests:\n";
  const bool imgui = draws_with_imgui();
  if (imgui)
    tests += "  drawn: (assert (= (int (state-get \"count\")) 4) \"the slider was not drawn\")\n";
  tests += "  reads_init: (assert (= (state-get \"x\") \"2\") \"init ran first\")\n"
           "  scene: (assert (= (state-get \"ariadne.scene\") \"1\") \"no scene\")\n"
           "  waits: (sleep 0.05)\n";
  const char *const ran = imgui ? " (4 tests, " : " (3 tests, ";
  const fs::path p = dir.write("scene.ari", scene_doc("init: (state-set \"x\" \"2\")\n" + tests));
  const AriRun r = arigl("test --width 320 --height 240 " + quoted(p));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(has(r, "ok   " + p.string() + ran)) << r.output;
  EXPECT_TRUE(has(r, "arigl test: 1 document, 0 failed")) << r.output;
}

// ACV-5 document coverage: arigl test --coverage DIR writes the run's shard, whose runtime layer
// has the scene's node, built as the scene was realized, and the window, drawn.
TEST(AriglTest, CoverageCountsTheSceneNodeBuilt) {
  REQUIRE_ARIGL();
  namespace se = cvc::state_exec;
  TempDir dir;
  const fs::path p = dir.write("scene.ari", scene_doc("tests:\n  waits: (sleep 0.05)\n"));
  const fs::path shards = dir.path / "shards";
  const AriRun r =
      arigl("test --coverage " + quoted(shards) + " --width 320 --height 240 " + quoted(p));
  EXPECT_EQ(r.status, 0) << r.output;
  se::coverage_sum sum;
  for (const se::coverage_file &f : se::read_shards(shards.string()))
    sum.add(f);
  ASSERT_EQ(sum.shards(), 1u) << r.output;
  std::uint64_t node = 0, window = 0;
  for (const auto &[k, c] : sum.get("runtime")) {
    const auto it = c.find("realized");
    const std::uint64_t n = it == c.end() ? 0 : it->second;
    if (k.kind == "scene_node" && k.line == 14 && k.column == 7) // - node: bunny
      node += n;
    if (k.kind == "widget" && k.line == 4 && k.column == 5) // - window: Panel
      window += n;
  }
  EXPECT_GT(node, 0u) << "the bunny node was built";
  EXPECT_GT(window, 0u) << "its window was drawn";
}

// --mounted runs the document as a shell's application, sandboxed by its file: principal
// (ARIADNE_SHELL.md 4.12): a scene of .ply and .stl files beside it opens, as ariadne-components'
// earth (its globe, cirrus shell and sphere are .ply files), and a .ply outside its directory
// refuses the mount, named. Alone or mounted, an optional entry the host lacks is a note.
TEST(AriglTest, AMountedDocumentsPlyAndStlScene) {
  REQUIRE_ARIGL();
  TempDir dir;
  fs::create_directories(dir.path / "app" / "earth");
  fs::create_directories(dir.path / "private");
  const std::string ply = "ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\n"
                          "property float y\nproperty float z\nelement face 1\n"
                          "property list uchar int vertex_indices\nend_header\n"
                          "0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n";
  dir.write("app/earth/globe.ply", ply);
  dir.write("app/earth/tri.stl", "solid t\nfacet normal 0 0 1\nouter loop\nvertex 0 0 0\n"
                                 "vertex 1 0 0\nvertex 0 1 0\nendloop\nendfacet\nendsolid t\n");
  dir.write("private/out.ply", ply);
  const std::string head = "meta: {min_libcvc: 4.0.0}\n"
                           "requires:\n"
                           "  - gl.scene\n"
                           "  - { name: no-such-verb, optional: true }\n"
                           "root:\n"
                           "  - text: hi\n"
                           "scene:\n"
                           "  nodes:\n";
  const fs::path in = dir.write("app/in.ari", head + "    - node: globe\n"
                                                     "      type: geometry\n"
                                                     "      source: { file: earth/globe.ply }\n"
                                                     "    - node: tri\n"
                                                     "      type: geometry\n"
                                                     "      source: { file: earth/tri.stl }\n"
                                                     "tests:\n"
                                                     "  opens: (assert (has? \"gl.scene\"))\n");
  for (const char *how : {"", "--mounted "}) {
    SCOPED_TRACE(how);
    const AriRun r = arigl(std::string("test --width 320 --height 240 ") + how + quoted(in));
    EXPECT_EQ(r.status, 0) << r.output;
    EXPECT_TRUE(has(r, "ok   " + in.string() + " (1 test, ")) << r.output;
    // Mounted, the note names the module: "no-such-verb (module 'includes.doc') is not ...".
    EXPECT_TRUE(has(r, "     note: optional requirement no-such-verb ")) << r.output;
    EXPECT_TRUE(has(r, " is not available on this host")) << r.output;
  }
  const fs::path out =
      dir.write("app/out.ari", head + "    - node: globe\n"
                                      "      type: geometry\n"
                                      "      source: { file: ../private/out.ply }\n"
                                      "tests:\n"
                                      "  opens: (assert true)\n");
  const AriRun refused = arigl("test --width 320 --height 240 --mounted " + quoted(out));
  EXPECT_EQ(refused.status, 1) << refused.output;
  EXPECT_TRUE(has(refused, "not mounted: ")) << refused.output;
  EXPECT_TRUE(has(refused, "its scene's 'globe': '../private/out.ply' is outside its own "
                           "directory"))
      << refused.output;
}

TEST(AriglTest, AFailingTestFailsTheRun) {
  REQUIRE_ARIGL();
  TempDir dir;
  const fs::path bad = dir.write("bad.ari", scene_doc("tests:\n"
                                                      "  good: (assert true)\n"
                                                      "  bad: (assert (= 1 2) \"one and two\")\n"
                                                      "  after: (assert true)\n"));
  const fs::path good = dir.write("good.ari", scene_doc("tests:\n  t: (assert true)\n"));
  const AriRun r = arigl("test --width 320 --height 240 " + quoted(good) + " " + quoted(bad));
  EXPECT_EQ(r.status, 1) << r.output;
  EXPECT_TRUE(has(r, "ok   " + good.string() + " (1 test, ")) << r.output;
  EXPECT_TRUE(has(r, "FAIL " + bad.string() + " (3 tests, ")) << r.output; // all three ran
  EXPECT_TRUE(has(r, "test 'bad' failed: AssertionError: assertion failed: one and two"))
      << r.output;
  EXPECT_TRUE(has(r, "arigl test: 2 documents, 1 failed")) << r.output;

  const AriRun tap =
      arigl("test --tap --width 320 --height 240 " + quoted(good) + " " + quoted(bad));
  EXPECT_EQ(tap.status, 1) << tap.output;
  EXPECT_TRUE(has(tap, "TAP version 13\n1..2\n")) << tap.output;
  EXPECT_TRUE(has(tap, "ok 1 - " + good.string() + " # 1 test, ")) << tap.output;
  EXPECT_TRUE(has(tap, "not ok 2 - " + bad.string() + " # 3 tests, ")) << tap.output;
  EXPECT_TRUE(has(tap, "# test 'bad' failed: AssertionError: assertion failed: one and two"))
      << tap.output;
  EXPECT_FALSE(has(tap, "arigl test: ")) << tap.output; // no summary line in TAP

  // A document with neither tests: nor a quit runs out its --timeout; --frames N ends it.
  const fs::path idle = dir.write("idle.ari", scene_doc(""));
  const AriRun framed = arigl("test --frames 3 --width 320 --height 240 " + quoted(idle));
  EXPECT_EQ(framed.status, 0) << framed.output;
  const AriRun quits = arigl("test --width 320 --height 240 " +
                             quoted(dir.write("quits.ari", scene_doc("on_tick: (quit 3)\n"))));
  EXPECT_EQ(quits.status, 1) << quits.output;
  EXPECT_TRUE(has(quits, "(quit 3)")) << quits.output;
}

TEST(AriglTest, UsageAndFlags) {
  if (const std::string why = cannot_test(/*gl=*/false); !why.empty())
    GTEST_SKIP() << why;
  TempDir dir;
  const fs::path good = dir.write("good.ari", scene_doc("tests:\n  t: (assert true)\n"));
  EXPECT_EQ(arigl("test " + quoted(good) + " --tap").status, 2); // flags go first
  EXPECT_EQ(arigl("check --tap " + quoted(good)).status, 2);
  EXPECT_EQ(arigl("snapshot --timeout 3 --png x.png " + quoted(good)).status, 2);
  const AriRun terminal = arigl("test --terminal " + quoted(good));
  EXPECT_EQ(terminal.status, 2) << terminal.output;
  EXPECT_TRUE(has(terminal, "not with --terminal")) << terminal.output;
  EXPECT_EQ(arigl("test --png x.png " + quoted(good)).status, 2);
  const AriRun help = arigl("--help");
  EXPECT_TRUE(has(help, "arigl test [flags]")) << help.output;
  EXPECT_TRUE(has(help, "test runs each document's tests: block as ari test does")) << help.output;
}

// An init: that fails fails `arigl check`, as it does `ari check` (ACV-9).
TEST(AriglTest, CheckFailsADocumentWhoseInitFailed) {
  REQUIRE_ARIGL();
  TempDir dir;
  const fs::path bad = dir.write("bad.ari", scene_doc("init: (assert (= 1 2) \"no seed\")\n"));
  const AriRun c = arigl("check " + quoted(bad));
  EXPECT_EQ(c.status, 1) << c.output;
  EXPECT_TRUE(has(c, "arigl check: " + bad.string() + ": its init: failed")) << c.output;
  const fs::path good = dir.write("good.ari", scene_doc("init: (state-set \"x\" \"1\")\n"));
  const AriRun g = arigl("check " + quoted(good));
  EXPECT_EQ(g.status, 0) << g.output;
}

// A test that starts a volume_grid's segmentation and waits for its result, as arirov's scripted
// run of GenSeg does: a ball's density (24^3, up to 200 inside, 0 outside) and seeds, one point
// inside it and two outside, which the test writes; the document loads them as datasets.
TEST(AriglTest, WaitsForAVolumeGridSegmentation) {
  REQUIRE_ARIGL();
  TempDir dir;
  {
    cvc::app app;
    cvc::volume v(app, cvc::dimension(24, 24, 24), cvc::Float);
    for (int z = 0; z < 24; ++z)
      for (int y = 0; y < 24; ++y)
        for (int x = 0; x < 24; ++x) {
          const double r = std::sqrt((x - 11.5) * (x - 11.5) + (y - 11.5) * (y - 11.5) +
                                     (z - 11.5) * (z - 11.5));
          v(x, y, z, r < 8.0 ? 200.0 * (1.0 - r / 10.0) : 0.0);
        }
    cvc::writeVolumeFile(app, v, (dir.path / "ball.rawiv").string());
    cvc::point_classes seeds;
    seeds.add("ball", 12, 12, 12);
    seeds.add("outside", 1, 1, 1);
    seeds.add("outside", 22, 22, 22);
    cvc::write_point_classes(app, seeds, (dir.path / "seeds.vgr").string());
  }
  // The tests wait for the datasets, then segment.
  const fs::path p = dir.write("segment.ari", R"ari(meta: {min_libcvc: 4.0.0}
requires: [gl.scene]
data:
  ball: ball.rawiv
  seeds: seeds.vgr
root:
  - text: segment
scene:
  nodes:
    - node: grid
      type: volume_grid
      source: { data: ball }
      points: { data: seeds }
tests:
  loads: |
    (for d (list "ball" "seeds")
      (set k (str-concat "data." d ".status"))
      (while (and (!= (state-get k) "ready") (!= (state-get k) "error"))
        (sleep 0.02))
      (assert (= (state-get k) "ready") (state-get (str-concat "data." d ".error"))))
  segments: |
    (set g "graphics.root.children.grid.grid.")
    (state-set (str-concat g "request") "segment")
    (while (or (!= (state-get (str-concat g "request")) "")
               (!= (state-get (str-concat g "busy")) "0"))
      (sleep 0.02))
    (set n (state-get (str-concat g "segment.info.labelled")))
    (assert (and (not (is-null n)) (!= n "") (> (int n) 0))
            (state-get (str-concat g "status")))
)ari");
  const AriRun r = arigl("test --timeout 120 --width 320 --height 240 " + quoted(p));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(has(r, "ok   " + p.string() + " (2 tests, ")) << r.output;
}

// A test that asks a mesh_lab for a decimation of the built-in bunny and waits for it, as arirov's
// mesh tools do.
TEST(AriglTest, WaitsForAMeshLabRequest) {
#ifndef CVC_ENABLE_LIBIGL
  GTEST_SKIP() << "no mesh_lab: libcvc built without libigl";
#endif
  REQUIRE_ARIGL();
  TempDir dir;
  const fs::path p = dir.write("decimate.ari", R"ari(meta: {min_libcvc: 4.0.0}
requires: [gl.scene]
root:
  - text: mesh
scene:
  nodes:
    - node: mesh
      type: mesh_lab
      source: { file: stanford.bunny }
      target_faces: 2000
tests:
  decimates: |
    (set m "graphics.root.children.mesh.mesh_ops.")
    (assert (> (int (state-get (str-concat m "stats.faces"))) 2000) "the bunny is loaded")
    (state-set (str-concat m "request") "decimate")
    (while (or (!= (state-get (str-concat m "request")) "")
               (!= (state-get (str-concat m "busy")) "0"))
      (sleep 0.02))
    (assert (<= (int (state-get (str-concat m "stats.faces"))) 2000)
            (state-get (str-concat m "status")))
)ari");
  const AriRun r = arigl("test --timeout 120 --width 320 --height 240 " + quoted(p));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(has(r, "ok   " + p.string() + " (1 test, ")) << r.output;
}

// The shipped HLS demo (examples/ariadne/documents/hls_surface.ari), from the source tree: its
// tests: wait for both runs, a scanned head's points and 1GRL's atoms, and check each volren's
// isosurface is at its run's level (the hls_surface dialog's hls-surface-show), which needs the
// renderer's transfer-function binding to have seeded each node's model.
TEST(AriglTest, TheHlsSurfaceDemoDrawsBothSurfacesAtTheirLevels) {
  REQUIRE_ARIGL();
  const fs::path src(ARIGL_SOURCE_DIR);
  const fs::path doc = src / ".." / ".." / "examples" / "ariadne" / "documents" / "hls_surface.ari";
  if (!fs::is_regular_file(doc))
    GTEST_SKIP() << "the demo is not at " << doc.string();
  const AriRun r = arigl("test --timeout 300 --width 800 --height 600 --component-path " +
                         quoted(src / ".." / "cvc" / "ariadne") + " " + quoted(doc));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(has(r, " (2 tests, ")) << r.output;
}

// The C-PHAST lab (examples/ariadne/documents/cphast_lab.ari), from the source tree: its tests run
// the microgrid lab and, where libcvc has MuJoCo and the Menagerie (CVC_MUJOCO_MENAGERIE), the Go2
// push lab, its Go2 posed in the scene; without them the Go2's run fails and says why.
TEST(AriglTest, TheCphastLabRunsBothScenes) {
  REQUIRE_ARIGL();
  const fs::path src(ARIGL_SOURCE_DIR);
  const fs::path doc = src / ".." / ".." / "examples" / "ariadne" / "documents" / "cphast_lab.ari";
  if (!fs::is_regular_file(doc))
    GTEST_SKIP() << "the lab is not at " << doc.string();
  const AriRun r = arigl("test --timeout 600 --width 800 --height 600 --component-path " +
                         quoted(src / ".." / "cvc" / "ariadne") + " " + quoted(doc));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(has(r, " (2 tests, ")) << r.output;
}
