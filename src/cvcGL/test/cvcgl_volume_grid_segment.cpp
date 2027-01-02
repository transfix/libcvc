// cvcgl_volume_grid_segment — the volume_grid node's Segmentation tab (VolumeGridSegmentation.h;
// docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md §4, §5, P9), driven through its state keys as a
// document, the DSL or pycvc drives it (T13's scripted picks), with the app's scheduler pumped as a
// host pumps it:
//   - the keys: the three parameter tables seeded and described under grid.segment, a document's
//     segment: props seeding them, the thresholds' sliders spanning the volume's range;
//   - seeds marked by picks, then `segment`: the job keys rise and settle, the result lands on the
//     data channel (labels, the classes' volumes named after them, the border, each class's
//     surface), the rows take the point classes' colours, the info and status say what it did;
//   - the labels draw on each plane as a see-through layer following the plane; the surfaces in
//     the `segments` group of the 3D view; show, opacity, show_surfaces and a row's colour and show
//     change them; while it marches (a cooperative run) the labels so far draw;
//   - `stop` keeps the last result; `segment` while one runs says so; `stop` with none runs on;
//     a bad parameter and no seeds are reported; a new volume clears the result;
//   - a session keeps the tab's parameters; a document's `request: segment` opens segmented;
//   - that request waits for the seeds the node names when they come after the volume (a
//     program's key written late, a session, a dataset), not for a dataset that failed;
//   - T6: two apps, each with a grid, segment at once and share nothing;
//   - labels from elsewhere (`labels:`, grid.source.labels) draw over the planes as they change;
//   - rendered (offscreen): each class's labels show over the plane in its colour.

#include "streaming_test_util.h"

#include <array>
#include <boost/any.hpp>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/loader.h>
#include <cvc/core/app.h>
#include <cvc/core/async_lane.h>
#include <cvc/geometry/geometry.h>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/NullGraphicNode.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/VolumeGridContours.h>
#include <cvc/gl/VolumeGridNode.h>
#include <cvc/gl/VolumeGridSegmentation.h>
#include <cvc/gl/VolumeSliceNode.h>
#include <cvc/gl/ariadne/extensions.h>
#include <cvc/gl/ariadne/scene_realize.h>
#include <cvc/state/state.h>
#include <cvc/volume/point_classes.h>
#include <cvc/volume/volume.h>
#include <cvc/volume/volume_grid.h>
#include <cvc/volume/volume_grid_contours.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using cvcgl_test::check;

namespace fs = std::filesystem;

namespace {

constexpr int N = 24;

// Two Gaussian blobs of height 1 on an n^3 grid one unit apart, at x = n/4 and 3n/4 (6 and 18 for
// N), y = z = n/2, sigma n/8.
cvc::volume blobs(cvc::app &app, int n = N) {
  cvc::volume v(app, cvc::dimension(n, n, n), cvc::Float,
                cvc::bounding_box(0.0, 0.0, 0.0, n - 1.0, n - 1.0, n - 1.0));
  const double c = n / 2.0, sigma = n / 8.0;
  for (int k = 0; k < n; ++k)
    for (int j = 0; j < n; ++j)
      for (int i = 0; i < n; ++i) {
        double s = 0.0;
        for (const double cx : {n / 4.0, 3.0 * n / 4.0}) {
          const double d2 = (i - cx) * (i - cx) + (j - c) * (j - c) + (k - c) * (k - c);
          s += std::exp(-d2 / (2.0 * sigma * sigma));
        }
        v(i, j, k, s);
      }
  return v;
}

std::string val(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

void set(cvc::app &app, const std::string &path, const std::string &v) {
  cvc::state::instance(app)(path).value(v);
}

struct realized_doc {
  cvc::app &app;
  cvc::gl::SceneGraph sg;
  cvc::gl::ariadne::RealizedScene rs;
  std::vector<std::string> warnings;
  realized_doc(cvc::app &a, const std::string &name, const std::string &text)
      : app(a), sg(a, name) {
    sg.setDiagnosticChromeVisible(false);
    cvc::ariadne::LoadResult lr = cvc::ariadne::load_string(a, text);
    for (const std::string &w : lr.warnings)
      warnings.push_back(w);
    rs = cvc::gl::ariadne::realize_scene(sg, lr.scene, sg.getStatePrefix(), &warnings);
  }
  // The nodes tick, then the scheduler steps its tasks (as a host's frame does).
  void tick(int n = 1) {
    for (int i = 0; i < n; ++i) {
      cvc::gl::ariadne::tick_scene(rs, nullptr, 1.0 / 30.0);
      cvc::pump_exec_frame(app.exec_scheduler());
    }
  }
  // The nodes alone, the scheduler not stepped: a cooperative run does not advance, so a request
  // made next reaches it running (a fast machine ends a 24^3 run in a frame or two).
  void tick_nodes() { cvc::gl::ariadne::tick_scene(rs, nullptr, 1.0 / 30.0); }
  bool pending() const {
    for (const auto &p : rs.pending_work)
      if (p && p())
        return true;
    return false;
  }
  // Tick until no node has work in flight (a segmentation running); bounded at about two minutes.
  // `each` (if given) runs after every tick.
  bool settle(const std::function<void()> &each = {}) {
    for (int i = 0; i < 12000; ++i) {
      tick();
      if (each)
        each();
      if (!pending()) {
        tick(); // the result applied, published and drawn
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  }
};

// A click as a slice view writes it (down, then up), each a tick.
struct picker {
  cvc::app &app;
  realized_doc &d;
  std::string key;
  int seq = 0;
  void write(const char *phase, int i, int j, int k) {
    set(app, key + ".phase", phase);
    set(app, key + ".i", std::to_string(i));
    set(app, key + ".j", std::to_string(j));
    set(app, key + ".k", std::to_string(k));
    set(app, key + ".x", std::to_string(i));
    set(app, key + ".y", std::to_string(j));
    set(app, key + ".z", std::to_string(k));
    set(app, key + ".axis", "z");
    set(app, key + ".mods", "");
    set(app, key + ".seq", std::to_string(++seq));
    d.tick();
  }
  void click(int i, int j, int k) {
    write("down", i, j, k);
    write("up", i, j, k);
  }
};

template <class T> std::shared_ptr<const T> data_at(cvc::app &app, const std::string &path) {
  const boost::any d = cvc::state::instance(app)(path).data();
  if (const auto *p = boost::any_cast<std::shared_ptr<const T>>(&d))
    return *p;
  return nullptr;
}

std::string doc(const std::string &name, const std::string &vol, const std::string &extra = "",
                const std::string &segment_extra = "") {
  return "meta:\n  name: " + name +
         "\n  min_libcvc: 4.0.0\nscene:\n  nodes:\n"
         "    - node: g\n      type: volume_grid\n      source: { state: " +
         vol +
         " }\n"
         "      slice: { z: 12 }\n"
         "      classes:\n"
         "        - { name: left, color: [1, 0, 0], radius: 1 }\n"
         "        - { name: right, color: [0, 0.5, 1], radius: 1 }\n"
         "      segment: { t_low: 0.15, t_high: 0.9, gamma: -0.04, opacity: 0.8,\n"
         "                 mesh: { smoothing: 4 }" +
         segment_extra +
         " }\n"
         "      transfer_function: { preset: grayscale }\n" +
         extra;
}

// Two classes, a seed at each blob's centre of an n^3 blobs volume.
std::shared_ptr<const cvc::point_classes> blob_seeds(int n = N) {
  auto pc = std::make_shared<cvc::point_classes>();
  cvc::point_class l, r;
  l.name = "left";
  l.points = {n / 4, n / 2, n / 2};
  r.name = "right";
  r.points = {3 * n / 4, n / 2, n / 2};
  pc->classes = {l, r};
  return pc;
}

// The seeds: a click on each blob's centre on the z = 12 plane, the first class then the second.
void mark_seeds(cvc::app &app, realized_doc &d, const std::string &k) {
  picker pick{app, d, k + ".pick"};
  set(app, k + ".classes.current", "0");
  d.tick();
  pick.click(6, 12, 12);
  set(app, k + ".classes.current", "1");
  d.tick();
  pick.click(18, 12, 12);
}

void run() {
  cvc::app app;
  app.properties("system.log_verbosity", "0");
  cvc::gl::ariadne::register_cvcgl_extensions(app);
  const auto vol = std::make_shared<const cvc::volume>(blobs(app));
  cvc::state::instance(app)("vols.b").data(boost::any(vol));
  realized_doc d(app, "seg", doc("segmentation test", "/vols.b"));
  for (const std::string &w : d.warnings)
    check(false, "the document realizes without warnings", w);
  auto g = std::dynamic_pointer_cast<cvc::gl::VolumeGridNode>(d.sg.getGraphics("g"));
  check(static_cast<bool>(g), "a volume_grid node");
  if (!g)
    return;
  d.tick(2);
  const std::string k = g->stateName() + ".grid";
  cvc::gl::VolumeGridSegmentation &seg = g->segmentation();
  cvc::state &root = cvc::state::instance(app);

  // ---- the keys ----
  check(val(app, k + ".segment.t_low") == "0.15" && val(app, k + ".segment.gamma") == "-0.04" &&
            val(app, k + ".segment.opacity") == "0.8" &&
            val(app, k + ".segment.mesh.smoothing") == "4",
        "the document's segment: props seed the tab's keys", val(app, k + ".segment.t_low"));
  check(val(app, k + ".segment.automatic") == "local_maxima" &&
            val(app, k + ".segment.show") == "1" && val(app, k + ".segment.live") == "1" &&
            val(app, k + ".segment.mesh.close") == "1",
        "the rest take their defaults");
  check(root(k + ".segment.gamma").property("min") == "-1" &&
            !root(k + ".segment.opacity").property("doc").empty() &&
            root(k + ".segment.mesh.smoothing").property("max") == "1000",
        "the keys are described (ranges, docs)");
  check(std::abs(std::stod(root(k + ".segment.t_low").property("min")) - g->source()->min()) <
                1e-9 &&
            std::abs(std::stod(root(k + ".segment.t_high").property("max")) - g->source()->max()) <
                1e-9 &&
            std::abs(g->source()->max() - (1.0 + std::exp(-8.0))) < 1e-6,
        "the thresholds' sliders span the volume's data range",
        root(k + ".segment.t_low").property("min") + " .. " +
            root(k + ".segment.t_low").property("max"));
  set(app, k + ".segment.normalized_thresholds", "1");
  d.tick();
  check(root(k + ".segment.t_low").property("max") == "255",
        "or GenSeg's 0..255 scale with legacy thresholds");
  set(app, k + ".segment.normalized_thresholds", "0");
  d.tick();
  check(val(app, k + ".segment.rows") == "0" && val(app, k + ".files.segments") == "segments.rawv",
        "no result yet; Save's file has a default");
  check(!seg.labelsOverlay(cvc::slice_axis::z), "no label layer before a result");

  // ---- errors before a run ----
  set(app, k + ".request", "stop");
  d.tick();
  check(val(app, k + ".status") == "nothing to stop", "stop with nothing running says so",
        val(app, k + ".status"));
  set(app, k + ".request", "segment"); // the classes have no points yet
  d.settle();
  check(val(app, k + ".status").find("no seeds") != std::string::npos &&
            val(app, k + ".busy") == "0",
        "segment with no seeds fails and says why", val(app, k + ".status"));
  set(app, k + ".segment.t_low", "lots");
  set(app, k + ".request", "segment");
  d.tick();
  check(val(app, k + ".status").find("error: segment.t_low") == 0 && !seg.running(),
        "a parameter that does not parse is reported, and nothing runs", val(app, k + ".status"));
  set(app, k + ".segment.t_low", "0.15");

  // ---- seeds by picks, then a run ----
  mark_seeds(app, d, k);
  check(val(app, k + ".classes.0.points") == "1" && val(app, k + ".classes.1.points") == "1",
        "a seed in each class");
  set(app, k + ".request", "segment");
  d.tick_nodes();
  check(seg.running() && val(app, k + ".busy") == "1" && val(app, k + ".stoppable") == "1",
        "segment starts the run, published as the job keys", val(app, k + ".status"));
  check(d.pending(), "the scene has work in flight while it runs");
  set(app, k + ".request", "segment");
  d.tick_nodes();
  check(val(app, k + ".status").find("segmenting already") == 0 || !seg.running(),
        "segment while one runs is left alone, and says so", val(app, k + ".status"));
  check(d.settle(), "the run ends");
  check(val(app, k + ".busy") == "0" && val(app, k + ".progress") == "100" &&
            val(app, k + ".phase").empty(),
        "the job keys settle", val(app, k + ".busy") + " " + val(app, k + ".progress"));
  check(val(app, k + ".status").find("segmented: 2 classes") == 0 &&
            val(app, k + ".status").find("2 surfaces") != std::string::npos,
        "status says what the run did", val(app, k + ".status"));

  // The data channel.
  const auto labels = data_at<cvc::volume>(app, k + ".segment.labels");
  check(labels && labels->voxelType() == cvc::UChar && labels->XDim() == cvc::uint64(N) &&
            labels->boundingBox() == vol->boundingBox(),
        "grid.segment.labels: a UChar volume over the grid's volume");
  if (labels) {
    check((*labels)(6, 12, 12) == 0.0 && (*labels)(18, 12, 12) == 1.0 &&
              (*labels)(0, 0, 0) == 255.0,
          "each blob's core is its seed's class; a far corner none");
  }
  const auto classes = data_at<std::vector<cvc::volume>>(app, k + ".segment.classes");
  check(classes && classes->size() == 2 && (*classes)[0].desc() == "left" &&
            (*classes)[1].desc() == "right" &&
            std::abs((*classes)[0](6, 12, 12) - (*vol)(6, 12, 12)) < 1e-6 &&
            (*classes)[0](18, 12, 12) == 0.0,
        "grid.segment.classes: each class's voxels, zero elsewhere, named after the class");
  const auto border = data_at<cvc::point_classes>(app, k + ".segment.border");
  check(border && border->classes.size() == 1 && border->classes[0].name == "border" &&
            !border->classes[0].points.empty(),
        "grid.segment.border: the voxels where a front stopped");
  const boost::any s0 = root(k + ".segment.surfaces.0").data();
  const auto *surf0 = boost::any_cast<cvc::geometry>(&s0);
  check(surf0 && surf0->num_tris() > 0, "grid.segment.surfaces.0: the first class's surface");

  // The rows and the info.
  check(val(app, k + ".segment.rows") == "2" && val(app, k + ".segment.rows.0.name") == "left" &&
            val(app, k + ".segment.rows.0.color") == "1,0,0" &&
            val(app, k + ".segment.rows.1.color") == "0,0.5,1" &&
            val(app, k + ".segment.rows.1.visible") == "1",
        "the rows: the classes, in their point classes' colours");
  check(std::stoul(val(app, k + ".segment.rows.0.voxels")) > 20 &&
            std::stoul(val(app, k + ".segment.rows.0.triangles")) == surf0->num_tris(),
        "each row's voxels and triangles", val(app, k + ".segment.rows.0.voxels"));
  check(val(app, k + ".segment.info.classes") == "2" &&
            std::stoul(val(app, k + ".segment.info.border")) == border->classes[0].size(),
        "the info");

  // What draws: a label layer on each plane, the surfaces in the 3D group.
  using cvc::slice_axis;
  for (slice_axis a : {slice_axis::x, slice_axis::y, slice_axis::z}) {
    const auto layer = seg.labelsOverlay(a);
    check(layer && layer->isVisible() && layer->hasTexture(),
          std::string("the ") + cvc::slice_axis_name(a) + " plane shows its labels");
  }
  const auto zl = seg.labelsOverlay(slice_axis::z);
  check(zl && zl->textureWidth() == N, "the z layer's texture is a texel a voxel");
  auto segments = seg.segments();
  check(segments && segments->getGraphicsChildren().size() == 2, "two class surfaces in 3D");
  const auto child =
      [&segments](const std::string &name) -> std::shared_ptr<cvc::gl::GeometryNode> {
    if (segments)
      for (const auto &c : segments->getGraphicsChildren())
        if (c->getName() == name)
          return std::dynamic_pointer_cast<cvc::gl::GeometryNode>(c);
    return nullptr;
  };
  const auto c0 = child("class_0"), c1 = child("class_1");
  check(c0 && c1 && c0->isVisible() && c1->isVisible(), "class_0 and class_1, shown");
  check(segments && segments->getParentNode() == g->surfaces().get(),
        "the surfaces sit in the grid's surfaces group (slice views hide it)");

  // The plane moves: its layer follows.
  const std::size_t uploads = seg.layerUploads();
  set(app, k + ".slice.z", "10");
  d.tick(2);
  check(seg.layerUploads() > uploads, "a plane moved recolours its layer");
  // Display keys.
  set(app, k + ".segment.show", "0");
  d.tick();
  check(zl && !zl->isVisible(), "show 0 hides the labels");
  set(app, k + ".segment.show", "1");
  set(app, k + ".segment.opacity", "0.3");
  const std::size_t before_opacity = seg.layerUploads();
  d.tick();
  check(zl && zl->isVisible() && seg.layerUploads() > before_opacity,
        "show 1 and a new opacity redraw them");
  set(app, k + ".segment.show_surfaces", "0");
  d.tick();
  check(c0 && !c0->isVisible() && !c1->isVisible(), "show_surfaces 0 hides the surfaces");
  set(app, k + ".segment.show_surfaces", "1");
  set(app, k + ".segment.rows.1.visible", "0");
  const std::size_t before_row = seg.layerUploads();
  d.tick();
  check(c0 && c0->isVisible() && !c1->isVisible(), "a row's show hides that class's surface");
  check(seg.layerUploads() > before_row && !seg.rows()[1].visible,
        "and its labels (the layers redrawn)");
  set(app, k + ".segment.rows.1.visible", "1");
  set(app, k + ".segment.rows.0.color", "0,1,0");
  d.tick();
  check(seg.rows()[0].color == (std::array<double, 3>{0, 1, 0}), "a row's colour recolours it");

  // ---- a session keeps the tab's parameters ----
  const cvc::volume_grid_session sess = g->session();
  check(sess.keys.count("grid.segment.t_low") && sess.keys.count("grid.segment.mesh.smoothing") &&
            sess.keys.count("grid.segment.opacity") && !sess.keys.count("grid.segment.rows") &&
            !sess.keys.count("grid.segment.info.classes"),
        "a session keeps the tab's parameters, not its result");

  // ---- stop keeps the last result ----
  // The scheduler does not step between segment and stop: a cooperative run has not begun when
  // stop comes, and a threaded one has had only the moment between the two requests.
  set(app, k + ".request", "segment");
  d.tick_nodes();
  set(app, k + ".request", "stop");
  d.tick_nodes();
  d.settle();
  check(val(app, k + ".status") == "cancelled" && !seg.running(), "stop ends the run",
        val(app, k + ".status"));
  check(data_at<cvc::volume>(app, k + ".segment.labels") == labels &&
            val(app, k + ".segment.rows") == "2" && zl && zl->isVisible(),
        "and keeps the last result");

  // ---- stop ends a tile and a segmentation at once ----
  // The contours' tile (VolumeGridContours) runs beside a segmentation, each with its own job keys
  // (the tile's under grid.tile); one stop ends both. A ring on every z plane, densely sampled, so
  // a threaded tile is still running when stop comes.
  {
    const double pi = 3.14159265358979323846;
    cvc::grid_contours rings;
    cvc::grid_contour_object o;
    o.name = "rings";
    for (int z = 0; z < N; ++z) {
      cvc::grid_curve cv;
      cv.index = z;
      for (int i = 0; i < 400; ++i)
        cv.ru.insert(cv.ru.end(),
                     {N / 2.0 + 8 * std::cos(2 * pi * i / 400) * (1 + 0.1 * std::sin(7 * i + z)),
                      N / 2.0 + 7 * std::sin(2 * pi * i / 400)});
      cv.closed = true;
      o.curves.push_back(cv);
    }
    rings.objects.push_back(o);
    g->contours().setContours(rings, "the test");
    set(app, k + ".request", "tile");
    d.tick_nodes();
    set(app, k + ".request", "segment");
    d.tick_nodes();
    set(app, k + ".request", "stop");
    d.tick_nodes();
    d.settle();
    check(val(app, k + ".tile.status") == "cancelled", "stop ends a tile",
          val(app, k + ".tile.status"));
    check(!seg.running() && data_at<cvc::volume>(app, k + ".segment.labels") == labels,
          "and the segmentation beside it, keeping its last result", val(app, k + ".status"));
  }

  // ---- a new volume clears it ----
  root("vols.b").data(boost::any(std::make_shared<const cvc::volume>(blobs(app))));
  d.tick(2);
  check(!data_at<cvc::volume>(app, k + ".segment.labels") && val(app, k + ".segment.rows") == "0" &&
            (!segments || segments->getGraphicsChildren().empty()) && zl && !zl->isVisible(),
        "a new volume clears the result, whose labels no longer fit");
}

// A document that opens segmented, and two apps segmenting at once.
void opens_segmented_and_two_apps() {
  cvc::app a1, a2;
  for (cvc::app *a : {&a1, &a2}) {
    a->properties("system.log_verbosity", "0");
    cvc::gl::ariadne::register_cvcgl_extensions(*a);
    cvc::state::instance (*a)("vols.b").data(
        boost::any(std::make_shared<const cvc::volume>(blobs(*a))));
    cvc::state::instance (*a)("vols.p").data(boost::any(blob_seeds()));
  }
  // a2's grid makes no surfaces: the two runs differ. (request: segment runs as the grid takes its
  // volume, during realize: the parameters are the props'.)
  const std::string opens = "      points: { state: /vols.p }\n      request: segment\n";
  realized_doc d1(a1, "one", doc("one", "/vols.b", opens));
  realized_doc d2(a2, "two", doc("two", "/vols.b", opens, ", make_surfaces: false"));
  auto g1 = std::dynamic_pointer_cast<cvc::gl::VolumeGridNode>(d1.sg.getGraphics("g"));
  auto g2 = std::dynamic_pointer_cast<cvc::gl::VolumeGridNode>(d2.sg.getGraphics("g"));
  if (!g1 || !g2) {
    check(false, "both grids exist");
    return;
  }
  // Both run, interleaved frame by frame.
  bool done1 = false, done2 = false;
  for (int i = 0; i < 12000 && !(done1 && done2); ++i) {
    d1.tick();
    d2.tick();
    done1 = done1 || (i > 2 && !d1.pending());
    done2 = done2 || (i > 2 && !d2.pending());
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  d1.tick();
  d2.tick();
  const std::string k1 = g1->stateName() + ".grid", k2 = g2->stateName() + ".grid";
  check(val(a1, k1 + ".segment.rows") == "2" && val(a2, k2 + ".segment.rows") == "2",
        "request: segment opens each document segmented", val(a1, k1 + ".status"));
  check(g1->segmentation().segments() && !g2->segmentation().segments(),
        "each app's grid made what its keys asked (surfaces in one, none in the other)");
  const auto l1 = data_at<cvc::volume>(a1, k1 + ".segment.labels");
  const auto l2 = data_at<cvc::volume>(a2, k2 + ".segment.labels");
  check(l1 && l2 && l1 != l2 && &l1->ctx() == &a1 && &l2->ctx() == &a2,
        "each result is its own app's");
  if (l1 && l2)
    check(static_cast<const cvc::voxels &>(*l1) == static_cast<const cvc::voxels &>(*l2),
          "and the same labels: the runs share nothing that changes them");
}

// A document's `request: segment` waits for the seeds the node names when they come after the
// volume, and runs with them: a program's key written frames later, a session, a dataset (the
// volume_grid_segment golden's .vgr landed behind its CT at times, and the run had no seeds). A
// dataset that fails to load brings none: the request waits for it no longer.
void request_waits_for_its_seeds(const fs::path &dir) {
  cvc::app app;
  app.properties("system.log_verbosity", "0");
  cvc::gl::ariadne::register_cvcgl_extensions(app);
  cvc::state &root = cvc::state::instance(app);
  root("vols.b").data(boost::any(std::make_shared<const cvc::volume>(blobs(app))));
  const std::string opens = "      request: segment\n";
  const auto grid_of = [](realized_doc &d) {
    return std::dynamic_pointer_cast<cvc::gl::VolumeGridNode>(d.sg.getGraphics("g"));
  };
  const auto seeded = [&app](const std::string &k) {
    return val(app, k + ".segment.rows") == "2" && val(app, k + ".classes.0.points") == "1" &&
           val(app, k + ".status").find("segmented: 2 classes") == 0;
  };

  // ---- a program's key, written frames after the volume ----
  {
    realized_doc d(app, "late",
                   doc("late", "/vols.b", "      points: { state: /vols.late }\n" + opens));
    const auto g = grid_of(d);
    if (!g) {
      check(false, "the late grid exists");
      return;
    }
    const std::string k = g->stateName() + ".grid";
    d.tick(3);
    check(g->source() && !g->segmentation().running() && val(app, k + ".request") == "segment" &&
              d.pending(),
          "request: segment waits for the points the node names, as the scene's work in flight",
          val(app, k + ".status"));
    check(val(app, k + ".status") == "segment: waiting for the points at /vols.late",
          "and says what it waits for", val(app, k + ".status"));
    root("vols.late").data(boost::any(blob_seeds()));
    const bool settled = d.settle(); // before the check: its arguments are read in any order
    check(settled && seeded(k), "once they come it runs, seeded by them", val(app, k + ".status"));

    // The key pointed elsewhere is waited for again; a stop never waits; a source named no more
    // is waited for no more.
    set(app, k + ".source.points", "/vols.later");
    set(app, k + ".request", "stop");
    d.tick();
    check(val(app, k + ".request").empty() && val(app, k + ".status") == "nothing to stop",
          "a stop never waits for a source: it ends what runs", val(app, k + ".status"));
    set(app, k + ".request", "segment");
    d.tick(2);
    check(val(app, k + ".request") == "segment" &&
              val(app, k + ".status") == "segment: waiting for the points at /vols.later",
          "points pointed at another key are waited for again", val(app, k + ".status"));
    set(app, k + ".source.points", "");
    const bool released = d.settle();
    check(released && val(app, k + ".request").empty() && seeded(k),
          "and no more once the source names none: it runs with the classes it has",
          val(app, k + ".status"));
  }

  // ---- a session, written frames after the volume ----
  {
    realized_doc d(app, "sess",
                   doc("sess", "/vols.b", "      session: { state: /vols.sess }\n" + opens));
    const auto g = grid_of(d);
    if (!g) {
      check(false, "the session's grid exists");
      return;
    }
    const std::string k = g->stateName() + ".grid";
    d.tick(3);
    check(!g->segmentation().running() &&
              val(app, k + ".status") == "segment: waiting for the session at /vols.sess",
          "it waits for the session the node names too", val(app, k + ".status"));
    auto s = std::make_shared<cvc::volume_grid_session>();
    s->classes = *blob_seeds();
    root("vols.sess").data(boost::any(std::shared_ptr<const cvc::volume_grid_session>(s)));
    const bool settled = d.settle();
    check(settled && seeded(k), "and runs seeded by the session's classes",
          val(app, k + ".status"));
  }

  // ---- a dataset, loading as the document opens ----
  const std::shared_ptr<cvc::ariadne::DataStore> store = cvc::ariadne::DataStore::of(app);
  {
    const fs::path vgr = dir / "seeds.vgr";
    cvc::write_point_classes(app, *blob_seeds(), vgr.generic_string());
    cvc::ariadne::DataSpec seeds;
    seeds.name = "seeds";
    seeds.uri = vgr.generic_string();
    store->bind("landing", seeds); // "landing": the document's scope, its scene graph's prefix
    realized_doc d(app, "landing",
                   doc("landing", "/vols.b", "      points: { data: seeds }\n" + opens));
    const auto g = grid_of(d);
    if (!g) {
      check(false, "the dataset's grid exists");
      return;
    }
    const std::string k = g->stateName() + ".grid";
    const bool settled = d.settle();
    check(settled && seeded(k), "a dataset's seeds: the run takes them, however late they land",
          val(app, k + ".status"));
  }

  // ---- a dataset that fails to load ----
  {
    cvc::ariadne::DataSpec gone;
    gone.name = "gone";
    gone.uri = (dir / "no_such_seeds.vgr").generic_string();
    store->bind("gone", gone);
    realized_doc d(app, "gone", doc("gone", "/vols.b", "      points: { data: gone }\n" + opens));
    const auto g = grid_of(d);
    if (!g) {
      check(false, "the failed dataset's grid exists");
      return;
    }
    const std::string k = g->stateName() + ".grid";
    const bool settled = d.settle();
    check(settled && val(app, k + ".request").empty() &&
              val(app, k + ".status").find("no seeds") != std::string::npos,
          "a dataset that failed holds the request no longer: it runs, and says there are no seeds",
          val(app, k + ".status") + " (gone: " + cvc::ariadne::data_status(app, "gone.data.gone") +
              ")");
  }
}

// While the fronts advance, the planes show the labels so far. A cooperative run (as
// single-threaded wasm runs it, and CVC_SLICED_THREADING=cooperative here) gives the job about
// 4 ms a frame, so a run on a larger volume spans many frames, and some show the labels so far;
// a threaded run on the pool may finish within one chunk, so there it is reported, not required.
// The volume must be large enough that even a fast runner can't finish it inside one frame's
// slice: 56^3 did, on a package-linux runner (2026-11-26, all three tries), and then no frame sees
// the labels so far. 96^3 is about five times the work.
void live_labels() {
  cvc::app app;
  app.properties("system.log_verbosity", "0");
  cvc::gl::ariadne::register_cvcgl_extensions(app);
  constexpr int n = 96;
  cvc::state::instance(app)("vols.b").data(
      boost::any(std::make_shared<const cvc::volume>(blobs(app, n))));
  cvc::state::instance(app)("vols.p").data(boost::any(blob_seeds(n)));
  realized_doc d(app, "live",
                 doc("live", "/vols.b",
                     "      points: { state: /vols.p }\n      request: segment\n",
                     ", make_surfaces: false"));
  auto g = std::dynamic_pointer_cast<cvc::gl::VolumeGridNode>(d.sg.getGraphics("g"));
  if (!g) {
    check(false, "the live grid exists");
    return;
  }
  cvc::gl::VolumeGridSegmentation &seg = g->segmentation();
  bool saw_live = false, live_drawn = false;
  const bool settled = d.settle([&] {
    if (seg.showingLiveLabels()) {
      saw_live = true;
      const auto layer = seg.labelsOverlay(cvc::slice_axis::z);
      live_drawn = live_drawn || (layer && layer->isVisible() && layer->hasTexture());
    }
  });
  check(settled, "the larger run ends");
  const char *mode = std::getenv("CVC_SLICED_THREADING");
  if (mode && std::string(mode) == "cooperative") {
    check(saw_live, "a cooperative run shows the labels so far while it marches");
    check(live_drawn, "drawn on the planes");
  }
  std::printf("  [info] labels so far shown while marching (%d^3, %s): %s\n", n,
              mode ? mode : "automatic", saw_live ? "yes" : "no");
  check(!seg.showingLiveLabels() && seg.shownLabels() &&
            seg.shownLabels() == data_at<cvc::volume>(app, g->stateName() + ".grid.segment.labels"),
        "once done, the planes show the result's labels");
}

// Labels from elsewhere (labels:, grid.source.labels: a level-set segmentation's): drawn over the
// planes as they change, in two apps each with its own, until the tab's own run ends after them.
void labels_from_elsewhere() {
  const auto halves = [](cvc::app &app, int n, int from) { // 0 below x = from, then 1 and 2
    auto v = std::make_shared<cvc::volume>(app, cvc::dimension(n, n, n), cvc::UChar,
                                           cvc::bounding_box(0, 0, 0, n - 1.0, n - 1.0, n - 1.0));
    for (int k = 0; k < n; ++k)
      for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i)
          (*v)(i, j, k, i < from ? 0 : j < n / 2 ? 1 : 2);
    return std::shared_ptr<const cvc::volume>(v);
  };
  struct one {
    cvc::app app;
    std::unique_ptr<realized_doc> d;
    std::shared_ptr<cvc::gl::VolumeGridNode> g;
  } apps[2];
  for (one &o : apps) {
    o.app.properties("system.log_verbosity", "0");
    cvc::gl::ariadne::register_cvcgl_extensions(o.app);
    cvc::state::instance(o.app)("vols.b").data(
        boost::any(std::make_shared<const cvc::volume>(blobs(o.app))));
    cvc::state::instance(o.app)("vols.p").data(boost::any(blob_seeds()));
    o.d = std::make_unique<realized_doc>(
        o.app, "labels",
        doc("labels", "/vols.b",
            "      points: { state: /vols.p }\n      labels: { state: /tool.labels }\n",
            ", make_surfaces: false"));
    for (const std::string &w : o.d->warnings)
      check(false, "labels: realizes without warnings", w);
    o.g = std::dynamic_pointer_cast<cvc::gl::VolumeGridNode>(o.d->sg.getGraphics("g"));
    if (!o.g) {
      check(false, "the labelled grid exists");
      return;
    }
    o.d->tick(2);
  }
  one &a = apps[0];
  const std::string k = a.g->stateName() + ".grid";
  cvc::gl::VolumeGridSegmentation &seg = a.g->segmentation();
  check(val(a.app, k + ".source.labels") == "/tool.labels", "labels: seeds grid.source.labels",
        val(a.app, k + ".source.labels"));
  check(!seg.shownLabels(), "nothing there yet: no labels drawn");

  const auto put = [](one &o, const std::shared_ptr<const cvc::volume> &v) {
    cvc::state::instance(o.app)("tool.labels").data(boost::any(v));
    o.d->tick(2);
  };
  const auto first = halves(a.app, N, 12), second = halves(a.app, N, 6);
  put(a, first);
  const auto layer = seg.labelsOverlay(cvc::slice_axis::z);
  check(seg.shownLabels() == first && layer && layer->isVisible() && layer->hasTexture(),
        "a label volume put at the key draws over the planes");
  check(!apps[1].g->segmentation().shownLabels(), "in its own app alone");
  const std::size_t uploads = seg.layerUploads();
  a.d->tick(3);
  check(seg.layerUploads() == uploads, "unchanged labels are not drawn again");
  put(a, second);
  check(seg.shownLabels() == second && seg.layerUploads() == uploads + 3,
        "the next ones redraw all three planes");
  put(a, halves(a.app, N + 2, 6));
  check(layer && !layer->isVisible(), "labels of other dims are not drawn");
  put(a, second);
  set(a.app, k + ".segment.show", "0");
  a.d->tick(2);
  check(!layer->isVisible(), "the tab's Show hides them");
  set(a.app, k + ".segment.show", "1");
  a.d->tick(2);

  // The tab's run ends after them: its result draws, until they change again.
  set(a.app, k + ".request", "segment");
  check(a.d->settle(), "the seeded run ends");
  const auto own = data_at<cvc::volume>(a.app, k + ".segment.labels");
  check(own && seg.shownLabels() == own, "the seeded result draws once it is there");
  put(a, first);
  check(seg.shownLabels() == first, "then the next labels put at the key");
  cvc::state::instance(a.app)("tool.labels").data(boost::any());
  a.d->tick(2);
  check(seg.shownLabels() == own, "taken away, the seeded result draws again");
  put(a, first);
  put(a, halves(a.app, N + 2, 6));
  check(seg.shownLabels() == own && layer->isVisible(),
        "labels of other dims do not hide the seeded result");
  check(val(a.app, k + ".status").find("not drawn") != std::string::npos, "and the status says so",
        val(a.app, k + ".status"));
  // The key names nothing any more (a dataset closed), or is emptied.
  for (const char *gone : {"/tool.nothing_here", ""}) {
    set(a.app, k + ".source.labels", "/tool.labels");
    put(a, first);
    check(seg.shownLabels() == first, "the labels draw from their key");
    set(a.app, k + ".source.labels", gone);
    a.d->tick(2);
    check(seg.shownLabels() == own, "a key that names nothing draws no labels of its own", gone);
  }
  set(a.app, k + ".source.labels", "/tool.labels");

  // Another volume of the same dims elsewhere: the labels move with the planes.
  one &b = apps[1];
  put(b, halves(b.app, N, 12));
  const auto moved_layer = b.g->segmentation().labelsOverlay(cvc::slice_axis::z);
  const auto lowest_x = [&] {
    double x = 1e30;
    for (const auto &p : moved_layer->getGeometry()->points())
      x = std::min(x, double(p[0]));
    return x;
  };
  check(moved_layer && moved_layer->isVisible() && lowest_x() < 1.0,
        "the second app's labels lie on its volume");
  cvc::volume far_off = blobs(b.app);
  far_off.boundingBox() = cvc::bounding_box(100.0, 0.0, 0.0, 100.0 + N - 1.0, N - 1.0, N - 1.0);
  cvc::state::instance(b.app)("vols.b").data(
      boost::any(std::make_shared<const cvc::volume>(far_off)));
  for (int n = 0; n < 200 && lowest_x() < 90.0; ++n) {
    b.d->tick();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  check(lowest_x() > 90.0, "with a volume of another box they move to it",
        std::to_string(lowest_x()));

  if (!cvcgl_test::renderAvailable(a.app))
    return;
  cvc::gl::SceneRenderer sr(a.d->sg, 240, 240, /*offscreen=*/true);
  put(a, first);
  set(a.app, k + ".segment.show_surfaces", "0");
  a.d->tick();
  sr.setBackground(0, 0, 0);
  cvcgl_test::topView(sr, 11.5, 11.5, 13.0);
  a.d->tick();
  const cvcgl_test::Frame f = cvcgl_test::grab(sr);
  const auto at = [&](double x, double y) {
    const auto p = cvcgl_test::toPx(sr, x, y, 12.0);
    return f.at(int(p[0]), int(p[1]));
  };
  const auto colour = [&](double x, double y) {
    const unsigned char *c = at(x, y);
    return std::array<int, 3>{c[0], c[1], c[2]};
  };
  const auto apart = [](const std::array<int, 3> &p, const std::array<int, 3> &q) {
    return std::abs(p[0] - q[0]) + std::abs(p[1] - q[1]) + std::abs(p[2] - q[2]);
  };
  const auto clear = colour(1.0, 1.0), one_c = colour(22.0, 2.0), two_c = colour(22.0, 22.0);
  check(std::max({clear[0], clear[1], clear[2]}) - std::min({clear[0], clear[1], clear[2]}) < 12,
        "label 0 leaves the plane as it is");
  check(apart(one_c, clear) > 60 && apart(two_c, clear) > 60 && apart(one_c, two_c) > 60,
        "labels 1 and 2 each draw in a colour of their own");
  // The palette has eight colours: label 9 is its first, darker.
  const auto nine = std::make_shared<cvc::volume>(*first);
  for (int z = 0; z < N; ++z)
    for (int y = N / 2; y < N; ++y)
      for (int x = 12; x < N; ++x)
        (*nine)(x, y, z, 9);
  put(a, nine);
  a.d->tick();
  const cvcgl_test::Frame f9 = cvcgl_test::grab(sr);
  const auto p1 = cvcgl_test::toPx(sr, 22.0, 2.0, 12.0),
             p9 = cvcgl_test::toPx(sr, 22.0, 22.0, 12.0);
  const unsigned char *c1 = f9.at(int(p1[0]), int(p1[1])), *c9 = f9.at(int(p9[0]), int(p9[1]));
  const int apart_9 = std::abs(c1[0] - c9[0]) + std::abs(c1[1] - c9[1]) + std::abs(c1[2] - c9[2]);
  check(apart_9 > 15, "labels 1 and 9 differ too", std::to_string(apart_9));
}

// Rendered (offscreen): each class's labels show over the plane in its colour, the plane's grey
// where nothing is labelled. Skips where nothing rasterises unless CVC_REQUIRE_RENDER=1.
void rendered() {
  cvc::app app;
  app.properties("system.log_verbosity", "0");
  if (!cvcgl_test::renderAvailable(app))
    return;
  cvc::gl::ariadne::register_cvcgl_extensions(app);
  cvc::state::instance(app)("vols.b").data(
      boost::any(std::make_shared<const cvc::volume>(blobs(app))));
  cvc::state::instance(app)("vols.p").data(boost::any(blob_seeds()));
  realized_doc d(app, "seg_draw",
                 doc("segmentation draw", "/vols.b",
                     "      points: { state: /vols.p }\n      request: segment\n"
                     "      display: { crosshairs: false, show_points: false }\n"));
  for (const std::string &w : d.warnings)
    check(false, "the drawn document realizes without warnings", w);
  auto g = std::dynamic_pointer_cast<cvc::gl::VolumeGridNode>(d.sg.getGraphics("g"));
  if (!g) {
    check(false, "the drawn grid exists");
    return;
  }
  const std::string k = g->stateName() + ".grid";
  check(d.settle(), "the drawn document's segmentation ends");
  // The classes' colours: red and blue, as the rows say.
  set(app, k + ".segment.rows.0.color", "1,0,0");
  set(app, k + ".segment.rows.1.color", "0,0,1");
  set(app, k + ".segment.show_surfaces", "0"); // the 3D surfaces would cover the plane
  d.tick();
  cvc::gl::SceneRenderer sr(d.sg, 240, 240, /*offscreen=*/true);
  sr.setBackground(0, 0, 0);
  cvcgl_test::topView(sr, 11.5, 11.5, 13.0);
  d.tick();
  const cvcgl_test::Frame f = cvcgl_test::grab(sr);
  const auto px = [&sr](double x, double y) { return cvcgl_test::toPx(sr, x, y, 12.0); };
  // Points of each blob labelled by its class, off the seeds; and a corner labelled by none.
  check(cvcgl_test::hueNear(f, px(6.0, 14.0), 1, 0), "the left class's labels draw red");
  check(cvcgl_test::hueNear(f, px(18.0, 14.0), 1, 2), "the right class's labels draw blue");
  const unsigned char *corner = f.at(int(px(1.0, 1.0)[0]), int(px(1.0, 1.0)[1]));
  check(!cvcgl_test::isHue(corner, 0) && !cvcgl_test::isHue(corner, 2),
        "an unlabelled voxel shows the plane alone");
}

} // namespace

int main() {
  const fs::path dir =
      fs::temp_directory_path() /
      ("cvcgl_volume_grid_segment_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  run();
  opens_segmented_and_two_apps();
  request_waits_for_its_seeds(dir);
  live_labels();
  labels_from_elsewhere();
  rendered();
  std::error_code ec;
  fs::remove_all(dir, ec);
  return cvcgl_test::finish("cvcgl_volume_grid_segment");
}
