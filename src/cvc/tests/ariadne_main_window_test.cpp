// Application settings (docs/roadmap/ARIADNE_SHELL.md 4.14, docs/ARIADNE.md §5.31): the main
// window's description and its leaves, its geometry, each kind handed to the backend, the override
// gate, and the settings pages applications add.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/main_window.h>
#include <cvc/ariadne/media_player.h>
#include <cvc/ariadne/scene_adapter.h>
#include <cvc/ariadne/tvision_backend.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/core/notify.h>
#include <cvc/image/image.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <vector>

using namespace cvc::ariadne;
namespace fs = std::filesystem;

namespace {

// A backend that draws nothing and records what the walk hands it: each frame's main window, the
// sections begun, the windows, the checkboxes and the bound texts. It opens every menu, and picks
// the menu item whose label holds `click` (a notification in the bell's menu).
struct RecordingBackend : Backend {
  std::vector<MainWindowDraw> drawn; // this frame's draw_main_window calls
  std::vector<std::string> sections, windows, checkboxes, texts;
  std::string click;
  // What it says it draws: a GL window by default (colour, real pixels); `terminal` a colour
  // terminal without pixels (half-blocks); `mono` a terminal without colour.
  bool terminal = false, mono = false;

  Capabilities capabilities() const override {
    Capabilities c;
    c.windows = true;
    c.menubar = true;
    c.color = !mono;
    c.bitmap = !terminal && !mono;
    c.terminal = terminal || mono;
    return c;
  }
  void begin_frame() override {
    drawn.clear();
    sections.clear();
    windows.clear();
    checkboxes.clear();
    texts.clear();
  }
  void draw_main_window(const MainWindowDraw &mw) override { drawn.push_back(mw); }
  bool begin_section(const char *title, const char *) override {
    sections.emplace_back(title);
    return true;
  }
  bool begin_main_menu_bar() override { return true; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return true; }
  void end_menu() override {}
  bool begin_window(const char *title, const char *, const Size &, float, bool *) override {
    windows.emplace_back(title);
    return true;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *t) override { texts.emplace_back(t); }
  void text_value(const char *l, const std::string &v) override {
    texts.push_back(std::string(l) + ": " + v);
  }
  void separator() override {}
  bool button(const char *) override { return false; }
  bool menu_item_action(const char *label) override {
    if (click.empty() || std::string(label).find(click) == std::string::npos)
      return false;
    click.clear();
    return true;
  }
  BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  BoolEdit checkbox(const char *label, bool value) override {
    checkboxes.push_back(std::string(label) + (value ? "=1" : "=0"));
    return {};
  }
  IntEdit slider_int(const char *, const char *, int, int, int) override { return {}; }
  DoubleEdit slider_double(const char *, const char *, double, double, double,
                           const char *) override {
    return {};
  }
  IndexEdit combo(const char *, int, const std::vector<std::string> &) override { return {}; }
  StringEdit input_text(const char *, const char *, const std::string &current, bool) override {
    StringEdit e;
    e.value = current;
    return e;
  }

  bool has(const std::vector<std::string> &v, const std::string &s) const {
    return std::find(v.begin(), v.end(), s) != v.end();
  }
  std::string dump() const {
    std::string out = "sections:";
    for (const std::string &s : sections)
      out += " [" + s + "]";
    out += "; checkboxes:";
    for (const std::string &s : checkboxes)
      out += " [" + s + "]";
    out += "; windows:";
    for (const std::string &s : windows)
      out += " [" + s + "]";
    return out;
  }
};

fs::path write_doc(const fs::path &dir, const std::string &name, const std::string &text) {
  fs::create_directories((dir / name).parent_path());
  const fs::path p = dir / name;
  std::ofstream(p, std::ios::binary) << text;
  return p;
}

// The value at `path`, or "" when there is none (it makes no node).
std::string peek(cvc::app &app, const std::string &path) {
  const cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? const_cast<cvc::state *>(n)->value() : std::string();
}

void put(cvc::app &app, const std::string &path, const std::string &value) {
  cvc::state::instance(app)(path).value(value);
}

template <class Pred> bool pump_until(Runtime &rt, Pred pred, int budget_ms = 10000) {
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + milliseconds(budget_ms);
  while (steady_clock::now() < deadline) {
    rt.render();
    rt.drain();
    if (pred())
      return true;
    std::this_thread::sleep_for(milliseconds(2));
  }
  return false;
}

// Run `program` as a program of the mount at `scope`, pumping frames until it ends: "", or why it
// failed or did not end.
std::string run_in(Runtime &rt, const std::string &scope, const std::string &program) {
  bool ended = false;
  std::string how = "unset";
  LaneProcess p;
  p.program = program;
  p.name = "sh18";
  p.scope = scope;
  p.done = [&](const std::string &h) {
    ended = true;
    how = h;
  };
  rt.start_process(std::move(p));
  return pump_until(rt, [&] { return ended; }) ? how : "timed out";
}

MainWindow from(const std::vector<std::pair<std::string, std::string>> &leaves,
                std::vector<std::string> *warns = nullptr) {
  return main_window_from_leaves(
      [&](std::string_view leaf) {
        for (const auto &[k, v] : leaves)
          if (k == leaf)
            return v;
        return std::string();
      },
      warns);
}

// A player with one frame to show.
class OneFramePlayer : public media::Player {
public:
  void play() override { state_ = media::PlayerState::Playing; }
  void pause() override { state_ = media::PlayerState::Paused; }
  void seek(double) override {}
  void set_muted(bool) override {}
  media::PlayerState state() const override { return state_; }
  double position() const override { return 0.0; }
  double duration() const override { return 1.0; }
  std::string error() const override { return std::string(); }
  bool frame(cvc::image &out, long &gen) override {
    if (gen >= 1)
      return false;
    out = cvc::image(8, 4, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
    std::fill(out.data(), out.data() + 8 * 4 * 4, static_cast<unsigned char>(90));
    gen = 1;
    return true;
  }

private:
  media::PlayerState state_ = media::PlayerState::Ready;
};

// A description with every field away from its default.
MainWindow every_field() {
  MainWindow mw;
  mw.show = MainWindowShow::Gradient;
  mw.image_src = "cvc://share/backgrounds/dunes.png";
  mw.image_fit = MainWindowFit::Tile;
  mw.video_src = "file:///videos/sea.webm";
  mw.video_fit = MainWindowFit::Center;
  mw.video_loop = false;
  mw.video_muted = false;
  mw.color = {0.25f, 0.5f, 0.75f};
  mw.gradient_colors = {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.1f, 0.2f, 0.3f}};
  mw.gradient_at = {0.0f, -1.0f, 0.9f};
  mw.gradient_angle = 135.0f;
  mw.override = MainWindowOverride::Never;
  return mw;
}

} // namespace

// ---- the description and its leaves ------------------------------------------------------------

TEST(MainWindowLeaves, TheDefaultsReadBack) {
  const MainWindow mw;
  EXPECT_EQ(from(main_window_leaves(mw)), mw);
  EXPECT_EQ(mw.show, MainWindowShow::Scene) << "the default main window is the 3D scene";
  EXPECT_EQ(mw.override, MainWindowOverride::Ask);
  EXPECT_EQ(from({}), mw) << "no leaf set: every default";
}

// The settings round-trip: every field written to the state tree reads back the same, and the
// subtree's leaves copied one by one to a fresh app (what a saver keeps and writes back) give the
// same description there.
TEST(MainWindowLeaves, EveryFieldRoundTripsThroughTheStateTree) {
  const MainWindow mw = every_field();
  cvc::app a;
  write_main_window(a, "ui.shell.shell.settings.main_window", mw);
  EXPECT_EQ(read_main_window(a, "ui.shell.shell.settings.main_window"), mw);
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.show"), "gradient");
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.image.fit"), "tile");
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.override"), "never");
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.gradient.colors.2"), "0.1,0.2,0.3");
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.gradient.at.2"), "0.9");
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.gradient.at.1"), "")
      << "a colour with no place has no at leaf";

  cvc::app b;
  for (const auto &[leaf, text] : main_window_leaves(mw)) {
    const std::string v = peek(a, "ui.shell.shell.settings.main_window." + leaf);
    EXPECT_EQ(v, text) << leaf;
    put(b, "other.prefix.mw." + leaf, v);
  }
  EXPECT_EQ(read_main_window(b, "other.prefix.mw"), mw);
}

TEST(MainWindowLeaves, TheLiteralFieldsAreDefaultsUnderABoundSubtree) {
  const std::vector<std::pair<std::string, std::string>> literal = {{"show", "image"},
                                                                    {"image.src", "dunes.png"},
                                                                    {"image.fit", "stretch"},
                                                                    {"color", "#336699"}};
  cvc::app a;
  put(a, "s.mw.show", "color");
  const MainWindow mw = read_main_window(a, "s.mw", literal);
  EXPECT_EQ(mw.show, MainWindowShow::Color) << "the subtree's leaf wins";
  EXPECT_EQ(mw.image_src, "dunes.png") << "the literal field where the subtree has none";
  EXPECT_EQ(mw.image_fit, MainWindowFit::Fill) << "stretch is fill";
  EXPECT_NEAR(mw.color[0], 0x33 / 255.0f, 1e-6f);
  put(a, "s.mw.show", "");
  EXPECT_EQ(read_main_window(a, "s.mw", literal).show, MainWindowShow::Image)
      << "an emptied leaf takes the default again";
}

TEST(MainWindowLeaves, ABadLeafWarnsAndKeepsTheDefault) {
  std::vector<std::string> warns;
  const MainWindow mw = from({{"show", "hologram"},
                              {"image.fit", "squash"},
                              {"color", "plaid"},
                              {"gradient.angle", "steep"},
                              {"override", "maybe"},
                              {"video.loop", "sometimes"}},
                             &warns);
  EXPECT_EQ(mw, MainWindow{});
  EXPECT_EQ(warns.size(), 6u);
  MainWindowFit f;
  ASSERT_TRUE(parse_main_window_fit("Centre", f));
  EXPECT_EQ(f, MainWindowFit::Center);
  MainWindowShow s;
  ASSERT_TRUE(parse_main_window_show("colour", s));
  EXPECT_EQ(s, MainWindowShow::Color);
}

// ---- geometry ----------------------------------------------------------------------------------

TEST(MainWindowGeometry, GradientStopsArePlacedAsCssPlacesThem) {
  MainWindow mw;
  mw.gradient_colors = {{0, 0, 0}, {1, 1, 1}, {0, 0, 1}};
  GradientStops s = gradient_stops(mw);
  EXPECT_EQ(s.at, (std::vector<float>{0.0f, 0.5f, 1.0f})) << "spread evenly";
  mw.gradient_at = {-1.0f, 0.8f, -1.0f};
  EXPECT_EQ(gradient_stops(mw).at, (std::vector<float>{0.0f, 0.8f, 1.0f}));
  mw.gradient_at = {0.5f, -1.0f, 0.2f};
  EXPECT_EQ(gradient_stops(mw).at, (std::vector<float>{0.5f, 0.5f, 0.5f}))
      << "a place before an earlier one's moves up to it";
  mw.gradient_colors = {{0.2f, 0.3f, 0.4f}};
  mw.gradient_at.clear();
  s = gradient_stops(mw);
  ASSERT_EQ(s.colors.size(), 2u) << "one colour: flat";
  EXPECT_EQ(s.colors[0], s.colors[1]);
}

TEST(MainWindowGeometry, TheGradientLineFollowsCssAngles) {
  const float w = 400.0f, h = 200.0f;
  // 180: top to bottom.
  EXPECT_NEAR(gradient_param(180.0f, w, h, 123.0f, 0.0f), 0.0f, 1e-5f);
  EXPECT_NEAR(gradient_param(180.0f, w, h, 7.0f, h), 1.0f, 1e-5f);
  // 0: bottom to top.
  EXPECT_NEAR(gradient_param(0.0f, w, h, 50.0f, h), 0.0f, 1e-5f);
  EXPECT_NEAR(gradient_param(0.0f, w, h, 50.0f, 0.0f), 1.0f, 1e-5f);
  // 90: left to right.
  EXPECT_NEAR(gradient_param(90.0f, w, h, 0.0f, 30.0f), 0.0f, 1e-5f);
  EXPECT_NEAR(gradient_param(90.0f, w, h, w, 30.0f), 1.0f, 1e-5f);
  // 45: the line is as long as the corners need, so the bottom-left corner is the start and the
  // top-right the end, and the centre the middle.
  EXPECT_NEAR(gradient_param(45.0f, w, h, 0.0f, h), 0.0f, 1e-5f);
  EXPECT_NEAR(gradient_param(45.0f, w, h, w, 0.0f), 1.0f, 1e-5f);
  EXPECT_NEAR(gradient_param(45.0f, w, h, w / 2, h / 2), 0.5f, 1e-5f);
}

// Every band's vertex carries the gradient's colour at that point, and the bands cover the area
// once, at 0, 90, 135 and 200 degrees, two and three colours, one placed.
TEST(MainWindowGeometry, TheGradientsBandsCoverTheAreaWithItsColours) {
  const float w = 640.0f, h = 360.0f;
  MainWindow mw;
  for (int colours : {2, 3})
    for (float angle : {0.0f, 90.0f, 135.0f, 200.0f}) {
      mw.gradient_colors = {{1, 0, 0}, {0, 0, 1}};
      mw.gradient_at.clear();
      if (colours == 3) {
        mw.gradient_colors = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        mw.gradient_at = {-1.0f, 0.3f, -1.0f};
      }
      const GradientStops s = gradient_stops(mw);
      double area = 0.0;
      for (const GradientPolygon &g : gradient_polygons(s, angle, w, h)) {
        ASSERT_GE(g.size(), 3u);
        double a = 0.0;
        for (std::size_t i = 0; i < g.size(); ++i) {
          const GradientVertex &p = g[i], &q = g[(i + 1) % g.size()];
          a += static_cast<double>(p.x) * q.y - static_cast<double>(q.x) * p.y;
          const std::array<float, 3> want =
              gradient_color(s, gradient_param(angle, w, h, p.x, p.y));
          for (int k = 0; k < 3; ++k)
            EXPECT_NEAR(p.rgb[k], want[k], 1e-3f) << angle << " deg, " << colours << " colours";
        }
        area += std::abs(a) / 2.0;
      }
      EXPECT_NEAR(area, static_cast<double>(w) * h, 1.0) << angle << " deg";
    }
}

TEST(MainWindowGeometry, APictureIsPlacedForEachFit) {
  const float w = 800.0f, h = 600.0f;
  // A 400 x 100 picture.
  auto q = image_quads(MainWindowFit::Fill, w, h, 400.0f, 100.0f);
  ASSERT_EQ(q.size(), 1u);
  EXPECT_FLOAT_EQ(q[0].x1, w);
  EXPECT_FLOAT_EQ(q[0].u1, 1.0f);
  q = image_quads(MainWindowFit::Cover, w, h, 400.0f, 100.0f); // scaled by 6: 2400 x 600
  ASSERT_EQ(q.size(), 1u);
  EXPECT_FLOAT_EQ(q[0].x1, w);
  EXPECT_FLOAT_EQ(q[0].y1, h);
  EXPECT_NEAR(q[0].u0, (1.0f - 800.0f / 2400.0f) / 2.0f, 1e-6f) << "the middle third";
  EXPECT_NEAR(q[0].u1 - q[0].u0, 800.0f / 2400.0f, 1e-6f);
  EXPECT_FLOAT_EQ(q[0].v0, 0.0f);
  q = image_quads(MainWindowFit::Contain, w, h, 400.0f, 100.0f); // scaled by 2: 800 x 200
  ASSERT_EQ(q.size(), 1u);
  EXPECT_FLOAT_EQ(q[0].x0, 0.0f);
  EXPECT_FLOAT_EQ(q[0].y0, 200.0f);
  EXPECT_FLOAT_EQ(q[0].y1, 400.0f);
  q = image_quads(MainWindowFit::Center, w, h, 400.0f, 100.0f);
  ASSERT_EQ(q.size(), 1u);
  EXPECT_FLOAT_EQ(q[0].x0, 200.0f);
  EXPECT_FLOAT_EQ(q[0].y0, 250.0f);
  q = image_quads(MainWindowFit::Center, w, h, 1000.0f, 100.0f); // wider than the area: cropped
  EXPECT_FLOAT_EQ(q[0].x0, 0.0f);
  EXPECT_FLOAT_EQ(q[0].x1, w);
  EXPECT_NEAR(q[0].u0, 0.1f, 1e-6f);
  EXPECT_NEAR(q[0].u1, 0.9f, 1e-6f);
  q = image_quads(MainWindowFit::Tile, w, h, 300.0f, 250.0f); // 3 x 3 tiles, the last cut
  ASSERT_EQ(q.size(), 9u);
  EXPECT_FLOAT_EQ(q[2].x0, 600.0f);
  EXPECT_FLOAT_EQ(q[2].x1, w);
  EXPECT_NEAR(q[2].u1, 200.0f / 300.0f, 1e-6f);
  EXPECT_NEAR(q[8].v1, 100.0f / 250.0f, 1e-6f);
  EXPECT_LE(image_quads(MainWindowFit::Tile, 4000.0f, 4000.0f, 1.0f, 1.0f).size(), 16384u)
      << "a tiny picture is tiled at a multiple of its size";
}

// ---- the main window in a running document ------------------------------------------------------

namespace {

const char *const kMainDoc = R"(meta: { name: Desk, min_libcvc: "0.0.0" }
main_window:
  bind: desk.mw
  show: gradient
  gradient: { angle: 90, colors: ["#ff0000", {color: "#0000ff", at: 0.75}] }
root:
  - text: hello
)";

} // namespace

// Each kind reaches the backend as the subtree says, ahead of every window; a picture by its
// published name; `scene` leaves the main view to show, and a host without one gets the colour.
TEST(MainWindowRuntime, EachKindIsHandedToTheBackend) {
  const fs::path dir = fs::temp_directory_path() / "ariadne_main_window_kinds";
  fs::remove_all(dir);
  const fs::path doc = write_doc(dir, "desk.ari", kMainDoc);
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  RecordingBackend be;
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(doc.string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  Runtime &rt = art.runtime();

  rt.render();
  ASSERT_EQ(be.drawn.size(), 1u);
  EXPECT_EQ(be.drawn[0].look.show, MainWindowShow::Gradient) << "the literal field";
  EXPECT_FLOAT_EQ(be.drawn[0].look.gradient_angle, 90.0f);
  ASSERT_EQ(be.drawn[0].look.gradient_colors.size(), 2u);
  EXPECT_EQ(be.drawn[0].look.gradient_at, (std::vector<float>{-1.0f, 0.75f}));
  EXPECT_FALSE(rt.main_window_shows_scene());

  put(app, "ui.desk.desk.mw.show", "color");
  put(app, "ui.desk.desk.mw.color", "0.2,0.4,0.6");
  rt.render();
  ASSERT_EQ(be.drawn.size(), 1u);
  EXPECT_EQ(be.drawn[0].look.show, MainWindowShow::Color);
  EXPECT_FLOAT_EQ(be.drawn[0].look.color[1], 0.4f);

  // A picture by a published image's name is handed over as it is, with its fit.
  put(app, "ui.desk.desk.mw.show", "image");
  put(app, "ui.desk.desk.mw.image.src", "wallpaper");
  put(app, "ui.desk.desk.mw.image.fit", "tile");
  rt.render();
  ASSERT_EQ(be.drawn.size(), 1u);
  EXPECT_EQ(be.drawn[0].image, "wallpaper");
  EXPECT_EQ(be.drawn[0].look.image_fit, MainWindowFit::Tile);

  // A video on a host with no player: its source and fit, and no picture (the colour shows).
  put(app, "ui.desk.desk.mw.show", "video");
  put(app, "ui.desk.desk.mw.video.src", "file:///nowhere/sea.webm");
  put(app, "ui.desk.desk.mw.video.fit", "contain");
  rt.render();
  ASSERT_EQ(be.drawn.size(), 1u);
  EXPECT_EQ(be.drawn[0].look.show, MainWindowShow::Video);
  EXPECT_EQ(be.drawn[0].look.video_fit, MainWindowFit::Contain);
  EXPECT_EQ(be.drawn[0].image, "");
  // With a player: its newest frame, as a published picture, from a silent looping player.
  media::PlayerSource made;
  OneFramePlayer *live = nullptr;
  media::register_player_factory(app, [&made, &live](const media::PlayerSource &src) {
    made = src;
    auto p = std::make_unique<OneFramePlayer>();
    live = p.get();
    return p;
  });
  put(app, "ui.desk.desk.mw.video.src", "file:///nowhere/sea2.webm");
  ASSERT_TRUE(pump_until(rt, [&] { return !be.drawn.empty() && !be.drawn[0].image.empty(); }))
      << "no frame";
  EXPECT_TRUE(made.loop && made.muted && !made.audio) << "silent and looping by default";
  EXPECT_EQ(made.uri, "file:///nowhere/sea2.webm");
  // It plays only while it is shown: another kind pauses it, and it plays again when it is back.
  ASSERT_NE(live, nullptr);
  EXPECT_EQ(live->state(), media::PlayerState::Playing);
  put(app, "ui.desk.desk.mw.show", "color");
  rt.render();
  EXPECT_EQ(live->state(), media::PlayerState::Paused) << "not shown, so paused";
  put(app, "ui.desk.desk.mw.show", "video");
  EXPECT_TRUE(pump_until(rt, [&] { return live->state() == media::PlayerState::Playing; }))
      << "shown again, so it plays";
  media::register_player_factory(app, nullptr);

  // scene: the host's main view; this Runtime has no scene adapter, so the colour stands in.
  put(app, "ui.desk.desk.mw.show", "scene");
  EXPECT_TRUE(rt.main_window_shows_scene());
  rt.render();
  ASSERT_EQ(be.drawn.size(), 1u);
  EXPECT_EQ(be.drawn[0].look.show, MainWindowShow::Color);
  rt.set_scene_capable(true);
  rt.render();
  ASSERT_EQ(be.drawn.size(), 1u);
  EXPECT_EQ(be.drawn[0].look.show, MainWindowShow::Scene) << "a host with a scene shows it";
  fs::remove_all(dir);
}

// A picture by URI loads through the picture cache and is handed over once it is in.
TEST(MainWindowRuntime, APictureByUriIsHandedOverOnceLoaded) {
  const fs::path dir = fs::temp_directory_path() / "ariadne_main_window_picture";
  fs::remove_all(dir);
  fs::create_directories(dir);
  cvc::app app;
  { // An 8 x 4 picture beside the document, which a relative file:// URI names (§5.11).
    cvc::image img(8, 4, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
    std::fill(img.data(), img.data() + 8 * 4 * 4, static_cast<unsigned char>(180));
    cvc::write_image(app, img, (dir / "wall.png").string(), 95);
  }
  const fs::path doc = write_doc(dir, "desk.ari",
                                 "meta: { name: Desk, min_libcvc: \"0.0.0\" }\nmain_window:\n"
                                 "  show: image\n  image: { src: file://wall.png, fit: cover }\n"
                                 "root:\n  - text: hello\n");
  AppRuntime art(app, "ui.desk");
  RecordingBackend be;
  art.set_backend(be);
  art.load(doc.string());
  Runtime &rt = art.runtime();
  ASSERT_TRUE(pump_until(rt, [&] { return !be.drawn.empty() && !be.drawn[0].image.empty(); }))
      << "the picture never loaded";
  EXPECT_EQ(be.drawn[0].look.image_fit, MainWindowFit::Cover);
  fs::remove_all(dir);
}

TEST(MainWindowRuntime, AMountedDocumentsMainWindowIsIgnored) {
  const fs::path dir = fs::temp_directory_path() / "ariadne_main_window_mounted";
  fs::remove_all(dir);
  write_doc(dir, "inner.ari",
            "meta: { name: Inner, min_libcvc: \"0.0.0\" }\nmain_window: { show: color }\n"
            "front: inner.front\nroot:\n  - text: inner\n");
  const fs::path doc = write_doc(dir, "outer.ari",
                                 "meta: { name: Outer, min_libcvc: \"0.0.0\" }\nroot:\n"
                                 "  - load: inner.ari\n    as: inner\n");
  cvc::app app;
  AppRuntime art(app, "ui.outer");
  RecordingBackend be;
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(doc.string());
  int ignored = 0;
  for (const std::string &w : warns)
    ignored +=
        w.find("is ignored — the main window is the outermost document's") != std::string::npos;
  EXPECT_EQ(ignored, 2) << "main_window: and front:";
  art.runtime().render();
  EXPECT_TRUE(be.drawn.empty()) << "the outer document has no main_window:";
  EXPECT_TRUE(art.runtime().main_window_shows_scene());
}

// ---- the override gate and applications' pages
// ---------------------------------------------------

namespace {

const char *const kShellDoc = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
front: shell.front
main_window:
  bind: shell.settings.main_window
  show: color
notifications: true
menubar:
  - menu: Apps
    items:
      - menu_item: About
        on: (state-set "about" "1")
windows:
  - window: Settings
    children:
      - app_settings: main_window
      - app_settings: applications
root:
  - mounts: shell.apps
)";
// What the shell's slot grants its applications, as shell.ari's does: the two defaults and
// request.main_view (ARIADNE_SHELL.md 4.5).
const char *const kGrantingSlot = "    grants: [extend.tray, extend.settings, request.main_view]\n";

const char *const kRacerAsks = "requires:\n  - {name: request.main_view, optional: true}\n";
const char *const kRacerDoc = R"(meta: { name: Racer, min_libcvc: "0.0.0" }
requires:
  - {name: request.main_view, optional: true}
contributes:
  settings:
    - page: Display
      children:
        - checkbox: Show the HUD
          bind: settings.hud
    - page: Driving
      section: main_window
      children:
        - checkbox: Assist
          bind: settings.assist
root:
  - text: racing
)";

// A host with gl.scene: only an application with a scene this host draws can be in front
// (ARIADNE_SHELL.md 4.4, SH6), so the gate's racer has a scene and the shell a scene adapter that
// realizes it (it draws nothing).
struct DrawsScenes : SceneAdapter {
  bool draws_mounts() const override { return true; }
  void realize(const Scene &, const std::string &, std::vector<std::string> *) override {}
  bool realize_mount(const std::string &, const Scene &, const std::vector<Scene> &,
                     const std::string &, std::vector<std::string> *) override {
    return true;
  }
  bool show_front(const std::string &) override { return true; }
  void sync_visibility(cvc::app &) override {}
  void tick() override {}
};
std::string with_scene(std::string doc) {
  const std::size_t at = doc.find("root:");
  if (at != std::string::npos)
    doc.insert(at, "scene:\n  nodes:\n    - { node: car, source: { primitive: cube } }\n");
  return doc;
}

struct Shell {
  fs::path dir;
  cvc::app app;
  DrawsScenes scene;
  AppRuntime art{app, "ui.shell", &scene};
  RecordingBackend be;
  explicit Shell(const std::string &name, const std::string &racer = kRacerDoc,
                 const std::string &slot = kGrantingSlot)
      : dir(fs::temp_directory_path() / name) {
    fs::remove_all(dir);
    const fs::path shell = write_doc(dir, "shell.ari", std::string(kShellDoc) + slot);
    racer_uri = write_doc(dir, "racer.ari", with_scene(racer)).generic_string();
    art.set_backend(be);
    art.load(shell.string());
  }
  ~Shell() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  Runtime &rt() { return art.runtime(); }
  bool open(const std::string &as) {
    put(app, "ui.shell.shell.apps." + as + ".uri", racer_uri);
    return pump_until(rt(),
                      [&] { return peek(app, "ui.shell.shell.apps." + as + ".status") == "open"; });
  }
  // The application's request, as its own program makes it: granted, asked or refused.
  std::string ask(const std::string &as, const std::string &to = "main") {
    const std::string how = run_in(rt(), "ui.shell.includes." + as,
                                   "(state-set \"answer\" (app-request-view \"" + to + "\"))");
    return how.empty() ? peek(app, "ui.shell.includes." + as + ".answer") : how;
  }
  std::string front() { return peek(app, "ui.shell.shell.front"); }
  int asking() {
    int n = 0;
    for (const cvc::notification_entry &e : cvc::notifications(app))
      n += e.text.find("asks to take over the main window") != std::string::npos;
    return n;
  }
  std::string racer_uri;
};

} // namespace

// The override setting answers an application's request: never refuses, always grants, ask puts it
// to the user once (Allow grants, and the answer holds for the run); never later sends back an
// application a request put in front, and leaves one the user put there.
TEST(MainWindowGate, TheOverrideSettingAnswersAnApplicationsRequest) {
  Shell s("ariadne_main_window_gate");
  ASSERT_TRUE(s.open("racer"));

  put(s.app, "ui.shell.shell.settings.main_window.override", "never");
  EXPECT_EQ(s.ask("racer"), "refused");
  EXPECT_EQ(s.front(), "");
  EXPECT_EQ(s.asking(), 0) << "never posts nothing";

  put(s.app, "ui.shell.shell.settings.main_window.override", "always");
  EXPECT_EQ(s.ask("racer"), "granted");
  EXPECT_EQ(s.front(), "racer");
  s.rt().render();
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.apps.racer.front"), "1") << "the mirror";
  EXPECT_EQ(s.ask("racer", "window"), "granted");
  EXPECT_EQ(s.front(), "") << "it gave the main window back";
  s.rt().render();
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.apps.racer.front"), "0");

  put(s.app, "ui.shell.shell.settings.main_window.override", "ask");
  EXPECT_EQ(s.ask("racer"), "asked");
  EXPECT_EQ(s.front(), "");
  EXPECT_EQ(s.asking(), 1);
  EXPECT_EQ(s.ask("racer"), "asked");
  EXPECT_EQ(s.asking(), 1) << "a second request while one waits posts nothing more";
  s.rt().render();
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.apps.racer.main_view"), "asked");
  // Allow: the notice's click, in the bell's menu.
  s.be.click = "asks to take over the main window";
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.front() == "racer"; }));
  EXPECT_EQ(s.asking(), 0) << "answered: the notice goes";
  s.rt().render();
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.apps.racer.main_view"), "allowed");
  EXPECT_EQ(s.ask("racer", "window"), "granted");
  EXPECT_EQ(s.ask("racer"), "granted") << "allowed for the run";

  // never: the requested front application goes back at the next frame.
  put(s.app, "ui.shell.shell.settings.main_window.override", "never");
  s.rt().render();
  EXPECT_EQ(s.front(), "");
  // ... and one the user put there stays.
  std::string how;
  s.art.run_program("(app-view \"racer\" \"main\")", [&](const std::string &h) { how = h; });
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.front() == "racer"; })) << how;
  for (int i = 0; i < 3; ++i)
    s.rt().render();
  EXPECT_EQ(s.front(), "racer") << "the user's choice is never sent back";

  // A dismissed notice may be asked again.
  put(s.app, "ui.shell.shell.settings.main_window.override", "ask");
  s.art.run_program("(app-view \"racer\" \"window\")", nullptr);
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.front().empty(); }));
}

// The grant says who may ask (ARIADNE_SHELL.md 4.5, 4.14): an application that does not hold
// request.main_view is refused whatever the override says, and the user is never asked. It holds
// it only when it asked for it and its slot grants it.
TEST(MainWindowGate, AnApplicationWithoutRequestMainViewIsRefused) {
  {
    // It asks for it, and the slot grants only the defaults.
    Shell s("ariadne_main_window_ungranted", kRacerDoc, "");
    ASSERT_TRUE(s.open("racer"));
    put(s.app, "ui.shell.shell.settings.main_window.override", "always");
    EXPECT_EQ(s.ask("racer"), "refused");
    put(s.app, "ui.shell.shell.settings.main_window.override", "ask");
    EXPECT_EQ(s.ask("racer"), "refused");
    EXPECT_EQ(s.asking(), 0) << "the user is not asked";
    EXPECT_EQ(s.front(), "");
    EXPECT_EQ(s.ask("racer", "window"), "granted") << "giving it back needs no token";
  }
  {
    // The slot grants it, and the application did not ask for it.
    std::string unasked = kRacerDoc;
    const std::size_t at = unasked.find(kRacerAsks);
    ASSERT_NE(at, std::string::npos);
    unasked.erase(at, std::string(kRacerAsks).size());
    Shell s("ariadne_main_window_unasked", unasked);
    ASSERT_TRUE(s.open("racer"));
    put(s.app, "ui.shell.shell.settings.main_window.override", "always");
    EXPECT_EQ(s.ask("racer"), "refused") << "a token it did not ask for is never given";
    EXPECT_EQ(s.front(), "");
  }
}

// The grant is read when the request is made, not when the program started (ARIADNE_SHELL.md
// 4.14), so a grant withdrawn while an application runs (SH9's Permissions...) refuses its next
// request. Here it goes the other way: a program waiting in racer's scope before racer opens starts
// without request.main_view, and asks once racer has opened holding it.
TEST(MainWindowGate, TheGrantIsReadWhenTheRequestIsMade) {
  Shell s("ariadne_main_window_live_grant");
  put(s.app, "ui.shell.shell.settings.main_window.override", "always");
  bool ended = false;
  std::string how = "unset";
  LaneProcess p;
  p.program = "(begin (while (not (state-exists \"go\")) (sleep 0.01))"
              " (state-set \"answer\" (app-request-view \"main\")))";
  p.name = "sh18-waits";
  p.scope = "ui.shell.includes.racer";
  p.done = [&](const std::string &h) {
    ended = true;
    how = h;
  };
  s.rt().start_process(std::move(p));
  s.rt().render();
  ASSERT_FALSE(ended) << how;
  ASSERT_TRUE(s.open("racer"));
  ASSERT_FALSE(ended) << "opening racer left the waiting program running; " << how;
  put(s.app, "ui.shell.includes.racer.go", "1");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return ended; }));
  EXPECT_EQ(how, "");
  EXPECT_EQ(peek(s.app, "ui.shell.includes.racer.answer"), "granted");
  EXPECT_EQ(s.front(), "racer");
}

TEST(MainWindowGate, OnlyTheDocumentMovesApplicationsAndClosingGivesTheMainWindowBack) {
  Shell s("ariadne_main_window_close");
  ASSERT_TRUE(s.open("racer"));
  const std::string err =
      run_in(s.rt(), "ui.shell.includes.racer", "(app-view \"racer\" \"main\")");
  EXPECT_NE(err.find("PermissionError"), std::string::npos) << err;
  put(s.app, "ui.shell.shell.settings.main_window.override", "always");
  ASSERT_EQ(s.ask("racer"), "granted");
  ASSERT_EQ(s.front(), "racer");
  cvc::state::instance(s.app)("ui.shell.shell.apps").removeChild("racer");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.front().empty(); }))
      << "the default main window comes back";
}

// An application's pages show while it runs, in its scope: its applications page in the shell's
// Settings window, its main_window page only while it is in front. Closed, they go, and its values
// stay for when it opens again.
TEST(MainWindowPages, AnApplicationsPagesShowWhileItRunsAndGoWhenItCloses) {
  Shell s("ariadne_main_window_pages");
  ASSERT_TRUE(s.open("racer"));
  put(s.app, "ui.shell.includes.racer.settings.hud", "1");
  s.rt().render();
  EXPECT_TRUE(s.be.has(s.be.sections, "Racer — Display")) << s.be.dump();
  EXPECT_TRUE(s.be.has(s.be.checkboxes, "Show the HUD=1"))
      << "bound in its own scope; " << s.be.dump();
  EXPECT_FALSE(s.be.has(s.be.sections, "Racer — Driving")) << "not in front: no main_window page";

  put(s.app, "ui.shell.shell.front", "racer");
  s.rt().render();
  EXPECT_TRUE(s.be.has(s.be.sections, "Racer — Driving")) << s.be.dump();
  put(s.app, "ui.shell.shell.front", "");

  cvc::state::instance(s.app)("ui.shell.shell.apps").removeChild("racer");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.rt().mounts().empty(); }));
  s.rt().render();
  EXPECT_FALSE(s.be.has(s.be.sections, "Racer — Display")) << "closed: its page went";
  EXPECT_EQ(peek(s.app, "ui.shell.includes.racer.settings.hud"), "1") << "its values stay";

  ASSERT_TRUE(s.open("racer"));
  s.rt().render();
  EXPECT_TRUE(s.be.has(s.be.checkboxes, "Show the HUD=1"))
      << "reopened with its value; " << s.be.dump();
}

// extend.settings says whether an application's pages join the Settings window: granted by
// default, and deny: takes it away (ARIADNE_SHELL.md 4.5, 4.14).
TEST(MainWindowPages, DenyingExtendSettingsHidesAnApplicationsPages) {
  Shell s("ariadne_main_window_denied_pages", kRacerDoc, "    deny: [extend.settings]\n");
  ASSERT_TRUE(s.open("racer"));
  s.rt().render();
  EXPECT_FALSE(s.be.has(s.be.sections, "Racer — Display")) << s.be.dump();
  put(s.app, "ui.shell.shell.front", "racer");
  s.rt().render();
  EXPECT_FALSE(s.be.has(s.be.sections, "Racer — Driving"))
      << "nor its main_window page in front; " << s.be.dump();
  // Granted (the slot's grants without deny:), the same application's pages are there.
  Shell g("ariadne_main_window_granted_pages");
  ASSERT_TRUE(g.open("racer"));
  g.rt().render();
  EXPECT_TRUE(g.be.has(g.be.sections, "Racer — Display")) << g.be.dump();
}

// The applications' pages come in the order they opened, not by their ids.
TEST(MainWindowPages, PagesComeInTheOrderTheApplicationsOpened) {
  Shell s("ariadne_main_window_page_order");
  const std::string boat =
      write_doc(s.dir, "boat.ari",
                "meta: { name: Boat, min_libcvc: \"0.0.0\" }\ncontributes:\n  settings:\n"
                "    - page: Sails\n      children:\n        - checkbox: Reef\n"
                "          bind: settings.reef\nroot:\n  - text: sailing\n")
          .generic_string();
  ASSERT_TRUE(s.open("zz_racer"));
  put(s.app, "ui.shell.shell.apps.aa_boat.uri", boat);
  ASSERT_TRUE(pump_until(
      s.rt(), [&] { return peek(s.app, "ui.shell.shell.apps.aa_boat.status") == "open"; }));
  s.rt().render();
  const auto at = [&](const std::string &title) {
    return std::find(s.be.sections.begin(), s.be.sections.end(), title) - s.be.sections.begin();
  };
  ASSERT_TRUE(s.be.has(s.be.sections, "Boat — Sails")) << s.be.dump();
  EXPECT_LT(at("Racer — Display"), at("Boat — Sails")) << s.be.dump();
}

// A document alone lists its own pages where it places app_settings:, its main_window pages while
// no application is in front.
TEST(MainWindowPages, ADocumentAloneListsItsOwnPages) {
  const fs::path dir = fs::temp_directory_path() / "ariadne_main_window_alone";
  fs::remove_all(dir);
  const fs::path doc =
      write_doc(dir, "racer.ari",
                std::string(kRacerDoc) + "windows:\n  - window: Options\n    children:\n"
                                         "      - app_settings: applications\n"
                                         "      - app_settings: main_window\n");
  cvc::app app;
  AppRuntime art(app, "ui.racer");
  RecordingBackend be;
  art.set_backend(be);
  art.load(doc.string());
  art.runtime().render();
  EXPECT_TRUE(be.has(be.sections, "Racer — Display")) << be.dump();
  EXPECT_TRUE(be.has(be.sections, "Racer — Driving")) << be.dump();
  fs::remove_all(dir);
}

// ---- hosts without GL: `ari`'s terminals (ARIADNE_SHELL.md 1, 4.14)
// ------------------------------

// A terminal draws what it can and the colour stands in for the rest, so nothing fails: no scene
// (no scene adapter), no video; a picture in half-blocks; a gradient. Without colour it draws none.
// What it draws is mirrored to ariadne.main_window.shows.
TEST(MainWindowTerminal, ATerminalDrawsWhatItCanAndTheColourStandsInForTheRest) {
  const fs::path dir = fs::temp_directory_path() / "ariadne_main_window_terminal";
  fs::remove_all(dir);
  const fs::path doc = write_doc(dir, "desk.ari", kMainDoc);
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  RecordingBackend be;
  be.terminal = true;
  art.set_backend(be);
  art.load(doc.string());
  Runtime &rt = art.runtime();
  const auto shows = [&](const std::string &show) {
    put(app, "ui.desk.desk.mw.show", show);
    rt.render();
    return be.drawn.empty() ? std::string("nothing")
                            : std::string(main_window_show_name(be.drawn[0].look.show));
  };
  put(app, "ui.desk.desk.mw.image.src", "wallpaper");
  put(app, "ui.desk.desk.mw.video.src", "file:///nowhere/sea.webm");
  EXPECT_EQ(shows("scene"), "color");
  EXPECT_EQ(peek(app, "ui.desk.ariadne.main_window.shows"), "color");
  EXPECT_EQ(shows("video"), "color");
  EXPECT_EQ(shows("image"), "image") << "half-blocks";
  EXPECT_EQ(shows("gradient"), "gradient");
  EXPECT_EQ(peek(app, "ui.desk.ariadne.main_window.shows"), "gradient");
  EXPECT_EQ(shows("color"), "color");
  be.mono = true;
  EXPECT_EQ(shows("gradient"), "nothing") << "no colour: none of it";
  EXPECT_EQ(peek(app, "ui.desk.ariadne.main_window.shows"), "none");
  fs::remove_all(dir);
}

namespace {

// Render `rt` on `be` (a terminal `w` x `h`) and run the queued actions, until `pred`.
template <class Pred>
bool term_until(FtxuiBackend &be, Runtime &rt, int w, int h, Pred pred, int budget_ms = 10000) {
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + milliseconds(budget_ms);
  while (steady_clock::now() < deadline) {
    be.render_to_string(rt, w, h);
    rt.drain();
    if (pred())
      return true;
    std::this_thread::sleep_for(milliseconds(2));
  }
  return false;
}

} // namespace

// FTXUI draws the main window behind everything: the colour in every cell's background, a
// gradient from one side to the other, a picture placed for its fit (half-blocks).
TEST(MainWindowTerminal, FtxuiDrawsTheMainWindowBehindEverything) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const fs::path dir = fs::temp_directory_path() / "ariadne_main_window_ftxui";
  fs::remove_all(dir);
  const fs::path doc = write_doc(dir, "desk.ari",
                                 "meta: { name: Desk, min_libcvc: \"0.0.0\" }\nmain_window:\n"
                                 "  bind: desk.mw\n  show: color\n  color: \"0.2,0.6,0.3\"\n"
                                 "root:\n  - text: hello\n");
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  FtxuiBackend::Options o;
  o.palette = FtxuiBackend::Options::Palette::TrueColor;
  FtxuiBackend be(o);
  art.set_backend(be);
  EXPECT_TRUE(art.load(doc.string()).empty());
  Runtime &rt = art.runtime();
  be.render_to_string(rt, 40, 10);
  std::string ansi = be.render_to_string(rt, 40, 10, /*ansi=*/true);
  EXPECT_NE(ansi.find("48;2;51;153;77"), std::string::npos) << "the colour behind the cells";

  // A gradient from red (left) to blue (right): both ends' colours are in the cells.
  put(app, "ui.desk.desk.mw.show", "gradient");
  put(app, "ui.desk.desk.mw.gradient.colors.0", "#ff0000");
  put(app, "ui.desk.desk.mw.gradient.colors.1", "#0000ff");
  put(app, "ui.desk.desk.mw.gradient.angle", "90");
  be.render_to_string(rt, 40, 10);
  ansi = be.render_to_string(rt, 40, 10, /*ansi=*/true);
  EXPECT_NE(ansi.find(";2;252;0;3"), std::string::npos) << "red at the left (its first cell)";
  EXPECT_NE(ansi.find(";2;3;0;252"), std::string::npos) << "blue at the right (its last cell)";
  EXPECT_EQ(ansi.find("48;2;51;153;77"), std::string::npos) << "no longer the colour";

  // A picture: its left half red, its right half green, stretched over the screen.
  cvc::image img(4, 2, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
  for (int y = 0; y < 2; ++y)
    for (int x = 0; x < 4; ++x) {
      unsigned char *px = img.data() + 4 * (y * 4 + x);
      px[0] = x < 2 ? 240 : 10;
      px[1] = x < 2 ? 10 : 240;
      px[2] = 10;
      px[3] = 255;
    }
  be.set_image("wall", img);
  put(app, "ui.desk.desk.mw.show", "image");
  put(app, "ui.desk.desk.mw.image.src", "wall");
  put(app, "ui.desk.desk.mw.image.fit", "fill");
  be.render_to_string(rt, 40, 10);
  ansi = be.render_to_string(rt, 40, 10, /*ansi=*/true);
  EXPECT_NE(ansi.find(";2;240;10;10"), std::string::npos) << "its red half";
  EXPECT_NE(ansi.find(";2;10;240;10"), std::string::npos) << "its green half";

  // The scene is the host's: a terminal shows the colour for it.
  put(app, "ui.desk.desk.mw.show", "scene");
  be.render_to_string(rt, 40, 10);
  ansi = be.render_to_string(rt, 40, 10, /*ansi=*/true);
  EXPECT_NE(ansi.find("48;2;51;153;77"), std::string::npos) << "the colour for the scene";
  EXPECT_EQ(peek(app, "ui.desk.ariadne.main_window.shows"), "color");
  fs::remove_all(dir);
}

// tvision draws it as its desktop: the background body (window "") the hosted FTXUI backend lays
// out behind the windows.
TEST(MainWindowTerminal, TvisionDrawsTheMainWindowAsItsDesktop) {
  if (!TvisionBackend::available())
    GTEST_SKIP() << "libcvc built without tvision";
  const fs::path dir = fs::temp_directory_path() / "ariadne_main_window_tvision";
  fs::remove_all(dir);
  const fs::path doc = write_doc(dir, "desk.ari",
                                 "meta: { name: Desk, min_libcvc: \"0.0.0\" }\nmain_window:\n"
                                 "  show: color\n  color: \"0.2,0.6,0.3\"\n"
                                 "windows:\n  - window: Win\n    children:\n      - text: hi\n");
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  FtxuiBackend::Options o;
  o.palette = FtxuiBackend::Options::Palette::TrueColor;
  TvisionBackend tv(o);
  art.set_backend(tv);
  EXPECT_TRUE(art.load(doc.string()).empty());
  tv.render_to_string(art.runtime(), 40, 10); // the walk that collects the bodies
  const TermRows rows = tv.render_window("", 40, 10);
  int coloured = 0;
  for (const auto &row : rows)
    for (const TermCell &c : row)
      coloured += c.bg.find("48;2;51;153;77") != std::string::npos ? 1 : 0;
  EXPECT_GT(coloured, 100) << "the colour behind the windows, in the desktop's cells";
  fs::remove_all(dir);
}

// The real shell.ari in a terminal (ari on FTXUI): it loads without a warning, its Settings window
// shows the Main window page and the override, an open application's own page is in it, in its
// scope, and the page says when the host shows the colour in place of what was chosen.
TEST(MainWindowTerminal, TheShellsSettingsAndAnApplicationsPageWorkInATerminal) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const fs::path root = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
  const fs::path shell = root / "src" / "cvc" / "ariadne" / "components" / "shell.ari";
  if (!fs::exists(shell))
    GTEST_SKIP() << "sources not found at " << shell.string();
  const fs::path dir = fs::temp_directory_path() / "ariadne_main_window_shell_term";
  fs::remove_all(dir);
  write_doc(dir, "racer.ari", kRacerDoc);
  const fs::path catalog = write_doc(
      dir, "apps.json",
      R"({"demos": [{"slug": "racer", "title": "Racer", "desc": "drives", "doc": "racer.ari"}]})");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  art.add_component_path((root / "src" / "cvc" / "ariadne").string());
  FtxuiBackend::Options o;
  o.palette = FtxuiBackend::Options::Palette::TrueColor;
  FtxuiBackend be(o);
  art.set_backend(be);
  art.set_document_args({"--catalog", catalog.string(), "--open", "racer"}, "ari run shell.ari",
                        true);
  for (const std::string &w : art.load(shell.string()))
    ADD_FAILURE() << "load warning: " << w;
  Runtime &rt = art.runtime();
  ASSERT_TRUE(term_until(be, rt, 120, 90, [&] {
    return peek(app, "ui.shell.shell.apps.racer.status") == "open";
  })) << peek(app, "ui.shell.shell.apps.racer.error");
  put(app, "ui.shell.includes.racer.settings.hud", "1");
  put(app, "ui.shell.tree.settings.open", "1");
  put(app, "ui.shell.tree.settings.raise", "1");
  be.render_to_string(rt, 120, 90);
  const std::string screen = be.render_to_string(rt, 120, 90);
  for (const char *want :
       {"Main window", "A 3D scene", "May take over the main window", "Ask me",
        "Racer \xE2\x80\x94 Display", "Show the HUD", "This host cannot show that here"})
    EXPECT_NE(screen.find(want), std::string::npos) << "missing '" << want << "'\n" << screen;
  EXPECT_EQ(peek(app, "ui.shell.ariadne.main_window.shows"), "color")
      << "ari draws no scene: the colour";
  EXPECT_EQ(screen.find("Racer \xE2\x80\x94 Driving"), std::string::npos) << "not in front";
  fs::remove_all(dir);
}
