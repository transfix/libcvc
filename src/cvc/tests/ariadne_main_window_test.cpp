// Application settings (docs/roadmap/ARIADNE_SHELL.md 4.14, docs/ARIADNE.md §5.31): the main
// window's description and its leaves, its geometry, each kind handed to the backend, the override
// gate, and the settings pages applications add.
#include "local_http_server.h"
#include "temp_path.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/frame_rate.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/main_window.h>
#include <cvc/ariadne/media.h>
#include <cvc/ariadne/media_player.h>
#include <cvc/ariadne/net_host.h>
#include <cvc/ariadne/principal.h>
#include <cvc/ariadne/saved_settings.h>
#include <cvc/ariadne/scene_adapter.h>
#include <cvc/ariadne/tvision_backend.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/core/notify.h>
#include <cvc/image/image.h>
#include <cvc/net/credentials.h>
#include <cvc/net/http_client.h>
#include <cvc/net/net_policy.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace cvc::ariadne;
using cvc_test::TempPath;
namespace fs = std::filesystem;

namespace {

// A backend that draws nothing and records what the walk hands it: each frame's main window, the
// sections begun, the windows, the checkboxes, the choices (a combo's or a radio's label) and the
// bound texts. It opens every menu, picks the menu item whose label holds `click` (a notification
// in the bell's menu), and presses the button whose label holds `press`, once each.
struct RecordingBackend : Backend {
  std::vector<MainWindowDraw> drawn; // this frame's draw_main_window calls
  std::vector<std::string> sections, windows, checkboxes, choices, texts;
  std::string click, press;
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
    choices.clear();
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
  bool button(const char *label) override {
    if (press.empty() || std::string(label).rfind(press, 0) != 0)
      return false;
    press.clear();
    return true;
  }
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
  IndexEdit combo(const char *label, int, const std::vector<std::string> &) override {
    choices.emplace_back(label);
    return {};
  }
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
// failed or did not end. `render` false pumps drain() alone, so no frame is drawn while it runs:
// what it asks reaches the next frame together, however many pumps it took.
std::string run_in(Runtime &rt, const std::string &scope, const std::string &program,
                   bool render = true) {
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
  if (render)
    return pump_until(rt, [&] { return ended; }) ? how : "timed out";
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!ended && std::chrono::steady_clock::now() < deadline)
    rt.drain();
  return ended ? how : "timed out";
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
  mw.image_auth = "txwtf";
  mw.video_src = "file:///videos/sea.webm";
  mw.video_fit = MainWindowFit::Center;
  mw.video_auth = "hub.files-2";
  mw.video_loop = false;
  mw.video_muted = false;
  mw.color = {0.25f, 0.5f, 0.75f};
  mw.gradient_colors = {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.1f, 0.2f, 0.3f}};
  mw.gradient_at = {0.0f, -1.0f, 0.9f};
  mw.gradient_angle = 135.0f;
  mw.canvas_bind = "desk.icons";
  mw.canvas_has_view = true;
  mw.canvas_view = CanvasView{0.0, -20.0, 1920.0, 1080.5};
  mw.canvas_fit = CanvasFit::Cover;
  mw.canvas_y_up = true;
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
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.image.auth"), "txwtf");
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.video.auth"), "hub.files-2");
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.override"), "never");
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.gradient.colors.2"), "0.1,0.2,0.3");
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.gradient.at.2"), "0.9");
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.gradient.at.1"), "")
      << "a colour with no place has no at leaf";
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.canvas.bind"), "desk.icons");
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.canvas.view"), "0,-20,1920,1080.5");
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.canvas.fit"), "cover");
  EXPECT_EQ(peek(a, "ui.shell.shell.settings.main_window.canvas.y_up"), "1");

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
  ASSERT_TRUE(parse_main_window_show("Canvas", s));
  EXPECT_EQ(s, MainWindowShow::Canvas);
}

// ARIADNE_CANVAS.md 5.1 show: canvas's leaves: a bind is a key (never an expression), a view four
// numbers with a width and a height above 0, a fit contain, cover or fill.
TEST(MainWindowLeaves, ACanvasLeafThatDoesNotParseWarns) {
  std::vector<std::string> warns;
  const MainWindow mw = from({{"show", "canvas"},
                              {"canvas.bind", "(state-get \"elsewhere\")"},
                              {"canvas.view", "0,0,0,100"},
                              {"canvas.fit", "squash"},
                              {"canvas.y_up", "upward"}},
                             &warns);
  EXPECT_EQ(mw.show, MainWindowShow::Canvas);
  EXPECT_EQ(mw.canvas_bind, "");
  EXPECT_FALSE(mw.canvas_has_view);
  EXPECT_EQ(mw.canvas_fit, CanvasFit::Contain);
  EXPECT_FALSE(mw.canvas_y_up);
  ASSERT_EQ(warns.size(), 4u);
  EXPECT_NE(warns[0].find("canvas.bind"), std::string::npos) << warns[0];
  const MainWindow ok = from(
      {{"canvas.bind", "/desk.icons"}, {"canvas.view", "[10 20 30 40]"}, {"canvas.fit", "fill"}});
  EXPECT_EQ(ok.canvas_bind, "/desk.icons");
  ASSERT_TRUE(ok.canvas_has_view);
  EXPECT_EQ(ok.canvas_view.w, 30.0);
  EXPECT_EQ(ok.canvas_fit, CanvasFit::Fill);
}

// What a user pastes into the Settings page's field, as the picture cache and a player read it
// (main_window_source): the file or the link it names, whichever way it was written.
TEST(MainWindowLeaves, APastedSourceIsReadAsTheFileOrLinkItNames) {
  // Left as they are: links, a relative file URI (beside the document), a published name.
  EXPECT_EQ(main_window_source("https://example.com/a b.jpg"), "https://example.com/a b.jpg");
  EXPECT_EQ(main_window_source("file://wall.png"), "file://wall.png");
  EXPECT_EQ(main_window_source("cvc://share/backgrounds/dunes.png"),
            "cvc://share/backgrounds/dunes.png");
  EXPECT_EQ(main_window_source("wallpaper"), "wallpaper");
  EXPECT_EQ(main_window_source(""), "");
  EXPECT_EQ(main_window_source("  \n"), "");
  // Spaces, line breaks and quotes around it go.
  EXPECT_EQ(main_window_source("  https://example.com/a.jpg\r\n"), "https://example.com/a.jpg");
  EXPECT_EQ(main_window_source("\"https://example.com/a.jpg\""), "https://example.com/a.jpg");
  EXPECT_EQ(main_window_source("'wallpaper'"), "wallpaper");
  EXPECT_EQ(main_window_source("\"wallpaper"), "\"wallpaper") << "a quote with no pair stays";
  // A local path from a root is a file.
  EXPECT_EQ(main_window_source(R"(C:\Users\me\My Pictures\a.png)"),
            R"(file://C:\Users\me\My Pictures\a.png)");
  EXPECT_EQ(main_window_source(R"("C:\Users\me\a.png")"), R"(file://C:\Users\me\a.png)")
      << "Windows' Copy as path";
  EXPECT_EQ(main_window_source("c:/pics/a.png"), "file://c:/pics/a.png");
  EXPECT_EQ(main_window_source(R"(\\nas\share\a.png)"), R"(file://\\nas\share\a.png)");
  EXPECT_EQ(main_window_source("/home/me/a.png"), "file:///home/me/a.png");
  // A file URI as a browser or a file manager writes it: the file's own path.
  EXPECT_EQ(main_window_source("file:///C:/Users/me/My%20Pictures/a.png"),
            "file://C:/Users/me/My Pictures/a.png");
  EXPECT_EQ(main_window_source("FILE:///c:/a.png"), "file://c:/a.png");
  EXPECT_EQ(main_window_source("file:///home/me/caf%C3%A9.png"), "file:///home/me/caf\xC3\xA9.png");
  EXPECT_EQ(main_window_source("file://localhost/home/me/a.png"), "file:///home/me/a.png");
  EXPECT_EQ(main_window_source("file://localhost/C:/a.png"), "file://C:/a.png");
  EXPECT_EQ(main_window_source("file:/home/me/a.png"), "file:///home/me/a.png");
  EXPECT_EQ(main_window_source("file://C:/a.png"), "file://C:/a.png");
  // A '%' that starts no escape, and %00, stay as they are.
  EXPECT_EQ(main_window_source("file:///tmp/100%.png"), "file:///tmp/100%.png");
  EXPECT_EQ(main_window_source("file:///tmp/a%00b.png"), "file:///tmp/a%00b.png");
  EXPECT_EQ(main_window_source("file:///tmp/50%25.png"), "file:///tmp/50%.png");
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
  const TempPath dir("ariadne_main_window_kinds");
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

namespace {

// ARIADNE_CANVAS.md 5.1: a main window 800 x 600 of the document's px, the pointer in the same
// units, and what each frame's draw_main_window got of the canvas (its spec lives for the call).
struct MainCanvasBackend : RecordingBackend {
  int canvases = 0;      // draw_main_window calls with a canvas, this frame
  std::size_t prims = 0; // its primitives
  float w = 0.0f, h = 0.0f;
  std::vector<std::pair<std::string, TooltipOptions>> tips; // the styled ones it was asked for
  std::array<float, 4> main_window_area() const override { return {800.0f, 600.0f, 1.0f, 1.0f}; }
  void set_tooltip_styled(const char *t, const TooltipOptions &o) override {
    tips.emplace_back(t ? t : "", o);
  }
  void begin_frame() override {
    RecordingBackend::begin_frame();
    canvases = 0;
  }
  void draw_main_window(const MainWindowDraw &mw) override {
    RecordingBackend::draw_main_window(mw);
    if (mw.canvas) {
      ++canvases;
      prims = mw.canvas->prims ? mw.canvas->prims->size() : 0;
      w = mw.canvas->w;
      h = mw.canvas->h;
    }
  }
};

// Its view [0, 0, 400, 300] filled into 800 x 600: two px a unit. home is a square at 10..110,
// docs a circle about (300, 200).
const char *const kCanvasDoc = R"(meta: { name: Desk, min_libcvc: "0.0.0" }
main_window:
  bind: desk.mw
  show: canvas
  color: "#102030"
  canvas:
    bind: desk.icons
    view: [0, 0, 400, 300]
    fit: fill
    pick: desk.picked
    on_click: |
      (state-set "desk.clicked" (str-concat "+" (get-attr event "shape")))
state:
  desk:
    icons:
      shapes:
        home: { kind: rect, x: 10, y: 10, w: 100, h: 100, fill: "#ff0000" }
        docs: { kind: circle, cx: 300, cy: 200, r: 50, fill: "#00ff00" }
root:
  - window: Notes
    children:
      - text: hello
)";

InputEvent press(InputEvent::Kind kind, float x, float y, bool ui) {
  InputEvent e;
  e.kind = kind;
  e.x = x;
  e.y = y;
  e.button = 1;
  e.clicks = 1;
  e.ui = ui;
  return e;
}

// A click at window px (x, y): over a window (`ui`, the host's UI took it) or over no window.
void click_at(Runtime &rt, float x, float y, bool ui) {
  rt.post_input(press(InputEvent::Kind::MouseMove, x, y, ui));
  rt.post_input(press(InputEvent::Kind::MouseButtonDown, x, y, ui));
  rt.post_input(press(InputEvent::Kind::MouseButtonUp, x, y, ui));
}

} // namespace

// ARIADNE_CANVAS.md 5.1: show: canvas hands the backend the list as a canvas, across the main
// window; a press over no window runs the block's on_click: with the shape under it and writes its
// pick:, and a press a window took does not.
TEST(MainWindowCanvas, TheBackendDrawsItAndAPressOverNoWindowNamesTheShape) {
  const TempPath dir("ariadne_main_window_canvas");
  const fs::path doc = write_doc(dir, "desk.ari", kCanvasDoc);
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  MainCanvasBackend be;
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(doc.string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  Runtime &rt = art.runtime();

  rt.render();
  ASSERT_EQ(be.drawn.size(), 1u);
  EXPECT_EQ(be.drawn[0].look.show, MainWindowShow::Canvas);
  EXPECT_EQ(be.drawn[0].look.canvas_bind, "desk.icons") << "the block's literal leaf";
  EXPECT_EQ(be.canvases, 1);
  EXPECT_EQ(be.prims, 2u) << "a rect and a circle";
  EXPECT_FLOAT_EQ(be.w, 800.0f) << "across the main window";
  EXPECT_FLOAT_EQ(be.h, 600.0f);
  EXPECT_EQ(peek(app, "ui.desk.ariadne.main_window.shows"), "canvas");
  EXPECT_EQ(peek(app, "ui.desk.ariadne.main_window.status"), "ready");

  const auto clicked = [&] { return peek(app, "ui.desk.desk.clicked"); };
  click_at(rt, 120.0f, 100.0f, false); // (60, 50): home
  ASSERT_TRUE(pump_until(rt, [&] { return !clicked().empty(); })) << "no click ran";
  EXPECT_EQ(clicked(), "+home");
  EXPECT_EQ(peek(app, "ui.desk.desk.picked"), "home");
  EXPECT_EQ(peek(app, "ui.desk.desk.picked.x"), "60") << "in canvas units";
  EXPECT_EQ(peek(app, "ui.desk.desk.picked.y"), "50");

  click_at(rt, 600.0f, 400.0f, true); // docs, but a window took it
  for (int i = 0; i < 3; ++i) {
    rt.render();
    rt.drain();
  }
  EXPECT_EQ(clicked(), "+home") << "a press over a window is not the canvas's";
  EXPECT_EQ(peek(app, "ui.desk.desk.picked"), "home");

  click_at(rt, 600.0f, 400.0f, false); // (300, 200): docs
  ASSERT_TRUE(pump_until(rt, [&] { return clicked() != "+home"; }));
  EXPECT_EQ(clicked(), "+docs");
  click_at(rt, 790.0f, 10.0f, false); // (395, 5): no shape
  ASSERT_TRUE(pump_until(rt, [&] { return clicked() != "+docs"; }));
  EXPECT_EQ(clicked(), "+");
  EXPECT_EQ(peek(app, "ui.desk.desk.picked"), "");
  EXPECT_EQ(peek(app, "ui.desk.desk.picked.x"), "395");

  // The subtree's leaves win over the block's: another list, and the colour without one.
  put(app, "ui.desk.desk.other.shapes.only.kind", "rect");
  put(app, "ui.desk.desk.other.shapes.only.w", "5");
  put(app, "ui.desk.desk.other.shapes.only.h", "5");
  put(app, "ui.desk.desk.mw.canvas.bind", "desk.other");
  rt.render();
  EXPECT_EQ(be.canvases, 1);
  EXPECT_EQ(be.prims, 1u);
  fs::remove_all(dir);
}

// Its tooltip: takes a canvas's options too (§10.2): a document with them is valid, and they reach
// the backend with the text for the shape under the pointer.
TEST(MainWindowCanvas, ItsTooltipTakesTheOptions) {
  std::string text = kCanvasDoc;
  const std::string at = "    pick: desk.picked\n";
  ASSERT_NE(text.find(at), std::string::npos);
  text.insert(text.find(at), "    tooltip: { text: \"about {shape}\", max_width: 200 }\n");
  const TempPath dir("ariadne_main_window_canvas_tip");
  const fs::path doc = write_doc(dir, "desk.ari", text);
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  MainCanvasBackend be;
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(doc.string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  Runtime &rt = art.runtime();
  rt.render();
  EXPECT_TRUE(be.tips.empty()) << "the pointer is nowhere yet";
  rt.post_input(press(InputEvent::Kind::MouseMove, 120.0f, 100.0f, false)); // home
  ASSERT_TRUE(pump_until(rt, [&] { return !be.tips.empty(); }));
  EXPECT_EQ(be.tips.back().first, "about home");
  EXPECT_FLOAT_EQ(be.tips.back().second.max_width.value, 200.0f);
  fs::remove_all(dir);
}

// The pointer's state over no window is each runtime's own: two apps on two threads click their
// own canvases, in both orders, and each sees only its own shapes and handler.
TEST(MainWindowCanvas, TwoAppsEachClickTheirOwnOnTheirOwnThread) {
  const std::string mine = kCanvasDoc;
  std::string other = mine;
  for (const auto &[from, to] :
       {std::pair<std::string, std::string>{"\"+\"", "\"-\""}, {"home:", "house:"}}) {
    const std::size_t at = other.find(from);
    ASSERT_NE(at, std::string::npos) << from;
    other.replace(at, from.size(), to);
  }
  // One app's run: ten clicks over no window, by turns on its square and its circle, and what its
  // on_click: wrote for each.
  const auto run = [](const std::string &text, const std::string &tag) {
    const TempPath dir("ariadne_main_window_canvas_" + tag);
    const fs::path doc = write_doc(dir, "desk.ari", text);
    cvc::app app;
    AppRuntime art(app, "ui.desk");
    MainCanvasBackend be;
    art.set_backend(be);
    art.load(doc.string());
    Runtime &rt = art.runtime();
    rt.render();
    std::string seen;
    for (int i = 0; i < 10; ++i) {
      put(app, "ui.desk.desk.clicked", "");
      if (i % 2 == 0)
        click_at(rt, 120.0f, 100.0f, false);
      else
        click_at(rt, 600.0f, 400.0f, false);
      pump_until(rt, [&] { return !peek(app, "ui.desk.desk.clicked").empty(); });
      seen += peek(app, "ui.desk.desk.clicked") + " ";
    }
    fs::remove_all(dir);
    return seen;
  };
  const std::string want_a = "+home +docs +home +docs +home +docs +home +docs +home +docs ";
  const std::string want_b = "-house -docs -house -docs -house -docs -house -docs -house -docs ";
  for (int order = 0; order < 2; ++order) { // both orders
    const std::string &first = order == 0 ? mine : other;
    const std::string &second = order == 0 ? other : mine;
    std::string got1, got2;
    std::thread t1([&] { got1 = run(first, "a" + std::to_string(order)); });
    std::thread t2([&] { got2 = run(second, "b" + std::to_string(order)); });
    t1.join();
    t2.join();
    EXPECT_EQ(got1, order == 0 ? want_a : want_b) << "order " << order;
    EXPECT_EQ(got2, order == 0 ? want_b : want_a) << "order " << order;
  }
}

// ARIADNE_CANVAS.md 5.1: every host that has colour draws a canvas, a terminal too; a mono terminal
// draws none of it and says so.
TEST(MainWindowCanvas, ATerminalGetsItAndAMonoTerminalShowsNone) {
  const TempPath dir("ariadne_main_window_canvas_term");
  const fs::path doc = write_doc(dir, "desk.ari", kCanvasDoc);
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  MainCanvasBackend be;
  be.terminal = true;
  art.set_backend(be);
  art.load(doc.string());
  Runtime &rt = art.runtime();
  rt.render();
  ASSERT_EQ(be.drawn.size(), 1u);
  EXPECT_EQ(be.canvases, 1) << "a colour terminal draws it (as a picture, its texts as cells)";
  EXPECT_EQ(peek(app, "ui.desk.ariadne.main_window.shows"), "canvas");
  be.mono = true;
  rt.render();
  EXPECT_TRUE(be.drawn.empty());
  EXPECT_EQ(be.canvases, 0);
  EXPECT_EQ(peek(app, "ui.desk.ariadne.main_window.shows"), "none");
  fs::remove_all(dir);
}

// §8.4 its on_hover_end: runs once the pointer leaves it, onto a window, as a widget's: not while
// the pointer is over it, and once.
TEST(MainWindowCanvas, ItsHoverEndRunsWhenThePointerLeaves) {
  std::string text = kCanvasDoc;
  const std::string at = "    pick: desk.picked\n";
  ASSERT_NE(text.find(at), std::string::npos);
  text.insert(text.find(at), "    on_hover_end: |\n"
                             "      (state-set \"desk.left\" (str-concat (if (is-null (state-get "
                             "\"desk.left\")) \"\" (state-get \"desk.left\")) \"x\"))\n");
  const TempPath dir("ariadne_main_window_canvas_hover_end");
  const fs::path doc = write_doc(dir, "desk.ari", text);
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  MainCanvasBackend be;
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(doc.string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  Runtime &rt = art.runtime();
  rt.post_input(press(InputEvent::Kind::MouseMove, 120.0f, 100.0f, false)); // home
  for (int i = 0; i < 5; ++i) {
    rt.render();
    rt.drain();
  }
  EXPECT_EQ(peek(app, "ui.desk.desk.left"), "") << "the pointer is still over it";
  rt.post_input(press(InputEvent::Kind::MouseMove, 120.0f, 100.0f, true)); // onto a window
  EXPECT_TRUE(pump_until(rt, [&] { return peek(app, "ui.desk.desk.left") == "x"; }))
      << "its on_hover_end: ran: " << peek(app, "ui.desk.desk.left");
  for (int i = 0; i < 5; ++i) {
    rt.render();
    rt.drain();
  }
  EXPECT_EQ(peek(app, "ui.desk.desk.left"), "x") << "once";
  fs::remove_all(dir);
}

// A picture by URI loads through the picture cache and is handed over once it is in.
TEST(MainWindowRuntime, APictureByUriIsHandedOverOnceLoaded) {
  const TempPath dir("ariadne_main_window_picture");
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
  const TempPath dir("ariadne_main_window_mounted");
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
                 const std::string &slot = kGrantingSlot, const NetHostConfig *net = nullptr)
      : dir(cvc_test::own_temp_path(name)) {
    fs::remove_all(dir);
    const fs::path shell = write_doc(dir, "shell.ari", std::string(kShellDoc) + slot);
    racer_uri = write_doc(dir, "racer.ari", with_scene(racer)).generic_string();
    if (net)
      EXPECT_EQ(art.enable_net(*net), "");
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

// ---- docs/roadmap/ARIADNE_SHELL_SH18b.md: an application changes the main window's look ----

namespace {

// What shell.ari's slot grants (SH18b): request.main_window beside request.main_view.
const char *const kLookSlot =
    "    grants: [extend.tray, extend.settings, request.main_view, request.main_window]\n";
constexpr char kRed[] = "(dict \"show\" \"color\" \"color\" \"1,0,0\")";
constexpr char kBlue[] = "(dict \"show\" \"color\" \"color\" \"0,0,1\")";
// Racer asking for request.main_window, with a window whose button asks for `look`: the user's own
// input just before its request, as a photo viewer's Set as background is.
std::string look_racer(const std::string &look = kRed) {
  return "meta: { name: Racer, min_libcvc: \"0.0.0\" }\n"
         "requires:\n"
         "  - {name: request.main_view, optional: true}\n"
         "  - {name: request.main_window, optional: true}\n"
         "windows:\n"
         "  - window: Racer\n"
         "    children:\n"
         "      - button: Set as background\n"
         "        on: '(state-set \"pressed\" (app-set-main-window " +
         look +
         "))'\n"
         "root:\n"
         "  - text: racing\n";
}
std::string file_uri(const fs::path &p); // below, with the Settings page's tests
const std::string kLook = "ui.shell.shell.settings.main_window.";
const std::string kRacerAnswer = "ui.shell.ariadne.grants.racer.main_window";
std::string look_leaf(Shell &s, const std::string &k) { return peek(s.app, kLook + k); }
// (app-set-main-window LOOK) from Racer's own program, with no input of its own before it.
std::string set_look(Shell &s, const std::string &look = std::string()) {
  const std::string how = run_in(s.rt(), "ui.shell.includes.racer",
                                 "(state-set \"answer\" (app-set-main-window " + look + "))");
  return how.empty() ? peek(s.app, "ui.shell.includes.racer.answer") : how;
}
// Racer's button pressed: its request, a moment after its own input. Its answer.
std::string press_set(Shell &s) {
  put(s.app, "ui.shell.includes.racer.pressed", "");
  s.be.press = "Set as background";
  pump_until(s.rt(), [&] { return !peek(s.app, "ui.shell.includes.racer.pressed").empty(); });
  return peek(s.app, "ui.shell.includes.racer.pressed");
}
int notices(Shell &s, const std::string &text) {
  int n = 0;
  for (const cvc::notification_entry &e : cvc::notifications(s.app))
    n += e.text.find(text) != std::string::npos;
  return n;
}
// What was warned in Racer's scope.
std::string warned_in_racer(Shell &s) {
  std::string out;
  for (const cvc::notification_entry &e : cvc::notifications(s.app))
    if (e.path == "ui.shell.includes.racer" && e.level == 1)
      out += e.text + "\n";
  return out;
}
bool says(const RecordingBackend &be, const std::string &text) {
  for (const std::string &t : be.texts)
    if (t.find(text) != std::string::npos)
      return true;
  return false;
}
// The look's leaves, as main_window_leaves gives them, at `key`.
std::vector<std::pair<std::string, std::string>> leaves_at(cvc::app &app, const std::string &key) {
  return main_window_leaves(read_main_window(app, key));
}

} // namespace

// SH18b test 1: without the token, nothing is written and the user is not asked; with it, the
// user's Never refuses too. With no LOOK the verb only answers what a request would get.
TEST(MainWindowLook, WithoutTheTokenOrUnderNeverItIsRefused) {
  {
    Shell s("ariadne_main_window_look_ungranted", look_racer(), kGrantingSlot);
    ASSERT_TRUE(s.open("racer"));
    put(s.app, kLook + "change", "always");
    EXPECT_EQ(set_look(s), "refused") << "it does not hold request.main_window";
    EXPECT_EQ(set_look(s, kRed), "refused");
    for (int i = 0; i < 3; ++i)
      s.rt().render();
    EXPECT_EQ(look_leaf(s, "show"), "");
    EXPECT_EQ(look_leaf(s, "set_by"), "");
    EXPECT_EQ(notices(s, "asks to change the main window"), 0);
    EXPECT_NE(warned_in_racer(s).find("does not hold request.main_window"), std::string::npos)
        << warned_in_racer(s);
  }
  Shell s("ariadne_main_window_look_never", look_racer(), kLookSlot);
  ASSERT_TRUE(s.open("racer"));
  EXPECT_EQ(set_look(s), "asked") << "ask, the default";
  put(s.app, kLook + "change", "always");
  EXPECT_EQ(set_look(s), "granted");
  put(s.app, kLook + "change", "never");
  EXPECT_EQ(set_look(s), "refused");
  EXPECT_EQ(set_look(s, kRed), "refused");
  for (int i = 0; i < 3; ++i)
    s.rt().render();
  EXPECT_EQ(look_leaf(s, "show"), "") << "asking for nothing writes nothing; Never neither";
  EXPECT_EQ(notices(s, "asks to change the main window"), 0);
  EXPECT_NE(warned_in_racer(s).find("May change the main window is Never"), std::string::npos);
}

// SH18b test 2: under Always the look is the user's at once, with set_by and the look before it in
// previous.*, and a notice says so; Put back writes the look before back, exactly, and previous
// goes.
TEST(MainWindowLook, UnderAlwaysTheLookIsWrittenAndPutBackRestoresIt) {
  Shell s("ariadne_main_window_look_always", look_racer(), kLookSlot);
  ASSERT_TRUE(s.open("racer"));
  // The user's own look: a gradient of three colours at an angle.
  put(s.app, kLook + "show", "gradient");
  put(s.app, kLook + "gradient.colors.0", "0.1,0.2,0.3");
  put(s.app, kLook + "gradient.colors.1", "0.4,0.5,0.6");
  put(s.app, kLook + "gradient.colors.2", "0.7,0.8,0.9");
  put(s.app, kLook + "gradient.angle", "45");
  const auto before = leaves_at(s.app, "ui.shell.shell.settings.main_window");
  put(s.app, kLook + "change", "always");
  const std::string pic = file_uri(s.dir / "today.png");
  EXPECT_EQ(set_look(s, "(dict \"show\" \"image\" \"image.src\" \"" + pic +
                            "\" \"image.fit\" \"contain\")"),
            "granted");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return look_leaf(s, "set_by") == "Racer"; }));
  EXPECT_EQ(look_leaf(s, "show"), "image");
  EXPECT_EQ(look_leaf(s, "image.src"), main_window_source(pic)) << "as the main window reads it";
  EXPECT_EQ(look_leaf(s, "image.fit"), "contain");
  EXPECT_EQ(look_leaf(s, "gradient.colors.2"), "0.7,0.8,0.9") << "a leaf it leaves out stays";
  EXPECT_EQ(look_leaf(s, "previous.show"), "gradient");
  EXPECT_EQ(notices(s, "Racer changed the main window. Click to put it back."), 1);
  EXPECT_EQ(notices(s, "asks to change"), 0) << "Always asks no one";
  // A gradient of its own: its list, not the user's third colour after it.
  EXPECT_EQ(set_look(s, "(dict \"show\" \"gradient\" \"gradient.colors.0\" \"1,1,1\" "
                        "\"gradient.colors.1\" \"0,0,0\")"),
            "granted");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return look_leaf(s, "show") == "gradient"; }));
  EXPECT_EQ(look_leaf(s, "gradient.colors.2"), "") << "its gradient is its whole list";
  EXPECT_EQ(look_leaf(s, "previous.show"), "gradient") << "previous is still the user's";
  EXPECT_EQ(look_leaf(s, "previous.gradient.colors.2"), "0.7,0.8,0.9");
  EXPECT_EQ(notices(s, "changed the main window"), 1) << "one notice, the latest";
  // Put back, the document's own: the user's look exactly.
  std::string how = "unset";
  s.art.run_program("(state-set \"put_back\" (if (app-put-back-main-window) \"yes\" \"no\"))",
                    [&](const std::string &h) { how = h; });
  ASSERT_TRUE(pump_until(s.rt(), [&] { return how != "unset"; }));
  EXPECT_EQ(how, "");
  EXPECT_EQ(peek(s.app, "ui.shell.put_back"), "yes");
  EXPECT_EQ(leaves_at(s.app, "ui.shell.shell.settings.main_window"), before);
  EXPECT_EQ(look_leaf(s, "set_by"), "");
  EXPECT_EQ(look_leaf(s, "previous.show"), "");
  EXPECT_EQ(notices(s, "changed the main window"), 0) << "its notice goes";
  // Nothing to put back now, and a mounted document cannot.
  how = "unset";
  s.art.run_program("(state-set \"put_back\" (if (app-put-back-main-window) \"yes\" \"no\"))",
                    [&](const std::string &h) { how = h; });
  ASSERT_TRUE(pump_until(s.rt(), [&] { return how != "unset"; }));
  EXPECT_EQ(peek(s.app, "ui.shell.put_back"), "no");
  const std::string err = run_in(s.rt(), "ui.shell.includes.racer", "(app-put-back-main-window)");
  EXPECT_NE(err.find("PermissionError"), std::string::npos) << err;
}

// SH18b test 3: under Ask, a request a moment after the application's own input opens the dialog
// at once, naming it, the kind and where it is from; Allow writes the look and holds for the run
// (its next request is granted, no dialog); Don't allow writes nothing and holds for the run too
// (its next request is refused, Q2).
TEST(MainWindowLook, AfterItsOwnInputTheDialogAsksAndTheAnswerHoldsForTheRun) {
  Shell s("ariadne_main_window_look_dialog", look_racer(), kLookSlot);
  ASSERT_TRUE(s.open("racer"));
  EXPECT_EQ(press_set(s), "asked");
  s.rt().render();
  EXPECT_TRUE(s.be.has(s.be.windows, "Racer asks")) << s.be.dump();
  EXPECT_TRUE(says(s.be, "Racer asks to change the picture behind your windows"));
  EXPECT_TRUE(says(s.be, "to a colour"));
  EXPECT_EQ(notices(s, "asks to change the main window"), 0) << "the dialog, not a notice";
  EXPECT_EQ(look_leaf(s, "show"), "") << "nothing yet";
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.apps.racer.main_window"), "asked");
  s.be.press = "Allow";
  ASSERT_TRUE(pump_until(s.rt(), [&] { return look_leaf(s, "color") == "1,0,0"; }));
  EXPECT_EQ(look_leaf(s, "show"), "color");
  EXPECT_EQ(look_leaf(s, "set_by"), "Racer");
  EXPECT_EQ(peek(s.app, kRacerAnswer), "allowed");
  s.rt().render();
  EXPECT_FALSE(s.be.has(s.be.windows, "Racer asks")) << "answered: the dialog goes";
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.apps.racer.main_window"), "allowed");
  EXPECT_EQ(set_look(s, kBlue), "granted") << "allowed for the run";
  ASSERT_TRUE(pump_until(s.rt(), [&] { return look_leaf(s, "color") == "0,0,1"; }));

  // Ask each time (Permissions...'s row), then Don't allow.
  put(s.app, kRacerAnswer, "ask");
  EXPECT_EQ(press_set(s), "asked");
  s.rt().render();
  ASSERT_TRUE(s.be.has(s.be.windows, "Racer asks"));
  s.be.press = "Don't allow";
  ASSERT_TRUE(pump_until(s.rt(), [&] { return peek(s.app, kRacerAnswer) == "denied"; }));
  for (int i = 0; i < 3; ++i)
    s.rt().render();
  EXPECT_EQ(look_leaf(s, "color"), "0,0,1") << "Don't allow writes nothing";
  EXPECT_FALSE(s.be.has(s.be.windows, "Racer asks"));
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.apps.racer.main_window"), "refused");
  EXPECT_EQ(set_look(s, kRed), "refused") << "refused for the run";
  EXPECT_EQ(press_set(s), "refused") << "its own input changes nothing";
}

// SH18b test 4: a request with no input of its own before it puts no window in front of the user:
// a notice asks, and its click opens the dialog. A later request while one waits posts nothing
// more, and the latest look is the one asked for; a dismissed notice may be asked again.
TEST(MainWindowLook, WithoutInputANoticeAsksAndTheLatestLookWaits) {
  Shell s("ariadne_main_window_look_notice", look_racer(), kLookSlot);
  ASSERT_TRUE(s.open("racer"));
  EXPECT_EQ(set_look(s, kRed), "asked");
  s.rt().render();
  EXPECT_FALSE(s.be.has(s.be.windows, "Racer asks")) << "no window in front of the user";
  EXPECT_EQ(notices(s, "Racer asks to change the main window. Click to answer."), 1);
  EXPECT_EQ(set_look(s, kBlue), "asked");
  EXPECT_EQ(notices(s, "asks to change the main window"), 1) << "nothing more while one waits";
  s.be.click = "asks to change the main window";
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.be.has(s.be.windows, "Racer asks"); }));
  EXPECT_EQ(notices(s, "asks to change the main window"), 0) << "clicked: the notice goes";
  s.be.press = "Allow";
  ASSERT_TRUE(pump_until(s.rt(), [&] { return look_leaf(s, "set_by") == "Racer"; }));
  EXPECT_EQ(look_leaf(s, "color"), "0,0,1") << "the latest look";

  // Dismissed: the look stays, and it may ask again.
  put(s.app, kRacerAnswer, "ask");
  EXPECT_EQ(set_look(s, kRed), "asked");
  ASSERT_EQ(notices(s, "asks to change the main window"), 1);
  for (const cvc::notification_entry &e : cvc::notifications(s.app))
    if (e.text.find("asks to change the main window") != std::string::npos)
      cvc::notify_clear(s.app, e.id);
  s.rt().render();
  EXPECT_EQ(look_leaf(s, "color"), "0,0,1");
  EXPECT_EQ(set_look(s, kRed), "asked");
  EXPECT_EQ(notices(s, "asks to change the main window"), 1) << "asked again";
}

// SH18b test 6: Permissions... lists the token with the others and, under it, Change the main
// window; Not allowed, or the token withdrawn, refuses the next request and takes a waiting
// question away; Ask each time asks again.
TEST(MainWindowLook, PermissionsShowsTheRowAndNotAllowedTakesTheQuestionAway) {
  Shell s("ariadne_main_window_look_permissions", look_racer(), kLookSlot);
  ASSERT_TRUE(s.open("racer"));
  put(s.app, "ui.shell.ariadne.permissions.app", "ui.shell.includes.racer");
  put(s.app, "ui.shell.tree._permissions.open", "1");
  s.rt().render();
  EXPECT_TRUE(s.be.has(s.be.checkboxes, "change the picture, video or colour behind your windows "
                                        "(request.main_window)=1"))
      << s.be.dump();
  EXPECT_TRUE(s.be.has(s.be.choices, "Change the main window"));

  EXPECT_EQ(set_look(s, kRed), "asked");
  ASSERT_EQ(notices(s, "asks to change the main window"), 1);
  put(s.app, kRacerAnswer, "denied"); // Not allowed
  s.rt().render();
  EXPECT_EQ(notices(s, "asks to change the main window"), 0) << "the question goes";
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.apps.racer.main_window"), "refused");
  EXPECT_EQ(set_look(s, kRed), "refused");
  put(s.app, kRacerAnswer, "ask"); // Ask each time
  EXPECT_EQ(set_look(s, kRed), "asked");
  ASSERT_EQ(notices(s, "asks to change the main window"), 1);

  // The token withdrawn (its checkbox unticked): the question goes, the next request is refused.
  put(s.app, "ui.shell.ariadne.grants.racer.denied", "request.main_window");
  s.rt().render();
  s.rt().render();
  EXPECT_EQ(notices(s, "asks to change the main window"), 0);
  EXPECT_EQ(set_look(s, kRed), "refused");
  for (int i = 0; i < 3; ++i)
    s.rt().render();
  EXPECT_EQ(look_leaf(s, "show"), "");
}

// SH18b test 7: a request the shell could not show as asked, or that asks for what the
// application could not read itself, is refused before anyone is asked: nothing posted, nothing
// written, the reason warned once in its scope.
TEST(MainWindowLook, ARequestIsRefusedBeforeAnyoneIsAsked) {
  NetHostConfig net;
  net.enabled = true;
  net.allow = {"http://127.0.0.1:9"};
  Shell s("ariadne_main_window_look_refusals", look_racer(), kLookSlot, &net);
  ASSERT_TRUE(s.open("racer"));
  const std::string principal = peek(s.app, "ui.shell.ariadne.apps.racer.principal");
  const fs::path elsewhere = cvc_test::own_temp_path("ariadne_main_window_look_elsewhere");
  struct Case {
    std::string look, why;
  };
  std::vector<Case> cases = {
      {"(dict \"override\" \"always\")", "names override"},
      {"(dict \"shadow\" \"1\")", "'shadow' is not a leaf"},
      {"(dict \"image.fit\" \"sideways\")", "image.fit"},
      {"(dict \"show\" \"image\" \"image.src\" \"frame0\")", "a published image's name"},
      {"(dict \"show\" \"image\" \"image.src\" \"state://scene/frame\")", "a state:// URI"},
      {"(dict \"show\" \"image\" \"image.src\" \"http://127.0.0.1:7/far.png\")", "127.0.0.1:7"},
      {"(dict \"color\" (list 1 2))", "not a string, a number or a boolean"},
      // ARIADNE_CANVAS.md 5.2 a canvas is the application's own state, which a look outlives.
      {"(dict \"show\" \"canvas\")", "show is canvas"},
      {"(dict \"show\" \"color\" \"canvas.bind\" \"apps.racer.icons\")", "names canvas.bind"},
      {"(dict \"canvas.view\" \"0,0,10,10\")", "names canvas.view"},
  };
  // A file outside its directory, when it runs sandboxed (SH12).
  if (principal != "local")
    cases.push_back(
        {"(dict \"show\" \"image\" \"image.src\" \"" + file_uri(elsewhere / "secret.png") + "\")",
         ""});
  for (const Case &c : cases) {
    EXPECT_EQ(set_look(s, c.look), "refused") << c.look;
    s.rt().render(); // the frame posts the warning
    EXPECT_NE(warned_in_racer(s).find(c.why), std::string::npos) << c.look << " warned:\n"
                                                                 << warned_in_racer(s);
  }
  for (int i = 0; i < 3; ++i)
    s.rt().render();
  EXPECT_EQ(notices(s, "asks to change the main window"), 0) << "no one was asked";
  EXPECT_EQ(look_leaf(s, "show"), "");
  EXPECT_EQ(look_leaf(s, "image.src"), "");
  EXPECT_EQ(look_leaf(s, "override"), "");
  EXPECT_EQ(look_leaf(s, "canvas.bind"), "");
  const std::string once = warned_in_racer(s);
  EXPECT_EQ(set_look(s, cases.front().look), "refused");
  s.rt().render();
  EXPECT_EQ(warned_in_racer(s), once) << "warned once";
  // A file of its own is asked for; a link on its principal's list too, when it runs as local (a
  // sandboxed one reaches only its own origin and those it was granted, SH11).
  EXPECT_EQ(
      set_look(s, "(dict \"show\" \"image\" \"image.src\" \"" + file_uri(s.dir / "a.png") + "\")"),
      "asked")
      << principal << "\n"
      << warned_in_racer(s);
  if (principal == "local")
    EXPECT_EQ(set_look(s, "(dict \"show\" \"image\" \"image.src\" \"http://127.0.0.1:9/a.png\")"),
              "asked");
}

// SH18b test 8: at most one change a second for each application: ten requests in one frame write
// one look, the last; the next is written a second after.
TEST(MainWindowLook, OneChangeASecondAndTheLatestWins) {
  Shell s("ariadne_main_window_look_rate", look_racer(), kLookSlot);
  ASSERT_TRUE(s.open("racer"));
  put(s.app, kLook + "change", "always");
  std::string burst = "(begin";
  for (int i = 1; i <= 10; ++i)
    burst += " (app-set-main-window (dict \"show\" \"color\" \"color\" \"0," + std::to_string(i) +
             ",0\"))";
  burst += ")";
  // No frame while it runs: a slow pump takes it in slices, and a frame between two would write
  // the look asked for so far.
  EXPECT_EQ(run_in(s.rt(), "ui.shell.includes.racer", burst, /*render=*/false), "");
  const auto first = std::chrono::steady_clock::now(); // before the frame that writes it
  s.rt().render();
  ASSERT_EQ(look_leaf(s, "set_by"), "Racer") << "the next frame writes it";
  EXPECT_EQ(look_leaf(s, "color"), "0,10,0") << "one look, the last";
  EXPECT_EQ(set_look(s, kRed), "granted");
  s.rt().render();
  EXPECT_EQ(look_leaf(s, "color"), "0,10,0") << "held until its second is up";
  ASSERT_TRUE(pump_until(s.rt(), [&] { return look_leaf(s, "color") == "1,0,0"; }, 4000));
  EXPECT_GE(std::chrono::duration<double>(std::chrono::steady_clock::now() - first).count(), 0.9);
}

// SH18b test 9: an application's video is muted (Q4): LOOK's video.muted is written as 1.
TEST(MainWindowLook, AnApplicationsVideoIsMuted) {
  Shell s("ariadne_main_window_look_muted", look_racer(), kLookSlot);
  ASSERT_TRUE(s.open("racer"));
  put(s.app, kLook + "change", "always");
  put(s.app, kLook + "video.muted", "0"); // the user's, unmuted
  EXPECT_EQ(set_look(s, "(dict \"show\" \"video\" \"video.src\" \"" + file_uri(s.dir / "sea.mp4") +
                            "\" \"video.muted\" 0)"),
            "granted");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return look_leaf(s, "show") == "video"; }));
  EXPECT_EQ(look_leaf(s, "video.muted"), "1");
}

// SH18b test 10: with an application in front the change is written, and drawn once the main
// window is the default one again; neither front: nor override changes.
TEST(MainWindowLook, WithAnApplicationInFrontTheChangeShowsWhenItLeaves) {
  Shell s("ariadne_main_window_look_front", look_racer(), kLookSlot);
  ASSERT_TRUE(s.open("racer"));
  put(s.app, "ui.shell.shell.settings.main_window.override", "always");
  ASSERT_EQ(s.ask("racer"), "granted");
  ASSERT_EQ(s.front(), "racer");
  // The host draws its scene in the main view once the scene adapter has realized it (drain).
  const auto frame = [&] {
    s.rt().render();
    s.art.drain();
  };
  const auto until = [&](auto pred) {
    for (int i = 0; i < 200; ++i) {
      frame();
      if (pred())
        return true;
    }
    return false;
  };
  ASSERT_TRUE(
      until([&] { return peek(s.app, "ui.shell.includes.racer.ariadne.scene") == "main"; }));
  // The dialog says it waits for Racer to leave.
  EXPECT_EQ(set_look(s, kRed), "asked");
  s.be.click = "asks to change the main window";
  ASSERT_TRUE(until([&] { return s.be.has(s.be.windows, "Racer asks"); }));
  EXPECT_TRUE(says(s.be, "It shows when Racer leaves the main window.")) << s.be.dump();
  s.be.press = "Allow";
  ASSERT_TRUE(until([&] { return look_leaf(s, "color") == "1,0,0"; }));
  frame();
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.main_window.shows"), "front");
  EXPECT_EQ(s.front(), "racer");
  EXPECT_EQ(look_leaf(s, "override"), "always");
  ASSERT_EQ(s.ask("racer", "window"), "granted");
  ASSERT_TRUE(until([&] {
    return !s.be.drawn.empty() && s.be.drawn[0].look.show == MainWindowShow::Color &&
           s.be.drawn[0].look.color == std::array<float, 3>{1.0f, 0.0f, 0.0f};
  }));
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.main_window.shows"), "color");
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
  const TempPath dir("ariadne_main_window_alone");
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
  const TempPath dir("ariadne_main_window_terminal");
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
  const TempPath dir("ariadne_main_window_ftxui");
  const fs::path doc = write_doc(dir, "desk.ari",
                                 "meta: { name: Desk, min_libcvc: \"0.0.0\" }\nmain_window:\n"
                                 "  bind: desk.mw\n  show: color\n  color: \"0.2,0.6,0.3\"\n"
                                 "root:\n  - text: hello\n");
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  FtxuiBackend::Options o;
  o.palette = FtxuiBackend::Options::Palette::Rgb24;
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
  const TempPath dir("ariadne_main_window_tvision");
  const fs::path doc = write_doc(dir, "desk.ari",
                                 "meta: { name: Desk, min_libcvc: \"0.0.0\" }\nmain_window:\n"
                                 "  show: color\n  color: \"0.2,0.6,0.3\"\n"
                                 "windows:\n  - window: Win\n    children:\n      - text: hi\n");
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  FtxuiBackend::Options o;
  o.palette = FtxuiBackend::Options::Palette::Rgb24;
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

namespace {

// ARIADNE_CANVAS.md 5.1 a desk in a terminal of 80 x 24 cells, 640 x 384 of a canvas's px (8 x 16
// a cell), one unit a px: home a square over columns 2..11 and rows 2..5, docs a circle about
// column 20, row 4, a name in row 10, and a window well right of them.
const char *const kTermCanvasDoc = R"(meta: { name: Desk, min_libcvc: "0.0.0" }
main_window:
  bind: desk.mw
  show: canvas
  color: "#102030"
  canvas:
    bind: desk.icons
    pick: desk.picked
    on_click: |
      (state-set "desk.clicked" (str-concat "+" (get-attr event "shape")))
state:
  desk:
    icons:
      shapes:
        home: { kind: rect, x: 16, y: 32, w: 80, h: 64, fill: "#ff0000" }
        docs: { kind: circle, cx: 160, cy: 64, r: 32, fill: "#00ff00" }
        name: { kind: text, x: 16, y: 160, text: Desk }
windows:
  - window: Notes
    pos: [400, 160]
    size: [200, 96]
    children:
      - text: notes body
)";

// The runs of cells in `ansi` (render_to_string's, which names a colour where it changes) whose
// either colour is RGB `rgb` ("255;0;0").
int runs_coloured(const std::string &ansi, const std::string &rgb) {
  int n = 0;
  for (std::size_t at = ansi.find(";2;" + rgb + "m"); at != std::string::npos;
       at = ansi.find(";2;" + rgb + "m", at + 1))
    ++n;
  for (std::size_t at = ansi.find(";2;" + rgb + ";"); at != std::string::npos;
       at = ansi.find(";2;" + rgb + ";", at + 1))
    ++n;
  return n;
}

} // namespace

// ARIADNE_CANVAS.md 5.1 FTXUI draws a canvas as its backdrop, rasterized over the colour across
// the screen's cells with its texts as cells, behind the windows; a click over no window runs the
// block's on_click: with the shape under the cell's middle, and a click in a window does not.
TEST(MainWindowTerminal, FtxuiDrawsTheCanvasBehindTheWindowsAndAClickNamesTheShape) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const TempPath dir("ariadne_main_window_ftxui_canvas");
  const fs::path doc = write_doc(dir, "desk.ari", kTermCanvasDoc);
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  FtxuiBackend::Options o;
  o.palette = FtxuiBackend::Options::Palette::Rgb24;
  FtxuiBackend be(o);
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(doc.string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  Runtime &rt = art.runtime();
  be.render_to_string(rt, 80, 24);
  const std::string text = be.render_to_string(rt, 80, 24);
  const std::string ansi = be.render_to_string(rt, 80, 24, /*ansi=*/true);
  EXPECT_EQ(peek(app, "ui.desk.ariadne.main_window.shows"), "canvas");
  EXPECT_NE(text.find("Desk"), std::string::npos) << "its text, as cells:\n" << text;
  EXPECT_NE(text.find("notes body"), std::string::npos) << "the window over it";
  EXPECT_GE(runs_coloured(ansi, "16;32;48"), 24) << "the colour under it, on every row";
  EXPECT_GE(runs_coloured(ansi, "255;0;0"), 4) << "home's square, on each of its rows";
  EXPECT_GE(runs_coloured(ansi, "0;255;0"), 4) << "docs' circle, on each of its rows";
  const std::array<float, 4> area = be.main_window_area();
  EXPECT_FLOAT_EQ(area[0], 640.0f) << "80 columns of 8 px";
  EXPECT_FLOAT_EQ(area[1], 384.0f) << "24 rows of 16 px";

  const auto clicked = [&] { return peek(app, "ui.desk.desk.clicked"); };
  const auto click = [&](int x, int y) {
    be.deliver(art, TermEvent::mouse_event(TermEvent::Mouse::Press, x, y, 1));
    be.deliver(art, TermEvent::mouse_event(TermEvent::Mouse::Release, x, y, 1));
  };
  click(6, 3); // (52, 56): home
  ASSERT_TRUE(term_until(be, rt, 80, 24, [&] { return !clicked().empty(); })) << "no click ran";
  EXPECT_EQ(clicked(), "+home");
  EXPECT_EQ(peek(app, "ui.desk.desk.picked"), "home");
  EXPECT_EQ(peek(app, "ui.desk.desk.picked.x"), "52") << "the cell's middle, in canvas units";
  EXPECT_EQ(peek(app, "ui.desk.desk.picked.y"), "56");
  click(20, 4); // (164, 72): docs
  ASSERT_TRUE(term_until(be, rt, 80, 24, [&] { return clicked() != "+home"; }));
  EXPECT_EQ(clicked(), "+docs");

  int wx = 0, wy = 0;
  ASSERT_TRUE(be.find_text("notes body", wx, wy));
  put(app, "ui.desk.desk.clicked", "");
  click(wx + 1, wy); // in the window: its own
  for (int i = 0; i < 5; ++i) {
    be.render_to_string(rt, 80, 24);
    rt.drain();
  }
  EXPECT_EQ(clicked(), "") << "a click in a window is not the canvas's";
  fs::remove_all(dir);
}

namespace {

FtxuiBackend::Options palette_options(FtxuiBackend::Options::Palette palette) {
  FtxuiBackend::Options o;
  o.palette = palette;
  return o;
}

// A half-block (▀ or ▄) anywhere in `screen`: a picture's cells.
bool has_half_blocks(const std::string &screen) {
  return screen.find("\xE2\x96\x80") != std::string::npos ||
         screen.find("\xE2\x96\x84") != std::string::npos;
}

} // namespace

// §5.12, §5.31 a terminal with no colour draws nothing behind the windows: under NO_COLOR, with
// graphics on auto, as under --graphics mono. The canvas draws neither its half-blocks (with no
// colour, a block in every cell) nor its texts, and takes no press; a canvas widget in a window
// keeps its text form there, as it does.
TEST(MainWindowTerminal, WithoutColourTheCanvasDrawsNothingAsAWidgetsKeepsItsTextForm) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const TempPath dir("ariadne_main_window_ftxui_mono");
  std::string text_doc = kTermCanvasDoc; // its window larger, for a canvas widget's lines
  const std::string window = "    pos: [400, 160]\n    size: [200, 96]\n";
  ASSERT_NE(text_doc.find(window), std::string::npos);
  text_doc.replace(text_doc.find(window), window.size(),
                   "    pos: [240, 96]\n    size: [320, 240]\n");
  text_doc += "      - canvas: Plan\n        bind: desk.icons\n        size: [80, 64]\n";
  const fs::path doc = write_doc(dir, "desk.ari", text_doc);
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  FtxuiBackend be(palette_options(FtxuiBackend::Options::Palette::Mono)); // graphics: auto
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(doc.string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  Runtime &rt = art.runtime();
  be.render_to_string(rt, 80, 24);
  const std::string text = be.render_to_string(rt, 80, 24);
  EXPECT_FALSE(has_half_blocks(text)) << "no picture behind the windows:\n" << text;
  std::vector<std::string> rows;
  for (std::size_t at = 0, nl; at < text.size(); at = nl + 1) {
    nl = text.find('\n', at);
    if (nl == std::string::npos)
      nl = text.size();
    rows.push_back(text.substr(at, nl - at));
  }
  ASSERT_GT(rows.size(), 10u) << text;
  EXPECT_EQ(rows[10].substr(0, 12).find_first_not_of(' '), std::string::npos)
      << "nor its texts (Desk, at row 10 from column 2):\n"
      << text;
  EXPECT_NE(text.find("notes body"), std::string::npos) << "the window, as ever:\n" << text;
  EXPECT_NE(text.find("canvas 80x64, 3 shapes"), std::string::npos) << "the widget's text form:\n"
                                                                    << text;
  const std::array<float, 4> area = be.main_window_area();
  EXPECT_FLOAT_EQ(area[0], 0.0f) << "nothing drawn, nothing to point at";

  be.deliver(art, TermEvent::mouse_event(TermEvent::Mouse::Press, 6, 3, 1)); // home's cells
  be.deliver(art, TermEvent::mouse_event(TermEvent::Mouse::Release, 6, 3, 1));
  for (int i = 0; i < 5; ++i) {
    be.render_to_string(rt, 80, 24);
    rt.drain();
  }
  EXPECT_EQ(peek(app, "ui.desk.desk.clicked"), "") << "no canvas under the press";
  EXPECT_EQ(peek(app, "ui.desk.desk.picked"), "");
  fs::remove_all(dir);
}

// So does a colour, as a window's background does (§5.12): not a character for its brightness in
// every cell.
TEST(MainWindowTerminal, WithoutColourTheColourDrawsNothing) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const TempPath dir("ariadne_main_window_ftxui_mono_colour");
  const fs::path doc = write_doc(dir, "desk.ari",
                                 "meta: { name: Desk, min_libcvc: \"0.0.0\" }\nmain_window:\n"
                                 "  show: color\n  color: \"#808080\"\n"
                                 "windows:\n  - window: Win\n    children:\n      - text: hi\n");
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  FtxuiBackend be(palette_options(FtxuiBackend::Options::Palette::Mono));
  art.set_backend(be);
  EXPECT_TRUE(art.load(doc.string()).empty());
  be.render_to_string(art.runtime(), 40, 10);
  const std::string text = be.render_to_string(art.runtime(), 40, 10);
  const std::size_t last = text.rfind('\n', text.size() - 2);
  const std::string bottom = text.substr(last == std::string::npos ? 0 : last + 1);
  EXPECT_EQ(bottom.find_first_not_of(" \n"), std::string::npos)
      << "the bottom row, under no window, is empty:\n"
      << text;
  EXPECT_NE(text.find("hi"), std::string::npos) << text;
  fs::remove_all(dir);
}

// tvision draws a canvas as its desktop: the hosted backend's background body (window ""), the
// windows apart from it.
TEST(MainWindowTerminal, TvisionDrawsTheCanvasAsItsDesktop) {
  if (!TvisionBackend::available())
    GTEST_SKIP() << "libcvc built without tvision";
  const TempPath dir("ariadne_main_window_tvision_canvas");
  const fs::path doc = write_doc(dir, "desk.ari", kTermCanvasDoc);
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  FtxuiBackend::Options o;
  o.palette = FtxuiBackend::Options::Palette::Rgb24;
  TvisionBackend tv(o);
  art.set_backend(tv);
  EXPECT_TRUE(art.load(doc.string()).empty());
  tv.render_to_string(art.runtime(), 80, 24); // the walk that collects the bodies
  const TermRows rows = tv.render_window("", 80, 24);
  int floor = 0, red = 0, green = 0;
  std::string chars;
  for (const auto &row : rows) {
    for (const TermCell &c : row) {
      const std::string both = c.fg + "|" + c.bg;
      floor += both.find(";2;16;32;48") != std::string::npos ? 1 : 0;
      red += both.find(";2;255;0;0") != std::string::npos ? 1 : 0;
      green += both.find(";2;0;255;0") != std::string::npos ? 1 : 0;
      chars += c.ch;
    }
    chars += "\n";
  }
  EXPECT_GT(floor, 500) << "the colour under it, in the desktop's cells";
  EXPECT_GE(red, 30) << "home's square";
  EXPECT_GE(green, 10) << "docs' circle";
  EXPECT_NE(chars.find("Desk"), std::string::npos) << "its text, as cells:\n" << chars;
  EXPECT_EQ(chars.find("notes body"), std::string::npos) << "the window is tvision's own";
  fs::remove_all(dir);
}

namespace {

// ARIADNE_CANVAS.md 5.2 an application whose main_window: shows a canvas: home a square over
// columns 50..69 and rows 15..20 of an 80 x 24 terminal (one unit a px, 8 x 16 a cell), well away
// from what the shell and it draw at the top left.
const char *const kDeskApp = R"(meta: { name: Desk, min_libcvc: "0.0.0" }
requires:
  - {name: request.main_view, optional: true}
main_window:
  show: canvas
  color: "#203040"
  canvas:
    bind: icons
    pick: picked
    on_click: |
      (state-set "clicked" (str-concat "+" (get-attr event "shape")))
state:
  icons:
    shapes:
      home: { kind: rect, x: 400, y: 240, w: 160, h: 96, fill: "#ff0000" }
root:
  - text: desk app
)";

// A shell in a terminal (FTXUI: no gl.scene) with the desk in its slot as `desk`, the slot
// granting request.main_view unless `slot` says otherwise, drawn in `palette`. Its Settings window
// is closed.
struct TermShell {
  fs::path dir;
  cvc::app app;
  AppRuntime art{app, "ui.shell"};
  FtxuiBackend be;
  explicit TermShell(const std::string &name, const std::string &app_doc,
                     const std::string &slot = kGrantingSlot,
                     FtxuiBackend::Options::Palette palette = FtxuiBackend::Options::Palette::Rgb24)
      : dir(cvc_test::own_temp_path(name)), be(palette_options(palette)) {
    fs::remove_all(dir);
    const fs::path shell = write_doc(dir, "shell.ari", std::string(kShellDoc) + slot);
    uri = write_doc(dir, "desk.ari", app_doc).generic_string();
    art.set_backend(be);
    art.load(shell.string());
    put(app, "ui.shell.tree.Settings.open", "0");
  }
  ~TermShell() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  Runtime &rt() { return art.runtime(); }
  std::string draw(bool ansi = false) {
    be.render_to_string(rt(), 80, 24);
    rt().drain();
    return be.render_to_string(rt(), 80, 24, ansi);
  }
  template <class Pred> bool until(Pred pred) { return term_until(be, rt(), 80, 24, pred); }
  bool open() {
    put(app, "ui.shell.shell.apps.desk.uri", uri);
    return until([&] { return peek(app, "ui.shell.shell.apps.desk.status") == "open"; });
  }
  std::string ask(const std::string &to = "main") {
    const std::string how = run_in(rt(), "ui.shell.includes.desk",
                                   "(state-set \"answer\" (app-request-view \"" + to + "\"))");
    return how.empty() ? peek(app, "ui.shell.includes.desk.answer") : how;
  }
  std::string front() { return peek(app, "ui.shell.shell.front"); }
  std::string clicked() { return peek(app, "ui.shell.includes.desk.clicked"); }
  void click(int x, int y) {
    be.deliver(art, TermEvent::mouse_event(TermEvent::Mouse::Press, x, y, 1));
    be.deliver(art, TermEvent::mouse_event(TermEvent::Mouse::Release, x, y, 1));
  }
  std::string uri;
};

// The desk in front of `s` (granted under always), its square clicked over no window: what its
// on_click: wrote, and the pick it named.
std::string desk_in_front_and_clicked(TermShell &s) {
  if (!s.open())
    return "not open: " + peek(s.app, "ui.shell.shell.apps.desk.status");
  put(s.app, "ui.shell.shell.settings.main_window.override", "always");
  if (const std::string got = s.ask(); got != "granted")
    return "asked: " + got;
  if (!s.until([&] { return s.front() == "desk"; }))
    return "not in front";
  s.click(60, 18); // (484, 296): home
  if (!s.until([&] { return !s.clicked().empty(); }))
    return "no click ran";
  return s.clicked() + " " + peek(s.app, "ui.shell.includes.desk.picked");
}

} // namespace

// ARIADNE_CANVAS.md 5.2 an application with a main canvas and request.main_view goes in front on
// a host without gl.scene (FTXUI) and draws there, its colour for the shell's, and its click runs
// its own on_click: in its scope; Escape held for a second puts it back in its window.
TEST(MainWindowFrontCanvas, ItGoesInFrontInATerminalAndEscapeHeldPutsItBack) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  TermShell s("ariadne_main_window_front_canvas", kDeskApp);
  EXPECT_EQ(desk_in_front_and_clicked(s), "+home home");
  const std::string ansi = s.draw(/*ansi=*/true);
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.main_window.shows"), "front");
  EXPECT_GE(runs_coloured(ansi, "32;48;64"), 20) << "its colour, behind every row";
  EXPECT_GE(runs_coloured(ansi, "255;0;0"), 6) << "its square";
  EXPECT_EQ(peek(s.app, "ui.shell.shell.apps.desk.view"), "main");

  // Escape held for a second: back in its window, and the shell's own main window again.
  InputEvent down;
  down.kind = InputEvent::Kind::KeyDown;
  down.key = "Escape";
  InputEvent up = down;
  up.kind = InputEvent::Kind::KeyUp;
  const auto at = [&](double t) {
    s.rt().set_frame_clock(t);
    s.draw();
  };
  at(100.0);
  s.rt().post_input(down);
  at(100.1); // the hold counts from the first frame that sees it down
  at(100.6);
  EXPECT_EQ(s.front(), "desk") << "under a second";
  at(101.15);
  EXPECT_EQ(s.front(), "") << "held a second";
  s.rt().post_input(up);
  at(101.5);
  s.rt().set_frame_clock(std::nullopt);
  const std::string after = s.draw(/*ansi=*/true);
  EXPECT_EQ(runs_coloured(after, "32;48;64"), 0) << "its canvas is gone";
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.main_window.shows"), "color");
  EXPECT_TRUE(s.until([&] { return peek(s.app, "ui.shell.shell.apps.desk.view") == "window"; }));
}

// Without request.main_view it is refused, as a scene's application is: nobody is asked and the
// shell's main window stays.
TEST(MainWindowFrontCanvas, WithoutTheTokenItIsRefused) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  TermShell s("ariadne_main_window_front_canvas_ungranted", kDeskApp, "");
  ASSERT_TRUE(s.open());
  put(s.app, "ui.shell.shell.settings.main_window.override", "always");
  EXPECT_EQ(s.ask(), "refused");
  EXPECT_EQ(s.front(), "");
  s.draw();
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.main_window.shows"), "color");
}

// ARIADNE_SHELL_SH20.md for a canvas in front as for a scene: the shell's (app-view AS "main") is
// the user's act and gives it the keyboard focus on the main view (F1); its own request, with no
// input to anything since it opened, takes it too (F2 (c)), with no attention asked; and once
// (app-focus "") has left the main view to no application, a press on its canvas over no window
// gives it the focus back (F3, by front_shown).
TEST(MainWindowFrontCanvas, TheFocusFollowsItInFrontAsItFollowsAScene) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const std::string focus = "ui.shell.ariadne.focus", focus_on = "ui.shell.ariadne.focus_on";
  const std::string attention = "ui.shell.ariadne.apps.desk.attention";
  {
    TermShell s("ariadne_main_window_front_canvas_focus_view", kDeskApp);
    ASSERT_TRUE(s.open());
    s.draw();
    ASSERT_EQ(run_in(s.rt(), "ui.shell", "(app-view \"desk\" \"main\")"), "");
    ASSERT_TRUE(s.until([&] { return s.front() == "desk"; }));
    s.draw();
    EXPECT_EQ(peek(s.app, focus), "includes.desk");
    EXPECT_EQ(peek(s.app, focus_on), "main");
  }
  {
    TermShell s("ariadne_main_window_front_canvas_focus_ask", kDeskApp);
    ASSERT_TRUE(s.open());
    put(s.app, "ui.shell.shell.settings.main_window.override", "always");
    ASSERT_EQ(s.ask(), "granted");
    ASSERT_TRUE(s.until([&] { return s.front() == "desk"; }));
    EXPECT_TRUE(s.until([&] { return peek(s.app, focus) == "includes.desk"; }))
        << peek(s.app, focus);
    EXPECT_EQ(peek(s.app, focus_on), "main");
    EXPECT_NE(peek(s.app, attention), "1") << "no input since it opened: nothing to ask";
    ASSERT_EQ(run_in(s.rt(), "ui.shell", "(app-focus \"\")"), "");
    ASSERT_TRUE(s.until([&] { return peek(s.app, focus).empty(); })) << peek(s.app, focus);
    s.click(60, 18); // its square, over no window
    EXPECT_TRUE(s.until([&] { return peek(s.app, focus) == "includes.desk"; }))
        << peek(s.app, focus);
    EXPECT_EQ(peek(s.app, focus_on), "main");
    EXPECT_EQ(s.clicked(), "+home") << "the press is its canvas's click too";
  }
}

// Its pictures' load state is its own: a picture that fails to load, while it is in front, reads
// failed in its scope's ariadne.main_window.status, with why, and never in the shell's.
TEST(MainWindowFrontCanvas, ItsPicturesLoadStateIsItsOwn) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  std::string doc = kDeskApp;
  const std::size_t at = doc.find("root:");
  ASSERT_NE(at, std::string::npos);
  doc.insert(
      at, "      gone: { kind: image, x: 0, y: 0, w: 40, h: 40, src: \"file://no_such.png\" }\n");
  TermShell s("ariadne_main_window_front_canvas_status", doc);
  ASSERT_TRUE(s.open());
  put(s.app, "ui.shell.shell.settings.main_window.override", "always");
  ASSERT_EQ(s.ask(), "granted");
  ASSERT_TRUE(s.until([&] { return s.front() == "desk"; }));
  const std::string own = "ui.shell.includes.desk.ariadne.main_window.";
  EXPECT_TRUE(s.until([&] { return peek(s.app, own + "status") == "failed"; }))
      << "its status: " << peek(s.app, own + "status");
  EXPECT_FALSE(peek(s.app, own + "error").empty()) << "why it failed";
  EXPECT_NE(peek(s.app, "ui.shell.ariadne.main_window.status"), "failed") << "not the shell's";
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.main_window.error"), "");
}

// The front canvas's state is each runtime's own: two shells on two threads, in both orders, each
// with its desk in front, each clicking its own square (named apart).
TEST(MainWindowFrontCanvas, TwoAppsEachPutTheirOwnInFrontOnTheirOwnThread) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  std::string other = kDeskApp;
  const std::size_t at = other.find("home:");
  ASSERT_NE(at, std::string::npos);
  other.replace(at, 5, "house:");
  const auto run = [](const std::string &doc, const std::string &tag) {
    TermShell s("ariadne_main_window_front_canvas_" + tag, doc);
    return desk_in_front_and_clicked(s);
  };
  for (int order = 0; order < 2; ++order) {
    const std::string first = order == 0 ? std::string(kDeskApp) : other;
    const std::string second = order == 0 ? other : std::string(kDeskApp);
    std::string got1, got2;
    std::thread t1([&] { got1 = run(first, "a" + std::to_string(order)); });
    std::thread t2([&] { got2 = run(second, "b" + std::to_string(order)); });
    t1.join();
    t2.join();
    EXPECT_EQ(got1, order == 0 ? "+home home" : "+house house") << "order " << order;
    EXPECT_EQ(got2, order == 0 ? "+house house" : "+home home") << "order " << order;
  }
}

// §5.12 an application's canvas in front of a terminal with no colour (NO_COLOR, graphics on auto)
// is drawn as the document's own is there: not at all, and a press over no window is not its.
TEST(MainWindowFrontCanvas, WithoutColourItDrawsNothingInFront) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  TermShell s("ariadne_main_window_front_canvas_mono", kDeskApp, kGrantingSlot,
              FtxuiBackend::Options::Palette::Mono);
  ASSERT_TRUE(s.open()) << peek(s.app, "ui.shell.shell.apps.desk.status");
  put(s.app, "ui.shell.shell.settings.main_window.override", "always");
  ASSERT_EQ(s.ask(), "granted");
  ASSERT_TRUE(s.until([&] { return s.front() == "desk"; }));
  const std::string text = s.draw();
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.main_window.shows"), "front");
  EXPECT_FALSE(has_half_blocks(text)) << "no picture behind the windows:\n" << text;
  s.click(60, 18); // home's cells
  for (int i = 0; i < 5; ++i)
    s.draw();
  EXPECT_EQ(s.clicked(), "") << "no canvas under the press";
  EXPECT_EQ(peek(s.app, "ui.shell.includes.desk.picked"), "");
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
  const TempPath dir("ariadne_main_window_shell_term");
  write_doc(dir, "racer.ari", kRacerDoc);
  const fs::path catalog = write_doc(
      dir, "apps.json",
      R"({"demos": [{"slug": "racer", "title": "Racer", "desc": "drives", "doc": "racer.ari"}]})");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  art.add_component_path((root / "src" / "cvc" / "ariadne").string());
  FtxuiBackend::Options o;
  o.palette = FtxuiBackend::Options::Palette::Rgb24;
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
  // Maximized: the whole page in the 90 rows, the applications' pages below the shell's own.
  put(app, "ui.shell.tree.settings.maximized", "1");
  be.render_to_string(rt, 120, 90);
  const std::string screen = be.render_to_string(rt, 120, 90);
  for (const char *want :
       {"Main window", "A 3D scene", "May take over the main window", "May change the main window",
        "Ask me", "Racer \xE2\x80\x94 Display", "Show the HUD", "This host cannot show that here"})
    EXPECT_NE(screen.find(want), std::string::npos) << "missing '" << want << "'\n" << screen;
  EXPECT_EQ(peek(app, "ui.shell.ariadne.main_window.shows"), "color")
      << "ari draws no scene: the colour";
  EXPECT_EQ(screen.find("Racer \xE2\x80\x94 Driving"), std::string::npos) << "not in front";
  fs::remove_all(dir);
}

// ---- §8.4 the main window's canvas's tooltip, in a terminal ------------------------------------

namespace {

// `doc` with `from` replaced by `to`, once; empty when `from` is not in it.
std::string with(std::string doc, const std::string &from, const std::string &to) {
  const std::size_t at = doc.find(from);
  return at == std::string::npos ? std::string() : doc.replace(at, from.size(), to);
}

// The last row of a screen render_to_string drew, where FTXUI puts a tooltip.
std::string last_row(const std::string &screen) {
  std::string s = screen;
  while (!s.empty() && s.back() == '\n')
    s.pop_back();
  const std::size_t at = s.rfind('\n');
  return at == std::string::npos ? s : s.substr(at + 1);
}

} // namespace

// §8.4 the main window's canvas shows its tooltip: as a canvas: widget does, its tokens filled in
// for the shape under the pointer (home, with its tip; docs, with none), on the tooltip line at
// the screen's foot, while the pointer is over no window; over a window, none. Without colour
// (§5.12) nothing is drawn there, so there is nothing to show one for.
TEST(MainWindowTerminal, TheCanvasShowsItsTooltipOverNoWindow) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const TempPath dir("ariadne_main_window_ftxui_canvas_tip");
  const std::string tip_doc =
      with(with(kTermCanvasDoc, "    pick: desk.picked\n",
                "    pick: desk.picked\n    tooltip: \"{shape} at {cx},{cy}: {tip}\"\n"),
           "fill: \"#ff0000\" }", "fill: \"#ff0000\", tip: the home square }");
  ASSERT_FALSE(tip_doc.empty());
  const fs::path doc = write_doc(dir, "desk.ari", tip_doc);
  for (const FtxuiBackend::Options::Palette palette :
       {FtxuiBackend::Options::Palette::Rgb24, FtxuiBackend::Options::Palette::Mono}) {
    const bool mono = palette == FtxuiBackend::Options::Palette::Mono;
    SCOPED_TRACE(mono ? "without colour" : "in colour");
    cvc::app app;
    AppRuntime art(app, "ui.desk");
    FtxuiBackend be(palette_options(palette));
    art.set_backend(be);
    const std::vector<std::string> warns = art.load(doc.string());
    EXPECT_TRUE(warns.empty()) << warns.front();
    Runtime &rt = art.runtime();
    be.render_to_string(rt, 80, 24);
    const auto move = [&](int x, int y) {
      be.deliver(art, TermEvent::mouse_event(TermEvent::Mouse::Move, x, y, 0));
    };
    const auto shows = [&](const std::string &want) {
      return term_until(be, rt, 80, 24, [&] { return be.tooltip() == want; });
    };
    move(6, 3); // (52, 56): home
    if (mono) {
      for (int i = 0; i < 5; ++i) {
        be.render_to_string(rt, 80, 24);
        rt.drain();
      }
      EXPECT_EQ(be.tooltip(), "") << "no canvas drawn, so none under the pointer";
      continue;
    }
    const std::string home = "home at 52,56: the home square";
    EXPECT_TRUE(shows(home)) << "the tooltip line says: " << be.tooltip();
    const std::string text = be.render_to_string(rt, 80, 24);
    EXPECT_NE(last_row(text).find(home), std::string::npos) << "at the foot:\n" << text;
    move(20, 4); // (164, 72): docs, which has no tip
    EXPECT_TRUE(shows("docs at 164,72: ")) << "the tooltip line says: " << be.tooltip();
    int wx = 0, wy = 0;
    ASSERT_TRUE(be.find_text("notes body", wx, wy));
    move(wx + 1, wy); // in the window: no shape there, but the tooltip: would still say where
    EXPECT_TRUE(shows("")) << "over a window, the canvas's is not shown: " << be.tooltip();
  }
  fs::remove_all(dir);
}

// §10.2 the main window's canvas's tooltip: as a map keeps its options on the tooltip line, as a
// widget's does (tvision draws them from render_tooltip's cells).
TEST(MainWindowTerminal, ItsTooltipKeepsItsOptions) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const TempPath dir("ariadne_main_window_ftxui_canvas_tip_options");
  const std::string tip_doc =
      with(kTermCanvasDoc, "    pick: desk.picked\n",
           "    pick: desk.picked\n    tooltip: { text: \"{shape}\", background: \"#202428\" }\n");
  ASSERT_FALSE(tip_doc.empty());
  const fs::path doc = write_doc(dir, "desk.ari", tip_doc);
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  FtxuiBackend be(palette_options(FtxuiBackend::Options::Palette::Rgb24));
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(doc.string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  Runtime &rt = art.runtime();
  be.render_to_string(rt, 80, 24);
  be.deliver(art, TermEvent::mouse_event(TermEvent::Mouse::Move, 6, 3, 0)); // home
  EXPECT_TRUE(term_until(be, rt, 80, 24, [&] { return be.tooltip() == "home"; }))
      << "the tooltip line says: " << be.tooltip();
  EXPECT_TRUE(be.tooltip_styled()) << "with its options";
  fs::remove_all(dir);
}

// §8.4 the windows keep the pointer from the canvas behind them, in a terminal as under ImGui: a
// middle press on a window does not make the canvas hovered again, a focused widget's tooltip
// does not hide the canvas's while the pointer rests on the canvas, and while a combo's list is
// open the pointer is the UI's wherever it is. (A right press there opens the window's menu.)
TEST(MainWindowTerminal, TheWindowsKeepThePointerFromTheCanvas) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const TempPath dir("ariadne_main_window_ftxui_canvas_tip_ui");
  const std::string tip_doc =
      with(with(with(kTermCanvasDoc, "    pick: desk.picked\n",
                     "    pick: desk.picked\n    tooltip: \"{shape} at {cx},{cy}: {tip}\"\n"),
                "fill: \"#ff0000\" }", "fill: \"#ff0000\", tip: the home square }"),
           "    size: [200, 96]\n    children:\n      - text: notes body\n",
           "    size: [240, 160]\n    children:\n      - text: notes body\n"
           "      - button: Go\n        tooltip: the button's tip\n"
           "        on: (state-set \"desk.went\" \"1\")\n"
           "      - combo: Pick\n        bind: desk.choice\n        options: [one, two, three]\n");
  ASSERT_FALSE(tip_doc.empty());
  const fs::path doc = write_doc(dir, "desk.ari", tip_doc);
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  FtxuiBackend be(palette_options(FtxuiBackend::Options::Palette::Rgb24));
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(doc.string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  Runtime &rt = art.runtime();
  be.render_to_string(rt, 80, 24);
  const auto mouse = [&](TermEvent::Mouse kind, int x, int y, int button) {
    be.deliver(art, TermEvent::mouse_event(kind, x, y, button));
  };
  const auto shows = [&](const std::string &want) {
    return term_until(be, rt, 80, 24, [&] { return be.tooltip() == want; });
  };
  const auto settle = [&] {
    for (int i = 0; i < 5; ++i) {
      be.render_to_string(rt, 80, 24);
      rt.drain();
    }
  };
  const std::string home = "home at 52,56: the home square";
  int wx = 0, wy = 0, gx = 0, gy = 0, px = 0, py = 0;
  ASSERT_TRUE(be.find_text("notes body", wx, wy));
  ASSERT_TRUE(be.find_text("Go", gx, gy));
  ASSERT_TRUE(be.find_text("Pick", px, py));

  mouse(TermEvent::Mouse::Move, 6, 3, 0); // home
  ASSERT_TRUE(shows(home)) << "the tooltip line says: " << be.tooltip();
  mouse(TermEvent::Mouse::Move, wx + 1, wy, 0); // the window
  ASSERT_TRUE(shows("")) << be.tooltip();
  mouse(TermEvent::Mouse::Press, wx + 1, wy, 2); // the middle button
  mouse(TermEvent::Mouse::Release, wx + 1, wy, 2);
  settle();
  EXPECT_EQ(be.tooltip(), "") << "a middle press on a window is the window's";

  mouse(TermEvent::Mouse::Move, gx, gy, 0); // the button: its tooltip, under the pointer
  EXPECT_TRUE(shows("the button's tip")) << "hovered: " << be.tooltip();
  mouse(TermEvent::Mouse::Press, gx, gy, 1);
  mouse(TermEvent::Mouse::Release, gx, gy, 1); // ... which keeps the focus
  EXPECT_TRUE(shows("the button's tip")) << "focused: " << be.tooltip();
  EXPECT_EQ(peek(app, "ui.desk.desk.went"), "1") << "the click was the button's";
  mouse(TermEvent::Mouse::Move, 6, 3, 0); // home, the button still focused
  EXPECT_TRUE(shows(home)) << "the canvas's, where the pointer rests: " << be.tooltip();

  mouse(TermEvent::Mouse::Move, px, py, 0);
  mouse(TermEvent::Mouse::Press, px, py, 1);
  mouse(TermEvent::Mouse::Release, px, py, 1); // its list opens
  settle();
  mouse(TermEvent::Mouse::Move, 6, 3, 0);
  settle();
  EXPECT_NE(be.tooltip(), home) << "a combo's list open: the pointer is the UI's";
  be.deliver(art, TermEvent::key_event("Escape")); // it closes
  settle();
  mouse(TermEvent::Mouse::Move, 7, 3, 0);
  EXPECT_TRUE(shows("home at 60,56: the home square")) << be.tooltip();
  fs::remove_all(dir);
}

// ARIADNE_CANVAS.md 5.1 a gesture that begins on the main window's canvas is the document's to
// its end, as ImGui keeps one: dragged over a window, the canvas's on_drag: and pointer:, and the
// document's on_pointer:, still get its moves, and its release there ends it. With nothing held,
// a move over a window is the window's. A scene behind the windows (arigl run --terminal's
// camera, the host's background) keeps its drag over a window the same way.
TEST(MainWindowTerminal, ADragFromTheCanvasStaysTheDocumentsOverAWindow) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const TempPath dir("ariadne_main_window_ftxui_canvas_drag");
  const std::string drag_doc = with(
      with(kTermCanvasDoc, "    pick: desk.picked\n",
           "    pick: desk.picked\n"
           "    pointer: desk.under\n"
           "    on_drag: |\n"
           "      (state-set \"desk.dragged\" (get-attr event \"shape\"))\n"
           "    on_drag_end: |\n"
           "      (state-set \"desk.dropped\" (get-attr event \"shape\"))\n"),
      "state:\n",
      "on_pointer: |\n"
      "  (if (= (get-attr event \"kind\") \"mouse_move\")\n"
      "      (state-set \"desk.moves\" (str-concat (if (is-null (state-get \"desk.moves\"))\n"
      "                                               \"\" (state-get \"desk.moves\")) \"m\"))\n"
      "      #f)\n"
      "state:\n");
  ASSERT_FALSE(drag_doc.empty());
  const fs::path doc = write_doc(dir, "desk.ari", drag_doc);
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  FtxuiBackend be(palette_options(FtxuiBackend::Options::Palette::Rgb24));
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(doc.string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  Runtime &rt = art.runtime();
  be.render_to_string(rt, 80, 24);
  const auto mouse = [&](TermEvent::Mouse kind, int x, int y, int button) {
    be.deliver(art, TermEvent::mouse_event(kind, x, y, button));
  };
  const auto val = [&](const std::string &leaf) { return peek(app, "ui.desk.desk." + leaf); };
  const auto until = [&](const std::string &leaf, const std::string &want) {
    return term_until(be, rt, 80, 24, [&] { return val(leaf) == want; });
  };
  const auto settle = [&] {
    for (int i = 0; i < 5; ++i) {
      be.render_to_string(rt, 80, 24);
      rt.drain();
    }
  };
  int wx = 0, wy = 0;
  ASSERT_TRUE(be.find_text("notes body", wx, wy));
  mouse(TermEvent::Mouse::Move, 6, 3, 0); // over home, no window
  ASSERT_TRUE(until("moves", "m")) << "the document's on_pointer: says: " << val("moves");
  mouse(TermEvent::Mouse::Move, wx + 1, wy, 0); // over the window, nothing held
  settle();
  EXPECT_EQ(val("moves"), "m") << "a move over a window, nothing held, is the window's";
  mouse(TermEvent::Mouse::Move, 6, 3, 0);
  ASSERT_TRUE(until("moves", "mm")) << val("moves");
  mouse(TermEvent::Mouse::Press, 6, 3, 1);      // on home
  mouse(TermEvent::Mouse::Move, wx + 1, wy, 0); // dragged over the window
  EXPECT_TRUE(until("moves", "mmm"))
      << "its move over the window is the document's: " << val("moves");
  EXPECT_TRUE(until("dragged", "home")) << "the canvas's on_drag: names its press's shape";
  EXPECT_TRUE(term_until(be, rt, 80, 24, [&] { return !val("under.x").empty(); }))
      << "its pointer: is written there";
  mouse(TermEvent::Mouse::Release, wx + 1, wy, 1);
  EXPECT_TRUE(until("dropped", "home")) << "its release over the window ends it";
  mouse(TermEvent::Mouse::Move, wx + 2, wy, 0); // let go: the window's again
  settle();
  EXPECT_EQ(val("moves"), "mmm") << "after the release, a move over the window is the window's";
  EXPECT_EQ(val("under.x"), "") << "and the canvas's pointer: is emptied";

  std::string camera; // what the scene behind the windows was given
  const auto scene = [&](const TermEvent &ev) {
    camera += ev.mouse == TermEvent::Mouse::Press     ? "p"
              : ev.mouse == TermEvent::Mouse::Move    ? "m"
              : ev.mouse == TermEvent::Mouse::Release ? "r"
                                                      : "?";
    return true; // the scene takes all it is given
  };
  const auto via_scene = [&](TermEvent::Mouse kind, int x, int y, int button) {
    be.route(rt, TermEvent::mouse_event(kind, x, y, button), scene, {});
    be.render_to_string(rt, 80, 24);
  };
  via_scene(TermEvent::Mouse::Press, 30, 20, 2); // the middle button, on no window
  via_scene(TermEvent::Mouse::Move, wx + 1, wy, 2);
  via_scene(TermEvent::Mouse::Release, wx + 1, wy, 2);
  via_scene(TermEvent::Mouse::Move, wx + 2, wy, 0);
  EXPECT_EQ(camera, "pmr") << "its drag over the window is the scene's; the move after, not";
  fs::remove_all(dir);
}

// §8.4 an application's canvas in front shows its own tooltip, read in its scope: with no
// tooltip: on its canvas, the tip of the shape under the pointer, over no window. Without colour,
// none: nothing is drawn there.
TEST(MainWindowFrontCanvas, ItShowsItsShapesTipInFront) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const std::string app_doc =
      with(kDeskApp, "fill: \"#ff0000\" }", "fill: \"#ff0000\", tip: the desk's home }");
  ASSERT_FALSE(app_doc.empty());
  for (const FtxuiBackend::Options::Palette palette :
       {FtxuiBackend::Options::Palette::Rgb24, FtxuiBackend::Options::Palette::Mono}) {
    const bool mono = palette == FtxuiBackend::Options::Palette::Mono;
    SCOPED_TRACE(mono ? "without colour" : "in colour");
    TermShell s(mono ? "ariadne_main_window_front_tip_mono" : "ariadne_main_window_front_tip",
                app_doc, kGrantingSlot, palette);
    ASSERT_TRUE(s.open()) << peek(s.app, "ui.shell.shell.apps.desk.status");
    put(s.app, "ui.shell.shell.settings.main_window.override", "always");
    ASSERT_EQ(s.ask(), "granted");
    ASSERT_TRUE(s.until([&] { return s.front() == "desk"; }));
    s.be.deliver(s.art, TermEvent::mouse_event(TermEvent::Mouse::Move, 60, 18, 0)); // home
    if (mono) {
      for (int i = 0; i < 5; ++i)
        s.draw();
      EXPECT_EQ(s.be.tooltip(), "") << "no canvas drawn, so none under the pointer";
      continue;
    }
    EXPECT_TRUE(s.until([&] { return s.be.tooltip() == "the desk's home"; }))
        << "the tooltip line says: " << s.be.tooltip();
    const std::string text = s.draw();
    EXPECT_NE(last_row(text).find("the desk's home"), std::string::npos) << text;
  }
}

// ---- a picture or a video chosen on the shell's Settings page ----------------------------------
// Joe (2026-12-08): on the real shell's Settings window, a picture or a video pasted into the Main
// window page's field never showed, where a colour and a gradient did. These drive that page as a
// user does (its Shows choice, then the field, committed as Enter or leaving it commits it), and
// check the picture the main window hands the backend is the file's or the link's.

namespace {

// The Settings window's choices and fields answer with what the test set, once; every picture
// published to it is kept, so the one the main window draws can be checked.
struct SettingsBackend : RecordingBackend {
  std::map<std::string, int> picking;        // a choice's label -> the option picked
  std::map<std::string, std::string> typing; // a field's label -> the text committed in it
  std::map<std::string, cvc::image> images;  // published pictures, by name

  template <class V> static bool take(std::map<std::string, V> &m, const char *label, V &out) {
    for (auto it = m.begin(); it != m.end(); ++it)
      if (std::string(label).rfind(it->first, 0) == 0) {
        out = it->second;
        m.erase(it);
        return true;
      }
    return false;
  }
  IndexEdit radio(const char *label, int current, const std::vector<std::string> &, bool) override {
    choices.emplace_back(label);
    IndexEdit e;
    e.index = current;
    if (take(picking, label, e.index))
      e.changed = e.committed = true;
    return e;
  }
  IndexEdit combo(const char *label, int current, const std::vector<std::string> &opts) override {
    return radio(label, current, opts, false);
  }
  StringEdit input_text(const char *label, const char *, const std::string &current,
                        bool) override {
    StringEdit e;
    e.value = current;
    if (take(typing, label, e.value))
      e.changed = e.committed = true;
    return e;
  }
  void set_image(const std::string &name, const cvc::image &img) override { images[name] = img; }
  void drop_image(const std::string &name) override { images.erase(name); }

  // The picture this frame's main window draws (empty when it draws none).
  cvc::image drawn_picture() const {
    if (drawn.empty() || drawn[0].image.empty())
      return cvc::image();
    const auto it = images.find(drawn[0].image);
    return it == images.end() ? cvc::image() : it->second;
  }
  // Whether the main window draws a picture whose first pixel is (r, g, b).
  bool draws(int r, int g, int b) const {
    const cvc::image p = drawn_picture();
    if (p.width() <= 0 || p.height() <= 0)
      return false;
    const cvc::image rgba = p.converted(cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
    const unsigned char *d = rgba.data();
    return std::abs(d[0] - r) <= 2 && std::abs(d[1] - g) <= 2 && std::abs(d[2] - b) <= 2;
  }
};

// A picture of one colour, w x h, written as a PNG at `p`.
void write_picture(cvc::app &app, const fs::path &p, int r, int g, int b, int w = 8, int h = 4) {
  fs::create_directories(p.parent_path());
  cvc::image img(w, h, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
  for (int i = 0; i < w * h; ++i) {
    unsigned char *px = img.data() + 4 * i;
    px[0] = static_cast<unsigned char>(r);
    px[1] = static_cast<unsigned char>(g);
    px[2] = static_cast<unsigned char>(b);
    px[3] = 255;
  }
  cvc::write_image(app, img, p.string(), 95);
}

std::string read_bytes(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// A file URI as a browser or a file manager writes one: file:/// and the path with forward
// slashes (file:///C:/Users/... on Windows), spaces and other bytes percent-encoded.
std::string file_uri(const fs::path &p) {
  std::string path = p.generic_string();
  if (path.empty() || path.front() != '/')
    path.insert(path.begin(), '/');
  std::string out = "file://";
  constexpr char hex[] = "0123456789ABCDEF";
  for (unsigned char c : path) {
    if (std::isalnum(c) || std::strchr("/:-._~", c) != nullptr)
      out += static_cast<char>(c);
    else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

// The real shell.ari, its Settings window open, on a SettingsBackend.
// The saved settings (SH16) kept in memory, for a test's two runs.
struct MemoryStore : SettingsStore {
  std::map<std::string, std::string> texts;
  std::optional<std::string> read(const std::string &name, std::string *) override {
    const auto it = texts.find(name);
    if (it == texts.end())
      return std::nullopt;
    return it->second;
  }
  bool write(const std::string &name, const std::string &text, std::string *) override {
    texts[name] = text;
    return true;
  }
  std::string where(const std::string &name) const override { return "memory:" + name; }
};

struct RealShell {
  TempPath dir;
  cvc::app app;
  AppRuntime art{app, "ui.shell"};
  SettingsBackend be;
  std::string skip; // why it could not start, or ""

  // `racer`: a catalog application's document, opened at the start (--open racer); `racer_entry`:
  // more of its catalog entry's fields, as JSON after a comma (its own network, as bin/nicotina
  // gives nicotina one).
  explicit RealShell(const std::string &name, const NetHostConfig *net = nullptr,
                     std::shared_ptr<SettingsStore> store = nullptr,
                     const std::string &racer = std::string(),
                     const std::string &racer_entry = std::string())
      : dir(name) {
    const fs::path root =
        fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
    const fs::path shell = root / "src" / "cvc" / "ariadne" / "components" / "shell.ari";
    if (!fs::exists(shell)) {
      skip = "sources not found at " + shell.string();
      return;
    }
    fs::create_directories(dir);
    const fs::path catalog = write_doc(
        dir, "apps.json",
        racer.empty() ? R"({"demos": []})"
                      : R"({"demos": [{"slug": "racer", "title": "Racer", "desc": "drives", )"
                        R"("doc": "racer.ari")" +
                            racer_entry + "}]}");
    std::vector<std::string> args{"--catalog", catalog.string()};
    if (!racer.empty()) {
      write_doc(dir, "racer.ari", racer);
      args.insert(args.end(), {"--open", "racer"});
    }
    art.add_component_path((root / "src" / "cvc" / "ariadne").string());
    if (net)
      EXPECT_EQ(art.enable_net(*net), "");
    if (store)
      art.set_settings_store(store);
    art.set_backend(be);
    art.set_document_args(args, "arigl --shell", true);
    for (const std::string &w : art.load(shell.string()))
      ADD_FAILURE() << "load warning: " << w;
    put(app, "ui.shell.tree.settings.open", "1");
  }
  Runtime &rt() { return art.runtime(); }
  std::string leaf(const std::string &l) {
    return peek(app, "ui.shell.shell.settings.main_window." + l);
  }
  std::string mirror(const std::string &l) {
    return peek(app, "ui.shell.ariadne.main_window." + l);
  }
  // What the page's Shows choice offers, in order (shell.ari's values:).
  static int option(const std::string &show) {
    const char *values[] = {"scene", "image", "video", "color", "gradient"};
    for (int i = 0; i < 5; ++i)
      if (show == values[i])
        return i;
    return -1;
  }
  // Pick `show` in the Shows choice, then commit `text` in the field labelled `field`, as a user
  // does: a frame for each, and the leaves are the page's to write.
  void choose(const std::string &show, const std::string &field, const std::string &text) {
    be.picking["Shows"] = option(show);
    rt().render();
    rt().drain();
    be.typing[field] = text;
    rt().render();
    rt().drain();
  }
  // Frames until the picture or the video is mirrored as failed.
  bool until_failed() {
    return pump_until(rt(), [&] { return mirror("status") == "failed"; }, 4000);
  }
  // The Settings page says the picture (or the video) could not be shown, and why: its .error.
  bool says_why() {
    rt().render();
    const std::string why = mirror("error");
    for (const std::string &t : be.texts)
      if (!why.empty() && t.find("could not be shown") != std::string::npos &&
          t.find(why) != std::string::npos)
        return true;
    return false;
  }
  // Frames until the main window draws a picture of (r, g, b): "" or what it showed instead.
  std::string until_drawn(int r, int g, int b, int budget_ms = 4000) {
    if (pump_until(rt(), [&] { return be.draws(r, g, b); }, budget_ms))
      return std::string();
    return "show=" + leaf("show") + " src='" + leaf("image.src") + leaf("video.src") +
           "' shows=" + mirror("shows") + " status=" + mirror("status") +
           " error=" + mirror("error") +
           " handed=" + (be.drawn.empty() ? std::string("nothing") : "'" + be.drawn[0].image + "'");
  }
};

// A player that reads its source as cvcMedia's FFmpeg player does (fetch_bytes, as the widget's
// principal), and shows one blue frame once the bytes are `want`; otherwise it fails, saying why.
class FetchingPlayer : public media::Player {
public:
  FetchingPlayer(media::PlayerSource src, std::string want)
      : src_(std::move(src)), want_(std::move(want)) {}
  void play() override {
    if (state_ != media::PlayerState::Failed)
      state_ = media::PlayerState::Playing;
  }
  void pause() override {
    if (state_ != media::PlayerState::Failed)
      state_ = media::PlayerState::Paused;
  }
  void seek(double) override {}
  void set_muted(bool) override {}
  media::PlayerState state() const override {
    fetch();
    return state_;
  }
  double position() const override { return 0.0; }
  double duration() const override { return 1.0; }
  std::string error() const override { return error_; }
  bool frame(cvc::image &out, long &gen) override {
    fetch();
    if (state_ == media::PlayerState::Failed || gen >= 1)
      return false;
    out = cvc::image(8, 4, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
    for (int i = 0; i < 8 * 4; ++i) {
      unsigned char *px = out.data() + 4 * i;
      px[0] = 20;
      px[1] = 40;
      px[2] = 230;
      px[3] = 255;
    }
    gen = 1;
    return true;
  }

private:
  void fetch() const {
    if (fetched_)
      return;
    fetched_ = true;
    const media::FetchResult r =
        media::fetch_bytes(*src_.app, src_.uri, src_.auth, src_.base, src_.scope, src_.user_link);
    if (!r.ok || r.bytes != want_) {
      state_ = media::PlayerState::Failed;
      error_ = r.ok ? "not the video's bytes" : r.error;
    }
  }
  media::PlayerSource src_;
  std::string want_;
  mutable bool fetched_ = false;
  mutable media::PlayerState state_ = media::PlayerState::Ready;
  mutable std::string error_;
};

} // namespace

// A local picture, whichever way its place is pasted: a file URI as a browser or a file manager
// writes it (file:///C:/... on Windows, a space as %20), the bare path, the path in quotes as
// Windows' Copy as path gives it, and a path with spaces or a line break around it.
TEST(MainWindowSettings, APictureFromAFileIsDrawnHoweverItsPlaceIsPasted) {
  RealShell s("ariadne_main_window_settings_file");
  if (!s.skip.empty())
    GTEST_SKIP() << s.skip;
  const fs::path pics = fs::path(s.dir) / "My Pictures";
  struct Case {
    const char *how;
    std::string text;
    int red;
  };
  std::vector<Case> cases;
  int red = 100;
  for (const char *how : {"a file URI", "the bare path", "the path in quotes",
                          "the path with spaces and a line break around it"}) {
    const fs::path p = pics / ("wall" + std::to_string(red) + ".png");
    write_picture(s.app, p, red, 40, 40);
    const std::string native = p.string();
    const std::string h = how;
    cases.push_back({how,
                     h == "a file URI"           ? file_uri(p)
                     : h == "the bare path"      ? native
                     : h == "the path in quotes" ? "\"" + native + "\""
                                                 : "  " + native + "\n",
                     red});
    red += 20;
  }
  for (const Case &c : cases) {
    s.choose("image", "Picture", c.text);
    ASSERT_EQ(s.leaf("show"), "image") << "the radio writes the leaf";
    ASSERT_EQ(s.leaf("image.src"), c.text) << "the field writes the leaf as it was typed";
    EXPECT_EQ(s.until_drawn(c.red, 40, 40), "") << c.how << ": " << c.text;
    EXPECT_EQ(s.mirror("shows"), "image");
  }
}

// Two pictures of their own colours, served from two origins: `here` on the host's allowlist,
// `elsewhere` not on it (as arigl-web's page on the sublevels hub, whose --net-policy lists only
// the hub's own site, and a picture from anywhere else on the web).
struct TwoSites {
  std::string near_png, far_png;
  cvc_test::LocalHttpServer here, elsewhere;
  explicit TwoSites(const std::string &name)
      : here([this](const cvc_test::LocalHttpServer::Request &req)
                 -> cvc_test::LocalHttpServer::Reply {
          if (req.target == "/wall.png")
            return {200, {"Content-Type: image/png"}, near_png};
          return {404, {}, "missing"};
        }),
        elsewhere([this](const cvc_test::LocalHttpServer::Request &req)
                      -> cvc_test::LocalHttpServer::Reply {
          if (req.target.rfind("/far", 0) == 0)
            return {200, {"Content-Type: image/png"}, far_png};
          return {404, {}, "missing"};
        }) {
    const TempPath scratch(name);
    cvc::app tmp;
    write_picture(tmp, fs::path(scratch) / "near.png", 30, 160, 60);
    write_picture(tmp, fs::path(scratch) / "far.png", 200, 90, 10);
    near_png = read_bytes(fs::path(scratch) / "near.png");
    far_png = read_bytes(fs::path(scratch) / "far.png");
  }
  NetHostConfig allow_here() const {
    NetHostConfig net;
    net.enabled = true;
    net.allow = {here.origin()};
    return net;
  }
};

// A picture from a link the user types: drawn, as an address bar loads what is typed into it, even
// from an origin the host's allowlist does not name, with no credential. A link that does not load
// shows the colour, and the page says why.
TEST(MainWindowSettings, APictureFromALinkTheUserTypesIsDrawnPastTheAllowlist) {
  TwoSites sites("ariadne_main_window_settings_link_pic");
  ASSERT_FALSE(sites.near_png.empty());
  const NetHostConfig net = sites.allow_here();
  RealShell s("ariadne_main_window_settings_link", &net);
  if (!s.skip.empty())
    GTEST_SKIP() << s.skip;
  s.choose("image", "Picture", sites.here.url("/wall.png"));
  EXPECT_EQ(s.until_drawn(30, 160, 60), "") << "a link on the allowlist";
  EXPECT_EQ(s.mirror("status"), "ready");
  s.choose("image", "Picture", sites.elsewhere.url("/far.png"));
  EXPECT_EQ(s.until_drawn(200, 90, 10), "") << "a link the allowlist does not name";
  EXPECT_EQ(s.mirror("status"), "ready");

  s.choose("image", "Picture", sites.here.url("/missing.png"));
  ASSERT_TRUE(s.until_failed()) << "status=" << s.mirror("status");
  EXPECT_NE(s.mirror("error").find("404"), std::string::npos) << s.mirror("error");
  EXPECT_TRUE(s.be.drawn_picture().width() <= 0) << "no picture: the colour";
  EXPECT_TRUE(s.says_why()) << "the Settings page says the picture failed, and why";
}

// The host's operator keeps the user's links to its allowlist with a policy line,
// `user-links allowlist`: a link elsewhere is then refused, and the page says why.
TEST(MainWindowSettings, APolicyCanKeepTheUsersLinksToTheAllowlist) {
  TwoSites sites("ariadne_main_window_settings_policy_pic");
  const TempPath scratch("ariadne_main_window_settings_policy_file");
  fs::create_directories(fs::path(scratch));
  const fs::path policy = fs::path(scratch) / "page.policy";
  std::ofstream(policy) << "allow " << sites.here.origin() << "\nuser-links allowlist\n";
  NetHostConfig net;
  net.enabled = true;
  net.policy_files = {policy.string()};
  RealShell s("ariadne_main_window_settings_policy", &net);
  if (!s.skip.empty())
    GTEST_SKIP() << s.skip;
  s.choose("image", "Picture", sites.here.url("/wall.png"));
  EXPECT_EQ(s.until_drawn(30, 160, 60), "") << "a link on the allowlist";
  s.choose("image", "Picture", sites.elsewhere.url("/far.png"));
  ASSERT_TRUE(s.until_failed()) << "status=" << s.mirror("status");
  EXPECT_FALSE(s.mirror("error").empty());
  EXPECT_FALSE(s.be.draws(200, 90, 10));
  EXPECT_TRUE(s.says_why()) << "the Settings page says the picture failed, and why";
}

// Only what the user typed goes past the allowlist: a link a program writes into the leaf keeps to
// it, and so does any other fetch of the shell's; the page says why. The same link typed by the
// user is drawn.
TEST(MainWindowSettings, ALinkTheUserDidNotTypeKeepsToTheAllowlist) {
  TwoSites sites("ariadne_main_window_settings_program_pic");
  const NetHostConfig net = sites.allow_here();
  RealShell s("ariadne_main_window_settings_program", &net);
  if (!s.skip.empty())
    GTEST_SKIP() << s.skip;
  s.choose("image", "Picture", sites.here.url("/wall.png"));
  EXPECT_EQ(s.until_drawn(30, 160, 60), "");
  put(s.app, "ui.shell.shell.settings.main_window.image.src", sites.elsewhere.url("/far.png"));
  ASSERT_TRUE(s.until_failed()) << "status=" << s.mirror("status");
  EXPECT_FALSE(s.be.draws(200, 90, 10)) << "a program's link keeps to the allowlist";
  EXPECT_TRUE(s.says_why());
  EXPECT_FALSE(media::fetch_bytes(s.app, sites.elsewhere.url("/far.png"), "", "", "ui.shell").ok)
      << "the shell's own fetches keep to the allowlist";

  s.choose("image", "Picture", sites.elsewhere.url("/far.png"));
  EXPECT_EQ(s.until_drawn(200, 90, 10), "") << "the same link, typed by the user";
}

// With the network off (arigl or ari without --net), nothing is fetched, typed or not, and the
// page says so.
TEST(MainWindowSettings, WithTheNetworkOffALinkSaysSo) {
  TwoSites sites("ariadne_main_window_settings_off_pic");
  RealShell s("ariadne_main_window_settings_off");
  if (!s.skip.empty())
    GTEST_SKIP() << s.skip;
  s.choose("image", "Picture", sites.elsewhere.url("/far.png"));
  ASSERT_TRUE(s.until_failed()) << "status=" << s.mirror("status");
  EXPECT_NE(s.mirror("error").find("network"), std::string::npos) << s.mirror("error");
  EXPECT_TRUE(s.says_why());
}

// A link the user typed is still theirs in the next run: the saved settings (SH16) bring it back,
// and it is drawn past the allowlist again.
TEST(MainWindowSettings, AUsersLinkKeptForTheNextRunIsStillTheirs) {
  TwoSites sites("ariadne_main_window_settings_kept_pic");
  const NetHostConfig net = sites.allow_here();
  auto store = std::make_shared<MemoryStore>();
  const std::string link = sites.elsewhere.url("/far.png");
  {
    RealShell s("ariadne_main_window_settings_kept1", &net, store);
    if (!s.skip.empty())
      GTEST_SKIP() << s.skip;
    s.choose("image", "Picture", link);
    EXPECT_EQ(s.until_drawn(200, 90, 10), "");
    EXPECT_EQ(s.art.save_settings(), "");
  }
  ASSERT_FALSE(store->texts.empty()) << "the shell saved its settings";
  RealShell s("ariadne_main_window_settings_kept2", &net, store);
  ASSERT_EQ(s.leaf("image.src"), link);
  EXPECT_EQ(s.until_drawn(200, 90, 10), "") << "the next run's main window";
}

// A video, from a file however its place is pasted, and from a link, on the allowlist or not: its
// player reads the source as the shell's principal, and its frame is drawn. A link a program
// writes keeps to the allowlist; it is not drawn, and the page says why.
TEST(MainWindowSettings, AVideoFromAFileOrALinkIsDrawnAndAFailedOneSaysWhy) {
  const TempPath scratch("ariadne_main_window_settings_video_srv");
  const std::string bytes = "not really a video, but the player's own bytes";
  cvc_test::LocalHttpServer srv(
      [&](const cvc_test::LocalHttpServer::Request &req) -> cvc_test::LocalHttpServer::Reply {
        if (req.target == "/sea.mp4")
          return {200, {"Content-Type: video/mp4"}, bytes};
        return {404, {}, "missing"};
      });
  cvc_test::LocalHttpServer elsewhere(
      [&](const cvc_test::LocalHttpServer::Request &) -> cvc_test::LocalHttpServer::Reply {
        return {200, {"Content-Type: video/mp4"}, bytes};
      });
  NetHostConfig net;
  net.enabled = true;
  net.allow = {srv.origin()};
  RealShell s("ariadne_main_window_settings_video", &net);
  if (!s.skip.empty())
    GTEST_SKIP() << s.skip;
  std::vector<std::string> sources;
  media::register_player_factory(s.app, [&](const media::PlayerSource &src) {
    sources.push_back(src.uri);
    return std::make_unique<FetchingPlayer>(src, bytes);
  });
  const fs::path dir = fs::path(s.dir) / "My Videos";
  fs::create_directories(dir);
  int n = 0;
  const auto video = [&] {
    const fs::path p = dir / ("sea" + std::to_string(n++) + ".mp4");
    std::ofstream(p, std::ios::binary) << bytes;
    return p;
  };
  const fs::path a = video(), b = video(), c = video();
  for (const std::string &text : {file_uri(a), b.string(), "\"" + c.string() + "\"",
                                  srv.url("/sea.mp4"), elsewhere.url("/sea.mp4")}) {
    s.choose("video", "Video", text);
    ASSERT_EQ(s.leaf("video.src"), text);
    EXPECT_EQ(s.until_drawn(20, 40, 230), "") << text;
    EXPECT_EQ(s.mirror("shows"), "video");
  }
  EXPECT_GE(sources.size(), 5u);

  put(s.app, "ui.shell.shell.settings.main_window.video.src", elsewhere.url("/far.mp4"));
  ASSERT_TRUE(s.until_failed()) << "status=" << s.mirror("status");
  EXPECT_FALSE(s.mirror("error").empty());
  EXPECT_TRUE(s.says_why()) << "the Settings page says the video failed, and why";
  media::register_player_factory(s.app, nullptr);
}

// On a terminal (ari on FTXUI), the real shell draws a picture from a pasted path in its cells
// (half-blocks), and shows the colour for a video, whose Settings page says so (4.14's table). The
// leaves are written as the page writes them; the page itself in FTXUI is the test above's.
TEST(MainWindowSettings, ATerminalDrawsAPictureFromAPathAndTheColourForAVideo) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const fs::path root = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
  const fs::path shell = root / "src" / "cvc" / "ariadne" / "components" / "shell.ari";
  if (!fs::exists(shell))
    GTEST_SKIP() << "sources not found at " << shell.string();
  const TempPath dir("ariadne_main_window_settings_term");
  fs::create_directories(dir);
  const fs::path catalog = write_doc(dir, "apps.json", R"({"demos": []})");
  cvc::app app;
  const fs::path wall = fs::path(dir) / "My Pictures" / "wall.png";
  write_picture(app, wall, 240, 10, 10);
  AppRuntime art(app, "ui.shell");
  art.add_component_path((root / "src" / "cvc" / "ariadne").string());
  FtxuiBackend::Options o;
  o.palette = FtxuiBackend::Options::Palette::Rgb24;
  FtxuiBackend be(o);
  art.set_backend(be);
  art.set_document_args({"--catalog", catalog.string()}, "ari run shell.ari", true);
  for (const std::string &w : art.load(shell.string()))
    ADD_FAILURE() << "load warning: " << w;
  Runtime &rt = art.runtime();
  put(app, "ui.shell.shell.settings.main_window.show", "image");
  put(app, "ui.shell.shell.settings.main_window.image.fit", "fill");
  put(app, "ui.shell.shell.settings.main_window.image.src", "\"" + wall.string() + "\"");
  std::string ansi;
  ASSERT_TRUE(term_until(be, rt, 60, 16,
                         [&] {
                           ansi = be.render_to_string(rt, 60, 16, /*ansi=*/true);
                           return ansi.find(";2;240;10;10") != std::string::npos;
                         }))
      << "the picture's red in the cells; status="
      << peek(app, "ui.shell.ariadne.main_window.status")
      << " error=" << peek(app, "ui.shell.ariadne.main_window.error");
  EXPECT_EQ(peek(app, "ui.shell.ariadne.main_window.shows"), "image");

  // A video: no video on a terminal, so the colour, and the page says so.
  put(app, "ui.shell.shell.settings.main_window.show", "video");
  put(app, "ui.shell.shell.settings.main_window.video.src", wall.string());
  put(app, "ui.shell.tree.settings.open", "1");
  put(app, "ui.shell.tree.settings.raise", "1");
  be.render_to_string(rt, 120, 90);
  const std::string screen = be.render_to_string(rt, 120, 90);
  EXPECT_EQ(peek(app, "ui.shell.ariadne.main_window.shows"), "color");
  EXPECT_NE(screen.find("This host cannot show that here"), std::string::npos) << screen;
  EXPECT_EQ(peek(app, "ui.shell.ariadne.main_window.status"), "") << "no video is loaded";
}

// SH18b test 12, on the real shell.ari: its Settings window's May change the main window; Racer,
// from the catalog, asks right after its button is pressed; the dialog is answered with a click,
// the picture (a file of Racer's) is drawn in the main window, the page says who set it, and its
// Put back puts the user's look back.
TEST(MainWindowLook, TheRealShellAsksDrawsTheLookAndPutsItBack) {
  RealShell s("ariadne_main_window_look_real", nullptr, nullptr,
              look_racer("(dict \"show\" \"image\" \"image.src\" \"today.png\")"));
  if (!s.skip.empty())
    GTEST_SKIP() << s.skip;
  write_picture(s.app, fs::path(s.dir) / "today.png", 210, 120, 30);
  ASSERT_TRUE(pump_until(s.rt(), [&] {
    return peek(s.app, "ui.shell.shell.apps.racer.status") == "open";
  })) << peek(s.app, "ui.shell.shell.apps.racer.error");
  s.rt().render();
  EXPECT_TRUE(s.be.has(s.be.choices, "May change the main window")) << s.be.dump();
  const std::string before = s.leaf("show");
  put(s.app, "ui.shell.includes.racer.pressed", "");
  s.be.press = "Set as background";
  ASSERT_TRUE(pump_until(s.rt(), [&] {
    return peek(s.app, "ui.shell.includes.racer.pressed") == "asked";
  })) << peek(s.app, "ui.shell.includes.racer.pressed");
  s.rt().render();
  EXPECT_TRUE(s.be.has(s.be.windows, "Racer asks")) << s.be.dump();
  EXPECT_TRUE(says(s.be, "to a picture, a file of Racer's (cover)"));
  s.be.press = "Allow";
  EXPECT_EQ(s.until_drawn(210, 120, 30), "");
  EXPECT_EQ(s.leaf("set_by"), "Racer");
  // Resolved in Racer's directory as the shell found it (canonical), so the long path where TEMP
  // is a short one (C:/Users/RUNNER~1/...).
  EXPECT_EQ(s.leaf("image.src"),
            main_window_source(file_uri(fs::canonical(fs::path(s.dir) / "today.png"))));
  s.rt().render();
  EXPECT_TRUE(says(s.be, "Set by"));
  EXPECT_TRUE(says(s.be, "Racer"));
  s.be.press = "Put back";
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.leaf("set_by").empty(); }));
  EXPECT_EQ(s.leaf("show"), before);
  s.rt().render();
  EXPECT_FALSE(says(s.be, "Set by"));
}

// SH18b test 12, in a terminal (FTXUI) on the real shell.ari: Racer's button is clicked, so the
// dialog asks at once; Allow is clicked, the colour is the main window's; the Settings page says
// who set it, and its Put back is clicked.
TEST(MainWindowLook, TheRealShellAsksAndPutsBackInATerminal) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const fs::path root = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
  const fs::path shell = root / "src" / "cvc" / "ariadne" / "components" / "shell.ari";
  if (!fs::exists(shell))
    GTEST_SKIP() << "sources not found at " << shell.string();
  const TempPath dir("ariadne_main_window_look_term");
  write_doc(dir, "racer.ari", look_racer());
  const fs::path catalog = write_doc(
      dir, "apps.json",
      R"({"demos": [{"slug": "racer", "title": "Racer", "desc": "drives", "doc": "racer.ari"}]})");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  art.add_component_path((root / "src" / "cvc" / "ariadne").string());
  FtxuiBackend be;
  art.set_backend(be);
  art.set_document_args({"--catalog", catalog.string(), "--open", "racer"}, "ari run shell.ari",
                        true);
  for (const std::string &w : art.load(shell.string()))
    ADD_FAILURE() << "load warning: " << w;
  Runtime &rt = art.runtime();
  constexpr int kW = 120, kH = 60;
  std::string screen;
  // Left-click the first cell of `needle` on the screen last drawn.
  const auto click = [&](const std::string &needle) {
    std::size_t start = 0;
    for (int row = 0; start < screen.size(); ++row) {
      const std::size_t nl = screen.find('\n', start);
      const std::string line = screen.substr(start, nl == std::string::npos ? nl : nl - start);
      if (const std::size_t at = line.find(needle); at != std::string::npos) {
        int col = 0;
        for (std::size_t i = 0; i < at; ++i)
          col += (static_cast<unsigned char>(line[i]) & 0xC0) != 0x80;
        be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Press, col, row));
        be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Release, col, row));
        return true;
      }
      if (nl == std::string::npos)
        break;
      start = nl + 1;
    }
    return false;
  };
  const auto until_shows = [&](const std::string &text) {
    return term_until(be, rt, kW, kH, [&] {
      screen = be.render_to_string(rt, kW, kH);
      return screen.find(text) != std::string::npos;
    });
  };
  ASSERT_TRUE(term_until(be, rt, kW, kH, [&] {
    return peek(app, "ui.shell.shell.apps.racer.status") == "open";
  })) << peek(app, "ui.shell.shell.apps.racer.error");
  ASSERT_TRUE(until_shows("Set as background")) << screen;
  ASSERT_TRUE(click("Set as background"));
  ASSERT_TRUE(until_shows("Racer asks to change the picture behind your windows")) << screen;
  EXPECT_NE(screen.find("to a colour"), std::string::npos) << screen;
  EXPECT_EQ(peek(app, "ui.shell.includes.racer.pressed"), "asked");
  ASSERT_TRUE(click("Allow")) << screen;
  ASSERT_TRUE(term_until(be, rt, kW, kH, [&] {
    return peek(app, "ui.shell.shell.settings.main_window.color") == "1,0,0";
  }));
  EXPECT_EQ(peek(app, "ui.shell.shell.settings.main_window.set_by"), "Racer");
  EXPECT_EQ(peek(app, "ui.shell.shell.settings.main_window.show"), "color");
  put(app, "ui.shell.tree.settings.open", "1");
  put(app, "ui.shell.tree.settings.raise", "1");
  put(app, "ui.shell.tree.settings.maximized", "1");
  ASSERT_TRUE(until_shows("Put back")) << screen;
  EXPECT_NE(screen.find("Set by"), std::string::npos) << screen;
  ASSERT_TRUE(click("Put back"));
  ASSERT_TRUE(term_until(be, rt, kW, kH, [&] {
    return peek(app, "ui.shell.shell.settings.main_window.set_by").empty();
  }));
  EXPECT_NE(peek(app, "ui.shell.shell.settings.main_window.show"), "color") << "the look before";
  screen = be.render_to_string(rt, kW, kH);
  EXPECT_EQ(screen.find("Put back"), std::string::npos) << screen;
}

// ARIADNE_SHELL.md 4.14 the Settings window's choices are combo boxes, a line each. On the real
// shell.ari, at the size its window opens at, in `ari`'s own windows and in the ones tvision
// frames, with the keyboard alone: Tab reaches each one, every option it can show fits on its line,
// its list shows all its options wherever the page is scrolled to, and Down and Enter pick one.
namespace {
struct SettingsChoice {
  const char *label;
  const char *key;                                            // under the shell's prefix
  std::vector<std::pair<const char *, const char *>> options; // as shown -> as stored
};
const std::vector<SettingsChoice> kSettingsChoices = {
    {"Mode",
     "shell.appearance.mode",
     {{"Dark", "dark"}, {"Light", "light"}, {"Follow the system", "system"}}},
    {"Shows",
     "shell.settings.main_window.show",
     {{"A 3D scene", "scene"},
      {"A picture", "image"},
      {"A video", "video"},
      {"A colour", "color"},
      {"A gradient", "gradient"}}},
    {"May take over the main window",
     "shell.settings.main_window.override",
     {{"Never", "never"}, {"Ask me", "ask"}, {"Always", "always"}}},
    {"May change the main window",
     "shell.settings.main_window.change",
     {{"Never", "never"}, {"Ask me", "ask"}, {"Always", "always"}}},
    {"Open",
     "shell.settings.opening.open",
     {{"Any file or link", "any"}, {"Only catalog applications", "catalog"}}},
    {"Own process",
     "shell.settings.processes.own",
     {{"Where this computer can isolate it", "confined"}, {"Always", "1"}, {"Never", "0"}}},
    // Last: the theme's colours change how the focus is drawn.
    {"In a terminal",
     "shell.appearance.terminal",
     {{"Use the terminal's colours", "own"}, {"Use the theme's colours", "theme"}}},
};

// The real shell with its Settings window open, in a 100 x 45 terminal.
struct SettingsTerminal {
  explicit SettingsTerminal(bool hosted_) : hosted(hosted_), be(options(hosted_)) {}
  static FtxuiBackend::Options options(bool hosted) {
    FtxuiBackend::Options o;
    o.hosted = hosted;
    return o;
  }
  // Draw a frame: `text` what the window shows, `marked` the same with an ESC wherever the
  // colours or the attributes change (the focus).
  void draw() {
    marked = be.render_to_string(rt(), 100, 45, /*ansi=*/true);
    if (hosted) {
      marked.clear();
      for (const FtxuiBackend::HostedWindow &w : be.hosted_windows())
        if (w.title == "Settings")
          id = w.id;
      for (const std::vector<TermCell> &row : be.render_window(id, 58, 34)) {
        bool inverted = false;
        for (const TermCell &c : row) {
          if (c.inverted != inverted)
            marked += "\x1b[m";
          inverted = c.inverted;
          marked += c.ch;
        }
        marked += "\n";
      }
    }
    text.clear();
    for (std::size_t i = 0; i < marked.size(); ++i)
      if (marked[i] != '\x1b')
        text += marked[i];
      else
        while (i < marked.size() && !std::isalpha(static_cast<unsigned char>(marked[i])))
          ++i;
  }
  void key(const char *name) {
    const TermEvent e = TermEvent::key_event(name);
    hosted ? be.feed_window(rt(), id, e) : be.feed(rt(), e);
    rt().drain();
    draw();
  }
  bool shows(const std::string &s) const { return text.find(s) != std::string::npos; }
  Runtime &rt() { return art.runtime(); }

  bool hosted;
  cvc::app app;
  AppRuntime art{app, "ui.shell"};
  FtxuiBackend be;
  std::string id, marked, text;
};

void pick_every_setting_with_the_keyboard(bool hosted) {
  const fs::path root = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
  const fs::path shell = root / "src" / "cvc" / "ariadne" / "components" / "shell.ari";
  if (!fs::exists(shell))
    GTEST_SKIP() << "sources not found at " << shell.string();
  const TempPath dir(hosted ? "ariadne_settings_hosted" : "ariadne_settings_terminal");
  const fs::path catalog = write_doc(dir, "apps.json", R"({"demos": []})");
  SettingsTerminal t(hosted);
  t.art.add_component_path((root / "src" / "cvc" / "ariadne").string());
  t.art.set_backend(t.be);
  t.art.set_document_args({"--catalog", catalog.string()}, "ari run shell.ari", true);
  for (const std::string &w : t.art.load(shell.string()))
    ADD_FAILURE() << "load warning: " << w;
  put(t.app, "ui.shell.tree.settings.open", "1");
  put(t.app, "ui.shell.tree.settings.raise", "1");
  ASSERT_TRUE(term_until(t.be, t.rt(), 100, 45, [&] {
    t.draw();
    return t.shows("Mode: < ");
  })) << t.text;
  for (const SettingsChoice &c : kSettingsChoices) {
    SCOPED_TRACE(c.label);
    const std::string key = std::string("ui.shell.") + c.key, line = std::string(c.label) + ": ";
    for (int i = 0; i < 80 && t.marked.find(line + "\x1b") == std::string::npos; ++i)
      t.key("Tab");
    ASSERT_NE(t.marked.find(line + "\x1b"), std::string::npos) << "Tab never reached it\n"
                                                               << t.text;
    const int n = static_cast<int>(c.options.size());
    int at = 0;
    while (at < n && peek(t.app, key) != c.options[at].second)
      ++at;
    ASSERT_LT(at, n) << key << " holds " << peek(t.app, key);
    for (int i = 0; i < n; ++i) { // Right steps through them, back to where it began
      EXPECT_TRUE(t.shows(line + "< " + c.options[at].first + " >")) << t.text;
      t.key("Right");
      at = (at + 1) % n;
      EXPECT_EQ(peek(t.app, key), c.options[at].second);
    }
    t.key("Return"); // its list
    for (const auto &o : c.options)
      EXPECT_TRUE(t.shows("\xE2\x94\x82 " + std::string(o.first) + " ")) << o.first << "\n"
                                                                         << t.text;
    for (int i = at; i < n - 1; ++i)
      t.key("Down");
    t.key("Return");
    EXPECT_EQ(peek(t.app, key), c.options.back().second);
    EXPECT_TRUE(t.shows(line + "< " + c.options.back().first + " >")) << t.text;
  }
}
} // namespace

TEST(SettingsChoices, EachFitsAndIsPickedWithTheKeyboardInATerminal) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  pick_every_setting_with_the_keyboard(/*hosted=*/false);
}

TEST(SettingsChoices, EachFitsAndIsPickedWithTheKeyboardInAWindowTvisionFrames) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  pick_every_setting_with_the_keyboard(/*hosted=*/true);
}

// SH18b 9.2: image.auth and video.auth name a credential, as an image:'s auth: does; anything else
// is warned and none is used.
TEST(MainWindowLeaves, AnAuthIsACredentialsName) {
  cvc::app a;
  put(a, "mw.image.auth", "has space");
  put(a, "mw.video.auth", "txwtf");
  std::vector<std::string> warns;
  const MainWindow mw = read_main_window(a, "mw", {}, &warns);
  EXPECT_EQ(mw.image_auth, "");
  EXPECT_EQ(mw.video_auth, "txwtf");
  ASSERT_EQ(warns.size(), 1u);
  EXPECT_NE(warns[0].find("image.auth"), std::string::npos) << warns[0];
}

// SH18b 9.2: a private file, fetched with the user's own sign-in. Racer (a catalog application, so
// its credentials are the user's) may name credential txwtf only for the origin it holds it for:
// without its token, without the source it goes with, or for a file, it is refused before anyone
// is asked. Granted, the picture is fetched with the bearer token; the dialog says so; without the
// token (signed out) the colour shows and the page says why; an application's source without a
// credential drops the one before.
TEST(MainWindowLook, APrivateFileIsFetchedWithTheUsersSignIn) {
  const std::string token = "the-users-own-token-0123456789";
  std::string png;
  {
    const TempPath scratch("ariadne_main_window_look_auth_png");
    cvc::app tmp;
    write_picture(tmp, fs::path(scratch) / "p.png", 40, 90, 220);
    png = read_bytes(fs::path(scratch) / "p.png");
  }
  std::mutex m;
  std::vector<std::string> bearers;
  cvc_test::LocalHttpServer srv(
      [&](const cvc_test::LocalHttpServer::Request &req) -> cvc_test::LocalHttpServer::Reply {
        const std::string auth = req.header("Authorization");
        {
          std::lock_guard<std::mutex> lock(m);
          bearers.push_back(auth);
        }
        if (auth != "Bearer " + token)
          return {401, {}, "sign in"};
        return {200, {"Content-Type: image/png"}, png};
      });
  NetHostConfig net;
  net.enabled = true;
  net.allow = {srv.origin()};
  Shell s("ariadne_main_window_look_auth", look_racer(),
          std::string("    catalog: {bind: shell.catalog}\n") + kLookSlot, &net);
  put(s.app, "ui.shell.shell.catalog", s.racer_uri);
  ASSERT_TRUE(s.open("racer"));
  ASSERT_EQ(peek(s.app, "ui.shell.ariadne.apps.racer.principal"), "local");
  const std::optional<cvc::net::Origin> origin = cvc::net::parse_origin(srv.origin());
  ASSERT_TRUE(origin);
  const std::optional<NetAccess> access = net_host_access(s.app, "ui.shell.includes.racer");
  ASSERT_TRUE(access && access->credentials);
  access->credentials->bind("txwtf", {*origin});
  put(s.app, kLook + "change", "always");
  const std::string pic = srv.origin() + "/private.png";
  const std::string look =
      "(dict \"show\" \"image\" \"image.src\" \"" + pic + "\" \"image.auth\" \"txwtf\")";

  struct Case {
    std::string look, why;
  };
  for (const Case &c : std::vector<Case>{
           {look, "holds no credential 'txwtf' for " + origin->str()},
           {"(dict \"image.auth\" \"txwtf\")", "without the image.src it is for"},
           {"(dict \"show\" \"image\" \"image.src\" \"" + file_uri(s.dir / "a.png") +
                "\" \"image.auth\" \"txwtf\")",
            "is for an http(s) source"},
       }) {
    EXPECT_EQ(set_look(s, c.look), "refused") << c.look;
    s.rt().render();
    EXPECT_NE(warned_in_racer(s).find(c.why), std::string::npos) << c.why << "\n"
                                                                 << warned_in_racer(s);
  }
  EXPECT_EQ(look_leaf(s, "image.auth"), "");

  // Signed in: granted, written, and fetched with the token.
  std::string error;
  ASSERT_TRUE(access->credentials->capture("txwtf", *origin, token, &error)) << error;
  EXPECT_EQ(set_look(s, look), "granted");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return look_leaf(s, "image.auth") == "txwtf"; }));
  ASSERT_TRUE(pump_until(s.rt(), [&] {
    return peek(s.app, "ui.shell.ariadne.main_window.status") == "ready";
  })) << peek(s.app, "ui.shell.ariadne.main_window.error");
  {
    std::lock_guard<std::mutex> lock(m);
    ASSERT_FALSE(bearers.empty());
    EXPECT_EQ(bearers.back(), "Bearer " + token);
  }
  EXPECT_EQ(look_leaf(s, "previous.image.auth"), "") << "the user's look had none";

  // Signed out: nothing is fetched, the colour shows, and the page says why.
  access->credentials->forget("txwtf");
  ASSERT_TRUE(pump_until(
      s.rt(), [&] { return peek(s.app, "ui.shell.ariadne.main_window.status") == "failed"; }));
  EXPECT_NE(peek(s.app, "ui.shell.ariadne.main_window.error").find("needs your sign-in to"),
            std::string::npos)
      << peek(s.app, "ui.shell.ariadne.main_window.error");
  EXPECT_TRUE(s.be.drawn.empty() || s.be.drawn.back().image.empty()) << "the colour shows";

  // The dialog says whose sign-in it uses.
  ASSERT_TRUE(access->credentials->capture("txwtf", *origin, token, &error)) << error;
  put(s.app, kLook + "change", "ask");
  EXPECT_EQ(set_look(s, look), "asked");
  s.be.click = "asks to change the main window";
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.be.has(s.be.windows, "Racer asks"); }));
  EXPECT_TRUE(says(s.be, "using your sign-in to " + origin->host)) << s.be.dump();
  s.be.click.clear();
  s.be.press = "Don't allow";
  ASSERT_TRUE(pump_until(s.rt(), [&] { return peek(s.app, kRacerAnswer) == "denied"; }));
  s.be.press.clear();

  // A source of its own without a credential: the user's sign-in does not go with it.
  put(s.app, kRacerAnswer, "ask");
  put(s.app, kLook + "change", "always");
  EXPECT_EQ(
      set_look(s, "(dict \"show\" \"image\" \"image.src\" \"" + srv.origin() + "/public.png\")"),
      "granted");
  ASSERT_TRUE(pump_until(
      s.rt(), [&] { return look_leaf(s, "image.src") == srv.origin() + "/public.png"; }));
  EXPECT_EQ(look_leaf(s, "image.auth"), "");
}

// ---- SH18b 9.2: a private file is fetched as the application that set it ----

namespace {

// Two sign-ins to one site: the application's own store holds one token, the shell's another.
constexpr char kAppToken[] = "racers-own-token-0123456789";
constexpr char kShellToken[] = "the-shells-token-9876543210";
const std::string kAppVideo = "the video, as Racer's sign-in sees it";

// A site whose files are private and which tells the two sign-ins apart: /private.png is a
// picture of its own colour for each (Racer's (40, 90, 220), the shell's (230, 140, 20)), and
// /private.mp4 its own bytes; anything else is refused. Every Authorization it saw is kept.
struct PrivateSite {
  std::string app_png, shell_png;
  std::mutex m;
  std::vector<std::string> bearers;
  cvc_test::LocalHttpServer srv;
  cvc::net::Origin origin;
  explicit PrivateSite(const std::string &name)
      : srv([this](
                const cvc_test::LocalHttpServer::Request &req) -> cvc_test::LocalHttpServer::Reply {
          const std::string auth = req.header("Authorization");
          {
            std::lock_guard<std::mutex> lock(m);
            bearers.push_back(auth);
          }
          const bool as_app = auth == std::string("Bearer ") + kAppToken;
          if (!as_app && auth != std::string("Bearer ") + kShellToken)
            return {401, {}, "sign in"};
          if (req.target == "/private.png")
            return {200, {"Content-Type: image/png"}, as_app ? app_png : shell_png};
          if (req.target == "/private.mp4")
            return {200,
                    {"Content-Type: video/mp4"},
                    as_app ? kAppVideo : std::string("the video, as the shell's sign-in sees it")};
          return {404, {}, "missing"};
        }),
        origin(*cvc::net::parse_origin(srv.origin())) {
    const TempPath scratch(name);
    cvc::app tmp;
    write_picture(tmp, fs::path(scratch) / "app.png", 40, 90, 220);
    write_picture(tmp, fs::path(scratch) / "shell.png", 230, 140, 20);
    app_png = read_bytes(fs::path(scratch) / "app.png");
    shell_png = read_bytes(fs::path(scratch) / "shell.png");
  }
  bool saw(const char *token) {
    std::lock_guard<std::mutex> lock(m);
    return std::find(bearers.begin(), bearers.end(), std::string("Bearer ") + token) !=
           bearers.end();
  }
};

// What bin/nicotina gives its catalog entry, written in `dir` (which outlives the shells): a
// network policy of its own (the site, credential txwtf bound to it) and a credential store of
// its own, holding Racer's token. Its catalog fields, as RealShell's `racer_entry` takes them.
std::string own_network(const fs::path &dir, const cvc::net::Origin &site) {
  fs::create_directories(dir);
  const fs::path policy = dir / "racer.policy", creds = dir / "racer-credentials.json";
  std::ofstream(policy) << "allow " << site.str() << "\ncredential txwtf " << site.str() << "\n";
  cvc::net::CredentialStore store(creds.generic_string());
  store.bind("txwtf", {site});
  std::string error;
  EXPECT_TRUE(store.capture("txwtf", site, kAppToken, &error)) << error;
  return ", \"net_policy\": \"" + policy.generic_string() + "\", \"credential_store\": \"" +
         creds.generic_string() + "\"";
}
// The shell's own network: the site, credential txwtf bound to it, its store in memory.
NetHostConfig shell_network(const fs::path &dir, const cvc::net::Origin &site) {
  fs::create_directories(dir);
  std::ofstream(dir / "shell.policy")
      << "allow " << site.str() << "\ncredential txwtf " << site.str() << "\n";
  NetHostConfig net;
  net.enabled = true;
  net.policy_files = {(dir / "shell.policy").string()};
  return net;
}
// The shell's own sign-in: what a fetch as the shell's principal sends.
std::string sign_in_the_shell(cvc::app &app, const cvc::net::Origin &site) {
  const std::optional<NetAccess> root = net_host_access(app);
  if (!root || !root->credentials)
    return "the shell has no credential store";
  std::string error;
  if (!root->credentials->capture("txwtf", site, kShellToken, &error))
    return error;
  return std::string();
}
// Frames until Racer, opened from the catalog at the start, is open: "" or how it is instead.
std::string racer_opens(RealShell &s) {
  if (pump_until(s.rt(), [&] { return peek(s.app, "ui.shell.shell.apps.racer.status") == "open"; }))
    return std::string();
  return "status=" + peek(s.app, "ui.shell.shell.apps.racer.status") +
         " error=" + peek(s.app, "ui.shell.shell.apps.racer.error");
}
// (app-set-main-window LOOK) from Racer's own program: its answer.
std::string racer_sets(RealShell &s, const std::string &look) {
  const std::string how = run_in(s.rt(), "ui.shell.includes.racer",
                                 "(state-set \"answer\" (app-set-main-window " + look + "))");
  return how.empty() ? peek(s.app, "ui.shell.includes.racer.answer") : how;
}
// A look of `kind` (image or video) whose source `url` is fetched with credential txwtf.
std::string private_look(const std::string &kind, const std::string &url) {
  return "(dict \"show\" \"" + kind + "\" \"" + kind + ".src\" \"" + url + "\" \"" + kind +
         ".auth\" \"txwtf\")";
}
// The credential store of the principal the look's `kind` is fetched as, where the Runtime
// records it ("" none: the shell's own).
std::string fetched_with(cvc::app &app, const std::string &kind) {
  return scope_principal(app, kLook + kind).credential_store;
}

} // namespace

// SH18b 9.2, nicotina's setup: Racer's catalog entry gives it a network and a credential store
// of its own, as bin/nicotina gives nicotina. The picture it sets, with credential txwtf, is
// fetched with Racer's own token, not the shell's, and the look says whose it is
// (image.fetched_as). Beside it a second shell, its own app, whose look no application set (the
// document's own, or kept from before) with the same credential: fetched with the shell's own
// token, and nothing is recorded for it.
TEST(MainWindowPrincipal, APictureAnApplicationSetIsFetchedWithItsOwnStore) {
  PrivateSite site("ariadne_main_window_principal_site");
  const TempPath files("ariadne_main_window_principal_files");
  const std::string entry = own_network(files, site.origin);
  const NetHostConfig net = shell_network(files, site.origin);
  RealShell a("ariadne_main_window_principal_a", &net, nullptr, look_racer(), entry);
  if (!a.skip.empty())
    GTEST_SKIP() << a.skip;
  RealShell b("ariadne_main_window_principal_b", &net, nullptr, look_racer(), entry);
  for (RealShell *s : {&a, &b}) {
    ASSERT_EQ(sign_in_the_shell(s->app, site.origin), "");
    ASSERT_EQ(racer_opens(*s), "");
  }
  // Racer runs on its own network: its store holds its token for the site, the shell's another.
  const std::optional<NetAccess> racer = net_host_access(a.app, "ui.shell.includes.racer");
  ASSERT_TRUE(racer && racer->credentials);
  EXPECT_EQ(racer->credentials->token_for("txwtf", site.origin).value_or(""), kAppToken);
  EXPECT_EQ(net_host_access(a.app)->credentials->token_for("txwtf", site.origin).value_or(""),
            kShellToken);
  const std::string store = peek(a.app, "ui.shell.shell.apps.racer.credential_store");
  ASSERT_FALSE(store.empty());

  put(a.app, kLook + "change", "always");
  EXPECT_EQ(racer_sets(a, private_look("image", site.srv.url("/private.png"))), "granted");
  EXPECT_EQ(a.until_drawn(40, 90, 220), "") << "fetched with Racer's own token";
  EXPECT_TRUE(site.saw(kAppToken));
  EXPECT_FALSE(site.saw(kShellToken));
  EXPECT_EQ(a.leaf("set_by"), "Racer");
  EXPECT_EQ(a.leaf("image.fetched_as.principal"), "local");
  EXPECT_EQ(a.leaf("image.fetched_as.credential_store"), store);
  EXPECT_EQ(a.leaf("image.fetched_as.net_policy"),
            peek(a.app, "ui.shell.shell.apps.racer.net_policy"));
  EXPECT_EQ(fetched_with(a.app, "image"), store);
  EXPECT_EQ(fetched_with(b.app, "image"), "") << "recorded in its own app only";

  put(b.app, kLook + "show", "image");
  put(b.app, kLook + "image.src", site.srv.url("/private.png"));
  put(b.app, kLook + "image.auth", "txwtf");
  EXPECT_EQ(b.until_drawn(230, 140, 20), "") << "fetched with the shell's own token";
  EXPECT_TRUE(site.saw(kShellToken));
  EXPECT_EQ(b.leaf("image.fetched_as.principal"), "");
  EXPECT_EQ(fetched_with(b.app, "image"), "");
  a.rt().render();
  EXPECT_TRUE(a.be.draws(40, 90, 220)) << "the first still shows Racer's";
}

// SH18b 4 and 9.2: the principal goes with the credential it was set with. Put back clears set_by
// and brings the user's look back without one; a leaf the user changes makes the look theirs
// (set_by goes), but its source and credential are still Racer's, and so is what it is fetched
// as; a later change keeps all of that in previous.*, and Put back brings it back; a source the
// user types goes without the credential and the principal. Nothing is fetched as Racer while the
// look shows no picture of Racer's.
TEST(MainWindowPrincipal, ThePrincipalGoesWithTheCredentialItWasSetWith) {
  PrivateSite site("ariadne_main_window_principal_chain_site");
  const TempPath files("ariadne_main_window_principal_chain_files");
  const std::string entry = own_network(files, site.origin);
  const NetHostConfig net = shell_network(files, site.origin);
  RealShell s("ariadne_main_window_principal_chain", &net, nullptr, look_racer(), entry);
  if (!s.skip.empty())
    GTEST_SKIP() << s.skip;
  ASSERT_EQ(sign_in_the_shell(s.app, site.origin), "");
  ASSERT_EQ(racer_opens(s), "");
  const std::string store = peek(s.app, "ui.shell.shell.apps.racer.credential_store");
  const std::string pic = site.srv.url("/private.png");
  put(s.app, kLook + "change", "always");
  const std::string before = s.leaf("show");

  // Put back: the user's look, with no principal.
  EXPECT_EQ(racer_sets(s, private_look("image", pic)), "granted");
  EXPECT_EQ(s.until_drawn(40, 90, 220), "");
  EXPECT_EQ(s.leaf("previous.image.fetched_as.principal"), "") << "the user's look had none";
  s.be.press = "Put back";
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.leaf("set_by").empty(); }));
  EXPECT_EQ(s.leaf("show"), before);
  EXPECT_EQ(s.leaf("image.auth"), "");
  EXPECT_EQ(s.leaf("image.fetched_as.principal"), "");
  s.rt().render();
  EXPECT_EQ(fetched_with(s.app, "image"), "");

  // The user changes the fit: the look is theirs, its picture still Racer's sign-in's.
  EXPECT_EQ(racer_sets(s, private_look("image", pic)), "granted");
  EXPECT_EQ(s.until_drawn(40, 90, 220), "");
  ASSERT_EQ(s.leaf("set_by"), "Racer");
  s.be.picking["Fit"] = 1; // contain
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.leaf("set_by").empty(); }));
  EXPECT_EQ(s.leaf("image.fit"), "contain");
  EXPECT_EQ(s.leaf("image.auth"), "txwtf");
  EXPECT_EQ(s.leaf("image.fetched_as.credential_store"), store);
  EXPECT_EQ(s.until_drawn(40, 90, 220), "");
  EXPECT_FALSE(site.saw(kShellToken));

  // A later change keeps it in previous.*; a colour fetches nothing; Put back brings it back.
  EXPECT_EQ(racer_sets(s, kRed), "granted");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.leaf("show") == "color"; }));
  EXPECT_EQ(s.leaf("previous.image.auth"), "txwtf");
  EXPECT_EQ(s.leaf("previous.image.fetched_as.credential_store"), store);
  s.rt().render();
  EXPECT_EQ(fetched_with(s.app, "image"), "") << "a colour is fetched as nobody";
  s.be.press = "Put back";
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.leaf("set_by").empty(); }));
  EXPECT_EQ(s.leaf("show"), "image");
  EXPECT_EQ(s.leaf("image.fetched_as.credential_store"), store);
  EXPECT_EQ(s.leaf("previous.image.fetched_as.principal"), "") << "previous.* went";
  EXPECT_EQ(s.until_drawn(40, 90, 220), "");
  EXPECT_EQ(fetched_with(s.app, "image"), store);

  // A source the user types: no credential, no principal.
  s.choose("image", "Picture", site.srv.url("/other.png"));
  EXPECT_EQ(s.leaf("image.src"), site.srv.url("/other.png"));
  EXPECT_EQ(s.leaf("image.auth"), "");
  EXPECT_EQ(s.leaf("image.fetched_as.principal"), "");
  s.rt().render();
  EXPECT_EQ(fetched_with(s.app, "image"), "");
  EXPECT_FALSE(site.saw(kShellToken)) << "the shell's sign-in never went with Racer's file";
}

// SH18b 9.2: a video Racer sets with its credential is played as Racer: the player is handed the
// look's own scope, where Racer's principal is recorded, and reads its bytes with Racer's token.
TEST(MainWindowPrincipal, AVideoAnApplicationSetIsPlayedWithItsOwnStore) {
  PrivateSite site("ariadne_main_window_principal_video_site");
  const TempPath files("ariadne_main_window_principal_video_files");
  const std::string entry = own_network(files, site.origin);
  const NetHostConfig net = shell_network(files, site.origin);
  RealShell s("ariadne_main_window_principal_video", &net, nullptr, look_racer(), entry);
  if (!s.skip.empty())
    GTEST_SKIP() << s.skip;
  ASSERT_EQ(sign_in_the_shell(s.app, site.origin), "");
  ASSERT_EQ(racer_opens(s), "");
  std::vector<std::string> scopes;
  media::register_player_factory(s.app, [&](const media::PlayerSource &src) {
    scopes.push_back(src.scope);
    return std::make_unique<FetchingPlayer>(src, kAppVideo);
  });
  put(s.app, kLook + "change", "always");
  EXPECT_EQ(racer_sets(s, private_look("video", site.srv.url("/private.mp4"))), "granted");
  EXPECT_EQ(s.until_drawn(20, 40, 230), "") << "its bytes read with Racer's own token";
  ASSERT_FALSE(scopes.empty());
  EXPECT_EQ(scopes.back(), kLook + "video");
  EXPECT_EQ(s.leaf("video.fetched_as.credential_store"),
            peek(s.app, "ui.shell.shell.apps.racer.credential_store"));
  EXPECT_EQ(s.leaf("video.muted"), "1");
  EXPECT_TRUE(site.saw(kAppToken));
  EXPECT_FALSE(site.saw(kShellToken));
  media::register_player_factory(s.app, nullptr);
}

// SH18b 4 and 9.2 across runs: the saved settings bring the look back with the principal it is
// fetched as, so the next run (another app) fetches it with Racer's store, though Racer is not
// open (not even in that run's catalog). A principal whose network cannot be had fetches nothing,
// and the page says why.
TEST(MainWindowPrincipal, TheNextRunFetchesItAsTheApplicationWithoutItOpen) {
  PrivateSite site("ariadne_main_window_principal_kept_site");
  const TempPath files("ariadne_main_window_principal_kept_files");
  const std::string entry = own_network(files, site.origin);
  const NetHostConfig net = shell_network(files, site.origin);
  auto kept = std::make_shared<MemoryStore>();
  std::string store;
  {
    RealShell s("ariadne_main_window_principal_kept1", &net, kept, look_racer(), entry);
    if (!s.skip.empty())
      GTEST_SKIP() << s.skip;
    ASSERT_EQ(sign_in_the_shell(s.app, site.origin), "");
    ASSERT_EQ(racer_opens(s), "");
    put(s.app, kLook + "change", "always");
    EXPECT_EQ(racer_sets(s, private_look("image", site.srv.url("/private.png"))), "granted");
    EXPECT_EQ(s.until_drawn(40, 90, 220), "");
    store = s.leaf("image.fetched_as.credential_store");
    EXPECT_EQ(s.art.save_settings(), "");
  }
  ASSERT_FALSE(store.empty());
  RealShell s("ariadne_main_window_principal_kept2", &net, kept);
  ASSERT_EQ(sign_in_the_shell(s.app, site.origin), "");
  ASSERT_EQ(s.leaf("set_by"), "Racer");
  ASSERT_EQ(s.leaf("image.auth"), "txwtf");
  EXPECT_EQ(s.leaf("image.fetched_as.credential_store"), store);
  EXPECT_EQ(s.until_drawn(40, 90, 220), "") << "the next run's, with Racer's store";
  EXPECT_EQ(fetched_with(s.app, "image"), store);
  EXPECT_FALSE(site.saw(kShellToken));

  put(s.app, kLook + "image.fetched_as.net_policy",
      (fs::path(files) / "gone.policy").generic_string());
  ASSERT_TRUE(s.until_failed()) << "status=" << s.mirror("status");
  EXPECT_NE(s.mirror("error").find("could not be had"), std::string::npos) << s.mirror("error");
  EXPECT_TRUE(s.says_why());
  EXPECT_FALSE(site.saw(kShellToken));
}

// ---- docs/roadmap/ARIADNE_SHELL_SH18b.md 8: the hub's media relay ----

namespace {

constexpr char kHubToken[] = "hub-session-7f3a91";

// The page's fetch, as a native test can have it: requests go out through the compiled client,
// and the browser's same-origin rule holds. A reply from an origin other than the page's that
// sends no Access-Control-Allow-Origin fails with no status, as the page's fetch sees it. `async`:
// as in a page without threads, start() answers only when the test calls answer() between frames.
class PageFetch : public cvc::net::HttpClient {
public:
  PageFetch(std::string page_origin, bool async)
      : real_(cvc::net::make_http_client({})), page_(std::move(page_origin)), async_(async) {}
  cvc::net::HttpResponse send(const cvc::net::HttpRequest &req) override {
    {
      std::lock_guard<std::mutex> lock(m_);
      urls_.push_back(req.url);
    }
    cvc::net::HttpResponse r = real_->send(req);
    const std::optional<cvc::net::Origin> o = cvc::net::parse_origin(req.url);
    if (r.ok && o && o->str() != page_ &&
        cvc::net::response_header(r.headers, "Access-Control-Allow-Origin").empty()) {
      cvc::net::HttpResponse refused;
      refused.error = "the browser refused the reply from " + o->str() + " (no CORS headers)";
      return refused;
    }
    return r;
  }
  std::shared_ptr<cvc::net::HttpTransfer> start(const cvc::net::HttpRequest &req,
                                                cvc::net::HttpDone done) override {
    if (!async_) {
      done(send(req));
      return nullptr;
    }
    auto p = std::make_shared<Pending>();
    p->req = req;
    p->done = std::move(done);
    std::lock_guard<std::mutex> lock(m_);
    pending_.push_back(p);
    return p;
  }
  bool starts_async() const override { return async_; }
  bool keeps_same_origin_rule() const override { return true; }
  // Answer the requests started so far, on this thread, as the browser's event loop does.
  void answer() {
    std::vector<std::shared_ptr<Pending>> now;
    {
      std::lock_guard<std::mutex> lock(m_);
      now.swap(pending_);
    }
    for (const std::shared_ptr<Pending> &p : now)
      if (!p->aborted)
        p->done(send(p->req));
  }
  std::vector<std::string> urls() const {
    std::lock_guard<std::mutex> lock(m_);
    return urls_;
  }

private:
  struct Pending : cvc::net::HttpTransfer {
    cvc::net::HttpRequest req;
    cvc::net::HttpDone done;
    bool aborted = false;
    void abort() override { aborted = true; }
  };
  std::unique_ptr<cvc::net::HttpClient> real_;
  std::string page_;
  bool async_;
  mutable std::mutex m_;
  std::vector<std::string> urls_;
  std::vector<std::shared_ptr<Pending>> pending_;
};

// The sublevels hub as cy-pca/sublevels#191 serves it, on the page's own origin: its own picture
// (/wall.png), and the media relay. POST /media/ticket takes {"url": ...} with the TX.WTF session
// as its bearer and answers {"src": "/media/fetch/<ticket>", "expires": ...}; GET
// /media/fetch/<ticket>, with no header, streams what the link holds (`files`, by link, standing
// in for the hub's own fetch). Refusals are FastAPI's {"detail": ...}.
struct FakeHub {
  struct Seen {
    std::string method, target, authorization, body;
  };
  mutable std::mutex m;
  std::vector<Seen> seen;
  std::map<std::string, std::string> files;   // a link -> the bytes the relay brings back
  std::map<std::string, std::string> tickets; // a ticket -> its link
  std::string wall_png;
  std::string answer_src; // the src a ticket answers, when not the usual
  cvc_test::LocalHttpServer server;

  FakeHub()
      : server([this](const cvc_test::LocalHttpServer::Request &req)
                   -> cvc_test::LocalHttpServer::Reply { return handle(req); }) {}
  cvc_test::LocalHttpServer::Reply handle(const cvc_test::LocalHttpServer::Request &req) {
    std::lock_guard<std::mutex> lock(m);
    seen.push_back({req.method, req.target, req.header("Authorization"), req.body});
    const std::vector<std::string> json = {"Content-Type: application/json"};
    if (req.method == "POST" && req.target == "/media/ticket") {
      if (req.header("Authorization") != std::string("Bearer ") + kHubToken)
        return {401, json, R"({"detail":"sign in to show pictures from other sites"})"};
      std::string body = req.body, link;
      if (!cvc::net::take_json_string(body, "url", link))
        return {400, json, R"({"detail":"the body is {\"url\": \"<the link>\"}"})"};
      if (link.find("page.html") != std::string::npos)
        return {415, json, R"({"detail":"not a picture or a video: it is text/html"})"};
      const std::string id = "t" + std::to_string(tickets.size() + 1) + ".sig";
      tickets[id] = link;
      const std::string src = answer_src.empty() ? "/media/fetch/" + id : answer_src;
      return {200, json, R"({"src":")" + src + R"(","expires":1999999999})"};
    }
    if (req.method == "GET" && req.target.rfind("/media/fetch/", 0) == 0) {
      const auto t = tickets.find(req.target.substr(std::strlen("/media/fetch/")));
      if (t == tickets.end())
        return {410, json, R"({"detail":"the ticket expired: ask for a new one"})"};
      const auto f = files.find(t->second);
      if (f == files.end())
        return {502, json, R"({"detail":"the site did not answer"})"};
      return {200, {"Content-Type: image/png", "X-Content-Type-Options: nosniff"}, f->second};
    }
    if (req.target == "/wall.png")
      return {200, {"Content-Type: image/png"}, wall_png};
    return {404, {}, "missing"};
  }
  std::vector<Seen> asked(const std::string &method, const std::string &prefix) const {
    std::lock_guard<std::mutex> lock(m);
    std::vector<Seen> out;
    for (const Seen &s : seen)
      if (s.method == method && s.target.rfind(prefix, 0) == 0)
        out.push_back(s);
    return out;
  }
  std::size_t ticket_requests() const { return asked("POST", "/media/ticket").size(); }
};

// A hub, and a site elsewhere: /away.png without CORS headers, /cors.png with them, /away.mp4, and
// /page.html, which the hub's relay refuses. The policy file a sublevels page would have: the
// hub's origin allowed, credential txwtf bound to it, and the relay named.
struct RelaySites {
  TempPath scratch;
  FakeHub hub;
  std::string far_png, cors_png;
  const std::string far_mp4 = "the far site's video, as the relay streams it";
  mutable std::mutex m;
  std::vector<std::string> far_seen;
  cvc_test::LocalHttpServer away;

  explicit RelaySites(const std::string &name)
      : scratch(name), away([this](const cvc_test::LocalHttpServer::Request &req)
                                -> cvc_test::LocalHttpServer::Reply {
          {
            std::lock_guard<std::mutex> lock(m);
            far_seen.push_back(req.target);
          }
          if (req.target == "/away.png")
            return {200, {"Content-Type: image/png"}, far_png};
          if (req.target == "/cors.png")
            return {200, {"Content-Type: image/png", "Access-Control-Allow-Origin: *"}, cors_png};
          if (req.target == "/away.mp4")
            return {200, {"Content-Type: video/mp4"}, far_mp4};
          if (req.target == "/page.html")
            return {200, {"Content-Type: text/html"}, "<p>not a picture</p>"};
          return {404, {}, "missing"};
        }) {
    fs::create_directories(fs::path(scratch));
    cvc::app tmp;
    write_picture(tmp, fs::path(scratch) / "wall.png", 30, 160, 60);
    write_picture(tmp, fs::path(scratch) / "away.png", 200, 90, 10);
    write_picture(tmp, fs::path(scratch) / "cors.png", 90, 30, 200);
    hub.wall_png = read_bytes(fs::path(scratch) / "wall.png");
    far_png = read_bytes(fs::path(scratch) / "away.png");
    cors_png = read_bytes(fs::path(scratch) / "cors.png");
    hub.files[away.url("/away.png")] = far_png;
    hub.files[away.url("/away.mp4")] = far_mp4;
  }
  NetHostConfig net(const std::string &extra = std::string()) const {
    const fs::path policy = fs::path(scratch) / "app.policy";
    std::ofstream(policy) << "allow " << hub.server.origin() << "\ncredential txwtf "
                          << hub.server.origin() << "\nmedia-relay " << hub.server.origin()
                          << "/media/ txwtf\n"
                          << extra;
    NetHostConfig cfg;
    cfg.enabled = true;
    cfg.policy_files = {policy.string()};
    return cfg;
  }
  std::size_t far_requests() const {
    std::lock_guard<std::mutex> lock(m);
    return far_seen.size();
  }
};

// The page signed in to TX.WTF: its session held as credential txwtf, for the hub.
void sign_in(cvc::app &app) {
  const std::optional<NetAccess> a = net_host_access(app);
  ASSERT_TRUE(a && a->credentials);
  std::string why;
  ASSERT_TRUE(a->credentials->provide("txwtf", kHubToken, &why)) << why;
}

// The page's fetch for `app`, the hub's origin the page's own.
PageFetch &in_a_browser(cvc::app &app, const RelaySites &sites, bool async = false) {
  auto fetch = std::make_unique<PageFetch>(sites.hub.server.origin(), async);
  PageFetch &f = *fetch;
  cvc::net::set_http_client(app, std::move(fetch));
  return f;
}

} // namespace

// In a browser, a picture from a site that sends no CORS headers comes through the hub: a ticket
// for the link, with the user's TX.WTF session, then the ticket's link on the hub's own origin,
// with no header. The page's own picture is fetched as it is. The leaf keeps what was typed.
TEST(MainWindowRelay, APictureTheBrowserCannotReadComesThroughTheHub) {
  RelaySites sites("ariadne_main_window_relay_pic_sites");
  const NetHostConfig net = sites.net();
  RealShell s("ariadne_main_window_relay_pic", &net);
  if (!s.skip.empty())
    GTEST_SKIP() << s.skip;
  sign_in(s.app);
  in_a_browser(s.app, sites);

  s.choose("image", "Picture", sites.hub.server.url("/wall.png"));
  EXPECT_EQ(s.until_drawn(30, 160, 60), "") << "the page's own picture";
  EXPECT_EQ(sites.hub.ticket_requests(), 0u) << "the page's own origin needs no relay";

  const std::string link = sites.away.url("/away.png");
  s.choose("image", "Picture", link);
  EXPECT_EQ(s.until_drawn(200, 90, 10), "") << "through the hub";
  EXPECT_EQ(s.mirror("status"), "ready");
  EXPECT_EQ(s.leaf("image.src"), link) << "the leaf keeps what was typed";
  EXPECT_EQ(sites.far_requests(), 0u) << "the page never asks the far site itself";
  const std::vector<FakeHub::Seen> tickets = sites.hub.asked("POST", "/media/ticket");
  ASSERT_EQ(tickets.size(), 1u);
  EXPECT_EQ(tickets[0].authorization, std::string("Bearer ") + kHubToken);
  std::string body = tickets[0].body, asked;
  ASSERT_TRUE(cvc::net::take_json_string(body, "url", asked)) << tickets[0].body;
  EXPECT_EQ(asked, link);
  const std::vector<FakeHub::Seen> fetches = sites.hub.asked("GET", "/media/fetch/");
  ASSERT_EQ(fetches.size(), 1u);
  EXPECT_EQ(fetches[0].authorization, "") << "the ticket's link needs no header";
}

// A site the allowlist names but that sends no CORS headers fails with no status in the browser:
// it is tried once more through the hub. One that sends them is read as it is.
TEST(MainWindowRelay, AnAllowedSiteWithoutCorsIsTriedThroughTheHub) {
  RelaySites sites("ariadne_main_window_relay_cors_sites");
  const NetHostConfig net = sites.net("allow " + sites.away.origin() + "\n");
  RealShell s("ariadne_main_window_relay_cors", &net);
  if (!s.skip.empty())
    GTEST_SKIP() << s.skip;
  sign_in(s.app);
  in_a_browser(s.app, sites);

  s.choose("image", "Picture", sites.away.url("/cors.png"));
  EXPECT_EQ(s.until_drawn(90, 30, 200), "") << "CORS headers: read as it is";
  EXPECT_EQ(sites.hub.ticket_requests(), 0u);

  s.choose("image", "Picture", sites.away.url("/away.png"));
  EXPECT_EQ(s.until_drawn(200, 90, 10), "") << "no CORS headers: through the hub";
  EXPECT_EQ(sites.hub.ticket_requests(), 1u);
  EXPECT_EQ(sites.far_requests(), 2u) << "/cors.png, and /away.png's direct try";
}

// A guest (not signed in) reads a site that sends CORS headers as it is; for one that does not,
// the page says to sign in, and the hub is not asked. The hub's refusals reach the page in its
// words: a link it won't fetch (not a picture), its reason with the status.
TEST(MainWindowRelay, TheHubsRefusalIsSaidInItsWords) {
  RelaySites sites("ariadne_main_window_relay_refusal_sites");
  const NetHostConfig net = sites.net();
  RealShell s("ariadne_main_window_relay_refusal", &net);
  if (!s.skip.empty())
    GTEST_SKIP() << s.skip;
  in_a_browser(s.app, sites);

  s.choose("image", "Picture", sites.away.url("/cors.png"));
  EXPECT_EQ(s.until_drawn(90, 30, 200), "") << "a guest, a site with CORS headers";
  s.choose("image", "Picture", sites.away.url("/away.png"));
  ASSERT_TRUE(s.until_failed()) << "status=" << s.mirror("status");
  EXPECT_NE(s.mirror("error").find("sign in"), std::string::npos) << s.mirror("error");
  EXPECT_EQ(sites.hub.ticket_requests(), 0u) << "no session, so nothing to ask the hub with";
  EXPECT_TRUE(s.says_why());

  sign_in(s.app);
  const std::size_t far_before = sites.far_requests();
  s.choose("image", "Picture", sites.away.url("/page.html"));
  ASSERT_TRUE(pump_until(
      s.rt(), [&] { return s.mirror("error").find("not a picture") != std::string::npos; }, 4000))
      << "status=" << s.mirror("status") << " error=" << s.mirror("error");
  EXPECT_NE(s.mirror("error").find("415"), std::string::npos) << s.mirror("error");
  EXPECT_FALSE(s.be.draws(200, 90, 10));

  // An answer whose link is on another origin is not followed.
  {
    std::lock_guard<std::mutex> lock(sites.hub.m);
    sites.hub.answer_src = sites.away.url("/away.png");
  }
  s.choose("image", "Picture", sites.away.url("/away.png") + "?again");
  ASSERT_TRUE(pump_until(
      s.rt(), [&] { return s.mirror("error").find("another origin") != std::string::npos; }, 4000))
      << "status=" << s.mirror("status") << " error=" << s.mirror("error");
  EXPECT_EQ(sites.far_requests(), far_before) << "signed in: the hub is asked, not the site";
}

// Where the relay is not for: natively (no same-origin rule) a link goes straight to its server;
// with `user-links allowlist` the user's links keep to the allowlist, the relay's too; a link a
// program wrote keeps to it. The hub is asked for none of them.
TEST(MainWindowRelay, OnlyAUsersLinkInABrowserGoesThroughTheHub) {
  RelaySites sites("ariadne_main_window_relay_not_sites");
  {
    const NetHostConfig net = sites.net();
    RealShell s("ariadne_main_window_relay_native", &net);
    if (!s.skip.empty())
      GTEST_SKIP() << s.skip;
    sign_in(s.app);
    s.choose("image", "Picture", sites.away.url("/away.png"));
    EXPECT_EQ(s.until_drawn(200, 90, 10), "") << "natively: straight to the far site";
    EXPECT_EQ(sites.far_requests(), 1u);
  }
  {
    const NetHostConfig net = sites.net("user-links allowlist\n");
    RealShell s("ariadne_main_window_relay_allowlist", &net);
    sign_in(s.app);
    in_a_browser(s.app, sites);
    s.choose("image", "Picture", sites.away.url("/away.png"));
    ASSERT_TRUE(s.until_failed()) << "status=" << s.mirror("status");
    EXPECT_NE(s.mirror("error").find("refused"), std::string::npos) << s.mirror("error");
  }
  {
    const NetHostConfig net = sites.net();
    RealShell s("ariadne_main_window_relay_program", &net);
    sign_in(s.app);
    in_a_browser(s.app, sites);
    put(s.app, "ui.shell.shell.settings.main_window.show", "image");
    put(s.app, "ui.shell.shell.settings.main_window.image.src", sites.away.url("/away.png"));
    ASSERT_TRUE(s.until_failed()) << "status=" << s.mirror("status");
    EXPECT_NE(s.mirror("error").find("refused"), std::string::npos) << s.mirror("error");
  }
  EXPECT_EQ(sites.hub.ticket_requests(), 0u);
  EXPECT_EQ(sites.far_requests(), 1u) << "only the native run's";
}

// In a page without threads requests are started, not sent: the ticket and the ticket's link each
// answer later, from the browser's event loop. A picture and a video both come through the hub.
TEST(MainWindowRelay, APageWithoutThreadsStartsTheTicketAndItsLink) {
  RelaySites sites("ariadne_main_window_relay_async_sites");
  const NetHostConfig net = sites.net();
  RealShell s("ariadne_main_window_relay_async", &net);
  if (!s.skip.empty())
    GTEST_SKIP() << s.skip;
  sign_in(s.app);
  std::vector<std::string> sources;
  media::register_player_factory(s.app, [&](const media::PlayerSource &src) {
    sources.push_back(src.uri);
    return std::make_unique<FetchingPlayer>(src, sites.far_mp4);
  });
  PageFetch &page = in_a_browser(s.app, sites, /*async=*/true);

  s.choose("image", "Picture", sites.away.url("/away.png"));
  EXPECT_TRUE(pump_until(s.rt(),
                         [&] {
                           page.answer();
                           return s.be.draws(200, 90, 10);
                         }))
      << "status=" << s.mirror("status") << " error=" << s.mirror("error");

  s.choose("video", "Video", sites.away.url("/away.mp4"));
  EXPECT_TRUE(pump_until(s.rt(),
                         [&] {
                           page.answer();
                           return s.be.draws(20, 40, 230);
                         }))
      << "status=" << s.mirror("status") << " error=" << s.mirror("error");
  ASSERT_FALSE(sources.empty());
  EXPECT_EQ(sources.back().rfind(sites.hub.server.url("/media/fetch/"), 0), 0u)
      << "the player plays the ticket's link: " << sources.back();
  EXPECT_EQ(sites.hub.ticket_requests(), 2u);
  EXPECT_EQ(sites.far_requests(), 0u);
}

// A video the browser can't read plays from the hub's link: the player is given the ticket's link
// on the hub's origin, and reads it with no header. A refused one fails, saying why.
TEST(MainWindowRelay, AVideoTheBrowserCannotReadPlaysFromTheHubsLink) {
  RelaySites sites("ariadne_main_window_relay_video_sites");
  const NetHostConfig net = sites.net();
  RealShell s("ariadne_main_window_relay_video", &net);
  if (!s.skip.empty())
    GTEST_SKIP() << s.skip;
  std::vector<std::string> sources;
  media::register_player_factory(s.app, [&](const media::PlayerSource &src) {
    sources.push_back(src.uri);
    return std::make_unique<FetchingPlayer>(src, sites.far_mp4);
  });
  in_a_browser(s.app, sites);

  s.choose("video", "Video", sites.away.url("/away.mp4"));
  ASSERT_TRUE(s.until_failed()) << "not signed in: status=" << s.mirror("status");
  EXPECT_NE(s.mirror("error").find("sign in"), std::string::npos) << s.mirror("error");
  EXPECT_EQ(sites.hub.ticket_requests(), 0u);
  const std::size_t far_before = sites.far_requests();

  sign_in(s.app);
  {
    std::lock_guard<std::mutex> lock(sites.hub.m);
    sites.hub.files[sites.away.url("/away.mp4") + "?signed-in"] = sites.far_mp4;
  }
  s.choose("video", "Video", sites.away.url("/away.mp4") + "?signed-in");
  EXPECT_EQ(s.until_drawn(20, 40, 230), "");
  ASSERT_FALSE(sources.empty());
  EXPECT_EQ(sources.back().rfind(sites.hub.server.url("/media/fetch/"), 0), 0u) << sources.back();
  const std::vector<FakeHub::Seen> fetches = sites.hub.asked("GET", "/media/fetch/");
  ASSERT_EQ(fetches.size(), 1u);
  EXPECT_EQ(fetches[0].authorization, "");
  EXPECT_EQ(sites.far_requests(), far_before) << "signed in: the hub is asked, not the site";
}

// The host checks the relay when it puts the policy together: its origin allowed, and its
// credential bound there.
TEST(MainWindowRelay, TheHostChecksTheRelaysOriginAndCredential) {
  const TempPath scratch("ariadne_main_window_relay_check");
  fs::create_directories(fs::path(scratch));
  struct Case {
    const char *policy, *expect;
  } cases[] = {
      {"media-relay https://hub.example/media/ txwtf\n", "is on an origin that is not allowed"},
      {"allow https://hub.example\nmedia-relay https://hub.example/media/ txwtf\n",
       "credential txwtf is not bound to https://hub.example"},
      {"allow https://hub.example\nallow https://tx.wtf\ncredential txwtf https://tx.wtf\n"
       "media-relay https://hub.example/media/ txwtf\n",
       "credential txwtf is not bound to https://hub.example"},
      {"allow https://hub.example\ncredential txwtf https://hub.example\n"
       "media-relay https://hub.example/media/ txwtf\n",
       ""},
  };
  int n = 0;
  for (const Case &c : cases) {
    const fs::path policy = fs::path(scratch) / ("p" + std::to_string(n++) + ".policy");
    std::ofstream(policy) << c.policy;
    cvc::app app;
    NetHostConfig cfg;
    cfg.enabled = true;
    cfg.policy_files = {policy.string()};
    const std::string why = enable_net(app, cfg);
    if (*c.expect)
      EXPECT_NE(why.find(c.expect), std::string::npos) << c.policy << "-> " << why;
    else
      EXPECT_EQ(why, "") << c.policy;
  }
}

// ---- the main view's frame rate (ARIADNE_SHELL.md 4.14, the main window's fps leaf) ------------
// Joe (2026-12-26): the shell's display settings have an FPS checkbox, and while it is on the live
// frame rate of the main rendering shows in the top-right corner, in a monospace font. It is
// measured on the host's frame clock (Runtime::set_frame_clock pins it here), drawn by the backend
// over the main window and under every window, takes no input, and is kept across runs with the
// rest of shell.settings.

namespace {

// The meter driven at `hz` for `seconds` after `t`; the time it ends at. `readings` counts the
// frames that read the rate again.
double run_meter(FrameRateMeter &m, double t, double hz, double seconds, int *readings = nullptr) {
  const int n = static_cast<int>(std::lround(seconds * hz));
  for (int i = 1; i <= n; ++i)
    if (m.tick(t + i / hz) && readings)
      ++*readings;
  return t + n / hz;
}

// A RecordingBackend that keeps each frame's frame-rate text, and ticks the checkbox labelled
// `tick` once.
struct RateBackend : RecordingBackend {
  std::vector<std::string> rates; // this frame's draw_frame_rate calls
  std::string tick;
  void begin_frame() override {
    RecordingBackend::begin_frame();
    rates.clear();
  }
  void draw_frame_rate(const std::string &text) override { rates.push_back(text); }
  BoolEdit checkbox(const char *label, bool value) override {
    BoolEdit e = RecordingBackend::checkbox(label, value);
    if (!tick.empty() && tick == label) {
      tick.clear();
      e.changed = e.committed = true;
      e.value = !value;
    }
    return e;
  }
};

// `n` frames drawn back to back at `hz` on the pinned frame clock, after `t`; the time after them.
double frames_at(Runtime &rt, double t, double hz, int n) {
  for (int i = 0; i < n; ++i) {
    t += 1.0 / hz;
    rt.set_frame_clock(t);
    rt.render();
  }
  return t;
}

// The screen's rows, and a row's column at a byte of it (each glyph one cell, as these are).
std::vector<std::string> screen_rows(const std::string &screen) {
  std::vector<std::string> rows;
  std::size_t at = 0;
  while (at <= screen.size()) {
    const std::size_t nl = screen.find('\n', at);
    rows.push_back(screen.substr(at, nl == std::string::npos ? std::string::npos : nl - at));
    if (nl == std::string::npos)
      break;
    at = nl + 1;
  }
  return rows;
}
int column_at(const std::string &row, std::size_t byte) {
  int col = 0;
  for (std::size_t i = 0; i < byte && i < row.size(); ++i)
    col += (static_cast<unsigned char>(row[i]) & 0xC0) != 0x80 ? 1 : 0;
  return col;
}

} // namespace

TEST(MainWindowFrameRate, TheMeterReadsTheFrameClockAFewTimesASecond) {
  FrameRateMeter m;
  EXPECT_FALSE(m.measured());
  EXPECT_EQ(frame_rate_text(m), "   -- fps");
  EXPECT_EQ(frame_rate_value(m), "");
  EXPECT_FALSE(m.tick(10.0)) << "the first frame starts the count";
  int readings = 0;
  double t = run_meter(m, 10.0, 60.0, 2.0, &readings);
  ASSERT_TRUE(m.measured());
  EXPECT_NEAR(m.fps(), 60.0, 1e-6);
  EXPECT_EQ(frame_rate_text(m), " 60.0 fps");
  EXPECT_EQ(frame_rate_value(m), "60.0");
  EXPECT_GE(readings, 7) << "four readings a second";
  EXPECT_LE(readings, 8) << "not one a frame";

  // Down to 30 a second: it follows, smoothed (not there at the first reading), and settles.
  t = run_meter(m, t, 30.0, 0.25);
  EXPECT_LT(m.fps(), 60.0);
  EXPECT_GT(m.fps(), 40.0) << "smoothed: not there at once";
  t = run_meter(m, t, 30.0, 1.0);
  EXPECT_NEAR(m.fps(), 30.0, 3.0) << "most of the way in a second";
  t = run_meter(m, t, 30.0, 5.0);
  EXPECT_EQ(frame_rate_text(m), " 30.0 fps");

  // An uneven clock, frames 1/50 and 1/70 s apart in turn (58.3 a second): steady readings.
  double lo = 1e9, hi = 0.0;
  for (int i = 0; i < 600; ++i) {
    t += i % 2 ? 1.0 / 70.0 : 1.0 / 50.0;
    if (m.tick(t) && i > 300) {
      lo = std::min(lo, m.fps());
      hi = std::max(hi, m.fps());
    }
  }
  EXPECT_NEAR(lo, 58.33, 1.5);
  EXPECT_NEAR(hi, 58.33, 1.5);

  // A frame two seconds late (a stall), right after a reading: read as it is, not smoothed away.
  while (!m.tick(t += 1.0 / 60.0)) {
  }
  ASSERT_TRUE(m.tick(t + 2.0));
  t += 2.0;
  EXPECT_NEAR(m.fps(), 0.5, 1e-9);
  EXPECT_EQ(frame_rate_text(m), "  0.5 fps");

  // A pinned clock that does not move counts nothing; one set back starts afresh.
  EXPECT_FALSE(m.tick(t));
  EXPECT_FALSE(m.tick(t - 5.0));
  EXPECT_FALSE(m.measured());
  t = run_meter(m, t - 5.0, 120.0, 0.5);
  EXPECT_EQ(frame_rate_value(m), "120.0");
  EXPECT_EQ(frame_rate_text(m), "120.0 fps");
}

// The leaf turns it on and off; it reads the frame clock the host pins, measured while it was off
// too; and the mirror is the Runtime's: a document's write to it is put back at the next frame.
TEST(MainWindowFrameRate, TheFpsLeafDrawsTheRateAndMirrorsIt) {
  const TempPath dir("ariadne_main_window_fps");
  const fs::path doc = write_doc(dir, "desk.ari",
                                 "meta: { name: Desk, min_libcvc: \"0.0.0\" }\nmain_window:\n"
                                 "  bind: desk.mw\n  show: color\nroot:\n  - text: hello\n");
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  RateBackend be;
  art.set_backend(be);
  ASSERT_TRUE(art.load(doc.string()).empty());
  Runtime &rt = art.runtime();
  const std::string mirror = "ui.desk.ariadne.main_window.fps";
  double t = frames_at(rt, 100.0, 60.0, 30);
  EXPECT_TRUE(be.rates.empty()) << "off by default";
  EXPECT_EQ(cvc::state::instance(app).findDescendant(mirror), nullptr) << "nothing mirrored";

  put(app, "ui.desk.desk.mw.fps", "1");
  t = frames_at(rt, t, 60.0, 1);
  ASSERT_EQ(be.rates.size(), 1u) << "once a frame";
  EXPECT_EQ(be.rates[0], " 60.0 fps") << "measured while it was off, so read at once";
  EXPECT_EQ(peek(app, mirror), "60.0");
  put(app, mirror, "999");
  t = frames_at(rt, t, 60.0, 1);
  EXPECT_EQ(peek(app, mirror), "60.0") << "a document's write is put back";

  // At 20 frames a second it follows down to 20, never past it.
  for (int i = 0; i < 120; ++i) {
    t = frames_at(rt, t, 20.0, 1);
    ASSERT_EQ(be.rates.size(), 1u);
    const double shown = std::stod(be.rates[0]);
    EXPECT_GE(shown, 19.95);
    EXPECT_LE(shown, 60.05);
  }
  EXPECT_EQ(be.rates[0], " 20.0 fps");
  EXPECT_EQ(peek(app, mirror), "20.0");

  put(app, "ui.desk.desk.mw.fps", "0");
  t = frames_at(rt, t, 20.0, 1);
  EXPECT_TRUE(be.rates.empty()) << "off";
  EXPECT_EQ(peek(app, mirror), "") << "the mirror emptied";
  put(app, "ui.desk.desk.mw.fps", "true"); // as a program writes a bool
  t = frames_at(rt, t, 20.0, 1);
  EXPECT_EQ(be.rates.size(), 1u);
  fs::remove_all(dir);
}

// FTXUI: at the right end of the row below the menu bar; a window over that corner hides it; a
// right-click on it opens the document's own menu over the main view, so the click was the main
// view's. tvision: at the right end of its desktop's top row.
TEST(MainWindowFrameRate, ATerminalDrawsItTopRightUnderTheWindowsAndItTakesNoClicks) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const TempPath dir("ariadne_main_window_fps_term");
  const std::string head = "meta: { name: Desk, min_libcvc: \"0.0.0\" }\nmain_window:\n"
                           "  bind: desk.mw\n  show: color\n  color: \"0.2,0.6,0.3\"\n";
  const fs::path doc = write_doc(dir, "desk.ari", head + R"(menubar:
  - menu: File
    items:
      - { menu_item: Quit, on: (state-set "quit" "1") }
context_menu:
  id: scene
  items:
    - { menu_item: Spawn here, on: (state-set "spawned" "1") }
windows:
  - window: Note
    id: note
    closable: true
    pos: [320, 0]
    size: [160, 64]
    children:
      - text: note text
)");
  cvc::app app;
  AppRuntime art(app, "ui.desk");
  FtxuiBackend be;
  art.set_backend(be);
  ASSERT_TRUE(art.load(doc.string()).empty());
  Runtime &rt = art.runtime();
  put(app, "ui.desk.desk.mw.fps", "1");
  double t = 0.0;
  std::string screen;
  const auto draw = [&](int n) {
    for (int i = 0; i < n; ++i) {
      t += 1.0 / 20.0;
      rt.set_frame_clock(t);
      screen = be.render_to_string(rt, 60, 16);
      art.drain();
    }
    return screen_rows(screen);
  };
  std::vector<std::string> rows = draw(12);
  ASSERT_GE(rows.size(), 2u) << screen;
  EXPECT_EQ(rows[0].find("fps"), std::string::npos) << "not on the menu bar\n" << screen;
  EXPECT_EQ(rows[1].find("fps"), std::string::npos) << "under the window there\n" << screen;
  EXPECT_NE(rows[1].find("Note"), std::string::npos) << screen;

  put(app, "ui.desk.tree.note.open", "0");
  rows = draw(2);
  ASSERT_GE(rows.size(), 2u) << screen;
  const std::size_t at = rows[1].find(" 20.0 fps");
  ASSERT_NE(at, std::string::npos) << screen;
  EXPECT_EQ(column_at(rows[1], at + 9), 60) << "its last cell the screen's last\n" << screen;
  EXPECT_EQ(rows[0].find("fps"), std::string::npos) << screen;

  // A right-click on its digits opens the main view's own menu: it took nothing.
  const int x = column_at(rows[1], at) + 2;
  be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Press, x, 1, 3));
  be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Release, x, 1, 3));
  rows = draw(1);
  int mx = -1, my = -1;
  for (std::size_t r = 0; r < rows.size() && my < 0; ++r)
    if (const std::size_t b = rows[r].find("Spawn here"); b != std::string::npos) {
      mx = column_at(rows[r], b) + 1;
      my = static_cast<int>(r);
    }
  ASSERT_GE(my, 0) << "the document's menu opened\n" << screen;
  be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Press, mx, my));
  be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Release, mx, my));
  ASSERT_TRUE(term_until(be, rt, 60, 16, [&] { return peek(app, "ui.desk.spawned") == "1"; }))
      << screen;

  if (TvisionBackend::available()) {
    cvc::app app2;
    AppRuntime art2(app2, "ui.desk");
    TvisionBackend tv;
    art2.set_backend(tv);
    const fs::path bare = write_doc(dir, "bare.ari", head + "root:\n  - text: hi\n");
    ASSERT_TRUE(art2.load(bare.string()).empty());
    put(app2, "ui.desk.desk.mw.fps", "1");
    for (int i = 1; i <= 12; ++i) {
      art2.runtime().set_frame_clock(i / 20.0);
      tv.render_to_string(art2.runtime(), 40, 10);
    }
    const TermRows desk = tv.render_window("", 40, 10);
    ASSERT_FALSE(desk.empty());
    std::string top;
    for (const TermCell &c : desk[0])
      top += c.ch.empty() ? std::string() : c.ch;
    EXPECT_EQ(top.substr(top.size() - 9), " 20.0 fps") << "the desktop's top row: '" << top << "'";
  }
  fs::remove_all(dir);
}

// The real shell.ari: its Settings window has the FPS checkbox with the main window's options;
// ticking it shows the rate, and the choice is kept across runs (shell.settings is saved:).
TEST(MainWindowFrameRate, TheShellsFpsCheckboxShowsItAndIsKeptAcrossRuns) {
  const fs::path root = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
  const fs::path shell = root / "src" / "cvc" / "ariadne" / "components" / "shell.ari";
  if (!fs::exists(shell))
    GTEST_SKIP() << "sources not found at " << shell.string();
  const TempPath dir("ariadne_main_window_fps_shell");
  const fs::path catalog = write_doc(dir, "apps.json", R"({"demos": []})");
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  const auto run = [&](bool tick, std::vector<std::string> &rates, std::string &box) {
    cvc::app app;
    AppRuntime art(app, "ui.shell");
    art.add_component_path((root / "src" / "cvc" / "ariadne").string());
    RateBackend be;
    art.set_backend(be);
    art.set_settings_store(store);
    art.set_document_args({"--catalog", catalog.string()}, "ari run shell.ari", true);
    for (const std::string &w : art.load(shell.string()))
      ADD_FAILURE() << "load warning: " << w;
    Runtime &rt = art.runtime();
    put(app, "ui.shell.tree.settings.open", "1");
    double t = frames_at(rt, 1.0, 30.0, 3);
    for (const std::string &c : be.checkboxes)
      if (c.rfind("FPS=", 0) == 0)
        box = c;
    if (tick) {
      EXPECT_TRUE(be.rates.empty()) << "off until it is ticked";
      be.tick = "FPS";
      t = frames_at(rt, t, 30.0, 1);
      art.drain();
    }
    t = frames_at(rt, t, 30.0, 12);
    rates = be.rates;
    if (tick)
      EXPECT_EQ(art.save_settings(), "");
  };
  std::vector<std::string> rates;
  std::string box;
  run(true, rates, box);
  EXPECT_EQ(box, "FPS=0") << "in the Settings window, off";
  ASSERT_EQ(rates.size(), 1u) << "ticked, it shows";
  EXPECT_EQ(rates[0], " 30.0 fps");
  rates.clear();
  box.clear();
  run(false, rates, box);
  EXPECT_EQ(box, "FPS=1") << "kept for the next run";
  ASSERT_EQ(rates.size(), 1u) << "and shown from its start";
  EXPECT_EQ(rates[0], " 30.0 fps");
  fs::remove_all(dir);
}
