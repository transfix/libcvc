// Tests for the Ariadne Runtime walk (cvc::ariadne::Runtime) via a recording mock
// Backend — headless, no ImGui/FTXUI. Covers the emit walk, the reconcile boundary,
// the deferred action drain, cvc::state read/seed/commit, bind-path resolution, and
// the §3.0.3b grid dispatch.

#include "local_http_server.h" // localhost origins for the net host tests
#include "local_ws_server.h"   // a localhost WebSocket server for the ws-* verb tests
#include "stub_oidc_provider.h" // a stub OpenID Provider for the sign-in tests
#include "temp_path.h"

#include <algorithm>
#include <atomic> // item 2: the nav-step worker's arrived-count accumulator
#include <boost/any.hpp>
#include <chrono>
#include <clocale> // §10 tf_editor: the inline seed under a decimal-comma LC_NUMERIC
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib> // std::exit: AppLockManager.AutoIsSharedForAThreadedHost's child
#include <ctime>   // §5.22 the tray clock tests: a local time to pin it at
#include <cvc/ariadne/app_runtime.h> // AppRuntime: host menus, the scene between documents
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/bind.h>              // OW7g: read_or, write
#include <cvc/ariadne/data.h>              // data_status: the shell's catalog
#include <cvc/ariadne/doc_coverage.h>      // set_coverage_env: coverage off for a test
#include <cvc/ariadne/holon.h>             // OW7g: a mounted world's holon's tick
#include <cvc/ariadne/loader.h>            // §12 end-to-end load: mount through the real Runtime
#include <cvc/ariadne/net_host.h>          // enable_net: the host's allowlist and credentials
#include <cvc/ariadne/net_intrinsics.h>    // §13.8 async (http-get-async) intrinsic test
#include <cvc/ariadne/principal.h>         // ARIADNE_SHELL.md SH11: what a mount runs as
#include <cvc/ariadne/rich_text.h>         // §5.20 layout_rich_text
#include <cvc/ariadne/scene_world.h>       // OW7g: a mounted world's vehicles, in its holon
#include <cvc/ariadne/stream/stream.h>     // AR-3b: a producer thread's post on a document's stream
#include <cvc/ariadne/stream_intrinsics.h> // Phase-2 PR6 (stream-open/stream-info/stream-close)
#include <cvc/ariadne/uri.h>               // §13.8 (fetch uri): register a custom scheme handler
#include <cvc/ariadne/uri_http_cache.h>    // the app's HTTP cache: the http_cache window's Clear
#include <cvc/ariadne/widget.h>
#include <cvc/ariadne/world_vehicles.h> // OW7g: entity_info
#include <cvc/core/app.h>
#include <cvc/core/async_task.h>    // launch_pool_task generalization test
#include <cvc/core/exec_pool.h>     // Stage 1b: the app's pool, its workers' pumps (AR-1, AR-3)
#include <cvc/core/notify.h>        // §5.24 the notification feed and the tray's bell
#include <cvc/core/scene_clocks.h>  // SH3: a mounted scene's own clock
#include <cvc/core/server_clock.h>  // §5.22 the relay's time in the clock's tooltip
#include <cvc/core/sim_tick.h>      // OW7g: kSimTickQuanta, a tick's quanta
#include <cvc/core/text.h>          // CV9 a terminal's cells, by grapheme cluster
#include <cvc/core/thread_pool.h>   // item 2: full type for app.computePool().parallel_for
#include <cvc/geometry/contour_intrinsics.h> // their providers' kind, in an isolated document
#include <cvc/geometry/contours.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/skeleton.h>
#include <cvc/geometry/skeleton_intrinsics.h>
#include <cvc/geometry/tet_complex.h>
#include <cvc/image/image.h>        // SH10: the icons a menu item draws
#include <cvc/image/image_encode.h> // ... written as PNG files
#include <cvc/net/browser.h>        // OIDC: a fake browser, a browser page
#include <cvc/net/credentials.h>    // the ws-send test's CredentialStore
#include <cvc/net/http_client.h>    // §13.8: swap the transport for a fake in the http-get test
#include <cvc/net/net_policy.h>     // the ws-* verb tests' policy
#include <cvc/net/ws_client.h>      // have_ws_backend()
#include <cvc/physics/backend.h>    // backend_available: the mounted worlds' tests need Jolt
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>      // register_async_fn on app.exec_async_host()
#include <cvc/state/state_exec/async_scheduler.h> // exec_scheduler().post_message end-to-end test
#include <cvc/state/state_exec/builtins.h>        // host-intrinsic seam test: register_fn
#include <cvc/state/state_exec/data_job.h>        // PA-14: call_function from a host body
#include <cvc/state/state_exec/exec_group.h>      // Stage 1b: an isolated document's group
#include <cvc/state/state_exec/heap.h>            // collect_cycles / tracked_objects
#include <cvc/state/state_exec/intrinsics.h>      // intrinsics_context.root_path (pool-task test)
#include <cvc/state/state_exec/lock_manager.h>    // the app lock manager (Locks.*)
#include <cvc/state/state_exec/state_value_codec.h>
#include <cvc/state/state_exec/types.h> // value_t
#include <cvc/tf/model.h>               // §10 tf_editor: the model the widget edits
#include <cvc/tf/overlays.h>            // §10 tf_editor: the layers published beside it
#include <cvc/volume/point_class_intrinsics.h> // their provider's kind, in an isolated document
#include <cvc/volume/segmentation.h>
#include <cvc/volume/segmentation_intrinsics.h>
#include <cvc/volume/volume.h>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional> // §5.10 the loader test walks the tree
#include <gtest/gtest.h>
#include <iostream> // the shipped examples budget test prints its table
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace cvc::ariadne;
using cvc_test::TempFiles;
using cvc_test::TempPath;

namespace {

// Records the backend calls the walk makes, and returns programmable edits.
struct MockBackend : Backend {
  std::vector<std::string> log;
  bool button_click = false;
  BoolEdit checkbox_ret{};
  IntEdit slider_int_ret{};

  void rec(std::string s) { log.push_back(std::move(s)); }
  bool saw(const std::string &s) const { return std::find(log.begin(), log.end(), s) != log.end(); }
  bool saw_prefix(const std::string &p) const {
    for (const std::string &s : log)
      if (s.rfind(p, 0) == 0)
        return true;
    return false;
  }
  int times(const std::string &s) const {
    return static_cast<int>(std::count(log.begin(), log.end(), s));
  }

  bool caps_bitmap = false; // report real pixels (the composed tf_editor then shows a preview)
  Capabilities capabilities() const override {
    Capabilities c;
    c.windows = true;
    c.menubar = true;
    c.bitmap = caps_bitmap;
    return c;
  }
  void begin_frame() override { rec("begin_frame"); }
  void end_frame() override { rec("end_frame"); }
  bool begin_main_menu_bar() override {
    rec("begin_menubar");
    return true;
  }
  void end_main_menu_bar() override { rec("end_menubar"); }
  bool begin_menu(const char *l) override {
    rec(std::string("begin_menu:") + l);
    return true;
  }
  void end_menu() override { rec("end_menu"); }
  bool close_windows = false; // simulate the user clicking a window's close (X) button
  bool begin_window(const char *t, const char *, const Size &, float, bool *p_open) override {
    rec(std::string("begin_window:") + t + (p_open ? "(closable)" : ""));
    if (p_open && close_windows)
      *p_open = false; // the X was clicked -> the core should persist tree.<id>.open = 0
    return true;
  }
  void end_window() override { rec("end_window"); }
  void focus_next_window() override { rec("focus_next_window"); }
  void next_window_resizable(bool r) override {
    if (!r)
      rec("not_resizable"); // only when off: the default leaves the log as it was
  }
  void next_window_drag_anywhere(bool a) override {
    if (a)
      rec("drag_anywhere"); // only when on: the default leaves the log as it was
  }
  std::vector<std::string> grid_ids; // the id the core gave each begin_grid, in walk order
  std::vector<std::vector<Track>> grid_widths; // ... and its columns' tracks
  bool begin_grid(const Layout &L, const char *id) override {
    rec(std::string("begin_grid:cols=") + std::to_string(L.col_widths.size()));
    if (L.fill)
      rec("begin_grid:fill");
    grid_ids.push_back(id ? id : "");
    grid_widths.push_back(L.col_widths);
    return true;
  }
  void grid_next_cell() override { rec("next_cell"); }
  void end_grid() override { rec("end_grid"); }
  void begin_disabled() override { rec("begin_disabled"); }
  void end_disabled() override { rec("end_disabled"); }
  void set_tooltip(const char *t) override { rec(std::string("tooltip:") + (t ? t : "")); }
  void push_id(const char *id) override { rec(std::string("push_id:") + id); }
  void pop_id() override { rec("pop_id"); }
  void text_line(const char *t) override { rec(std::string("text_line:") + t); }
  void text_value(const char *l, const std::string &v) override {
    rec(std::string("text_value:") + l + "=" + v);
  }
  // Colour-capable overrides (the default impls would drop the colour and call the plain leaves —
  // this records the colour so a test can prove the tint reaches the backend).
  float last_text_rgb[3] = {-1.f, -1.f, -1.f};
  void text_line_colored(const char *t, const float rgb[3]) override {
    last_text_rgb[0] = rgb[0];
    last_text_rgb[1] = rgb[1];
    last_text_rgb[2] = rgb[2];
    rec(std::string("text_line_colored:") + t);
  }
  void text_value_colored(const char *l, const std::string &v, const float rgb[3]) override {
    last_text_rgb[0] = rgb[0];
    last_text_rgb[1] = rgb[1];
    last_text_rgb[2] = rgb[2];
    rec(std::string("text_value_colored:") + l + "=" + v);
  }
  void separator() override { rec("separator"); }
  std::string click_button; // a button LABEL that reports a click (besides button_click)
  bool button(const char *l) override {
    rec(std::string("button:") + l);
    return button_click || (!click_button.empty() && click_button == l);
  }
  bool menu_item_action(const char *l) override {
    rec(std::string("menu_action:") + l);
    return false;
  }
  bool item_clicked_flag = false; // §4.6: report the last item as clicked (widget on_click test)
  bool item_clicked() override { return item_clicked_flag; }
  // Kind::Table: each header as "table_header:<label>:<dir>[:s]" (s: it sorts), and a click on the
  // one labelled `click_header`.
  std::string click_header;
  bool table_header(const std::string &l, int dir, bool sortable) override {
    rec("table_header:" + l + ":" + std::to_string(dir) + (sortable ? ":s" : ""));
    return !click_header.empty() && l == click_header;
  }
  bool item_hovered_flag = false; // §4.6: report the last item as hovered (widget on_hover test)
  bool item_hovered() override { return item_hovered_flag; }
  bool item_dragged_flag = false; // §4.6: report the last item as dragged (widget on_drag test)
  bool item_dragged() override { return item_dragged_flag; }
  bool item_drag_started_flag = false; // §4.6: on_drag_start edge
  bool item_drag_started() override { return item_drag_started_flag; }
  bool item_drag_ended_flag = false; // §4.6: on_drag_end edge
  bool item_drag_ended() override { return item_drag_ended_flag; }
  // §4.6 event scope: deliver fixed test coords so a program handler can read (get-attr event "x").
  float ptr_x = 0, ptr_y = 0, ptr_dx = 0, ptr_dy = 0;
  int ptr_button = 0;
  bool item_pointer(float &x, float &y, float &dx, float &dy, int &button) override {
    x = ptr_x;
    y = ptr_y;
    dx = ptr_dx;
    dy = ptr_dy;
    button = ptr_button;
    return true;
  }
  // §11.4 geometry persistence: record the seed the core hands us, and report a programmable
  // "current" geometry / track list back so a test can drive the write-back edge.
  WindowGeom seeded_geom{};
  bool seeded_geom_called = false;
  WindowGeom window_geom_ret{};
  void seed_window_geometry(const WindowGeom &g) override {
    seeded_geom = g;
    seeded_geom_called = true;
    rec("seed_window_geometry");
  }
  WindowGeom window_geometry() const override { return window_geom_ret; }
  int layout_resets = 0;
  void reset_layout() override {
    ++layout_resets;
    rec("reset_layout");
  }
  std::vector<float> seeded_tracks;
  bool seeded_tracks_called = false;
  std::vector<float> grid_tracks_ret;
  void seed_grid_tracks(const std::vector<float> &sizes) override {
    seeded_tracks = sizes;
    seeded_tracks_called = true;
    rec("seed_grid_tracks");
  }
  std::vector<float> grid_tracks() const override { return grid_tracks_ret; }
  std::vector<float> seeded_columns;
  bool seeded_columns_called = false;
  std::vector<float> grid_columns_ret;
  void seed_grid_columns(const std::vector<float> &widths) override {
    seeded_columns = widths;
    seeded_columns_called = true;
    rec("seed_grid_columns");
  }
  std::vector<float> grid_columns() const override { return grid_columns_ret; }
  int grid_fit_rows_ret = -1; // Layout::fill: the rows that fit, as a backend measures them
  int grid_fit_rows() const override { return grid_fit_rows_ret; }
  std::string click_toggle; // simulate the user clicking the menu item with this label
  int click_toggle_skip = 0;                // ... passing over this many items of that label first
  std::map<std::string, bool> toggle_shown; // label -> the tick it was drawn with
  BoolEdit menu_item_toggle(const char *l, bool cur) override {
    rec(std::string("toggle:") + l);
    toggle_shown[l] = cur;
    if (click_toggle == l && click_toggle_skip-- <= 0)
      return {true, true, !cur};
    return {};
  }
  std::map<std::string, BoolEdit> checkbox_by_label; // per-label returns (else checkbox_ret)
  BoolEdit checkbox(const char *l, bool) override {
    rec(std::string("checkbox:") + l);
    const auto it = checkbox_by_label.find(l);
    return it != checkbox_by_label.end() ? it->second : checkbox_ret;
  }
  IntEdit slider_int(const char *l, const char *, int cur, int, int) override {
    rec(std::string("slider_int:") + l + "=" + std::to_string(cur));
    return slider_int_ret;
  }
  std::map<std::string, DoubleEdit> slider_double_ret; // programmable returns, by slider KEY
  DoubleEdit slider_double(const char *l, const char *key, double, double, double,
                           const char *) override {
    rec(std::string("slider_double:") + l);
    const auto it = slider_double_ret.find(key ? key : "");
    return it != slider_double_ret.end() ? it->second : DoubleEdit{};
  }
  IndexEdit combo_ret{}; // programmable return (a select) for the next combo()
  IndexEdit combo(const char *l, int idx, const std::vector<std::string> &) override {
    rec(std::string("combo:") + l + "=" + std::to_string(idx));
    return combo_ret;
  }
  StringEdit string_ret{};     // programmable return for the next input_text()
  std::string last_input_text; // the `current` text the core handed input_text() (read side)
  bool last_input_masked = false; // the `masked` flag the core handed input_text()
  StringEdit input_text(const char *l, const char *, const std::string &current,
                        bool masked) override {
    last_input_text = current;
    last_input_masked = masked;
    rec(std::string("input_text:") + l + "=" + current);
    return string_ret;
  }
  MessageEdit message_ret{};             // programmable return for the next message_input()
  std::string last_message_current;      // the draft the core handed message_input()
  MessageInputOptions last_message_opts; // and the options
  MessageEdit message_input(const char *l, const char *, const std::string &current,
                            const MessageInputOptions &o) override {
    last_message_current = current;
    last_message_opts = o;
    rec(std::string("message_input:") + l + "=" + current);
    return message_ret;
  }
  TextViewEvent text_view_ret{};                  // programmable return for the next text_view()
  std::string last_text_view, last_text_view_key; // the text and key the core handed text_view()
  TextViewOptions last_text_view_opts;
  TextViewEvent text_view(const char *l, const char *key, const std::string &text,
                          const TextViewOptions &o) override {
    last_text_view = text;
    last_text_view_key = key ? key : "";
    last_text_view_opts = o;
    rec(std::string("text_view:") + l);
    return text_view_ret;
  }
  int focus_requests = 0; // focus_next_widget() calls (autofocus:)
  void focus_next_widget() override {
    ++focus_requests;
    rec("focus_next");
  }
  ColorEdit color_ret{};           // programmable return for the next color()
  float last_color[3] = {0, 0, 0}; // the rgb the core handed color() (read side)
  ColorEdit color(const char *l, const float rgb[3]) override {
    last_color[0] = rgb[0];
    last_color[1] = rgb[1];
    last_color[2] = rgb[2];
    rec(std::string("color:") + l);
    return color_ret;
  }
  ColorEdit color_hex(const char *l, const float rgb[3]) override {
    last_color[0] = rgb[0];
    last_color[1] = rgb[1];
    last_color[2] = rgb[2];
    rec(std::string("color_hex:") + l);
    return color_ret;
  }
  bool draw_image_ret =
      false;              // whether the mock "drew" the image (else the core falls back to text)
  std::string last_image; // the image name the core resolved (src or bound key)
  bool draw_image(const char *name, float) override {
    last_image = name ? name : "";
    rec(std::string("image:") + last_image);
    return draw_image_ret;
  }
  CustomEdit custom_ret{}; // programmable return for the escape path
  std::vector<std::string> custom_scopes; // custom_scope() during each custom_widget call
  CustomEdit custom_widget(const char *type, const std::string &current, const Widget &) override {
    rec(std::string("custom_widget:") + type + "=" + current);
    custom_scopes.push_back(custom_scope());
    return custom_ret;
  }
  void set_image(const std::string &name, const cvc::image &) override { rec("set_image:" + name); }
  // §10 tf_editor: a copy of what the core handed the backend (TfEditorInput's pointers do not
  // outlive the call), and a programmable edit. The default {drawn:false} makes the core compose
  // the editor from the leaves above. tf_default: Backend::tf_editor's own (CV8c: the core's
  // editor, on canvas(), which this backend draws as text) answers instead.
  TfEdit tf_ret{};
  bool tf_default = false;
  // Per editor instance (the key the core passes, "<model path>#<id>"): an edit to return in place
  // of tf_ret, and the model each instance was last handed.
  std::map<std::string, TfEdit> tf_ret_by_key;
  std::map<std::string, cvc::tf::model> tf_models;
  int tf_calls = 0;
  std::string last_tf_key;
  TfEditorInput last_tf_in;
  cvc::tf::model last_tf_model;
  cvc::tf::overlays last_tf_overlays;
  TfEdit tf_editor(const char *l, const char *key, const TfEditorInput &in) override {
    ++tf_calls;
    last_tf_key = key ? key : "";
    last_tf_in = in;
    last_tf_in.model = nullptr;
    last_tf_in.overlays = nullptr;
    last_tf_model = in.model ? *in.model : cvc::tf::model();
    last_tf_overlays = in.overlays ? *in.overlays : cvc::tf::overlays();
    rec(std::string("tf_editor:") + l + "@" + last_tf_key);
    tf_models[last_tf_key] = last_tf_model;
    if (tf_default)
      return Backend::tf_editor(l, key, in);
    const auto it = tf_ret_by_key.find(last_tf_key);
    return it != tf_ret_by_key.end() ? it->second : tf_ret;
  }
};

} // namespace

TEST(AriadneRuntime, EmitsWindowAndWidgetsInOrder) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({window("W", {text("hi"), separator(), button("Go", "go")})}));
  rt.render();
  EXPECT_TRUE(mb.saw("begin_frame"));
  EXPECT_TRUE(mb.saw("begin_window:W(closable)")); // §5.9 a close button by default
  EXPECT_TRUE(mb.saw("text_line:hi"));
  EXPECT_TRUE(mb.saw("separator"));
  EXPECT_TRUE(mb.saw("button:Go"));
  EXPECT_TRUE(mb.saw("end_window"));
  EXPECT_TRUE(mb.saw("end_frame"));
}

// progress: the bound number over [lo, hi], clamped, with the overlay's text; a backend with no
// bar of its own (the mock) gets the default text bar.
TEST(AriadneRuntime, ProgressDrawsTheBoundFraction) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("job.progress").value("40");
  cvc::state::instance(app)("job.phase").value("factoring 40%");
  cvc::state::instance(app)("job.over").value("250");
  rt.set_root(group({window("W", {progress("Work", "job.progress", 0.0, 100.0, "job.phase"),
                                  progress("Plain", "job.progress", 0.0, 100.0),
                                  progress("Over", "job.over", 0.0, 100.0)})}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_value:Work=[########------------] factoring 40%"));
  EXPECT_TRUE(mb.saw("text_value:Plain=[########------------] 40%"));
  EXPECT_TRUE(mb.saw("text_value:Over=[####################] 100%")) << "clamped to hi";
}

// A repeated progress bar's overlay: takes its instance's {i}, as its bind: does (ARIADNE_SPEC.md
// 10.2), so each row shows its own caption.
TEST(AriadneRuntime, ARepeatedProgressBarsOverlayTakesItsIndex) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state &tree = cvc::state::instance(app);
  tree("runs.0.p").value("40");
  tree("runs.0.status").value("meshing");
  tree("runs.1.p").value("100");
  tree("runs.1.status").value("done");
  Widget bar = progress("Run {i}", "runs.{i}.p", 0.0, 100.0, "runs.{i}.status");
  bar.repeat = "2";
  rt.set_root(group({window("W", {bar})}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_value:Run 0=[########------------] meshing"));
  EXPECT_TRUE(mb.saw("text_value:Run 1=[####################] done"));
}

TEST(AriadneRuntime, ColoredTextEmitsTintedLeaf) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  // A tinted literal Text and a tinted bound Text take the *_colored leaves; an untinted Text
  // alongside them still takes the plain leaf (the tint is purely additive).
  rt.set_root(
      group({with_text_color(text("hi"), 0.9f, 0.2f, 0.2f),
             with_text_color(text_bound("PDR", "rf.pdr"), 0.1f, 0.8f, 0.3f), text("plain")}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line_colored:hi")); // literal tinted -> colored leaf
  EXPECT_FALSE(mb.saw("text_line:hi"));        // ... and NOT the plain leaf
  EXPECT_TRUE(mb.saw("text_line:plain"));      // untinted -> plain leaf (default preserved)
  // The bound tinted Text ran the value-colored leaf; its colour reached the backend (it is the
  // last tinted widget walked).
  EXPECT_FLOAT_EQ(mb.last_text_rgb[0], 0.1f);
  EXPECT_FLOAT_EQ(mb.last_text_rgb[1], 0.8f);
  EXPECT_FLOAT_EQ(mb.last_text_rgb[2], 0.3f);
}

namespace {
// §5.26 a backend that notes each colour the core hands it: the text-colour scope around a leaf,
// a radio's per-option colours and a backdrop's fill.
struct ColorBackend : MockBackend {
  static std::string fmt(const float rgb[3]) {
    char b[64];
    std::snprintf(b, sizeof b, "%.2f,%.2f,%.2f", rgb[0], rgb[1], rgb[2]);
    return b;
  }
  std::map<std::string, std::string> text_rgb; // a coloured text's label -> its colour
  int open_scopes = 0;
  void text_line_colored(const char *t, const float rgb[3]) override {
    MockBackend::text_line_colored(t, rgb);
    text_rgb[t] = fmt(rgb);
  }
  void text_value_colored(const char *l, const std::string &v, const float rgb[3]) override {
    MockBackend::text_value_colored(l, v, rgb);
    text_rgb[l] = fmt(rgb);
  }
  void begin_text_color(const float rgb[3]) override {
    ++open_scopes;
    rec("begin_color:" + fmt(rgb));
  }
  void end_text_color() override {
    --open_scopes;
    rec("end_color");
  }
  IndexEdit radio(const char *l, int idx, const std::vector<std::string> &, bool) override {
    rec(std::string("radio:") + l);
    return {false, false, idx};
  }
  IndexEdit radio_colored(const char *l, int idx, const std::vector<std::string> &, bool,
                          const std::vector<ItemColor> &colors) override {
    std::string c;
    for (const ItemColor &e : colors)
      c += (c.empty() ? "" : ";") + (e.set ? fmt(e.rgb) : std::string("-"));
    rec(std::string("radio_colored:") + l + "=" + c);
    return {false, false, idx};
  }
  void begin_backdrop(const Backdrop &bd) override {
    rec(std::string("backdrop:") + (bd.has_fill ? fmt(bd.fill) : "none") +
        (bd.cell ? ":cell" : ""));
  }
  void end_backdrop() override { rec("end_backdrop"); }
};
} // namespace

// §5.26 a text's colour from an expression: the default below the threshold, red past it, read
// each frame as the value changes.
TEST(AriadneRuntime, ComputedColorTurnsRedPastAThreshold) {
  cvc::app app;
  Runtime rt(app, "");
  ColorBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("temp").value("50");
  Widget t = text_bound("Temp", "temp");
  t.color_src = "(if (> (float (state-get \"temp\")) 80) \"1,0.2,0.2\" \"\")";
  rt.set_root(group({t}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_value:Temp=50")) << "under the threshold: the default colour";
  EXPECT_EQ(mb.text_rgb.count("Temp"), 0u);
  cvc::state::instance(app)("temp").value("95");
  rt.render();
  EXPECT_TRUE(mb.saw("text_value_colored:Temp=95"));
  EXPECT_EQ(mb.text_rgb["Temp"], "1.00,0.20,0.20");
  // Nothing it reads was written: the next frame reuses the result, it does not run again.
  const std::uint64_t ran = rt.reactive_eval_count();
  rt.render();
  rt.render();
  EXPECT_EQ(rt.reactive_eval_count(), ran) << "the colour is cached on the read lane";
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// §5.26 rows from a palette held in state: under repeat:, `{i}` picks each row's colour, in every
// form a colour takes. A row whose key is empty is drawn in the default colour.
TEST(AriadneRuntime, RepeatedRowsTakeTheirPaletteColor) {
  cvc::app app;
  Runtime rt(app, "");
  ColorBackend mb;
  rt.set_backend(&mb);
  cvc::state &st = cvc::state::instance(app);
  st("palette.0").value("1,0,0");
  st("palette.1").value("#00ff00");
  st("palette.2").value("c0");
  st("palette.3").value("");
  st("row.0").value("a");
  st("row.1").value("b");
  st("row.2").value("c");
  st("row.3").value("d");
  Widget row = text_bound("Row {i}", "row.{i}");
  row.color_src = "palette.{i}";
  Widget rows = group({row});
  rows.repeat = "4";
  rt.set_root(group({rows}));
  rt.render();
  EXPECT_EQ(mb.text_rgb["Row 0"], "1.00,0.00,0.00");
  EXPECT_EQ(mb.text_rgb["Row 1"], "0.00,1.00,0.00");
  EXPECT_EQ(mb.text_rgb["Row 2"], "0.16,0.47,0.84"); // c0, the chart's blue 0x2a78d6
  EXPECT_EQ(mb.text_rgb.count("Row 3"), 0u);
  EXPECT_TRUE(mb.saw("text_value:Row 3=d"));
  // A row's colour follows its key.
  st("palette.3").value("[0, 0, 1]");
  rt.render();
  EXPECT_EQ(mb.text_rgb["Row 3"], "0.00,0.00,1.00");
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
  // A value that is not a colour warns once, naming the key, and draws the default.
  st("palette.3").value("purple");
  mb.log.clear();
  rt.render();
  rt.render();
  EXPECT_TRUE(mb.saw("text_value:Row 3=d"));
  const std::vector<std::string> w = rt.take_reactive_warnings();
  ASSERT_EQ(w.size(), 1u);
  EXPECT_NE(w[0].find("palette.3 holds 'purple'"), std::string::npos) << w[0];
}

// §5.26 a radio in one colour (a scope around it), or one per option (radio_colored); a button and
// the menu items in a colour scope, each closed right after its leaf.
TEST(AriadneRuntime, RadiosButtonsAndMenuItemsTakeTheirColor) {
  cvc::app app;
  Runtime rt(app, "");
  ColorBackend mb;
  rt.set_backend(&mb);
  cvc::state &st = cvc::state::instance(app);
  st("cam.colors").value("c1;;#ff0000");
  st("go.color").value("0.5 0.5 0");
  Widget whole = radio("Whole", "whole", {"p", "q"});
  whole.color_src = "(list 1 0 1)"; // three numbers: one colour
  Widget each = radio("Each", "cam.follow", {"a", "b", "c"});
  each.color_src = "cam.colors";
  Widget fixed = radio("Fixed", "fixed", {"x", "y"});
  ItemColor red;
  red.set = true;
  red.rgb[1] = red.rgb[2] = 0.0f;
  fixed.option_colors = {red, ItemColor{}};
  Widget listed = radio("Listed", "listed", {"m", "n"});
  listed.color_src = "(list \"c5\" (list 0 0 0.5))";
  Widget plain = radio("Plain", "plain", {"u", "v"});
  Widget go = button("Go", "go");
  go.color_src = "go.color";
  Widget act = menu_action("Act", "act");
  act = with_text_color(act, 0.0f, 1.0f, 0.0f);
  rt.set_root(group({whole, each, fixed, listed, plain, go, menu("M", {act})}));
  rt.render();
  EXPECT_TRUE(mb.saw("begin_color:1.00,0.00,1.00"));
  EXPECT_TRUE(mb.saw("radio:Whole"));
  EXPECT_TRUE(mb.saw("radio_colored:Each=0.92,0.41,0.20;-;1.00,0.00,0.00"));
  EXPECT_TRUE(mb.saw("radio_colored:Fixed=1.00,0.00,0.00;-"));
  EXPECT_TRUE(mb.saw("radio_colored:Listed=0.00,0.51,0.00;0.00,0.00,0.50"));
  EXPECT_TRUE(mb.saw("radio:Plain"));
  EXPECT_TRUE(mb.saw("begin_color:0.50,0.50,0.00"));
  EXPECT_TRUE(mb.saw("button:Go"));
  EXPECT_TRUE(mb.saw("begin_color:0.00,1.00,0.00"));
  EXPECT_TRUE(mb.saw("menu_action:Act"));
  EXPECT_EQ(mb.open_scopes, 0) << "every colour scope closed";
  // Each scope holds exactly its one leaf.
  const auto at = [&](const std::string &c) {
    return std::find(mb.log.begin(), mb.log.end(), c) - mb.log.begin();
  };
  EXPECT_EQ(at("button:Go"), at("begin_color:0.50,0.50,0.00") + 1);
  EXPECT_EQ(at("menu_action:Act"), at("begin_color:0.00,1.00,0.00") + 1);
  EXPECT_EQ(mb.log[static_cast<std::size_t>(at("button:Go") + 1)], "end_color");
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// §5.26 a group's fill: a grid's cell says it is one (the backend fills the whole cell); a fill
// from a key under repeat:, from an expression that gives none (no backdrop that frame), and
// written in the document.
TEST(AriadneRuntime, GroupFillInAGridCell) {
  cvc::app app;
  Runtime rt(app, "");
  ColorBackend mb;
  rt.set_backend(&mb);
  cvc::state &st = cvc::state::instance(app);
  st("heat.0").value("1,0,0");
  st("heat.1").value("0,0,1");
  st("hot").value("0");
  Widget cell = group({text("c{i}")});
  cell.repeat = "2";
  cell.background.color_src = "heat.{i}";
  Widget maybe = group({text("maybe")});
  maybe.background.color_src = "(if (= (state-get \"hot\") \"1\") \"c7\" nil)";
  Widget grid = group({cell, maybe});
  grid.layout.kind = LayoutKind::Grid;
  grid.layout.col_widths = {Track{Unit::Px, 80.0f}, Track{Unit::Px, 80.0f}};
  Widget loose = group({text("loose")});
  loose.background.color.set = true;
  loose.background.color.rgb[0] = 0.25f;
  loose.background.color.rgb[1] = 0.5f;
  loose.background.color.rgb[2] = 0.75f;
  rt.set_root(group({grid, loose}));
  rt.render();
  EXPECT_TRUE(mb.saw("backdrop:1.00,0.00,0.00:cell"));
  EXPECT_TRUE(mb.saw("backdrop:0.00,0.00,1.00:cell"));
  EXPECT_TRUE(mb.saw("backdrop:0.25,0.50,0.75")) << "outside a grid: not a cell";
  EXPECT_EQ(mb.times("end_backdrop"), 3) << "none for the cell whose colour is nil";
  st("hot").value("1");
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("backdrop:0.89,0.29,0.28:cell")); // c7, 0xe34948
  EXPECT_EQ(mb.times("end_backdrop"), 4);
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

TEST(AriadneRuntime, ReconcileSwapAppliedAtRenderBoundary) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({text("first")}));
  rt.render();
  ASSERT_TRUE(mb.saw("text_line:first"));
  mb.log.clear();
  rt.set_root(group({text("second")})); // queued; not applied until the next render
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:second"));
  EXPECT_FALSE(mb.saw("text_line:first"));
}

TEST(AriadneRuntime, ActionsDrainOffTheWalk) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  int fired = 0;
  rt.on("go", [&] { ++fired; });
  mb.button_click = true; // the button reports a click this frame
  rt.set_root(group({button("Go", "go")}));
  rt.render();
  EXPECT_EQ(fired, 0); // never runs inside render()
  rt.drain();
  EXPECT_EQ(fired, 1); // runs on drain
  rt.drain();
  EXPECT_EQ(fired, 1); // queue cleared — no double-fire
}

// Phase 0a: Kind::InputText dispatch — the core hands the backend the current text (read lane),
// writes the committed value to the bound key, and fires the optional `on` AFTER the write (so a
// send-on-enter handler sees the new value), queued off the walk like a Button's on.
TEST(AriadneRuntime, InputTextCommitsValueAndFiresOn) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  int sent = 0;
  rt.on("send", [&] { ++sent; });
  rt.set_root(group({input_text("Message", "chat.draft", "send")}));

  // No committed edit -> no write, no fire; the (empty, seeded) current text reaches the backend.
  mb.string_ret = {};
  rt.render();
  rt.drain();
  EXPECT_EQ(mb.last_input_text, "");
  EXPECT_EQ(sent, 0);

  // A committed edit writes the value and queues the on: (which runs on drain, not inside render).
  mb.string_ret = {true, true, std::string("hello")};
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("chat.draft").value(), "hello");
  EXPECT_EQ(sent, 0);
  rt.drain();
  EXPECT_EQ(sent, 1);
}

// §5.10 Enter in a form. A mock that reports Enter in the field labelled `enter_in` (once, on the
// next frame), and counts each handler the walk queues by name.
namespace {
struct EnterMock : MockBackend {
  std::string enter_in;   // the field Enter is pressed in on the next render
  std::string message_in; // the message field that sends on the next render
  StringEdit input_text(const char *l, const char *k, const std::string &current,
                        bool masked) override {
    MockBackend::input_text(l, k, current, masked);
    if (enter_in != l)
      return {false, false, current};
    enter_in.clear();
    return {false, true, current, /*entered=*/true};
  }
  MessageEdit message_input(const char *l, const char *k, const std::string &current,
                            const MessageInputOptions &o) override {
    MockBackend::message_input(l, k, current, o);
    MessageEdit e;
    if (message_in == l) {
      message_in.clear();
      e.committed = e.submitted = true;
      e.value = "hi";
    }
    return e;
  }
};

struct EnterForm {
  cvc::app app;
  Runtime rt{app, ""};
  EnterMock mb;
  std::map<std::string, int> fired;
  explicit EnterForm(Widget root, std::vector<std::string> events) {
    rt.set_backend(&mb);
    for (const std::string &e : events)
      rt.on(e, [this, e] { ++fired[e]; });
    rt.set_root(std::move(root));
    rt.render();
    rt.drain();
  }
  void enter(const std::string &field) {
    mb.enter_in = field;
    rt.render();
    rt.drain();
  }
};

Widget default_button(std::string label, std::string on) {
  Widget b = button(std::move(label), std::move(on));
  b.default_button = true;
  return b;
}
} // namespace

// Enter in either field of a sign-in window presses its default button once, as a click would; the
// other button does nothing. The default may sit in a row of buttons under the fields.
TEST(AriadneRuntime, EnterInAFieldPressesTheDefaultButton) {
  Widget pw = input_text("Password", "auth.pass");
  pw.password = true;
  EnterForm f(
      window("Sign in", {input_text("User", "auth.user"), pw,
                         group({button("Cancel", "cancel"), default_button("Sign in", "signin")})}),
      {"signin", "cancel"});
  EXPECT_EQ(f.fired["signin"], 0) << "nothing until Enter";
  f.enter("Password");
  EXPECT_EQ(f.fired["signin"], 1);
  f.enter("User");
  EXPECT_EQ(f.fired["signin"], 2);
  EXPECT_EQ(f.fired["cancel"], 0);
  f.rt.render(); // no Enter this frame: nothing more
  f.rt.drain();
  EXPECT_EQ(f.fired["signin"], 2);
}

// A default drawn above the field presses too (in the same walk), after the field's own on:, which
// sees the committed text.
TEST(AriadneRuntime, EnterPressesADefaultDrawnBeforeTheField) {
  EnterForm f(window("Search", {default_button("Go", "(state-set \"seen\" (state-get \"q\"))"),
                                input_text("Query", "q", "(state-set \"q\" \"typed\")")}),
              {});
  f.enter("Query");
  EXPECT_EQ(cvc::state::instance(f.app)("seen").value(), "typed");
}

// No default button: Enter commits the field and presses nothing.
TEST(AriadneRuntime, EnterWithoutADefaultButtonDoesNothing) {
  EnterForm f(window("Sign in", {input_text("User", "auth.user"), button("Sign in", "signin")}),
              {"signin"});
  f.enter("User");
  EXPECT_EQ(f.fired["signin"], 0);
}

// The innermost group with a default takes its fields' Enter; a field in neither group goes to the
// window's first default. A window is a boundary: another window's default is never pressed.
TEST(AriadneRuntime, EnterGoesToTheInnermostFormWithADefault) {
  EnterForm f(
      group({window("Forms", {group({input_text("A", "a"), default_button("Save A", "save_a")}),
                              group({input_text("B", "b"), default_button("Save B", "save_b")}),
                              input_text("Both", "both")}),
             window("Other", {input_text("Lone", "lone")}),
             window("Elsewhere", {default_button("Far", "far")})}),
      {"save_a", "save_b", "far"});
  f.enter("B");
  EXPECT_EQ(f.fired["save_b"], 1);
  EXPECT_EQ(f.fired["save_a"], 0);
  f.enter("A");
  EXPECT_EQ(f.fired["save_a"], 1);
  EXPECT_EQ(f.fired["save_b"], 1);
  f.enter("Both");
  EXPECT_EQ(f.fired["save_a"], 2) << "the window's first default";
  f.enter("Lone");
  EXPECT_EQ(f.fired["far"], 0) << "an Enter stops at its window";
  EXPECT_EQ(f.fired["save_a"] + f.fired["save_b"], 3);
}

// A disabled default takes the Enter and does nothing, as it takes a click; a hidden one is not
// there, so the Enter goes on out to the window's (its first default, drawn above the groups).
TEST(AriadneRuntime, EnterSkipsNoDisabledDefaultButHiddenOnesAreGone) {
  Widget off = default_button("Send", "send");
  off.disabled_when = "(= (state-get \"busy\") \"1\")";
  Widget hidden = default_button("Hidden", "hidden");
  hidden.visible_when = "(= 1 2)";
  EnterForm f(window("W", {default_button("Outer", "outer"), group({input_text("Msg", "msg"), off}),
                           group({input_text("Note", "note"), hidden})}),
              {"send", "hidden", "outer"});
  cvc::state::instance(f.app)("busy").value(std::string("1"));
  f.enter("Msg");
  EXPECT_EQ(f.fired["send"], 0);
  EXPECT_EQ(f.fired["outer"], 0) << "the disabled default took it";
  cvc::state::instance(f.app)("busy").value(std::string("0"));
  f.enter("Msg");
  EXPECT_EQ(f.fired["send"], 1);
  f.enter("Note");
  EXPECT_EQ(f.fired["hidden"], 0);
  EXPECT_EQ(f.fired["outer"], 1);
}

// An input_int's Enter presses the default too; a message field keeps its Enter, which sends it.
TEST(AriadneRuntime, EnterInAMessageFieldIsNotTakenByTheDefault) {
  EnterForm f(window("Chat", {message_input("Say", "draft", "said"), input_int("Count", "n"),
                              default_button("Go", "go")}),
              {"said", "go"});
  f.mb.message_in = "Say";
  f.rt.render();
  f.rt.drain();
  EXPECT_EQ(f.fired["said"], 1);
  EXPECT_EQ(f.fired["go"], 0);
  f.enter("Count");
  EXPECT_EQ(f.fired["go"], 1);
}

// `default: true` on a button is read by the loader.
TEST(AriadneRuntime, DefaultButtonLoads) {
  cvc::app app;
  const LoadResult r = load_string(app, R"(
meta: { min_libcvc: "3.4.0" }
windows:
  - window: Sign in
    children:
      - { input_text: User, bind: auth.user }
      - { button: Sign in, on: signin, default: true }
      - { button: Cancel, on: cancel }
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front();
  std::vector<const Widget *> buttons;
  std::function<void(const Widget &)> walk = [&](const Widget &w) {
    if (w.kind == Kind::Button)
      buttons.push_back(&w);
    for (const Widget &c : w.children)
      walk(c);
  };
  walk(r.root);
  ASSERT_EQ(buttons.size(), 2u);
  EXPECT_TRUE(buttons[0]->default_button);
  EXPECT_FALSE(buttons[1]->default_button);
}

// A message_input sends on Enter: its on: program reads the message as (get-attr event "text"),
// and the draft at its bind is cleared. Losing focus keeps the draft there.
TEST(AriadneRuntime, MessageInputSendsToItsProgramAndClearsTheDraft) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget w =
      message_input("Message", "chat.draft", "(state-set \"chat.sent\" (get-attr event \"text\"))");
  w.hint = "Say something";
  w.multiline = false;
  w.max_lines = 3;
  w.max_length = 500;
  rt.set_root(group({w}));
  cvc::state &root = cvc::state::instance(app);

  rt.render();
  rt.drain();
  EXPECT_EQ(mb.last_message_opts.hint, "Say something");
  EXPECT_FALSE(mb.last_message_opts.multiline);
  EXPECT_EQ(mb.last_message_opts.max_lines, 3);
  EXPECT_EQ(mb.last_message_opts.max_length, 500);

  mb.message_ret = {true, true, false, std::string("half a")}; // focus left mid-message
  rt.render();
  EXPECT_EQ(root("chat.draft").value(), "half a");
  mb.message_ret = {};
  rt.render();
  EXPECT_EQ(mb.last_message_current, "half a") << "the draft comes back to the field";

  mb.message_ret = {true, false, true, std::string("line one\nline two")}; // Enter
  rt.render();
  mb.message_ret = {};
  EXPECT_EQ(root("chat.draft").value(), "") << "sent: the draft is done with";
  for (int i = 0; i < 100 && root("chat.sent").value().empty(); ++i)
    rt.drain(); // the program runs on the app scheduler, a drain at a time
  EXPECT_EQ(root("chat.sent").value(), "line one\nline two");
}

// A text_view hands the backend the text at its bind (or a computed one) and its options, keyed by
// the bound path; when the backend reports the top, on_top runs (not while disabled).
TEST(AriadneRuntime, TextViewShowsItsTextAndRunsOnTopAtTheTop) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state &root = cvc::state::instance(app);
  root("chat.text").value(std::string("a\nb\nc"));
  root("tops").value(std::string("0"));
  root("off").value(std::string("0"));
  Widget w =
      text_view("Log", "chat.text", "(state-set \"tops\" (str (+ (int (state-get \"tops\")) 1)))");
  w.view_height = 120.0;
  w.follow = false;
  w.wrap = false;
  w.disabled_when = "(= (state-get \"off\") \"1\")";
  Widget calc = text_view("Calc", "(string.join (list \"x\" \"y\") \" \")");
  rt.set_root(group({w}));

  rt.render();
  rt.drain();
  EXPECT_EQ(mb.last_text_view, "a\nb\nc");
  EXPECT_EQ(mb.last_text_view_key, "chat.text");
  EXPECT_FLOAT_EQ(mb.last_text_view_opts.height, 120.0f);
  EXPECT_FALSE(mb.last_text_view_opts.follow);
  EXPECT_FALSE(mb.last_text_view_opts.wrap);

  mb.text_view_ret.at_top = true;
  rt.render();
  mb.text_view_ret.at_top = false;
  for (int i = 0; i < 100 && root("tops").value() != "1"; ++i)
    rt.drain();
  EXPECT_EQ(root("tops").value(), "1");

  root("off").value(std::string("1"));
  mb.text_view_ret.at_top = true;
  rt.render();
  rt.drain();
  mb.text_view_ret.at_top = false;
  rt.render();
  rt.drain();
  EXPECT_EQ(root("tops").value(), "1") << "a disabled view runs nothing";

  rt.set_root(group({calc}));
  rt.render();
  EXPECT_EQ(mb.last_text_view, "x y");
  EXPECT_NE(mb.last_text_view_key.find("#text_view"), std::string::npos)
      << "a computed text is keyed by its place: " << mb.last_text_view_key;
}

// Phase 0a: Kind::InputInt reuses the text primitive — the core seeds + stringifies the int on the
// read lane, and on commit parses it back (fail-safe: garbage keeps the current value) and clamps
// to [lo, hi].
TEST(AriadneRuntime, InputIntCoercesClampsAndIsFailSafe) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({input_int("Port", "net.port", 1, 65535, 8080)}));

  mb.string_ret = {};
  rt.render();
  EXPECT_EQ(mb.last_input_text, "8080"); // read lane: def seeded, int -> text
  EXPECT_EQ(cvc::state::instance(app)("net.port").value(), "8080"); // seeded into the key

  mb.string_ret = {true, true, std::string("443")}; // in range
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("net.port").value(), "443");

  mb.string_ret = {true, true, std::string("70000")}; // over range -> clamp to hi
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("net.port").value(), "65535");

  mb.string_ret = {true, true, std::string("abc")}; // non-numeric -> keep current
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("net.port").value(), "65535");
}

// §4/§7 action lane: an `on:` that is a state_exec PROGRAM (starts with '(', like a computed
// bind:/tooltip:) runs through state_exec at drain — no C++ handler. This is the north-star seam:
// a flag toggle / reset is pure .ari. The program is chrooted to the widget's prefix, so
// (state-set "paused") writes <prefix>.paused, the same key a widget `bind: paused` resolves to.
TEST(AriadneAction, ProgramOnTogglesStateThroughStateExec) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("ui.demo.paused").value(std::string("false"));
  Widget b = button("Pause", "(state-set \"paused\" (if (= (state-get \"paused\") \"true\") "
                             "\"false\" \"true\"))");
  rt.set_root(group({b}));
  mb.button_click = true; // the button reports a click this frame
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.paused").value(), "false"); // not run inside render
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.paused").value(), "true"); // program ran, toggled
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.paused").value(),
            "true");                                // queue cleared, no re-run
  EXPECT_TRUE(rt.take_reactive_warnings().empty()); // a clean program: no warning
}

// A program `on:` may sequence several state writes in one action (a reset button).
TEST(AriadneAction, ProgramOnRunsMultiStatementReset) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget b = button("Reset", "(begin (state-set \"agents\" \"64\") (state-set \"speed\" \"1.0\"))");
  rt.set_root(group({b}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("agents").value(), "64");
  EXPECT_EQ(cvc::state::instance(app)("speed").value(), "1.0");
}

// §4.7 end-to-end: an action that parks on (msg-recv …) does NOT block the drain; it suspends
// on the app-wide scheduler and RESUMES on a later drain when a WORKER THREAD delivers the result
// via the thread-safe exec_scheduler().post_message ingress. This is the marquee async story
// (a compute-pool worker waking a parked .ari action) exercised through the real Runtime.
TEST(AriadneAction, ProgramActionParksOnMsgRecvAndResumesWhenWorkerDelivers) {
  cvc::app app;
  Runtime rt(app, ""); // app-root prefix so the channel/state paths are used as-is
  MockBackend mb;
  rt.set_backend(&mb);
  // The action parks on (msg-recv …), then AFTER it is woken runs a state-set. Asserting on the
  // post-resume write (a sentinel) isolates the park → deliver → wake → resume path; the sibling
  // test ProgramActionCapturesDeliveredValueFromMsgRecv covers threading the delivered value into
  // the enclosing expression (which works — deliver_to_receivers patches the parent frame's
  // pending result slot where pop_frame left msg-recv's nil placeholder).
  Widget b =
      button("Go", "(begin (msg-recv \"async.done\") (state-set \"async.result\" \"resumed\"))");
  rt.set_root(group({b}));
  mb.button_click = true;
  rt.render();             // enqueue the action
  rt.drain();              // submit + pump -> action PARKS on msg-recv
  mb.button_click = false; // don't re-fire on later renders
  EXPECT_NE(cvc::state::instance(app)("async.result").value(), "resumed"); // still parked

  // A worker thread delivers off the UI thread via the thread-safe ingress.
  std::thread worker([&] {
    app.exec_scheduler().post_message("async.done", cvc::state_exec::value_t(std::string("go")));
  });
  worker.join();

  rt.render();
  rt.drain(); // pump drains the ingress -> wakes the parked action -> it resumes and completes
  EXPECT_EQ(cvc::state::instance(app)("async.result").value(), "resumed");
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// The DELIVERED VALUE threads into the enclosing expression: (state-set k (msg-recv p)) writes
// the value the worker delivered. deliver_to_receivers patches the parent frame's pending result
// slot (where pop_frame pushed msg-recv's nil placeholder), so the resumed state-set applies it.
TEST(AriadneAction, ProgramActionCapturesDeliveredValueFromMsgRecv) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget b = button("Go", "(state-set \"async.value\" (msg-recv \"vchan\"))");
  rt.set_root(group({b}));
  mb.button_click = true;
  rt.render();
  rt.drain(); // parks on msg-recv (value slot pending)
  mb.button_click = false;
  std::thread worker([&] {
    app.exec_scheduler().post_message("vchan", cvc::state_exec::value_t(std::string("delivered")));
  });
  worker.join();
  rt.render();
  rt.drain(); // wakes + resumes; the delivered value flows into state-set
  EXPECT_EQ(cvc::state::instance(app)("async.value").value(), "delivered");
}

// An action's (fork) child shares the action's intrinsics context, so the context outlives the
// action while the child runs: the action ends in its first drain, the child sleeps past it and
// then writes through the context. Once the child ends it is reaped, and the context with it.
TEST(AriadneAction, ForkedChildOutlivesTheAction) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  Runtime rt(app, "doc");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "(begin (set c (fork)) (if (= c 0) (begin (sleep 0.05) "
                                  "(state-set \"x\" \"1\")) (state-set \"child\" (str c))))")}));
  mb.button_click = true;
  rt.render();
  rt.drain(); // the action forks and ends; its child sleeps
  mb.button_click = false;
  ASSERT_FALSE(root("doc.child").value().empty());
  const int child = std::stoi(root("doc.child").value());
  EXPECT_TRUE(root("doc.x").value().empty());
  for (int frame = 0; frame < 500 && root("doc.x").value().empty(); ++frame) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    rt.render();
    rt.drain();
  }
  EXPECT_EQ(root("doc.x").value(), "1");
  for (int frame = 0; frame < 50 && app.exec_scheduler().get_process_info(child); ++frame) {
    rt.render();
    rt.drain();
  }
  EXPECT_FALSE(app.exec_scheduler().get_process_info(child).has_value());
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// item 2 — the compute-pool async story, headless (no ImGui/GL): a HOST INTRINSIC launches an
// off-thread nav step on app.computePool() and hands the result back through the ONE thread-safe
// seam a worker may touch — exec_scheduler().post_message — waking a parked (msg-recv "nav.done")
// action that threads the value into state. Combines the host-intrinsic seam
// (HostIntrinsicCallableFromProgram) with the worker-delivers park/resume path
// (ProgramActionParksOnMsgRecvAndResumesWhenWorkerDelivers). msg-recv is race-free either way: it
// pops any already-buffered pending message before parking, so worker-posts-early also delivers.
// This is the raw cross-thread primitive (a worker posts, msg-recv wakes). A host verb is better
// written as an async function, which parks at the call and is charged to the action: see
// NavStepAsAnAsyncFunctionReturnsItsResult, the nav_compute demo's verb. Here we hand-roll a
// joinable std::thread so the test can join() deterministically before asserting.
TEST(AriadneAction, IntrinsicRunsNavStepOnComputePoolAndWakesMsgRecv) {
  namespace se = cvc::state_exec;
  cvc::app app;
  app.computePool();    // warm the lazy per-app singletons on THIS thread before a worker touches
  app.exec_scheduler(); // them, so a background worker never races their first construction
  Runtime rt(app, "");  // app-root prefix so the channel/state paths are used as-is
  MockBackend mb;
  rt.set_backend(&mb);

  // The host verb (nav-step-async) kicks off a background job and returns nil immediately — it must
  // NOT block, since it runs inline on the host thread inside drain(). The job fans the nav step
  // out over app.computePool() and, on join, posts the result. The test owns the worker handle so
  // it can join deterministically (no sleep/spin) before the delivering drain.
  std::thread worker;
  register_action_intrinsics(app, [&](std::shared_ptr<se::environment> env,
                                      se::intrinsics_context &) {
    se::builtins::register_fn(env, "nav-step-async", [&](std::span<const se::value_t>) {
      worker = std::thread([&app] {
        std::atomic<int> arrived{0};
        const int n = 256;
        // The data-parallel nav step runs on the persistent compute-pool workers.
        app.computePool().parallel_for(n, [&arrived](int i) {
          if ((i % 3) == 0) // stand-in kernel: count the "arrived" agents
            arrived.fetch_add(1, std::memory_order_relaxed);
        });
        // The ONLY thread-safe scheduler contact a worker may make (async_scheduler.h): a
        // string payload matches the existing msg-recv tests and dodges int->state coercion.
        app.exec_scheduler().post_message("nav.done", se::value_t(std::to_string(arrived.load())));
      });
      return se::value_t{}; // nil; the action then parks on (msg-recv "nav.done")
    });
  });

  Widget b =
      button("Go", "(begin (nav-step-async) (state-set \"nav.result\" (msg-recv \"nav.done\")))");
  rt.set_root(group({b}));
  mb.button_click = true;
  rt.render();
  rt.drain(); // intrinsic launches the worker; the action parks on msg-recv (drain never blocks)
  mb.button_click = false;
  ASSERT_TRUE(worker.joinable());
  worker.join(); // make the post deterministic before the delivering drain

  rt.render();
  rt.drain(); // drain_ingress delivers "nav.done" -> wakes the parked action -> state-set runs
  // i in [0,256), i%3==0 -> {0,3,...,255} = 86 values, so the worker computed arrived == 86.
  EXPECT_EQ(cvc::state::instance(app)("nav.result").value(), "86");
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// §7.1 resident on:tick: set_tick_program submits ONE long-lived process that runs the body once
// per drain (parking between frames), NOT a fresh action each frame. Proven by re-firing: reset a
// flag the body sets, and the next drain sets it again from the SAME resident.
TEST(AriadneResident, TickProgramRunsOncePerDrain) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_tick_program("(state-set \"tick.flag\" \"1\")");
  rt.drain(); // submit the resident + post the frame tick + pump -> body runs once
  EXPECT_EQ(cvc::state::instance(app)("tick.flag").value(), "1");
  cvc::state::instance(app)("tick.flag").value(std::string("0")); // reset
  rt.drain();                                                     // the resident fires AGAIN
  EXPECT_EQ(cvc::state::instance(app)("tick.flag").value(), "1");
  cvc::state::instance(app)("tick.flag").value(std::string("0"));
  rt.drain(); // and again — it is resident, not one-shot
  EXPECT_EQ(cvc::state::instance(app)("tick.flag").value(), "1");
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// The app's exec scheduler reads a submitted script inside its process (parser.step_tokens), so a
// resident whose body doesn't parse is killed by the syntax error once it is read, and the sweep
// reports it with the parse error rather than letting it vanish.
TEST(AriadneResident, ResidentWithASyntaxErrorIsReported) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_tick_program("(state-set \"tick.flag\" \"1\""); // unclosed
  rt.render();
  rt.drain();
  rt.drain();
  const std::vector<std::string> warns = rt.take_reactive_warnings();
  bool reported = false;
  for (const std::string &w : warns)
    reported = reported || (w.find("stopped") != std::string::npos &&
                            w.find("unclosed parenthesis") != std::string::npos);
  EXPECT_TRUE(reported) << "warnings: " << ::testing::PrintToString(warns);
  EXPECT_NE(cvc::state::instance(app)("tick.flag").value(), "1"); // the body never ran
}

// set_tick_program("") clears the resident: after clearing, a drain no longer re-fires the body.
TEST(AriadneResident, ClearingTickProgramStopsIt) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_tick_program("(state-set \"tick.flag\" \"1\")");
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("tick.flag").value(), "1");
  rt.set_tick_program(""); // clear -> kills the resident
  cvc::state::instance(app)("tick.flag").value(std::string("0"));
  rt.drain();
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("tick.flag").value(), "0"); // no longer firing
}

namespace {
// Another component's process on the app scheduler, as cvc::tf::schedule_overlays submits one: a
// frame-yielding loop that writes how many frames it has resumed from (await #f) to `key`.
struct ForeignAwaitLoop {
  cvc::app &app;
  cvc::state_exec::memory_tracker tracker;
  cvc::state_exec::intrinsics_context ictx;
  cvc::state_exec::environment_ptr env;
  int pid = -1;
  ForeignAwaitLoop(cvc::app &a, const std::string &key) : app(a) {
    namespace se = cvc::state_exec;
    se::async_scheduler &sched = app.exec_scheduler();
    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app);
    ictx.tracker = &tracker;
    ictx.proc = se::make_process(); // a placeholder: intrinsics reach the running process
    ictx.proc->status = se::process_status::ready;
    env = se::builtins::make_default_environment();
    se::register_intrinsics(env, &ictx);
    se::execute_options opts;
    opts.env = env;
    opts.owner = "component";
    pid =
        sched.execute("(begin (set n 0) (while t (begin (await #f) (set n (+ n 1)) (state-set \"" +
                          key + "\" (str n)))))",
                      opts);
  }
  ~ForeignAwaitLoop() { app.exec_scheduler().kill(pid); } // before ictx goes
  std::optional<cvc::state_exec::process_status> status() const {
    auto info = app.exec_scheduler().get_process_info(pid);
    return info ? std::optional<cvc::state_exec::process_status>(info->status) : std::nullopt;
  }
};

// A cvc::app that can say whether its exec scheduler was built, without building it.
struct SchedulerProbeApp : cvc::app {
  bool scheduler_built() {
    boost::mutex::scoped_lock lock(_execSchedulerMutex);
    return _execScheduler != nullptr;
  }
};

// CVC_ARI_COVERAGE unset for a test's scope, and put back after it. Coverage on binds the app's
// exec scheduler as a runtime is made (ACV-2, the DSL layer), and CI's libcvc-release lane (ACV-6)
// runs every test with it set.
struct CoverageEnvOff {
  std::string was;
  CoverageEnvOff() {
    if (const char *v = std::getenv(cvc::state_exec::kCoverageEnv))
      was = v;
    set_coverage_env(std::string());
  }
  ~CoverageEnvOff() {
    if (!was.empty())
      set_coverage_env(was);
  }
  CoverageEnvOff(const CoverageEnvOff &) = delete;
  CoverageEnvOff &operator=(const CoverageEnvOff &) = delete;
};
} // namespace

// Every Runtime pumps the app scheduler while a process is live on it, whoever submitted it: a
// document that runs no program, in a host that never called set_scene_capable (ariadne_hello,
// nav_convoy, ...), still advances a scene's overlay tasks. Its teardown leaves them alone (it
// reaps only its own processes).
TEST(AriadneScheduler, ARuntimeThatRanNoProgramAdvancesAnotherComponentsProcess) {
  cvc::app app;
  ForeignAwaitLoop loop(app, "pump.n");
  {
    Runtime rt(app, "ui");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_root(group({text("hi")}));
    for (int frame = 0; frame < 4; ++frame) {
      rt.render();
      rt.drain();
    }
    // The first drain runs it to its first (await #f); each later one resumes it once.
    EXPECT_EQ(cvc::state::instance(app)("pump.n").value(), "3");
  }
  ASSERT_TRUE(loop.status().has_value());
  EXPECT_EQ(*loop.status(), cvc::state_exec::process_status::waiting); // parked, not killed
}

// Several Runtimes on one app share one frame boundary: each drains once a frame, in either order,
// and an (await #f) still resumes once a frame, not once per Runtime.
TEST(AriadneScheduler, SeveralRuntimesResumeAnAwaitOncePerFrame) {
  cvc::app app;
  ForeignAwaitLoop loop(app, "pump.n");
  Runtime a(app, "a");
  Runtime b(app, "b");
  MockBackend ma, mb;
  a.set_backend(&ma);
  b.set_backend(&mb);
  a.set_tick_program("(state-set \"ticked\" \"1\")"); // both run programs of their own too
  b.set_tick_program("(state-set \"ticked\" \"1\")");
  for (int frame = 0; frame < 5; ++frame) {
    if (frame < 3) {
      a.drain();
      b.drain();
    } else {
      b.drain();
      a.drain();
    }
  }
  EXPECT_EQ(cvc::state::instance(app)("pump.n").value(), "4");
  EXPECT_EQ(cvc::state::instance(app)("a.ticked").value(), "1");
  EXPECT_EQ(cvc::state::instance(app)("b.ticked").value(), "1");
  // One Runtime that stops drawing holds nothing up: the other alone still resumes it each frame.
  for (int frame = 0; frame < 3; ++frame)
    a.drain();
  EXPECT_EQ(cvc::state::instance(app)("pump.n").value(), "7");
}

// drain() in two halves around one app.exec_pump_frame() for every Runtime (S1.10): the frame
// pump is the frame's only pump, so drain_end() does not pump again, and an (await #f) resumes
// once a frame. Plain drain() still pumps by itself.
TEST(AriadneScheduler, DrainEndDoesNotPumpAgainAfterAFramePump) {
  cvc::app app;
  ForeignAwaitLoop loop(app, "pump.n");
  Runtime a(app, "a");
  Runtime b(app, "b");
  MockBackend ma, mb;
  a.set_backend(&ma);
  b.set_backend(&mb);
  a.set_tick_program("(state-set \"ticked\" \"1\")");
  b.set_tick_program("(state-set \"ticked\" \"1\")");
  const std::uint64_t generation = app.exec_pump_generation();
  for (int frame = 0; frame < 5; ++frame) {
    a.drain_begin();
    b.drain_begin();
    app.exec_pump_frame();
    a.drain_end();
    b.drain_end();
  }
  EXPECT_EQ(app.exec_pump_generation(), generation + 5);
  EXPECT_EQ(cvc::state::instance(app)("pump.n").value(), "4"); // the first frame's await parks it
  EXPECT_EQ(cvc::state::instance(app)("a.ticked").value(), "1");
  EXPECT_EQ(cvc::state::instance(app)("b.ticked").value(), "1");
  for (int frame = 0; frame < 3; ++frame)
    a.drain();
  EXPECT_EQ(cvc::state::instance(app)("pump.n").value(), "7");
}

// A document that never touches the scheduler, in an app where nothing else did either, pumps
// nothing and never builds it (exec_scheduler() is lazy).
TEST(AriadneScheduler, DrainNeverBuildsAnUnusedScheduler) {
  const CoverageEnvOff env_off; // coverage on builds the scheduler to count what it runs
  SchedulerProbeApp app;
  {
    Runtime rt(app, "ui");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_root(group({text("hi")}));
    for (int frame = 0; frame < 3; ++frame) {
      rt.render();
      rt.drain();
    }
  }
  EXPECT_FALSE(app.scheduler_built());
}

// --- isolated documents (ariadne.exec.isolate_documents, threaded Stage 1, S1.10) ---

namespace {
// Set an environment variable for a case (CVC_EXEC_FORCE_MOVE, which a pool reads when it is
// built), and restore what it was.
class isolated_env_var {
public:
  isolated_env_var(const char *name, const char *value) : name_(name) {
    if (const char *old = std::getenv(name))
      old_ = old;
    set(value);
  }
  ~isolated_env_var() { set(old_ ? old_->c_str() : nullptr); }
  isolated_env_var(const isolated_env_var &) = delete;
  isolated_env_var &operator=(const isolated_env_var &) = delete;

private:
  void set(const char *value) {
#ifdef _WIN32
    _putenv_s(name_.c_str(), value ? value : "");
#else
    if (value)
      setenv(name_.c_str(), value, 1);
    else
      unsetenv(name_.c_str());
#endif
  }
  std::string name_;
  std::optional<std::string> old_;
};

// The app's pool with `threads` workers, built before anything makes the lock manager (so it is
// shared, S1-Q1), and documents isolated.
void isolate_documents(cvc::app &app, unsigned threads) {
  cvc::pool_options o;
  o.threads = threads;
  app.exec_pool(o);
  cvc::state::instance(app)("ariadne.exec.isolate_documents").value(std::string("true"));
}

// One frame as a host with several Runtimes drives it (td 4.12).
void isolated_frame(cvc::app &app, Runtime &rt) {
  rt.drain_begin();
  app.exec_pump_frame();
  rt.drain_end();
}

std::string isolated_value(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

} // namespace

// In an `any` group (S1.9's install_providers): an `any` provider runs as it is, on whichever
// thread pumps the group; a host_proxied provider's natives run on the frame's thread, and its
// constants are bound as they are; a host_only provider is not installed, so its name is a
// NameError and has? does not see it. (The host_only provider here is registered while the
// document's tick resident runs, so the placement waits for its next restart rather than move it
// and kill the resident: R1b skeptic m3's rule, which keeps an `any` group with a host_only name.)
TEST(AriadneIsolatedDocs, ProvidersAreInstalledByTheirKind) {
  namespace se = cvc::state_exec;
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1"); // the group alternates between threads
  cvc::app app;
  isolate_documents(app, 2);
  const std::thread::id frame_thread = std::this_thread::get_id();
  std::mutex mu;
  std::set<std::thread::id> any_threads, proxied_threads;
  register_action_intrinsics(
      app,
      [&](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "probe-any", [&](std::span<const se::value_t>) {
          std::lock_guard<std::mutex> lock(mu);
          any_threads.insert(std::this_thread::get_id());
          return se::value_t{};
        });
      },
      se::provider_affinity::any);
  register_action_intrinsics(
      app,
      [&](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "probe-proxied", [&](std::span<const se::value_t>) {
          std::lock_guard<std::mutex> lock(mu);
          proxied_threads.insert(std::this_thread::get_id());
          return se::value_t(std::string("proxied"));
        });
        env->set("probe-constant", se::value_t(int64_t{42}));
      },
      se::provider_affinity::host_proxied);
  Runtime rt(app, "docs.kinds");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, /*strict=*/true, /*quiet=*/true);
  rt.set_root(group({text("kinds")}));
  rt.set_tick_program("(begin (probe-any) (state-set \"got\" (probe-proxied)) "
                      "(state-set \"constant\" probe-constant))");
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  EXPECT_EQ(rt.isolation_reason(), "");
  EXPECT_EQ(rt.isolated_group()->opts().affinity, se::group_affinity::any);
  isolated_frame(app, rt); // its tick resident starts: the document's programs now run
  register_action_intrinsics(
      app,
      [](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "late-host-only",
                                  [](std::span<const se::value_t>) { return se::value_t{}; });
      },
      se::provider_affinity::host_only);
  std::string late = "running", has = "running";
  rt.run_program("(late-host-only)", [&](const std::string &how) { late = how; });
  rt.run_program("(state-set \"has\" (if (has? \"late-host-only\") \"yes\" \"no\"))",
                 [&](const std::string &how) { has = how; });
  for (int frame = 0; frame < 20; ++frame)
    isolated_frame(app, rt);
  EXPECT_EQ(isolated_value(app, "docs.kinds.got"), "proxied");
  EXPECT_EQ(isolated_value(app, "docs.kinds.constant"), "42");
  EXPECT_EQ(proxied_threads, std::set<std::thread::id>{frame_thread});
  const unsigned threads = app.exec_pool().threads();
  std::printf("pool threads %u; probe-any ran on %zu thread(s)\n", threads, any_threads.size());
  if (threads > 0) // a worker pumped the group in some frames: probe-any ran there
    EXPECT_TRUE(std::any_of(any_threads.begin(), any_threads.end(),
                            [&](std::thread::id t) { return t != frame_thread; }));
  EXPECT_EQ(late.rfind("failed: NameError", 0), 0u) << late;
  EXPECT_NE(late.find("late-host-only"), std::string::npos) << late;
  EXPECT_EQ(has, "");
  EXPECT_EQ(isolated_value(app, "docs.kinds.has"), "no");
}

// A Runtime's own providers (add_program_intrinsics, master's #1305) install by kind as the app's
// do: in an isolated document's `any` group a host_proxied one runs on the frame's thread while a
// worker pumps the program, and a host_only one that binds anything pumps the document's group on
// the host thread. Another Runtime on the app sees none of them.
TEST(AriadneIsolatedDocs, ARuntimesOwnProvidersInstallByKind) {
  namespace se = cvc::state_exec;
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1"); // the group alternates between threads
  cvc::app app;
  isolate_documents(app, 2);
  const std::thread::id frame_thread = std::this_thread::get_id();
  std::mutex mu;
  std::set<std::thread::id> proxied_threads;
  Runtime rt(app, "docs.own");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, /*strict=*/true, /*quiet=*/true);
  rt.add_program_intrinsics(
      [](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "own-any", [](std::span<const se::value_t>) {
          return se::value_t(std::string("any"));
        });
      },
      se::provider_affinity::any);
  rt.add_program_intrinsics(
      [&](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "own-proxied", [&](std::span<const se::value_t>) {
          std::lock_guard<std::mutex> lock(mu);
          proxied_threads.insert(std::this_thread::get_id());
          return se::value_t(std::string("proxied"));
        });
      },
      se::provider_affinity::host_proxied);
  rt.set_root(group({text("own")}));
  rt.set_tick_program("(begin (state-set \"a\" (own-any)) (state-set \"p\" (own-proxied)))");
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  EXPECT_EQ(rt.isolated_group()->opts().affinity, se::group_affinity::any);
  for (int frame = 0; frame < 20; ++frame)
    isolated_frame(app, rt);
  EXPECT_EQ(isolated_value(app, "docs.own.a"), "any");
  EXPECT_EQ(isolated_value(app, "docs.own.p"), "proxied");
  EXPECT_EQ(proxied_threads, std::set<std::thread::id>{frame_thread})
      << "the host_proxied native ran off the frame's thread";

  Runtime other(app, "docs.other");
  MockBackend mb2;
  other.set_backend(&mb2);
  other.set_channel_policy({}, {}, /*strict=*/true, /*quiet=*/true);
  other.add_program_intrinsics( // no kind: host_only
      [](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "own-host",
                                  [](std::span<const se::value_t>) { return se::value_t{}; });
      });
  other.set_root(group({text("other")}));
  ASSERT_NE(other.isolated_group(), nullptr) << other.isolation_reason();
  EXPECT_EQ(other.isolated_group()->opts().affinity, se::group_affinity::host);
  EXPECT_TRUE(other.has_function("own-host"));
  EXPECT_FALSE(other.has_function("own-any")) << "rt's own";
  EXPECT_TRUE(rt.has_function("own-any"));
  EXPECT_FALSE(rt.has_function("own-host")) << "other's own";
}

// AppRuntime::idle() and wait_idle() count an isolated document's group (S1.9): its programs'
// async calls run on its own host, not the app's.
TEST(AriadneIsolatedDocs, IdleAndWaitIdleCountTheDocumentsGroup) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_isolated_idle.ari");
  std::ofstream(doc) << "meta: {min_libcvc: 3.4.0}\n"
                        "channels: []\n"
                        "root:\n  - text: hi\n";
  cvc::app app;
  isolate_documents(app, 0);
  // The call's wait is charged to the action: it waits here for as long as the test holds it.
  cvc::state::instance(app)("ariadne.limits.action_max_time").value(30.0);
  AppRuntime art(app, "ui.docs.idle");
  std::atomic<bool> started{false}, release{false}, finished{false};
  art.register_async_verb("hold-verb", [&] {
    started = true;
    while (!release)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // still running when released
    finished = true;
    return std::string("held");
  });
  art.load(doc.string());
  ASSERT_NE(art.runtime().isolated_group(), nullptr) << art.runtime().isolation_reason();
  std::string how = "running";
  art.run_program("(state-set \"got\" (hold-verb))", [&](const std::string &h) { how = h; });
  for (int i = 0; i < 2500 && !started; ++i) {
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_TRUE(started.load());
  EXPECT_FALSE(art.idle()); // its kernel is in flight on the document's group's host
  release = true;
  art.wait_idle(); // waits for that kernel too
  EXPECT_TRUE(finished.load());
  for (int i = 0; i < 2500 && how == "running"; ++i) {
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_EQ(how, "");
  EXPECT_EQ(isolated_value(app, "ui.docs.idle.got"), "held");
  EXPECT_TRUE(art.idle());
}

// The verbs the core answers from the backend, (clipboard-set TEXT) and (fullscreen ON), drive the
// window and the clipboard, which are the host thread's: in an `any` group they are host_proxied,
// so they run on the frame's thread while a worker pumps the program that calls them, and has?
// still sees them.
TEST(AriadneIsolatedDocs, TheBackendsVerbsRunOnTheFramesThread) {
  namespace se = cvc::state_exec;
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1"); // the group alternates between threads
  cvc::app app;
  isolate_documents(app, 2);
  const std::thread::id frame_thread = std::this_thread::get_id();
  std::mutex mu;
  std::set<std::thread::id> program_threads, backend_threads;
  register_action_intrinsics(
      app,
      [&](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "probe-thread", [&](std::span<const se::value_t>) {
          std::lock_guard<std::mutex> lock(mu);
          program_threads.insert(std::this_thread::get_id());
          return se::value_t{};
        });
      },
      se::provider_affinity::any);
  struct WindowBackend : MockBackend {
    std::mutex *mu = nullptr;
    std::set<std::thread::id> *threads = nullptr;
    bool full = false;
    Capabilities capabilities() const override {
      Capabilities c = MockBackend::capabilities();
      c.clipboard = true;
      c.fullscreen = true;
      return c;
    }
    void saw_thread() {
      std::lock_guard<std::mutex> lock(*mu);
      threads->insert(std::this_thread::get_id());
    }
    bool set_clipboard(cvc::app &, const std::string &) override {
      saw_thread();
      return true;
    }
    bool set_fullscreen(bool on) override {
      saw_thread();
      full = on;
      return true;
    }
    bool is_fullscreen() const override { return full; }
  } wb;
  wb.mu = &mu;
  wb.threads = &backend_threads;
  Runtime rt(app, "docs.window");
  rt.set_backend(&wb);
  rt.set_channel_policy({}, {}, /*strict=*/true, /*quiet=*/true);
  rt.set_root(group({text("window")}));
  rt.set_tick_program(
      "(begin (probe-thread) (state-set \"fs\" (if (fullscreen #t) \"yes\" \"no\")) "
      "(state-set \"cb\" (if (clipboard-set \"x\") \"yes\" \"no\")))");
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  EXPECT_EQ(rt.isolated_group()->opts().affinity, se::group_affinity::any);
  std::string has = "running";
  rt.run_program("(state-set \"has\" (if (and (has? \"fullscreen\") (has? \"clipboard-set\")) "
                 "\"yes\" \"no\"))",
                 [&](const std::string &how) { has = how; });
  for (int frame = 0; frame < 20; ++frame)
    isolated_frame(app, rt);
  EXPECT_EQ(isolated_value(app, "docs.window.fs"), "yes");
  EXPECT_EQ(isolated_value(app, "docs.window.cb"), "yes");
  EXPECT_EQ(has, "");
  EXPECT_EQ(isolated_value(app, "docs.window.has"), "yes");
  EXPECT_TRUE(wb.full);
  EXPECT_EQ(backend_threads, std::set<std::thread::id>{frame_thread})
      << "a backend verb ran off the frame's thread";
  const unsigned threads = app.exec_pool().threads();
  std::printf("pool threads %u; the program ran on %zu thread(s)\n", threads,
              program_threads.size());
  if (threads > 0) // a worker pumped the program in some frames, so the verbs were proxied
    EXPECT_TRUE(std::any_of(program_threads.begin(), program_threads.end(),
                            [&](std::thread::id t) { return t != frame_thread; }));
}

// The notify verbs (master's #1241) mirror the app's feed into its notify.* subtree raw, on the
// caller's thread: in an `any` group they are host_proxied, so they run on the frame's thread while
// a worker pumps the program that calls them. A child it spawns, made on the thread that pumps the
// group, binds them from its parent's notify scope (mount_names is the host thread's), and posts as
// its parent's scope.
TEST(AriadneIsolatedDocs, TheNotifyVerbsRunOnTheFramesThread) {
  namespace se = cvc::state_exec;
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1"); // the group alternates between threads
  cvc::app app;
  isolate_documents(app, 2);
  const std::thread::id frame_thread = std::this_thread::get_id();
  std::mutex mu;
  std::set<std::thread::id> program_threads, feed_threads;
  register_action_intrinsics(
      app,
      [&](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "probe-thread", [&](std::span<const se::value_t>) {
          std::lock_guard<std::mutex> lock(mu);
          program_threads.insert(std::this_thread::get_id());
          return se::value_t{};
        });
      },
      se::provider_affinity::any);
  cvc::state &root = cvc::state::instance(app);
  boost::signals2::scoped_connection conn =
      root(cvc::notify_root).childChanged.connect([&](const std::string &) {
        std::lock_guard<std::mutex> lock(mu);
        feed_threads.insert(std::this_thread::get_id());
      });
  Runtime rt(app, "docs.feed");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, /*strict=*/true, /*quiet=*/true);
  rt.set_root(group({text("feed")}));
  rt.set_tick_program(
      R"S((begin (probe-thread) (notify "tick")
           (if (state-get "spawned") #f
               (begin (state-set "spawned" "1") (spawn "(notify \"from the child\")")))))S");
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  EXPECT_EQ(rt.isolated_group()->opts().affinity, se::group_affinity::any);
  for (int frame = 0; frame < 20; ++frame)
    isolated_frame(app, rt);
  EXPECT_EQ(isolated_value(app, "docs.feed.spawned"), "1");
  bool tick = false, child = false;
  for (const cvc::notification_entry &e : cvc::notifications(app)) {
    tick = tick || e.text == "tick";
    if (e.text == "from the child") {
      child = true;
      EXPECT_EQ(e.path, "docs.feed") << "the child posts as its parent's scope";
    }
  }
  EXPECT_TRUE(tick);
  EXPECT_TRUE(child);
  EXPECT_EQ(feed_threads, std::set<std::thread::id>{frame_thread})
      << "the feed was written off the frame's thread";
  const unsigned threads = app.exec_pool().threads();
  std::printf("pool threads %u; the program ran on %zu thread(s)\n", threads,
              program_threads.size());
  if (threads > 0) // a worker pumped the program in some frames, so the verbs were proxied
    EXPECT_TRUE(std::any_of(program_threads.begin(), program_threads.end(),
                            [&](std::thread::id t) { return t != frame_thread; }));
}

// (file-pick) is async, so it binds as it is in an `any` group rather than proxied: the program
// parks on its own group's host on whichever thread pumps it, and the picker opens on the frame's
// thread (exec_pool::run_on_host). Two picks in one program start in two pumps in a row, which
// CVC_EXEC_FORCE_MOVE puts on two threads, so one starts on a worker where the pool has any.
TEST(AriadneIsolatedDocs, FilePickOpensItsPickerOnTheFramesThread) {
  namespace se = cvc::state_exec;
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1"); // the group alternates between threads
  cvc::app app;
  isolate_documents(app, 2);
  const std::thread::id frame_thread = std::this_thread::get_id();
  std::mutex mu;
  std::set<std::thread::id> start_threads, picker_threads;
  register_action_intrinsics(
      app,
      [&](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "probe-thread", [&](std::span<const se::value_t>) {
          std::lock_guard<std::mutex> lock(mu);
          start_threads.insert(std::this_thread::get_id());
          return se::value_t{};
        });
      },
      se::provider_affinity::any);
  struct PickerBackend : MockBackend {
    std::mutex *mu = nullptr;
    std::set<std::thread::id> *threads = nullptr;
    bool pick_files(const FilePickRequest &, FilePickDone done) override {
      {
        std::lock_guard<std::mutex> lock(*mu);
        threads->insert(std::this_thread::get_id());
      }
      done({memory_file_source("note.txt", "hello")}, std::string());
      return true;
    }
  } pb;
  pb.mu = &mu;
  pb.threads = &picker_threads;
  Runtime rt(app, "docs.picker");
  rt.set_backend(&pb);
  rt.set_channel_policy({}, {}, /*strict=*/true, /*quiet=*/true);
  rt.set_root(group({text("picker")}));
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  EXPECT_EQ(rt.isolated_group()->opts().affinity, se::group_affinity::any);
  for (int run = 0; run < 4; ++run) {
    std::string how = "running";
    // probe-thread runs in the step that starts each pick, so it names the thread each started on.
    rt.run_program(
        "(begin (state-set \"has\" (if (has? \"file-pick\") \"yes\" \"no\"))"
        "  (probe-thread) (set a (nth (file-pick) 0))"
        "  (probe-thread) (set b (nth (file-pick) 0))"
        "  (state-set \"name\" (get-attr b \"name\"))"
        "  (state-set \"size\" (get-attr b \"size\"))"
        "  (state-set \"gone\" (if (and (file-forget (get-attr a \"handle\"))"
        "                               (file-forget (get-attr b \"handle\"))) \"yes\" \"no\")))",
        [&](const std::string &h) { how = h; });
    for (int frame = 0; frame < 50 && how == "running"; ++frame)
      isolated_frame(app, rt);
    ASSERT_EQ(how, "") << "run " << run;
    EXPECT_EQ(isolated_value(app, "docs.picker.has"), "yes");
    EXPECT_EQ(isolated_value(app, "docs.picker.name"), "note.txt");
    EXPECT_EQ(isolated_value(app, "docs.picker.size"), "5");
    EXPECT_EQ(isolated_value(app, "docs.picker.gone"), "yes");
  }
  EXPECT_EQ(picker_threads, std::set<std::thread::id>{frame_thread})
      << "a picker opened off the frame's thread";
  const unsigned threads = app.exec_pool().threads();
  std::printf("pool threads %u; the picks started on %zu thread(s)\n", threads,
              start_threads.size());
  if (threads > 0) // a worker pumped one of each run's two picks: its start went to the host
    EXPECT_TRUE(std::any_of(start_threads.begin(), start_threads.end(),
                            [&](std::thread::id t) { return t != frame_thread; }));
}

// §5.29 (save-url) binds as it is in an `any` group too: its program hands the save to the
// Runtime from whichever thread pumps it, and the drain starts it on the frame's thread, where the
// host's Save dialog is asked. The file is written where the dialog says, and the program learns
// the name and size, never the path.
TEST(AriadneIsolatedDocs, SaveUrlAsksForAPathOnTheFramesThread) {
  namespace fs = std::filesystem;
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1"); // the group alternates between threads
  cvc::app app;
  isolate_documents(app, 2);
  const fs::path dir =
      fs::temp_directory_path() /
      ("cvc_runtime_save_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  std::ofstream(dir / "photo", std::ios::binary) << std::string("GIF89a and the rest", 19);
  const std::thread::id frame_thread = std::this_thread::get_id();
  struct SaverBackend : MockBackend {
    std::set<std::thread::id> threads;
    std::vector<std::string> names;
    fs::path to;
    bool ask_save_path(const SavePathRequest &req, SavePathDone done) override {
      threads.insert(std::this_thread::get_id());
      names.push_back(req.name);
      done((to / ("saved-" + std::to_string(names.size()) + ".gif")).string(), std::string());
      return true;
    }
  } sb;
  sb.to = dir;
  Runtime rt(app, "docs.saver");
  rt.set_backend(&sb);
  rt.set_media_base(dir.string());
  rt.set_channel_policy({}, {}, /*strict=*/true, /*quiet=*/true);
  rt.set_root(group({text("saver")}));
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  EXPECT_EQ(rt.isolated_group()->opts().affinity, cvc::state_exec::group_affinity::any);
  for (int run = 0; run < 3; ++run) {
    std::string how = "running";
    rt.run_program("(begin (state-set \"has\" (if (has? \"save-url\") \"yes\" \"no\"))"
                   "  (set r (save-url \"file://photo\"))"
                   "  (state-set \"ok\" (if (get-attr r \"ok\") \"yes\" \"no\"))"
                   "  (state-set \"name\" (get-attr r \"name\"))"
                   "  (state-set \"size\" (get-attr r \"size\")))",
                   [&](const std::string &h) { how = h; });
    for (int frame = 0; frame < 2000 && how == "running"; ++frame) {
      isolated_frame(app, rt);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(how, "") << "run " << run;
    EXPECT_EQ(isolated_value(app, "docs.saver.has"), "yes");
    EXPECT_EQ(isolated_value(app, "docs.saver.ok"), "yes");
    EXPECT_EQ(isolated_value(app, "docs.saver.name"), "saved-" + std::to_string(run + 1) + ".gif");
    EXPECT_EQ(isolated_value(app, "docs.saver.size"), "19");
    EXPECT_TRUE(fs::exists(dir / ("saved-" + std::to_string(run + 1) + ".gif")));
  }
  EXPECT_EQ(sb.names, (std::vector<std::string>{"photo.gif", "photo.gif", "photo.gif"}));
  EXPECT_EQ(sb.threads, std::set<std::thread::id>{frame_thread})
      << "a Save dialog asked off the frame's thread";
  std::error_code ec;
  fs::remove_all(dir, ec);
}

// A group a move retired still counts for AppRuntime::idle() and wait_idle() while its kernel
// runs: a host waiting before it lets go of what an async function uses waits for that kernel
// too. The move here is a thread-affine declaration over the running document (any to host).
TEST(AriadneIsolatedDocs, IdleAndWaitIdleCountARetiredGroupsCalls) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_isolated_idle_retired.ari");
  std::ofstream(doc) << "meta: {min_libcvc: 3.4.0}\n"
                        "channels: []\n"
                        "root:\n  - text: hi\n";
  cvc::app app;
  isolate_documents(app, 0);
  cvc::state::instance(app)("ariadne.limits.action_max_time").value(30.0);
  AppRuntime art(app, "ui.docs.retired");
  std::atomic<bool> started{false}, release{false}, finished{false};
  art.register_async_verb("hold-verb", [&] {
    started = true;
    while (!release)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // still running when released
    finished = true;
    return std::string("held");
  });
  art.load(doc.string());
  ASSERT_NE(art.runtime().isolated_group(), nullptr) << art.runtime().isolation_reason();
  std::string how = "running";
  art.run_program("(state-set \"got\" (hold-verb))", [&](const std::string &h) { how = h; });
  for (int i = 0; i < 2500 && !started; ++i) {
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_TRUE(started.load());
  art.declare_thread_affine_prefix("ui.docs.retired");
  art.drain(); // the move: the first group is retired, its kernel still running
  ASSERT_NE(art.runtime().isolated_group(), nullptr);
  EXPECT_EQ(art.runtime().isolated_group()->opts().affinity, cvc::state_exec::group_affinity::host);
  EXPECT_EQ(how, "did not complete: the document moved to another group");
  EXPECT_EQ(cvc::state_exec::detail::live_groups(app), 2u);
  EXPECT_FALSE(art.idle()) << "a retired group's kernel is running";
  release = true;
  art.wait_idle(); // waits for the retired group's kernel too
  EXPECT_TRUE(finished.load()) << "wait_idle returned while a retired group's kernel ran";
  art.drain(); // the retired group goes now
  EXPECT_EQ(cvc::state_exec::detail::live_groups(app), 1u);
  EXPECT_TRUE(art.idle());
}

// The isolation rules read the document's init: too (S1-Q6), which AppRuntime::load runs itself:
// a document whose init: alone calls oidc-* stays in group 0, for oidc; the same document with an
// init: that does not is isolated.
TEST(AriadneIsolatedDocs, AnInitThatUsesOidcKeepsTheDocumentInGroupZero) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles docs;
  const auto write_doc = [&docs](const char *name, const std::string &init) {
    const std::filesystem::path p = docs.add(name);
    std::ofstream(p) << "meta: {min_libcvc: 3.4.0}\n"
                        "channels: []\n"
                        "root:\n  - text: hi\n"
                     << "init: " << init << "\n";
    return p.string();
  };
  cvc::app app;
  isolate_documents(app, 0);
  AppRuntime plain(app, "ui.docs.plain");
  plain.load(write_doc("ariadne_isolated_init_plain.ari", "(state-set \"seeded\" 1)"));
  EXPECT_NE(plain.runtime().isolated_group(), nullptr) << plain.runtime().isolation_reason();
  AppRuntime signs_in(app, "ui.docs.oidc");
  signs_in.load(write_doc("ariadne_isolated_init_oidc.ari",
                          "(if (has? \"oidc-sign-in\") (oidc-sign-in \"demo\"))"));
  EXPECT_EQ(signs_in.runtime().isolated_group(), nullptr);
  EXPECT_NE(signs_in.runtime().isolation_reason().find("oidc"), std::string::npos)
      << signs_in.runtime().isolation_reason();
}

// Teardown of an isolated document (S1.10): its processes, a parked action and the child it forked,
// are killed and reaped, and its group goes with the Runtime, so a later frame pump of the app
// finds no group of it.
TEST(AriadneIsolatedDocs, TeardownReapsItsProcessesAndDestroysItsGroup) {
  namespace se = cvc::state_exec;
  cvc::app app;
  isolate_documents(app, 2);
  {
    Runtime rt(app, "docs.down");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({"never"}, {}, true, true); // strict: the channel it waits on is declared
    rt.set_root(group({text("down")}));
    rt.run_program("(begin (set c (fork)) (state-set (if (= c 0) \"child\" \"parent\") \"parked\") "
                   "(msg-recv \"never\"))",
                   [](const std::string &) {});
    for (int frame = 0; frame < 50 && (isolated_value(app, "docs.down.child") != "parked" ||
                                       isolated_value(app, "docs.down.parent") != "parked");
         ++frame)
      isolated_frame(app, rt);
    se::exec_group *group = rt.isolated_group();
    ASSERT_NE(group, nullptr) << rt.isolation_reason();
    EXPECT_EQ(isolated_value(app, "docs.down.child"), "parked");
    EXPECT_EQ(isolated_value(app, "docs.down.parent"), "parked");
    EXPECT_EQ(group->sched().list_processes().size(), 2u);
    EXPECT_EQ(se::detail::live_groups(app), 1u);
  }
  EXPECT_EQ(se::detail::live_groups(app), 0u);
  app.exec_pump_frame(); // its group is no frame group any more
}

// Isolation is decided at load, again for each document a Runtime is given (S1-Q6): a later tree
// with a writable link: hole out of the prefix makes the document ineligible, so it moves to group
// 0 before it is drawn. Its resident is killed and reaped in its group and starts again in group
// 0, and the hole is planted writable, as group 0 runs on the host thread.
TEST(AriadneIsolatedDocs, ALaterDocumentThatIsNotEligibleMovesToGroupZero) {
  namespace se = cvc::state_exec;
  cvc::app app;
  isolate_documents(app, 0);
  {
    Runtime rt(app, "docs.move");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({}, {}, true, true);
    rt.set_root(group({text("first")}));
    rt.set_tick_program("(state-set \"ticked\" \"yes\")");
    se::exec_group *first = rt.isolated_group();
    ASSERT_NE(first, nullptr) << rt.isolation_reason();
    rt.render();
    isolated_frame(app, rt);
    EXPECT_EQ(isolated_value(app, "docs.move.ticked"), "yes");
    EXPECT_EQ(first->sched().list_processes().size(), 1u); // its tick resident
    cvc::state &tree = cvc::state::instance(app);
    tree("docs.move.ticked").value(std::string("no"));
    tree("outside.v").value(std::string("seed")); // a write through a link needs its target
    Widget mount = group({text("module")});
    mount.scope = "mod";
    mount.links = {LinkHole{"out", "/outside.v", true}};
    rt.set_root(group({mount}));
    rt.render(); // placed again, then drawn: the hole is planted in group 0
    EXPECT_EQ(rt.isolated_group(), nullptr);
    EXPECT_FALSE(rt.isolation_reason().empty());
    isolated_frame(app, rt);
    EXPECT_EQ(se::detail::live_groups(app), 0u); // the group it left, idle, went at the drain
    EXPECT_EQ(isolated_value(app, "docs.move.ticked"), "yes"); // started again, in group 0
    tree("docs.move.mod.out").value(std::string("written"));
    EXPECT_EQ(isolated_value(app, "outside.v"), "written");
  }
  EXPECT_EQ(se::detail::live_groups(app), 0u);
}

// R1b-mid S-M2: a thread-affine prefix declared ABOVE the document's prefix makes its group host:
// a write under the document emits childChanged on every ancestor, so the subscriber connected
// there runs on whichever thread writes. Under CVC_EXEC_FORCE_MOVE an `any` group would run it on a
// worker too.
TEST(AriadneIsolatedDocs, AThreadAffinePrefixAboveTheDocumentMakesItHost) {
  namespace se = cvc::state_exec;
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1");
  cvc::app app;
  isolate_documents(app, 2);
  cvc::state &root = cvc::state::instance(app);
  root("scene.doc").value(std::string(""));
  const std::thread::id frame_thread = std::this_thread::get_id();
  std::mutex mu;
  std::set<std::thread::id> slot_threads;
  boost::signals2::scoped_connection conn =
      root("scene").childChanged.connect([&](const std::string &) {
        std::lock_guard<std::mutex> lock(mu);
        slot_threads.insert(std::this_thread::get_id());
      });
  Runtime rt(app, "scene.doc");
  rt.declare_thread_affine_prefix("scene"); // the host's render-thread subscriber sits at "scene"
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, true, true);
  rt.set_root(group({text("c")}));
  rt.set_tick_program("(state-incr \"n\")");
  se::exec_group *g = rt.isolated_group();
  ASSERT_NE(g, nullptr) << rt.isolation_reason();
  for (int f = 0; f < 20; ++f)
    isolated_frame(app, rt);
  std::lock_guard<std::mutex> lock(mu);
  std::printf("the slot at 'scene' ran on %zu thread(s); n = %s\n", slot_threads.size(),
              isolated_value(app, "scene.doc.n").c_str());
  EXPECT_EQ(g->opts().affinity, se::group_affinity::host);
  EXPECT_EQ(slot_threads, std::set<std::thread::id>{frame_thread});
}

// R1b-mid s-m2: a lane's program set after the placement is read by the isolation rules too: an
// on_tick: that waits on oidc's channel moves the document to group 0 (where oidc posts).
TEST(AriadneIsolatedDocs, AProgramSetAfterThePlacementIsScanned) {
  cvc::app app;
  isolate_documents(app, 0);
  Runtime rt(app, "docs.later");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, true, true);
  rt.set_root(group({text("d")}));
  rt.drain();
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  rt.set_tick_program("(state-set \"r\" (msg-recv \"oidc#probe\"))");
  rt.drain();
  EXPECT_EQ(rt.isolated_group(), nullptr) << "an on_tick: on oidc's channel runs isolated";
  EXPECT_NE(rt.isolation_reason().find("oidc"), std::string::npos) << rt.isolation_reason();
}

// R1b-mid s-m3: a stream the document opened before its placement changed goes with it: after the
// move to group 0 a resident there hears the stream's own close, posted to where the document now
// runs, and the old group is gone.
TEST(AriadneIsolatedDocs, AMovedDocumentsStreamPostsWhereItNowRuns) {
  namespace se = cvc::state_exec;
  cvc::app app;
  isolate_documents(app, 0);
  register_stream_intrinsics(app);
  cvc::state &tree = cvc::state::instance(app);
  {
    Runtime rt(app, "docs.pe");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({"streams.cam0.evt"}, {}, true, true);
    rt.set_root(group({text("first")}));
    ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
    std::string how = "running";
    rt.run_program("(state-set \"tok\" (get-attr (stream-open (dict \"id\" \"cam0\" \"w\" 4 \"h\" "
                   "2)) \"token\"))",
                   [&](const std::string &h) { how = h; });
    for (int f = 0; f < 10 && how == "running"; ++f) {
      rt.render();
      isolated_frame(app, rt);
    }
    ASSERT_EQ(how, "");
    ASSERT_FALSE(isolated_value(app, "docs.pe.tok").empty());
    EXPECT_EQ(se::detail::live_groups(app), 1u);
    tree("outside.v").value(std::string("seed"));
    Widget mount = group({text("m")});
    mount.scope = "mod";
    mount.links = {LinkHole{"out", "/outside.v", true}};
    rt.set_root(group({mount})); // a writable hole out of the prefix: group 0
    rt.render();
    ASSERT_EQ(rt.isolated_group(), nullptr);
    rt.set_tick_program("(state-set \"evt\" (msg-recv \"streams.cam0.evt\"))");
    for (int f = 0; f < 3; ++f) {
      rt.render();
      isolated_frame(app, rt);
    }
    how = "running";
    rt.run_program("(state-set \"closed\" (get-attr (stream-close (state-get \"tok\")) \"ok\"))",
                   [&](const std::string &h) { how = h; });
    for (int f = 0; f < 10 && isolated_value(app, "docs.pe.evt") != "closed"; ++f) {
      rt.render();
      isolated_frame(app, rt);
    }
    EXPECT_EQ(how, "");
    EXPECT_EQ(se::detail::live_groups(app), 0u); // the old group, idle, went at a drain
    EXPECT_EQ(isolated_value(app, "docs.pe.closed"), "true");
    EXPECT_EQ(isolated_value(app, "docs.pe.evt"), "closed")
        << "the document's resident never heard its own stream close";
  }
}

// R1b-mid c-m1: a document whose eligibility flips keeps one group at most: each placement change
// destroys the group it leaves, so neither the live groups nor a frame's pumps grow.
TEST(AriadneIsolatedDocs, AnEligibilityThatFlipsKeepsOneGroupAtMost) {
  namespace se = cvc::state_exec;
  cvc::app app;
  isolate_documents(app, 0);
  {
    Runtime rt(app, "docs.flip");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({}, {}, true, true);
    cvc::state::instance(app)("outside.v").value(std::string("seed"));
    std::string trace;
    std::size_t most = 0;
    for (int i = 0; i < 8; ++i) {
      if (i % 2 == 0) {
        rt.set_root(group({text("eligible")}));
      } else {
        Widget mount = group({text("module")});
        mount.scope = "mod";
        mount.links = {LinkHole{"out", "/outside.v", true}};
        rt.set_root(group({mount}));
      }
      rt.render();
      const std::uint64_t before = app.exec_pool().stats().pumps;
      isolated_frame(app, rt);
      const std::uint64_t pumps = app.exec_pool().stats().pumps - before;
      const std::size_t live = se::detail::live_groups(app);
      most = std::max(most, live);
      EXPECT_EQ(live, rt.isolated_group() ? 1u : 0u) << "round " << i;
      EXPECT_LE(pumps, 1u) << "round " << i;
      trace += std::string(rt.isolated_group() ? "G" : "0") + ":live=" + std::to_string(live) +
               ",pumps=" + std::to_string(pumps) + " ";
    }
    std::printf("%s\n", trace.c_str());
    EXPECT_LE(most, 1u);
  }
  EXPECT_EQ(se::detail::live_groups(app), 0u);
}

// R1b-mid s-m4, R1b skeptic m3: a host verb registered after load() but before the first frame
// (nothing of the document runs yet) is bound in an isolated document as in group 0: the
// registration has the placement decided again, and the verb, a host_only one, makes the group
// host.
TEST(AriadneIsolatedDocs, AHostVerbRegisteredBeforeTheFirstFrameIsBound) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_isolated_late_verb.ari");
  std::ofstream(doc) << "meta: {min_libcvc: 3.4.0}\nchannels: []\nroot:\n  - text: late\n";
  cvc::app app;
  isolate_documents(app, 0);
  AppRuntime art(app, "ui.docs.late");
  MockBackend mb;
  art.set_backend(mb);
  art.load(doc.string());
  ASSERT_NE(art.runtime().isolated_group(), nullptr) << art.runtime().isolation_reason();
  EXPECT_EQ(art.runtime().isolated_group()->opts().affinity, cvc::state_exec::group_affinity::any);
  int calls = 0;
  art.register_verb("late-verb", [&] { ++calls; });
  std::string how = "running";
  art.run_program("(late-verb)", [&](const std::string &h) { how = h; });
  for (int i = 0; i < 20 && how == "running"; ++i)
    art.drain();
  EXPECT_EQ(how, "") << "a verb registered after load is not callable in the isolated document";
  EXPECT_EQ(calls, 1);
  ASSERT_NE(art.runtime().isolated_group(), nullptr) << art.runtime().isolation_reason();
  EXPECT_EQ(art.runtime().isolated_group()->opts().affinity, cvc::state_exec::group_affinity::host);
}

// R1b-mid c-m2: AppRuntime::idle() and wait_idle() decide nothing: after a set_root that would move
// the document, neither moves it (nor builds or destroys a group); the next frame does.
TEST(AriadneIsolatedDocs, IdleAndWaitIdleDecideNothing) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_isolated_idle_decides.ari");
  std::ofstream(doc) << "meta: {min_libcvc: 3.4.0}\nchannels: []\nroot:\n  - text: hi\n";
  namespace se = cvc::state_exec;
  cvc::app app;
  isolate_documents(app, 0);
  AppRuntime art(app, "ui.docs.quiet");
  MockBackend mb;
  art.set_backend(mb);
  art.load(doc.string());
  se::exec_group *first = art.runtime().isolated_group();
  ASSERT_NE(first, nullptr) << art.runtime().isolation_reason();
  cvc::state::instance(app)("outside.v").value(std::string("seed"));
  Widget mount = group({text("module")});
  mount.scope = "mod";
  mount.links = {LinkHole{"out", "/outside.v", true}};
  art.set_root(group({mount})); // ineligible from the next decision on
  (void)art.idle();
  art.wait_idle();
  EXPECT_EQ(art.runtime().current_group(), first) << "a query moved the document";
  EXPECT_EQ(se::detail::live_groups(app), 1u);
  art.drain(); // the frame decides: group 0
  EXPECT_EQ(art.runtime().current_group(), nullptr);
  EXPECT_EQ(se::detail::live_groups(app), 0u);
}

// R1b skeptic M1: a move re-points the streams the document owns, and only those. A group-0
// document nested under a moving document's prefix (kept there by a writable hole: its channels no
// longer would, S2-Q16) keeps its stream on group 0, its producer's posts still go to group 0 and
// reach its resident, and after the mover's teardown the stream still names group 0, not a
// destroyed group.
TEST(AriadneIsolatedDocs, AMoveLeavesANestedDocumentsStreamAlone) {
  namespace se = cvc::state_exec;
  namespace sx = cvc::ariadne::stream;
  cvc::app app;
  isolate_documents(app, 0);
  register_stream_intrinsics(app);
  MockBackend mb;
  cvc::state::instance(app)("outside.v").value(std::string("seed"));
  Widget holed = group({text("m")});
  holed.scope = "mod";
  holed.links = {LinkHole{"out", "/outside.v", true}};
  auto outer = std::make_unique<Runtime>(app, "docs.outer");
  outer->set_backend(&mb);
  outer->set_channel_policy({}, {}, true, true);
  outer->set_root(group({holed})); // a writable hole out of its prefix: group 0 first
  outer->set_tick_program("(state-set \"ticked\" \"1\")");
  Runtime inner(app, "docs.outer.inner"); // a writable hole out of its prefix: group 0, always
  inner.set_backend(&mb);
  inner.set_root(group({text("inner"), holed}));
  std::string how = "running";
  inner.run_program(
      "(state-set \"tok\" (get-attr (stream-open (dict \"id\" \"cam\" \"w\" 4 \"h\" 2 "
      "\"heartbeat_hz\" 0)) \"token\"))",
      [&](const std::string &h) { how = h; });
  for (int f = 0; f < 20 && (how == "running" || isolated_value(app, "docs.outer.ticked") != "1");
       ++f) {
    outer->render();
    outer->drain();
    inner.render();
    inner.drain();
  }
  ASSERT_EQ(how, "");
  ASSERT_EQ(outer->isolated_group(), nullptr) << "the outer document should start in group 0";
  ASSERT_EQ(inner.isolated_group(), nullptr) << inner.isolation_reason();
  sx::stream *s =
      document_stream(&inner.document_scope(), isolated_value(app, "docs.outer.inner.tok"));
  ASSERT_NE(s, nullptr);
  se::async_scheduler *const g0 = &app.exec_scheduler();
  ASSERT_EQ(s->scheduler_for_test(), g0);
  outer->set_root(group({text("eligible")})); // the outer document moves to a group of its own
  outer->render();
  se::exec_group *g = outer->isolated_group();
  ASSERT_NE(g, nullptr) << outer->isolation_reason();
  EXPECT_EQ(s->scheduler_for_test(), g0) << "the mover took a nested document's stream";
  // Inner's producer posts a seq, to group 0 still, and inner's resident, started after the move,
  // takes it. (With the router the key's home is the mover's group, whose prefix covers inner's:
  // group 0 passes the post on to it, and it delivers it back to the resident in group 0, S2b.)
  inner.set_tick_program("(state-set \"seq\" (msg-recv \"streams.cam.seq\"))");
  std::thread producer([s] { s->post_seq(7); });
  producer.join();
  for (int f = 0; f < 2000 && isolated_value(app, "docs.outer.inner.seq") != "7"; ++f) {
    outer->drain();
    inner.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(isolated_value(app, "docs.outer.inner.seq"), "7") << "inner's resident missed its seq";
  outer.reset();
  EXPECT_EQ(s->scheduler_for_test(), g0);
}

// R1b skeptic M1: a stream the document owns follows its move whatever scope it was opened under:
// what room-subscribe hands a document (a proxy with its publisher's scope, posting to the caller's
// group, owned through own_document_stream) names group 0 after a move there, not the old group.
TEST(AriadneIsolatedDocs, AStreamTheDocumentOwnsFollowsItsMoveWhateverItsScope) {
  namespace se = cvc::state_exec;
  namespace sx = cvc::ariadne::stream;
  cvc::app app;
  isolate_documents(app, 0);
  MockBackend mb;
  Runtime rt(app, "docs.sub");
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, true, true);
  rt.set_root(group({text("sub")}));
  se::exec_group *g = rt.isolated_group();
  ASSERT_NE(g, nullptr) << rt.isolation_reason();
  sx::stream_params p; // room-media's subscribe_on: the publisher's (scope, id, format)
  p.id = "camera";
  p.root_path = "rooms.r1.peer";
  p.format.kind = sx::frame_kind::video_raw;
  p.format.codec = "rgba8";
  p.format.w = 4;
  p.format.h = 2;
  p.format.stride = 16;
  p.scheduler = &g->sched(); // the caller's group (ictx.host->parking_scheduler())
  const std::string tok = own_document_stream(&rt.document_scope(), sx::stream::open(app, p));
  ASSERT_FALSE(tok.empty());
  sx::stream *s = document_stream(&rt.document_scope(), tok);
  ASSERT_NE(s, nullptr);
  ASSERT_EQ(s->scheduler_for_test(), &g->sched());
  rt.render();
  rt.drain();
  cvc::state::instance(app)("outside.v").value(std::string("seed"));
  Widget holed = group({text("m")});
  holed.scope = "mod";
  holed.links = {LinkHole{"out", "/outside.v", true}};
  rt.set_root(group({holed})); // a move to group 0
  rt.render();
  ASSERT_EQ(rt.isolated_group(), nullptr);
  EXPECT_EQ(s->scheduler_for_test(), &app.exec_scheduler());
  rt.drain(); // the old group, with no call in flight, goes
  EXPECT_EQ(se::detail::live_groups(app), 0u);
}

// R1b skeptic m1: a move does not wait for the old group's calls. The old group is retired, not
// destroyed: the move (one render()) returns while its 1.5 s kernel still runs, the action is told
// it moved, and the retired group goes at a drain once the kernel has ended.
TEST(AriadneIsolatedDocs, AMoveDoesNotWaitForTheOldGroupsCalls) {
  namespace se = cvc::state_exec;
  cvc::app app;
  isolate_documents(app, 0);
  cvc::state::instance(app)("ariadne.limits.action_max_time").value(30.0);
  auto started = std::make_shared<std::atomic<bool>>(false);
  register_action_intrinsics(
      app,
      [started](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        se::async_marshal marshal = [started](std::span<const se::value_t>) -> se::async_kernel {
          return [started](se::async_call &) -> se::value_t {
            started->store(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(1500)); // a slow call
            return se::value_t(std::string("done"));
          };
        };
        se::register_async_fn(env, *ictx.host, "slow-call", marshal);
      },
      se::provider_affinity::any);
  MockBackend mb;
  Runtime rt(app, "docs.slow");
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, true, true);
  rt.set_root(group({text("slow")}));
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  std::string how = "running";
  rt.run_program("(state-set \"r\" (slow-call))", [&](const std::string &h) { how = h; });
  for (int f = 0; f < 500 && !started->load(); ++f) {
    rt.render();
    isolated_frame(app, rt);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_TRUE(started->load());
  cvc::state::instance(app)("outside.v").value(std::string("seed"));
  Widget holed = group({text("m")});
  holed.scope = "mod";
  holed.links = {LinkHole{"out", "/outside.v", true}};
  rt.set_root(group({holed}));
  const auto t0 = std::chrono::steady_clock::now();
  rt.render(); // the move
  const double move_s =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::printf("the move took %.3f s (the old group's kernel runs 1.5 s)\n", move_s);
  EXPECT_EQ(rt.isolated_group(), nullptr);
  EXPECT_LT(move_s, 1.0) << "the move waited for the old group's kernel";
  EXPECT_EQ(how, "did not complete: the document moved to another group");
  EXPECT_EQ(se::detail::live_groups(app), 1u); // retired, its kernel still running
  const auto w0 = std::chrono::steady_clock::now();
  while (se::detail::live_groups(app) != 0 &&
         std::chrono::steady_clock::now() - w0 < std::chrono::seconds(10)) {
    rt.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  std::printf("the retired group went %.3f s after the move\n",
              std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
  EXPECT_EQ(se::detail::live_groups(app), 0u);
}

// R1b skeptic m3: a host verb registered once the document's programs run does not move it (which
// would kill them): a parked action finishes as in group 0, the verb is a NameError in the `any`
// group meanwhile, and the document's next load binds it (its group is then host).
TEST(AriadneIsolatedDocs, AHostVerbRegisteredWhileItRunsBindsAtTheNextLoad) {
  namespace se = cvc::state_exec;
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_isolated_running_verb.ari");
  std::ofstream(doc) << "meta: {min_libcvc: 3.4.0}\nchannels:\n  - wake\nroot:\n  - text: p4\n"
                        "on_tick: (state-set \"t\" 1)\n";
  cvc::app app;
  isolate_documents(app, 0);
  AppRuntime art(app, "ui.docs.p4");
  MockBackend mb;
  art.set_backend(mb);
  art.load(doc.string());
  se::exec_group *g = art.runtime().isolated_group();
  ASSERT_NE(g, nullptr) << art.runtime().isolation_reason();
  ASSERT_EQ(g->opts().affinity, se::group_affinity::any);
  const auto drain_until = [&](const std::string &how) {
    for (int f = 0; f < 50 && how == "running"; ++f)
      art.drain();
  };
  std::string parked = "running";
  art.run_program("(state-set \"got\" (msg-recv \"wake\"))",
                  [&](const std::string &h) { parked = h; });
  for (int f = 0; f < 3; ++f)
    art.drain();
  int calls = 0;
  art.register_verb("p4-verb", [&] { ++calls; });
  art.drain();
  ASSERT_EQ(art.runtime().current_group(), g) << "the late verb moved the running document";
  g->sched().post_message(se::resolve_channel_key("ui.docs.p4", "wake"),
                          se::value_t(std::string("woken")));
  drain_until(parked);
  EXPECT_EQ(parked, "") << "the parked action was killed";
  EXPECT_EQ(isolated_value(app, "ui.docs.p4.got"), "woken");
  std::string late = "running";
  art.run_program("(p4-verb)", [&](const std::string &h) { late = h; });
  drain_until(late);
  EXPECT_EQ(late.rfind("failed: NameError", 0), 0u) << late;
  EXPECT_EQ(calls, 0);
  art.load(doc.string()); // the next load binds it
  ASSERT_NE(art.runtime().isolated_group(), nullptr) << art.runtime().isolation_reason();
  EXPECT_EQ(art.runtime().isolated_group()->opts().affinity, se::group_affinity::host);
  std::string bound = "running";
  art.run_program("(p4-verb)", [&](const std::string &h) { bound = h; });
  drain_until(bound);
  EXPECT_EQ(bound, "");
  EXPECT_EQ(calls, 1);
}

// The contours and point-classes providers are `any` (td 4.9's provider table): an app that
// installs them still isolates a document in an `any` group. Registered without a kind they were
// host_only, and host_only_bindings put every isolated document of such an app in a host group.
// Their natives, the pinned read of a state path included, run on whichever thread pumps the group,
// and their bodies run where a spawned child's env is built, a worker in some frames.
TEST(AriadneIsolatedDocs, ContoursAndPointClassesKeepAnAnyGroup) {
  namespace se = cvc::state_exec;
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1"); // the group alternates between threads
  cvc::app app;
  isolate_documents(app, 2);
  cvc::install_contour_intrinsics(app);
  cvc::install_point_class_intrinsics(app);
  const std::thread::id frame_thread = std::this_thread::get_id();
  std::mutex mu;
  std::set<std::thread::id> threads;
  register_action_intrinsics(
      app,
      [&](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "shapes-probe", [&](std::span<const se::value_t>) {
          std::lock_guard<std::mutex> lock(mu);
          threads.insert(std::this_thread::get_id());
          return se::value_t{};
        });
      },
      se::provider_affinity::any);
  cvc::contour_stack stack;
  stack.add(2, "axon", {0, 0, 1, 0, 1, 1, 0, 1});
  stack.add(3, "axon", {0, 0, 1, 0, 0.5, 1});
  cvc::state::instance(app)("docs.shapes.stack").data(boost::any(stack));
  Runtime rt(app, "docs.shapes");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, /*strict=*/true, /*quiet=*/true);
  rt.set_root(group({text("shapes")}));
  rt.set_tick_program(R"S((begin (shapes-probe)
      (state-set "polygons" (get-attr (contours.info "stack") "polygons"))
      (state-data-set "pc" (point-classes.add nil "seeds" 3 4 5))
      (state-set "points" (get-attr (point-classes.info "pc") "points"))
      (state-set "radius" (get-attr (params.defaults "point-classes.class") "radius"))
      (spawn "(begin (shapes-probe) (state-set \"child\" (get-attr (point-classes.info \"pc\") \"points\")))")))S");
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  EXPECT_EQ(rt.isolation_reason(), "");
  EXPECT_EQ(rt.isolated_group()->opts().affinity, se::group_affinity::any);
  for (int frame = 0; frame < 20; ++frame)
    isolated_frame(app, rt);
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  EXPECT_EQ(rt.isolated_group()->opts().affinity, se::group_affinity::any);
  EXPECT_EQ(isolated_value(app, "docs.shapes.polygons"), "2");
  EXPECT_EQ(isolated_value(app, "docs.shapes.points"), "1");
  EXPECT_EQ(isolated_value(app, "docs.shapes.radius"), "1");
  EXPECT_EQ(isolated_value(app, "docs.shapes.child"), "1");
  const unsigned workers = app.exec_pool().threads();
  std::lock_guard<std::mutex> lock(mu);
  std::printf("pool threads %u; the tick and its children ran on %zu thread(s)\n", workers,
              threads.size());
  if (workers > 0) // a worker pumped the group in some frames: the tick ran there
    EXPECT_TRUE(std::any_of(threads.begin(), threads.end(),
                            [&](std::thread::id t) { return t != frame_thread; }));
}

namespace {

// n^3 voxels: two Gaussian bumps along x over a gentle ramp (segmentation_intrinsics_test's), so
// segment.critical-points has a maximum to seed in each.
cvc::volume two_bumps(cvc::app &app, int n) {
  cvc::volume v(app, cvc::dimension(n, n, n), cvc::Float);
  float *d = reinterpret_cast<float *>(v.data_ptr());
  const double s = n / 6.0, c = n / 2.0, a = n / 4.0, b = 3 * n / 4.0;
  for (int k = 0; k < n; ++k)
    for (int j = 0; j < n; ++j)
      for (int i = 0; i < n; ++i) {
        const double r2 = (j - c) * (j - c) + (k - c) * (k - c);
        const double f = std::exp(-((i - a) * (i - a) + r2) / (2 * s * s)) +
                         std::exp(-((i - b) * (i - b) + r2) / (2 * s * s));
        d[(std::size_t(k) * n + j) * n + i] = float(f + 0.5 + 0.001 * i);
      }
  return v;
}

// A capsule's surface along x, as a geometry of points (skeleton_intrinsics_test's): its skeleton
// is one strand.
cvc::geometry capsule_points(cvc::app &app, int nring, int nalong) {
  const double pi = 3.14159265358979323846, length = 8.0, r = 1.0;
  cvc::geometry g(app);
  const auto add = [&](double x, double y, double z) {
    g.points().push_back(cvc::geometry::point_t{{x, y, z}});
  };
  for (int i = 0; i <= nalong; ++i)
    for (int k = 0; k < nring; ++k) {
      const double t = 2 * pi * (k + 0.37 * (i % 3)) / nring;
      add(length * i / nalong, r * std::cos(t), r * std::sin(t));
    }
  const int ncap = nring / 4;
  for (int side = 0; side < 2; ++side)
    for (int i = 1; i <= ncap; ++i) {
      const double t = (pi / 2) * i / (ncap + 0.5);
      const int nr = std::max(1, int(std::lround(nring * std::cos(t))));
      for (int k = 0; k < nr; ++k) {
        const double u = 2 * pi * (k + 0.21 * i) / nr;
        add(side == 0 ? -r * std::sin(t) : length + r * std::sin(t), r * std::cos(t) * std::cos(u),
            r * std::cos(t) * std::sin(u));
      }
    }
  return g;
}

} // namespace

// The skeleton and segmentation providers stay host_only (td 4.9's provider table): their job
// forms start the job's sliced task on group 0's scheduler from the calling step, which a worker
// pumping an `any` group may not do. So an app that installs either one isolates a document in a
// host group, which only the frame's thread pumps, and the forms work there: the tick parks on its
// group's host while the task runs in group 0, whose on_done settles the call across the two
// groups; -start publishes its keys under the document; job.cancel answers. Before the audit the
// two registered without a kind, which placed the document the same way.
TEST(AriadneIsolatedDocs, SkeletonAndSegmentationKeepAHostGroup) {
  namespace se = cvc::state_exec;
  cvc::app app;
  isolate_documents(app, 2);
  cvc::add_skeleton_intrinsics(app);
  cvc::install_segmentation_intrinsics(app);
  cvc::install_point_class_intrinsics(app); // point-classes.points, to count the seeds
  const std::thread::id frame_thread = std::this_thread::get_id();
  std::mutex mu;
  std::set<std::thread::id> threads;
  register_action_intrinsics(
      app,
      [&](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "jobs-probe", [&](std::span<const se::value_t>) {
          std::lock_guard<std::mutex> lock(mu);
          threads.insert(std::this_thread::get_id());
          return se::value_t{};
        });
      },
      se::provider_affinity::any);
  cvc::state &root = cvc::state::instance(app);
  const cvc::volume vol = two_bumps(app, 16);
  root("docs.jobs.volume").data(boost::any(vol));
  const std::size_t features = cvc::critical_point_seeds(vol).classes.at(0).size();
  // skeleton.compute needs Shewchuk's predicates (CVC_WITH_SHEWCHUK): without them only the
  // placement and the segmentation forms are checked.
  const bool skeletons = cvc::tet_complex_available();
  std::int64_t polylines = -1;
  if (skeletons) {
    const cvc::geometry pts = capsule_points(app, 12, 24);
    root("docs.jobs.points").data(boost::any(pts));
    polylines = cvc::skeletonize(pts).polylines;
  }
  Runtime rt(app, "docs.jobs");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, /*strict=*/true, /*quiet=*/true);
  rt.set_root(group({text("jobs")}));
  // Once: the -start form, job.cancel, the waiting form, then (with skeletons) the -async form.
  std::string tick = R"S((begin (jobs-probe)
      (if (state-get "started") #f
          (begin (state-set "started" "1")
            (state-set "cpid" (segment.critical-points-start "volume" nil "cpjob"))
            (state-set "cancelled" (if (job.cancel -1) "yes" "no"))
            (state-set "features"
                       (length (point-classes.points (segment.critical-points "volume") "feature"))))S";
  if (skeletons)
    tick += R"S(
            (state-set "polylines"
                       (get-attr (await (skeleton.compute-async "points")) "polylines")))S";
  tick += ")))";
  rt.set_tick_program(tick);
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  EXPECT_EQ(rt.isolation_reason(), "");
  EXPECT_EQ(rt.isolated_group()->opts().affinity, se::group_affinity::host);
  const auto done = [&] {
    return !isolated_value(app, "docs.jobs.features").empty() &&
           (!skeletons || !isolated_value(app, "docs.jobs.polylines").empty()) &&
           isolated_value(app, "docs.jobs.cpjob.busy") == "0";
  };
  const auto t0 = std::chrono::steady_clock::now();
  while (!done() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(120)) {
    isolated_frame(app, rt);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  EXPECT_EQ(rt.isolated_group()->opts().affinity, se::group_affinity::host);
  for (const std::string &w : rt.take_reactive_warnings())
    ADD_FAILURE() << w; // the tick resident stopped
  EXPECT_FALSE(isolated_value(app, "docs.jobs.cpid").empty());
  EXPECT_EQ(isolated_value(app, "docs.jobs.cancelled"), "no");
  EXPECT_EQ(isolated_value(app, "docs.jobs.features"), std::to_string(features));
  EXPECT_EQ(isolated_value(app, "docs.jobs.cpjob.busy"), "0")
      << "status: " << isolated_value(app, "docs.jobs.cpjob.status");
  EXPECT_FALSE(root("docs.jobs.cpjob.result").data().empty())
      << "status: " << isolated_value(app, "docs.jobs.cpjob.status");
  if (skeletons)
    EXPECT_EQ(isolated_value(app, "docs.jobs.polylines"), std::to_string(polylines));
  std::printf("skeleton.compute %s\n",
              skeletons ? "checked" : "not checked: built without CVC_WITH_SHEWCHUK");
  std::lock_guard<std::mutex> lock(mu);
  EXPECT_FALSE(threads.empty()) << "the tick never ran";
  for (const std::thread::id t : threads)
    EXPECT_EQ(t, frame_thread) << "a worker pumped the document's host group";
}

// S2a.5 (S2-Q4): the teardown of a document whose group is attached (Ariadne never attaches one,
// S2-Q6, but a host may) is not refused as a held group's: it waits for a worker's pump instead
// (detach_begin), and the group leaves the pool.
TEST(AriadneIsolatedDocs, AnAttachedGroupsTeardownIsNotRefused) {
  cvc::app app;
  isolate_documents(app, 0);
  MockBackend mb;
  auto doc = std::make_unique<Runtime>(app, "docs.attached");
  doc->set_backend(&mb);
  doc->set_channel_policy({}, {}, true, true);
  doc->set_root(group({text("attached")}));
  cvc::state_exec::exec_group *const g = doc->isolated_group();
  if (!g)
    GTEST_SKIP() << "not isolated: " << doc->isolation_reason();
  cvc::exec_pool &pool = app.exec_pool();
  pool.attach(*g);
  ASSERT_TRUE(pool.attached(*g));
  doc.reset();
  EXPECT_EQ(pool.stats().attached, 0u);
}

namespace {

// The teardown death tests' document at `prefix`: one text, its channels open. Each test makes it
// first in the test itself, to skip where it is not isolated, then again in the death test's child.
std::unique_ptr<Runtime> teardown_doc(cvc::app &app, MockBackend &mb, const std::string &prefix,
                                      const std::string &label) {
  auto doc = std::make_unique<Runtime>(app, prefix);
  doc->set_backend(&mb);
  doc->set_channel_policy({}, {}, true, true);
  doc->set_root(group({text(label)}));
  return doc;
}

// A death test's child that does not die as its case expects says why on stderr (the failure
// shows it as the child's output) and exits with a code of its own: 2 when its document is not
// placed as the test itself found it, 4 when the native that tears the victim down never ran, 5
// when the teardown went through. (3 is abort()'s status on Windows.)
[[noreturn]] void child_exit(int code, const std::string &why) {
  std::fprintf(stderr, "death test child, exit %d: %s\n", code, why.c_str());
  std::fflush(stderr);
  std::exit(code);
}

// The end of what refuse_if_held writes (ariadne.cpp), matched whole: no other output of a child
// passes for it.
constexpr const char *kHeldGroupRefused = "holds its group: refused";

} // namespace

// R1b-mid c-m4, R1b skeptic m2: tearing down a document whose group a pump_all holds is refused in
// every build: logged, then aborted before anything is touched. Here a group-0 native, run while
// exec_pump_frame pumps group 0 first, closes an isolated document whose group the same call holds.
TEST(AriadneIsolatedDocsDeathTest, ATeardownInsideAPumpIsRefused) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  {
    cvc::app app;
    isolate_documents(app, 0);
    MockBackend mb;
    const auto doc = teardown_doc(app, mb, "docs.victim", "victim");
    if (!doc->isolated_group())
      GTEST_SKIP() << "not isolated: " << doc->isolation_reason();
  }
  EXPECT_DEATH(
      {
        cvc::app app;
        isolate_documents(app, 0);
        MockBackend mb;
        auto victim = teardown_doc(app, mb, "docs.victim", "victim");
        if (!victim->isolated_group())
          child_exit(2, "not isolated in the child: " + victim->isolation_reason());
        register_action_intrinsics(app, [&](std::shared_ptr<cvc::state_exec::environment> env,
                                            cvc::state_exec::intrinsics_context &) {
          cvc::state_exec::builtins::register_fn(env, "close-victim",
                                                 [&](std::span<const cvc::state_exec::value_t>) {
                                                   victim.reset();
                                                   return cvc::state_exec::value_t{};
                                                 });
        });
        Runtime closer(app, ""); // no prefix: group 0, which exec_pump_frame pumps on its caller
        closer.set_backend(&mb);
        closer.run_program("(close-victim)", [](const std::string &) {});
        closer.drain_begin();
        victim->drain_begin();
        // The victim's group is a frame group: each call holds it. Group 0 gets what is left of
        // the frame's 0.1 s when its turn comes, none once that has passed (the child descheduled
        // on a loaded machine), and goes first in the next frame: so frames until the native ran.
        for (int f = 0; f < 50 && victim; ++f)
          app.exec_pump_frame();
        if (victim)
          child_exit(4, "(close-victim) did not run in 50 frames");
        child_exit(5, "the victim was torn down inside the pump, and no abort");
      },
      kHeldGroupRefused);
}

// R1b skeptic m2: the refusal is by the held group, from any thread: a teardown on another thread
// while the frame thread's pump holds the document's group is refused too.
TEST(AriadneIsolatedDocsDeathTest, ATeardownFromAnotherThreadWhileAPumpHoldsItsGroupIsRefused) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  {
    cvc::app app;
    isolate_documents(app, 0);
    register_action_intrinsics( // as the child's, binding the same name
        app,
        [](std::shared_ptr<cvc::state_exec::environment> env,
           cvc::state_exec::intrinsics_context &) {
          cvc::state_exec::builtins::register_fn(
              env, "hold-the-pump",
              [](std::span<const cvc::state_exec::value_t>) { return cvc::state_exec::value_t{}; });
        },
        cvc::state_exec::provider_affinity::any);
    MockBackend mb;
    const auto doc = teardown_doc(app, mb, "docs.held", "held");
    if (!doc->isolated_group())
      GTEST_SKIP() << "not isolated: " << doc->isolation_reason();
  }
  EXPECT_DEATH(
      {
        cvc::app app;
        isolate_documents(app, 0);
        auto inside = std::make_shared<std::atomic<bool>>(false);
        register_action_intrinsics(
            app,
            [inside](std::shared_ptr<cvc::state_exec::environment> env,
                     cvc::state_exec::intrinsics_context &) {
              cvc::state_exec::builtins::register_fn(
                  env, "hold-the-pump", [inside](std::span<const cvc::state_exec::value_t>) {
                    inside->store(true);
                    for (;;) // the frame thread's pump stays in this step
                      std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    return cvc::state_exec::value_t{};
                  });
            },
            cvc::state_exec::provider_affinity::any);
        MockBackend mb;
        auto victim = teardown_doc(app, mb, "docs.held", "held");
        if (!victim->isolated_group())
          child_exit(2, "not isolated in the child: " + victim->isolation_reason());
        victim->run_program("(hold-the-pump)", [](const std::string &) {});
        victim->drain_begin();
        // Frames until the native runs (a frame whose 0.1 s passed before the victim's group's
        // turn skips it); from then on the frame thread stays in its pump.
        std::thread frame([&app, inside] {
          while (!inside->load())
            app.exec_pump_frame();
        });
        frame.detach();
        while (!inside->load())
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        victim.reset(); // this thread, while the frame thread's pump holds the group
        child_exit(5, "the victim was torn down while another thread's pump held its group, and "
                      "no abort");
      },
      kHeldGroupRefused);
}

// R1b skeptic m2: a teardown that touches no group a pump holds is allowed inside a pump: here an
// isolated host-affinity document's native (pumped on the caller by plain drain(), through the
// pool) destroys a group-0 document that never ran.
TEST(AriadneIsolatedDocsDeathTest, TearingDownAnUnpumpedDocumentInsideAPumpIsAllowed) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  {
    namespace se = cvc::state_exec;
    cvc::app app;
    isolate_documents(app, 0);
    register_action_intrinsics( // as the child's, binding the same name
        app,
        [](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
          se::builtins::register_fn(env, "close-victim",
                                    [](std::span<const se::value_t>) { return se::value_t{}; });
        },
        se::provider_affinity::host_only);
    MockBackend mb;
    const auto doc = teardown_doc(app, mb, "docs.closer", "closer");
    se::exec_group *g = doc->isolated_group();
    if (!g)
      GTEST_SKIP() << "not isolated: " << doc->isolation_reason();
    if (g->opts().affinity != se::group_affinity::host)
      GTEST_SKIP() << "the closer's group is not host-affinity";
  }
  EXPECT_EXIT(
      {
        namespace se = cvc::state_exec;
        cvc::app app;
        isolate_documents(app, 0);
        auto victim = std::make_unique<Runtime>(app, "docs.victim");
        victim->set_root(group({text("victim")}));
        register_action_intrinsics(
            app,
            [&](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
              se::builtins::register_fn(env, "close-victim", [&](std::span<const se::value_t>) {
                victim.reset();
                return se::value_t{};
              });
            },
            se::provider_affinity::host_only);
        MockBackend mb;
        Runtime closer(app, "docs.closer");
        closer.set_backend(&mb);
        closer.set_channel_policy({}, {}, true, true);
        closer.set_root(group({text("closer")}));
        se::exec_group *g = closer.isolated_group();
        if (!g)
          child_exit(2, "not isolated in the child: " + closer.isolation_reason());
        if (g->opts().affinity != se::group_affinity::host)
          child_exit(2, "the closer's group is not host-affinity in the child");
        closer.run_program("(close-victim)", [](const std::string &) {});
        for (int f = 0; f < 5; ++f) {
          closer.render();
          closer.drain();
        }
        if (victim)
          child_exit(4, "(close-victim) did not run in 5 frames");
        std::exit(0);
      },
      ::testing::ExitedWithCode(0), "");
}

// §4.6 input seam: set_key_program submits a resident that receives events posted via post_input,
// reading the delivered event dict with (get-attr event ...). post_input BEFORE drain -> delivered
// this frame (feed-before-drain contract). Keyboard events feed the key resident.
TEST(AriadneInput, KeyProgramReceivesPostedEvent) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_key_program("(begin (state-set \"input.last_key\" (get-attr event \"key\")) "
                     "(state-set \"input.kind\" (get-attr event \"kind\")))");
  InputEvent ev;
  ev.kind = InputEvent::Kind::KeyDown;
  ev.key = "Escape";
  rt.post_input(ev); // submit the key resident + queue the event
  rt.drain();        // pump: resident wakes, binds `event`, writes state
  EXPECT_EQ(cvc::state::instance(app)("input.last_key").value(), "Escape");
  EXPECT_EQ(cvc::state::instance(app)("input.kind").value(), "key_down");
}

// A burst of events in one frame all deliver (FIFO — no coalescing on the input channel): three
// keys posted before one drain, and the resident drains all three (last wins in state).
TEST(AriadneInput, KeyBurstAllDeliveredInOrder) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_key_program("(state-set \"input.last_key\" (get-attr event \"key\"))");
  for (const char *k : {"A", "B", "C"}) {
    InputEvent ev;
    ev.kind = InputEvent::Kind::KeyDown;
    ev.key = k;
    rt.post_input(ev);
  }
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("input.last_key").value(), "C"); // all three ran, last wins
}

// Mouse events feed the pointer resident (a separate channel/handler); the body reads coords.
TEST(AriadneInput, PointerProgramReceivesMouseEvent) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  // state-set coerces a scalar to string, so the int button stores as "1".
  rt.set_pointer_program("(begin (state-set \"ptr.kind\" (get-attr event \"kind\")) "
                         "(state-set \"ptr.btn\" (get-attr event \"button\")))");
  InputEvent ev;
  ev.kind = InputEvent::Kind::MouseButtonDown;
  ev.button = 1;
  ev.x = 10.0f;
  ev.y = 20.0f;
  rt.post_input(ev);
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("ptr.kind").value(), "mouse_button_down");
  EXPECT_EQ(cvc::state::instance(app)("ptr.btn").value(), "1");
}

// on_signal: a signal the host routes through post_signal wakes the document's signal resident with
// {kind, signal, source}. With no program set, post_signal says so (false) and the host applies the
// default; with one, it returns true and the program runs in the next drain, never before.
TEST(AriadneInput, SignalProgramReceivesPostedSignal) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  EXPECT_FALSE(rt.has_signal_program());
  EXPECT_FALSE(rt.post_signal("SIGINT", "terminal")); // nobody handles it: the host's default
  rt.set_signal_program("(begin (state-set \"sig.name\" (get-attr event \"signal\")) "
                        "(state-set \"sig.kind\" (get-attr event \"kind\")) "
                        "(state-set \"sig.source\" (get-attr event \"source\")))");
  EXPECT_TRUE(rt.has_signal_program());
  EXPECT_TRUE(rt.post_signal("SIGINT", "terminal"));
  EXPECT_NE(cvc::state::instance(app)("sig.name").value(), "SIGINT"); // not run yet
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("sig.name").value(), "SIGINT");
  EXPECT_EQ(cvc::state::instance(app)("sig.kind").value(), "signal");
  EXPECT_EQ(cvc::state::instance(app)("sig.source").value(), "terminal");
  // Every signal arrives (no coalescing), each its own activation.
  EXPECT_TRUE(rt.post_signal("SIGQUIT"));
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("sig.name").value(), "SIGQUIT");
  EXPECT_EQ(cvc::state::instance(app)("sig.source").value(), "host");
  rt.set_signal_program(""); // clearing it hands signals back to the host
  EXPECT_FALSE(rt.post_signal("SIGINT"));
}

// §4.6 widget-level on_click: any widget can carry an on_click program; the walk enqueues it when
// the backend reports the item was clicked (Backend::item_clicked -> ImGui::IsItemClicked natively
// and on wasm). Fired like a Button's on: (queued in render(), run in drain()) — NOT the SDL
// document-level stream. This is the natively-working widget input path.
TEST(AriadneInput, WidgetOnClickFiresWhenBackendReportsClick) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget t = text("Clickable");
  t.on_click = "(state-set \"widget.clicked\" \"yes\")";
  rt.set_root(group({t}));
  // No click reported -> on_click must NOT fire.
  mb.item_clicked_flag = false;
  rt.render();
  rt.drain();
  EXPECT_NE(cvc::state::instance(app)("widget.clicked").value(), "yes");
  // Click reported -> render() enqueues on_click, drain() runs it.
  mb.item_clicked_flag = true;
  rt.render();
  EXPECT_NE(cvc::state::instance(app)("widget.clicked").value(), "yes"); // never inside render()
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("widget.clicked").value(), "yes");
}

// §10.2 a tooltip with options reaches the backend through set_tooltip_styled, its colours read
// from their keys each frame and its picture named from its bind: key, looked up only while the
// tooltip can show. One with no options is set_tooltip, as before.
namespace {
struct StyledTipBackend : MockBackend {
  std::vector<std::pair<std::string, TooltipOptions>> styled;
  void set_tooltip_styled(const char *t, const TooltipOptions &o) override {
    styled.emplace_back(t ? t : "", o);
  }
};
} // namespace

TEST(AriadneRuntime, ATooltipsOptionsAreResolvedEachFrame) {
  cvc::app app;
  Runtime rt(app, "");
  StyledTipBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("tip_colour").value("1,0,0");
  cvc::state::instance(app)("pic_key").value("avatar");
  Widget styled = text("Styled");
  styled.tooltip = "hello";
  styled.tooltip_spec.look.max_width.value = 240.0f;
  styled.tooltip_spec.look.pad_x = styled.tooltip_spec.look.pad_y = 6.0f;
  styled.tooltip_spec.color_src = "tip_colour";
  styled.tooltip_spec.image_src = "fallback";
  styled.tooltip_spec.image_bind = "pic_key";
  Widget plain = text("Plain");
  plain.tooltip = "just words";
  rt.set_root(group({styled, plain}));

  mb.item_hovered_flag = true;
  rt.render();
  EXPECT_TRUE(mb.saw("tooltip:just words")) << "no options: set_tooltip, as before";
  ASSERT_EQ(mb.styled.size(), 1u);
  EXPECT_EQ(mb.styled[0].first, "hello");
  const TooltipOptions &o = mb.styled[0].second;
  EXPECT_FLOAT_EQ(o.max_width.value, 240.0f);
  EXPECT_FLOAT_EQ(o.pad_x, 6.0f);
  ASSERT_TRUE(o.color.set) << "read from tip_colour";
  EXPECT_FLOAT_EQ(o.color.rgb[0], 1.0f);
  EXPECT_FLOAT_EQ(o.color.rgb[1], 0.0f);
  EXPECT_EQ(o.image, "avatar") << "bind: names the picture, over src:";
  EXPECT_DOUBLE_EQ(o.image_scale, 1.0) << "a published image's pixels are px";

  // The key changes: the next frame follows it.
  cvc::state::instance(app)("tip_colour").value("0,0,1");
  cvc::state::instance(app)("pic_key").value("badge");
  mb.styled.clear();
  rt.render();
  ASSERT_EQ(mb.styled.size(), 1u);
  EXPECT_FLOAT_EQ(mb.styled[0].second.color.rgb[2], 1.0f);
  EXPECT_FLOAT_EQ(mb.styled[0].second.color.rgb[0], 0.0f);
  EXPECT_EQ(mb.styled[0].second.image, "badge");

  // Not hovered: the picture is not looked up (a URI would not be fetched); the text still goes,
  // for the backend to show or not.
  mb.item_hovered_flag = false;
  mb.styled.clear();
  rt.render();
  ASSERT_EQ(mb.styled.size(), 1u);
  EXPECT_TRUE(mb.styled[0].second.image.empty());
}

// §4.6 widget-level on_hover: the CONTINUOUS counterpart of on_click — the walk enqueues on_hover
// every frame the backend reports the item hovered (Backend::item_hovered -> ImGui::IsItemHovered).
// Uses the bare-name host-handler seam (no state_exec needed) and counts invocations to prove it
// fires only while hovered AND re-fires each frame (continuous, not a one-shot latch).
TEST(AriadneInput, WidgetOnHoverFiresContinuouslyWhileHovered) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  int hovers = 0;
  rt.on("hovered", [&] { ++hovers; });
  Widget t = text("Hoverable");
  t.on_hover = "hovered"; // bare name -> host handler
  rt.set_root(group({t}));
  // Not hovered -> on_hover must NOT fire.
  mb.item_hovered_flag = false;
  rt.render();
  rt.drain();
  EXPECT_EQ(hovers, 0);
  // Hovered -> fires; being continuous, each subsequent frame while still hovered fires AGAIN.
  mb.item_hovered_flag = true;
  rt.render();
  rt.drain();
  EXPECT_EQ(hovers, 1);
  rt.render();
  rt.drain();
  EXPECT_EQ(hovers, 2);
  // Leaving the item stops it firing.
  mb.item_hovered_flag = false;
  rt.render();
  rt.drain();
  EXPECT_EQ(hovers, 2);
}

// §4.6 widget-level on_drag: continuous while the item is actively dragged (Backend::item_dragged
// -> ImGui IsItemActive() && IsMouseDragging()). Same enqueue/drain path as on_click/on_hover.
TEST(AriadneInput, WidgetOnDragFiresWhileDragged) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  int drags = 0;
  rt.on("dragging", [&] { ++drags; });
  Widget t = text("Draggable");
  t.on_drag = "dragging"; // bare name -> host handler
  rt.set_root(group({t}));
  // Not dragged -> on_drag must NOT fire.
  mb.item_dragged_flag = false;
  rt.render();
  rt.drain();
  EXPECT_EQ(drags, 0);
  // Dragged -> render() enqueues, drain() runs; continuous while the drag is active.
  mb.item_dragged_flag = true;
  rt.render();
  rt.drain();
  EXPECT_EQ(drags, 1);
  rt.render();
  rt.drain();
  EXPECT_EQ(drags, 2);
}

// §4.6 on_drag_start / on_drag_end: one-shot EDGE handlers (item activate / deactivate). Bare-name
// host-handler seam, so no state_exec needed; each fires exactly on its edge frame.
TEST(AriadneInput, WidgetOnDragStartEndFireOnEdges) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  int starts = 0, ends = 0;
  rt.on("dstart", [&] { ++starts; });
  rt.on("dend", [&] { ++ends; });
  Widget t = text("Draggable");
  t.on_drag_start = "dstart";
  t.on_drag_end = "dend";
  rt.set_root(group({t}));
  rt.render();
  rt.drain();
  EXPECT_EQ(starts, 0);
  EXPECT_EQ(ends, 0);
  // drag-start edge
  mb.item_drag_started_flag = true;
  rt.render();
  rt.drain();
  mb.item_drag_started_flag = false;
  EXPECT_EQ(starts, 1);
  EXPECT_EQ(ends, 0);
  // drag-end edge
  mb.item_drag_ended_flag = true;
  rt.render();
  rt.drain();
  mb.item_drag_ended_flag = false;
  EXPECT_EQ(starts, 1);
  EXPECT_EQ(ends, 1);
}

// §4.6 event scope: a widget POINTER handler that is a PROGRAM runs with an `event` dict bound to
// the item's pointer coords, read with (get-attr event "..."). Assert on button (int -> a stable
// string), like the on_pointer test, to avoid double-format brittleness.
TEST(AriadneInput, WidgetPointerProgramReceivesEventScope) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.ptr_x = 7;
  mb.ptr_y = 9;
  mb.ptr_button = 2;
  Widget t = text("Clickable");
  t.on_click = "(begin (state-set \"ev.btn\" (get-attr event \"button\")) "
               "(state-set \"ev.has_x\" (if (>= (get-attr event \"x\") 0) \"yes\" \"no\")))";
  rt.set_root(group({t}));
  mb.item_clicked_flag = true;
  rt.render();
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("ev.btn").value(), "2");     // the event dict was delivered
  EXPECT_EQ(cvc::state::instance(app)("ev.has_x").value(), "yes"); // and x is readable (7 >= 0)
}

// §raster viewer: an image widget resolves its image name (a static src, or a bound key that a
// combo can switch) and hands it to the backend's draw_image; a backend that can't draw an image
// (no GL / terminal) returns false and the core shows the name as text.
TEST(AriadneRuntime, ImageWidgetResolvesNameAndFallsBackToText) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.draw_image_ret = true; // the backend draws it
  rt.set_root(group({image_widget("Map", "belief")}));
  rt.render();
  EXPECT_EQ(mb.last_image, "belief"); // the static src name
  // A bound key selects the image (a combo would write it), overriding src.
  cvc::state::instance(app)("raster.layer").value(std::string("risk"));
  Widget im = image_widget("Map", "belief");
  im.bind = "raster.layer";
  rt.set_root(group({im}));
  rt.render();
  EXPECT_EQ(mb.last_image, "risk"); // the bound name wins
  // A backend that cannot draw an image -> the core shows the name as text.
  mb.draw_image_ret = false;
  rt.set_root(group({image_widget("Map", "gone")}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_value:Map=gone"));
}

// The host-intrinsic seam: a host binds a native fn `(host-bump)` into the program lanes, and a
// program on: calls it — so a .ari program can invoke a host capability (e.g. a nav verb) inline.
TEST(AriadneAction, HostIntrinsicCallableFromProgram) {
  namespace se = cvc::state_exec;
  int calls = 0;
  cvc::app app;
  register_action_intrinsics(
      app, [&calls](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "host-bump", [&calls](std::span<const se::value_t>) {
          ++calls;
          return se::value_t{}; // nil
        });
      });
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget b = button("Go", "(host-bump)"); // a program on: that calls the host intrinsic
  rt.set_root(group({b}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  EXPECT_EQ(calls, 1);       // the host fn ran from the .ari program
  EXPECT_TRUE(rt.take_reactive_warnings().empty()); // ran cleanly (the symbol resolved)
}

// A broken program action fails SAFE: it never throws out of drain(), and it surfaces a one-time
// warning (mirroring the read-lane's fail-safe policy) rather than silently doing nothing.
TEST(AriadneAction, ProgramOnBrokenWarnsOnceNoThrow) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget b = button("Bad", "(state-set \"x\""); // unbalanced -> parse error
  rt.set_root(group({b}));
  mb.button_click = true;
  rt.render();
  rt.drain(); // must not throw
  const std::vector<std::string> warns = rt.take_reactive_warnings();
  ASSERT_FALSE(warns.empty());
  EXPECT_NE(warns[0].find("on:"), std::string::npos);
}

TEST(AriadneRuntime, CheckboxCommitWritesState) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.checkbox_ret = BoolEdit{true, true, true}; // changed + committed, value true
  rt.set_root(group({checkbox("Wire", "demo.w", false)}));
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("demo.w").value(), "1");
}

TEST(AriadneRuntime, UncommittedEditDoesNotWriteState) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("demo.w").value(0);
  mb.checkbox_ret = BoolEdit{true, false, true}; // changed but NOT committed
  rt.set_root(group({checkbox("Wire", "demo.w", false)}));
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("demo.w").value(), "0"); // unchanged
}

TEST(AriadneRuntime, SliderReadsLiveStateNotDefault) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("demo.n").value(42);
  rt.set_root(group({slider_int("N", "demo.n", 0, 100, 5)}));
  rt.render();
  EXPECT_TRUE(mb.saw("slider_int:N=42")); // the state value, not the widget default 5
}

// A slider writes its key on every change while it is dragged; with commit: release, only when the
// drag ends.
TEST(AriadneRuntime, SliderWritesWhileDraggedUnlessCommitOnRelease) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget held = slider_int("Held", "demo.held", 0, 100, 5);
  held.commit_on_release = true;
  rt.set_root(group({slider_int("N", "demo.n", 0, 100, 5), held}));
  mb.slider_int_ret = IntEdit{true, false, 37}; // mid-drag: changed, not yet released
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("demo.n").value(), "37");
  EXPECT_EQ(cvc::state::instance(app)("demo.held").value(), "5"); // the seed, not the drag
  mb.slider_int_ret = IntEdit{false, true, 40};                   // released
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("demo.held").value(), "40");
}

// range: key: a slider's range is its key's "min" and "max" properties (a parameter table's, or
// what a node keeps there), read each frame, each falling back to lo: / hi: while the key has none.
TEST(AriadneRuntime, SliderRangeFromTheKeysProperties) {
  struct RangeBackend : MockBackend {
    std::map<std::string, std::pair<double, double>> range;
    IntEdit slider_int(const char *l, const char *k, int cur, int lo, int hi) override {
      range[l] = {lo, hi};
      return MockBackend::slider_int(l, k, cur, lo, hi);
    }
    DoubleEdit slider_double(const char *l, const char *k, double cur, double lo, double hi,
                             const char *fmt) override {
      range[l] = {lo, hi};
      return MockBackend::slider_double(l, k, cur, lo, hi, fmt);
    }
  };
  cvc::app app;
  Runtime rt(app, "");
  RangeBackend mb;
  rt.set_backend(&mb);
  Widget plane = slider_int("Plane", "grid.slice.z", 0, 100, 0);
  plane.range_from_key = true;
  Widget scale = slider_float("Scale", "grid.scale", 0.0, 1.0, 0.5);
  scale.range_from_key = true;
  rt.set_root(group({plane, scale, slider_int("Fixed", "grid.fixed", 0, 100, 0)}));
  rt.render();
  EXPECT_EQ(mb.range["Plane"], std::make_pair(0.0, 100.0)) << "no properties yet: lo: and hi:";
  cvc::state &z = cvc::state::instance(app)("grid.slice.z");
  z.property("min", "0");
  z.property("max", "63");
  cvc::state::instance(app)("grid.scale").property("max", "10");
  cvc::state::instance(app)("grid.fixed").property("max", "7");
  rt.render();
  EXPECT_EQ(mb.range["Plane"], std::make_pair(0.0, 63.0));
  EXPECT_EQ(mb.range["Scale"], std::make_pair(0.0, 10.0)) << "max from the key, min from lo:";
  EXPECT_EQ(mb.range["Fixed"], std::make_pair(0.0, 100.0)) << "without range: key, lo: and hi:";
  z.property("max", "127"); // the node loaded a bigger volume
  rt.render();
  EXPECT_EQ(mb.range["Plane"], std::make_pair(0.0, 127.0));
}

// Key names compare across spellings: SDL's ("Left Shift", "Space", "PageDown") and VTK's
// ("Shift_L", "space", "Next"); letters fold to lower case.
TEST(AriadneKeys, CanonicalNamesMatchAcrossSpellings) {
  EXPECT_EQ(canonical_key("Left Shift"), canonical_key("Shift_L"));
  EXPECT_EQ(canonical_key("Space"), canonical_key("space"));
  EXPECT_EQ(canonical_key("PageDown"), canonical_key("Next"));
  EXPECT_EQ(canonical_key("PageUp"), canonical_key("Prior"));
  EXPECT_EQ(canonical_key("Left Ctrl"), canonical_key("Control_L"));
  EXPECT_EQ(canonical_key("W"), canonical_key("w"));
  EXPECT_NE(canonical_key("Left"), canonical_key("Right"));
  EXPECT_EQ(canonical_key(","), canonical_key("comma"));
  EXPECT_EQ(canonical_key(","), canonical_key("Comma"));
  EXPECT_EQ(canonical_key("/"), canonical_key("slash"));
  EXPECT_EQ(canonical_key("\\"), canonical_key("backslash"));
  EXPECT_EQ(canonical_key("["), canonical_key("bracketleft"));
  EXPECT_EQ(canonical_key("`"), canonical_key("grave"));
  EXPECT_EQ(canonical_key("Keypad 1"), canonical_key("KP_1"));
  EXPECT_EQ(canonical_key("Keypad +"), canonical_key("KP_Add"));
  EXPECT_EQ(canonical_key("Keypad Enter"), canonical_key("KP_Enter"));
  EXPECT_EQ(canonical_key("Numlock"), canonical_key("Num_Lock"));
  EXPECT_EQ(canonical_key("PrintScreen"), canonical_key("Print"));
  EXPECT_NE(canonical_key("Keypad 1"), canonical_key("1"));
  EXPECT_NE(canonical_key("Keypad -"), canonical_key("-"));
  EXPECT_EQ(canonical_key("_"), canonical_key("underscore"));
  EXPECT_NE(canonical_key("_"), "") << "not a key with no name";
  EXPECT_EQ(canonical_key("+"), canonical_key("plus"));
  EXPECT_EQ(canonical_key("<"), canonical_key("less"));
  EXPECT_EQ(canonical_key("'"), canonical_key("quoteright")) << "VTK's Win32 / Cocoa name";
  EXPECT_EQ(canonical_key("`"), canonical_key("quoteleft"));
  EXPECT_EQ(join_keys({"Right", ","}), "Right, Comma") << "a document's comma default";
  EXPECT_TRUE(key_matches(join_keys({"Right", ","}), ","));
  EXPECT_EQ(stored_key_name(","), "Comma") << "a comma would split the stored keys";
  EXPECT_EQ(stored_key_name("Right"), "Right");
  EXPECT_EQ(stored_key_name(""), "");
  EXPECT_EQ(join_keys({"Right", "PageDown"}), "Right, PageDown");
  EXPECT_EQ(split_keys(" Right ,PageDown,, "), (std::vector<std::string>{"Right", "PageDown"}));
  EXPECT_TRUE(key_matches("Right, PageDown", "Next"));
  EXPECT_FALSE(key_matches("Right, PageDown", "Left"));
  EXPECT_FALSE(key_matches("", "Left"));
}

// A key down that matches a binding runs its action in the next drain; with the Keys window open
// and its capture naming the binding, the next key down becomes its key instead (and runs
// nothing), and Escape keeps the old one. Closing the window drops a capture still waiting.
TEST(AriadneRuntime, KeyBindingsRunTheirActionAndRebind) {
  cvc::app app;
  Runtime rt(app, "ui.k");
  MockBackend mb;
  rt.set_backend(&mb);
  auto &st = cvc::state::instance(app);
  st("ui.k.n").value(0);
  st("ui.k.keys.next").value(std::string("Right, PageDown"));
  rt.set_key_bindings({{"next",
                        "Next",
                        "",
                        {"Right", "PageDown"},
                        "(state-set \"n\" (+ (int (state-get \"n\")) 1))",
                        ""}});
  const auto press = [&](const std::string &key, bool down = true) {
    InputEvent e;
    e.kind = down ? InputEvent::Kind::KeyDown : InputEvent::Kind::KeyUp;
    e.key = key;
    rt.post_input(e);
    rt.drain();
  };
  press("Right");
  EXPECT_EQ(st("ui.k.n").value(), "1");
  press("Next"); // VTK's name for PageDown
  EXPECT_EQ(st("ui.k.n").value(), "2");
  press("Right", /*down=*/false);
  press("Left");
  EXPECT_EQ(st("ui.k.n").value(), "2") << "a key up, and an unbound key, run nothing";

  const std::string capture = "ui.k.tree.ariadne_keys.capture",
                    open = "ui.k.tree.ariadne_keys.open";
  st(open).value(1);
  st(capture).value(std::string("next")); // the Keys window's Change
  press("");
  EXPECT_EQ(st(capture).value(), "next") << "a key with no name: still waiting";
  press("Up");
  EXPECT_EQ(st("ui.k.keys.next").value(), "Up");
  EXPECT_EQ(st(capture).value(), "");
  EXPECT_EQ(st("ui.k.n").value(), "2") << "the captured key is not a press";
  press("Right");
  EXPECT_EQ(st("ui.k.n").value(), "2");
  press("Up");
  EXPECT_EQ(st("ui.k.n").value(), "3");

  st(capture).value(std::string("next"));
  press("Escape");
  EXPECT_EQ(st("ui.k.keys.next").value(), "Up") << "Escape keeps the old key";
  EXPECT_EQ(st(capture).value(), "");

  st(capture).value(std::string("next"));
  press(",");
  EXPECT_EQ(st("ui.k.keys.next").value(), "Comma") << "the comma key, stored so it can't split";
  press(",");
  EXPECT_EQ(st("ui.k.n").value(), "4") << "and it is the binding's key";

  st(capture).value(std::string("next"));
  st(open).value(0); // the user closed the Keys window instead
  press("Space");
  EXPECT_EQ(st("ui.k.keys.next").value(), "Comma") << "a closed window takes no key";
  EXPECT_EQ(st(capture).value(), "") << "and drops the capture";
  st(open).value(1);
  press("Space");
  EXPECT_EQ(st("ui.k.keys.next").value(), "Comma") << "reopened, it waits for a new Change";
}

// A document's key bindings live beside its other state, not among the Keys window's: a binding
// named `capture` is the document's own.
TEST(AriadneRuntime, ABindingNamedCaptureIsTheDocuments) {
  cvc::app app;
  Runtime rt(app, "ui.k");
  MockBackend mb;
  rt.set_backend(&mb);
  auto &st = cvc::state::instance(app);
  st("ui.k.n").value(0);
  st("ui.k.keys.capture").value(std::string("C"));
  rt.set_key_bindings({{"capture", "", "", {"C"}, "(state-set \"n\" 7)", ""}});
  EXPECT_FALSE(rt.key_capture_pending());
  InputEvent e;
  e.kind = InputEvent::Kind::KeyDown;
  e.key = "C";
  rt.post_input(e);
  rt.drain();
  EXPECT_EQ(st("ui.k.n").value(), "7");
}

// A group with an id scopes its children's identities, as a window does.
TEST(AriadneRuntime, GroupIdScopesItsChildren) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget a = group({button("Change", "a")});
  a.id = "row_a";
  rt.set_root(group({a, group({button("Change", "b")})}));
  rt.render();
  const auto at = [&](const std::string &e) {
    return std::find(mb.log.begin(), mb.log.end(), e) - mb.log.begin();
  };
  EXPECT_LT(at("push_id:row_a"), at("button:Change"));
  EXPECT_LT(at("button:Change"), at("pop_id"));
  EXPECT_EQ(std::count(mb.log.begin(), mb.log.end(), "push_id:row_a"), 1);
}

TEST(AriadneRuntime, PrefixResolvesRelativeBinds) {
  cvc::app app;
  Runtime rt(app, "ui.demo"); // relative binds splice onto this
  MockBackend mb;
  rt.set_backend(&mb);
  mb.checkbox_ret = BoolEdit{true, true, true};
  rt.set_root(group({checkbox("W", "wire", false)}));
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.wire").value(), "1");
}

TEST(AriadneRuntime, AbsoluteBindEscapesThePrefix) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.checkbox_ret = BoolEdit{true, true, true};
  rt.set_root(group({checkbox("W", "/global.flag", false)})); // leading '/' = app-root-absolute
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("global.flag").value(), "1");
}

TEST(AriadneRuntime, GridDispatchesBeginGridAndCells) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget g;
  g.kind = Kind::Group;
  g.layout.kind = LayoutKind::Grid;
  g.layout.col_widths = {{Unit::Px, 10}, {Unit::Px, 10}};
  g.children = {text("a"), text("b")};
  rt.set_root(group({g}));
  rt.render();
  EXPECT_TRUE(mb.saw("begin_grid:cols=2"));
  EXPECT_EQ(mb.times("next_cell"), 2); // one per child
  EXPECT_TRUE(mb.saw("end_grid"));
  EXPECT_TRUE(mb.saw("text_line:a"));
  EXPECT_TRUE(mb.saw("text_line:b"));
}

// --- Kind::Table --------------------------------------------------------------------------------

namespace {
// A three-column table "t": name and size sort, the first column does not; two rows of cells.
Widget sample_table(std::string rows = "2", std::string bind = std::string(),
                    std::string on = std::string()) {
  return table("t",
               {TableColumn{"", Track{Unit::Px, 64.0f}, ""},
                TableColumn{"name", Track{Unit::Px, 200.0f}, "name"},
                TableColumn{"size", Track{}, "size"}},
               std::move(rows), {text("open{i}"), text("name{i}"), text("size{i}")},
               std::move(bind), std::move(on));
}
std::string state_value(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}
std::ptrdiff_t log_at(const MockBackend &mb, const std::string &s) {
  const auto it = std::find(mb.log.begin(), mb.log.end(), s);
  return it == mb.log.end() ? -1 : it - mb.log.begin();
}
} // namespace

// One grid for the whole table: the header's cells, then rows x columns cells, each row under its
// own id with {i} the row.
TEST(AriadneTable, OneGridHoldsTheHeaderAndEveryRow) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({sample_table()}));
  rt.render();
  EXPECT_EQ(mb.times("begin_grid:cols=3"), 1) << ::testing::PrintToString(mb.log);
  EXPECT_EQ(mb.times("end_grid"), 1);
  EXPECT_EQ(mb.times("next_cell"), 3 + 2 * 3) << "the header, then two rows of three";
  ASSERT_EQ(mb.grid_ids.size(), 1u);
  EXPECT_EQ(mb.grid_ids[0], "t");
  EXPECT_TRUE(mb.saw("table_header::0"));
  EXPECT_TRUE(mb.saw("table_header:name:0:s"));
  EXPECT_TRUE(mb.saw("table_header:size:0:s"));
  for (const char *cell : {"open0", "name0", "size0", "open1", "name1", "size1"})
    EXPECT_TRUE(mb.saw(std::string("text_line:") + cell)) << cell;
  // In order: the header, row 0 under its id, row 1 under its id.
  const std::ptrdiff_t header = log_at(mb, "table_header:size:0:s"), row0 = log_at(mb, "push_id:0"),
                       first = log_at(mb, "text_line:open0"), row1 = log_at(mb, "push_id:1"),
                       last = log_at(mb, "text_line:size1");
  EXPECT_LT(header, row0);
  EXPECT_LT(row0, first);
  EXPECT_LT(first, row1);
  EXPECT_LT(row1, last);
  EXPECT_LT(last, log_at(mb, "end_grid"));
}

// A hidden cell keeps its cell (drawn empty), so the cells after it stay in their columns; a
// table with fewer cells than columns leaves the rest empty.
TEST(AriadneTable, AHiddenCellKeepsItsSlot) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget t = sample_table();
  t.children[1].visible_when = "(= {i} 1)"; // the name only on row 1
  t.children.pop_back();                    // and no cell for the size column
  rt.set_root(group({t}));
  rt.render();
  EXPECT_EQ(mb.times("next_cell"), 3 + 2 * 3) << "every row still has three cells";
  EXPECT_FALSE(mb.saw("text_line:name0"));
  EXPECT_TRUE(mb.saw("text_line:name1"));
  EXPECT_TRUE(mb.saw("text_line:open0"));
  EXPECT_TRUE(mb.saw("text_line:open1"));
}

// A click on a sortable header: that column ascending, then descending, then ascending again; a
// click on another column sorts by it, ascending. The header after shows the arrow's way.
TEST(AriadneTable, HeaderClicksToggleTheSort) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({sample_table()}));
  const auto click = [&](const std::string &label) {
    mb.click_header = label;
    rt.render();
    mb.click_header.clear();
  };
  click("name");
  EXPECT_EQ(state_value(app, "tree.t.sort"), "name") << "no bind: tree.<id>.sort";
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("table_header:name:1:s")) << ::testing::PrintToString(mb.log);
  EXPECT_TRUE(mb.saw("table_header:size:0:s"));
  click("name");
  EXPECT_EQ(state_value(app, "tree.t.sort"), "-name");
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("table_header:name:-1:s"));
  click("name");
  EXPECT_EQ(state_value(app, "tree.t.sort"), "name");
  click("size");
  EXPECT_EQ(state_value(app, "tree.t.sort"), "size");
  click("name");
  EXPECT_EQ(state_value(app, "tree.t.sort"), "name") << "another column: it, ascending";
  // A write from anywhere is the sort the header shows.
  cvc::state::instance(app)("tree.t.sort").value(std::string("-size"));
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("table_header:size:-1:s"));
  EXPECT_TRUE(mb.saw("table_header:name:0:s"));
}

// on: runs after the user changes the sort, seeing the new value; never on load. A header that
// does not sort ignores a click.
TEST(AriadneTable, OnRunsAfterTheWriteAndNotOnLoad) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group(
      {sample_table("2", "search.sort", "(state-set \"seen\" (state-get \"search.sort\"))")}));
  rt.render();
  rt.drain();
  rt.render();
  rt.drain();
  EXPECT_EQ(state_value(app, "seen"), "") << "not on load";
  mb.click_header = "size";
  rt.render();
  mb.click_header.clear();
  rt.drain();
  EXPECT_EQ(state_value(app, "search.sort"), "size") << "the bind holds the sort";
  EXPECT_EQ(state_value(app, "seen"), "size") << "on: ran after the write";
  EXPECT_EQ(state_value(app, "tree.t.sort"), "") << "a bind: replaces tree.<id>.sort";
}

TEST(AriadneTable, AHeaderWithoutASortKeyDoesNothing) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget t = sample_table("1", "", "(state-set \"seen\" \"1\")");
  auto spec = std::make_shared<TableSpec>(*t.table);
  spec->columns[0].label = "open"; // a label to click, still no sort: key
  t.table = spec;
  rt.set_root(group({t}));
  mb.click_header = "open";
  rt.render();
  rt.drain();
  EXPECT_TRUE(mb.saw("table_header:open:0"));
  EXPECT_EQ(state_value(app, "tree.t.sort"), "");
  EXPECT_EQ(state_value(app, "seen"), "") << "no on: either";
}

// The columns' widths persist as a resizable grid's do: seeded from tree.<id>.columns before the
// grid opens, written back from what the backend reports after it closes.
TEST(AriadneTable, ColumnWidthsPersistUnderItsId) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("tree.t.columns").value(std::string("90,100,0"));
  mb.grid_columns_ret = {64.0f, 230.0f, 0.0f};
  rt.set_root(group({sample_table()}));
  rt.render();
  ASSERT_TRUE(mb.seeded_columns_called);
  EXPECT_EQ(mb.seeded_columns, (std::vector<float>{90.0f, 100.0f, 0.0f}));
  EXPECT_EQ(state_value(app, "tree.t.columns"), "64,230,0");
}

// fill: true reaches the backend as Layout::fill, and after the grid closes the rows that fit, as
// the backend measured them, are written to tree.<id>.fit: nothing while it has not measured
// (-1), 0 in a window that fits its content. A table without fill: writes no count.
TEST(AriadneTable, FillWritesTheRowsThatFit) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget t = sample_table();
  t.layout.fill = true;
  rt.set_root(group({t}));
  rt.render();
  EXPECT_TRUE(mb.saw("begin_grid:fill"));
  EXPECT_EQ(state_value(app, "tree.t.fit"), "") << "not measured yet: nothing";
  mb.grid_fit_rows_ret = 7;
  rt.render();
  EXPECT_EQ(state_value(app, "tree.t.fit"), "7");
  mb.grid_fit_rows_ret = 0;
  rt.render();
  EXPECT_EQ(state_value(app, "tree.t.fit"), "0") << "a window that fits its content";

  cvc::app app2;
  Runtime rt2(app2, "");
  MockBackend mb2;
  rt2.set_backend(&mb2);
  mb2.grid_fit_rows_ret = 5;
  rt2.set_root(group({sample_table()}));
  rt2.render();
  EXPECT_FALSE(mb2.saw("begin_grid:fill"));
  EXPECT_EQ(state_value(app2, "tree.t.fit"), "") << "no fill: no count";
}

// rows: is a count as repeat: takes it (here an expression), and a table that is itself repeated
// keeps its cells' {i} for its rows: the outer index reaches its own keys (id:, rows:), not them.
TEST(AriadneTable, RowsCountAndARepeatedTable) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("n0").value(std::string("1"));
  cvc::state::instance(app)("n1").value(std::string("2"));
  Widget t = sample_table("(state-get \"n{i}\")");
  t.id = "t{i}";
  t.repeat = "2";
  rt.set_root(group({t}));
  rt.render();
  ASSERT_EQ(mb.grid_ids.size(), 2u);
  EXPECT_EQ(mb.grid_ids[0], "t0");
  EXPECT_EQ(mb.grid_ids[1], "t1");
  EXPECT_EQ(mb.times("next_cell"), (3 + 1 * 3) + (3 + 2 * 3));
  EXPECT_EQ(mb.times("text_line:name0"), 2) << "row 0 of each table";
  EXPECT_EQ(mb.times("text_line:name1"), 1) << "row 1 of the second";
}

// rows: that is a state key is the key's value, as repeat:'s (ARIADNE_SPEC.md 10.2, 10.3).
TEST(AriadneTable, RowsOfAStateKeyReadsTheKey) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("procs.count").value(std::string("2"));
  rt.set_root(group({sample_table("procs.count")}));
  rt.render();
  EXPECT_EQ(mb.times("text_line:name0"), 1);
  EXPECT_EQ(mb.times("text_line:name1"), 1);
  EXPECT_EQ(mb.times("text_line:name2"), 0);
  const std::vector<std::string> w = rt.take_reactive_warnings();
  EXPECT_TRUE(w.empty()) << w.front();
}

// The default header (FTXUI, tvision, any backend without one): the label and the arrow as a line
// of text, a click on it the backend's item_clicked.
TEST(AriadneTable, TheDefaultHeaderIsATextLine) {
  MockBackend mb;
  mb.item_clicked_flag = true;
  EXPECT_TRUE(mb.Backend::table_header("name", 1, true));
  EXPECT_FALSE(mb.Backend::table_header("open", 0, false)) << "a click on it does not sort";
  EXPECT_TRUE(mb.saw("text_line:name \xE2\x96\xB2"));
  EXPECT_TRUE(mb.saw("text_line:open"));
  mb.Backend::table_header("name", -1, true);
  EXPECT_TRUE(mb.saw("text_line:name \xE2\x96\xBC"));
  EXPECT_EQ(table_header_text("name", 1, false), "name ^");
  EXPECT_EQ(table_header_text("name", -1, false), "name v");
}

TEST(AriadneRuntime, VerticalGroupDoesNotOpenAGrid) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({text("a"), text("b")})); // default vertical group
  rt.render();
  EXPECT_FALSE(mb.saw_prefix("begin_grid"));
  EXPECT_TRUE(mb.saw("text_line:a"));
}

TEST(AriadneRuntime, NoBackendRenderIsSafeNoop) {
  cvc::app app;
  Runtime rt(app, "");
  rt.set_root(group({text("x")}));
  rt.render(); // no backend set — must not crash
  SUCCEED();
}

// --- extensibility: custom widget types (register_widget_type) ---------------

TEST(AriadneRuntime, CustomWidgetComposesAndBinds) {
  cvc::app app;
  Runtime rt(app, ""); // empty prefix -> bind resolution is identity
  MockBackend mock;
  rt.set_backend(&mock);
  bool fired = false;
  rt.on("custom_fired", [&] { fired = true; });

  // A capture-free custom widget: composes built-in primitives, its structure depends
  // on live state, and it raises an event — all through the WidgetEmitContext.
  register_widget_type(app, "vec2", [](const Widget &w, const WidgetEmitContext &ctx) {
    ctx.emit(text(w.label));                          // -> text_line:<label>
    ctx.emit(slider_float("x", w.bind + ".x", 0, 1)); // -> slider_double:x (core binds it)
    if (ctx.read("ui.mode") == "advanced")            // structure depends on state
      ctx.emit(slider_float("y", w.bind + ".y", 0, 1));
    ctx.fire("custom_fired");
  });
  EXPECT_TRUE(has_widget_type(app, "vec2"));

  cvc::state::instance(app)("ui.mode").value(std::string("advanced"));
  Widget c;
  c.kind = Kind::Custom;
  c.custom_type = "vec2";
  c.label = "Pos";
  c.bind = "pos";
  rt.set_root(group({c}));
  rt.render();

  EXPECT_TRUE(mock.saw("text_line:Pos"));   // composed literal caption
  EXPECT_TRUE(mock.saw("slider_double:x")); // composed bound slider
  EXPECT_TRUE(mock.saw("slider_double:y")); // state-dependent extra slider (advanced)
  rt.drain();
  EXPECT_TRUE(fired); // ctx.fire enqueued; drain ran the handler off the walk
}

TEST(AriadneRuntime, UnregisteredCustomWidgetDrawsPlaceholder) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mock;
  rt.set_backend(&mock);
  Widget c;
  c.kind = Kind::Custom;
  c.custom_type = "nope";
  rt.set_root(group({c}));
  rt.render();
  // Unregistered: a visible placeholder, not a crash or a silent drop.
  EXPECT_TRUE(mock.saw("text_line:[nope?]"));
}

// --- the init: block runner (run_init, state_exec) ---------------------------

TEST(AriadneInit, RunsScopedToPrefix) {
  cvc::app app;
  std::vector<std::string> errs;
  // A relative path under the chroot prefix -> writes <prefix>.agents, the same key a
  // widget `bind: agents` (prefix "ui.demo") would resolve to.
  const bool ok = run_init(app, "ui.demo", "(state-set \"agents\" \"128\")", &errs);
  ASSERT_TRUE(ok) << (errs.empty() ? std::string("(no error)") : errs[0]);
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.agents").value(), "128");
}

TEST(AriadneInit, SyntaxErrorReportedNotThrown) {
  cvc::app app;
  std::vector<std::string> errs;
  const bool ok = run_init(app, "", "(state-set \"x\" ", &errs); // unbalanced
  EXPECT_FALSE(ok);
  EXPECT_FALSE(errs.empty());
}

TEST(AriadneInit, EmptyScriptIsNoop) {
  cvc::app app;
  EXPECT_TRUE(run_init(app, "ui", "", nullptr)); // no script -> success, nothing written
}

// The init lane's scheduler has a cycle registry of its own (S1.1, S1-Q3), collected when the run
// ends: the cycles a script leaves are tracked there and freed then. (No thread has a registry of
// its own to leave them in since master's #1217, so that is no longer checked here.)
TEST(AriadneInit, RunsAScriptThatLeavesCycles) {
  cvc::app app;
  std::vector<std::string> errs;
  // Each call's scope holds the closure that captured it: 64 cycles, tracked as each lambda is
  // made.
  ASSERT_TRUE(run_init(app, "ui.cycles",
                       "(defun mk () (let ((g nil)) (set g (lambda () g)) g))\n"
                       "(set i 0)\n"
                       "(while (< i 64) (begin (mk) (set i (+ i 1))))\n"
                       "(state-set \"made\" i)",
                       &errs))
      << (errs.empty() ? std::string("(no error)") : errs[0]);
  EXPECT_EQ(cvc::state::instance(app)("ui.cycles.made").value(), "64");
}

// docs/CLEW.md's document written in clew: the loader reads its clew as s-expressions, so it runs
// as any other does: init:, then the button's on: (clew under dsl: clew, as the program blocks
// are), each with the document's functions ahead of it.
TEST(AriadneInit, ADocumentWrittenInClewRuns) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  cvc::app app;
  const LoadResult r = load_string(app, R"(
meta: { name: Counter, min_libcvc: "0.0.0" }
dsl: clew
functions: |
  defun bump (n)
    @count <- + n 1
init: |
  @count <- 0
root:
  - button: Add
    on: bump @count
  - text: ""
    bind: (str @count)
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_NE(r.root.functions, nullptr);
  ASSERT_EQ(r.root.children.size(), 2u);
  const std::string &on = r.root.children[0].on;
  EXPECT_EQ(on, "(bump @count)");
  const std::string prelude = r.root.functions->prelude;
  std::vector<std::string> errs;
  ASSERT_TRUE(run_init(app, "ui.counter", prelude + r.init_script, &errs))
      << (errs.empty() ? std::string("(no error)") : errs[0]);
  EXPECT_EQ(cvc::state::instance(app)("ui.counter.count").value(), "0");
  for (int i = 0; i < 2; ++i)
    ASSERT_TRUE(run_init(app, "ui.counter", prelude + on, &errs))
        << (errs.empty() ? std::string("(no error)") : errs[0]);
  EXPECT_EQ(cvc::state::instance(app)("ui.counter.count").value(), "2");
}

// --- custom widget: the backend novel-primitive escape (Backend::custom_widget) ---

TEST(AriadneRuntime, CustomWidgetBackendEscapeBindsState) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mock;
  rt.set_backend(&mock);
  // No compositional fn for "colorpick" -> emit routes to the backend escape. The mock
  // "handles" it and commits a new value; the core writes it to the bound state key.
  cvc::state::instance(app)("c").value(std::string("red"));
  mock.custom_ret = CustomEdit{/*handled*/ true, /*changed*/ true, /*committed*/ true, "blue"};
  Widget c;
  c.kind = Kind::Custom;
  c.custom_type = "colorpick";
  c.bind = "c";
  rt.set_root(group({c}));
  rt.render();
  EXPECT_TRUE(mock.saw("custom_widget:colorpick=red"));      // current value handed in
  EXPECT_EQ(cvc::state::instance(app)("c").value(), "blue"); // committed value written back
}

TEST(AriadneRuntime, CustomWidgetUnhandledByBackendDrawsPlaceholder) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mock;
  rt.set_backend(&mock);
  mock.custom_ret = CustomEdit{}; // handled == false
  Widget c;
  c.kind = Kind::Custom;
  c.custom_type = "unknown_prim";
  rt.set_root(group({c}));
  rt.render();
  EXPECT_TRUE(mock.saw("custom_widget:unknown_prim=")); // backend was asked
  EXPECT_TRUE(mock.saw("text_line:[unknown_prim?]"));   // not handled -> placeholder
}

TEST(AriadneRuntime, CustomWidgetUncommittedEscapeDoesNotWrite) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mock;
  rt.set_backend(&mock);
  cvc::state::instance(app)("c2").value(std::string("keep"));
  mock.custom_ret = CustomEdit{true, true, false, "dropped"}; // handled + changed, NOT committed
  Widget c;
  c.kind = Kind::Custom;
  c.custom_type = "colorpick";
  c.bind = "c2";
  rt.set_root(group({c}));
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("c2").value(), "keep"); // uncommitted -> no write
}

// A custom widget's further events all run, each with its fields; one marked `document` runs at
// the document's prefix wherever the widget sits (a viewport in a load:ed module raising a scene
// node's on_pick:), the rest at the widget's own.
TEST(AriadneRuntime, CustomWidgetEventsRunEachInItsScope) {
  cvc::app app;
  Runtime rt(app, "doc");
  MockBackend mock;
  rt.set_backend(&mock);
  mock.custom_ret = CustomEdit{true, false, false, ""};
  mock.custom_ret.events.push_back(
      {"(state-set \"who\" (get-attr event \"node\"))", {{"node", "crate"}}, true});
  mock.custom_ret.events.push_back(
      {"(state-set \"who\" (get-attr event \"node\"))", {{"node", "lid"}}, false});
  Widget c;
  c.kind = Kind::Custom;
  c.custom_type = "picker";
  Widget mount;
  mount.kind = Kind::Group;
  mount.scope = "mod";
  mount.children = {c};
  rt.set_root(group({mount}));
  rt.render();
  mock.custom_ret = CustomEdit{}; // raised once
  rt.drain();
  cvc::state &tree = cvc::state::instance(app);
  EXPECT_EQ(tree("doc.who").value(), "crate");   // the document's scope
  EXPECT_EQ(tree("doc.mod.who").value(), "lid"); // the widget's
}

TEST(AriadneInit, RunawayScriptIsBoundedNotHang) {
  cvc::app app;
  std::vector<std::string> errs;
  // A non-terminating init must be bounded (step/time cap) and reported — never hang.
  const bool ok = run_init(app, "", "(while true (+ 1 1))", &errs);
  EXPECT_FALSE(ok);
  EXPECT_FALSE(errs.empty());
}

TEST(AriadneRuntime, CustomWidgetCompositionalWinsOverEscape) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mock;
  rt.set_backend(&mock);
  // One type registered BOTH ways: the compositional fn must win; the backend escape
  // must NOT be consulted.
  register_widget_type(
      app, "dup", [](const Widget &, const WidgetEmitContext &ctx) { ctx.emit(text("composed")); });
  mock.custom_ret = CustomEdit{true, true, true, "x"};
  Widget c;
  c.kind = Kind::Custom;
  c.custom_type = "dup";
  rt.set_root(group({c}));
  rt.render();
  EXPECT_TRUE(mock.saw("text_line:composed"));        // compositional ran
  EXPECT_FALSE(mock.saw_prefix("custom_widget:dup")); // escape not consulted
}

// --- §4 read-lane: reactive visible_when -------------------------------------

TEST(AriadneReactive, EmptyPredicateAlwaysShows) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({text("always")})); // no visible_when
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:always"));
  EXPECT_TRUE(rt.take_reactive_warnings().empty()); // no predicate -> no engine, no warnings
}

TEST(AriadneReactive, PredicateShowsThenHidesAsStateChanges) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  // Seed n; state-set stores a string, so the predicate coerces with (int ...) — the
  // documented read-lane pattern (a bare (state-get) is a string, not a number).
  ASSERT_TRUE(run_init(app, "", "(state-set \"n\" \"10\")", nullptr));
  Widget w = text("shown");
  w.visible_when = "(> (int (state-get \"n\")) 5)";
  rt.set_root(group({w}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:shown")); // 10 > 5 -> visible

  cvc::state::instance(app)("n").value(3); // drop below threshold
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:shown"));          // 3 > 5 false -> hidden, no re-parse hazard
  EXPECT_TRUE(rt.take_reactive_warnings().empty()); // a passing predicate never warns
}

TEST(AriadneReactive, AndStopsBeforeAnArgumentThatWouldFail) {
  // (and ...) is a special form on the read lane too: with the flag off, the (int ...) of an
  // empty node is never evaluated, so the widget is plainly hidden, with no warning.
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget w = text("shown");
  w.visible_when = "(and (= (state-get \"on\") \"1\") (> (int (state-get \"n\")) 2))";
  rt.set_root(group({w}));
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:shown"));
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
  cvc::state::instance(app)("on").value(std::string("1"));
  cvc::state::instance(app)("n").value(std::string("5"));
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:shown"));
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// --- §12 module mount: a scoped subtree resolves at its own sub-prefix -------

TEST(AriadneMountScope, BindsResolveAtSubPrefix) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.checkbox_ret.committed = true;
  mb.checkbox_ret.value = true;
  // A mount wrapper (scope = "includes.rf") holding a checkbox bound to a BARE "on".
  Widget cb = checkbox("Flag", "on", false);
  Widget mount;
  mount.kind = Kind::Group;
  mount.scope = "includes.rf";
  mount.children = {cb};
  rt.set_root(group({mount}));
  rt.render();
  // The bind resolved under the mount's sub-prefix, NOT the document prefix.
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.includes.rf.on").value(), "1");
  EXPECT_NE(cvc::state::instance(app)("ui.demo.on").value(), "1");
}

// A backend's custom widget handler sees the scope the widget's bind: resolves against
// (Backend::custom_scope): the document's prefix, or the mount's sub-prefix around it, so keys of
// its own (a viewport's pick:) can resolve there too. Empty outside the call.
TEST(AriadneMountScope, CustomWidgetSeesItsScope) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget probe;
  probe.kind = Kind::Custom;
  probe.custom_type = "probe";
  Widget mount;
  mount.kind = Kind::Group;
  mount.scope = "includes.rf";
  mount.children = {probe};
  rt.set_root(group({probe, mount}));
  rt.render();
  ASSERT_EQ(mb.custom_scopes.size(), 2u);
  EXPECT_EQ(mb.custom_scopes[0], "ui.demo");
  EXPECT_EQ(mb.custom_scopes[1], "ui.demo.includes.rf");
  EXPECT_TRUE(mb.custom_scope().empty());
}

TEST(AriadneMountScope, ReactiveReadsResolveAtSubPrefix) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  // Seed a flag at the mount's SUB-prefix; a child predicate reads it relative to the scope.
  cvc::state::instance(app)("ui.demo.includes.rf.show").value(std::string("1"));
  Widget t = text("hi");
  t.visible_when = "(= (state-get \"show\") \"1\")";
  Widget mount;
  mount.kind = Kind::Group;
  mount.scope = "includes.rf";
  mount.children = {t};
  rt.set_root(group({mount}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:hi")); // show==1 at the sub-prefix -> visible
  // Prove it reads the SUB-prefix: flipping the sub-prefix key hides it (a doc-scope "show"
  // would be a different node and could not).
  cvc::state::instance(app)("ui.demo.includes.rf.show").value(std::string("0"));
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:hi"));
}

TEST(AriadneMountScope, RepeatedMountGetsPerInstanceSubPrefix) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.checkbox_ret.committed = true;
  mb.checkbox_ret.value = true;
  // A repeated mount: each instance must land on its OWN sub-prefix (includes.rf.<i>), not share
  // one — otherwise every instance's fragment would bind to the same state.
  Widget cb = checkbox("Flag", "on", false);
  Widget mount;
  mount.kind = Kind::Group;
  mount.scope = "includes.rf";
  mount.repeat = "(int 2)";
  mount.children = {cb};
  rt.set_root(group({mount}));
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.includes.rf.0.on").value(), "1");
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.includes.rf.1.on").value(), "1");
}

TEST(AriadneMountScope, LinkHoleReadsAndWritesParentScope) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_link_e2e");
  fs::create_directories(dir);
  const fs::path frag = dir / "panel.ari";
  std::ofstream(frag) << "root:\n  - slider_int: Level\n    bind: lvl\n    lo: 0\n    hi: 100\n";
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  // Parent-owned value; the module reaches it only through the granted rw hole.
  cvc::state::instance(app)("ui.demo.globals.level").value(7);
  LoadResult lr =
      load_string(app, "windows:\n  - window: W\n    children:\n      - load: " + frag.string() +
                           "\n        as: rf\n        link:\n          lvl: globals.level\n");
  ASSERT_TRUE(lr.ok) << lr.error;
  rt.set_root(std::move(lr.root));
  rt.render();
  EXPECT_TRUE(mb.saw("slider_int:Level=7")); // READ through the hole to the parent value
  // Commit a new value: it must write THROUGH the writable hole to the parent target.
  mb.slider_int_ret.committed = true;
  mb.slider_int_ret.value = 9;
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.globals.level").value(), "9");
}

TEST(AriadneMountScope, ReadOnlyLinkHoleDoesNotWriteParent) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_link_ro_e2e");
  fs::create_directories(dir);
  const fs::path frag = dir / "panel.ari";
  std::ofstream(frag) << "root:\n  - slider_int: Level\n    bind: lvl\n    lo: 0\n    hi: 100\n";
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("ui.demo.globals.level").value(3);
  LoadResult lr = load_string(
      app, "windows:\n  - window: W\n    children:\n      - load: " + frag.string() +
               "\n        as: rf\n        link:\n          lvl: { to: globals.level, mode: ro }\n");
  ASSERT_TRUE(lr.ok) << lr.error;
  rt.set_root(std::move(lr.root));
  rt.render();
  EXPECT_TRUE(mb.saw("slider_int:Level=3")); // read-through works for a read-only hole too
  // A commit on a READ-ONLY hole must NOT reach the parent — it stays on the hole's own node.
  mb.slider_int_ret.committed = true;
  mb.slider_int_ret.value = 8;
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.globals.level").value(), "3"); // parent untouched
}

// A channels: grant is read-only with mode ro, and with a map that names no mode (§8): the module
// receives on it but may not send on it. One with mode rw, or the scalar form, takes its sends.
TEST(AriadneMountScope, ReadOnlyChannelGrantTakesNoSendFromTheModule) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_channel_ro_e2e");
  fs::create_directories(dir);
  const fs::path frag = dir / "panel.ari";
  // Each send's outcome, kept in the module's own state.
  std::ofstream(frag) << "init: |\n"
                         "  (defun try-send (ch)\n"
                         "    (try (begin (msg-send ch \"x\") \"sent\")\n"
                         "         (catch (PermissionError e) \"refused\")))\n"
                         "  (state-set \"ro\" (try-send \"risk\"))\n"
                         "  (state-set \"nomode\" (try-send \"feed\"))\n"
                         "  (state-set \"rw\" (try-send \"done\"))\n"
                         "root:\n  - text: panel\n";
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  LoadResult lr =
      load_string(app, "windows:\n  - window: W\n    children:\n      - load: " + frag.string() +
                           "\n        as: rf\n        channels:\n"
                           "          risk: { to: risk, mode: ro }\n"
                           "          feed: { to: feed }\n"
                           "          done: nav.done\n");
  ASSERT_TRUE(lr.ok) << lr.error;
  rt.set_root(std::move(lr.root));
  rt.render();
  rt.render();
  cvc::state &root = cvc::state::instance(app);
  EXPECT_EQ(root("ui.demo.includes.rf.ro").value(), "refused");
  EXPECT_EQ(root("ui.demo.includes.rf.nomode").value(), "refused");
  EXPECT_EQ(root("ui.demo.includes.rf.rw").value(), "sent");
}

TEST(AriadneMountScope, ReconcileTearsDownStaleHoles) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_stale_hole");
  fs::create_directories(dir);
  const fs::path frag = dir / "panel.ari";
  std::ofstream(frag) << "root:\n  - slider_int: Level\n    bind: lvl\n    lo: 0\n    hi: 100\n";
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("ui.demo.secret").value(42);
  // Tree A grants the module a rw hole lvl -> secret.
  LoadResult a =
      load_string(app, "windows:\n  - window: W\n    children:\n      - load: " + frag.string() +
                           "\n        as: rf\n        link:\n          lvl: secret\n");
  ASSERT_TRUE(a.ok) << a.error;
  rt.set_root(std::move(a.root));
  rt.render();
  EXPECT_TRUE(mb.saw("slider_int:Level=42")); // reads secret through the hole
  // Tree B re-mounts the SAME fragment as `rf` but grants NO hole. The stale hole must be torn
  // down, so the module can no longer reach `secret`.
  LoadResult b =
      load_string(app, "windows:\n  - window: W\n    children:\n      - load: " + frag.string() +
                           "\n        as: rf\n");
  ASSERT_TRUE(b.ok) << b.error;
  rt.set_root(std::move(b.root));
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("slider_int:Level=0"));   // reads its own local (seeded) value now
  EXPECT_FALSE(mb.saw("slider_int:Level=42")); // no longer reaches secret
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.secret").value(), "42"); // untouched
}

TEST(AriadneMountScope, RepeatedMountLinkTargetsAreIndexed) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("ui.demo.fleet.0").value(10);
  cvc::state::instance(app)("ui.demo.fleet.1").value(20);
  // A repeated mount whose hole target is {i}-parameterized: each instance reaches its own slot.
  Widget sl = slider_int("Slot", "slot", 0, 100, 0);
  Widget mount;
  mount.kind = Kind::Group;
  mount.scope = "includes.rf";
  mount.repeat = "(int 2)";
  mount.links.push_back(LinkHole{"slot", "fleet.{i}", true});
  mount.children = {sl};
  rt.set_root(group({mount}));
  rt.render();
  EXPECT_TRUE(mb.saw("slider_int:Slot=10")); // instance 0 -> fleet.0
  EXPECT_TRUE(mb.saw("slider_int:Slot=20")); // instance 1 -> fleet.1
}

// A hole on an interior node hands the module the whole subtree under it: a parsed reply
// (search.res.packages.{i}.*) the parent fills, read through binds, expressions and children
// counts. A read-only hole, the cypkg view's shape.
namespace {
Widget subtree_view_mount(bool writable) {
  Widget name = text_bound("Name {i}", "tree.packages.{i}.name");
  name.repeat = "(int (state-get \"tree.count\"))";
  Widget ver = text_bound("Ver", "(state-get \"tree.packages.0.version\")");
  Widget lvl = slider_int("Level", "tree.level", 0, 100, 0);
  Widget mount;
  mount.kind = Kind::Group;
  mount.scope = "includes.view";
  mount.links.push_back(LinkHole{"tree", "search.res", writable});
  mount.children = {name, ver, lvl};
  return mount;
}
} // namespace

TEST(AriadneMountScope, LinkHoleExposesTheTargetsSubtree) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state &root = cvc::state::instance(app);
  root("ui.demo.search.res.packages.0.name").value(std::string("zstd"));
  root("ui.demo.search.res.packages.0.version").value(std::string("1.5"));
  root("ui.demo.search.res.packages.1.name").value(std::string("lz4"));
  root("ui.demo.search.res.count").value(2);
  root("ui.demo.search.res.level").value(7);
  rt.set_root(group({subtree_view_mount(false)}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_value:Name 0=zstd"));
  EXPECT_TRUE(mb.saw("text_value:Name 1=lz4"));
  EXPECT_FALSE(mb.saw("text_value:Name 2=")); // exactly the target's children
  EXPECT_TRUE(mb.saw("text_value:Ver=1.5"));
  EXPECT_TRUE(mb.saw("slider_int:Level=7"));
  // A new reply the parent writes later shows through on the next frame.
  root("ui.demo.search.res.packages.2.name").value(std::string("brotli"));
  root("ui.demo.search.res.count").value(3);
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("text_value:Name 2=brotli"));
  // The reads planted nothing under the hole.
  EXPECT_TRUE(root("ui.demo.includes.view.tree").children().empty());
}

TEST(AriadneMountScope, ReadOnlySubtreeHoleKeepsWritesLocal) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state &root = cvc::state::instance(app);
  root("ui.demo.search.res.level").value(3);
  rt.set_root(group({subtree_view_mount(false)}));
  rt.render();
  mb.slider_int_ret.committed = true;
  mb.slider_int_ret.value = 8;
  rt.render();
  EXPECT_EQ(root("ui.demo.search.res.level").value(), "3"); // parent untouched
  ASSERT_NE(root.findDescendant("ui.demo.includes.view.tree.level"), nullptr);
  EXPECT_EQ(root.findDescendant("ui.demo.includes.view.tree.level")->value(), "8"); // local
}

TEST(AriadneMountScope, WritableSubtreeHoleWritesTheParent) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state &root = cvc::state::instance(app);
  root("ui.demo.search.res.level").value(3);
  rt.set_root(group({subtree_view_mount(true)}));
  rt.render();
  EXPECT_TRUE(mb.saw("slider_int:Level=3"));
  mb.slider_int_ret.committed = true;
  mb.slider_int_ret.value = 8;
  rt.render();
  EXPECT_EQ(root("ui.demo.search.res.level").value(), "8");
  EXPECT_TRUE(root("ui.demo.includes.view.tree").children().empty());
}

TEST(AriadneMountScope, ReconcileTearsDownASubtreeHole) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state &root = cvc::state::instance(app);
  root("ui.demo.search.res.packages.0.name").value(std::string("zstd"));
  root("ui.demo.search.res.count").value(1);
  rt.set_root(group({subtree_view_mount(false)}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_value:Name 0=zstd"));
  // The same module re-mounted without the grant: nothing under the old target is reachable.
  Widget again = subtree_view_mount(false);
  again.links.clear();
  rt.set_root(group({again}));
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw("text_value:Name 0=zstd"));
  EXPECT_FALSE(mb.saw("text_value:Ver=1.5"));
  EXPECT_EQ(root("ui.demo.search.res.packages.0.name").value(), "zstd");
}

TEST(AriadneMountScope, MountInitSeedsAtSubPrefix) {
  if (!have_yaml())
    GTEST_SKIP() << "needs yaml";
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_mount_init");
  fs::create_directories(dir);
  const fs::path frag = dir / "panel.ari";
  std::ofstream(frag) << "init: (state-set \"lvl\" \"7\")\n"
                         "root:\n  - slider_int: Level\n    bind: lvl\n    lo: 0\n    hi: 100\n";
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  LoadResult lr =
      load_string(app, "windows:\n  - window: W\n    children:\n      - load: " + frag.string() +
                           "\n        as: rf\n");
  ASSERT_TRUE(lr.ok) << lr.error;
  rt.set_root(std::move(lr.root));
  rt.render();
  // The fragment's init ran at the mount's sub-prefix (before the slider was emitted), seeding lvl.
  EXPECT_TRUE(mb.saw("slider_int:Level=7"));
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.includes.rf.lvl").value(), "7");
}

TEST(AriadneMountScope, MountInitRunsOnceNotPerFrame) {
  if (!have_yaml())
    GTEST_SKIP() << "needs yaml";
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_mount_init_once");
  fs::create_directories(dir);
  const fs::path frag = dir / "panel.ari";
  std::ofstream(frag) << "init: (state-set \"n\" \"1\")\nroot: [ { text: hi } ]\n";
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  LoadResult lr =
      load_string(app, "windows:\n  - window: W\n    children:\n      - load: " + frag.string() +
                           "\n        as: rf\n");
  ASSERT_TRUE(lr.ok) << lr.error;
  rt.set_root(std::move(lr.root));
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.includes.rf.n").value(), "1");
  // Overwrite the seeded value and render again: init must NOT re-run and clobber it back to "1".
  cvc::state::instance(app)("ui.demo.includes.rf.n").value(std::string("99"));
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.includes.rf.n").value(), "99");
}

TEST(AriadneMountScope, EndToEndLoadCommitsAtSubPrefix) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_mount_e2e");
  fs::create_directories(dir);
  const fs::path frag = dir / "panel.ari";
  std::ofstream(frag) << "root:\n  - checkbox: Flag\n    bind: on\n";
  ASSERT_TRUE(fs::exists(frag));
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.checkbox_ret.committed = true;
  mb.checkbox_ret.value = true;
  // Load a doc that mounts the fragment (absolute path -> file handler), then drive it: the
  // mounted checkbox's BARE bind must commit under the mount's sub-prefix, end to end.
  LoadResult lr =
      load_string(app, "windows:\n  - window: W\n    children:\n      - load: " + frag.string() +
                           "\n        as: rf\n");
  ASSERT_TRUE(lr.ok) << lr.error;
  rt.set_root(std::move(lr.root));
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.includes.rf.on").value(), "1");
  EXPECT_NE(cvc::state::instance(app)("ui.demo.on").value(), "1"); // not at the doc scope
}

TEST(AriadneReactive, FalsePredicateHidesTheWholeSubtree) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget win = window("W", {text("inner"), button("B", "b")});
  win.visible_when = "(state-exists \"never\")"; // key absent -> false
  rt.set_root(group({win}));
  rt.render();
  EXPECT_FALSE(mb.saw("begin_window:W"));  // the window itself is skipped...
  EXPECT_FALSE(mb.saw("text_line:inner")); // ...and everything under it
  EXPECT_FALSE(mb.saw("button:B"));
}

TEST(AriadneReactive, BrokenPredicateHidesFailSafeAndWarnsOnce) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget w = text("shown");
  w.visible_when = "(> (int"; // unbalanced -> parse error
  rt.set_root(group({w}));
  rt.render();
  rt.render();
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:shown")); // fail-safe: a broken predicate HIDES
  std::vector<std::string> warns = rt.take_reactive_warnings();
  ASSERT_EQ(warns.size(), 1u); // one message across three frames (de-duplicated)
  EXPECT_NE(warns[0].find("parse error"), std::string::npos);
  EXPECT_TRUE(rt.take_reactive_warnings().empty()); // drained
}

// A read function (Runtime::register_read_function) is a predicate's to call. It reads through the
// read lane's own state readers, so its result is kept until a path it read is written, and a
// later registration of the name replaces it, dropping what was kept.
TEST(AriadneReactive, AReadFunctionsReadsKeepItsResult) {
  namespace sx = cvc::state_exec;
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  int calls = 0;
  rt.register_read_function(
      "doubled-n", [&calls](std::span<const sx::value_t>, sx::environment &env) -> sx::value_t {
        ++calls;
        const sx::value_t *get = env.lookup("state-get");
        const sx::value_t path(std::string("n"));
        const sx::value_t n =
            std::get<sx::native_fn>(get->v)(std::span<const sx::value_t>(&path, 1));
        return sx::value_t(std::int64_t(2 * std::stoll(std::get<std::string>(n.v))));
      });
  cvc::state::instance(app)("n").value(std::string("4"));
  Widget w = text("big");
  w.visible_when = "(> (doubled-n) 6)";
  rt.set_root(group({w}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:big"));
  EXPECT_EQ(calls, 1);
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:big"));
  EXPECT_EQ(calls, 1) << "nothing it read was written, so its result was kept";
  cvc::state::instance(app)("n").value(std::string("2"));
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:big"));
  EXPECT_EQ(calls, 2) << "a path it read was written";
  rt.register_read_function("doubled-n", [](std::span<const sx::value_t>, sx::environment &) {
    return sx::value_t(std::int64_t(100));
  });
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:big")) << "the new one replaced it, and the kept result went";
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

TEST(AriadneReactive, WriteIntrinsicIsUnavailableInAPredicate) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("x").value(std::string("sentinel"));
  Widget w = text("shown");
  w.visible_when = "(state-set \"x\" 1)"; // a writer is NOT bound in the read-only env
  rt.set_root(group({w}));
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:shown"));                       // unbound symbol -> hidden
  EXPECT_EQ(cvc::state::instance(app)("x").value(), "sentinel"); // read-only: nothing written
  EXPECT_FALSE(rt.take_reactive_warnings().empty());             // and it was reported
}

TEST(AriadneReactive, ARefReadsTypedAndItsPathIsWatched) {
  // T1-1: (ref ...) reads through state-ref, which the read lane binds and notes: an int node is
  // a number, with no (int ...), and a write to it re-evaluates the predicate.
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_init(app, "ui.demo", "(<- @n 10)", nullptr));
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.n").valueTypeName(), "int");
  Widget w = text("shown");
  w.visible_when = "(> (ref \"n\") 5)";
  rt.set_root(group({w}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:shown"));
  cvc::state::instance(app)("ui.demo.n").value(3);
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:shown"));
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

TEST(AriadneReactive, APredicateAssignsANameButNeverState) {
  // <- of a name is set, which the read lane allows; <- of a state path calls state-put, which it
  // doesn't bind; <<- is outside the lane's special forms.
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("x").value(std::string("sentinel"));
  Widget local = text("local");
  local.visible_when = "(begin (<- k 7) (> k 5))";
  Widget write = text("write");
  write.visible_when = "(<- @x 1)";
  Widget outer = text("outer");
  outer.visible_when = "(begin (<<- k 1) t)";
  rt.set_root(group({local, write, outer}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:local"));
  EXPECT_FALSE(mb.saw("text_line:write"));
  EXPECT_FALSE(mb.saw("text_line:outer"));
  EXPECT_EQ(cvc::state::instance(app)("x").value(), "sentinel");
  const auto warnings = rt.take_reactive_warnings();
  EXPECT_EQ(warnings.size(), 2u);
}

TEST(AriadneReactive, PredicateReadsArePrefixScoped) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  // init scoped to the same prefix writes ui.demo.mode; the predicate's (state-get "mode")
  // must read that SAME key (both chroot'd to ui.demo) — matching widget bind resolution.
  ASSERT_TRUE(run_init(app, "ui.demo", "(state-set \"mode\" \"on\")", nullptr));
  Widget w = text("shown");
  w.visible_when = "(= (state-get \"mode\") \"on\")";
  rt.set_root(group({w}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:shown"));
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.mode").value(), "on"); // confirms the key
}

TEST(AriadneReactive, RunawayPredicateIsCappedNotHung) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget w = text("shown");
  w.visible_when = "(while true 1)"; // never terminates; while yields, so the cap fires
  rt.set_root(group({w}));
  rt.render();                             // must return (the step/time cap), not hang the walk
  EXPECT_FALSE(mb.saw("text_line:shown")); // capped -> fail-safe hidden
  std::vector<std::string> warns = rt.take_reactive_warnings();
  ASSERT_EQ(warns.size(), 1u);
  EXPECT_NE(warns[0].find("budget"), std::string::npos);
}

// PR-C render-pass park safety: a park verb (msg-recv/await/http-get/fetch) in a reactive predicate
// is NOT in the read-lane allowlist, so it is DENIED — the render walk cannot park (its private
// scheduler is never pumped; a park there would silent-nil). render() must return, hidden +
// reported.
TEST(AriadneReactive, ParkVerbInPredicateIsDeniedNotHung) {
  // Both park verbs (msg-recv AND await) must be denied in the reactive read lane — neither is in
  // the read-lane allowlist, so a predicate using one is unbound → fail-safe hidden, render
  // returns.
  for (const char *predicate : {"(msg-recv \"x\")", "(await 1)"}) {
    cvc::app app;
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    Widget w = text("shown");
    w.visible_when = predicate;
    rt.set_root(group({w}));
    rt.render(); // MUST return — the read lane cannot park/block
    EXPECT_FALSE(mb.saw("text_line:shown")) << "predicate: " << predicate; // denied -> hidden
    EXPECT_FALSE(rt.take_reactive_warnings().empty()) << "predicate: " << predicate; // and reported
  }
}

// PR-C end-to-end: a runaway on:tick resident (a body that never parks) is bounded by the
// per-activation budget wired in ensure_resident — drain() returns, and the scheduler recovers so a
// subsequently-installed healthy resident still fires.
TEST(AriadneResident, RunawayTickResidentIsBoundedAndSchedulerRecovers) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_tick_program("(while true (+ 1 1))"); // runaway: the body never parks
  rt.render();
  rt.drain(); // MUST return (per-activation budget aborts the body; the pump caps regardless)
  // Replace with a healthy resident; if the runaway had wedged the scheduler this would never fire.
  rt.set_tick_program("(state-set \"tick.flag\" \"1\")");
  for (int i = 0; i < 4; ++i) {
    rt.render();
    rt.drain();
  }
  EXPECT_EQ(cvc::state::instance(app)("tick.flag").value(), "1");
}

TEST(AriadneReactive, StringValueIsTruthyAndUnsetKeyIsCleanlyFalsy) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_init(app, "", "(state-set \"flag\" \"0\")", nullptr));
  Widget shown = text("shown");
  shown.visible_when = "(state-get \"flag\")"; // a bare string read is non-nil -> TRUTHY (§4.3)
  Widget hidden = text("hidden");
  hidden.visible_when = "(state-get \"never_set\")"; // missing -> nil -> cleanly falsy
  rt.set_root(group({shown, hidden}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:shown"));           // string "0" is truthy
  EXPECT_FALSE(mb.saw("text_line:hidden"));         // nil is falsy
  EXPECT_TRUE(rt.take_reactive_warnings().empty()); // nil is a clean falsy, NOT an error
}

TEST(AriadneReactive, DistinctBrokenPredicatesWarnIndependently) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget a = text("a");
  a.visible_when = "(> (int"; // parse error
  Widget b = text("b");
  b.visible_when = "(foobar 1 2)"; // parses, but foobar is unbound -> distinct eval error
  Widget c = text("c");
  c.visible_when = "(> (int"; // IDENTICAL to a -> same message -> collapses
  rt.set_root(group({a, b, c}));
  rt.render();
  std::vector<std::string> warns = rt.take_reactive_warnings();
  EXPECT_EQ(warns.size(), 2u); // two distinct causes; the duplicate does not add a third
}

TEST(AriadneReactive, HiddenMenuIsSkippedEntirely) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget hidden_menu = menu("File", {menu_action("Open", "open")});
  hidden_menu.visible_when = "(state-exists \"never\")"; // false
  rt.set_root(menubar({hidden_menu, menu("Edit", {menu_action("Copy", "copy")})}));
  rt.render();
  EXPECT_FALSE(mb.saw("begin_menu:File")); // hidden -> no begin (and so no end) pairing
  EXPECT_TRUE(mb.saw("begin_menu:Edit"));  // its sibling still renders
}

TEST(AriadneReactive, HiddenGridChildConsumesNoCell) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget g;
  g.kind = Kind::Group;
  g.layout.kind = LayoutKind::Grid;
  g.layout.col_widths = {{Unit::Px, 10}, {Unit::Px, 10}};
  Widget b = text("b");
  b.visible_when = "(state-exists \"never\")"; // hidden middle child
  g.children = {text("a"), b, text("c")};
  rt.set_root(group({g}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:a"));
  EXPECT_FALSE(mb.saw("text_line:b")); // hidden
  EXPECT_TRUE(mb.saw("text_line:c"));
  EXPECT_EQ(mb.times("next_cell"), 2); // only the 2 VISIBLE children take a cell (no shift)
}

TEST(AriadneReactive, ReadLaneStillExcludesMaterializersAndSideEffects) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  // Compounds are now allowed, but the SIZE-DOUBLING materializers (no output cap) and the
  // side-effect / invoke builtins are still not bound: a predicate using one is an unbound
  // symbol -> fail-safe hidden. Locks the allowlist against re-admitting an amplifier.
  Widget wc = text("uses_concat");
  wc.visible_when = "(is-string (str-concat \"a\" \"b\"))"; // str-concat OUT (string doubler)
  Widget wp = text("uses_append");
  wp.visible_when = "(is-list (append (list 1) (list 2)))"; // append OUT (list materializer)
  Widget wa = text("uses_apply");
  wa.visible_when = "(apply and (list #t))"; // apply OUT (invoke)
  Widget wpr = text("uses_print");
  wpr.visible_when = "(begin (print \"x\") #t)"; // print OUT (I/O)
  rt.set_root(group({wc, wp, wa, wpr}));
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:uses_concat"));
  EXPECT_FALSE(mb.saw("text_line:uses_append"));
  EXPECT_FALSE(mb.saw("text_line:uses_apply"));
  EXPECT_FALSE(mb.saw("text_line:uses_print"));
  EXPECT_FALSE(rt.take_reactive_warnings().empty()); // each reported an unbound symbol
}

TEST(AriadneReactive, CompoundsAndAllowedFormsNowWork) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  // With memoized values_equal + bounded to_string, compound values and structural equality
  // are safe and usable; let/if/list/length/quote are all allowed.
  Widget eq = text("eq");
  eq.visible_when = "(= (quote (1 2 3)) (quote (1 2 3)))"; // structural equality -> shown
  Widget ne = text("ne");
  ne.visible_when = "(= (quote (1 2)) (quote (9 9)))"; // unequal -> hidden
  Widget lst = text("lst");
  lst.visible_when = "(let ((xs (list 1 2 3))) (> (length xs) 2))"; // 3 > 2 -> shown
  rt.set_root(group({eq, ne, lst}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:eq"));
  EXPECT_FALSE(mb.saw("text_line:ne"));
  EXPECT_TRUE(mb.saw("text_line:lst"));
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// The stdlib is in every program lane's environment, and a predicate gets its pure, bounded
// subset (a scalar, or a result no bigger than its argument).
TEST(AriadneStdlib, PredicateGetsThePureBoundedSubset) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_init(app, "", "(state-set \"name\" \"caf\xC3\xA9\")", nullptr));
  Widget len = text("len");
  len.visible_when = "(= (string.length (state-get \"name\")) 4)"; // codepoints -> shown
  Widget up = text("up");
  up.visible_when = "(string.starts-with (string.upper (state-get \"name\")) \"CAF\")";
  Widget math = text("math");
  math.visible_when = "(= (math.floor (math.sqrt 17)) 4)";
  Widget bytes = text("bytes");
  bytes.visible_when = "(= (bytes.byte-at b\"\\x01\\xff\" 1) 255)";
  rt.set_root(group({len, up, math, bytes}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:len"));
  EXPECT_TRUE(mb.saw("text_line:up"));
  EXPECT_TRUE(mb.saw("text_line:math"));
  EXPECT_TRUE(mb.saw("text_line:bytes"));
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// The materializers run in a predicate as sliced data steps, and collections.map/filter/reduce
// take a lambda there; math.random stays out (a predicate must be deterministic).
TEST(AriadneStdlib, PredicateRunsTheMaterializersButNotRandom) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_init(app, "", "(state-set \"csv\" \"b,a,c,a\")", nullptr));
  const std::vector<std::pair<const char *, const char *>> shown = {
      {"split", "(= (length (string.split (state-get \"csv\") \",\")) 4)"},
      {"join", "(= (string.join (collections.sort (string.split (state-get \"csv\") \",\")) \"\") "
               "\"aabc\")"},
      {"replace", "(= (string.replace (state-get \"csv\") \",\" \"\") \"baca\")"},
      {"bytes", "(= (bytes.decode (bytes.concat (bytes.slice (string.encode \"xab\") 1) "
                "(string.encode \"!\"))) \"ab!\")"},
      {"map", "(= (collections.map (list 1 2 3) (lambda (x) (* x x))) (list 1 4 9))"},
      {"filter", "(= (length (collections.filter (collections.range 10) (lambda (x) (> x 6)))) 3)"},
      {"reduce", "(= (collections.reduce (collections.range 5) (lambda (a x) (+ a x)) 0) 10)"},
      {"unique", "(= (collections.unique (string.split (state-get \"csv\") \",\")) "
                 "(list \"b\" \"a\" \"c\"))"},
      {"sort-by", "(= (collections.sort-by (list (list \"v10\") (list \"v9\")) 0) "
                  "(list (list \"v9\") (list \"v10\")))"},
      {"dicts", "(= (collections.dict-keys (collections.dict-merge (dict \"a\" 1) (dict \"b\" 2))) "
                "(list \"a\" \"b\"))"},
      {"shape", "(= (collections.flatten (collections.zip (list 1 2) (collections.reverse (list 3 "
                "4)))) (list 1 4 2 3))"},
      {"codepage", "(= (bytes.decode (string.encode \"caf\xC3\xA9\" \"cp1252\") \"cp1252\") "
                   "\"caf\xC3\xA9\")"},
      {"from-list", "(= (bytes.to-list (bytes.from-list (list 1 255))) (list 1 255))"},
      {"bits", "(= (bit-or (shift-left (bit-and 29 15) 4) (shift-right 29 4)) 209)"}};
  std::vector<Widget> widgets;
  for (const auto &[name, pred] : shown) {
    widgets.push_back(text(name));
    widgets.back().visible_when = pred;
  }
  Widget rnd = text("rnd");
  rnd.visible_when = "(< (math.random) 2)"; // unbound -> fail-safe hidden
  widgets.push_back(rnd);
  rt.set_root(group(widgets));
  rt.render();
  for (const auto &[name, pred] : shown)
    EXPECT_TRUE(mb.saw(std::string("text_line:") + name)) << pred;
  EXPECT_FALSE(mb.saw("text_line:rnd"));
  const auto warns = rt.take_reactive_warnings();
  ASSERT_EQ(warns.size(), 1u) << (warns.empty() ? "" : warns[0]);
  EXPECT_NE(warns[0].find("math.random"), std::string::npos) << warns[0];
}

// A predicate's deep-data work runs a slice per step, so its step and time caps cut a huge
// materializer instead of the frame waiting for it. data.step_nodes comes from the app tree.
TEST(AriadneStdlib, PredicateMaterializerIsCutByTheEvalBudget) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("state_exec.defaults.data.step_nodes").value("1");
  Widget big = text("big");
  big.visible_when = "(> (length (collections.range 120000)) 0)"; // > 100000 one-node steps
  rt.set_root(group({big}));
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:big"));
  auto warns = rt.take_reactive_warnings();
  ASSERT_FALSE(warns.empty());
  // Cut by the step cap or the time cap, whichever comes first. The time cap reads the same
  // whether it expires between steps or the job's own deadline poll sees it first, as on a slow
  // Debug build: both throw evaluation_timeout.
  EXPECT_NE(warns[0].find("exceeded the eval budget"), std::string::npos) << warns[0];

  // A 0 here still slices, at the host's 1024 nodes a step, and an ordinary call finishes. It is
  // kept small so it fits the 5 ms time cap in a Debug build on a loaded CI runner.
  cvc::state::instance(app)("state_exec.defaults.data.step_nodes").value("0");
  Widget fits = text("fits");
  fits.visible_when = "(= (length (collections.range 1000)) 1000)";
  rt.set_root(group({fits}));
  MockBackend mb2;
  rt.set_backend(&mb2);
  rt.render();
  EXPECT_TRUE(mb2.saw("text_line:fits"));
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// A lambda a predicate passes to collections.map runs on the predicate's own evaluator: the
// special-form gate, the reduced environment and the caps all hold inside it.
TEST(AriadneStdlib, PredicateLambdasStayInsideThePredicateRules) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget macro = text("macro");
  macro.visible_when = "(collections.map (list 1) (lambda (x) (defmacro m () 1)))";
  rt.set_root(group({macro}));
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:macro"));
  auto warns = rt.take_reactive_warnings();
  ASSERT_FALSE(warns.empty());
  EXPECT_NE(warns[0].find("not permitted"), std::string::npos) << warns[0];

  Widget write = text("write");
  write.visible_when = "(collections.map (list 1) (lambda (x) (state-set \"leak\" \"1\")))";
  rt.set_root(group({write}));
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:write"));
  EXPECT_FALSE(rt.take_reactive_warnings().empty());
  EXPECT_NE(cvc::state::instance(app)("leak").value(), "1");

  Widget spin = text("spin");
  spin.visible_when = "(collections.map (list 1) (lambda (x) (while t 1)))";
  rt.set_root(group({spin}));
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:spin"));
  warns = rt.take_reactive_warnings();
  ASSERT_FALSE(warns.empty());
  EXPECT_NE(warns[0].find("exceeded the eval budget"), std::string::npos) << warns[0];
}

TEST(AriadneStdlib, ActionLaneCallsLambdasThroughMapAndApply) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "(begin (state-set \"out\" (string.join (collections.map "
                                  "(string.split \"a b c\" \" \") (lambda (w) (string.upper w))) "
                                  "\"-\")) (state-set \"sum\" (apply (lambda (a b) (+ a b)) "
                                  "(list 2 3))))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("ui.out").value(), "A-B-C");
  EXPECT_EQ(cvc::state::instance(app)("ui.sum").value(), "5");
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

TEST(AriadneStdlib, InitAndActionLanesReachTheWholeStdlib) {
  cvc::app app;
  std::vector<std::string> errs;
  ASSERT_TRUE(run_init(app, "ui",
                       "(state-set \"words\" (string.join (collections.reverse "
                       "(string.split \"a b c\" \" \")) \",\"))",
                       &errs))
      << (errs.empty() ? std::string("(no error)") : errs[0]);
  EXPECT_EQ(cvc::state::instance(app)("ui.words").value(), "c,b,a");

  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "(state-set \"shout\" (string.upper (state-get \"words\")))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("ui.shout").value(), "C,B,A");
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

TEST(AriadneStdlib, ActionHitsTheAllocationLimitAndIsReported) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  // The app's exec scheduler reads limits.max_alloc_bytes on every submission.
  cvc::state::instance(app)("state_exec.defaults.limits.max_alloc_bytes").value("1024");
  rt.set_root(group({button("Big", "(state-set \"n\" (length (collections.range 1000)))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  EXPECT_FALSE(cvc::state::instance(app)("n").value() == "1000"); // failed before the write
  const auto warns = rt.take_reactive_warnings();
  ASSERT_FALSE(warns.empty());
  // The refused allocation is a MemoryError the action didn't catch: it failed, and the report
  // names the class and message (docs/STATE_EXEC_EXCEPTIONS.md 2.6).
  EXPECT_NE(warns[0].find("action program failed: MemoryError: "), std::string::npos) << warns[0];

  // A limit that fits lets the same action finish.
  cvc::state::instance(app)("state_exec.defaults.limits.max_alloc_bytes").value("1048576");
  mb.button_click = true;
  rt.render();
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("n").value(), "1000");
}

// An action's memory budget is the tree setting ariadne.limits.action_max_memory (default
// 4 MiB, 0 = none), read on every submission; it also bounds each native call's allocations.
TEST(AriadneStdlib, ActionMemoryBudgetIsATreeSetting) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  auto &root = cvc::state::instance(app);
  // 10000 elements are well over the old fixed 256 KiB and well under 4 MiB.
  rt.set_root(group({button("Big", "(state-set \"n\" (length (collections.range 10000)))")}));
  const auto click = [&] {
    root("n").value(std::string("-"));
    mb.button_click = true;
    rt.render();
    rt.drain();
    return root("n").value();
  };
  EXPECT_EQ(click(), "10000"); // the 4 MiB default
  EXPECT_TRUE(rt.take_reactive_warnings().empty());

  root("ariadne.limits.action_max_memory").value(std::string("65536"));
  EXPECT_EQ(click(), "-"); // over the budget: failed before the write
  const auto warns = rt.take_reactive_warnings();
  ASSERT_FALSE(warns.empty());
  EXPECT_NE(warns[0].find("action program failed: MemoryError: "), std::string::npos) << warns[0];

  root("ariadne.limits.action_max_memory").value(std::string("0")); // no limit
  EXPECT_EQ(click(), "10000");
  root("ariadne.limits.action_max_memory").value(std::string("lots")); // unparsable: default
  EXPECT_EQ(click(), "10000");
}

// A finished action's process is reaped from the app scheduler, and a function it defined (bound
// in the scope it captured: a reference cycle) is freed by the cycle collector of group 0: the app
// scheduler's own registry, which the scheduler binds whenever it runs (S1.1; S1.md's AH-1). Read
// through the thread's own registry, which nothing feeds now, the case would pass whatever the
// actions leaked. Each action hands its function to the host, which holds it until every action
// has ended: the scopes are live then, so whatever collections ran, group 0's registry tracks each
// of them, and the thread's own none. Let go, they are cycles that group 0's collection frees.
TEST(AriadneHeap, FinishedActionsAreReapedAndTheirCyclesFreed) {
  namespace se = cvc::state_exec;
  cvc::app app;
  std::vector<se::value_t> held;
  std::vector<std::weak_ptr<se::environment>> scopes;
  register_action_intrinsics(app, [&](std::shared_ptr<se::environment> env,
                                      se::intrinsics_context &) {
    se::builtins::register_fn(env, "hand-over", [&](std::span<const se::value_t> a) {
      if (!a.empty())
        if (const auto *c = std::get_if<se::closure_ptr>(&a[0].v)) {
          held.push_back(a[0]);
          scopes.push_back((*c)->env_snapshot);
        }
      return se::value_t{};
    });
  });
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button(
      "Go", "(begin (defun helper (x) x) (hand-over helper) (state-set \"n\" (helper 7)))")}));
  se::cycle_registry *const reg = app.exec_scheduler().registry();
  ASSERT_NE(reg, nullptr) << "the app scheduler has no registry of its own";
  se::collect_cycles(*reg);
  const std::size_t before = se::tracked_objects(*reg);
  for (int i = 0; i < 20; ++i) {
    mb.button_click = true;
    rt.render();
    rt.drain();
  }
  EXPECT_EQ(cvc::state::instance(app)("n").value(), "7");
  EXPECT_EQ(app.exec_scheduler().process_count(), 0); // every finished action was reaped
  ASSERT_EQ(scopes.size(), 20u);
  std::set<const se::environment *> distinct;
  for (const auto &w : scopes)
    if (const auto e = w.lock())
      distinct.insert(e.get());
  EXPECT_EQ(distinct.size(), 20u) << "the host holds every action's scope";
  se::collect_cycles(*reg); // the held scopes are live: it keeps them
  EXPECT_GE(se::tracked_objects(*reg), before + distinct.size())
      << "the actions' scopes are not in group 0's registry";
  held.clear(); // now only their cycles hold them
  se::collect_cycles(*reg);
  std::size_t alive = 0;
  for (const auto &w : scopes)
    alive += w.expired() ? 0 : 1;
  EXPECT_EQ(alive, 0u) << "group 0's collection did not free the actions' cycles";
  EXPECT_LE(se::tracked_objects(*reg), before); // the 20 action scopes are gone
}

// An action's live values count against its memory budget, not only its state-tree writes.
TEST(AriadneHeap, AnActionsLiveValuesCountAgainstItsBudget) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  auto &root = cvc::state::instance(app);
  rt.set_root(group({button("Keep", "(begin (set keep (list)) "
                                    "(append keep (collections.range 1000)) "
                                    "(append keep (collections.range 1000)) "
                                    "(append keep (collections.range 1000)) "
                                    "(append keep (collections.range 1000)) "
                                    "(append keep (collections.range 1000)) "
                                    "(append keep (collections.range 1000)) "
                                    "(state-set \"n\" \"kept\"))")}));
  const auto click = [&] {
    root("n").value(std::string("-"));
    mb.button_click = true;
    rt.render();
    rt.drain();
    return root("n").value();
  };
  EXPECT_EQ(click(), "kept"); // well under the 4 MiB default
  root("ariadne.limits.action_max_memory").value(std::string("200000"));
  EXPECT_EQ(click(), "-"); // 6000 live elements are over 200 KB: killed before the write
  EXPECT_FALSE(rt.take_reactive_warnings().empty());
}

TEST(AriadneReactive, DeniedSpecialFormsAreRejectedNotRun) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  // The special-form gate denies the code-gen / object-graph forms. In particular the
  // defclass-method nested-eval hang is rejected at the FORM, before the constructor runs —
  // so it is hidden + warned, never the uncapped nested loop. render() must return.
  Widget wdc = text("wdc");
  wdc.visible_when = "(begin (defclass B (init (self) (while 1 1))) (B))"; // defclass denied
  Widget wev = text("wev");
  wev.visible_when = "(eval (quote #t))"; // eval denied
  Widget wdm = text("wdm");
  wdm.visible_when = "(begin (defmacro m () #t) #t)"; // defmacro denied
  rt.set_root(group({wdc, wev, wdm}));
  rt.render(); // must return, not hang
  EXPECT_FALSE(mb.saw("text_line:wdc"));
  EXPECT_FALSE(mb.saw("text_line:wev"));
  EXPECT_FALSE(mb.saw("text_line:wdm"));
  EXPECT_FALSE(rt.take_reactive_warnings().empty());
}

TEST(AriadneReactive, StateDataDagIsCopiedBoundedNotHung) {
  cvc::app app;
  // The full-env init lane plants a physically-tiny SHARED DAG (~30 nodes, 2^30 logical) in
  // typed data. A read-lane predicate then reads it via state-data-get -> deep_copy. deep_copy
  // is memoized, so the copy is bounded (physical size); an un-memoized copy would hang/OOM.
  ASSERT_TRUE(run_init(app, "ui.demo",
                       "(begin (set d (list 0 0)) (set i 0) "
                       "(while (< i 30) (begin (set d (list d d)) (set i (+ i 1)))) "
                       "(state-data-set \"bomb\" d))",
                       nullptr));
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget w = text("shown");
  w.visible_when = "(is-null (state-data-get \"bomb\"))"; // reads the DAG each frame
  rt.set_root(group({w}));
  rt.render(); // must return promptly (memoized deep_copy), not hang or OOM
  EXPECT_FALSE(mb.saw("text_line:shown"));          // is-null of a non-nil value -> hidden
  EXPECT_TRUE(rt.take_reactive_warnings().empty()); // completed cleanly, no cap/error
}

TEST(AriadneReactive, EnabledWhenGreysOutAndReacts) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_init(app, "", "(state-set \"n\" \"3\")", nullptr));
  Widget w = button("Go", "go");
  w.enabled_when = "(> (int (state-get \"n\")) 5)"; // 3 > 5 -> false -> disabled
  rt.set_root(group({w}));
  rt.render();
  EXPECT_TRUE(mb.saw("begin_disabled")); // wrapped in a disabled scope
  EXPECT_TRUE(mb.saw("button:Go"));      // still DRAWN (greyed, not skipped)
  EXPECT_TRUE(mb.saw("end_disabled"));

  cvc::state::instance(app)("n").value(10); // now above threshold -> enabled
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw("begin_disabled")); // enabled -> no wrap
  EXPECT_TRUE(mb.saw("button:Go"));
}

TEST(AriadneReactive, DisabledWhenDisablesWhenTrue) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_init(app, "", "(state-set \"lock\" \"1\")", nullptr));
  Widget w = button("Go", "go");
  w.disabled_when = "(state-exists \"lock\")"; // present -> true -> disabled
  rt.set_root(group({w}));
  rt.render();
  EXPECT_TRUE(mb.saw("begin_disabled"));
  EXPECT_TRUE(mb.saw("end_disabled"));
}

TEST(AriadneReactive, EnabledWhenBrokenPredicateDisablesFailSafe) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget w = button("Go", "go");
  w.enabled_when = "(> (int"; // parse error -> fail-safe DISABLED
  rt.set_root(group({w}));
  rt.render();
  EXPECT_TRUE(mb.saw("begin_disabled")); // broken predicate -> disabled, not enabled
  EXPECT_TRUE(mb.saw("button:Go"));
  EXPECT_FALSE(rt.take_reactive_warnings().empty());
}

TEST(AriadneReactive, NoEnableFieldsMeansNoDisabledScope) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "go")})); // no enabled_when/disabled_when
  rt.render();
  EXPECT_FALSE(mb.saw("begin_disabled")); // no scope opened when neither field is set
  EXPECT_TRUE(mb.saw("button:Go"));
}

TEST(AriadneReactive, ComputedTextValueFromExpression) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_init(app, "", "(state-set \"n\" \"7\")", nullptr));
  cvc::state::instance(app)("demo.k").value(std::string("hi"));
  Widget computed = text_bound("N1", "(+ (int (state-get \"n\")) 1)"); // bind is an expr: n+1
  Widget raw = text_bound("Raw", "(state-get \"n\")");                 // expr returning a string
  Widget path = text_bound("V", "demo.k"); // a dotted path (not an expr)
  rt.set_root(group({computed, raw, path}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_value:N1=8"));  // computed (7+1) + coerced to a string
  EXPECT_TRUE(mb.saw("text_value:Raw=7")); // a string result shows RAW (no quotes)
  EXPECT_TRUE(mb.saw("text_value:V=hi"));  // a dotted path is still a plain state read
  cvc::state::instance(app)("n").value(9);
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("text_value:N1=10")); // reacts to state each frame
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

TEST(AriadneReactive, ComputedTextBrokenExprIsEmptyAndWarns) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget t = text_bound("X", "(+ (int"); // parse error -> fail-safe EMPTY value
  rt.set_root(group({t}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_value:X=")); // empty value, still drawn (not hung/crashed)
  EXPECT_FALSE(rt.take_reactive_warnings().empty());
}

// §4/G6: a combo with a parallel `values:` maps each displayed label to a stored value (e.g. an int
// key). The key holds the VALUE; the combo shows the LABEL at the value's index; a select writes
// the mapped value. This makes an int/enum-keyed control (volren.supersample, …) declarable.
TEST(AriadneRuntime, ComboValueMappingReadsAndWrites) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  // The key holds the VALUE "4"; options [Off,2x,4x] map to values [0,2,4], so 4 -> index 2.
  cvc::state::instance(app)("ss").value(std::string("4"));
  Widget c = combo("Supersample", "ss", {"Off", "2x", "4x"}, "");
  c.values = {"0", "2", "4"};
  rt.set_root(group({c}));
  rt.render();
  EXPECT_TRUE(mb.saw("combo:Supersample=2")); // read: value "4" shows at index 2 (the "4x" label)
  // Now select index 1 ("2x") -> the key must store the MAPPED value "2", not the label "2x".
  mb.combo_ret = IndexEdit{/*changed*/ true, /*committed*/ true, /*index*/ 1};
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("ss").value(), "2"); // stored the value, not "2x"
}

// A combo's `on:` runs after a pick's write, off the walk like a Button's — a program on: through
// state_exec at drain. Before, the combo wrote its key and dropped the on:.
TEST(AriadneRuntime, ComboPickFiresOnAfterTheWrite) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget c = combo("Mode", "mode", {"a", "b"});
  c.on = "(state-set \"x\" (state-get \"mode\"))"; // sees the value just written
  rt.set_root(group({c}));
  rt.render();
  rt.drain();
  EXPECT_FALSE(cvc::state::instance(app)("x").initialized()) << "no pick, no fire";
  mb.combo_ret = IndexEdit{/*changed*/ true, /*committed*/ true, /*index*/ 1};
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("mode").value(), "b");
  EXPECT_FALSE(cvc::state::instance(app)("x").initialized()) << "queued, not run in the walk";
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("x").value(), "b");
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// The other bound widgets fire their `on:` on the commit edge too: a checkbox / colour / bound
// menu_item on each committed write; a slider once per commit (drag end, key step), not on every
// live frame of a drag, though it writes on each of those.
TEST(AriadneRuntime, BoundWidgetsFireOnOnCommit) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  std::map<std::string, int> fired;
  for (const char *ev : {"cb", "si", "sf", "col", "mt"})
    rt.on(ev, [&fired, ev] { ++fired[ev]; });
  Widget cb = checkbox("Wire", "wire");
  cb.on = "cb";
  Widget si = slider_int("N", "n", 0, 10, 3);
  si.on = "si";
  Widget sf = slider_float("Speed", "speed", 0.0, 2.0, 1.0);
  sf.on = "sf";
  Widget col = color_widget("Tint", "tint");
  col.on = "col";
  Widget mt = menu_toggle("Grid", "grid");
  mt.on = "mt";
  rt.set_root(group({group({menubar({menu("View", {mt})})}), cb, si, sf, col}));

  // A live drag frame: the sliders write but do not fire.
  mb.slider_int_ret = IntEdit{/*changed*/ true, /*committed*/ false, 7};
  mb.slider_double_ret["speed"] = DoubleEdit{true, false, 1.5};
  rt.render();
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("n").value(), "7");
  EXPECT_TRUE(fired.empty());

  // The commit edge: each widget writes, then its on: runs at drain.
  mb.checkbox_ret = BoolEdit{true, true, true};
  mb.slider_int_ret = IntEdit{true, true, 8};
  mb.slider_double_ret["speed"] = DoubleEdit{true, true, 1.75};
  mb.color_ret = ColorEdit{/*drawn*/ true, true, true, {1, 0, 0}};
  mb.click_toggle = "Grid";
  rt.render();
  EXPECT_TRUE(fired.empty()) << "queued, not run in the walk";
  rt.drain();
  for (const char *ev : {"cb", "si", "sf", "col", "mt"})
    EXPECT_EQ(fired[ev], 1) << ev;
  EXPECT_EQ(cvc::state::instance(app)("wire").value(), "1");
  EXPECT_EQ(cvc::state::instance(app)("n").value(), "8");
  EXPECT_EQ(cvc::state::instance(app)("grid").value(), "1");
}

// A radio stores what a combo stores and fires its on: the same way. MockBackend has no radio of
// its own, so this also checks Backend::radio's fallback: the radio is drawn as a combo.
TEST(AriadneRuntime, RadioFallsBackToAComboAndWritesTheMappedValue) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  int fired = 0;
  rt.on("ss.changed", [&] { ++fired; });
  Widget r = radio("Samples", "ss", {"Off", "2x", "4x"}, "4", /*row*/ true);
  r.values = {"0", "2", "4"};
  r.on = "ss.changed";
  rt.set_root(group({r}));
  rt.render();
  EXPECT_TRUE(mb.saw("combo:Samples=2")); // seeded "4", shown at index 2
  EXPECT_EQ(cvc::state::instance(app)("ss").value(), "4");
  mb.combo_ret = IndexEdit{/*changed*/ true, /*committed*/ true, /*index*/ 1};
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("ss").value(), "2");
  rt.drain();
  EXPECT_EQ(fired, 1);
}

// §G7: a color widget reads its "r,g,b" key into the backend's picker and writes the edited colour
// back as "r,g,b" on commit. A backend with no colour widget (drawn:false) falls back to text.
TEST(AriadneRuntime, ColorWidgetReadsAndWritesCsv) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("tint").value(std::string("0.2,0.4,0.6"));
  mb.color_ret = ColorEdit{/*drawn*/ true, /*changed*/ false, /*committed*/ false, {0, 0, 0}};
  rt.set_root(group({color_widget("Tint", "tint")}));
  rt.render();
  EXPECT_TRUE(mb.saw("color:Tint"));         // drawn
  EXPECT_NEAR(mb.last_color[0], 0.2f, 1e-4); // read: the key parsed into the picker
  EXPECT_NEAR(mb.last_color[2], 0.6f, 1e-4);
  // Now the picker commits a new colour -> the key stores "r,g,b".
  mb.color_ret = ColorEdit{true, true, true, {0.1f, 0.5f, 0.9f}};
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("tint").value(), "0.1,0.5,0.9");
}

// fmt: hex draws the picker as one "#rrggbb" field (Backend::color_hex), reading and writing the
// same "r,g,b" key; fmt: rgb (the default) the per-channel picker; another fmt warns.
TEST(AriadneRuntime, ColorWidgetFmtHexDrawsTheHexPicker) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("tint").value(std::string("0.2,0.4,0.6"));
  const LoadResult r =
      load_string(app, "meta: { min_libcvc: \"0.0.0\" }\nwindows:\n  - window: W\n    children:\n"
                       "      - color: Hex\n        bind: tint\n        fmt: hex\n"
                       "      - color: Rgb\n        bind: tint\n");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty());
  mb.color_ret = ColorEdit{true, true, true, {0.1f, 0.5f, 0.9f}};
  rt.set_root(r.root);
  rt.render();
  EXPECT_TRUE(mb.saw("color_hex:Hex"));
  EXPECT_FALSE(mb.saw("color:Hex"));
  EXPECT_TRUE(mb.saw("color:Rgb"));
  EXPECT_EQ(cvc::state::instance(app)("tint").value(), "0.1,0.5,0.9");
  const LoadResult bad =
      load_string(app, "meta: { min_libcvc: \"0.0.0\" }\nwindows:\n  - window: W\n    children:\n"
                       "      - color: Odd\n        bind: tint\n        fmt: hsv\n");
  ASSERT_TRUE(bad.ok) << bad.error;
  // The loader's own warning; a build with the schema validator flags the same fmt as well.
  std::vector<std::string> loader_warnings;
  for (const std::string &w : bad.warnings)
    if (w.rfind("ari: schema: ", 0) != 0)
      loader_warnings.push_back(w);
  ASSERT_EQ(loader_warnings.size(), 1u);
  EXPECT_NE(loader_warnings[0].find("not rgb or hex"), std::string::npos) << loader_warnings[0];
  if (cvc::ariadne::have_jsonschema()) {
    bool flagged = false;
    for (const cvc::ariadne::SchemaIssue &i : bad.schema_issues)
      flagged = flagged || i.pointer == "/windows/0/children/0/fmt";
    EXPECT_TRUE(flagged);
  }
}

TEST(AriadneRuntime, ColorWidgetFallsBackToTextWhenBackendCantDraw) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("tint").value(std::string("0.3,0.3,0.3"));
  mb.color_ret = ColorEdit{}; // drawn == false -> the core shows the value as text
  rt.set_root(group({color_widget("Tint", "tint")}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_value:Tint=0.3,0.3,0.3")); // fallback rendered
}

TEST(AriadneReactive, ComputedComboOptionsFromExpression) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("belief").value(std::string("grouped"));
  Widget c = combo("Belief", "belief", {}, "");                 // no static options
  c.options_expr = "(list \"shared\" \"grouped\" \"private\")"; // computed each frame
  rt.set_root(group({c}));
  rt.render();
  EXPECT_TRUE(mb.saw("combo:Belief=1")); // "grouped" is index 1 in the computed list
}

TEST(AriadneReactive, ComputedComboOptionsBrokenExprSkips) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget c = combo("Belief", "belief", {}, "");
  c.options_expr = "(list \"a\""; // parse error -> empty list -> combo not drawn
  rt.set_root(group({c}));
  rt.render();
  EXPECT_FALSE(mb.saw_prefix("combo:"));             // no options -> nothing to show
  EXPECT_FALSE(rt.take_reactive_warnings().empty()); // reported
}

TEST(AriadneReactive, StaticAndComputedTooltips) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_init(app, "", "(state-set \"hint\" \"dynamic\")", nullptr));
  Widget b1 = button("Go", "go");
  b1.tooltip = "click me"; // literal
  Widget b2 = button("Stop", "stop");
  b2.tooltip = "(state-get \"hint\")"; // computed
  rt.set_root(group({b1, b2}));
  rt.render();
  EXPECT_TRUE(mb.saw("button:Go"));
  EXPECT_TRUE(mb.saw("tooltip:click me")); // literal attached after the item
  EXPECT_TRUE(mb.saw("tooltip:dynamic"));  // computed from state
}

TEST(AriadneReactive, NoTooltipMeansNoSetTooltip) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "go")})); // no tooltip
  rt.render();
  EXPECT_FALSE(mb.saw_prefix("tooltip:"));
}

TEST(AriadneReactive, RepeatEmitsNInstancesWithIndexSubstituted) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_init(app, "", "(state-set \"n\" \"3\")", nullptr));
  Widget t = text("Item {i}"); // literal caption with the loop-index token
  t.repeat = "(int (state-get \"n\"))";
  rt.set_root(group({t}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:Item 0"));
  EXPECT_TRUE(mb.saw("text_line:Item 1"));
  EXPECT_TRUE(mb.saw("text_line:Item 2"));
  EXPECT_FALSE(mb.saw("text_line:Item 3")); // exactly n instances
  // reacts: raise the count
  cvc::state::instance(app)("n").value(4);
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:Item 3"));
}

TEST(AriadneReactive, RepeatSubstitutesIndexInBindsForDistinctState) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_init(app, "", "(state-set \"n\" \"2\")", nullptr));
  Widget c = checkbox("on", "items.{i}.on", false); // each instance addresses its own key
  c.repeat = "(int (state-get \"n\"))";
  mb.checkbox_ret = BoolEdit{true, true, true}; // every instance commits true
  rt.set_root(group({c}));
  rt.render();
  EXPECT_EQ(cvc::state::instance(app)("items.0.on").value(), "1");
  EXPECT_EQ(cvc::state::instance(app)("items.1.on").value(), "1"); // distinct, index-substituted
}

// A count that is a state key is the key's value (ARIADNE_SPEC.md 10.2), as a scene node's repeat:
// reads it: resolved as a bind: is, under the document's prefix; a value that is not a number
// counts 0; a literal number is that many. None of it is a program, so nothing warns.
TEST(AriadneReactive, RepeatOfAStateKeyReadsTheKey) {
  cvc::app app;
  Runtime rt(app, "doc");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("doc.feed.count").value(std::string("3"));
  Widget t = text("Item {i}");
  t.repeat = "feed.count";
  rt.set_root(group({t}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:Item 2"));
  EXPECT_FALSE(mb.saw("text_line:Item 3"));
  cvc::state::instance(app)("doc.feed.count").value(std::string("1.9")); // cut to 1
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:Item 0"));
  EXPECT_FALSE(mb.saw("text_line:Item 1"));
  cvc::state::instance(app)("doc.feed.count").value(std::string("many"));
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:Item 0"));
  t.repeat = " 2 ";
  rt.set_root(group({t}));
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:Item 1"));
  EXPECT_FALSE(mb.saw("text_line:Item 2"));
  const std::vector<std::string> w = rt.take_reactive_warnings();
  EXPECT_TRUE(w.empty()) << w.front();
}

// The molecule_view component (components/mol) drawn before its node has a molecule. The molecule
// realizer writes graphics.root.children.<node>.chains once the data: entry's molecule is there,
// and where there are threads that entry loads on a worker, so the first frames find the key
// unwritten. Those frames draw no chain rows and warn about nothing (arigl-web's wasm-mt smoke
// failed on such a warning); once the count is written, they draw a row per chain.
TEST(AriadneReactive, TheMoleculeViewsChainRowsWaitForTheMolecule) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  namespace fs = std::filesystem;
  const fs::path ariadne_dir = fs::path(__FILE__).parent_path().parent_path() / "ariadne";
  if (!fs::is_regular_file(ariadne_dir / "components" / "mol" / "molecule_view.ari"))
    GTEST_SKIP() << "component sources not found at " << ariadne_dir.string();
  cvc::app app;
  register_cvc_uri_handler(app, {ariadne_dir.string()});
  LoadResult lr = load_string(app, "meta: { min_libcvc: \"0.0.0\" }\n"
                                   "import: cvc://components/mol/molecule_view.ari\n"
                                   "windows:\n"
                                   "  - include: molecule_view\n"
                                   "    args: { node: protein }\n");
  ASSERT_TRUE(lr.ok) << lr.error;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(lr.root);
  const auto rows = [&mb] {
    return std::count(mb.log.begin(), mb.log.end(), std::string("checkbox:##show"));
  };
  for (int frame = 0; frame < 3; ++frame) // the molecule still loading: no chains key
    rt.render();
  EXPECT_EQ(rows(), 0);
  std::vector<std::string> w = rt.take_reactive_warnings();
  EXPECT_TRUE(w.empty()) << w.front();
  // The molecule is there: the realizer writes each chain's keys, then the count.
  auto &st = cvc::state::instance(app);
  st("graphics.root.children.protein.chains.0.label").value(std::string("A"));
  st("graphics.root.children.protein.chains.1.label").value(std::string("B"));
  st("graphics.root.children.protein.chains").value(std::string("2"));
  mb.log.clear();
  rt.render();
  EXPECT_EQ(rows(), 2);
  w = rt.take_reactive_warnings();
  EXPECT_TRUE(w.empty()) << w.front();
}

TEST(AriadneReactive, RepeatBrokenCountEmitsNothing) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget t = text("X");
  t.repeat = "(int"; // parse error -> count 0 (fail-safe)
  rt.set_root(group({t}));
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:X"));
  EXPECT_FALSE(rt.take_reactive_warnings().empty());
}

TEST(AriadneReactive, LiteralTooltipStartingWithParenShownVerbatim) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget b = button("Go", "go");
  b.tooltip = "(optional) leave blank to use the default"; // plain text that starts with '('
  rt.set_root(group({b}));
  rt.render();
  EXPECT_TRUE(mb.saw("tooltip:(optional) leave blank to use the default")); // verbatim
  EXPECT_TRUE(rt.take_reactive_warnings().empty()); // NOT misread as a broken expression
}

TEST(AriadneReactive, DisabledWidgetStillEmitsItsTooltip) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_init(app, "", "(state-set \"lock\" \"1\")", nullptr));
  Widget b = button("Go", "go");
  b.disabled_when = "(state-exists \"lock\")";
  b.tooltip = "why disabled";
  rt.set_root(group({b}));
  rt.render();
  // The tooltip is emitted for the disabled widget (inside the disabled scope), so the backend
  // can surface it (ImGuiBackend uses AllowWhenDisabled). Order: begin_disabled … tooltip … end.
  const auto pos = [&](const std::string &s) {
    return std::find(mb.log.begin(), mb.log.end(), s) - mb.log.begin();
  };
  ASSERT_TRUE(mb.saw("begin_disabled"));
  ASSERT_TRUE(mb.saw("tooltip:why disabled"));
  ASSERT_TRUE(mb.saw("end_disabled"));
  EXPECT_LT(pos("begin_disabled"), pos("tooltip:why disabled"));
  EXPECT_LT(pos("tooltip:why disabled"), pos("end_disabled"));
}

TEST(AriadneReactive, RepeatCountOutOfRangeDoubleIsZero) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget t = text("X");
  t.repeat = "(* 1e19 1e19)"; // ~1e38: out of int64 range -> guarded -> fail-safe 0
  rt.set_root(group({t}));
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:X")); // no instances (not UB / a garbage count)
  EXPECT_FALSE(rt.take_reactive_warnings().empty());
}

TEST(AriadneReactive, PredicateEvalsAreIsolatedPerWidget) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  // widget1 defines a function in its per-eval (throwaway) scope and calls it; widget2 must
  // NOT see it — proving each eval is isolated, which is what keeps the read-only-STATE
  // guarantee intact even though set/defun special forms are always available to a predicate.
  Widget one = text("one");
  one.visible_when = "(begin (defun f () #t) (f))"; // defines + calls -> truthy
  Widget two = text("two");
  two.visible_when = "(f)"; // f is unbound in this fresh eval
  rt.set_root(group({one, two}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:one"));  // its own defun is visible within the same eval
  EXPECT_FALSE(mb.saw("text_line:two")); // isolated: f did not leak -> unbound -> hidden
  EXPECT_FALSE(rt.take_reactive_warnings().empty()); // widget2's failure is reported
}

// ---- §11.4 runtime geometry / track persistence (tree.<id>) ----------------------------------
// The two-way edge: the core seeds a window / split-grid from the persisted tree.<id> state before
// the backend opens it, and writes the post-interaction geometry back after — the state node is the
// authority next frame. Driven headlessly through the MockBackend (no ImGui): the backend records
// the seed it was handed and reports a programmable "current" geometry / track list.

TEST(AriadneRuntime, WindowGeometrySeedsBackendFromPersistedState) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  // A geometry persisted under the window's id (which defaults to the label "Inspector").
  cvc::state::instance(app)("ui.demo.tree.Inspector.geometry").value(std::string("10,20,300,400"));
  // A settled window reports back what it was seeded to (so the write-back no-ops via the guard).
  mb.window_geom_ret = WindowGeom{true, true, 10, 20, 300, 400};
  rt.set_root(group({window("Inspector", {text("hi")})}));
  rt.render();
  ASSERT_TRUE(mb.seeded_geom_called);
  EXPECT_TRUE(mb.seeded_geom.has_pos);
  EXPECT_TRUE(mb.seeded_geom.has_size);
  EXPECT_FLOAT_EQ(mb.seeded_geom.x, 10.0f);
  EXPECT_FLOAT_EQ(mb.seeded_geom.y, 20.0f);
  EXPECT_FLOAT_EQ(mb.seeded_geom.w, 300.0f);
  EXPECT_FLOAT_EQ(mb.seeded_geom.h, 400.0f);
}

TEST(AriadneRuntime, WindowGeometryWritesPostInteractionBack) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  // The backend reports a moved/resized window this frame (fractional -> rounded to px on write).
  mb.window_geom_ret = WindowGeom{true, true, 15.4f, 24.6f, 320.2f, 409.8f};
  rt.set_root(group({window("Inspector", {text("hi")})}));
  rt.render();
  EXPECT_FALSE(mb.seeded_geom_called); // nothing persisted yet -> no seed
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.Inspector.geometry").value(), "15,25,320,410");
}

TEST(AriadneRuntime, WindowGeometryRoundTripsAcrossFrames) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.window_geom_ret = WindowGeom{true, true, 40, 50, 200, 150};
  rt.set_root(group({window("W", {text("x")})}));
  rt.render(); // frame 1: writes 40,50,200,150 to state (no prior state -> no seed)
  EXPECT_FALSE(mb.seeded_geom_called);
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.W.geometry").value(), "40,50,200,150");
  // frame 2: the core reads that back and seeds the backend with it.
  mb.seeded_geom_called = false;
  rt.render();
  ASSERT_TRUE(mb.seeded_geom_called);
  EXPECT_FLOAT_EQ(mb.seeded_geom.x, 40.0f);
  EXPECT_FLOAT_EQ(mb.seeded_geom.h, 150.0f);
}

TEST(AriadneRuntime, CollapsedWindowPreservesPersistedSize) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("ui.demo.tree.W.geometry").value(std::string("10,20,300,400"));
  // Collapsed: the backend reports a position but no size (has_size == false).
  mb.window_geom_ret = WindowGeom{true, false, 12, 22, 0, 0};
  rt.set_root(group({window("W", {text("x")})}));
  rt.render();
  // Position follows the drag; the size is back-filled from the seed, never clobbered to 0.
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.W.geometry").value(), "12,22,300,400");
}

TEST(AriadneRuntime, SplitGridTracksSeedAndPersist) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  // A resizable grid with row tracks is a row-split (Layout::is_row_split()).
  Widget g = group({text("top"), text("bottom")});
  g.id = "Split";
  g.layout.kind = LayoutKind::Grid;
  g.layout.resizable = true;
  g.layout.row_heights = {Track{Unit::Px, 80.0f}, Track{Unit::Px, 200.0f}};
  // Persisted pane sizes + a dragged report from the backend.
  cvc::state::instance(app)("ui.demo.tree.Split.tracks").value(std::string("90,210"));
  mb.grid_tracks_ret = {120.0f, 260.0f};
  rt.set_root(group({g}));
  rt.render();
  ASSERT_TRUE(mb.seeded_tracks_called);
  ASSERT_EQ(mb.seeded_tracks.size(), 2u);
  EXPECT_FLOAT_EQ(mb.seeded_tracks[0], 90.0f);
  EXPECT_FLOAT_EQ(mb.seeded_tracks[1], 210.0f);
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.Split.tracks").value(), "120,260");
}

TEST(AriadneRuntime, PlainTableGridDoesNotPersistTracks) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  // A *resizable* grid with only column tracks and NO row tracks is a plain table, not a row-split
  // (is_row_split() = resizable && !row_heights.empty() — false on the empty-rows half): no track
  // edge.
  Widget g = group({text("a"), text("b")});
  g.id = "Table";
  g.layout.kind = LayoutKind::Grid;
  g.layout.resizable = true; // resizable columns, but no row tracks -> still not a row-split
  g.layout.col_widths = {Track{Unit::Px, 100.0f}, Track{Unit::Px, 100.0f}};
  mb.grid_tracks_ret = {5.0f, 6.0f}; // even if the backend reported sizes, the core ignores them
  rt.set_root(group({g}));
  rt.render();
  EXPECT_FALSE(mb.seeded_tracks_called);
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.Table.tracks").value(), ""); // never written
}

TEST(AriadneRuntime, ResizableTableColumnsSeedAndPersist) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  // A resizable grid with column tracks and no row tracks is a resizable table: its column widths
  // take the same two-way edge as a row split's panes, under tree.<id>.columns.
  Widget g = group({text("a"), text("b")});
  g.id = "Table";
  g.layout.kind = LayoutKind::Grid;
  g.layout.resizable = true;
  g.layout.col_widths = {Track{Unit::Px, 100.0f}, Track{Unit::Percent, 100.0f}};
  cvc::state::instance(app)("ui.demo.tree.Table.columns").value(std::string("90,210"));
  mb.grid_columns_ret = {120.0f, 0.0f}; // dragged column 1; column 2 not set
  rt.set_root(group({g}));
  rt.render();
  ASSERT_TRUE(mb.seeded_columns_called);
  ASSERT_EQ(mb.seeded_columns.size(), 2u);
  EXPECT_FLOAT_EQ(mb.seeded_columns[0], 90.0f);
  EXPECT_FLOAT_EQ(mb.seeded_columns[1], 210.0f);
  EXPECT_FALSE(mb.seeded_tracks_called) << "a table has no row-split tracks";
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.Table.columns").value(), "120,0");
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.Table.tracks").value(), "");
}

TEST(AriadneRuntime, OnlyAResizableTablePersistsColumns) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget fixed = group({text("a"), text("b")}); // not resizable: nothing to drag
  fixed.id = "Fixed";
  fixed.layout.kind = LayoutKind::Grid;
  fixed.layout.col_widths = {Track{Unit::Px, 100.0f}, Track{Unit::Px, 100.0f}};
  Widget split = group({text("top"), text("bottom")}); // a row split: tracks, not columns
  split.id = "Split";
  split.layout.kind = LayoutKind::Grid;
  split.layout.resizable = true;
  split.layout.row_heights = {Track{Unit::Px, 80.0f}, Track{Unit::Px, 80.0f}};
  cvc::state::instance(app)("ui.demo.tree.Fixed.columns").value(std::string("1,2"));
  cvc::state::instance(app)("ui.demo.tree.Split.columns").value(std::string("3,4"));
  mb.grid_columns_ret = {5.0f, 6.0f}; // even if the backend reported widths, the core ignores them
  rt.set_root(group({fixed, split}));
  rt.render();
  EXPECT_FALSE(mb.seeded_columns_called);
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.Fixed.columns").value(), "1,2");
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.Split.columns").value(), "3,4");
}

TEST(AriadneRuntime, WindowWithNoGeometryNeitherSeedsNorWrites) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  // Nothing persisted, and a backend that reports no geometry (the FTXUI/terminal default {}): the
  // core must neither seed nor write a spurious "0,0,0,0" (exercises the has_pos||has_size guard).
  mb.window_geom_ret = WindowGeom{}; // has_pos == has_size == false
  rt.set_root(group({window("W", {text("x")})}));
  rt.render();
  EXPECT_FALSE(mb.seeded_geom_called);
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.W.geometry").value(), ""); // no spurious write
}

TEST(AriadneRuntime, WindowGeometryIsKeyedPerId) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  // Two windows with distinct ids must each persist to their own tree.<id>.geometry node — the
  // §11.5.3-rule-5 id-keying the roadmap edit claims. One backend can only report one geometry per
  // frame, so use two runtimes/backends (one per window) to give each a distinct reported geometry.
  MockBackend mb_a;
  rt.set_backend(&mb_a);
  mb_a.window_geom_ret = WindowGeom{true, true, 1, 2, 100, 100};
  rt.set_root(group({window("A", {text("a")})}));
  rt.render();
  Runtime rt2(app, "ui.demo");
  MockBackend mb_b;
  rt2.set_backend(&mb_b);
  mb_b.window_geom_ret = WindowGeom{true, true, 9, 8, 700, 600};
  rt2.set_root(group({window("B", {text("b")})}));
  rt2.render();
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.A.geometry").value(), "1,2,100,100");
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.B.geometry").value(), "9,8,700,600");
}

TEST(AriadneRuntime, PositionOnlyPersistedGeometrySeedsPositionNotZeroSize) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  // A "x,y,0,0" sentinel (a window persisted while collapsed-from-birth) must seed position only —
  // parse_geom sets has_size=false when w/h are non-positive, so no 0x0 size is ever forced.
  cvc::state::instance(app)("ui.demo.tree.W.geometry").value(std::string("10,20,0,0"));
  mb.window_geom_ret = WindowGeom{true, false, 10, 20, 0, 0};
  rt.set_root(group({window("W", {text("x")})}));
  rt.render();
  ASSERT_TRUE(mb.seeded_geom_called);
  EXPECT_TRUE(mb.seeded_geom.has_pos);
  EXPECT_FALSE(mb.seeded_geom.has_size);
}

// ===========================================================================
// §12 channel enforcement — the RUNTIME policy (PR-D), the backstop for dynamic channel names
// ===========================================================================
// set_channel_policy installs the doc's declared/global channels + strict flag. In strict mode a
// program msg-* on an undeclared channel is refused: enforce_channel_policy throws BEFORE
// deliver_to_receivers, so the message is never queued. That delivery outcome
// (pending_message_count on the app scheduler) is the reliable signal — a refused send delivers
// nothing, an allowed send queues one. warn/off pass strict=false (no runtime enforcement — the
// load-time lint handled those). Prefix "" so resolve_channel is identity: a plain name keys to
// itself, "/g" keys to "g".

// Run a one-shot `(msg-send "<ch>" "x")` action under the current policy; return whether it was
// delivered (queued under `key` on the app scheduler). false => the send was refused.
static bool msg_delivered(cvc::app &app, Runtime &rt, MockBackend &mb, const std::string &ch,
                          const std::string &key) {
  rt.set_root(group({button("Go", "(msg-send \"" + ch + "\" \"x\")")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  return app.exec_scheduler().pending_message_count(key) > 0;
}

TEST(AriadneChannelPolicy, StrictRefusesUndeclaredChannel) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({"nav.done"}, {}, /*strict=*/true, /*quiet=*/false);
  EXPECT_FALSE(
      msg_delivered(app, rt, mb, "other", "other")); // undeclared -> refused, not delivered
}

TEST(AriadneChannelPolicy, AllowsDeclaredChannel) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({"nav.done"}, {}, true, false);
  EXPECT_TRUE(msg_delivered(app, rt, mb, "nav.done", "nav.done")); // declared -> allowed, delivered
}

TEST(AriadneChannelPolicy, PermissiveWhenNotStrict) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, /*strict=*/false, false); // warn/off -> no runtime enforcement
  EXPECT_TRUE(msg_delivered(app, rt, mb, "anything", "anything"));
}

TEST(AriadneChannelPolicy, AllowsDeclaredGlobal) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {"app.quit"}, true, false);
  EXPECT_TRUE(
      msg_delivered(app, rt, mb, "/app.quit", "app.quit")); // declared global (key strips /)
}

TEST(AriadneChannelPolicy, RefusesUndeclaredGlobal) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {"app.quit"}, true, false);
  EXPECT_FALSE(
      msg_delivered(app, rt, mb, "/other.g", "other.g")); // not a declared global -> refused
}

TEST(AriadneChannelPolicy, ExemptsHashChannel) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({"nav.done"}, {}, true, false);
  EXPECT_TRUE(msg_delivered(app, rt, mb, "sys#evt", "sys#evt")); // '#'-runtime channel is exempt
}

// ---------------------------------------------------------------------------
// §13.8 async (http-get-async) intrinsic — offline via the cvc::net fake transport.
// ---------------------------------------------------------------------------
namespace {

// A canned transport (PR1's set_http_client seam): returns one fixed response, records the call.
class CannedHttpClient : public cvc::net::HttpClient {
public:
  explicit CannedHttpClient(cvc::net::HttpResponse r) : resp_(std::move(r)) {}
  std::atomic<int> calls{0};
  std::string last_url;
  std::string last_method;
  std::string last_body;
  std::vector<std::string> last_headers;
  std::size_t last_max_bytes = 0;
  cvc::net::HttpResponse send(const cvc::net::HttpRequest &req) override {
    last_url = req.url;
    last_method = req.method;
    last_body = req.body;
    last_headers = req.headers;
    last_max_bytes = req.max_bytes;
    ++calls;
    return resp_;
  }

private:
  cvc::net::HttpResponse resp_;
};

// A transport that blocks in send() until released — proves the verb does NOT block the scheduler.
class BlockingHttpClient : public cvc::net::HttpClient {
public:
  explicit BlockingHttpClient(cvc::net::HttpResponse r) : resp_(std::move(r)) {}
  cvc::net::HttpResponse send(const cvc::net::HttpRequest &) override {
    std::unique_lock<std::mutex> lk(m_);
    cv_.wait(lk, [&] { return release_; });
    return resp_;
  }
  void release() {
    {
      std::lock_guard<std::mutex> lk(m_);
      release_ = true;
    }
    cv_.notify_all();
  }

private:
  std::mutex m_;
  std::condition_variable cv_;
  bool release_ = false;
  cvc::net::HttpResponse resp_;
};

cvc::net::HttpResponse http_ok(long status, std::string body, std::vector<std::string> headers = {},
                               std::string url = "http://ex/x") {
  cvc::net::HttpResponse r;
  r.ok = true;
  r.status = status;
  r.body = std::move(body);
  r.headers = std::move(headers);
  r.canonical_url = std::move(url);
  return r;
}

// Pump render+drain until `pred` holds or the budget elapses (compute_async posts from a background
// worker, so a bounded pump stands in for the nav test's hand-rolled join()).
template <class Pred> bool pump_until(Runtime &rt, Pred pred, int budget_ms = 5000) {
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + milliseconds(budget_ms);
  while (steady_clock::now() < deadline) {
    rt.render();
    rt.drain();
    if (pred())
      return true;
    std::this_thread::sleep_for(milliseconds(2));
  }
  return pred();
}

// The budget of a wait that includes a credential store's save. The save syncs its file, which a
// busy runner's disk can hold up for many seconds. Only a wait that fails takes this long.
constexpr int kDiskWriteBudgetMs = 60000;

// Give every program's context `host` as its async host (ictx.host, td 4.9), as an isolated
// document's context has its group's: a provider registered on `app` ahead of the providers under
// test, so they see it. A test can then tell the context's host from the app's (S1.9).
void use_host_in_contexts(cvc::app &app, cvc::state_exec::async_host *host) {
  register_action_intrinsics(
      app, [host](std::shared_ptr<cvc::state_exec::environment>,
                  cvc::state_exec::intrinsics_context &ictx) { ictx.host = host; });
}

// The spinner (Kind::Spinner): its glyph comes from the host's frame clock, never from state.
// The braille cycle as UTF-8 bytes (a \u literal is the code page's on MSVC without /utf-8).
const char *const kSpin[] = {"\xE2\xA0\x8B", "\xE2\xA0\x99", "\xE2\xA0\xB9", "\xE2\xA0\xB8",
                             "\xE2\xA0\xBC", "\xE2\xA0\xB4", "\xE2\xA0\xA6", "\xE2\xA0\xA7",
                             "\xE2\xA0\x87", "\xE2\xA0\x8F"};

// The text line the default spinner drew for `label`, or "" when it drew none.
std::string spinner_line(const MockBackend &mb, const std::string &label) {
  for (auto it = mb.log.rbegin(); it != mb.log.rend(); ++it)
    if (it->rfind("text_line:", 0) == 0 && it->size() >= label.size() &&
        it->compare(it->size() - label.size(), label.size(), label) == 0)
      return it->substr(10);
  return std::string();
}

// The nav_compute demo's verb: (nav-step) is an async function on the calling program's async host
// (*ictx.host, the app's here), in an `any` provider as the demo registers it. The action parks at
// the call while the kernel runs on the background task pool and fans out over the compute pool,
// then resumes with the call's value. No channel, no msg-recv.
TEST(AriadneAction, NavStepAsAnAsyncFunctionReturnsItsResult) {
  namespace se = cvc::state_exec;
  cvc::app app;
  // An await is charged its call's time (docs/STATE_EXEC_EXCEPTIONS.md 3.8): no cap to run out on
  // a loaded machine. On a loaded Debug runner the kernel can run past the defaults (0.1 s, 5000
  // steps): the caps kill the action, and nav.result is never set.
  cvc::state::instance(app)("ariadne.limits.action_max_steps").value(std::string("0"));
  cvc::state::instance(app)("ariadne.limits.action_max_time").value(std::string("0"));
  app.computePool();
  app.exec_scheduler();
  app.exec_async_host(); // warm them on THIS thread
  register_action_intrinsics(
      app,
      [&app](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        se::register_async_fn(env, *ictx.host, "nav-step",
                              [&app](std::span<const se::value_t>) -> se::async_kernel {
                                return [&app](se::async_call &) -> se::value_t {
                                  std::atomic<int> arrived{0};
                                  app.computePool().parallel_for(256, [&arrived](int i) {
                                    if ((i % 3) == 0)
                                      arrived.fetch_add(1, std::memory_order_relaxed);
                                  });
                                  return se::value_t(std::to_string(arrived.load()));
                                };
                              });
      },
      se::provider_affinity::any);
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "(state-set \"nav.result\" (nav-step))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;
  const bool resumed = pump_until(
      rt, [&] { return !cvc::state::instance(app)("nav.result").value().empty(); }, 30000);
  if (!resumed) {
    std::string why;
    for (const std::string &w : rt.take_reactive_warnings())
      why += "\n  " + w;
    FAIL() << "the parked action never set nav.result" << (why.empty() ? " (no warning)" : why);
  }
  EXPECT_EQ(cvc::state::instance(app)("nav.result").value(), "86");
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

TEST(AriadneSpinner, GlyphsCycleTenASecond) {
  for (int i = 0; i < 10; ++i)
    EXPECT_EQ(spinner_glyph(0.1 * i + 0.01, false), kSpin[i]) << i;
  EXPECT_EQ(spinner_glyph(1.0, false), kSpin[0]) << "round again";
  EXPECT_EQ(spinner_glyph(0.0, true), "|");
  EXPECT_EQ(spinner_glyph(0.15, true), "/");
  EXPECT_EQ(spinner_glyph(0.25, true), "-");
  EXPECT_EQ(spinner_glyph(0.35, true), "\\");
  EXPECT_EQ(spinner_glyph(-3.0, false), kSpin[0]);
  EXPECT_EQ(spinner_glyph(std::nan(""), true), "|");
  EXPECT_EQ(spinner_glyph(1e300, false), kSpin[0]);
}

TEST(AriadneSpinner, TurnsByTheFrameClock) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({spinner("Loading"), spinner("Plain", "", /*ascii*/ true)}));
  rt.set_frame_clock(0.0);
  rt.render();
  EXPECT_EQ(spinner_line(mb, "Loading"), std::string(kSpin[0]) + " Loading");
  EXPECT_EQ(spinner_line(mb, "Plain"), "| Plain");
  EXPECT_EQ(rt.frame_clock(), 0.0);
  rt.set_frame_clock(0.1);
  rt.render();
  EXPECT_EQ(spinner_line(mb, "Loading"), std::string(kSpin[1]) + " Loading");
  EXPECT_EQ(spinner_line(mb, "Plain"), "/ Plain");

  // Unpinned, the clock is the steady clock read at each render().
  rt.set_frame_clock(std::nullopt);
  rt.render();
  const double t0 = rt.frame_clock();
  const std::string before = spinner_line(mb, "Loading");
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  rt.render();
  EXPECT_GE(rt.frame_clock() - t0, 0.15);
  EXPECT_NE(spinner_line(mb, "Loading"), before) << "a step every 0.1 s";
}

TEST(AriadneSpinner, TurnsWhileTheDocumentsProgramIsParked) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({spinner("Waiting")}));
  rt.set_tick_program("(begin (state-set \"parked\" \"yes\") (msg-recv \"nothing.comes\"))");
  std::set<std::string> seen;
  for (int f = 0; f < 10; ++f) {
    rt.set_frame_clock(0.1 * f + 0.01);
    rt.render();
    rt.drain();
    seen.insert(spinner_line(mb, "Waiting"));
  }
  EXPECT_EQ(cvc::state::instance(app)("parked").value(), "yes");
  EXPECT_EQ(seen.size(), 10u) << "every frame a step on, the program parked throughout";
}

TEST(AriadneSpinner, DisabledStandsStillHiddenIsNotDrawnBindIsTheLabel) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("job.name").value("feed");
  Widget off = spinner("Off");
  off.enabled_when = "(= 1 2)";
  Widget hidden = spinner("Hidden");
  hidden.visible_when = "(= 1 2)";
  rt.set_root(
      group({off, hidden, spinner("", "job.name"),
             spinner("", "(string.join (list \"Loading\" (state-get \"job.name\")) \" \")")}));
  rt.set_frame_clock(0.35);
  rt.render();
  EXPECT_EQ(spinner_line(mb, "Off"), std::string(kSpin[0]) + " Off") << "disabled: no turning";
  EXPECT_TRUE(mb.saw("begin_disabled"));
  EXPECT_EQ(spinner_line(mb, "Hidden"), "");
  EXPECT_TRUE(mb.saw("text_line:" + std::string(kSpin[3]) + " feed")) << "a state path";
  EXPECT_TRUE(mb.saw("text_line:" + std::string(kSpin[3]) + " Loading feed")) << "computed";
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

std::string node_data_string(cvc::app &app, const char *path) {
  const boost::any d = cvc::state::instance(app)(path).data();
  const std::string *s = boost::any_cast<std::string>(&d);
  return s ? *s : std::string();
}

} // namespace

TEST(AriadneNetIntrinsics, HttpGetAsyncAwaitsResponseDict) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  cvc::app app;
  auto *fake = new CannedHttpClient(http_ok(200, "hi", {"Content-Type: text/plain"}));
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  register_net_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "(begin"
                                  "  (set r (msg-recv (http-get-async \"http://ex/x\")))"
                                  "  (state-set \"r.status\" (get-attr r \"status\"))"
                                  "  (state-set \"r.ok\" (get-attr r \"ok\"))"
                                  "  (state-set \"r.error\" (get-attr r \"error\"))"
                                  "  (state-data-set \"r.body\" (get-attr r \"body\")))")}));
  mb.button_click = true;
  rt.render();
  rt.drain(); // http-get-async launches the worker; the action parks on msg-recv (drain never
              // blocks)
  mb.button_click = false;

  ASSERT_TRUE(pump_until(rt, [&] {
    return !cvc::state::instance(app)("r.status").value().empty();
  })) << "the parked action never resumed";
  EXPECT_EQ(cvc::state::instance(app)("r.status").value(), "200");
  EXPECT_EQ(cvc::state::instance(app)("r.ok").value(), "true");
  EXPECT_EQ(cvc::state::instance(app)("r.error").value(), ""); // empty on success
  EXPECT_EQ(node_data_string(app, "r.body"), "hi"); // the bytes body round-trips byte-exact
  EXPECT_EQ(fake->calls.load(), 1);
  EXPECT_EQ(fake->last_url, "http://ex/x");
}

TEST(AriadneNetIntrinsics, HttpGetAsyncErrorPathResumesWithErrorDict) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  cvc::app app;
  cvc::net::HttpResponse err;
  err.ok = false;
  err.status = 0;
  err.error = "boom";
  cvc::net::set_http_client(app, std::make_unique<CannedHttpClient>(err));
  register_net_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "(begin"
                                  "  (set r (msg-recv (http-get-async \"http://ex/down\")))"
                                  "  (state-set \"r.ok\" (get-attr r \"ok\"))"
                                  "  (state-set \"r.error\" (get-attr r \"error\")))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  ASSERT_TRUE(pump_until(rt, [&] { return !cvc::state::instance(app)("r.error").value().empty(); }))
      << "the action must resume even on a transport error";
  EXPECT_EQ(cvc::state::instance(app)("r.ok").value(), "false");
  EXPECT_EQ(cvc::state::instance(app)("r.error").value(), "boom");
}

TEST(AriadneNetIntrinsics, HttpGetAsyncDoesNotBlockTheScheduler) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  cvc::app app;
  auto *fake = new BlockingHttpClient(http_ok(200, "later"));
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  register_net_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group(
      {button("Go", "(state-set \"r.status\" "
                    "(get-attr (msg-recv (http-get-async \"http://ex/slow\")) \"status\"))")}));
  mb.button_click = true;
  rt.render();
  rt.drain(); // the verb returns immediately + the action parks; the fetch is still blocked in
              // send()
  mb.button_click = false;
  // drain() returned though the transport is blocked → the scheduler thread was not blocked.
  EXPECT_TRUE(cvc::state::instance(app)("r.status").value().empty())
      << "the result must not be delivered while the fetch is in flight";

  fake->release(); // let the worker's send() complete
  ASSERT_TRUE(
      pump_until(rt, [&] { return !cvc::state::instance(app)("r.status").value().empty(); }));
  EXPECT_EQ(cvc::state::instance(app)("r.status").value(), "200");
}

// The verbs call through the calling program's async host, *ictx.host (td 4.9, S1.9), not the
// app's: with a host of its own in each context, as an isolated document's context has its
// group's, a request is that host's kernel and the app's host never sees it.
TEST(AriadneNetIntrinsics, RequestsGoThroughTheContextsHost) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  cvc::app app;
  cvc::state_exec::async_host own(app.exec_scheduler(), &app); // outlives the Runtime
  auto *fake = new BlockingHttpClient(http_ok(200, "later"));
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  use_host_in_contexts(app, &own);
  register_net_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button(
      "Go", "(state-set \"r.status\" (get-attr (http-get \"http://ex/slow\") \"status\"))")}));
  mb.button_click = true;
  rt.render();
  rt.drain(); // the action parks on the request, whose kernel blocks in send()
  mb.button_click = false;
  EXPECT_EQ(own.in_flight(), 1u) << "the request is a kernel of the context's host";
  EXPECT_EQ(app.exec_async_host().in_flight(), 0u) << "the app's host never sees it";

  fake->release();
  ASSERT_TRUE(
      pump_until(rt, [&] { return !cvc::state::instance(app)("r.status").value().empty(); }));
  EXPECT_EQ(cvc::state::instance(app)("r.status").value(), "200");
}

// PR-A: the TRANSPARENT verb — (http-get url) self-parks and yields the dict directly, no msg-recv.
TEST(AriadneNetIntrinsics, HttpGetTransparentReturnsDictNoMsgRecv) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  cvc::app app;
  auto *fake = new CannedHttpClient(http_ok(200, "hi", {"Content-Type: text/plain"}));
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  register_net_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "(begin"
                                  "  (set r (http-get \"http://ex/x\"))"
                                  "  (state-set \"r.status\" (get-attr r \"status\"))"
                                  "  (state-data-set \"r.body\" (get-attr r \"body\")))")}));
  mb.button_click = true;
  rt.render();
  rt.drain(); // (http-get …) self-parks the action; drain never blocks
  mb.button_click = false;

  ASSERT_TRUE(pump_until(rt, [&] {
    return !cvc::state::instance(app)("r.status").value().empty();
  })) << "the self-parked (http-get) never resumed";
  EXPECT_EQ(cvc::state::instance(app)("r.status").value(), "200");
  EXPECT_EQ(node_data_string(app, "r.body"), "hi"); // the dict flowed into `set r` transparently
  EXPECT_EQ(fake->calls.load(), 1);                 // one transparent fetch, one transfer
}

// (http-get URL (dict "max_bytes" N)): the request's body cap, never above the host's own; a cap
// that is not a positive integer is an error at the call (#1993; the transport's refusal is
// net_http_client_test's).
TEST(AriadneNetIntrinsics, MaxBytesCapsTheReplyItAsksFor) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  cvc::app app;
  auto *fake = new CannedHttpClient(http_ok(200, "hi", {"Content-Type: text/plain"}));
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  register_net_intrinsics(app);
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  int runs = 0;
  const auto run = [&](const std::string &opts) {
    const std::string done = "r.done" + std::to_string(++runs);
    rt.set_root(group({button("Go", "(begin"
                                    "  (state-set \"r.err\" \"\")"
                                    "  (try (http-get \"http://ex/x\" " +
                                        opts +
                                        ")"
                                        "       (catch (e) (state-set \"r.err\" (get-attr e "
                                        "\"message\"))))"
                                        "  (state-set \"" +
                                        done + "\" \"1\"))")}));
    mb.button_click = true;
    rt.render();
    rt.drain();
    mb.button_click = false;
    EXPECT_TRUE(pump_until(rt, [&] { return !cvc::state::instance(app)(done).value().empty(); }));
    return cvc::state::instance(app)("r.err").value();
  };
  EXPECT_EQ(run("(dict \"max_bytes\" 16384)"), "");
  EXPECT_EQ(fake->last_max_bytes, 16384u);
  EXPECT_EQ(run("(dict \"max_bytes\" 999999999999)"), "");
  EXPECT_EQ(fake->last_max_bytes, 64u * 1024u * 1024u) << "never above the host's cap";
  EXPECT_EQ(run("(dict)"), "");
  EXPECT_EQ(fake->last_max_bytes, 64u * 1024u * 1024u) << "without it, the host's";
  EXPECT_NE(run("(dict \"max_bytes\" 0)").find("'max_bytes' option must be 1 or more"),
            std::string::npos);
  EXPECT_NE(run("(dict \"max_bytes\" \"16k\")").find("must be an integer"), std::string::npos);
}

// The ws-* verbs (docs/ARIADNE.md §10.5) against a localhost echo server: connect through a
// policy that allows the server's http twin, send, receive (waiting and polling), close.
TEST(AriadneNetIntrinsics, WsVerbsRoundTripThroughAPolicy) {
  if (!cvc::net::have_ws_backend())
    GTEST_SKIP() << "libcvc built without a WebSocket backend";
  cvc_test::LocalWsServer server([](cvc_test::LocalWsServer::Stream &ws) {
    for (;;) {
      boost::beast::flat_buffer buf;
      ws.read(buf);
      ws.write(buf.data());
    }
  });
  cvc::app app;
  auto policy = std::make_shared<cvc::net::NetPolicy>();
  std::string why;
  ASSERT_TRUE(cvc::net::parse_net_policy(
      "allow http://127.0.0.1:" + std::to_string(server.port()) + "\n", *policy, &why))
      << why;
  NetAccess access;
  access.policy = policy;
  register_net_intrinsics(app, access);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  std::string program =
      "(begin (set r (ws-open \"" + server.url("/live") + "\" (dict \"timeout\" 5)))";
  program += "  (state-set \"r.ok\" (get-attr r \"ok\"))"
             "  (set h (get-attr r \"handle\"))"
             "  (state-set \"r.live\" (ws-open? h))"
             "  (ws-send h \"ping\")"
             "  (set e (ws-recv h 5))"
             "  (state-set \"r.type\" (get-attr e \"type\"))"
             "  (state-set \"r.data\" (get-attr e \"data\"))"
             "  (state-set \"r.poll\" (if (= (ws-poll h) nil) \"none\" \"some\"))"
             "  (ws-send h (dict \"n\" 1 \"tags\" (list \"a\")))"
             "  (set j (ws-recv h 5))"
             "  (state-set \"r.json\" (get-attr j \"data\"))"
             "  (set c (dict \"t\" (dict \"credential\" \"x\")))"
             "  (state-set \"r.nocred\""
             "    (try (ws-send h c) (catch (x) (get-attr x \"message\"))))"
             "  (state-set \"r.closed\" (ws-close h))"
             "  (state-set \"r.after\" (ws-open? h))"
             "  (state-set \"r.done\" \"1\"))";
  rt.set_root(group({button("Go", program)}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  ASSERT_TRUE(pump_until(rt, [&] { return !cvc::state::instance(app)("r.done").value().empty(); }))
      << "the ws verbs never finished";
  EXPECT_EQ(cvc::state::instance(app)("r.ok").value(), "true");
  EXPECT_EQ(cvc::state::instance(app)("r.live").value(), "true");
  EXPECT_EQ(cvc::state::instance(app)("r.type").value(), "text");
  EXPECT_EQ(cvc::state::instance(app)("r.data").value(), "ping");
  EXPECT_EQ(cvc::state::instance(app)("r.poll").value(), "none");
  EXPECT_EQ(cvc::state::instance(app)("r.json").value(), "{\"n\":1,\"tags\":[\"a\"]}");
  EXPECT_NE(cvc::state::instance(app)("r.nocred").value().find("keeps no credentials"),
            std::string::npos)
      << cvc::state::instance(app)("r.nocred").value();
  EXPECT_EQ(cvc::state::instance(app)("r.closed").value(), "true");
  EXPECT_EQ(cvc::state::instance(app)("r.after").value(), "false");
}

// A WebSocket origin the policy does not allow is refused before anything connects.
TEST(AriadneNetIntrinsics, WsOpenRefusesAnOriginThePolicyDoesNotAllow) {
  if (!cvc::net::have_ws_backend())
    GTEST_SKIP() << "libcvc built without a WebSocket backend";
  cvc_test::LocalWsServer server([](cvc_test::LocalWsServer::Stream &) {});
  cvc::app app;
  NetAccess access;
  access.policy = std::make_shared<cvc::net::NetPolicy>(); // allows nothing
  register_net_intrinsics(app, access);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "(begin"
                                  "  (set r (ws-open \"" +
                                      server.url("/") +
                                      "\"))"
                                      "  (state-set \"r.ok\" (get-attr r \"ok\"))"
                                      "  (state-set \"r.error\" (get-attr r \"error\")))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  ASSERT_TRUE(pump_until(rt, [&] { return !cvc::state::instance(app)("r.ok").value().empty(); }));
  EXPECT_EQ(cvc::state::instance(app)("r.ok").value(), "false");
  EXPECT_NE(cvc::state::instance(app)("r.error").value().find("refused"), std::string::npos);
  EXPECT_TRUE(server.handshakes().empty());
}

// PR-A: PROPER await — (await (http-get-async url)) resolves the future returned by the async verb.
TEST(AriadneNetIntrinsics, AwaitResolvesHttpGetAsyncFuture) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  cvc::app app;
  auto *fake = new CannedHttpClient(http_ok(200, "hi"));
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  register_net_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(
      group({button("Go", "(state-set \"r.status\" "
                          "(get-attr (await (http-get-async \"http://ex/x\")) \"status\"))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  ASSERT_TRUE(pump_until(rt, [&] {
    return !cvc::state::instance(app)("r.status").value().empty();
  })) << "(await <future>) never resolved";
  EXPECT_EQ(cvc::state::instance(app)("r.status").value(), "200");
  EXPECT_EQ(fake->calls.load(), 1);
}

// PR-B: the GENERIC async resolver — (fetch uri) resolves ANY registered scheme off-thread and
// self-parks, returning { ok body(bytes) url error }. No HTTP backend needed (a custom scheme
// here).
TEST(AriadneNetIntrinsics, FetchTransparentResolvesAnyScheme) {
  cvc::app app; // the scheme is this app's, and goes with it
  // A canned custom scheme; the handler runs on the compute-pool worker, so it must be thread-safe
  // (a pure lambda returning a fixed UriResult is).
  register_uri_handler(app, "mem", [](const Uri &u, const std::string &) {
    return UriResult{true, "hello", u.raw, std::string()};
  });
  register_net_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "(begin"
                                  "  (set r (fetch \"mem://x\"))"
                                  "  (state-set \"r.ok\" (get-attr r \"ok\"))"
                                  "  (state-data-set \"r.body\" (get-attr r \"body\")))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  ASSERT_TRUE(pump_until(rt, [&] { return !cvc::state::instance(app)("r.ok").value().empty(); }))
      << "(fetch …) never resolved";
  EXPECT_EQ(cvc::state::instance(app)("r.ok").value(), "true");
  EXPECT_EQ(node_data_string(app, "r.body"), "hello"); // resolved bytes threaded in transparently
}

// PR-B: (await (fetch-async uri)) resolves the generic resolver's future.
TEST(AriadneNetIntrinsics, FetchAsyncFutureAwaited) {
  cvc::app app; // the scheme is this app's, and goes with it
  register_uri_handler(app, "mem", [](const Uri &u, const std::string &) {
    return UriResult{true, "world", u.raw, std::string()};
  });
  register_net_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "(state-data-set \"r.body\" "
                                  "(get-attr (await (fetch-async \"mem://y\")) \"body\"))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  ASSERT_TRUE(pump_until(rt, [&] { return !node_data_string(app, "r.body").empty(); }))
      << "(await (fetch-async …)) never resolved";
  EXPECT_EQ(node_data_string(app, "r.body"), "world");
}

namespace {
bool headers_contain(const std::vector<std::string> &h, const char *needle) {
  return std::find(h.begin(), h.end(), needle) != h.end();
}
bool headers_have_prefix(const std::vector<std::string> &h, const std::string &prefix) {
  return std::any_of(h.begin(), h.end(),
                     [&](const std::string &line) { return line.rfind(prefix, 0) == 0; });
}
} // namespace

// The general method verb via the options dict: (http-request "POST" URL (dict "headers" (dict …)
// "form" (dict …))) — a form body is percent-encoded with a default Content-Type, and a bearer
// token rides in as a header. This is the authenticated form-POST the user asked for.
TEST(AriadneNetIntrinsics, HttpRequestPostFormBodyAndBearer) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  cvc::app app;
  auto *fake = new CannedHttpClient(http_ok(201, "created"));
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  register_net_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(
      group({button("Go", "(begin"
                          "  (set r (http-request \"POST\" \"http://ex/api\""
                          "           (dict \"headers\" (dict \"Authorization\" \"Bearer tok-123\")"
                          "                 \"form\"    (dict \"grip\" 1 \"risk\" 2))))"
                          "  (state-set \"r.status\" (get-attr r \"status\")))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  ASSERT_TRUE(pump_until(rt, [&] {
    return !cvc::state::instance(app)("r.status").value().empty();
  })) << "(http-request …) never resumed";
  EXPECT_EQ(cvc::state::instance(app)("r.status").value(), "201");
  EXPECT_EQ(fake->calls.load(), 1);
  EXPECT_EQ(fake->last_method, "POST");
  EXPECT_EQ(fake->last_url, "http://ex/api");
  EXPECT_EQ(fake->last_body,
            "grip=1&risk=2"); // form dict -> x-www-form-urlencoded, order preserved
  EXPECT_TRUE(headers_contain(fake->last_headers, "Authorization: Bearer tok-123"))
      << "bearer header not forwarded";
  EXPECT_TRUE(
      headers_contain(fake->last_headers, "Content-Type: application/x-www-form-urlencoded"))
      << "form body should default a Content-Type";
}

// (http-get URL (dict "query" (dict …))) percent-encodes the params into the URL's query string —
// the caller never hand-encodes. A space becomes %20 and '&' is escaped so it can't inject a pair.
TEST(AriadneNetIntrinsics, HttpGetQueryParamsEncodedIntoUrl) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  cvc::app app;
  auto *fake = new CannedHttpClient(http_ok(200, "ok"));
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  register_net_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group(
      {button("Go", "(begin"
                    "  (set r (http-get \"http://ex/x\" (dict \"query\" (dict \"q\" \"hello world\""
                    "                                                         \"n\" 2))))"
                    "  (state-set \"r.status\" (get-attr r \"status\")))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  ASSERT_TRUE(pump_until(rt, [&] {
    return !cvc::state::instance(app)("r.status").value().empty();
  })) << "(http-get …) never resumed";
  EXPECT_EQ(fake->calls.load(), 1);
  EXPECT_EQ(fake->last_method, "GET");
  EXPECT_EQ(fake->last_url, "http://ex/x?q=hello%20world&n=2");
}

// A raw string "body" option is sent verbatim and does NOT get a defaulted Content-Type (only the
// "form" helper adds one) — the caller controls the content type.
TEST(AriadneNetIntrinsics, HttpRequestRawBodyNoDefaultContentType) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  cvc::app app;
  auto *fake = new CannedHttpClient(http_ok(200, "ok"));
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  register_net_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button(
      "Go", "(begin"
            "  (set r (http-request \"PUT\" \"http://ex/raw\" (dict \"body\" \"raw-payload\")))"
            "  (state-set \"r.status\" (get-attr r \"status\")))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  ASSERT_TRUE(pump_until(rt, [&] {
    return !cvc::state::instance(app)("r.status").value().empty();
  })) << "(http-request …) never resumed";
  EXPECT_EQ(fake->last_method, "PUT");
  EXPECT_EQ(fake->last_body, "raw-payload");
  EXPECT_FALSE(headers_have_prefix(fake->last_headers, "Content-Type"))
      << "a raw body must not get a defaulted Content-Type";
}

// (http-request-async …) returns a future the program awaits; a BYTES body (here, the octet body a
// prior (http-get) yielded, carried via the "body" option) rides through byte-exact — so a fetched
// blob can be re-uploaded with a PUT without a lossy text round-trip.
TEST(AriadneNetIntrinsics, HttpRequestAsyncPutWithBytesBodyAwaited) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  cvc::app app;
  auto *fake = new CannedHttpClient(http_ok(200, "payload-bytes"));
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  register_net_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button(
      "Go", "(begin"
            "  (set g (await (http-get-async \"http://ex/src\")))"
            "  (set r (await (http-request-async \"PUT\" \"http://ex/dst\""
            "                   (dict \"body\" (get-attr g \"body\")"
            "                         \"headers\" (dict \"Authorization\" \"Bearer tok\")))))"
            "  (state-set \"r.status\" (get-attr r \"status\")))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  ASSERT_TRUE(pump_until(rt, [&] {
    return !cvc::state::instance(app)("r.status").value().empty();
  })) << "(await (http-request-async …)) never resumed";
  EXPECT_EQ(cvc::state::instance(app)("r.status").value(), "200");
  EXPECT_EQ(fake->calls.load(), 2); // the GET, then the PUT
  EXPECT_EQ(fake->last_method, "PUT");
  EXPECT_EQ(fake->last_url, "http://ex/dst");
  EXPECT_EQ(fake->last_body, "payload-bytes"); // the bytes body threaded through byte-exact
  EXPECT_TRUE(headers_contain(fake->last_headers, "Authorization: Bearer tok"));
}

// ---------------------------------------------------------------------------
// The host's network (net_host.h; docs/ARIADNE.md §10.3): enable_net's allowlist and credential
// store, through the verbs, against localhost servers. Each server is its own origin (its port).
// ---------------------------------------------------------------------------
namespace {

using cvc_test::LocalHttpServer;

const std::string kNetToken = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJqb2UifQ.dGVzdC1zaWduYXR1cmU";

// txwtf's shape: POST /user/login answers {user, expires, token, session_uuid}; GET /user/me wants
// the bearer token; /echo hands back whatever Authorization it was sent, in a header and the body.
LocalHttpServer::Reply txwtf(const LocalHttpServer::Request &req) {
  if (req.target == "/user/login" && req.method == "POST")
    return {200,
            {"Content-Type: application/json"},
            "{\"user\": {\"name\": \"joe\"}, \"expires\": 1730000000, \"token\": \"" + kNetToken +
                "\", \"session_uuid\": \"s-1\"}"};
  if (req.target == "/user/me")
    return req.header("Authorization") == "Bearer " + kNetToken
               ? LocalHttpServer::Reply{200,
                                        {"Content-Type: application/json"},
                                        "{\"name\": \"joe\"}"}
               : LocalHttpServer::Reply{401, {}, "{}"};
  if (req.target == "/echo")
    return {
        200, {"X-Echo: " + req.header("Authorization")}, "you sent " + req.header("Authorization")};
  if (req.target == "/slow") { // longer than an action's default 0.1 s
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    return {200, {}, "slow"};
  }
  return {404, {}, ""};
}

// Click a button that runs `program` and pump until the state node `done` has a value.
bool run_program(cvc::app &app, Runtime &rt, MockBackend &mb, const std::string &program,
                 const char *done, int budget_ms = 5000) {
  rt.set_root(group({button("Go", program)}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;
  const bool ok =
      pump_until(rt, [&] { return !cvc::state::instance(app)(done).value().empty(); }, budget_ms);
  if (!ok) // why the program stopped (a budget, an error) is in the warnings
    for (const std::string &w : rt.take_reactive_warnings())
      std::fprintf(stderr, "run_program: %s\n", w.c_str());
  return ok;
}

std::string sval(cvc::app &app, const char *path) {
  return cvc::state::instance(app)(path).value();
}

// Every value and every data payload in the app's state tree, as text.
std::string whole_state(cvc::app &app) {
  namespace se = cvc::state_exec;
  cvc::state &root = cvc::state::instance(app);
  std::string all;
  for (const std::string &name : root.children()) {
    cvc::state &n = root(name);
    all += name + "=" + n.value() + "\n";
    const boost::any d = n.data();
    if (const std::string *s = boost::any_cast<std::string>(&d))
      all += *s + "\n";
    else if (const se::value_t *v = boost::any_cast<se::value_t>(&d))
      all += (std::get_if<se::bytes_value>(&v->v) ? std::get<se::bytes_value>(v->v).data
                                                  : se::to_string(*v)) +
             "\n";
  }
  return all;
}

NetHostConfig allow(std::initializer_list<std::string> origins) {
  NetHostConfig c;
  c.enabled = true;
  c.allow = origins;
  return c;
}

std::string login_program(const LocalHttpServer &api) {
  return "(begin"
         "  (set r (http-request \"POST\" \"" +
         api.url("/user/login") +
         "\" (dict \"form\" (dict \"username\" \"joe\" \"password\" \"pw\")"
         "        \"capture_auth\" (dict \"name\" \"txwtf\" \"field\" \"token\"))))"
         "  (state-set \"login.captured\" (get-attr r \"captured\"))"
         "  (state-set \"login.status\" (get-attr r \"status\"))"
         "  (state-set \"login.ctype\" (get-attr r \"content_type\"))"
         "  (state-set \"login.ctype2\" (get-attr (get-attr r \"header_map\") \"content-type\"))"
         "  (state-data-set \"login.body\" (get-attr r \"body\"))"
         "  (state-data-set \"login.reply\" r)"
         "  (state-set \"login.done\" 1))";
}

} // namespace

TEST(AriadneNetHost, CaptureKeepsTheTokenOutOfTheDocumentAndAuthSendsIt) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  LocalHttpServer api(txwtf);
  cvc::app app;
  ASSERT_EQ(enable_net(app, allow({api.origin()})), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);

  ASSERT_TRUE(run_program(app, rt, mb, login_program(api), "login.done"));
  EXPECT_EQ(sval(app, "login.status"), "200");
  EXPECT_EQ(sval(app, "login.captured"), "true");
  EXPECT_EQ(sval(app, "login.ctype"), "application/json");
  EXPECT_EQ(sval(app, "login.ctype2"), "application/json");
  const std::string body = node_data_string(app, "login.body");
  EXPECT_NE(body.find("\"token\": \"[redacted]\""), std::string::npos) << body;
  EXPECT_NE(body.find("\"session_uuid\": \"s-1\""), std::string::npos) << "the rest is kept";

  ASSERT_TRUE(run_program(app, rt, mb,
                          "(begin (set me (http-get \"" + api.url("/user/me") +
                              "\" (dict \"auth\" \"txwtf\")))"
                              "  (state-set \"me.status\" (get-attr me \"status\"))"
                              "  (state-data-set \"me.reply\" me)"
                              "  (state-set \"me.done\" 1))",
                          "me.done"));
  EXPECT_EQ(sval(app, "me.status"), "200");

  const std::vector<LocalHttpServer::Request> seen = api.requests();
  ASSERT_EQ(seen.size(), 2u);
  EXPECT_EQ(seen[0].header("Authorization"), "") << "the sign-in carried none";
  EXPECT_EQ(seen[1].header("Authorization"), "Bearer " + kNetToken) << "the host added it";
  const std::string state = whole_state(app);
  EXPECT_EQ(state.find(kNetToken), std::string::npos) << "the token reached the state tree:\n"
                                                      << state;
  EXPECT_NE(state.find("[redacted]"), std::string::npos) << "the reply itself was stored";
}

// An action's default budget is 5000 steps and 0.1 s. A request's network wait and its transport's
// CPU are not the action's: a 300 ms reply, and the first request of the process (libcurl's
// start-up), still complete under the defaults.
TEST(AriadneNetHost, ANetworkWaitIsNotTheActionsBudget) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  LocalHttpServer api(txwtf);
  cvc::app app;
  ASSERT_EQ(enable_net(app, allow({api.origin()})), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_program(app, rt, mb,
                          "(begin (set r (http-get \"" + api.url("/slow") +
                              "\")) (state-set \"slow.status\" (get-attr r \"status\")))",
                          "slow.status"));
  EXPECT_EQ(sval(app, "slow.status"), "200");
}

// An http-get's kernel stops its transfer once its call is cancelled. A host's shutdown cancels its
// calls, then waits for their kernels, as an isolated document's group's teardown does: against a
// server that stalls 20 s, it returns in about a second. A kill cancels the call too (td 4.9's
// cancel_async_calls), and the app host's kernel ends as soon. The ceilings leave room for a
// loaded machine, where libcurl's once-a-second check can come seconds late.
TEST(AriadneNetHost, ACancelledRequestStopsItsTransfer) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  // The server answers one request at a time; the nth is held until `released` reaches n.
  std::mutex m;
  std::condition_variable cv;
  int released = 0;
  std::atomic<int> asked{0};
  LocalHttpServer api([&](const LocalHttpServer::Request &) {
    const int n = ++asked;
    std::unique_lock<std::mutex> lock(m);
    cv.wait_for(lock, std::chrono::seconds(20), [&] { return released >= n; });
    return LocalHttpServer::Reply{200, {}, "late"};
  });
  const auto release = [&](int upto) {
    std::lock_guard<std::mutex> lock(m);
    released = upto;
    cv.notify_all();
  };
  const auto seconds_since = [](std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
  };
  const std::string get =
      "(state-set \"r.status\" (get-attr (http-get \"" + api.url("/stall") + "\") \"status\"))";
  cvc::app app;
  auto own = std::make_unique<cvc::state_exec::async_host>(app.exec_scheduler(), &app);
  use_host_in_contexts(app, own.get());
  ASSERT_EQ(enable_net(app, allow({api.origin()})), "");
  double shutdown_took = 0, kill_took = 0;
  std::size_t left = 1;
  {
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_root(group({button("Go", get)}));
    mb.button_click = true;
    rt.render();
    rt.drain();
    mb.button_click = false;
    EXPECT_TRUE(pump_until(rt, [&] { return asked.load() == 1; }));
    const auto t0 = std::chrono::steady_clock::now();
    own->shutdown(); // cancels the call, then waits for its kernel
    shutdown_took = seconds_since(t0);
  }
  release(1); // the server lets the first request go, and reads the next
  // The same through a kill, on the app's host: the context's host is the app's again.
  clear_action_intrinsics(app);
  ASSERT_EQ(enable_net(app, allow({api.origin()})), "");
  {
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_root(group({button("Go", get)}));
    mb.button_click = true;
    rt.render();
    rt.drain();
    mb.button_click = false;
    EXPECT_TRUE(pump_until(rt, [&] { return asked.load() == 2; }));
  } // ~Runtime kills the action, which cancels its call
  const auto t1 = std::chrono::steady_clock::now();
  while (app.exec_async_host().in_flight() > 0 && seconds_since(t1) < 15.0)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  kill_took = seconds_since(t1);
  left = app.exec_async_host().in_flight();
  release(2);
  std::printf("[ cancel ] shutdown %.3f s, kill to idle %.3f s\n", shutdown_took, kill_took);
  EXPECT_LT(shutdown_took, 8.0) << "the shutdown waited for the server";
  EXPECT_EQ(left, 0u) << "the killed action's transfer ran on";
  EXPECT_LT(kill_took, 8.0);
}

TEST(AriadneNetHost, AuthGoesOnlyToAnOriginTheCredentialIsBoundTo) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  LocalHttpServer api(txwtf), other(txwtf), outside(txwtf);
  cvc::app app;
  ASSERT_EQ(enable_net(app, allow({api.origin(), other.origin()})), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_program(app, rt, mb, login_program(api), "login.done"));
  ASSERT_EQ(sval(app, "login.captured"), "true");

  ASSERT_TRUE(run_program(
      app, rt, mb,
      "(begin"
      "  (set a (http-get \"" +
          other.url("/echo") +
          "\" (dict \"auth\" \"txwtf\")))"
          "  (state-set \"other.ok\" (get-attr a \"ok\"))"
          "  (state-set \"other.error\" (get-attr a \"error\"))"
          "  (set b (http-get \"" +
          outside.url("/echo") +
          "\"))"
          "  (state-set \"outside.ok\" (get-attr b \"ok\"))"
          "  (state-set \"outside.error\" (get-attr b \"error\"))"
          "  (set c (http-get \"" +
          api.url("/echo") +
          "\" (dict \"auth\" \"txwtf\")))"
          "  (state-data-set \"echo.body\" (get-attr c \"body\"))"
          "  (state-set \"echo.header\" (get-attr (get-attr c \"header_map\") \"x-echo\"))"
          "  (state-set \"done\" 1))",
      "done"));
  EXPECT_EQ(sval(app, "other.ok"), "false");
  EXPECT_NE(sval(app, "other.error").find("no credential 'txwtf' for " + other.origin()),
            std::string::npos)
      << sval(app, "other.error");
  EXPECT_TRUE(other.requests().empty()) << "nothing was sent to the unbound origin";
  EXPECT_EQ(sval(app, "outside.ok"), "false");
  EXPECT_NE(
      sval(app, "outside.error").find(outside.origin() + " is not an origin this host allows"),
      std::string::npos)
      << sval(app, "outside.error");
  EXPECT_TRUE(outside.requests().empty());
  // An endpoint that echoes the header: the reply's copies are blanked.
  EXPECT_EQ(node_data_string(app, "echo.body"), "you sent Bearer [redacted]");
  EXPECT_EQ(sval(app, "echo.header"), "Bearer [redacted]");
  EXPECT_EQ(whole_state(app).find(kNetToken), std::string::npos);
}

TEST(AriadneNetHost, ForgetAndClearVerbs) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  LocalHttpServer api(txwtf);
  cvc::app app;
  ASSERT_EQ(enable_net(app, allow({api.origin()})), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_program(app, rt, mb, login_program(api), "login.done"));

  ASSERT_TRUE(run_program(
      app, rt, mb,
      "(begin"
      "  (state-set \"has.any\" (net-auth-has? \"txwtf\"))"
      "  (state-set \"has.api\" (net-auth-has? \"txwtf\" \"" +
          api.url("/x") +
          "\"))"
          "  (state-set \"has.elsewhere\" (net-auth-has? \"txwtf\" \"https://elsewhere.example/\"))"
          "  (state-set \"allowed.api\" (net-allowed? \"" +
          api.url("/x") +
          "\"))"
          "  (state-set \"allowed.elsewhere\" (net-allowed? \"https://elsewhere.example/\"))"
          "  (state-set \"forget.first\" (net-auth-forget \"txwtf\"))"
          "  (state-set \"forget.again\" (net-auth-forget \"txwtf\"))"
          "  (state-set \"has.after\" (net-auth-has? \"txwtf\"))"
          "  (set me (http-get \"" +
          api.url("/user/me") +
          "\" (dict \"auth\" \"txwtf\")))"
          "  (state-set \"me.error\" (get-attr me \"error\"))"
          "  (state-set \"done\" 1))",
      "done"));
  EXPECT_EQ(sval(app, "has.any"), "true");
  EXPECT_EQ(sval(app, "has.api"), "true");
  EXPECT_EQ(sval(app, "has.elsewhere"), "false");
  EXPECT_EQ(sval(app, "allowed.api"), "true");
  EXPECT_EQ(sval(app, "allowed.elsewhere"), "false");
  EXPECT_EQ(sval(app, "forget.first"), "true");
  EXPECT_EQ(sval(app, "forget.again"), "false");
  EXPECT_EQ(sval(app, "has.after"), "false");
  EXPECT_NE(sval(app, "me.error").find("sign in first"), std::string::npos)
      << sval(app, "me.error");
  EXPECT_EQ(api.requests().size(), 1u) << "no request without the credential";

  cvc::state::instance(app)("login.done").value(std::string());
  ASSERT_TRUE(run_program(app, rt, mb, login_program(api), "login.done"));
  ASSERT_TRUE(run_program(app, rt, mb,
                          "(begin (state-set \"clear\" (net-auth-clear))"
                          "  (state-set \"cleared.has\" (net-auth-has? \"txwtf\")) (state-set "
                          "\"done2\" 1))",
                          "done2"));
  EXPECT_EQ(sval(app, "clear"), "true");
  EXPECT_EQ(sval(app, "cleared.has"), "false");
}

TEST(AriadneNetHost, APersistedCredentialSurvivesARestart) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  LocalHttpServer api(txwtf);
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("ariadne_net_host_" + std::to_string(api.port()));
  std::filesystem::remove_all(dir);
  const std::filesystem::path file = dir / "credentials";
  NetHostConfig config = allow({api.origin()});
  config.credential_store = file.string();
  {
    cvc::app app;
    ASSERT_EQ(enable_net(app, config), "");
    EXPECT_TRUE(net_host_status(app).persist);
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    ASSERT_TRUE(run_program(app, rt, mb, login_program(api), "login.done", kDiskWriteBudgetMs));
    ASSERT_EQ(sval(app, "login.captured"), "true");
    EXPECT_EQ(whole_state(app).find(kNetToken), std::string::npos);
  }
  ASSERT_TRUE(std::filesystem::exists(file));
#if !defined(_WIN32)
  EXPECT_EQ(std::filesystem::status(file).permissions() & std::filesystem::perms::all,
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
#endif
  {
    std::ifstream in(file);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    EXPECT_NE(text.find("txwtf " + api.origin() + " " + kNetToken), std::string::npos) << text;
  }
  { // the next run signs in from the file, the document never seeing the token
    cvc::app app;
    ASSERT_EQ(enable_net(app, config), "");
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    ASSERT_TRUE(run_program(app, rt, mb,
                            "(begin (state-set \"has\" (net-auth-has? \"txwtf\"))"
                            "  (set me (http-get \"" +
                                api.url("/user/me") +
                                "\" (dict \"auth\" \"txwtf\")))"
                                "  (state-set \"me.status\" (get-attr me \"status\"))"
                                "  (state-set \"done\" 1))",
                            "done"));
    EXPECT_EQ(sval(app, "has"), "true");
    EXPECT_EQ(sval(app, "me.status"), "200");
  }
  std::filesystem::remove_all(dir);
}

TEST(AriadneNetHost, CapabilityTokensAndRequiresFollowTheHost) {
  cvc::app app;
  Runtime rt(app, "");
  EXPECT_FALSE(rt.has("net"));
  EXPECT_FALSE(rt.has("net.auth"));
  EXPECT_EQ(enable_net(app, NetHostConfig{}), "") << "not enabled: nothing to do";
  EXPECT_FALSE(rt.has("net"));
  ASSERT_EQ(enable_net(app, allow({"https://tx.wtf"})), "");
  EXPECT_TRUE(rt.has("net"));
  EXPECT_TRUE(rt.has("net.auth"));
  EXPECT_FALSE(rt.has("net.auth.persist"));
  EXPECT_TRUE(rt.has("net-auth-forget"));
  if (cvc::net::have_http_backend())
    EXPECT_TRUE(rt.has("http-request"));
  EXPECT_EQ(net_host_status(app).allowed, (std::vector<std::string>{"https://tx.wtf"}));
  disable_net(app);
  EXPECT_FALSE(rt.has("net"));

  if (!AppRuntime::have_yaml())
    return;
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_net_requires.ari");
  std::ofstream(doc) << "requires: [net, net.auth]\n"
                        "windows:\n"
                        "  - window: W\n"
                        "    children:\n"
                        "      - text: hi\n";
  {
    AppRuntime off(app, "ui.net_off");
    try {
      off.load(doc.string());
      ADD_FAILURE() << "a document that requires net loaded without it";
    } catch (const std::runtime_error &e) {
      EXPECT_NE(std::string(e.what()).find("net"), std::string::npos) << e.what();
    }
  }
  {
    AppRuntime on(app, "ui.net_on");
    ASSERT_EQ(on.enable_net(allow({"https://tx.wtf"})), "");
    EXPECT_NO_THROW(on.load(doc.string()));
  }
  EXPECT_FALSE(net_host_status(app).enabled) << "the AppRuntime turned it off as it died";
  std::filesystem::remove(doc);
}

TEST(AriadneNetHost, EnableNetRefusesABadConfigAndTurnsNothingOn) {
  cvc::app app;
  EXPECT_NE(enable_net(app, allow({"https://tx.wtf/api"})).find("not an origin"),
            std::string::npos);
  NetHostConfig missing;
  missing.enabled = true;
  missing.policy_files = {"/nonexistent/net.policy"};
  EXPECT_NE(enable_net(app, missing).find("--net-policy"), std::string::npos);
  TempFiles tmp;
  const std::filesystem::path policy = tmp.add("ariadne_net_unallowed.policy");
  std::ofstream(policy) << "allow https://tx.wtf\ncredential txwtf https://api.tx.wtf\n";
  NetHostConfig unallowed;
  unallowed.enabled = true;
  unallowed.policy_files = {policy.string()};
  const std::string why = enable_net(app, unallowed);
  EXPECT_NE(why.find("bound to https://api.tx.wtf, which is not allowed"), std::string::npos)
      << why;
  EXPECT_FALSE(net_host_status(app).enabled);
  std::filesystem::remove(policy);
}

TEST(AriadneNetHost, CredentialOptionsNeedAHostThatKeepsCredentials) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  cvc::app app;
  auto *fake = new CannedHttpClient(http_ok(200, "{}"));
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  register_net_intrinsics(app); // unchecked, no credential store
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(
      run_program(app, rt, mb,
                  "(begin"
                  "  (state-set \"e1\" (try (http-get \"http://ex/x\" (dict \"auth\" \"txwtf\"))"
                  "                        (catch (e) (get-attr e \"message\"))))"
                  "  (state-set \"e2\" (try (http-get \"http://ex/x\" (dict \"auth\" \"bad name\"))"
                  "                        (catch (e) (get-attr e \"message\"))))"
                  "  (state-set \"e3\" (try (http-get \"http://ex/x\" (dict \"capture_auth\" (dict "
                  "\"field\" \"t\")))"
                  "                        (catch (e) (get-attr e \"message\"))))"
                  "  (state-set \"done\" 1))",
                  "done"));
  EXPECT_NE(sval(app, "e1").find("keeps no credentials"), std::string::npos) << sval(app, "e1");
  EXPECT_NE(sval(app, "e2").find("must name a credential"), std::string::npos) << sval(app, "e2");
  EXPECT_NE(sval(app, "e3").find("needs a name"), std::string::npos) << sval(app, "e3");
  EXPECT_EQ(fake->calls.load(), 0) << "a misused request is never sent";
}

// (ws-send H DICT) sends the dict as JSON with the host's token wherever it holds a credential
// value, fetched for the connection's origin (its URL's http twin), so a document authenticates a
// WebSocket in a message, as a browser's must, without holding the token. A server that echoes it
// reaches the program blanked; a name with no token there is an error that sends nothing; no state
// node, error or warning holds the token.
TEST(AriadneNetHost, WsSendPutsInTheHostsTokenThatNoValueHolds) {
  if (!cvc::net::have_ws_backend())
    GTEST_SKIP() << "libcvc built without a WebSocket backend";
  const std::string kWsToken = "cvcws_bGl2ZS1mZWVkLXRva2VuLWZvci10aGUtdGVzdHM";
  std::mutex mutex;
  std::vector<std::string> got; // the messages the server received
  cvc_test::LocalWsServer server([&](cvc_test::LocalWsServer::Stream &ws) {
    for (;;) {
      boost::beast::flat_buffer buf;
      ws.read(buf);
      const std::string text = boost::beast::buffers_to_string(buf.data());
      {
        std::lock_guard<std::mutex> lock(mutex);
        got.push_back(text);
      }
      const std::string echo = "echo " + text;
      ws.text(true);
      ws.write(boost::asio::buffer(echo));
    }
  });
  const std::string origin = "http://127.0.0.1:" + std::to_string(server.port());
  cvc::app app;
  auto policy = std::make_shared<cvc::net::NetPolicy>();
  std::string why;
  ASSERT_TRUE(cvc::net::parse_net_policy("allow " + origin + "\n", *policy, &why)) << why;
  auto store = std::make_shared<cvc::net::CredentialStore>();
  store->bind("live", {*cvc::net::parse_origin(origin)});
  ASSERT_TRUE(store->provide("live", kWsToken, &why)) << why;
  NetAccess access;
  access.policy = policy;
  access.credentials = store;
  register_net_intrinsics(app, access);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  std::string program =
      "(begin (set r (ws-open \"" + server.url("/v1/live/ws") + "\" (dict \"timeout\" 5)))";
  program += "  (set hello (dict \"type\" \"hello\" \"token\" (dict \"credential\" \"live\")"
             "                   \"also\" (list 1 (dict \"credential\" \"live\"))))"
             "  (state-set \"opened\" (get-attr r \"ok\"))"
             "  (set h (get-attr r \"handle\"))"
             "  (state-set \"sent\" (ws-send h hello))"
             "  (set e (ws-recv h 5))"
             "  (state-set \"echo\" (get-attr e \"data\"))"
             "  (state-set \"e1\" (try (ws-send h (dict \"token\" (dict \"credential\" \"other\")))"
             "                        (catch (x) (get-attr x \"message\"))))"
             "  (ws-send h \"bye\")"
             "  (set e (ws-recv h 5))"
             "  (state-set \"bye\" (get-attr e \"data\"))"
             "  (ws-close h)"
             "  (state-set \"done\" 1))";
  ASSERT_TRUE(run_program(app, rt, mb, program, "done"));
  EXPECT_EQ(sval(app, "opened"), "true");
  EXPECT_EQ(sval(app, "sent"), "true");
  {
    std::lock_guard<std::mutex> lock(mutex);
    ASSERT_EQ(got.size(), 2u) << "the failed send sent something";
    EXPECT_EQ(got[0], "{\"type\":\"hello\",\"token\":\"" + kWsToken + "\",\"also\":[1,\"" +
                          kWsToken + "\"]}");
    EXPECT_EQ(got[1], "bye");
  }
  EXPECT_EQ(sval(app, "echo"),
            "echo {\"type\":\"hello\",\"token\":\"[redacted]\",\"also\":[1,\"[redacted]\"]}");
  EXPECT_NE(sval(app, "e1").find("no credential 'other' for " + origin), std::string::npos)
      << sval(app, "e1");
  EXPECT_EQ(sval(app, "bye"), "echo bye");
  EXPECT_EQ(whole_state(app).find(kWsToken), std::string::npos) << whole_state(app);
  for (const std::string &w : rt.take_reactive_warnings())
    EXPECT_EQ(w.find(kWsToken), std::string::npos) << w;
}

// (ws-open URL (dict "auth_protocol" ...)) offers the host's token as a subprotocol, the one
// handshake credential a browser's WebSocket can carry: here base64url'd behind a prefix, beside
// the subprotocol the server picks. A token with '/' can't go as it is, and the error says so
// without it; an echo of the offered spelling comes back blanked; no state node holds either.
TEST(AriadneNetHost, WsOpenOffersTheHostsTokenAsASubprotocol) {
  if (!cvc::net::have_ws_backend())
    GTEST_SKIP() << "libcvc built without a WebSocket backend";
  const std::string kToken = "cvcws_bGl2ZS1mZWVk/dGVzdHM+cHJvdG8";
  const std::string kOffered = "bearer.Y3Zjd3NfYkdsMlpTMW1aV1ZrL2RHVnpkSE0rY0hKdmRHOA";
  cvc_test::LocalWsServer server(
      [&](cvc_test::LocalWsServer::Stream &ws) {
        const std::string text = "you offered " + kOffered;
        ws.text(true);
        ws.write(boost::asio::buffer(text));
        boost::beast::flat_buffer buf;
        ws.read(buf); // until the client goes
      },
      "events.v1");
  const std::string origin = "http://127.0.0.1:" + std::to_string(server.port());
  cvc::app app;
  auto policy = std::make_shared<cvc::net::NetPolicy>();
  std::string why;
  ASSERT_TRUE(cvc::net::parse_net_policy("allow " + origin + "\n", *policy, &why)) << why;
  auto store = std::make_shared<cvc::net::CredentialStore>();
  store->bind("live", {*cvc::net::parse_origin(origin)});
  ASSERT_TRUE(store->provide("live", kToken, &why)) << why;
  NetAccess access;
  access.policy = policy;
  access.credentials = store;
  register_net_intrinsics(app, access);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  const std::string url = server.url("/ws/events");
  std::string program = "(begin (set o (dict \"timeout\" 5 \"protocols\" (list \"events.v1\")"
                        " \"auth_protocol\" (dict \"credential\" \"live\" \"prefix\" \"bearer.\""
                        " \"encoding\" \"base64url\")))";
  program += " (set r (ws-open \"" + url + "\" o))";
  program += "  (state-set \"opened\" (get-attr r \"ok\"))"
             "  (state-set \"error\" (get-attr r \"error\"))"
             "  (set e (ws-recv (get-attr r \"handle\") 5))"
             "  (state-set \"said\" (get-attr e \"data\"))"
             "  (ws-close (get-attr r \"handle\"))"
             "  (set raw (dict \"timeout\" 5 \"protocols\" (list \"events.v1\")"
             "                 \"auth_protocol\" (dict \"credential\" \"live\")))";
  program += " (set r2 (ws-open \"" + url + "\" raw))";
  program += "  (state-set \"raw_ok\" (get-attr r2 \"ok\"))"
             "  (state-set \"raw_error\" (get-attr r2 \"error\"))"
             "  (state-set \"done\" 1))";
  ASSERT_TRUE(run_program(app, rt, mb, program, "done"));
  EXPECT_EQ(sval(app, "opened"), "true") << sval(app, "error");
  {
    const auto handshakes = server.handshakes();
    ASSERT_EQ(handshakes.size(), 1u) << "the raw offer must not connect";
    bool saw = false;
    for (const std::string &h : handshakes[0])
      saw = saw || h == "Sec-WebSocket-Protocol: events.v1, " + kOffered;
    EXPECT_TRUE(saw);
  }
  EXPECT_EQ(sval(app, "said"), "you offered bearer.[redacted]");
  EXPECT_EQ(sval(app, "raw_ok"), "false");
  EXPECT_NE(sval(app, "raw_error").find("base64url"), std::string::npos) << sval(app, "raw_error");
  const std::string all = whole_state(app);
  EXPECT_EQ(all.find(kToken), std::string::npos) << all;
  EXPECT_EQ(all.find(kOffered.substr(7)), std::string::npos) << all;
}

// ---------------------------------------------------------------------------
// Several credentials from one reply, credentials as form and header values, and tokens a host
// was handed (--credential-env): a registry shaped like cvcpkg's device sign-in and its RFC 6749
// section 6 refresh.
// ---------------------------------------------------------------------------
namespace {

const std::string kAccess1 = "cvcses_Zmlyc3QtYWNjZXNzLXRva2VuLWZvci10ZXN0cw";
const std::string kRefresh = "cvcref_cmVmcmVzaC10b2tlbg/with+slash"; // '/' and '+' get encoded
const std::string kAccess2 = "cvcses_c2Vjb25kLWFjY2Vzcy10b2tlbi1mb3ItdGVzdHM";
const std::string kApiToken = "cvctok_YW4tYXBpLXRva2VuLWZyb20tdGhlLWVudmlyb25tZW50";

std::string form_value(const std::string &body, const std::string &key) {
  std::string out;
  const std::string prefix = key + "=";
  std::size_t at = 0;
  while (at <= body.size()) {
    const std::size_t end = std::min(body.find('&', at), body.size());
    if (body.compare(at, prefix.size(), prefix) == 0) {
      for (std::size_t i = at + prefix.size(); i < end; ++i) {
        if (body[i] == '%' && i + 2 < end + 1) {
          out.push_back(static_cast<char>(std::stoi(body.substr(i + 1, 2), nullptr, 16)));
          i += 2;
        } else {
          out.push_back(body[i] == '+' ? ' ' : body[i]);
        }
      }
      return out;
    }
    at = end + 1;
  }
  return out;
}

// /v1/auth/device/token answers both tokens; /v1/auth/token refreshes (a new access token, the same
// refresh token kept: the reply has no refresh_token); /v1/me wants the current access token, or
// the API token; /echo-form hands back the form it was sent.
LocalHttpServer::Reply registry(const LocalHttpServer::Request &req) {
  const LocalHttpServer::Reply json401{401, {}, "{}"};
  if (req.target == "/v1/auth/device/token")
    return {200,
            {"Content-Type: application/json"},
            "{\"access_token\": \"" + kAccess1 + "\", \"refresh_token\": \"" + kRefresh +
                "\", \"expires_in\": 43200, \"refresh_expires_in\": 2592000}"};
  if (req.target == "/v1/auth/token") {
    if (form_value(req.body, "grant_type") != "refresh_token" ||
        form_value(req.body, "refresh_token") != kRefresh)
      return json401;
    return {200,
            {"Content-Type: application/json"},
            "{\"access_token\": \"" + kAccess2 + "\", \"expires_in\": 43200}"};
  }
  if (req.target == "/v1/me") {
    const std::string a = req.header("Authorization");
    if (a == "Bearer " + kAccess2 || a == "Bearer " + kApiToken ||
        req.header("X-Api-Key") == kApiToken)
      return {200, {"Content-Type: application/json"}, "{\"user\": \"joe\"}"};
    return json401;
  }
  if (req.target == "/echo-form")
    return {200, {}, "form was " + req.body};
  return {404, {}, ""};
}

const char *kDeviceCapture =
    "(list (dict \"name\" \"cvcpkg\" \"field\" \"access_token\")"
    "      (dict \"name\" \"cvcpkg.refresh\" \"field\" \"refresh_token\"))";

bool no_token_in(const std::string &text) {
  for (const std::string *t : {&kAccess1, &kRefresh, &kAccess2, &kApiToken})
    if (text.find(*t) != std::string::npos)
      return false;
  return true;
}

void set_env(const char *name, const char *value) {
#if defined(_WIN32)
  _putenv_s(name, value ? value : "");
#else
  if (value)
    ::setenv(name, value, 1);
  else
    ::unsetenv(name);
#endif
}

} // namespace

TEST(AriadneNetHost, OneReplyGivesTwoCredentialsAndARefreshShowsNeither) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  LocalHttpServer reg(registry);
  cvc::app app;
  ASSERT_EQ(enable_net(app, allow({reg.origin()})), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_program(
      app, rt, mb,
      std::string("(begin") + "  (set d (http-request \"POST\" \"" +
          reg.url("/v1/auth/device/token") + "\" (dict \"form\" (dict \"device_code\" \"dc\")" +
          " \"capture_auth\" " + kDeviceCapture + ")))" +
          "  (state-set \"d.captured\" (get-attr d \"captured\"))" +
          "  (state-data-set \"d.reply\" d)" + "  (set r (http-request \"POST\" \"" +
          reg.url("/v1/auth/token") +
          "\" (dict \"form\" (dict \"grant_type\" \"refresh_token\""
          "                  \"refresh_token\" (dict \"credential\" \"cvcpkg.refresh\"))"
          "         \"capture_auth\" (list (dict \"name\" \"cvcpkg\" \"field\" \"access_token\")"
          "                               (dict \"name\" \"cvcpkg.refresh\" \"field\" "
          "\"refresh_token\" \"optional\" #t)))))" +
          "  (state-set \"r.status\" (get-attr r \"status\"))" +
          "  (state-set \"r.captured\" (get-attr r \"captured\"))" +
          "  (state-set \"r.error\" (get-attr r \"error\"))" + "  (state-data-set \"r.reply\" r)" +
          "  (set me (http-get \"" + reg.url("/v1/me") + "\" (dict \"auth\" \"cvcpkg\")))" +
          "  (state-set \"me.status\" (get-attr me \"status\"))" +
          "  (set e (http-request \"POST\" \"" + reg.url("/echo-form") +
          "\" (dict \"form\" (dict \"t\" (dict \"credential\" \"cvcpkg.refresh\")))))" +
          "  (state-data-set \"e.body\" (get-attr e \"body\"))" + "  (state-set \"done\" 1))",
      "done"));
  EXPECT_EQ(sval(app, "d.captured"), "true");
  EXPECT_EQ(sval(app, "r.status"), "200");
  EXPECT_EQ(sval(app, "r.captured"), "true") << sval(app, "r.error");
  EXPECT_EQ(sval(app, "r.error"), "") << "an optional field the reply lacks is no error";
  EXPECT_EQ(sval(app, "me.status"), "200") << "the refreshed access token was sent";
  EXPECT_EQ(node_data_string(app, "e.body"), "form was t=[redacted]")
      << "an echo of the form's (percent-encoded) spelling is blanked";
  const std::string state = whole_state(app);
  EXPECT_TRUE(no_token_in(state)) << "a token reached the state tree:\n" << state;
  int refreshes = 0;
  for (const LocalHttpServer::Request &req : reg.requests())
    if (req.target == "/v1/auth/token") {
      ++refreshes;
      EXPECT_EQ(form_value(req.body, "refresh_token"), kRefresh) << req.body;
      EXPECT_NE(req.body.find("%2F"), std::string::npos) << "percent-encoded: " << req.body;
    }
  EXPECT_EQ(refreshes, 1);
}

TEST(AriadneNetHost, CredentialValuesGoOnlyToBoundOriginsAndNeverInAUrl) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  LocalHttpServer reg(registry), other(registry);
  cvc::app app;
  ASSERT_EQ(enable_net(app, allow({reg.origin(), other.origin()})), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_program(
      app, rt, mb,
      std::string("(begin") + "  (http-request \"POST\" \"" + reg.url("/v1/auth/device/token") +
          "\" (dict \"capture_auth\" " + kDeviceCapture + "))" +
          "  (set o (http-request \"POST\" \"" + other.url("/echo-form") +
          "\" (dict \"form\" (dict \"t\" (dict \"credential\" \"cvcpkg.refresh\")))))" +
          "  (state-set \"o.error\" (get-attr o \"error\"))" +
          "  (state-set \"q\" (try (http-get \"" + reg.url("/v1/me") +
          "\" (dict \"query\" (dict \"t\" (dict \"credential\" \"cvcpkg\"))))"
          "                      (catch (e) (get-attr e \"message\"))))" +
          "  (state-set \"dup\" (try (http-get \"" + reg.url("/v1/me") +
          "\" (dict \"capture_auth\" (list (dict \"name\" \"a\") (dict \"name\" \"a\"))))"
          "                        (catch (e) (get-attr e \"message\"))))" +
          "  (state-set \"done\" 1))",
      "done"));
  EXPECT_NE(sval(app, "o.error").find("no credential 'cvcpkg.refresh' for " + other.origin()),
            std::string::npos)
      << sval(app, "o.error");
  EXPECT_TRUE(other.requests().empty()) << "nothing was sent to the unbound origin";
  EXPECT_NE(sval(app, "q").find("may not go in the query"), std::string::npos) << sval(app, "q");
  EXPECT_NE(sval(app, "dup").find("names credential 'a' twice"), std::string::npos)
      << sval(app, "dup");
  EXPECT_TRUE(no_token_in(whole_state(app)));
}

TEST(AriadneNetHost, AnEnvironmentTokenNeedsABindingAndIsNeverWritten) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  LocalHttpServer reg(registry);
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("ariadne_net_env_" + std::to_string(reg.port()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  const std::filesystem::path policy = dir / "net.policy";
  std::ofstream(policy) << "allow " << reg.origin() << "\ncredential cvcpkg " << reg.origin()
                        << "\n";
  NetHostConfig config;
  config.enabled = true;
  config.policy_files = {policy.string()};
  config.credential_store = (dir / "credentials").string();
  config.credential_env = {{"cvcpkg", "CVC_ARIADNE_TEST_TOKEN"}};

  set_env("CVC_ARIADNE_TEST_TOKEN", kApiToken.c_str());
  {
    cvc::app app;
    ASSERT_EQ(enable_net(app, config), "");
    EXPECT_EQ(net_host_status(app).env_credentials, (std::vector<std::string>{"cvcpkg"}));
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    ASSERT_TRUE(run_program(
        app, rt, mb,
        "(begin (state-set \"has\" (net-auth-has? \"cvcpkg\" \"" + reg.url("/") +
            "\"))"
            "  (state-set \"bearer\" (get-attr (http-get \"" +
            reg.url("/v1/me") +
            "\" (dict \"auth\" \"cvcpkg\")) \"status\"))"
            "  (state-set \"header\" (get-attr (http-get \"" +
            reg.url("/v1/me") +
            "\" (dict \"headers\" (dict \"X-Api-Key\" (dict \"credential\" \"cvcpkg\")))) "
            "\"status\"))"
            "  (http-request \"POST\" \"" +
            reg.url("/v1/auth/device/token") +
            "\" (dict \"capture_auth\" (dict \"name\" \"other\" \"field\" \"refresh_token\")))"
            "  (state-set \"done\" 1))",
        "done", kDiskWriteBudgetMs));
    EXPECT_EQ(sval(app, "has"), "true");
    EXPECT_EQ(sval(app, "bearer"), "200");
    EXPECT_EQ(sval(app, "header"), "200") << "a credential as a header value";
    EXPECT_TRUE(no_token_in(whole_state(app)));
  }
  { // the capture of "other" wrote the file; the environment's token is not in it
    std::ifstream in(dir / "credentials");
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    EXPECT_NE(text.find("other "), std::string::npos) << text;
    EXPECT_EQ(text.find(kApiToken), std::string::npos) << text;
  }
  {
    cvc::app app;
    NetHostConfig unbound = config;
    unbound.credential_env = {{"elsewhere", "CVC_ARIADNE_TEST_TOKEN"}};
    const std::string why = enable_net(app, unbound);
    EXPECT_NE(why.find("bind elsewhere with a 'credential elsewhere ORIGIN...' line"),
              std::string::npos)
        << why;
    set_env("CVC_ARIADNE_TEST_TOKEN", "not a token");
    const std::string bad = enable_net(app, config);
    EXPECT_NE(bad.find("CVC_ARIADNE_TEST_TOKEN holds no usable token"), std::string::npos) << bad;
    EXPECT_EQ(bad.find("not a token"), std::string::npos) << "the error must not quote it";
    set_env("CVC_ARIADNE_TEST_TOKEN", nullptr);
    EXPECT_EQ(enable_net(app, config), "") << "an unset variable supplies nothing";
    EXPECT_TRUE(net_host_status(app).env_credentials.empty());
  }
  std::filesystem::remove_all(dir);
}

// ---------------------------------------------------------------------------
// L4: a request the transport answers later (the browser's fetch in a build without threads,
// cvc::net::HttpClient::starts_async). The program parks on it, frames go on, and the reply comes
// back through the scheduler's ingress. Natively a deferred fake stands in for the browser: the
// test answers between frames, as the page's event loop would, on the same thread.
// ---------------------------------------------------------------------------
namespace {

class DeferredHttpClient : public cvc::net::HttpClient {
public:
  struct Transfer : cvc::net::HttpTransfer {
    bool aborted = false;
    void abort() override { aborted = true; }
  };
  struct Pending {
    cvc::net::HttpRequest req;
    cvc::net::HttpDone done;
    std::shared_ptr<Transfer> transfer;
  };
  using Handler = std::function<cvc::net::HttpResponse(const cvc::net::HttpRequest &)>;

  explicit DeferredHttpClient(Handler h) : handler_(std::move(h)) {}
  std::vector<Pending> pending;
  std::vector<cvc::net::HttpRequest> answered;
  int sends = 0; // blocking sends: none on the started path

  bool starts_async() const override { return true; }
  std::shared_ptr<cvc::net::HttpTransfer> start(const cvc::net::HttpRequest &req,
                                                cvc::net::HttpDone done) override {
    auto t = std::make_shared<Transfer>();
    pending.push_back({req, std::move(done), t});
    return t;
  }
  cvc::net::HttpResponse send(const cvc::net::HttpRequest &req) override {
    ++sends;
    return handler_(req);
  }
  // Answer the oldest live request; false when none is left (an aborted one is dropped).
  bool answer() {
    while (!pending.empty()) {
      Pending p = std::move(pending.front());
      pending.erase(pending.begin());
      if (p.transfer->aborted)
        continue;
      answered.push_back(p.req);
      p.done(handler_(p.req));
      return true;
    }
    return false;
  }
  std::size_t live() const {
    return static_cast<std::size_t>(std::count_if(
        pending.begin(), pending.end(), [](const auto &p) { return !p.transfer->aborted; }));
  }

private:
  Handler handler_;
};

const std::string kL4Token = "l4-session-token-0123456789abcdef";

// http://api.test: /login answers a token, /me wants it, /slow and /x answer plainly.
cvc::net::HttpResponse l4_api(const cvc::net::HttpRequest &req) {
  if (req.url == "http://api.test/login")
    return http_ok(200, "{\"token\": \"" + kL4Token + "\", \"user\": \"joe\"}",
                   {"Content-Type: application/json"}, req.url);
  if (req.url == "http://api.test/me") {
    const bool authed = std::find(req.headers.begin(), req.headers.end(),
                                  "Authorization: Bearer " + kL4Token) != req.headers.end();
    return http_ok(authed ? 200 : 401, authed ? "you are joe, " + kL4Token : "{}", {}, req.url);
  }
  return http_ok(200, "body of " + req.url, {}, req.url);
}

// The WebSocket counterpart (ws-open / ws-recv): a connector, handed to enable_net (ws_allow),
// whose connects the test opens, and connections whose waits the test answers, between frames.
class DeferredWsConnection : public cvc::net::WsConnection {
public:
  std::deque<cvc::net::WsEvent> queue;
  cvc::net::WsReceived waiter;
  bool wait_dropped = false;
  std::vector<std::string> sent;
  bool is_open = true;
  int closed_code = 0;

  std::optional<cvc::net::WsEvent> recv(double, const std::function<bool()> &) override {
    if (queue.empty())
      return std::nullopt;
    cvc::net::WsEvent e = queue.front();
    queue.pop_front();
    return e;
  }
  std::function<void()> recv_async(double, cvc::net::WsReceived done) override {
    if (!queue.empty()) {
      done(recv(0, {}));
      return {};
    }
    waiter = std::move(done);
    return [this] {
      waiter = nullptr;
      wait_dropped = true;
    };
  }
  // A message arrives: to a waiting recv_async, else to the queue.
  void arrive(cvc::net::WsEvent e) {
    if (cvc::net::WsReceived w = std::move(waiter)) {
      waiter = nullptr;
      w(std::move(e));
      return;
    }
    queue.push_back(std::move(e));
  }
  bool send_text(const std::string &text, std::string *) override {
    sent.push_back(text);
    return is_open;
  }
  void close(int code) override {
    is_open = false;
    closed_code = code;
  }
  bool open() const override { return is_open; }
};

class DeferredWsConnector : public cvc::net::WsConnector {
public:
  struct Pending {
    std::string url;
    cvc::net::WsConnected done;
    bool abandoned = false;
  };
  std::vector<std::shared_ptr<Pending>> pending;
  int blocking_connects = 0;

  bool starts_async() const override { return true; }
  std::shared_ptr<cvc::net::WsConnection> connect(const std::string &, const cvc::net::WsOptions &,
                                                  std::string *error) override {
    ++blocking_connects;
    if (error)
      *error = "the blocking connect was used";
    return nullptr;
  }
  std::function<void()> start(const std::string &url, const cvc::net::WsOptions &,
                              cvc::net::WsConnected done) override {
    auto p = std::make_shared<Pending>(Pending{url, std::move(done)});
    pending.push_back(p);
    return [p] {
      p->abandoned = true;
      p->done = nullptr;
    };
  }
  // Open the oldest connect still wanted with `conn`.
  bool open_next(std::shared_ptr<cvc::net::WsConnection> conn) {
    for (auto &p : pending)
      if (p->done) {
        cvc::net::WsConnected done = std::move(p->done);
        p->done = nullptr;
        done(std::move(conn), std::string());
        return true;
      }
    return false;
  }
};

// allow(origins), the ws-* verbs connecting through `ws`.
NetHostConfig ws_allow(std::shared_ptr<cvc::net::WsConnector> ws,
                       std::initializer_list<std::string> origins) {
  NetHostConfig c = allow(origins);
  c.ws = std::move(ws);
  return c;
}

// Frames: render + drain, as a host's loop does each frame (no sleep: no frame waits).
void frames(Runtime &rt, int n) {
  for (int i = 0; i < n; ++i) {
    rt.render();
    rt.drain();
  }
}

void click(Runtime &rt, MockBackend &mb, const std::string &program) {
  rt.set_root(group({button("Go", program)}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;
}

} // namespace

TEST(AriadneNetL4, AProgramParksOnARequestWhileFramesGoOn) {
  cvc::app app;
  auto *net = new DeferredHttpClient(l4_api);
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(net));
  ASSERT_EQ(enable_net(app, allow({"http://api.test"})), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("ui.frames").value("0");
  rt.set_tick_program("(state-set \"ui.frames\" (+ (int (state-get \"ui.frames\")) 1))");
  click(rt, mb,
        "(begin (state-set \"ui.busy\" 1)"
        "  (set r (http-get \"http://api.test/slow\"))"
        "  (state-set \"r.status\" (get-attr r \"status\"))"
        "  (state-data-set \"r.body\" (get-attr r \"body\"))"
        "  (state-set \"ui.busy\" 0))");
  frames(rt, 30);
  ASSERT_EQ(net->live(), 1u) << "the request is started, not sent";
  EXPECT_EQ(net->sends, 0);
  EXPECT_EQ(sval(app, "ui.busy"), "1");
  EXPECT_EQ(sval(app, "r.status"), "") << "no reply yet";
  EXPECT_GE(std::stoi(sval(app, "ui.frames")), 20) << "on_tick ran each frame meanwhile";
  EXPECT_EQ(app.exec_scheduler().async_calls_in_flight(), 1u);

  ASSERT_TRUE(net->answer());
  ASSERT_TRUE(pump_until(rt, [&] { return !sval(app, "r.status").empty(); }));
  EXPECT_EQ(sval(app, "r.status"), "200");
  EXPECT_EQ(node_data_string(app, "r.body"), "body of http://api.test/slow");
  EXPECT_EQ(sval(app, "ui.busy"), "0");
  EXPECT_EQ(app.exec_scheduler().async_calls_in_flight(), 0u);
}

TEST(AriadneNetL4, AwaitSlicesRunWhileTheRequestIsOut) {
  cvc::app app;
  auto *net = new DeferredHttpClient(l4_api);
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(net));
  ASSERT_EQ(enable_net(app, allow({"http://api.test"})), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  // cypkg's progress loop: await in 20 ms slices, drawing between them, until the reply is in.
  click(rt, mb,
        "(begin (set f (http-get-async \"http://api.test/x\")) (set slices 0) (set r 0)"
        "  (while (= r 0)"
        "    (set got (try (await f 0.02) (catch (TimeoutError e) 0)))"
        "    (if (= got 0) (begin (set slices (+ slices 1)) (state-set \"ui.slices\" slices))"
        "        (set r got)))"
        "  (state-set \"r.status\" (get-attr r \"status\")))");
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "ui.slices") == "3"; }))
      << "the slices must time out while the request is out";
  ASSERT_TRUE(net->answer());
  ASSERT_TRUE(pump_until(rt, [&] { return !sval(app, "r.status").empty(); }));
  EXPECT_EQ(sval(app, "r.status"), "200");
}

TEST(AriadneNetL4, ATornDownDocumentAbortsItsRequest) {
  cvc::app app;
  auto *net = new DeferredHttpClient(l4_api);
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(net));
  ASSERT_EQ(enable_net(app, allow({"http://api.test"})), "");
  {
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    click(rt, mb,
          "(state-set \"r.status\" (get-attr (http-get \"http://api.test/x\") \"status\"))");
    frames(rt, 3);
    ASSERT_EQ(net->live(), 1u);
  } // ~Runtime reaps its programs: the parked one's call is cancelled and its fetch aborted
  EXPECT_EQ(net->live(), 0u) << "the fetch was aborted";
  EXPECT_FALSE(net->answer()) << "an aborted fetch is never answered";
  app.exec_scheduler().drain_ingress();
  EXPECT_EQ(app.exec_scheduler().async_calls_in_flight(), 0u);
  EXPECT_EQ(sval(app, "r.status"), "");
}

TEST(AriadneNetL4, CredentialsGoAndComeBackOnTheStartedPath) {
  cvc::app app;
  auto *net = new DeferredHttpClient(l4_api);
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(net));
  ASSERT_EQ(enable_net(app, allow({"http://api.test"})), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  click(rt, mb,
        "(begin (set r (http-request \"POST\" \"http://api.test/login\""
        "    (dict \"form\" (dict \"user\" \"joe\")"
        "          \"capture_auth\" (dict \"name\" \"api\" \"field\" \"token\"))))"
        "  (state-set \"login.captured\" (get-attr r \"captured\"))"
        "  (state-data-set \"login.body\" (get-attr r \"body\"))"
        "  (set me (http-get \"http://api.test/me\" (dict \"auth\" \"api\")))"
        "  (state-set \"me.status\" (get-attr me \"status\"))"
        "  (state-data-set \"me.body\" (get-attr me \"body\"))"
        "  (state-set \"done\" 1))");
  for (int i = 0; i < 2; ++i) { // the sign-in, then the authenticated GET
    ASSERT_TRUE(pump_until(rt, [&] { return net->live() == 1; })) << "request " << i;
    ASSERT_TRUE(net->answer());
  }
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "done") == "1"; }));
  EXPECT_EQ(sval(app, "login.captured"), "true");
  EXPECT_NE(node_data_string(app, "login.body").find("\"token\": \"[redacted]\""),
            std::string::npos)
      << node_data_string(app, "login.body");
  EXPECT_EQ(sval(app, "me.status"), "200") << "the host added the captured token";
  EXPECT_EQ(node_data_string(app, "me.body"), "you are joe, [redacted]") << "an echo is blanked";
  ASSERT_EQ(net->answered.size(), 2u);
  EXPECT_EQ(net->answered[1].headers.back(), "Authorization: Bearer " + kL4Token);
  EXPECT_EQ(whole_state(app).find(kL4Token), std::string::npos);
  EXPECT_EQ(net->sends, 0);
}

TEST(AriadneNetL4, APolicyRefusalAnswersWithoutARequest) {
  cvc::app app;
  auto *net = new DeferredHttpClient(l4_api);
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(net));
  ASSERT_EQ(enable_net(app, allow({"http://api.test"})), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  click(
      rt, mb,
      "(begin (set r (http-get \"http://evil.test/x\"))"
      "  (state-set \"r.ok\" (get-attr r \"ok\")) (state-set \"r.error\" (get-attr r \"error\")))");
  ASSERT_TRUE(pump_until(rt, [&] { return !sval(app, "r.ok").empty(); }));
  EXPECT_EQ(sval(app, "r.ok"), "false");
  EXPECT_NE(sval(app, "r.error").find("http://evil.test is not an origin this host allows"),
            std::string::npos)
      << sval(app, "r.error");
  EXPECT_TRUE(net->pending.empty());
}

TEST(AriadneNetL4, FetchOfAnHttpUriIsStartedToo) {
  cvc::app app;
  auto *net = new DeferredHttpClient(l4_api);
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(net));
  ASSERT_EQ(enable_net(app, allow({"http://api.test"})), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  click(rt, mb,
        "(begin (set r (fetch \"http://api.test/doc.json\"))"
        "  (state-set \"r.ok\" (get-attr r \"ok\")) (state-data-set \"r.body\" (get-attr r "
        "\"body\")))");
  frames(rt, 5);
  ASSERT_EQ(net->live(), 1u) << "(fetch) of an http URI starts the request";
  EXPECT_EQ(sval(app, "r.ok"), "");
  ASSERT_TRUE(net->answer());
  ASSERT_TRUE(pump_until(rt, [&] { return !sval(app, "r.ok").empty(); }));
  EXPECT_EQ(sval(app, "r.ok"), "true");
  EXPECT_EQ(node_data_string(app, "r.body"), "body of http://api.test/doc.json");
  EXPECT_EQ(net->sends, 0);

  // A host's own handler for the scheme has no non-blocking form: its fetch runs it in place.
  register_uri_handler(app, "http", [](const Uri &u, const std::string &) {
    return UriResult{true, "host's " + u.raw, u.raw, ""};
  });
  click(rt, mb,
        "(begin (set r2 (fetch \"http://api.test/y\"))"
        "  (state-data-set \"r2.body\" (get-attr r2 \"body\")))");
  ASSERT_TRUE(pump_until(rt, [&] { return !node_data_string(app, "r2.body").empty(); }));
  EXPECT_EQ(node_data_string(app, "r2.body"), "host's http://api.test/y");
  EXPECT_TRUE(net->pending.empty());
}

// A started request belongs to the host it started on, the calling program's (*ictx.host, td 4.9,
// S1.9): it is finished there, and that host's shutdown, which a group's teardown makes after its
// kills, cancels it and aborts the fetch, though the app's host is still up.
TEST(AriadneNetL4, AStartedRequestKeepsTheHostItStartedOn) {
  cvc::app app;
  cvc::state_exec::async_host own(app.exec_scheduler(), &app); // outlives the Runtime
  auto *net = new DeferredHttpClient(l4_api);
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(net));
  use_host_in_contexts(app, &own);
  ASSERT_EQ(enable_net(app, allow({"http://api.test"})), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  click(rt, mb, "(state-set \"r.status\" (get-attr (http-get \"http://api.test/x\") \"status\"))");
  frames(rt, 3);
  ASSERT_EQ(net->live(), 1u);
  ASSERT_TRUE(net->answer()); // settled and finished on `own`: the program resumes
  ASSERT_TRUE(pump_until(rt, [&] { return !sval(app, "r.status").empty(); }));
  EXPECT_EQ(sval(app, "r.status"), "200");

  click(rt, mb, "(state-set \"r2.status\" (get-attr (http-get \"http://api.test/y\") \"status\"))");
  frames(rt, 3);
  ASSERT_EQ(net->live(), 1u);
  own.shutdown();
  EXPECT_EQ(net->live(), 0u) << "the host it started on cancelled it, and the fetch was aborted";
  EXPECT_FALSE(net->answer());
  EXPECT_EQ(sval(app, "r2.status"), "");
}

// The WebSocket verbs in a build without threads: ws-open's connect and ws-recv's wait are started,
// answered by the socket's callbacks; meanwhile frames go on (on_tick runs).
TEST(AriadneNetL4, WebSocketOpenAndRecvAreStartedWhileFramesGoOn) {
  cvc::app app;
  auto ws = std::make_shared<DeferredWsConnector>();
  ASSERT_EQ(enable_net(app, ws_allow(ws, {"http://api.test"})), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("ui.frames").value("0");
  rt.set_tick_program("(state-set \"ui.frames\" (+ (int (state-get \"ui.frames\")) 1))");
  click(rt, mb,
        "(begin (set r (ws-open \"ws://api.test/live\"))"
        "  (state-set \"r.ok\" (get-attr r \"ok\"))"
        "  (set h (get-attr r \"handle\"))"
        "  (ws-send h \"hi\")"
        "  (set e (ws-recv h 10))"
        "  (state-set \"e.type\" (get-attr e \"type\"))"
        "  (state-set \"e.data\" (get-attr e \"data\"))"
        "  (state-set \"done\" \"1\"))");
  frames(rt, 25);
  ASSERT_EQ(ws->pending.size(), 1u) << "the connect is started";
  EXPECT_EQ(ws->pending[0]->url, "ws://api.test/live");
  EXPECT_EQ(sval(app, "r.ok"), "") << "not open yet";
  EXPECT_GE(std::stoi(sval(app, "ui.frames")), 20) << "frames went on during the connect";

  auto conn = std::make_shared<DeferredWsConnection>();
  ASSERT_TRUE(ws->open_next(conn));
  ASSERT_TRUE(pump_until(rt, [&] { return static_cast<bool>(conn->waiter); }))
      << "ws-recv should be waiting on the connection";
  EXPECT_EQ(sval(app, "r.ok"), "true");
  ASSERT_EQ(conn->sent.size(), 1u);
  EXPECT_EQ(conn->sent[0], "hi");
  const int before = std::stoi(sval(app, "ui.frames"));
  frames(rt, 25);
  EXPECT_GE(std::stoi(sval(app, "ui.frames")) - before, 20) << "frames went on during the wait";
  EXPECT_EQ(sval(app, "done"), "");

  conn->arrive({cvc::net::WsEvent::Kind::Text, "hello", 0});
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "done") == "1"; }));
  EXPECT_EQ(sval(app, "e.type"), "text");
  EXPECT_EQ(sval(app, "e.data"), "hello");
  EXPECT_EQ(ws->blocking_connects, 0);
}

TEST(AriadneNetL4, ATornDownDocumentAbandonsItsConnectAndItsWait) {
  cvc::app app;
  auto ws = std::make_shared<DeferredWsConnector>();
  ASSERT_EQ(enable_net(app, ws_allow(ws, {"http://api.test"})), "");
  { // parked on the connect
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    click(rt, mb, "(state-set \"r.ok\" (get-attr (ws-open \"ws://api.test/a\") \"ok\"))");
    frames(rt, 3);
    ASSERT_EQ(ws->pending.size(), 1u);
  }
  EXPECT_TRUE(ws->pending[0]->abandoned) << "the connect was abandoned";
  auto conn = std::make_shared<DeferredWsConnection>();
  EXPECT_FALSE(ws->open_next(conn)) << "nothing waits for it any more";

  { // parked on a message
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    click(rt, mb,
          "(begin (set h (get-attr (ws-open \"ws://api.test/b\") \"handle\"))"
          "  (state-set \"b.e\" (str (ws-recv h 10))))");
    frames(rt, 3);
    ASSERT_TRUE(ws->open_next(conn));
    ASSERT_TRUE(pump_until(rt, [&] { return static_cast<bool>(conn->waiter); }));
  }
  EXPECT_TRUE(conn->wait_dropped) << "the wait was dropped";
  EXPECT_FALSE(conn->waiter);
  app.exec_scheduler().drain_ingress();
  EXPECT_EQ(app.exec_scheduler().async_calls_in_flight(), 0u);
}

// ws-open's connect and ws-recv's wait, started (a build without threads), belong to the host they
// started on, the calling program's (*ictx.host, S1.9), as an http request does
// (AStartedRequestKeepsTheHostItStartedOn): the connect is finished there, and that host's
// shutdown cancels the wait and drops it from the connection, though the app's host is still up.
TEST(AriadneNetL4, AStartedWebSocketCallKeepsTheHostItStartedOn) {
  cvc::app app;
  cvc::state_exec::async_host own(app.exec_scheduler(), &app); // outlives the Runtime
  auto ws = std::make_shared<DeferredWsConnector>();
  use_host_in_contexts(app, &own);
  ASSERT_EQ(enable_net(app, ws_allow(ws, {"http://api.test"})), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  click(rt, mb,
        "(begin (set h (get-attr (ws-open \"ws://api.test/own\") \"handle\"))"
        "  (state-set \"own.h\" h)"
        "  (state-set \"own.e\" (str (ws-recv h 10))))");
  frames(rt, 3);
  ASSERT_EQ(ws->pending.size(), 1u);
  auto conn = std::make_shared<DeferredWsConnection>();
  ASSERT_TRUE(ws->open_next(conn)); // finished on `own`: the program resumes, then waits
  ASSERT_TRUE(pump_until(rt, [&] { return static_cast<bool>(conn->waiter); }));
  EXPECT_FALSE(sval(app, "own.h").empty());

  own.shutdown();
  EXPECT_TRUE(conn->wait_dropped) << "the host it started on cancelled the wait";
  EXPECT_FALSE(conn->waiter);
  frames(rt, 3);
  EXPECT_EQ(sval(app, "own.e"), "");
}

// launch_pool_task generalizes beyond HTTP: a NON-network "heavy" kernel offloaded to the compute
// pool and awaited by a DSL action — the exact shape a volume/geometry intrinsic follows. Registers
// a transparent (pool-double n) and a future (pool-double-async n) via the SAME action-intrinsics
// seam register_net_intrinsics uses, so both land in the action lane only (never the render lane).
TEST(AriadnePoolTask, OffloadedKernelResumesTransparentAndFuture) {
  namespace se = cvc::state_exec;
  cvc::app app;
  app.computePool();        // warm the lazy singletons on THIS thread before a worker touches them
  app.exec_scheduler();
  register_action_intrinsics(app, [&app](std::shared_ptr<se::environment> env,
                                         se::intrinsics_context &ictx) {
    const std::string root = ictx.root_path;
    auto arg_int = [](std::span<const se::value_t> args) -> std::int64_t {
      if (!args.empty())
        if (const std::int64_t *v = std::get_if<std::int64_t>(&args[0].v))
          return *v;
      return 0;
    };
    // A pure C++ kernel: doubles its input. Runs on a pool worker; no evaluator/state re-entry.
    auto make_work = [](std::int64_t n) {
      return [n]() { return se::value_t(static_cast<std::int64_t>(n * 2)); };
    };
    auto on_err = [](const std::string &e) { return se::value_t(std::string("err: ") + e); };
    se::builtins::register_fn(
        env, "pool-double",
        [&app, root, arg_int, make_work, on_err](std::span<const se::value_t> args) -> se::value_t {
          return cvc::park_on_pool_task(app, app.exec_scheduler(), root, "test.reply",
                                        make_work(arg_int(args)), on_err);
        });
    se::builtins::register_fn(
        env, "pool-double-async",
        [&app, root, arg_int, make_work, on_err](std::span<const se::value_t> args) -> se::value_t {
          return cvc::future_pool_task(app, app.exec_scheduler(), root, "test.reply",
                                       make_work(arg_int(args)), on_err);
        });
  });

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "(begin"
                                  "  (state-set \"r.t\" (str (pool-double 21)))"
                                  "  (state-set \"r.a\" (str (await (pool-double-async 10)))))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  ASSERT_TRUE(pump_until(rt, [&] { return !cvc::state::instance(app)("r.a").value().empty(); }))
      << "the offloaded pool task never resumed the action";
  EXPECT_EQ(cvc::state::instance(app)("r.t").value(), "42"); // transparent self-park
  EXPECT_EQ(cvc::state::instance(app)("r.a").value(), "20"); // awaited future
}

// An async function on the app's exec async host (docs/STATE_EXEC_EXCEPTIONS.md 3), registered
// through the action seam: an action's call parks and resumes, its kernel's error raises at the
// call, and (AS-17) the reactive lane can't reach it: a predicate naming it is denied, hidden and
// reported, never parked or blocked.
TEST(AriadneAsyncFn, ActionCallsResumeAndTheReactiveLaneCantReachThem) {
  namespace se = cvc::state_exec;
  cvc::app app;
  app.exec_async_host(); // warm it on THIS thread
  register_action_intrinsics(
      app, [&app](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::register_async_fn(env, app.exec_async_host(), "pool-triple",
                              [](std::span<const se::value_t> args) -> se::async_kernel {
                                const std::int64_t n =
                                    args.empty() ? 0 : std::get<std::int64_t>(args[0].v);
                                return [n](se::async_call &) -> se::value_t {
                                  if (n < 0)
                                    throw std::invalid_argument("negative");
                                  return se::value_t(n * 3);
                                };
                              });
      });

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget predicate = text("never");
  predicate.visible_when = "(pool-triple 1)";
  rt.set_root(group(
      {button("Go", "(state-set \"r.t\" (str (pool-triple 14)))"),
       button("Bad", "(state-set \"r.e\" (try (pool-triple -1) (catch (ValueError e) (get-attr e "
                     "\"origin\"))))"),
       predicate}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  ASSERT_TRUE(pump_until(rt, [&] {
    return !cvc::state::instance(app)("r.t").value().empty() &&
           !cvc::state::instance(app)("r.e").value().empty();
  })) << "an async call never resumed its action";
  EXPECT_EQ(cvc::state::instance(app)("r.t").value(), "42");
  EXPECT_EQ(cvc::state::instance(app)("r.e").value(), "async"); // raised at the call, caught
  EXPECT_FALSE(mb.saw("text_line:never"));                      // AS-17: denied, so hidden
  EXPECT_FALSE(rt.take_reactive_warnings().empty());            // and reported
}

// §7.4 an action's step and time caps are tree settings (ariadne.limits.action_max_steps, default
// 5000; ariadne.limits.action_max_time, default 0.1 s), read on every submission. The action's
// async calls are charged to them (docs/STATE_EXEC_EXCEPTIONS.md 3.8), so a CPU-heavy verb kills an
// action at the default caps, and a host whose documents need it raises them.
TEST(AriadneAsyncFn, ActionCapsAreTreeSettingsAndChargeAsyncCalls) {
  namespace se = cvc::state_exec;
  cvc::app app;
  app.exec_async_host();
  // About 20 ms of CPU: some 40,000 steps at the default rate, far over the default 5000.
  register_action_intrinsics(
      app, [&app](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::register_async_fn(env, app.exec_async_host(), "spin",
                              [](std::span<const se::value_t>) -> se::async_kernel {
                                return [](se::async_call &call) -> se::value_t {
                                  const double until = se::thread_cpu_seconds() + 0.02;
                                  volatile std::uint64_t x = 0;
                                  while (se::thread_cpu_seconds() < until && !call.cancelled())
                                    for (int i = 0; i < 1000; ++i)
                                      x = x + static_cast<std::uint64_t>(i);
                                  return se::value_t(std::string("spun"));
                                };
                              });
      });
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  auto &root = cvc::state::instance(app);
  rt.set_root(group({button("Loop", "(begin (set i 0) (while (< i 200) (set i (+ i 1))) "
                                    "(state-set \"r.loop\" (str i)))"),
                     button("Spin", "(state-set \"r.spin\" (spin))"),
                     // The same spin under another key: a kill warns once per message.
                     button("Spin again", "(state-set \"r.spin2\" (spin))"),
                     button("Long", "(begin (set i 0) (while (< i 10000000) (set i (+ i 1))) "
                                    "(state-set \"r.long\" (str i)))")}));
  // Each button (clicked alone, by its label) sets its key; the key reads "-" until it does. The
  // waits are long because a loaded Debug runner can take seconds of wall time over a few
  // milliseconds of work.
  const auto press = [&](const char *label, const char *key) {
    rt.take_reactive_warnings(); // an earlier click's
    root(key).value(std::string("-"));
    mb.click_button = label;
    rt.render();
    rt.drain();
    mb.click_button.clear();
  };
  // A click that finishes: the value it set.
  const auto run = [&](const char *label, const char *key) {
    press(label, key);
    pump_until(rt, [&] { return root(key).value() != "-"; }, 30000);
    return root(key).value();
  };
  // A click the caps kill: the kill's warning, with the key left unset.
  const auto killed = [&](const char *label, const char *key) {
    press(label, key);
    std::vector<std::string> warns;
    pump_until(
        rt,
        [&] {
          for (auto &w : rt.take_reactive_warnings())
            warns.push_back(std::move(w));
          return !warns.empty();
        },
        30000);
    EXPECT_EQ(root(key).value(), "-") << key;
    return warns.empty() ? std::string("(no warning)") : warns.back();
  };
  const auto npos = std::string::npos;

  // The default step cap: the loop fits in 5000 steps; the spin's CPU doesn't. The time cap is
  // raised for this, since it is wall time and a loaded Debug runner can spend 0.1 s on the loop.
  root("ariadne.limits.action_max_time").value(std::string("30"));
  EXPECT_EQ(run("Loop", "r.loop"), "200");
  std::string why = killed("Spin", "r.spin");
  EXPECT_NE(why.find("max_steps_exceeded"), npos) << why;

  // A step cap below the loop's needs kills it too.
  root("ariadne.limits.action_max_steps").value(std::string("100"));
  why = killed("Loop", "r.loop");
  EXPECT_NE(why.find("max_steps_exceeded"), npos) << why;
  // No limit on either: the spin finishes.
  root("ariadne.limits.action_max_steps").value(std::string("0"));
  root("ariadne.limits.action_max_time").value(std::string("0"));
  EXPECT_EQ(run("Spin", "r.spin"), "spun");
  // Unparsable values keep the defaults: 5000 steps...
  root("ariadne.limits.action_max_steps").value(std::string("lots"));
  root("ariadne.limits.action_max_time").value(std::string("30"));
  EXPECT_EQ(run("Loop", "r.loop"), "200");
  why = killed("Spin again", "r.spin2");
  EXPECT_NE(why.find("max_steps_exceeded"), npos) << why;
  // ...and 0.1 s, which ten million rounds with no step cap run into on any machine.
  root("ariadne.limits.action_max_steps").value(std::string("0"));
  root("ariadne.limits.action_max_time").value(std::string("soon"));
  why = killed("Long", "r.long");
  EXPECT_NE(why.find("time_limit_exceeded"), npos) << why;
}

// A `closable: true` window renders with a close button, persists tree.<id>.open, is skipped once
// closed, and re-renders when the key is set back (what a Settings menu_toggle does).
TEST(AriadneRuntime, ClosableWindowClosesAndReopens) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget w = window("Panel", {text("hi")});
  w.id = "panel";
  w.closable = true;
  rt.set_root(group({w}));
  const auto has = [&](const std::string &s) {
    return std::find(mb.log.begin(), mb.log.end(), s) != mb.log.end();
  };

  mb.log.clear();
  rt.render(); // open: rendered with a close button; the open state seeds to 1
  EXPECT_TRUE(has("begin_window:Panel(closable)"));
  EXPECT_EQ(cvc::state::instance(app)("tree.panel.open").value(), "1");

  mb.close_windows = true;
  mb.log.clear();
  rt.render(); // the X is clicked -> the core persists open = 0
  mb.close_windows = false;
  EXPECT_EQ(cvc::state::instance(app)("tree.panel.open").value(), "0");

  mb.log.clear();
  rt.render(); // closed -> not rendered at all
  EXPECT_FALSE(has("begin_window:Panel(closable)"));

  cvc::state::instance(app)("tree.panel.open").value(std::string("1")); // the Settings toggle
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(has("begin_window:Panel(closable)"));
}

// ── §5.9 the built-in Windows menu ──────────────────────────────────────────────────────────────
namespace {
std::ptrdiff_t log_index(const MockBackend &mb, const std::string &s) {
  const auto it = std::find(mb.log.begin(), mb.log.end(), s);
  return it == mb.log.end() ? -1 : it - mb.log.begin();
}
Widget window_with_id(const std::string &title, const std::string &id, bool closable) {
  Widget w = window(title, {text("body")});
  w.id = id;
  w.closable = closable;
  return w;
}
} // namespace

TEST(AriadneRuntime, WindowsMenuReopensAClosedWindow) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  // The document's own menu, a closable window and one without a close button.
  rt.set_root(group({menubar({menu("File", {menu_action("Quit", "quit")})}),
                     window_with_id("Alpha", "a", true), window_with_id("Beta", "b", false)}));
  rt.render();
  // The Windows menu comes after the document's menus, with a ticked item per window.
  ASSERT_GE(log_index(mb, "begin_menu:Windows"), 0);
  EXPECT_LT(log_index(mb, "begin_menu:File"), log_index(mb, "begin_menu:Windows"));
  EXPECT_TRUE(mb.toggle_shown["Alpha"]);
  EXPECT_TRUE(mb.toggle_shown["Beta"]);

  // Alpha's X closes it; its item loses the tick and the window is not drawn.
  mb.close_windows = true;
  rt.render();
  mb.close_windows = false;
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.a.open").value(), "0");
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw("begin_window:Alpha(closable)"));
  EXPECT_FALSE(mb.toggle_shown["Alpha"]);

  // Clicking the item opens it again, in front: the menu is drawn before the windows, so the
  // same frame.
  mb.click_toggle = "Alpha";
  mb.log.clear();
  rt.render();
  mb.click_toggle.clear();
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.a.open").value(), "1");
  const std::ptrdiff_t alpha = log_index(mb, "begin_window:Alpha(closable)");
  ASSERT_GE(alpha, 1);
  EXPECT_EQ(mb.log[static_cast<std::size_t>(alpha - 1)], "focus_next_window");
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.a.raise").value(), "") << "consumed";
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("begin_window:Alpha(closable)"));
  EXPECT_FALSE(mb.saw("focus_next_window")) << "in front once, not every frame";

  // Clicking an open window's item brings it to the front and leaves it open, ticked (its X closes
  // it), as a window manager's Windows menu does: Beta, which has no close button, too.
  mb.click_toggle = "Beta";
  mb.log.clear();
  rt.render();
  mb.click_toggle.clear();
  EXPECT_EQ(cvc::state::instance(app)("ui.demo.tree.b.open").value(), "1");
  const std::ptrdiff_t beta = log_index(mb, "begin_window:Beta");
  ASSERT_GE(beta, 1);
  EXPECT_EQ(mb.log[static_cast<std::size_t>(beta - 1)], "focus_next_window");
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("begin_window:Beta"));
  EXPECT_TRUE(mb.toggle_shown["Beta"]);
}

// §5.9 `resizable: false` reaches the backend right before that window's begin_window, and only
// that window's.
TEST(AriadneRuntime, ANonResizableWindowTellsTheBackend) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget fixed = window_with_id("Fixed", "f", false);
  fixed.resizable = false;
  rt.set_root(group({window_with_id("Free", "a", false), fixed}));
  rt.render();
  const std::ptrdiff_t at = log_index(mb, "begin_window:Fixed");
  ASSERT_GE(at, 1);
  EXPECT_EQ(mb.log[static_cast<std::size_t>(at - 1)], "not_resizable");
  EXPECT_EQ(std::count(mb.log.begin(), mb.log.end(), "not_resizable"), 1) << "Free is resizable";
}

// §5.9 `drag_anywhere: true` reaches the backend right before that window's begin_window, and only
// that window's: the others move by their title bar.
TEST(AriadneRuntime, ADragAnywhereWindowTellsTheBackend) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget loose = window_with_id("Loose", "l", false);
  loose.drag_anywhere = true;
  rt.set_root(group({window_with_id("Titled", "t", false), loose}));
  rt.render();
  const std::ptrdiff_t at = log_index(mb, "begin_window:Loose");
  ASSERT_GE(at, 1);
  EXPECT_EQ(mb.log[static_cast<std::size_t>(at - 1)], "drag_anywhere");
  EXPECT_EQ(std::count(mb.log.begin(), mb.log.end(), "drag_anywhere"), 1)
      << "Titled moves by its title bar";
}

// §5.9: a window that becomes maximized, by its button or by a document writing its
// tree.<id>.maximized, comes to the front the frame it is first drawn maximized, and only then.
TEST(AriadneRuntime, AWindowComesToTheFrontWhenItIsMaximized) {
  struct MaxBackend : MockBackend {
    std::string press; // the window whose maximize button is pressed this frame
    bool *pending = nullptr;
    bool next_window_maximize(bool *m) override {
      pending = m;
      return true;
    }
    bool begin_window(const char *t, const char *id, const Size &s, float b, bool *p) override {
      if (pending && press == t)
        *pending = !*pending;
      pending = nullptr;
      return MockBackend::begin_window(t, id, s, b, p);
    }
  };
  cvc::app app;
  Runtime rt(app, "");
  MaxBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({window_with_id("Alpha", "a", false), window_with_id("Beta", "b", false)}));
  rt.render();
  cvc::state &st = cvc::state::instance(app);
  const auto raised_before = [&](const std::string &win) {
    const std::ptrdiff_t at = log_index(mb, "begin_window:" + win);
    return at >= 1 && mb.log[static_cast<std::size_t>(at - 1)] == "focus_next_window";
  };

  st("tree.a.maximized").value(std::string("1")); // the document's
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(raised_before("Alpha"));
  EXPECT_FALSE(raised_before("Beta"));
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw("focus_next_window")) << "once, not while it stays maximized";

  // Back, and maximized again: in front again.
  st("tree.a.maximized").value(std::string("0"));
  rt.render();
  st("tree.a.maximized").value(std::string("1"));
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(raised_before("Alpha"));

  // Beta's button: the backend brings a pressed window up itself, so the core does not again.
  mb.press = "Beta";
  mb.log.clear();
  rt.render();
  mb.press.clear();
  EXPECT_EQ(st("tree.b.maximized").value(), "1");
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(raised_before("Beta"));
}

TEST(AriadneRuntime, WindowsMenuLeavesOutWindowsTheDocumentAlreadyToggles) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  // A Settings menu of the document already opens Alpha (lsystem_forest's pattern).
  rt.set_root(group({menubar({menu("Settings", {menu_toggle("Alpha", "tree.a.open", true)})}),
                     window_with_id("Alpha", "a", true), window_with_id("Beta", "b", true)}));
  rt.render();
  ASSERT_TRUE(mb.saw("begin_menu:Windows"));
  EXPECT_EQ(std::count(mb.log.begin(), mb.log.end(), "toggle:Alpha"), 1) << "not listed twice";
  EXPECT_TRUE(mb.saw("toggle:Beta"));

  // Every window already covered: no Windows menu at all.
  MockBackend mb2;
  Runtime rt2(app, "");
  rt2.set_backend(&mb2);
  rt2.set_root(group({menubar({menu("Settings", {menu_toggle("Alpha", "tree.a.open", true)})}),
                      window_with_id("Alpha", "a", true)}));
  rt2.render();
  EXPECT_FALSE(mb2.saw("begin_menu:Windows"));
}

TEST(AriadneRuntime, WindowsMenuJoinsTheDocumentsOwnMenuOfThatName) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  // The document has a "Windows" menu of its own for some of its windows (fem_gallery's panels):
  // the rest join it after a separator, rather than a second "Windows" menu in the bar.
  rt.set_root(group({menubar({menu("File", {menu_action("Quit", "quit")}),
                              menu("Windows", {menu_toggle("Alpha", "tree.a.open", true)})}),
                     window_with_id("Alpha", "a", true), window_with_id("Beta", "b", true)}));
  rt.render();
  EXPECT_EQ(std::count(mb.log.begin(), mb.log.end(), "begin_menu:Windows"), 1);
  EXPECT_EQ(std::count(mb.log.begin(), mb.log.end(), "toggle:Alpha"), 1);
  const std::ptrdiff_t alpha = log_index(mb, "toggle:Alpha"), sep = log_index(mb, "separator"),
                       beta = log_index(mb, "toggle:Beta");
  ASSERT_GE(beta, 0);
  EXPECT_LT(log_index(mb, "begin_menu:Windows"), alpha);
  EXPECT_LT(alpha, sep);
  EXPECT_LT(sep, beta);

  // Its items still open a closed window.
  cvc::state::instance(app)("tree.b.open").value(std::string("0"));
  mb.click_toggle = "Beta";
  rt.render();
  mb.click_toggle.clear();
  EXPECT_EQ(cvc::state::instance(app)("tree.b.open").value(), "1");

  // A submenu of that name is not the bar's: the Windows menu stands in the bar on its own.
  MockBackend mb2;
  Runtime rt2(app, "");
  rt2.set_backend(&mb2);
  rt2.set_root(group({menubar({menu("Document", {menu("Windows", {menu_action("Quit", "quit")})})}),
                      window_with_id("Beta", "b", true)}));
  rt2.render();
  EXPECT_EQ(std::count(mb2.log.begin(), mb2.log.end(), "begin_menu:Windows"), 2);
  // ARIADNE_SHELL_SH20.md F1 the bar's own begins with Main view and its separator: no other.
  EXPECT_EQ(std::count(mb2.log.begin(), mb2.log.end(), "separator"), 1);
  EXPECT_LT(log_index(mb2, "menu_action:Quit"), log_index(mb2, "menu_action:Main view"));
  EXPECT_LT(log_index(mb2, "menu_action:Main view"), log_index(mb2, "toggle:Beta"));
}

TEST(AriadneRuntime, WindowsMenuCanBePlacedOrTurnedOff) {
  cvc::app app;
  {
    // Placed inside the document's View menu, under its own title, and not appended again.
    MockBackend mb;
    Runtime rt(app, "");
    rt.set_backend(&mb);
    rt.set_root(group(
        {menubar({menu("View", {windows_menu("Panels")})}), window_with_id("Alpha", "a", true)}));
    rt.render();
    const std::ptrdiff_t view = log_index(mb, "begin_menu:View"),
                         panels = log_index(mb, "begin_menu:Panels");
    ASSERT_GE(view, 0);
    ASSERT_GE(panels, 0);
    EXPECT_LT(view, panels);
    EXPECT_FALSE(mb.saw("begin_menu:Windows"));
    EXPECT_TRUE(mb.saw("toggle:Alpha"));
  }
  {
    // windows_menu: false (a setting outside the menubar): no menu.
    MockBackend mb;
    Runtime rt(app, "");
    rt.set_backend(&mb);
    rt.set_root(group({menubar({menu("File", {menu_action("Quit", "quit")})}),
                       window_with_id("Alpha", "a", true), windows_menu("", false)}));
    rt.render();
    EXPECT_FALSE(mb.saw("begin_menu:Windows"));
    EXPECT_FALSE(mb.saw("toggle:Alpha"));
  }
}

TEST(AriadneRuntime, WindowsMenuWithoutADocumentMenubar) {
  cvc::app app;
  {
    // A closable window but no menubar: one is added for the Windows menu, or the closed window
    // could never come back.
    MockBackend mb;
    Runtime rt(app, "");
    rt.set_backend(&mb);
    rt.set_root(group({window_with_id("Alpha", "a", true)}));
    rt.render();
    EXPECT_TRUE(mb.saw("begin_menubar"));
    EXPECT_TRUE(mb.saw("begin_menu:Windows"));
    EXPECT_TRUE(mb.saw("toggle:Alpha"));
  }
  {
    // Nothing can be closed: no menubar is added.
    MockBackend mb;
    Runtime rt(app, "");
    rt.set_backend(&mb);
    Widget repeated = window_with_id("Cam {i}", "cam_{i}", false);
    repeated.repeat = "2";
    rt.set_root(group({window_with_id("Alpha", "a", false), repeated}));
    rt.render();
    EXPECT_FALSE(mb.saw("begin_menubar"));
    EXPECT_FALSE(mb.saw("begin_menu:Windows"));
  }
  {
    // A closable window made by a repeat counts: its instances could not come back otherwise.
    MockBackend mb;
    Runtime rt(app, "");
    rt.set_backend(&mb);
    Widget repeated = window_with_id("Cam {i}", "cam_{i}", true);
    repeated.repeat = "2";
    rt.set_root(group({repeated}));
    rt.render();
    EXPECT_TRUE(mb.saw("begin_menubar"));
    EXPECT_TRUE(mb.saw("toggle:Cam 0"));
    EXPECT_TRUE(mb.saw("toggle:Cam 1"));
  }
}

// §5.9: the windows a repeat makes are listed per instance, under the title each one shows,
// following the count. conference_roster's per-peer cameras: closed with their X, they come back
// from its View menu (the Windows menu's title, so its items join that menu).
TEST(AriadneRuntime, WindowsMenuListsEachRepeatedWindowUnderItsTitle) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_init(app, "",
                       "(begin (state-set \"n\" \"2\") (state-set \"peer.0.name\" \"ann\")"
                       " (state-set \"peer.1.name\" \"\"))",
                       nullptr));
  Widget cam = window_with_id("Peer", "cam_{i}", true);
  cam.bind = "peer.{i}.name"; // titled by the peer's name, once it has one
  cam.repeat = "(int (state-get \"n\"))";
  rt.set_root(group({menubar({menu("View", {menu_toggle("Users", "tree.users.open", true)})}),
                     window_with_id("Users", "users", true), cam, windows_menu("View")}));
  rt.render();
  // In the View menu, after its own items: ann's camera by her name, the other by the label.
  EXPECT_EQ(std::count(mb.log.begin(), mb.log.end(), "begin_menu:View"), 1);
  const std::ptrdiff_t users = log_index(mb, "toggle:Users"), sep = log_index(mb, "separator"),
                       ann = log_index(mb, "toggle:ann"), peer = log_index(mb, "toggle:Peer");
  ASSERT_GE(ann, 0);
  ASSERT_GE(peer, 0);
  EXPECT_LT(users, sep);
  EXPECT_LT(sep, ann);
  EXPECT_LT(ann, peer);
  EXPECT_TRUE(mb.saw("push_id:cam_0"));

  // Closed with its X, ann's camera loses its tick; the item opens it again, in front.
  cvc::state &st = cvc::state::instance(app);
  st("tree.cam_0.open").value(std::string("0"));
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw("begin_window:ann(closable)"));
  EXPECT_FALSE(mb.toggle_shown["ann"]);
  // The menu is drawn before the windows, so it is back, and raised, the same frame.
  mb.click_toggle = "ann";
  mb.log.clear();
  rt.render();
  mb.click_toggle.clear();
  EXPECT_EQ(st("tree.cam_0.open").value(), "1");
  const std::ptrdiff_t raised = log_index(mb, "focus_next_window");
  ASSERT_GE(raised, 0);
  EXPECT_EQ(raised + 1, log_index(mb, "begin_window:ann(closable)"));
  EXPECT_EQ(st("tree.cam_0.raise").value(), ""); // consumed: in front once

  // The list follows the count: a third peer gets an item, and none are left when all go.
  ASSERT_TRUE(run_init(app, "", "(state-set \"peer.2.name\" \"cy\")", nullptr));
  st("n").value(3);
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("toggle:cy"));
  st("n").value(0);
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw_prefix("toggle:ann"));
  EXPECT_FALSE(mb.saw("separator")) << "no separator over an empty list";
}

// §5.22 the menubar's tray. A backend with a tray: it fits the last `fit` icons (all, when < 0),
// and logs each icon it is asked to draw as "tray_button:<glyph>|<badge>|<tone>" or
// "tray_menu:...". A button named in `click` reports a click; a menu named in `open` is open.
struct TrayBackend : MockBackend {
  int fit = -1;
  bool unicode = true;
  std::string click, open;
  std::string pick; // §5.24 a menu item whose label starts with it is clicked
  bool menu_item_action(const char *l) override {
    MockBackend::menu_item_action(l);
    return !pick.empty() && std::string(l).rfind(pick, 0) == 0;
  }
  std::vector<TrayIcon> asked; // what begin_tray was given
  bool fits = true;            // §5.23 what menus_fit says
  std::vector<std::string> titles;
  std::vector<TrayIcon> fit_tray; // what menus_fit was given
  int fit_asked = 0;
  static std::string spec(const TrayIcon &t) {
    return t.glyph + "|" + t.badge + "|" + std::to_string(t.tone);
  }
  std::string dump() const { // the log, for a failure's message
    std::string out;
    for (const std::string &s : log)
      out += s + "\n";
    return out;
  }
  bool unicode_glyphs() const override { return unicode; }
  int begin_tray(const std::vector<TrayIcon> &icons) override {
    asked = icons;
    rec("begin_tray:" + std::to_string(icons.size()));
    return fit < 0 ? static_cast<int>(icons.size()) : fit;
  }
  bool tray_button(const TrayIcon &t) override {
    rec("tray_button:" + spec(t));
    return t.glyph == click;
  }
  bool begin_tray_menu(const TrayIcon &t) override {
    rec("tray_menu:" + spec(t));
    return t.glyph == open;
  }
  void end_tray_menu() override { rec("end_tray_menu"); }
  void end_tray() override { rec("end_tray"); }
  bool menus_fit(const std::vector<std::string> &t, const std::vector<TrayIcon> &tray) override {
    titles = t;
    fit_tray = tray;
    ++fit_asked;
    return fits;
  }
};

TEST(AriadneRuntime, TrayIconsComeAfterTheMenusAndTheWindowsMenu) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("ui.demo.warns").value("3");
  Widget warn = tray_icon("warning", "(state-get \"warns\")");
  warn.tone = "warn";
  rt.set_root(
      group({menubar({menu("File", {menu_action("Quit", "quit")}), warn, tray_icon("Z", "0")}),
             window_with_id("Alpha", "a", true)}));
  rt.render();
  // The menus, the Windows menu, then the tray: a named icon's glyph, its badge from its
  // expression, its tone; a badge of "0" shows none.
  ASSERT_GE(log_index(mb, "begin_tray:2"), 0);
  EXPECT_LT(log_index(mb, "begin_menu:File"), log_index(mb, "begin_tray:2"));
  EXPECT_LT(log_index(mb, "begin_menu:Windows"), log_index(mb, "begin_tray:2"));
  EXPECT_TRUE(mb.saw("tray_button:\xE2\x9A\xA0|3|1")) << mb.dump();
  EXPECT_TRUE(mb.saw("tray_button:Z||0")) << mb.dump();
  EXPECT_LT(log_index(mb, "tray_button:\xE2\x9A\xA0|3|1"), log_index(mb, "tray_button:Z||0"));
  EXPECT_LT(log_index(mb, "tray_button:Z||0"), log_index(mb, "end_tray"));
  EXPECT_LT(log_index(mb, "end_tray"), log_index(mb, "end_menubar"));
  // Without the glyphs, a named icon draws its ASCII stand-in.
  mb.unicode = false;
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("tray_button:!|3|1")) << mb.dump();
}

TEST(AriadneRuntime, TrayButtonRunsItsOnAndATrayMenuOpensItsItems) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  int fired = 0;
  rt.on("mail.read", [&] { ++fired; });
  rt.set_root(group({menubar({tray_icon("M", "", "mail.read"),
                              tray_icon("J", "2", "", {menu_action("Show jobs", "jobs")})})}));
  mb.click = "M";
  rt.render();
  mb.click.clear();
  rt.drain();
  EXPECT_EQ(fired, 1);
  // A menu icon's items are emitted only while it is open.
  EXPECT_TRUE(mb.saw("tray_menu:J|2|0"));
  EXPECT_FALSE(mb.saw("menu_action:Show jobs"));
  mb.open = "J";
  mb.log.clear();
  rt.render();
  EXPECT_LT(log_index(mb, "tray_menu:J|2|0"), log_index(mb, "menu_action:Show jobs"));
  EXPECT_LT(log_index(mb, "menu_action:Show jobs"), log_index(mb, "end_tray_menu"));
}

TEST(AriadneRuntime, TrayIconsWithNoRoomGoInAnOverflowMenu) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  mb.fit = 1; // room for the last icon only
  rt.set_backend(&mb);
  Widget err = tray_icon("E", "2");
  err.tone = "error";
  err.tooltip = "Errors";
  rt.set_root(group({menubar({menu("File", {}), err, tray_icon("W", "3"), tray_icon("C")})}));
  mb.open = "\xC2\xBB";
  rt.render();
  // The overflow icon first: its badge sums the hidden badges, its tone is the strongest of
  // theirs, and its menu lists them in order, each with its badge and tooltip. Then the icon that
  // fits.
  EXPECT_TRUE(mb.saw("tray_menu:\xC2\xBB|5|2")) << mb.dump();
  EXPECT_LT(log_index(mb, "tray_menu:\xC2\xBB|5|2"), log_index(mb, "menu_action:E 2  Errors"));
  EXPECT_LT(log_index(mb, "menu_action:E 2  Errors"), log_index(mb, "menu_action:W 3"));
  EXPECT_LT(log_index(mb, "menu_action:W 3"), log_index(mb, "tray_button:C||0"));
  EXPECT_FALSE(mb.saw("tray_button:E|2|2"));
}

TEST(AriadneRuntime, ABackendWithoutATrayShowsEachIconAsAMenu) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb; // begin_tray's default: no tray
  rt.set_backend(&mb);
  rt.set_root(group({menubar({menu("File", {}), tray_icon("W", "3", "warns")})}));
  rt.render();
  EXPECT_TRUE(mb.saw("begin_menu:W 3"));
  EXPECT_LT(log_index(mb, "begin_menu:File"), log_index(mb, "begin_menu:W 3"));
}

namespace {
// 14:05 today, local time.
std::chrono::system_clock::time_point five_past_two() {
  const std::time_t now = std::time(nullptr);
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &now);
#else
  localtime_r(&now, &tm);
#endif
  tm.tm_hour = 14;
  tm.tm_min = 5;
  tm.tm_sec = 9;
  return std::chrono::system_clock::from_time_t(std::mktime(&tm));
}
} // namespace

TEST(AriadneRuntime, TheTrayClockFollowsTheHostAndTheUser) {
  {
    // Off unless the host turns it on (a snapshot's frames must not change with the time).
    cvc::app app;
    Runtime rt(app, "ui.demo");
    TrayBackend mb;
    rt.set_backend(&mb);
    rt.set_wall_clock(five_past_two);
    rt.set_root(group({menubar({menu("File", {}), tray_icon("W")})}));
    rt.render();
    EXPECT_FALSE(mb.saw_prefix("tray_button:14:05")) << mb.dump();
  }
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_wall_clock(five_past_two);
  // The host's default: the clock goes last, at the bar's right end, showing the local time.
  rt.set_clock(true);
  rt.set_root(group({menubar({menu("File", {}), tray_icon("W")})}));
  rt.render();
  ASSERT_TRUE(mb.saw("tray_button:14:05||0")) << mb.dump();
  EXPECT_LT(log_index(mb, "tray_button:W||0"), log_index(mb, "tray_button:14:05||0"));
  // The user's choice turns it off.
  cvc::state::instance(app)("ui.demo.ariadne.tray.clock").value("0");
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw("tray_button:14:05||0"));
}

// §5.23 the bar's menus, Windows menu included, fold into one menu under the "menu" icon when the
// backend finds they do not fit beside the tray, which stays where it was, at the bar's right end.
TEST(AriadneRuntime, TheMenusFoldIntoOneWhenTheyDoNotFitBesideTheTray) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({menubar({menu("File", {menu_action("Quit", "quit")}),
                              menu("View", {menu_action("Zoom", "zoom")}), tray_icon("warning")}),
                     window_with_id("Alpha", "a", true)}));
  rt.render();
  // It asked with the titles the bar shows, in order, and the whole tray.
  EXPECT_EQ(mb.titles, (std::vector<std::string>{"File", "View", "Windows"}));
  ASSERT_EQ(mb.fit_tray.size(), 1u);
  EXPECT_EQ(mb.fit_tray[0].glyph, "\xE2\x9A\xA0");
  EXPECT_FALSE(mb.saw("begin_menu:\xE2\x89\xA1")) << "they fit: the bar as it was";

  mb.fits = false;
  mb.log.clear();
  rt.render();
  const int burger = log_index(mb, "begin_menu:\xE2\x89\xA1");
  ASSERT_GE(burger, 0) << mb.dump();
  EXPECT_EQ(mb.times("begin_menu:\xE2\x89\xA1"), 1);
  EXPECT_LT(log_index(mb, "begin_menubar"), burger);
  EXPECT_LT(burger, log_index(mb, "begin_menu:File"));
  EXPECT_LT(log_index(mb, "begin_menu:View"), log_index(mb, "begin_menu:Windows"));
  EXPECT_TRUE(mb.saw("toggle:Alpha")) << mb.dump();
  // The tray after the folded menus, still in the bar.
  EXPECT_LT(log_index(mb, "toggle:Alpha"), log_index(mb, "begin_tray:1"));
  EXPECT_LT(log_index(mb, "end_tray"), log_index(mb, "end_menubar"));

  // Without the glyphs, the ASCII stand-in.
  mb.unicode = false;
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("begin_menu:=")) << mb.dump();
}

// §5.23 the document decides: `collapse: never` keeps the menus in the bar whatever the room (the
// backend is not asked), `always` folds them however much room there is. A menu of the bar titled
// as the Windows menu still takes its items when folded, and there is one of it.
TEST(AriadneRuntime, ADocumentSetsWhetherTheMenusFold) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  mb.fits = false;
  Widget bar = menubar({menu("File", {menu_action("Quit", "quit")}),
                        menu("Windows", {menu_action("Tile", "tile")})});
  bar.collapse = "never";
  rt.set_root(group({bar, window_with_id("Alpha", "a", true)}));
  rt.render();
  EXPECT_EQ(mb.fit_asked, 0);
  EXPECT_FALSE(mb.saw("begin_menu:\xE2\x89\xA1")) << mb.dump();
  EXPECT_TRUE(mb.saw("begin_menu:File"));

  bar.collapse = "always";
  mb.fits = true;
  rt.set_root(group({bar, window_with_id("Alpha", "a", true)}));
  mb.log.clear();
  rt.render();
  EXPECT_LT(log_index(mb, "begin_menu:\xE2\x89\xA1"), log_index(mb, "begin_menu:File"))
      << mb.dump();
  EXPECT_EQ(mb.times("begin_menu:Windows"), 1) << mb.dump();
  EXPECT_LT(log_index(mb, "begin_menu:Windows"), log_index(mb, "toggle:Alpha")) << mb.dump();
}

// §5.24 the feed is the app's own: two apps never share one. It mirrors its totals and entries
// into the state tree, counts an identical unread post as a repeat, and keeps the newest 100.
TEST(Notify, TheFeedIsEachAppsOwnAndMirrorsItself) {
  cvc::app a, b;
  cvc::notification n;
  n.text = "Meshing finished";
  n.source = "fe_lab";
  n.path = "ui.fe_lab";
  const std::uint64_t id = cvc::notify(a, n);
  EXPECT_GT(id, 0u);
  EXPECT_EQ(cvc::notify_status(a).count, 1u);
  EXPECT_EQ(cvc::notify_status(b).count, 0u) << "another app's feed";
  EXPECT_EQ(cvc::notify(a, n), id) << "the same, unread: a repeat";
  ASSERT_EQ(cvc::notifications(a).size(), 1u);
  EXPECT_EQ(cvc::notifications(a)[0].repeat, 2);
  cvc::notification w;
  w.text = "a broken expression";
  w.level = 1;
  w.path = "ui";
  cvc::notify(a, w);
  EXPECT_EQ(sval(a, "notify.unread"), "2");
  EXPECT_EQ(sval(a, "notify.worst"), "warn");
  EXPECT_EQ(sval(a, ("notify.items." + std::to_string(id) + ".source").c_str()), "fe_lab");
  EXPECT_TRUE(cvc::notify_read(a, id));
  EXPECT_EQ(sval(a, "notify.unread"), "1");
  EXPECT_EQ(cvc::notify(a, n), id + 2) << "read: a new entry, not a repeat";
  // The entries under a path go together (a document that restarts); ui.fe_lab is under ui.
  EXPECT_EQ(cvc::notify_clear_under(a, "ui.fe_lab"), 2u);
  EXPECT_EQ(cvc::notify_status(a).count, 1u);
  EXPECT_TRUE(cvc::state::instance(a)("notify.items").childNames().size() == 1u);
  for (int i = 0; i < 150; ++i) {
    cvc::notification k;
    k.text = "job " + std::to_string(i);
    cvc::notify(a, k);
  }
  const auto all = cvc::notifications(a);
  ASSERT_EQ(all.size(), cvc::notify_capacity);
  EXPECT_EQ(all.back().text, "job 149");
  EXPECT_EQ(all.front().text, "job 50") << "the oldest went first";
  cvc::notify_clear_all(a);
  EXPECT_EQ(sval(a, "notify.count"), "0");
  EXPECT_EQ(sval(a, "notify.worst"), "");
}

// §5.24 the bell: in the tray while the feed has entries, before the clock; its badge the unread
// count, its tone the worst unread level. Its menu lists the newest entries, named by the document
// that posted them, then Mark all read, Clear all and Show all..., which opens a window.
TEST(AriadneRuntime, TheBellShowsTheFeedInTheTray) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_wall_clock(five_past_two);
  rt.set_clock(true);
  rt.set_root(group({menubar({menu("File", {})})}));
  rt.render();
  EXPECT_FALSE(mb.saw_prefix("tray_menu:\xF0\x9F\x94\x94")) << "an empty feed: no bell";
  cvc::notification n;
  n.text = "Meshing finished";
  cvc::notify(app, n);
  n.text = "the mesh has holes";
  n.level = 2;
  n.path = "ui.demo";
  cvc::notify(app, n);
  mb.open = "\xF0\x9F\x94\x94";
  mb.log.clear();
  rt.render();
  ASSERT_TRUE(mb.saw("tray_menu:\xF0\x9F\x94\x94|2|2")) << mb.dump();
  ASSERT_FALSE(mb.asked.empty());
  EXPECT_EQ(mb.asked[0].icon, "bell");
  EXPECT_LT(log_index(mb, "tray_menu:\xF0\x9F\x94\x94|2|2"), log_index(mb, "tray_button:14:05||0"))
      << "the clock stays rightmost";
  // The newest first, then the bell's own items. (An entry's time is when it was posted, by the
  // system clock, not the pinned one.)
  const auto first_with = [&](const std::string &p) {
    for (std::size_t i = 0; i < mb.log.size(); ++i)
      if (mb.log[i].rfind(p, 0) == 0)
        return static_cast<int>(i);
    return -1;
  };
  const int holes = first_with("menu_action:\xE2\x80\xA2 \xE2\x9C\x96 the mesh has holes  ");
  ASSERT_GE(holes, 0) << mb.dump();
  EXPECT_LT(holes, first_with("menu_action:\xE2\x80\xA2 Meshing finished  ")) << mb.dump();
  EXPECT_TRUE(mb.saw("menu_action:Mark all read"));
  EXPECT_TRUE(mb.saw("menu_action:Clear all"));
  // Mark all read: no badge, the bell stays.
  mb.pick = "Mark all read";
  rt.render();
  rt.drain();
  mb.pick.clear();
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("tray_menu:\xF0\x9F\x94\x94||0")) << mb.dump();
  // Show all... opens the Notifications window.
  mb.pick = "Show all...";
  rt.render();
  rt.drain();
  mb.pick.clear();
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("begin_window:Notifications(closable)")) << mb.dump();
  EXPECT_TRUE(mb.saw_prefix("text_line:  Meshing finished")) << mb.dump();
  // Clear all: the feed is empty, and the bell goes.
  mb.pick = "Clear all";
  rt.render();
  rt.drain();
  mb.pick.clear();
  mb.log.clear();
  rt.render();
  EXPECT_EQ(cvc::notify_status(app).count, 0u);
  EXPECT_FALSE(mb.saw_prefix("tray_menu:\xF0\x9F\x94\x94")) << mb.dump();
}

// §5.24 (notify TEXT [LEVEL [ON]]) posts from the program's document: a loaded one's entries are
// named by its mount, the outer document's by no one. A click on one runs its ON in that scope.
// A warning goes to the feed from where it was raised.
TEST(AriadneRuntime, ProgramsAndWarningsPostToTheFeedFromTheirDocument) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  Widget fe =
      group({button("Go", "(notify \"meshed\" \"warn\" \"(state-set \\\"opened\\\" 1)\")")});
  fe.scope = "fe_lab";
  rt.set_root(group({menubar({menu("File", {})}), button("Go", "(notify \"hello\")"), fe}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;
  ASSERT_TRUE(pump_until(rt, [&] { return cvc::notify_status(app).count >= 2; }));
  std::vector<cvc::notification_entry> all = cvc::notifications(app);
  ASSERT_EQ(all.size(), 2u);
  const auto meshed =
      std::find_if(all.begin(), all.end(), [](auto &e) { return e.text == "meshed"; });
  const auto hello =
      std::find_if(all.begin(), all.end(), [](auto &e) { return e.text == "hello"; });
  ASSERT_NE(meshed, all.end());
  ASSERT_NE(hello, all.end());
  EXPECT_EQ(meshed->source, "fe_lab");
  EXPECT_EQ(meshed->level, 1);
  EXPECT_EQ(hello->source, "");
  // A click on the entry: read, and its program runs in fe_lab's scope.
  mb.open = "\xF0\x9F\x94\x94";
  mb.pick = "\xE2\x80\xA2 \xE2\x9A\xA0 fe_lab: meshed";
  rt.render();
  rt.drain();
  mb.pick.clear();
  ASSERT_TRUE(pump_until(rt, [&] { return !sval(app, "ui.demo.fe_lab.opened").empty(); }));
  EXPECT_EQ(sval(app, "ui.demo.fe_lab.opened"), "1");
  for (const auto &e : cvc::notifications(app))
    if (e.text == "meshed")
      EXPECT_TRUE(e.read);
  // A broken expression's warning, raised in fe_lab: in the feed, named by it.
  Widget bad = group({text("x")});
  bad.children[0].visible_when = "(> (int"; // unbalanced: a parse error, warned once
  bad.scope = "fe_lab";
  rt.set_root(group({menubar({menu("File", {})}), bad}));
  rt.render();
  bool warned = false;
  mb.log.clear();
  for (const auto &e : cvc::notifications(app))
    if (e.level == 1 && e.path == "ui.demo.fe_lab") {
      warned = true;
      mb.log.clear();
      rt.render();
      EXPECT_TRUE(mb.saw_prefix("menu_action:\xE2\x80\xA2 \xE2\x9A\xA0 fe_lab: ")) << mb.dump();
    }
  EXPECT_TRUE(warned);
}

// §5.24 `notifications: false` keeps the bell out of the tray whatever the feed holds; `- bell`
// places it among the tray's icons.
// §5.28 a notification's context menu copies its whole message: the core hands the backend the
// entry's text (next_item_copy) before the bell's one-line entry and the Notifications window's.
TEST(AriadneRuntime, ANotificationsEntryCopiesItsWholeMessage) {
  struct CopyBackend : TrayBackend {
    void next_item_copy(const std::string &t) override { rec("copy:" + t); }
  };
  cvc::app app;
  Runtime rt(app, "ui.demo");
  CopyBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({menubar({menu("File", {})})}));
  cvc::notification n;
  n.text = "build failed\nstep 3: link error";
  cvc::notify(app, n);
  mb.open = "\xF0\x9F\x94\x94";
  rt.render();
  const auto at = [&](const std::string &prefix) {
    for (std::size_t i = 0; i < mb.log.size(); ++i)
      if (mb.log[i].rfind(prefix, 0) == 0)
        return static_cast<int>(i);
    return -1;
  };
  const int copy = at("copy:" + n.text), entry = at("menu_action:\xE2\x80\xA2 build failed  ");
  ASSERT_GE(copy, 0) << mb.dump();
  EXPECT_EQ(copy + 1, entry) << "just before the entry\n" << mb.dump();
  EXPECT_LT(at("copy:"), at("menu_action:Mark all read")) << "the bell's own items copy nothing";
  EXPECT_EQ(at("copy:"), copy) << "one entry, one copy";
  // The Notifications window: the same, before the entry's line.
  mb.open.clear();
  cvc::state::instance(app)("ui.demo.tree._notifications.open").value("1");
  mb.log.clear();
  rt.render();
  const int wcopy = at("copy:" + n.text), line = at("text_line:\xE2\x80\xA2 build failed  ");
  ASSERT_GE(wcopy, 0) << mb.dump();
  EXPECT_EQ(wcopy + 1, line) << mb.dump();
}

TEST(AriadneRuntime, ADocumentPlacesOrTurnsOffTheBell) {
  {
    cvc::app app;
    Runtime rt(app, "ui.demo");
    TrayBackend mb;
    rt.set_backend(&mb);
    cvc::notification n;
    n.text = "x";
    cvc::notify(app, n);
    rt.set_root(group({menubar({tray_bell(), tray_icon("W")})}));
    rt.render();
    EXPECT_LT(log_index(mb, "tray_menu:\xF0\x9F\x94\x94|1|0"), log_index(mb, "tray_button:W||0"))
        << mb.dump();
    EXPECT_EQ(mb.times("tray_menu:\xF0\x9F\x94\x94|1|0"), 1);
  }
  {
    cvc::app app;
    Runtime rt(app, "ui.demo");
    TrayBackend mb;
    rt.set_backend(&mb);
    cvc::notification n;
    n.text = "x";
    cvc::notify(app, n);
    rt.set_root(group({menubar({tray_icon("W")}), tray_bell(false)}));
    rt.render();
    EXPECT_FALSE(mb.saw_prefix("tray_menu:\xF0\x9F\x94\x94")) << mb.dump();
  }
  // An empty feed: no bell, unless the document says `notifications: always`.
  {
    cvc::app app;
    Runtime rt(app, "ui.demo");
    TrayBackend mb;
    rt.set_backend(&mb);
    rt.set_root(group({menubar({tray_icon("W")}), tray_bell(true)}));
    rt.render();
    EXPECT_FALSE(mb.saw_prefix("tray_menu:\xF0\x9F\x94\x94")) << mb.dump();
  }
  {
    cvc::app app;
    Runtime rt(app, "ui.demo");
    TrayBackend mb;
    rt.set_backend(&mb);
    Widget always = tray_bell(true);
    always.bell_always = true;
    rt.set_root(group({menubar({tray_icon("W")}), always}));
    rt.render();
    EXPECT_TRUE(mb.saw("tray_menu:\xF0\x9F\x94\x94||0")) << "shown, no badge\n" << mb.dump();
  }
}

// §5.22 a tray icon's icon: (an expression here, giving a host-published picture's name) reaches
// the backend as the icon's picture; with none it has none.
TEST(AriadneRuntime, ATrayIconsPictureReachesTheBackend) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("ui.demo.me.pic").value("host-avatar");
  Widget you = tray_icon("user");
  you.button_icon = "(state-get \"me.pic\")";
  rt.set_root(group({menubar({tray_icon("W"), you})}));
  rt.render();
  ASSERT_EQ(mb.asked.size(), 2u) << mb.dump();
  EXPECT_TRUE(mb.asked[0].picture.empty());
  EXPECT_EQ(mb.asked[1].picture, "host-avatar");
}

// §5.25 a loaded document with its own menubar, as the loader makes it: a mount (scope, the
// document's name, its init:) around the fragment, whose bar has a menu and a tray icon.
Widget fe_lab_mount() {
  Widget frag =
      group({menubar({menu("Mesh", {menu_action("Remesh", "(state-set \"remeshed\" \"1\")")}),
                      tray_icon("J", "(state-get \"jobs\")")}),
             window_with_id("FE", "fe", true)});
  Widget m = group({frag});
  m.scope = "includes.fe_lab";
  m.app_name = "FE Lab";
  m.init_script = "(state-set \"seeded\" \"1\")";
  return m;
}

// §5.25 the outer document owns the bar. A loaded document's menubar is not drawn where it is: it
// is one menu of the outer bar, under the document's name, after the outer document's menus and
// before Windows, holding its menus as submenus, then Restart and Quit. Its tray icons join the
// outer tray, worked out in its scope, and its items run there. Windows lists it under
// Applications.
TEST(AriadneRuntime, ALoadedDocumentsMenubarIsOneMenuOfTheOuterBar) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("ui.demo.includes.fe_lab.jobs").value("4");
  rt.set_root(group({menubar({menu("File", {})}), fe_lab_mount()}));
  rt.render();
  EXPECT_EQ(mb.times("begin_menubar"), 1) << "one bar\n" << mb.dump();
  const int file = log_index(mb, "begin_menu:File");
  const int app_menu = log_index(mb, "begin_menu:FE Lab");
  ASSERT_GE(app_menu, 0) << mb.dump();
  EXPECT_LT(file, app_menu);
  EXPECT_LT(app_menu, log_index(mb, "begin_menu:Mesh"));
  EXPECT_LT(log_index(mb, "menu_action:Remesh"), log_index(mb, "menu_action:Restart FE Lab"));
  EXPECT_LT(log_index(mb, "menu_action:Restart FE Lab"), log_index(mb, "menu_action:Quit FE Lab"));
  EXPECT_LT(log_index(mb, "menu_action:Quit FE Lab"), log_index(mb, "begin_menu:Windows"));
  EXPECT_TRUE(mb.saw("text_line:Applications")) << mb.dump();
  EXPECT_TRUE(mb.toggle_shown["FE Lab"]) << "ticked: running";
  EXPECT_TRUE(mb.saw("tray_button:J|4|0")) << "its badge read in its scope\n" << mb.dump();
  // Its item runs in its scope.
  mb.pick = "Remesh";
  rt.render();
  rt.drain();
  mb.pick.clear();
  ASSERT_TRUE(
      pump_until(rt, [&] { return !sval(app, "ui.demo.includes.fe_lab.remeshed").empty(); }));
  EXPECT_TRUE(sval(app, "ui.demo.remeshed").empty());
}

// §5.25 Quit takes the loaded document away (its window, its menu, its icons) and keeps its state;
// ticking it under Windows > Applications brings it back as it was. Restart drops its state and
// starts it again: its init: runs anew.
TEST(AriadneRuntime, QuitKeepsALoadedDocumentsStateAndRestartResetsIt) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({menubar({menu("File", {})}), fe_lab_mount()}));
  rt.render();
  rt.drain();
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "ui.demo.includes.fe_lab.seeded") == "1"; }));
  cvc::state::instance(app)("ui.demo.includes.fe_lab.work").value("kept");
  EXPECT_TRUE(mb.saw("begin_window:FE(closable)")) << mb.dump();

  mb.pick = "Quit FE Lab";
  rt.render();
  rt.drain();
  mb.pick.clear();
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw("begin_window:FE(closable)")) << mb.dump();
  EXPECT_FALSE(mb.saw("begin_menu:FE Lab")) << mb.dump();
  EXPECT_FALSE(mb.saw("toggle:FE")) << "its window is not listed while it is quit";
  EXPECT_FALSE(mb.toggle_shown["FE Lab"]) << "unticked: quit";
  EXPECT_EQ(sval(app, "ui.demo.includes.fe_lab.work"), "kept");

  mb.click_toggle = "FE Lab"; // Windows > Applications > FE Lab
  rt.render();
  rt.drain();
  mb.click_toggle.clear();
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("begin_window:FE(closable)")) << mb.dump();
  EXPECT_TRUE(mb.saw("begin_menu:FE Lab"));
  EXPECT_EQ(sval(app, "ui.demo.includes.fe_lab.work"), "kept");

  mb.pick = "Restart FE Lab";
  rt.render();
  rt.drain();
  mb.pick.clear();
  rt.render();
  rt.drain();
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "ui.demo.includes.fe_lab.seeded") == "1"; }));
  EXPECT_TRUE(sval(app, "ui.demo.includes.fe_lab.work").empty()) << "its state went";
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("begin_window:FE(closable)")) << mb.dump();
}

// §5.25 Quit stops the children the application's programs spawned as well as its actions and its
// tick: an action that has ended leaves its spawned child running in the application's scope, and
// that child used to run on until the mount was closed (the SH17 design's survey, 2026-11-30).
TEST(AriadneRuntime, QuitStopsTheChildrenItsProgramsSpawned) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  Widget frag = group({menubar({menu("Mesh", {menu_action("Spawn", R"S((begin
                                    (spawn "(while t (sleep 0.01))")
                                    (state-set "spawned" "1")))S")})}),
                       window_with_id("FE", "fe", true)});
  Widget m = group({frag});
  m.scope = "includes.fe_lab";
  m.app_name = "FE Lab";
  rt.set_root(group({menubar({menu("File", {})}), m}));
  const auto live = [&] {
    int n = 0;
    for (const auto &p : app.exec_scheduler().list_processes())
      n += !cvc::state_exec::is_finished(p.status) &&
                   (p.scope == "includes.fe_lab" || p.scope.rfind("includes.fe_lab.", 0) == 0)
               ? 1
               : 0;
    return n;
  };
  rt.render();
  rt.drain();
  mb.pick = "Spawn";
  rt.render();
  rt.drain();
  mb.pick.clear();
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "ui.demo.includes.fe_lab.spawned") == "1"; }));
  ASSERT_TRUE(pump_until(rt, [&] { return live() == 1; })) << "the action ended; its child runs";
  mb.pick = "Quit FE Lab";
  rt.render();
  rt.drain();
  mb.pick.clear();
  EXPECT_TRUE(pump_until(rt, [&] { return live() == 0; })) << "Quit stopped the spawned child";
}

// A child an action spawns has the action's caps (developer guide §7, "A child's caps"): a loop
// that never ends, counting in the tree, stops at its own 5000th step, as the action would. It
// once ran on uncapped, so a document's program left an action's bounds by spawning.
TEST(AriadneRuntime, AnActionsChildHasTheActionsCaps) {
  namespace se = cvc::state_exec;
  cvc::app app;
  Runtime rt(app, "ui.doc");
  MockBackend be;
  rt.set_backend(&be);
  rt.set_root(group({text("caps")}));
  rt.render();
  rt.drain();
  std::string how = "not run";
  rt.run_program("(state-set \"kid\" (str (spawn \"(begin (set i 0) (while t (begin (set i (+ i "
                 "1)) (state-set \\\"i\\\" i))))\" \"kid\")))",
                 [&](const std::string &h) { how = h; });
  ASSERT_TRUE(pump_until(rt, [&] { return how != "not run"; }));
  ASSERT_EQ(how, "");
  const int kid = std::stoi(sval(app, "ui.doc.kid"));
  se::async_scheduler &sched = app.exec_scheduler();
  std::string ended_by;
  EXPECT_TRUE(pump_until(rt, [&] {
    const std::optional<se::process_info> i = sched.get_process_info(kid);
    if (i && i->exit_error)
      ended_by = *i->exit_error;
    return !i || se::is_finished(i->status); // reaped once it ends
  })) << "the child ran on: it had no caps";
  if (!ended_by.empty()) // the step cap, or on a slow machine the 0.1 s one
    EXPECT_TRUE(ended_by == "max_steps_exceeded" || ended_by == "time_limit_exceeded") << ended_by;
  const std::string counted = sval(app, "ui.doc.i");
  ASSERT_FALSE(counted.empty());
  EXPECT_LT(std::stoi(counted), 5000) << "each round takes several steps";
}

// §5.25 Quit in an isolated document (S1b): the application's actions run in the document's
// group, so Quit kills them there (quit_app, on current_sched()), not on group 0, and the sweep
// reaps them.
TEST(AriadneIsolatedDocs, QuitKillsALoadedDocumentsActionsInItsGroup) {
  cvc::app app;
  isolate_documents(app, 2);
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, /*strict=*/true, /*quiet=*/true);
  Widget frag = group({menubar({menu("Mesh", {menu_action("Remesh", R"S((begin
                                    (state-set "remeshed" "started") (sleep 600)
                                    (state-set "remeshed" "done")))S")})}),
                       window_with_id("FE", "fe", true)});
  Widget m = group({frag});
  m.scope = "includes.fe_lab";
  m.app_name = "FE Lab";
  rt.set_root(group({menubar({menu("File", {})}), m}));
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  const auto frames_until = [&](auto pred) {
    for (int frame = 0; frame < 200 && !pred(); ++frame) {
      rt.render();
      isolated_frame(app, rt);
    }
    return pred();
  };
  mb.pick = "Remesh";
  rt.render();
  isolated_frame(app, rt);
  mb.pick.clear();
  ASSERT_TRUE(frames_until(
      [&] { return isolated_value(app, "ui.demo.includes.fe_lab.remeshed") == "started"; }));
  cvc::state_exec::async_scheduler &sched = rt.isolated_group()->sched();
  EXPECT_EQ(sched.process_count(), 1) << "the Remesh action, asleep";
  mb.pick = "Quit FE Lab";
  rt.render();
  isolated_frame(app, rt);
  mb.pick.clear();
  EXPECT_TRUE(frames_until([&] { return sched.process_count() == 0; }))
      << "Quit killed the action in the document's group";
  EXPECT_EQ(isolated_value(app, "ui.demo.includes.fe_lab.remeshed"), "started");
}

// §5.25 a document with no menubar of its own still shows its loaded documents' menus: in the bar
// it gets for its Windows menu, with their tray icons but no clock or bell of its own.
// §5.25 two mounts of one document: each menu is told apart by its mount id.
TEST(AriadneRuntime, TwoMountsOfOneDocumentAreToldApart) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  Widget a = fe_lab_mount();
  Widget b = fe_lab_mount();
  b.scope = "includes.fe_lab_2";
  rt.set_root(group({menubar({menu("File", {})}), a, b}));
  rt.render();
  EXPECT_TRUE(mb.saw("begin_menu:FE Lab (fe_lab)")) << mb.dump();
  EXPECT_TRUE(mb.saw("begin_menu:FE Lab (fe_lab_2)")) << mb.dump();
}

// §5.25 a repeated loaded document is an application per instance, "<name> <n>", each in its
// instance's scope; its bar is not drawn where it is. Quit takes one instance away.
TEST(AriadneRuntime, ARepeatedLoadedDocumentIsAnApplicationPerInstance) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  Widget m = fe_lab_mount();
  m.repeat = "(int 2)";
  m.scope = "includes.cam";
  m.app_name = "Camera";
  cvc::state::instance(app)("ui.demo.includes.cam.1.jobs").value("7");
  rt.set_root(group({menubar({menu("File", {})}), m}));
  rt.render();
  EXPECT_EQ(mb.times("begin_menubar"), 1) << mb.dump();
  EXPECT_LT(log_index(mb, "begin_menu:Camera 1"), log_index(mb, "begin_menu:Camera 2"))
      << mb.dump();
  EXPECT_EQ(mb.times("begin_menu:Mesh"), 2);
  EXPECT_TRUE(mb.saw("tray_button:J|7|0")) << "instance 2's badge, read in its scope\n"
                                           << mb.dump();
  mb.pick = "Remesh"; // both instances' items carry the label: the first one's is picked
  rt.render();
  rt.drain();
  mb.pick.clear();
  ASSERT_TRUE(
      pump_until(rt, [&] { return !sval(app, "ui.demo.includes.cam.0.remeshed").empty(); }));
  mb.pick = "Quit Camera 2";
  rt.render();
  rt.drain();
  mb.pick.clear();
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("begin_menu:Camera 1")) << mb.dump();
  EXPECT_FALSE(mb.saw("begin_menu:Camera 2")) << mb.dump();
  EXPECT_EQ(mb.times("begin_window:FE(closable)"), 1) << "instance 2's window went";
  EXPECT_FALSE(mb.toggle_shown["Camera 2"]);
}

// §5.25, transfix/libcvc#1683's comment: a repeated mount's windows are in the Windows menu, each
// under its instance's application name (ARIADNE_SHELL.md 4.9, SH19: a group per application), so
// one behind a maximized window can be brought back (nicotina's client per site, mounted by
// sublevels' hub). Picking one opens it and raises it in its instance's scope; a quit instance's
// windows are not listed.
TEST(AriadneRuntime, WindowsMenuListsARepeatedMountsWindowsPerInstance) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  Widget m = fe_lab_mount();
  m.repeat = "(int 2)";
  m.scope = "includes.cam";
  m.app_name = "Camera";
  rt.set_root(group({menubar({menu("File", {})}), m}));
  rt.render();
  const int windows = log_index(mb, "begin_menu:Windows");
  ASSERT_GE(windows, 0) << mb.dump();
  const auto after = [&](const std::string &s, int from) {
    for (int i = from + 1; i < static_cast<int>(mb.log.size()); ++i)
      if (mb.log[i] == s)
        return i;
    return -1;
  };
  const int one = after("menu_action:Camera 1", windows), two = after("menu_action:Camera 2", one);
  ASSERT_GT(one, windows) << "its group's name\n" << mb.dump();
  ASSERT_GT(two, one) << mb.dump();
  EXPECT_GT(after("toggle:FE", one), one);
  EXPECT_GT(after("toggle:FE", two), two) << mb.dump();
  EXPECT_FALSE(mb.saw("toggle:Camera 1: FE")) << "no name before it: its group says whose it is";
  cvc::state &st = cvc::state::instance(app);
  st("ui.demo.includes.cam.1.tree.fe.open").value(std::string("0"));
  mb.click_toggle = "FE";
  mb.click_toggle_skip = 1; // Camera 2's
  mb.log.clear();
  rt.render();
  mb.click_toggle.clear();
  EXPECT_EQ(sval(app, "ui.demo.includes.cam.1.tree.fe.open"), "1");
  EXPECT_EQ(sval(app, "ui.demo.includes.cam.0.tree.fe.raise"), "") << "only the one picked";
  mb.pick = "Quit Camera 2";
  rt.render();
  rt.drain();
  mb.pick.clear();
  mb.log.clear();
  rt.render();
  EXPECT_EQ(mb.times("toggle:FE"), 1) << mb.dump();
  EXPECT_FALSE(mb.saw("menu_action:Camera 2")) << "a quit instance's windows go with it\n"
                                               << mb.dump();
}

// §5.9 the Windows menu lists each window by the title its title bar shows: its bind:'s (a state
// path, or an expression, read in the window's scope), else its label. nicotina's sign-in window
// is labelled "Sign in to TX.WTF" and bound to the site it is for; its title bar names the site,
// and so does the menu, in the document's own tree and per instance of a repeated mount.
TEST(AriadneRuntime, WindowsMenuListsEachWindowByItsTitleBarsTitle) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  cvc::state &st = cvc::state::instance(app);
  st("ui.demo.app.signin_title").value(std::string("Sign in to noc (noc.example)"));
  st("ui.demo.status").value(std::string("up"));
  Widget signin = window_with_id("Sign in to TX.WTF", "signin", true);
  signin.bind = "app.signin_title";
  Widget status = window_with_id("Status", "status", true);
  status.bind = "(string.join (list \"Status:\" (state-get \"status\")) \" \")";
  Widget unset = window_with_id("Plain", "plain", true);
  unset.bind = "app.no_title"; // nothing there: its label
  Widget site = window_with_id("TX.WTF", "app", true);
  site.bind = "title"; // each instance's own
  Widget sites = group({site});
  sites.repeat = "(int 2)";
  sites.scope = "includes.site";
  sites.app_name = "Site";
  st("ui.demo.includes.site.0.title").value(std::string("ann.example"));
  rt.set_root(group({menubar({menu("File", {})}), signin, status, unset, sites}));
  rt.render();
  ASSERT_GE(log_index(mb, "begin_menu:Windows"), 0) << mb.dump();
  EXPECT_TRUE(mb.saw("toggle:Sign in to noc (noc.example)")) << mb.dump();
  EXPECT_FALSE(mb.saw("toggle:Sign in to TX.WTF")) << mb.dump();
  EXPECT_TRUE(mb.saw("toggle:Status: up")) << mb.dump();
  EXPECT_TRUE(mb.saw("toggle:Plain")) << mb.dump();
  EXPECT_TRUE(mb.saw("toggle:ann.example")) << "instance 0's, in its scope\n" << mb.dump();
  EXPECT_TRUE(mb.saw("toggle:TX.WTF")) << "instance 1 has none: its label\n" << mb.dump();
  // It follows the title, as the title bar does.
  st("ui.demo.app.signin_title").value(std::string("Sign in to other.example"));
  st("ui.demo.includes.site.1.title").value(std::string("cy.example"));
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("toggle:Sign in to other.example")) << mb.dump();
  EXPECT_TRUE(mb.saw("toggle:cy.example")) << mb.dump();
  EXPECT_FALSE(mb.saw("toggle:TX.WTF")) << mb.dump();
  // Picked by its title, it opens the window it names.
  st("ui.demo.tree.signin.open").value(std::string("0"));
  mb.click_toggle = "Sign in to other.example";
  mb.log.clear();
  rt.render();
  mb.click_toggle.clear();
  EXPECT_EQ(sval(app, "ui.demo.tree.signin.open"), "1");
  for (const cvc::notification_entry &e : cvc::notifications(app))
    ADD_FAILURE() << "nothing warns: " << e.text;
}

// §5.25 a mount's name: names its application, worked out each frame in the loader's scope: one
// instance each with {i} filled in, and a name given twice told apart by a number. An instance
// with no name keeps "<name> N".
TEST(AriadneRuntime, AMountsNameNamesEachInstancesApplication) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  Widget m = fe_lab_mount();
  m.repeat = "(int 3)";
  m.scope = "includes.cam";
  m.app_name = "Camera";
  m.app_name_bind = "slots.{i}.name";
  cvc::state &st = cvc::state::instance(app);
  st("ui.demo.slots.0.name").value(std::string("tx.wtf"));
  st("ui.demo.slots.1.name").value(std::string("tx.wtf"));
  rt.set_root(group({menubar({menu("File", {})}), m}));
  rt.render();
  EXPECT_LT(log_index(mb, "begin_menu:tx.wtf"), log_index(mb, "begin_menu:tx.wtf 2")) << mb.dump();
  EXPECT_TRUE(mb.saw("begin_menu:Camera 3")) << "no name: its number\n" << mb.dump();
  st("ui.demo.slots.0.name").value(std::string("ncviz.com"));
  mb.log.clear();
  rt.render();
  EXPECT_LT(log_index(mb, "begin_menu:ncviz.com"), log_index(mb, "begin_menu:tx.wtf")) << mb.dump();
  EXPECT_FALSE(mb.saw("begin_menu:tx.wtf 2")) << "a name once is told apart by nothing";
  mb.pick = "Quit tx.wtf";
  rt.render();
  rt.drain();
  mb.pick.clear();
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("begin_menu:ncviz.com")) << mb.dump();
  EXPECT_FALSE(mb.saw("begin_menu:tx.wtf")) << "the second instance quit by its name";
  EXPECT_EQ(mb.times("begin_window:FE(closable)"), 2) << "the first's and the third's windows";

  // A mount that isn't repeated takes its name: the same way, as an expression too.
  cvc::app app2;
  Runtime rt2(app2, "ui.demo");
  TrayBackend mb2;
  rt2.set_backend(&mb2);
  Widget one = fe_lab_mount();
  one.app_name_bind = "(string.join (list \"Lab\" (state-get \"lab.n\")) \" \")";
  cvc::state::instance(app2)("ui.demo.lab.n").value(std::string("7"));
  rt2.set_root(group({menubar({menu("File", {})}), one}));
  rt2.render();
  EXPECT_TRUE(mb2.saw("begin_menu:Lab 7")) << mb2.dump();
}

// ARIADNE_SHELL.md 4.9 (SH19) the menus open around the log's entry `at`, outermost first.
std::vector<std::string> menus_around(const TrayBackend &mb, int at) {
  std::vector<std::string> open;
  for (int i = 0; i < at && i < static_cast<int>(mb.log.size()); ++i) {
    const std::string &s = mb.log[i];
    if (s.rfind("begin_menu:", 0) == 0)
      open.push_back(s.substr(11));
    else if (s == "end_menu" && !open.empty())
      open.pop_back();
  }
  return open;
}

// A loaded document named `name` at `scope` with a bar of `bar`'s entries, and `inner` inside it.
Widget app_mount(const std::string &name, const std::string &scope, std::vector<Widget> bar,
                 std::vector<Widget> inner = {}) {
  std::vector<Widget> kids{menubar(std::move(bar))};
  for (Widget &w : inner)
    kids.push_back(std::move(w));
  Widget m = group({group(std::move(kids))});
  m.scope = scope;
  m.app_name = name;
  return m;
}

// ARIADNE_SHELL.md 4.9 (SH19) an application inside another is drawn in its parent's menu, after
// the parent's own entries and before its commands, never as a title of the bar; a repeated mount's
// instances are its parent's too. The bar keeps one title per top-level application.
TEST(AriadneRuntime, SH19_ANestedApplicationIsDrawnInItsParentsMenu) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  Widget site = app_mount("Site", "includes.site", {menu("Feed", {menu_action("Home", "home")})});
  site.repeat = "(int 2)";
  rt.set_root(group(
      {menubar({menu("File", {})}),
       app_mount("Lab", "includes.lab", {menu("Mesh", {menu_action("Remesh", "remesh")})},
                 {app_mount("Tools", "includes.tools", {menu("Do", {menu_action("Run", "run")})}),
                  site})}));
  rt.render();
  const int tools = log_index(mb, "begin_menu:Tools");
  ASSERT_GE(tools, 0) << mb.dump();
  EXPECT_EQ(menus_around(mb, tools), std::vector<std::string>{"Lab"}) << mb.dump();
  EXPECT_EQ(menus_around(mb, log_index(mb, "menu_action:Run")),
            (std::vector<std::string>{"Lab", "Tools", "Do"}));
  EXPECT_EQ(menus_around(mb, log_index(mb, "begin_menu:Site 2")), std::vector<std::string>{"Lab"})
      << mb.dump();
  EXPECT_LT(log_index(mb, "menu_action:Remesh"), tools) << "its own entries first";
  EXPECT_LT(log_index(mb, "begin_menu:Site 2"), log_index(mb, "menu_action:Quit Lab"))
      << "its commands last";
  EXPECT_EQ(menus_around(mb, log_index(mb, "menu_action:Quit Tools")),
            (std::vector<std::string>{"Lab", "Tools"}));
  EXPECT_EQ(menus_around(mb, log_index(mb, "begin_menu:Windows")), std::vector<std::string>{});
  // Its commands start with Bring to front, under a separator.
  const int front = log_index(mb, "menu_action:Bring to front");
  ASSERT_GT(front, 0);
  EXPECT_EQ(mb.log[front - 1], "separator") << mb.dump();
  // Windows > Applications names a nested one by its path.
  EXPECT_TRUE(mb.toggle_shown.count("Lab \xE2\x80\xBA Tools")) << mb.dump();
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.lab_tools.parent"), "lab");
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.lab.parent"), "");
  // Quit the parent and its nested applications go with it.
  mb.pick = "Quit Lab";
  rt.render();
  rt.drain();
  mb.pick.clear();
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw("begin_menu:Lab")) << mb.dump();
  EXPECT_FALSE(mb.saw("begin_menu:Tools")) << mb.dump();
}

// ARIADNE_SHELL.md 4.9 (SH19) names are unique among siblings only: two applications of one name
// under different parents keep it; under one parent they are told apart.
TEST(AriadneRuntime, SH19_ApplicationNamesAreUniqueAmongSiblings) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  const auto site = [](const std::string &scope) {
    return app_mount("tx.wtf", scope, {menu("Feed", {menu_action("Home", "home")})});
  };
  rt.set_root(group(
      {menubar({menu("File", {})}),
       app_mount("A", "includes.a", {menu("M", {})}, {site("includes.s")}),
       app_mount("B", "includes.b", {menu("M", {})}, {site("includes.s"), site("includes.t")})}));
  rt.render();
  // Alone under A it keeps its name; two under B are told apart by their mount ids (§5.25).
  EXPECT_EQ(mb.times("begin_menu:tx.wtf"), 1) << mb.dump();
  EXPECT_EQ(menus_around(mb, log_index(mb, "begin_menu:tx.wtf")), std::vector<std::string>{"A"});
  EXPECT_EQ(menus_around(mb, log_index(mb, "begin_menu:tx.wtf (t)")),
            std::vector<std::string>{"B"});
  EXPECT_TRUE(mb.saw("begin_menu:tx.wtf (s)")) << mb.dump();
  EXPECT_TRUE(mb.toggle_shown.count("A \xE2\x80\xBA tx.wtf")) << mb.dump();
  EXPECT_TRUE(mb.toggle_shown.count("B \xE2\x80\xBA tx.wtf (t)")) << mb.dump();
  // A name: that two siblings come to is numbered; under another parent it is kept.
  cvc::app app2;
  Runtime rt2(app2, "ui.demo");
  TrayBackend mb2;
  rt2.set_backend(&mb2);
  Widget sites = site("includes.site");
  sites.repeat = "(int 2)";
  sites.app_name_bind = "nm"; // read in the scope it sits in
  Widget one = site("includes.one");
  one.app_name_bind = "nm";
  cvc::state::instance(app2)("ui.demo.includes.a.nm").value(std::string("tx.wtf"));
  cvc::state::instance(app2)("ui.demo.includes.b.nm").value(std::string("tx.wtf"));
  rt2.set_root(
      group({menubar({menu("File", {})}), app_mount("A", "includes.a", {menu("M", {})}, {one}),
             app_mount("B", "includes.b", {menu("M", {})}, {sites})}));
  rt2.render();
  EXPECT_EQ(mb2.times("begin_menu:tx.wtf"), 2) << mb2.dump();
  EXPECT_EQ(menus_around(mb2, log_index(mb2, "begin_menu:tx.wtf 2")), std::vector<std::string>{"B"})
      << mb2.dump();
}

// ARIADNE_SHELL.md 4.9 (SH19) a menu marked role: app has its items straight in its application's
// menu, first, with no submenu of its own; a menu titled like the application without the role is
// an ordinary submenu. Alone, a role: app menu is an ordinary menu of its bar.
TEST(AriadneRuntime, SH19_ARoleAppMenuIsSplicedIntoItsApplicationsMenu) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  Widget own = menu("Lab", {menu_action("Sign in", "(state-set \"signed\" \"1\")"), separator()});
  own.app_role = true;
  rt.set_root(group(
      {menubar({menu("File", {})}),
       app_mount("Lab", "includes.lab", {menu("Mesh", {menu_action("Remesh", "remesh")}), own}),
       app_mount("Two", "includes.two", {menu("Two", {menu_action("Hello", "hello")})})}));
  rt.render();
  EXPECT_EQ(menus_around(mb, log_index(mb, "menu_action:Sign in")), std::vector<std::string>{"Lab"})
      << mb.dump();
  EXPECT_EQ(mb.times("begin_menu:Lab"), 1) << "no Lab > Lab\n" << mb.dump();
  EXPECT_LT(log_index(mb, "menu_action:Sign in"), log_index(mb, "begin_menu:Mesh"))
      << "spliced first";
  EXPECT_EQ(menus_around(mb, log_index(mb, "menu_action:Hello")),
            (std::vector<std::string>{"Two", "Two"}))
      << "by its title alone it is a submenu\n"
      << mb.dump();
  // Picking a spliced item runs it in its application's scope.
  mb.pick = "Sign in";
  rt.render();
  rt.drain();
  mb.pick.clear();
  EXPECT_TRUE(pump_until(rt, [&] { return sval(app, "ui.demo.includes.lab.signed") == "1"; }));

  // Alone, it is a menu of the bar.
  cvc::app app2;
  Runtime rt2(app2, "ui.demo");
  TrayBackend mb2;
  rt2.set_backend(&mb2);
  rt2.set_root(group({menubar({own})}));
  rt2.render();
  EXPECT_EQ(menus_around(mb2, log_index(mb2, "menu_action:Sign in")),
            std::vector<std::string>{"Lab"});
}

// ARIADNE_SHELL.md 4.9 (SH19) a mounted application's `on: quit` quits that application alone,
// the innermost around it; the host's quit handler is not run. The document's own still is.
TEST(AriadneRuntime, SH19_AMountedApplicationsQuitQuitsItAlone) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  int host_quits = 0;
  rt.on("quit", [&] { ++host_quits; });
  rt.set_root(group({menubar({menu("File", {menu_action("Exit", "quit")})}),
                     app_mount("Lab", "includes.lab", {menu("Mesh", {})},
                               {app_mount("Tools", "includes.tools",
                                          {menu("Do", {menu_action("Stop", "quit")})})}),
                     window_with_id("Main", "main", true)}));
  rt.render();
  mb.pick = "Stop";
  rt.render();
  rt.drain();
  mb.pick.clear();
  EXPECT_EQ(host_quits, 0) << "the shell stays";
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.lab_tools.running"), "0");
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.lab.running"), "1") << "its parent runs on";
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("begin_menu:Lab")) << mb.dump();
  EXPECT_FALSE(mb.saw("begin_menu:Tools")) << mb.dump();
  // The document's own Exit is the host's.
  mb.pick = "Exit";
  rt.render();
  rt.drain();
  mb.pick.clear();
  EXPECT_EQ(host_quits, 1);
  // A program's (quit) in a mount is queued for its application too.
  EXPECT_TRUE(rt.quit_mounted("ui.demo.includes.lab"));
  EXPECT_FALSE(rt.quit_mounted("ui.demo")) << "the document's own";
  rt.drain();
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.lab.running"), "0");
  EXPECT_EQ(host_quits, 1);
}

// ARIADNE_SHELL.md 4.9 (SH19) the bar's own titles, in order: its top-level begin_menu entries.
std::vector<std::string> bar_titles(const TrayBackend &mb) {
  std::vector<std::string> out;
  for (int i = 0; i < static_cast<int>(mb.log.size()); ++i)
    if (mb.log[i].rfind("begin_menu:", 0) == 0 && menus_around(mb, i).empty())
      out.push_back(mb.log[i].substr(11));
  return out;
}

// An app_menu: row placing application `id` (a key's value) under `label`.
Widget app_menu_row(const std::string &label, const std::string &id_key, const std::string &on) {
  Widget r = menu_action(label, on);
  r.kind = Kind::AppMenu;
  r.bind = id_key;
  return r;
}

// ARIADNE_SHELL.md 4.9 (SH19) `app_menus: Apps`: the applications are submenus of the bar's Apps
// menu, after its items (or at its `- app_menus`), nested ones in their parents'; the bar holds
// the document's menus and Windows only, and Windows has no Applications.
TEST(AriadneRuntime, SH19_AppMenusInAMenuHostsTheApplications) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_root(
      group({app_menus("Apps"),
             menubar({menu("Apps", {menu_action("Launcher...", "launch"), separator(), app_menus(),
                                    menu_action("Last", "last")}),
                      menu("Help", {})}),
             app_mount("Lab", "includes.lab", {menu("Mesh", {menu_action("Remesh", "remesh")})},
                       {app_mount("Tools", "includes.tools", {menu("Do", {})})}),
             app_mount("Cam", "includes.cam", {menu("View", {})}),
             window_with_id("Main", "main", true)}));
  rt.render();
  EXPECT_EQ(bar_titles(mb), (std::vector<std::string>{"Apps", "Help", "Windows"})) << mb.dump();
  EXPECT_EQ(menus_around(mb, log_index(mb, "begin_menu:Lab")), std::vector<std::string>{"Apps"});
  EXPECT_EQ(menus_around(mb, log_index(mb, "begin_menu:Tools")),
            (std::vector<std::string>{"Apps", "Lab"}));
  EXPECT_LT(log_index(mb, "menu_action:Launcher..."), log_index(mb, "begin_menu:Lab"));
  EXPECT_LT(log_index(mb, "begin_menu:Cam"), log_index(mb, "menu_action:Last"))
      << "at its - app_menus\n"
      << mb.dump();
  EXPECT_FALSE(mb.saw("text_line:Applications")) << "Apps holds them\n" << mb.dump();
  // Without the entry they come after its items.
  mb.log.clear();
  rt.set_root(group({app_menus("Apps"), menubar({menu("Apps", {menu_action("Launcher...", "l")})}),
                     app_mount("Cam", "includes.cam", {menu("View", {})})}));
  rt.render();
  EXPECT_LT(log_index(mb, "menu_action:Launcher..."), log_index(mb, "begin_menu:Cam")) << mb.dump();
  EXPECT_EQ(menus_around(mb, log_index(mb, "begin_menu:Cam")), std::vector<std::string>{"Apps"});
}

// ARIADNE_SHELL.md 4.9 (SH19) an app_menu: row is its application's menu, titled by the row, while
// it runs, and an item running its on: while it does not; `- app_menus` after it leaves it out.
TEST(AriadneRuntime, SH19_AnAppMenuRowPlacesItsApplication) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("ui.demo.ids.cam").value(std::string("cam"));
  cvc::state::instance(app)("ui.demo.ids.gone").value(std::string("gone"));
  rt.set_root(group({app_menus("Apps"),
                     menubar({menu("Apps", {app_menu_row("Camera", "ids.cam", "open-cam"),
                                            app_menu_row("Gone", "ids.gone", "open-gone"),
                                            separator(), app_menus()})}),
                     app_mount("Lab", "includes.lab", {menu("Mesh", {})}),
                     app_mount("Cam", "includes.cam", {menu("View", {})})}));
  rt.render();
  EXPECT_EQ(menus_around(mb, log_index(mb, "begin_menu:View")),
            (std::vector<std::string>{"Apps", "Camera"}))
      << mb.dump();
  EXPECT_FALSE(mb.saw("begin_menu:Cam")) << "placed once, by its row\n" << mb.dump();
  EXPECT_TRUE(mb.saw("menu_action:Gone")) << "not running: an item\n" << mb.dump();
  EXPECT_LT(log_index(mb, "begin_menu:Camera"), log_index(mb, "begin_menu:Lab"));
  // Quit, it is the row's item again.
  mb.pick = "Quit Cam";
  rt.render();
  rt.drain();
  mb.pick.clear();
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("menu_action:Camera")) << mb.dump();
  EXPECT_FALSE(mb.saw("begin_menu:Camera")) << mb.dump();
}

// ARIADNE_SHELL.md 4.9 (SH19) a bar without the menu gets one, after its menus; `app_menus:
// false` draws none, and Windows > Applications still lists them.
TEST(AriadneRuntime, SH19_AppMenusMakesItsMenuOrTurnsThemOff) {
  {
    cvc::app app;
    Runtime rt(app, "ui.demo");
    TrayBackend mb;
    rt.set_backend(&mb);
    rt.set_root(group({app_menus("Apps"), menubar({menu("File", {})}),
                       app_mount("Cam", "includes.cam", {menu("View", {})})}));
    rt.render();
    EXPECT_EQ(bar_titles(mb), (std::vector<std::string>{"File", "Apps", "Windows"})) << mb.dump();
    EXPECT_EQ(menus_around(mb, log_index(mb, "begin_menu:Cam")), std::vector<std::string>{"Apps"});
  }
  {
    cvc::app app;
    Runtime rt(app, "ui.demo");
    TrayBackend mb;
    rt.set_backend(&mb);
    rt.set_root(group({app_menus("", false), menubar({menu("File", {})}),
                       app_mount("Cam", "includes.cam", {menu("View", {})})}));
    rt.render();
    EXPECT_FALSE(mb.saw("begin_menu:Cam")) << mb.dump();
    EXPECT_TRUE(mb.toggle_shown.count("Cam")) << mb.dump();
  }
}

// ARIADNE_SHELL.md 4.9 (SH19) a load:'s menu: inline puts its application's entries straight in its
// parent's menu, without its title or commands; menu: none gives it no menu.
TEST(AriadneRuntime, SH19_ALoadsMenuShapesItsApplicationsMenu) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  Widget in = app_mount("Inner", "includes.inner", {menu("Sites", {menu_action("Home", "home")})});
  in.mount_menu = "inline";
  Widget none = app_mount("Hidden", "includes.hidden", {menu("Secret", {})});
  none.mount_menu = "none";
  rt.set_root(group({menubar({menu("File", {})}),
                     app_mount("Lab", "includes.lab", {menu("Mesh", {})}, {in, none})}));
  rt.render();
  EXPECT_EQ(menus_around(mb, log_index(mb, "begin_menu:Sites")), (std::vector<std::string>{"Lab"}))
      << mb.dump();
  EXPECT_FALSE(mb.saw("begin_menu:Inner")) << mb.dump();
  EXPECT_FALSE(mb.saw("menu_action:Quit Inner")) << mb.dump();
  EXPECT_FALSE(mb.saw("begin_menu:Hidden")) << mb.dump();
  EXPECT_FALSE(mb.saw("begin_menu:Secret")) << mb.dump();
  EXPECT_TRUE(mb.saw("menu_action:Quit Lab")) << mb.dump();
}

// ARIADNE_SHELL.md 4.9 (SH19) the Windows menu: the document's own windows, then a group per
// application under its name, its nested ones after it, by path.
TEST(AriadneRuntime, SH19_TheWindowsMenuIsGroupedPerApplication) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({menubar({menu("File", {})}), window_with_id("Main", "main", true),
                     app_mount("Lab", "includes.lab", {menu("Mesh", {})},
                               {window_with_id("Bench", "bench", true),
                                app_mount("Tools", "includes.tools", {menu("Do", {})},
                                          {window_with_id("Box", "box", true)})})}));
  rt.render();
  const int windows = log_index(mb, "begin_menu:Windows");
  ASSERT_GE(windows, 0) << mb.dump();
  std::vector<std::string> in;
  for (int i = windows + 1; i < static_cast<int>(mb.log.size()) && mb.log[i] != "end_menu"; ++i)
    if (mb.log[i].rfind("toggle:", 0) == 0 || mb.log[i].rfind("menu_action:", 0) == 0)
      in.push_back(mb.log[i]);
  const std::vector<std::string> want{"menu_action:Main view", // ARIADNE_SHELL_SH20.md F1
                                      "toggle:Main",
                                      "menu_action:Lab",
                                      "toggle:Bench",
                                      "menu_action:Lab \xE2\x80\xBA Tools",
                                      "toggle:Box",
                                      "toggle:Lab",
                                      "toggle:Lab \xE2\x80\xBA Tools"};
  EXPECT_EQ(in, want) << mb.dump();
}

// ARIADNE_SHELL.md 4.9 (SH19c) a menu's title from state: an expression, computed each frame in
// its scope, with {i} filled in under repeat: (nicotina's submenu per site, titled by the site).
TEST(AriadneRuntime, SH19_AMenusTitleComesFromState) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  cvc::state &st = cvc::state::instance(app);
  st("ui.demo.slots.0.name").value(std::string("tx.wtf"));
  st("ui.demo.slots.1.name").value(std::string("thistledown"));
  Widget site = menu("(state-get \"slots.{i}.name\")", {menu_action("Home", "home")});
  site.repeat = "(int 2)";
  rt.set_root(group({menubar({menu("nicotina", {menu_action("Sign in", "signin"), site})})}));
  rt.render();
  EXPECT_EQ(menus_around(mb, log_index(mb, "begin_menu:thistledown")),
            std::vector<std::string>{"nicotina"})
      << mb.dump();
  EXPECT_TRUE(mb.saw("begin_menu:tx.wtf")) << mb.dump();
  st("ui.demo.slots.0.name").value(std::string("ncviz.com"));
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("begin_menu:ncviz.com")) << "each frame\n" << mb.dump();
}

// ARIADNE_SHELL.md 4.9 (SH19) Bring to front raises its application's open windows.
TEST(AriadneRuntime, SH19_BringToFrontRaisesItsWindows) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({menubar({menu("File", {})}), fe_lab_mount()}));
  rt.render();
  rt.drain();
  rt.render(); // the raise the window's first frame takes is spent
  cvc::state::instance(app)("ui.demo.includes.fe_lab.tree.fe.raise").value(std::string(""));
  mb.pick = "Bring to front";
  rt.render();
  rt.drain();
  mb.pick.clear();
  EXPECT_EQ(sval(app, "ui.demo.includes.fe_lab.tree.fe.raise"), "1");
}

// §3 repeat: {children: key}: an instance per child of the key, in name order, `{key}` its name
// and `{i}` its place. Its backend id is its name, so a child keeps its id as others come and go.
TEST(AriadneReactive, ARepeatOverAKeysChildrenNamesEachInstanceByItsChild) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state &st = cvc::state::instance(app);
  st("ui.demo.sites.tx_wtf.host").value(std::string("tx.wtf"));
  st("ui.demo.sites.ncviz.host").value(std::string("ncviz.com"));
  Widget t = text("{i}:{key}");
  t.repeat = "sites";
  t.repeat_children = true;
  Widget c = checkbox("on {key}", "sites.{key}.on", false);
  c.repeat = "sites";
  c.repeat_children = true;
  rt.set_root(group({t, c}));
  rt.render();
  EXPECT_LT(log_index(mb, "text_line:0:ncviz"), log_index(mb, "text_line:1:tx_wtf"))
      << ::testing::PrintToString(mb.log);
  EXPECT_TRUE(mb.saw("push_id:ncviz"));
  EXPECT_TRUE(mb.saw("push_id:tx_wtf"));
  EXPECT_FALSE(mb.saw("push_id:0")) << "a child's instance is not named by its place";
  // A child added before the others takes place 0, and the others keep their names.
  st("ui.demo.sites.a_site.host").value(std::string("a.example"));
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:0:a_site")) << ::testing::PrintToString(mb.log);
  EXPECT_TRUE(mb.saw("text_line:2:tx_wtf"));
  EXPECT_TRUE(mb.saw("checkbox:on tx_wtf"));
  EXPECT_EQ(std::count(mb.log.begin(), mb.log.end(), "push_id:tx_wtf"), 2) << "both templates";
  // One taken out is no longer drawn; an empty or missing key draws none.
  st("ui.demo.sites").removeChild("ncviz");
  mb.log.clear();
  rt.render();
  EXPECT_FALSE(mb.saw("push_id:ncviz")) << ::testing::PrintToString(mb.log);
  EXPECT_TRUE(mb.saw("text_line:1:tx_wtf"));
  Widget none = text("none {key}");
  none.repeat = "nothing.here";
  none.repeat_children = true;
  rt.set_root(group({none}));
  mb.log.clear();
  rt.render();
  for (const std::string &l : mb.log)
    EXPECT_EQ(l.find("none"), std::string::npos) << l;
}

// A keyed repeat in a grid: a cell per child, the hidden ones taking none.
TEST(AriadneReactive, ARepeatOverAKeysChildrenFillsAGridsCells) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state &st = cvc::state::instance(app);
  st("rows.a.show").value(std::string("1"));
  st("rows.b.show").value(std::string("0"));
  st("rows.c.show").value(std::string("1"));
  Widget cell = text("cell {key}");
  cell.repeat = "rows";
  cell.repeat_children = true;
  cell.visible_when = "(= (state-get \"rows.{key}.show\") \"1\")";
  Widget g = group({cell});
  g.layout.kind = LayoutKind::Grid;
  g.layout.col_widths = {{Unit::Px, 10}};
  rt.set_root(group({g}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:cell a")) << ::testing::PrintToString(mb.log);
  EXPECT_FALSE(mb.saw("text_line:cell b"));
  EXPECT_TRUE(mb.saw("text_line:cell c"));
  EXPECT_EQ(std::count(mb.log.begin(), mb.log.end(), "next_cell"), 2);
}

// §12 a load: repeated over a key's children, as "{key}": a module per child at includes.<name>,
// its holes and its name: by the child. An instance is its child: as siblings are added and taken
// out, it keeps its state, its init: is not run again and its on_tick: resident runs on, while a
// child taken out has its resident stopped.
TEST(AriadneMountScope, AMountRepeatedOverAKeysChildrenKeepsEachChildsInstance) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_keyed_mount");
  fs::create_directories(dir);
  const fs::path frag = dir / "site.ari";
  std::ofstream(frag) << "meta: { min_libcvc: \"4.0.10\" }\n"
                         "init: (state-set \"inits\" (str-concat (state-get \"inits\") \"x\"))\n"
                         "on_tick: (state-set \"pid\" (self-pid))\n"
                         "root:\n"
                         "  - slider_int: Level\n    bind: level\n    lo: 0\n    hi: 100\n"
                         "  - slider_int: Session\n    bind: session.n\n    lo: 0\n    hi: 100\n";
  const std::string kOnce = "nilx"; // init: run once ((state-get) of a key not there is nil)
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state &st = cvc::state::instance(app);
  for (const auto &[site, n] : {std::pair<const char *, int>{"a", 10}, {"c", 30}}) {
    st(std::string("ui.demo.sites.") + site).value(std::string("1"));
    st(std::string("ui.demo.sessions.") + site + ".n").value(n);
  }
  LoadResult lr = load_string(app, "meta: { min_libcvc: \"4.0.10\" }\n"
                                   "windows:\n  - window: W\n    children:\n      - load: " +
                                       frag.string() +
                                       "\n        as: \"{key}\"\n"
                                       "        repeat: {children: sites}\n"
                                       "        link:\n"
                                       "          session: {to: \"sessions.{key}\", mode: rw}\n");
  ASSERT_TRUE(lr.ok) << lr.error;
  for (const std::string &w : lr.warnings)
    ADD_FAILURE() << w;
  rt.set_root(std::move(lr.root));
  rt.render();
  rt.drain();
  EXPECT_TRUE(mb.saw("slider_int:Session=10")) << ::testing::PrintToString(mb.log);
  EXPECT_TRUE(mb.saw("slider_int:Session=30"));
  EXPECT_EQ(sval(app, "ui.demo.includes.a.inits"), kOnce);
  EXPECT_EQ(sval(app, "ui.demo.includes.c.inits"), kOnce);
  st("ui.demo.includes.c.level").value(7);
  ASSERT_TRUE(pump_until(rt, [&] { return !sval(app, "ui.demo.includes.c.pid").empty(); }));
  const std::string c_pid = sval(app, "ui.demo.includes.c.pid");

  // A site added before c, and a taken out: c is the same instance throughout.
  st("ui.demo.sites.b").value(std::string("1"));
  st("ui.demo.sessions.b.n").value(20);
  rt.render();
  rt.drain();
  st("ui.demo.sites").removeChild("a");
  st("ui.demo.includes.a.pid").value(std::string("gone"));
  st("ui.demo.includes.c.pid").value(std::string(""));
  mb.log.clear();
  rt.render();
  rt.drain();
  ASSERT_TRUE(pump_until(rt, [&] { return !sval(app, "ui.demo.includes.c.pid").empty(); }));
  EXPECT_EQ(sval(app, "ui.demo.includes.c.pid"), c_pid) << "c's resident ran on, not restarted";
  EXPECT_EQ(sval(app, "ui.demo.includes.c.inits"), kOnce) << "c's init: ran once";
  EXPECT_EQ(sval(app, "ui.demo.includes.b.inits"), kOnce) << "b's ran as it came";
  EXPECT_TRUE(mb.saw("slider_int:Level=7")) << "c's own state\n"
                                            << ::testing::PrintToString(mb.log);
  EXPECT_TRUE(mb.saw("slider_int:Session=20"));
  EXPECT_FALSE(mb.saw("slider_int:Session=10")) << "a is no longer drawn";
  for (int k = 0; k < 3; ++k) {
    rt.render();
    rt.drain();
  }
  EXPECT_EQ(sval(app, "ui.demo.includes.a.pid"), "gone") << "a's resident was stopped";
  EXPECT_EQ(sval(app, "ui.demo.includes.a.inits"), kOnce) << "a's state stays, as a quit app's";
  // A write through c's hole lands on its own session.
  mb.slider_int_ret.committed = true;
  mb.slider_int_ret.value = 33;
  rt.render();
  EXPECT_EQ(sval(app, "ui.demo.sessions.c.n"), "33");
  EXPECT_EQ(sval(app, "ui.demo.sessions.b.n"), "33") << "(every slider committed)";
}

// §5.25 a mount repeated over a key's children is an application per child, named by it: as
// "{key}" names the mount by the child, a plain mount id gets the child's name after it, and a
// name: with {key} is worked out per child. Each one's menu runs in its child's scope.
TEST(AriadneRuntime, AMountRepeatedOverAKeysChildrenIsAnApplicationPerChild) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  cvc::state &st = cvc::state::instance(app);
  st("ui.demo.sites.tx_wtf.title").value(std::string("tx.wtf"));
  st("ui.demo.sites.ncviz.title").value(std::string(""));
  Widget m = fe_lab_mount();
  m.repeat = "sites";
  m.repeat_children = true;
  m.scope = "includes.{key}";
  m.app_name = "{key}";
  rt.set_root(group({menubar({menu("File", {})}), m}));
  rt.render();
  EXPECT_LT(log_index(mb, "begin_menu:ncviz"), log_index(mb, "begin_menu:tx_wtf")) << mb.dump();
  mb.pick = "Remesh"; // the first one's
  rt.render();
  rt.drain();
  mb.pick.clear();
  ASSERT_TRUE(
      pump_until(rt, [&] { return !sval(app, "ui.demo.includes.ncviz.remeshed").empty(); }));
  EXPECT_EQ(sval(app, "ui.demo.includes.ncviz.seeded"), "1");

  Widget cam = fe_lab_mount();
  cam.repeat = "sites";
  cam.repeat_children = true;
  cam.scope = "includes.cam";
  cam.app_name = "Camera";
  cam.app_name_bind = "sites.{key}.title";
  TrayBackend mb2;
  rt.set_backend(&mb2);
  rt.set_root(group({menubar({menu("File", {})}), cam}));
  rt.render();
  EXPECT_TRUE(mb2.saw("begin_menu:tx.wtf")) << "its name:\n" << mb2.dump();
  EXPECT_TRUE(mb2.saw("begin_menu:Camera ncviz")) << "no name: its mount id and its child";
  mb2.pick = "Quit tx.wtf";
  rt.render();
  rt.drain();
  mb2.pick.clear();
  mb2.log.clear();
  rt.render();
  EXPECT_FALSE(mb2.saw("begin_menu:tx.wtf")) << mb2.dump();
  EXPECT_TRUE(mb2.saw("begin_menu:Camera ncviz"));
  EXPECT_EQ(sval(app, "ui.demo.includes.cam.ncviz.seeded"), "1") << "includes.<as>.<key>";
}

// The Windows menu lists a window repeated over a key's children once per child, by its id.
TEST(AriadneRuntime, WindowsMenuListsAWindowRepeatedOverAKeysChildren) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state &st = cvc::state::instance(app);
  st("peers.ann.name").value(std::string("Ann"));
  st("peers.bo.name").value(std::string(""));
  Widget cam = window_with_id("Peer {key}", "cam_{key}", true);
  cam.bind = "peers.{key}.name";
  cam.repeat = "peers";
  cam.repeat_children = true;
  rt.set_root(group({menubar({menu("View", {})}), cam, windows_menu("View")}));
  rt.render();
  EXPECT_TRUE(mb.saw("toggle:Ann")) << ::testing::PrintToString(mb.log);
  EXPECT_TRUE(mb.saw("toggle:Peer bo"));
  EXPECT_TRUE(mb.saw("push_id:cam_ann"));
}

// The shell's Processes view (docs/roadmap/ARIADNE_SHELL.md 4.10): every process the Runtime starts
// says whose it is. (ps)'s and (inspect)'s `scope` is its chroot from the document's prefix: "" for
// the document's own on_tick: and actions, "includes.fe_lab" for a loaded document's on_tick:, its
// actions and the children they spawn.
TEST(AriadneRuntime, ProcessRowsSayWhoseTheyAre) {
  namespace se = cvc::state_exec;
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  // A resident writes its own (ps) row's scope, bracketed so that "" shows.
  const std::string own_row = "(for p (ps) (if (= (get-attr p \"pid\") (self-pid)) (state-set "
                              "\"seen\" (str-concat \"[\" (get-attr p \"scope\") \"]\")) #f))";
  // Its Remesh: an action that sleeps, after spawning a child that says it ran and sleeps too.
  Widget frag = group({menubar({menu("Mesh", {menu_action("Remesh", R"S((begin
               (spawn "(begin (state-set \"child\" \"ran\") (sleep 600) (state-set \"child\" \"woke\"))"
                      "child")
               (state-set "remeshed" "started") (sleep 600) (state-set "remeshed" "woke")))S")})}),
                       window_with_id("FE", "fe", true)});
  Widget m = group({frag});
  m.scope = "includes.fe_lab";
  m.app_name = "FE Lab";
  m.tick_script = own_row;
  rt.set_tick_program(own_row);
  rt.set_root(group({menubar({menu("File", {})}), m,
                     window("W", {button("Probe", "(state-set \"probe\" (str-concat \"[\" "
                                                  "(get-attr (inspect (self-pid)) \"scope\") "
                                                  "\"]\"))")})}));
  mb.pick = "Remesh";
  mb.click_button = "Probe";
  rt.render();
  rt.drain();
  mb.pick.clear();
  mb.click_button.clear();
  const auto all_ran = [&] {
    return sval(app, "ui.demo.seen") == "[]" && sval(app, "ui.demo.probe") == "[]" &&
           sval(app, "ui.demo.includes.fe_lab.seen") == "[includes.fe_lab]" &&
           sval(app, "ui.demo.includes.fe_lab.remeshed") == "started" &&
           sval(app, "ui.demo.includes.fe_lab.child") == "ran";
  };
  ASSERT_TRUE(pump_until(rt, all_ran))
      << sval(app, "ui.demo.seen") << " " << sval(app, "ui.demo.probe") << " "
      << sval(app, "ui.demo.includes.fe_lab.seen");
  int own = 0, mounted = 0, children = 0;
  for (const se::process_info &p : app.exec_scheduler().list_processes()) {
    if (se::is_finished(p.status))
      continue;
    if (p.scope.empty())
      ++own;
    else if (p.scope == "includes.fe_lab")
      ++mounted;
    else
      ADD_FAILURE() << "pid " << p.pid << " " << p.name << ": scope '" << p.scope << "'";
    if (p.name == "child") {
      EXPECT_EQ(p.scope, "includes.fe_lab") << "a spawned child is its parent's";
      ++children;
    }
  }
  EXPECT_EQ(own, 1) << "the document's on_tick";
  EXPECT_EQ(mounted, 3) << "the loaded document's on_tick, its Remesh and the child it spawned";
  EXPECT_EQ(children, 1);
}

// The shell's application list (docs/roadmap/ARIADNE_SHELL.md 4.9): the Runtime mirrors each §5.25
// application under the document's prefix, ariadne.apps.<key>.{name, scope, running}, and the
// document's own name at ariadne.name. running follows Quit, reopening and Restart; a repeated
// application has an entry per instance, and one gone from the tree is taken out.
TEST(AriadneRuntime, TheApplicationsAreMirroredUnderTheDocumentsPrefix) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  Widget root = group({menubar({menu("File", {})}), fe_lab_mount()});
  root.app_name = "Shell"; // the loader's: the document's meta.name
  rt.set_root(root);
  rt.render();
  EXPECT_EQ(sval(app, "ui.demo.ariadne.name"), "Shell");
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.fe_lab.name"), "FE Lab");
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.fe_lab.scope"), "includes.fe_lab");
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.fe_lab.running"), "1");
  const auto pick = [&](const char *label) {
    mb.pick = label;
    rt.render();
    rt.drain();
    mb.pick.clear();
  };
  pick("Quit FE Lab");
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.fe_lab.running"), "0") << "Quit";
  mb.click_toggle = "FE Lab"; // Windows > Applications > FE Lab
  rt.render();
  rt.drain();
  mb.click_toggle.clear();
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.fe_lab.running"), "1") << "opened again";
  pick("Restart FE Lab");
  rt.render();
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.fe_lab.running"), "1") << "Restart starts it again";
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.fe_lab.name"), "FE Lab")
      << "Restart drops the application's state, not its entry";

  Widget cam = fe_lab_mount();
  cam.repeat = "(int 2)";
  cam.scope = "includes.cam";
  cam.app_name = "Camera";
  rt.set_root(group({menubar({menu("File", {})}), cam}));
  rt.render();
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.cam_0.name"), "Camera 1");
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.cam_1.name"), "Camera 2");
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.cam_1.scope"), "includes.cam.1");
  const std::vector<std::string> keys =
      cvc::state::instance(app)("ui.demo.ariadne.apps").childNames();
  EXPECT_EQ(keys, (std::vector<std::string>{"cam_0", "cam_1"})) << "fe_lab is gone from the tree";
  EXPECT_EQ(sval(app, "ui.demo.ariadne.name"), "") << "the new root has no name";

  // A loader's name: (§5.25) names an entry as it names the menu, worked out each frame.
  cam.app_name_bind = "slots.{i}.name";
  cvc::state::instance(app)("ui.demo.slots.0.name").value(std::string("tx.wtf"));
  rt.set_root(group({menubar({menu("File", {})}), cam}));
  rt.render();
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.cam_0.name"), "tx.wtf");
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.cam_1.name"), "Camera 2") << "no name: its number";
  cvc::state::instance(app)("ui.demo.slots.0.name").value(std::string("ncviz.com"));
  rt.render();
  EXPECT_EQ(sval(app, "ui.demo.ariadne.apps.cam_0.name"), "ncviz.com") << "the next frame's name";
}

// A document with two bars of its own: one clock and one bell, in the first; the loaded documents'
// menus once, in the first too.
TEST(AriadneRuntime, TwoBarsOfADocumentShareOneClockAndBell) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_clock(true);
  rt.set_wall_clock(five_past_two);
  cvc::notification n;
  n.text = "x";
  cvc::notify(app, n);
  rt.set_root(group(
      {menubar({menu("File", {})}), menubar({menu("Edit", {}), tray_icon("E")}), fe_lab_mount()}));
  rt.render();
  EXPECT_EQ(mb.times("begin_menubar"), 2) << mb.dump();
  EXPECT_EQ(mb.times("tray_button:14:05||0"), 1) << mb.dump();
  EXPECT_EQ(mb.times("tray_menu:\xF0\x9F\x94\x94|1|0"), 1) << mb.dump();
  EXPECT_EQ(mb.times("begin_menu:FE Lab"), 1) << mb.dump();
  EXPECT_LT(log_index(mb, "begin_menu:FE Lab"), log_index(mb, "begin_menu:Edit"))
      << "in the first bar";
  EXPECT_TRUE(mb.saw("tray_button:E||0")) << "the second bar's own icon";
}

TEST(AriadneRuntime, ADocumentWithoutAMenubarShowsItsLoadedDocumentsMenus) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_clock(true);
  rt.set_wall_clock(five_past_two);
  cvc::state::instance(app)("ui.demo.includes.fe_lab.jobs").value("2");
  rt.set_root(group({fe_lab_mount()}));
  rt.render();
  EXPECT_EQ(mb.times("begin_menubar"), 1) << mb.dump();
  EXPECT_LT(log_index(mb, "begin_menu:FE Lab"), log_index(mb, "begin_menu:Windows")) << mb.dump();
  EXPECT_TRUE(mb.saw("tray_button:J|2|0")) << mb.dump();
  EXPECT_FALSE(mb.saw("tray_button:14:05||0")) << "not the document's bar: no clock";
}

// §5.22 joined to a relay, the clock's tooltip gives the relay's time too: this host's time plus
// the offset its link measured (cvc/core/server_clock.h), with the offset and the round trip.
TEST(AriadneRuntime, TheClocksTooltipGivesTheRelaysTime) {
  cvc::app app;
  Runtime rt(app, "ui.demo");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_wall_clock(five_past_two);
  rt.set_clock(true);
  rt.set_root(group({menubar({menu("File", {})})}));
  rt.render();
  ASSERT_FALSE(mb.asked.empty());
  EXPECT_EQ(mb.asked.back().tooltip.find('\n'), std::string::npos) << "no relay: the local time";
  cvc::set_server_clock(app, 2500.0, 18.0, "wss://relay.test/room");
  mb.log.clear();
  rt.render();
  ASSERT_FALSE(mb.asked.empty());
  const std::string tip = mb.asked.back().tooltip;
  EXPECT_NE(tip.find("\nwss://relay.test/room: 14:05:11 (+2.50 s, round trip 18 ms)"),
            std::string::npos)
      << tip;
  cvc::clear_server_clock(app);
  rt.render();
  EXPECT_EQ(mb.asked.back().tooltip.find('\n'), std::string::npos) << "left: the local time";
}

TEST(AriadneRuntime, ADocumentPlacesOrTurnsOffTheTrayClock) {
  {
    cvc::app app;
    Runtime rt(app, "ui.demo");
    TrayBackend mb;
    rt.set_backend(&mb);
    rt.set_wall_clock(five_past_two);
    rt.set_clock(true);
    // `- clock` among the tray's icons: there, not last.
    rt.set_root(group({menubar({tray_clock(), tray_icon("W")})}));
    rt.render();
    EXPECT_LT(log_index(mb, "tray_button:14:05||0"), log_index(mb, "tray_button:W||0"))
        << mb.dump();
    EXPECT_EQ(mb.times("tray_button:14:05||0"), 1);
  }
  {
    cvc::app app;
    Runtime rt(app, "ui.demo");
    TrayBackend mb;
    rt.set_backend(&mb);
    rt.set_wall_clock(five_past_two);
    rt.set_clock(true);
    // `clock: false` at the top level: none, whatever the host's default.
    rt.set_root(group({menubar({tray_icon("W")}), tray_clock(false)}));
    rt.render();
    EXPECT_FALSE(mb.saw("tray_button:14:05||0")) << mb.dump();
  }
}

// ── Phase-2 PR6: cvc::ariadne::stream DSL surface (stream-open/stream-info/stream-close) ──
TEST(AriadneStreamIntrinsics, OpenInfoCloseRoundTrip) {
  cvc::app app;
  register_stream_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(
      group({button("Go", "(begin"
                          "  (set h (stream-open (dict \"id\" \"cam0\" \"w\" 4 \"h\" 2)))"
                          "  (state-set \"t.ok\" (get-attr h \"ok\"))"
                          "  (state-set \"t.token\" (get-attr h \"token\"))"
                          "  (state-set \"t.seq\" (get-attr h \"seq_channel\"))"
                          "  (state-set \"t.live\" (get-attr (stream-info h) \"live\"))"
                          "  (state-set \"t.closed\" (get-attr (stream-close h) \"ok\"))"
                          "  (state-set \"t.live2\" (get-attr (stream-info h) \"live\")))")}));
  mb.button_click = true;
  rt.render();
  rt.drain(); // the verbs are synchronous; the action completes in this drain
  mb.button_click = false;

  EXPECT_EQ(cvc::state::instance(app)("t.ok").value(), "true");
  EXPECT_EQ(cvc::state::instance(app)("t.token").value(), "streams.cam0"); // empty root -> identity
  EXPECT_EQ(cvc::state::instance(app)("t.seq").value(), "streams.cam0.seq");
  EXPECT_EQ(cvc::state::instance(app)("t.live").value(), "true");
  EXPECT_EQ(cvc::state::instance(app)("t.closed").value(), "true");
  EXPECT_EQ(cvc::state::instance(app)("t.live2").value(), "false"); // closed -> no longer owned
  EXPECT_EQ(cvc::state::instance(app)("streams.cam0").value(),
            "closed"); // descriptor marked closed
}

TEST(AriadneStreamIntrinsics, OpenIsScopedToTheCallingDocument) {
  cvc::app app;
  register_stream_intrinsics(app);

  Runtime rt(app, "demo"); // the document's chroot
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "(begin"
                                  "  (set h (stream-open (dict \"id\" \"cam0\" \"w\" 4 \"h\" 2)))"
                                  "  (state-set \"t.token\" (get-attr h \"token\"))"
                                  "  (state-set \"t.seq\" (get-attr h \"seq_channel\")))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  // DSL state-set is chroot-relative to "demo"; the stream is scoped under it.
  EXPECT_EQ(cvc::state::instance(app)("demo.t.token").value(), "demo.streams.cam0");
  EXPECT_EQ(cvc::state::instance(app)("demo.t.seq").value(), "demo.channels.streams.cam0.seq");
  EXPECT_EQ(cvc::state::instance(app)("demo.streams.cam0").value(), "live"); // still open
}

// A stream the author opens but never (stream-close)s must be closed when its DOCUMENT tears down,
// while the app is still alive — the lifetime a process-static app*-keyed owning table could NOT
// give (under that model this case HUNG at ~Runtime, the stream's ~close running against a dead
// app at process exit). Here the Runtime owns the stream via its document_scope and clear()s it in
// ~Impl, so the descriptor flips to "closed" the moment the document goes away.
TEST(AriadneStreamIntrinsics, DocumentTeardownClosesAnUnclosedStream) {
  cvc::app app;
  register_stream_intrinsics(app);

  {
    Runtime rt(app, "demo");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_root(group({button("Go", "(begin"
                                    "  (set h (stream-open (dict \"id\" \"cam0\" \"w\" 4 \"h\" 2)))"
                                    "  (state-set \"t.ok\" (get-attr h \"ok\")))")}));
    mb.button_click = true;
    rt.render();
    rt.drain(); // opens the stream; the action never closes it
    mb.button_click = false;

    EXPECT_EQ(cvc::state::instance(app)("demo.t.ok").value(), "true");
    EXPECT_EQ(cvc::state::instance(app)("demo.streams.cam0").value(),
              "live"); // open, document live
  } // ~Runtime -> ~Impl clear()s the document_scope -> ~stream closes the still-open stream

  EXPECT_EQ(cvc::state::instance(app)("demo.streams.cam0").value(), "closed")
      << "a stream left open must be closed when its document tears down (app still alive)";
}

// Out-of-range sizing knobs must fail cleanly (an { ok #f error } dict), not wrap size_t into a
// wild frame_pool allocation or truncate a huge dimension through static_cast<int>.
TEST(AriadneStreamIntrinsics, OutOfRangeSizingFailsCleanly) {
  cvc::app app;
  register_stream_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button(
      "Go",
      "(begin"
      // negative expected_subscribers would cast to a ~1.8e19 size_t slab count
      "  (set a (stream-open (dict \"id\" \"c0\" \"w\" 4 \"h\" 2 \"expected_subscribers\" -1)))"
      "  (state-set \"t.a\" (get-attr a \"ok\"))"
      "  (set b (stream-open (dict \"id\" \"c1\" \"w\" 999999 \"h\" 2)))" // absurd dimension
      "  (state-set \"t.b\" (get-attr b \"ok\")))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  EXPECT_EQ(cvc::state::instance(app)("t.a").value(), "false"); // rejected, not an OOM
  EXPECT_EQ(cvc::state::instance(app)("t.b").value(), "false");
  EXPECT_EQ(cvc::state::instance(app)("streams.c0").value(), ""); // nothing opened
  EXPECT_EQ(cvc::state::instance(app)("streams.c1").value(), "");
}

// The load-time init: lane has no document scope to own a stream, so (stream-open) there fails
// cleanly (a stream with no owner is the leak model B exists to prevent) rather than leaking.
TEST(AriadneStreamIntrinsics, OpenOnTheInitLaneFailsWithoutADocumentScope) {
  cvc::app app;
  register_stream_intrinsics(app);

  std::vector<std::string> errors;
  const bool ok = run_init(app, "demo",
                           "(begin"
                           "  (set h (stream-open (dict \"id\" \"cam0\" \"w\" 4 \"h\" 2)))"
                           "  (state-set \"t.ok\" (get-attr h \"ok\"))"
                           "  (state-set \"t.err\" (get-attr h \"error\")))",
                           &errors);
  EXPECT_TRUE(ok) << "the script itself runs to completion; only (stream-open) returns an error";
  EXPECT_EQ(cvc::state::instance(app)("demo.t.ok").value(), "false");
  EXPECT_NE(cvc::state::instance(app)("demo.t.err").value().find("no document scope"),
            std::string::npos);
  EXPECT_EQ(cvc::state::instance(app)("demo.streams.cam0").value(), ""); // nothing was opened
}

// A stream posts to the group of the program that opened it (td 4.9, S1.9): the scheduler its
// context's host parks on, as an isolated document's context has its group's, not the app's.
TEST(AriadneStreamIntrinsics, AStreamPostsToItsOpenersGroup) {
  namespace se = cvc::state_exec;
  cvc::app app;
  se::async_scheduler other; // the opener's group's scheduler; outlives the Runtime and its streams
  se::async_host own(other, &app);
  use_host_in_contexts(app, &own);
  register_stream_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "(begin"
                                  "  (set h (stream-open (dict \"id\" \"cam0\" \"w\" 4 \"h\" 2)))"
                                  "  (state-set \"t.evt\" (get-attr h \"evt_channel\"))"
                                  "  (stream-close h))")}));
  mb.button_click = true;
  rt.render();
  rt.drain(); // the verbs are synchronous: opened and closed in this drain
  mb.button_click = false;

  const std::string evt = cvc::state::instance(app)("t.evt").value();
  ASSERT_EQ(evt, "streams.cam0.evt");
  other.drain_ingress();
  auto live = other.pop_pending_message(evt);
  ASSERT_TRUE(live.has_value()) << "the open's event went to the opener's group";
  EXPECT_EQ(std::get<std::string>(live->v), "live");
  auto closed = other.pop_pending_message(evt);
  ASSERT_TRUE(closed.has_value());
  EXPECT_EQ(std::get<std::string>(closed->v), "closed");
  app.exec_scheduler().drain_ingress();
  EXPECT_EQ(app.exec_scheduler().pending_message_count(evt), 0u) << "none went to group 0";
}

// With an inline host (no parking scheduler, as on the init: lane) a stream posts to group 0.
TEST(AriadneStreamIntrinsics, AStreamOfAnInlineHostPostsToGroupZero) {
  namespace se = cvc::state_exec;
  cvc::app app;
  se::async_host inline_host; // kernels inline, parking nowhere
  use_host_in_contexts(app, &inline_host);
  register_stream_intrinsics(app);

  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", "(begin"
                                  "  (set h (stream-open (dict \"id\" \"cam0\" \"w\" 4 \"h\" 2)))"
                                  "  (state-set \"t.evt\" (get-attr h \"evt_channel\")))")}));
  mb.button_click = true;
  rt.render();
  rt.drain();
  mb.button_click = false;

  const std::string evt = cvc::state::instance(app)("t.evt").value();
  ASSERT_EQ(evt, "streams.cam0.evt");
  app.exec_scheduler().drain_ingress();
  auto live = app.exec_scheduler().pop_pending_message(evt);
  ASSERT_TRUE(live.has_value());
  EXPECT_EQ(std::get<std::string>(live->v), "live");
}

// ---- §10 tf_editor: the core's model / overlay / view edges, through the mock -----------------

namespace {

std::string tf_val(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

void tf_set(cvc::app &app, const std::string &path, const std::string &v) {
  cvc::state::instance(app)(path).value(v);
}

cvc::tf::model tf_parse(const std::string &s) {
  cvc::tf::model m;
  EXPECT_TRUE(cvc::tf::from_string(s, m)) << s;
  return m;
}

// A small model with known nodes: colour at 0 / 0.5 / 1, opacity at 0 / 0.25 / 1, isocontour bone.
cvc::tf::model tf_sample() {
  cvc::tf::model m;
  m.color = {{0.0, 0.f, 0.f, 0.f}, {0.5, 1.f, 0.f, 0.f}, {1.0, 1.f, 1.f, 1.f}};
  m.alpha = {{0.0, 0.f}, {0.25, 0.5f}, {1.0, 1.f}};
  cvc::tf::isocontour bone;
  bone.id = "bone";
  bone.at = 0.6;
  m.isocontours = {bone};
  m.normalize();
  return m;
}

Value tf_scalar(const std::string &s) {
  Value v;
  v.scalar = s;
  return v;
}

Value tf_list(std::initializer_list<const char *> items) {
  Value v;
  v.kind = Value::Kind::Sequence;
  for (const char *i : items)
    v.items.push_back(tf_scalar(i));
  return v;
}

Widget tf_with(Widget w, const std::string &key, Value v) {
  w.props.entries.emplace_back(key, std::move(v));
  return w;
}

int tf_count(const std::vector<std::string> &warns, const std::string &needle) {
  return static_cast<int>(std::count_if(warns.begin(), warns.end(), [&](const std::string &w) {
    return w.find(needle) != std::string::npos;
  }));
}

// A fragment file for the load: mount tests (a fresh path per test).
std::filesystem::path tf_fragment(const std::string &dir, const std::string &content) {
  namespace fs = std::filesystem;
  const fs::path d = cvc_test::process_temp_path(dir);
  fs::create_directories(d);
  const fs::path frag = d / "tf_panel.ari";
  std::ofstream(frag) << content;
  return frag;
}

} // namespace

TEST(AriadneTfEditor, SeedsAnEmptyKeyWithTheDefaultModel) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true; // a native editor: nothing composed
  rt.set_root(group({tf_editor("TF", "tf")}));
  rt.render();
  const std::string seeded = cvc::tf::to_string(cvc::tf::model::default_model());
  EXPECT_EQ(tf_val(app, "ui.tf"), seeded);
  EXPECT_EQ(mb.tf_calls, 1);
  EXPECT_EQ(mb.last_tf_key, "ui.tf#TF"); // the resolved bind + the instance id
  EXPECT_EQ(cvc::tf::to_string(mb.last_tf_model), seeded);
  EXPECT_TRUE(mb.last_tf_in.interactive); // interactive_updates defaults on
  EXPECT_EQ(mb.last_tf_in.height, 0.0f);
  EXPECT_DOUBLE_EQ(mb.last_tf_in.lo, 0.0); // an auto domain with no published range: [0, 1]
  EXPECT_DOUBLE_EQ(mb.last_tf_in.hi, 1.0);
  EXPECT_FALSE(mb.saw("text_line:TF")); // drawn natively: no composed rows
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

TEST(AriadneTfEditor, SeedsFromADefaultOrAPresetProp) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  const cvc::tf::model custom = tf_sample();
  rt.set_root(group({
      tf_with(tf_editor("A", "a"), "preset", tf_scalar("hot")),
      tf_with(tf_with(tf_editor("B", "b"), "default", tf_scalar(cvc::tf::to_string(custom))),
              "preset", tf_scalar("hot")),
      tf_with(tf_with(tf_editor("C", "c"), "default", tf_scalar("{not a model")), "preset",
              tf_scalar("cool")),
  }));
  rt.render();
  rt.render();
  EXPECT_EQ(tf_val(app, "ui.a"), cvc::tf::to_string(cvc::tf::model::preset("hot")));
  EXPECT_EQ(tf_val(app, "ui.b"), cvc::tf::to_string(custom)); // default: wins over preset:
  EXPECT_EQ(tf_val(app, "ui.c"), cvc::tf::to_string(cvc::tf::model::preset("cool")));
  const std::vector<std::string> warns = rt.take_reactive_warnings();
  EXPECT_EQ(warns.size(), 1u); // the broken default:, once
  EXPECT_EQ(tf_count(warns, "'C'"), 1);
  EXPECT_EQ(tf_count(warns, "default"), 1);
}

// The scene transfer_function: vocabulary on the widget itself: a standalone editor's starting
// model, the lists replacing their part of the preset.
TEST(AriadneTfEditor, SeedsInlineListsOverThePreset) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  LoadResult lr = load_string(app, R"(
windows:
  - window: W
    children:
      - tf_editor: TF
        bind: tf
        preset: grayscale
        alpha: [[0, 0], [0.5, 0.25], [1, 0.5]]
        isocontours: [{id: bone, at: 0.6, rgb: [1, 0.5, 0]}, 0.3]
        domain: [-1, 3]
        opacity_cubed: true
)");
  ASSERT_TRUE(lr.ok) << lr.error;
  rt.set_root(std::move(lr.root));
  rt.render();
  const cvc::tf::model base = cvc::tf::model::preset("grayscale");
  const cvc::tf::model m = tf_parse(tf_val(app, "ui.tf"));
  ASSERT_EQ(m.color.size(), base.color.size()); // the preset's colour ramp, untouched
  for (std::size_t i = 0; i < m.color.size(); ++i) {
    EXPECT_NEAR(m.color[i].at, base.color[i].at, 1e-6);
    EXPECT_NEAR(m.color[i].r, base.color[i].r, 1e-4);
    EXPECT_NEAR(m.color[i].g, base.color[i].g, 1e-4);
    EXPECT_NEAR(m.color[i].b, base.color[i].b, 1e-4);
  }
  ASSERT_EQ(m.alpha.size(), 3u);
  EXPECT_NEAR(m.alpha[1].at, 0.5, 1e-6);
  EXPECT_NEAR(m.alpha[1].a, 0.25, 1e-4);
  EXPECT_NEAR(m.alpha[2].a, 0.5, 1e-4);
  ASSERT_EQ(m.isocontours.size(), 2u); // sorted: the bare 0.3 first, given a fresh id
  EXPECT_NEAR(m.isocontours[0].at, 0.3, 1e-6);
  EXPECT_FALSE(m.isocontours[0].id.empty());
  EXPECT_EQ(m.isocontours[1].id, "bone");
  EXPECT_TRUE(m.isocontours[1].has_rgb);
  EXPECT_NEAR(m.isocontours[1].g, 0.5f, 1e-4);
  EXPECT_FALSE(m.domain.automatic);
  EXPECT_DOUBLE_EQ(m.domain.min, -1.0);
  EXPECT_DOUBLE_EQ(m.domain.max, 3.0);
  EXPECT_TRUE(m.opacity_cubed);
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

TEST(AriadneTfEditor, RespectsAnExistingModel) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  const cvc::tf::model custom = tf_sample();
  tf_set(app, "ui.tf", cvc::tf::to_string(custom));
  rt.set_root(group({tf_with(tf_editor("TF", "tf"), "preset", tf_scalar("hot"))}));
  rt.render();
  EXPECT_EQ(tf_val(app, "ui.tf"), cvc::tf::to_string(custom)); // not re-seeded
  EXPECT_EQ(cvc::tf::to_string(mb.last_tf_model), cvc::tf::to_string(custom));
  // A valid non-canonical spelling (the roadmap's map nodes) is read, and left as written.
  const std::string map_form = R"({"color":[{"at":0,"rgb":[0,0,0]},{"at":1,"rgb":[1,1,1]}],)"
                               R"("alpha":[{"at":0,"a":0},{"at":1,"a":1}]})";
  tf_set(app, "ui.tf", map_form);
  rt.render();
  EXPECT_EQ(tf_val(app, "ui.tf"), map_form);
  ASSERT_EQ(mb.last_tf_model.color.size(), 2u);
  EXPECT_NEAR(mb.last_tf_model.color[1].r, 1.f, 1e-6);
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

TEST(AriadneTfEditor, BackendCommitWritesTheNormalizedModelAndFiresOn) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  Widget w = tf_editor("TF", "tf");
  w.on = "tf_changed";
  int fired = 0;
  rt.on("tf_changed", [&] { ++fired; });
  rt.set_root(group({w}));
  rt.render(); // seeds
  rt.drain();
  EXPECT_EQ(fired, 0); // seeding is not an edit
  cvc::tf::model edit; // unsorted, no endpoints: the core normalizes before it writes
  edit.color = {{0.7, 0.f, 0.f, 1.f}, {0.2, 1.f, 0.f, 0.f}};
  edit.alpha = {{0.5, 0.5f}};
  mb.tf_ret.changed = mb.tf_ret.committed = true;
  mb.tf_ret.model = edit;
  rt.render();
  rt.drain();
  cvc::tf::model expect = edit;
  expect.normalize();
  EXPECT_EQ(tf_val(app, "ui.tf"), cvc::tf::to_string(expect));
  EXPECT_EQ(fired, 1);
  // The same commit again changes nothing: no write, no second on:.
  rt.render();
  rt.drain();
  EXPECT_EQ(fired, 1);
  EXPECT_EQ(cvc::tf::to_string(mb.last_tf_model), cvc::tf::to_string(expect)); // what it draws
}

// Two editors on one model -- a document's Transfer function window and an editor in a tool's tab,
// say: an edit committed through either is the model, and the other draws it on the next frame,
// in either direction; a write from anywhere else (a script, a peer, a binding's fit) reaches both.
TEST(AriadneTfEditor, TwoEditorsOnOneModelEachDrawTheOthersEdits) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  Widget a = tf_editor("A", "tf");
  a.id = "tf_a";
  Widget b = tf_editor("B", "tf");
  b.id = "tf_b";
  rt.set_root(group({a, b}));
  rt.render(); // the first seeds the key; the second shows that seed
  rt.drain();
  const std::string ka = "ui.tf#tf_a", kb = "ui.tf#tf_b";
  ASSERT_EQ(mb.tf_models.count(ka), 1u);
  ASSERT_EQ(mb.tf_models.count(kb), 1u);
  const std::string seeded = tf_val(app, "ui.tf");
  EXPECT_EQ(cvc::tf::to_string(mb.tf_models[ka]), seeded);
  EXPECT_EQ(cvc::tf::to_string(mb.tf_models[kb]), seeded);

  const auto commit = [&](const std::string &key, const cvc::tf::model &m) {
    TfEdit e;
    e.drawn = e.changed = e.committed = true;
    e.model = m;
    mb.tf_ret_by_key[key] = e;
    rt.render(); // the edit lands
    rt.drain();
    mb.tf_ret_by_key.clear();
    rt.render(); // both editors draw what the key holds now
    rt.drain();
  };

  // A drags: the model is A's edit, and B draws it.
  const cvc::tf::model first = tf_sample();
  commit(ka, first);
  EXPECT_EQ(tf_val(app, "ui.tf"), cvc::tf::to_string(first));
  EXPECT_EQ(cvc::tf::to_string(mb.tf_models[kb]), cvc::tf::to_string(first));
  EXPECT_EQ(cvc::tf::to_string(mb.tf_models[ka]), cvc::tf::to_string(first));

  // B drags it on: A follows.
  cvc::tf::model second = first;
  second.alpha = {{0.0, 0.f}, {0.4, 0.9f}, {1.0, 0.2f}};
  second.normalize();
  commit(kb, second);
  EXPECT_EQ(tf_val(app, "ui.tf"), cvc::tf::to_string(second));
  EXPECT_EQ(cvc::tf::to_string(mb.tf_models[ka]), cvc::tf::to_string(second));
  EXPECT_EQ(cvc::tf::to_string(mb.tf_models[kb]), cvc::tf::to_string(second));

  // Someone else writes the key: both draw it.
  const std::string grey = cvc::tf::to_string(cvc::tf::model::preset("grayscale"));
  tf_set(app, "ui.tf", grey);
  rt.render();
  rt.drain();
  EXPECT_EQ(cvc::tf::to_string(mb.tf_models[ka]), grey);
  EXPECT_EQ(cvc::tf::to_string(mb.tf_models[kb]), grey);
}

TEST(AriadneTfEditor, UncommittedEditDoesNotWrite) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  rt.set_root(
      group({tf_with(tf_with(tf_editor("TF", "tf"), "interactive_updates", tf_scalar("false")),
                     "height", tf_scalar("140"))}));
  rt.render();
  EXPECT_FALSE(mb.last_tf_in.interactive); // commit on release
  EXPECT_EQ(mb.last_tf_in.height, 140.0f);
  const std::string seeded = tf_val(app, "ui.tf");
  mb.tf_ret.changed = true; // a drag in flight: the backend holds the working model
  mb.tf_ret.model = tf_sample();
  rt.render();
  EXPECT_EQ(tf_val(app, "ui.tf"), seeded);
}

TEST(AriadneTfEditor, ViewIsSeededAndPersistedUnderTreeId) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  Widget w = tf_with(tf_editor("TF", "tf"), "layers", tf_list({"contour_tree"}));
  w.id = "skull_tf";
  rt.set_root(group({w}));
  rt.render();
  const std::string v = "ui.tree.skull_tf.view.";
  EXPECT_EQ(mb.last_tf_key, "ui.tf#skull_tf");
  EXPECT_EQ(tf_val(app, v + "histogram"), "0"); // layers: replaces the default layer set
  EXPECT_EQ(tf_val(app, v + "contour_tree"), "1");
  EXPECT_EQ(tf_val(app, v + "contour_spectrum"), "0");
  EXPECT_EQ(tf_val(app, v + "color"), "1");
  EXPECT_EQ(tf_val(app, v + "opacity"), "1");
  EXPECT_EQ(tf_val(app, v + "zoom"), cvc::tf::range_to_string(0.0, 1.0));
  EXPECT_TRUE(mb.last_tf_in.view.show_contour_tree);
  EXPECT_FALSE(mb.last_tf_in.view.show_histogram);
  // A zoom / layer change the backend reports persists ...
  mb.tf_ret.view_changed = true;
  mb.tf_ret.view = mb.last_tf_in.view;
  mb.tf_ret.view.zoom_lo = 0.25;
  mb.tf_ret.view.zoom_hi = 0.75;
  mb.tf_ret.view.show_histogram = true;
  rt.render();
  EXPECT_EQ(tf_val(app, v + "zoom"), cvc::tf::range_to_string(0.25, 0.75));
  EXPECT_EQ(tf_val(app, v + "histogram"), "1");
  // ... and is what the backend gets next frame: the state, not props, is the authority.
  mb.tf_ret.view_changed = false;
  rt.render();
  EXPECT_NEAR(mb.last_tf_in.view.zoom_lo, 0.25, 1e-9);
  EXPECT_NEAR(mb.last_tf_in.view.zoom_hi, 0.75, 1e-9);
  EXPECT_TRUE(mb.last_tf_in.view.show_histogram);
  // A write from outside the editor (a checkbox bound to the key) reaches it too.
  tf_set(app, v + "histogram", "0");
  rt.render();
  EXPECT_FALSE(mb.last_tf_in.view.show_histogram);
}

TEST(AriadneTfEditor, LazyOverlaysAreRequestedOnceAndTheRequestOnlyGrows) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  rt.set_root(group({tf_with(tf_editor("A", "tf"), "layers", tf_list({"contour_spectrum"})),
                     tf_with(tf_editor("B", "tf"), "layers", tf_list({"histogram"}))}));
  rt.render();
  rt.render();
  const std::string req = "ui.tf.overlay_request";
  // Only the costly layer an editor shows is asked for (the histogram is always published).
  EXPECT_EQ(tf_val(app, req), cvc::tf::overlay_bits_to_csv(cvc::tf::overlay_contour_spectrum));
  // B turns its contour tree on (a checkbox bound to its view key): the request grows.
  tf_set(app, "ui.tree.B.view.contour_tree", "1");
  rt.render();
  const unsigned both = cvc::tf::overlay_contour_spectrum | cvc::tf::overlay_contour_tree;
  EXPECT_EQ(cvc::tf::overlay_bits_from_csv(tf_val(app, req)), both);
  // A hides its spectrum: the request never shrinks (another editor may still show the layer).
  tf_set(app, "ui.tree.A.view.contour_spectrum", "0");
  rt.render();
  EXPECT_EQ(cvc::tf::overlay_bits_from_csv(tf_val(app, req)), both);
  // Once the producer has published the layers nobody asks again (here it cleared the request).
  cvc::tf::spectrum_overlay s;
  s.area = s.min_volume = s.max_volume = s.gradient = {0.0, 1.0, 2.0, 1.0};
  cvc::tf::tree_overlay t;
  t.vertices = {{0.5f, 0.0}, {0.5f, 1.0}};
  t.edges = {{0, 1}};
  tf_set(app, "ui.tf.contour_spectrum", cvc::tf::spectrum_to_string(s));
  tf_set(app, "ui.tf.contour_tree", cvc::tf::tree_to_string(t));
  tf_set(app, req, "");
  tf_set(app, "ui.tree.A.view.contour_spectrum", "1");
  rt.render();
  EXPECT_EQ(tf_val(app, req), "");
  EXPECT_EQ(mb.last_tf_overlays.spectrum.size(), 4u); // and the layers reached the backend
  EXPECT_FALSE(mb.last_tf_overlays.tree.empty());
}

TEST(AriadneTfEditor, MalformedModelKeepsTheLastGoodOneAndWarnsOnce) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  const cvc::tf::model good = tf_sample();
  tf_set(app, "ui.tf", cvc::tf::to_string(good));
  rt.set_root(group({tf_editor("TF", "tf")}));
  rt.render();
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
  const std::string bad = "{\"color\": oops";
  tf_set(app, "ui.tf", bad);
  rt.render();
  rt.render();
  rt.render();
  EXPECT_EQ(cvc::tf::to_string(mb.last_tf_model), cvc::tf::to_string(good));
  EXPECT_EQ(tf_val(app, "ui.tf"), bad); // never clobbered by the widget
  const std::vector<std::string> warns = rt.take_reactive_warnings();
  ASSERT_EQ(warns.size(), 1u);
  EXPECT_NE(warns[0].find("does not parse"), std::string::npos) << warns[0];
  // A good model written later is picked up.
  const cvc::tf::model next = cvc::tf::model::preset("hot");
  tf_set(app, "ui.tf", cvc::tf::to_string(next));
  rt.render();
  EXPECT_EQ(cvc::tf::to_string(mb.last_tf_model), cvc::tf::to_string(next));
}

TEST(AriadneTfEditor, AModelThatNeverParsedShowsTheSeedWithoutWritingIt) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  tf_set(app, "ui.tf", "garbage");
  rt.set_root(group({tf_with(tf_editor("TF", "tf"), "preset", tf_scalar("hot"))}));
  rt.render();
  rt.render();
  EXPECT_EQ(tf_val(app, "ui.tf"), "garbage");
  EXPECT_EQ(cvc::tf::to_string(mb.last_tf_model),
            cvc::tf::to_string(cvc::tf::model::preset("hot")));
  EXPECT_EQ(rt.take_reactive_warnings().size(), 1u);
}

TEST(AriadneTfEditor, ComposedFallbackEmitsARowPerNode) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb; // tf_ret.drawn == false: no native editor
  rt.set_backend(&mb);
  const std::string src = cvc::tf::to_string(tf_sample());
  tf_set(app, "ui.tf", src);
  rt.set_root(group({tf_editor("TF", "tf")}));
  rt.render();
  EXPECT_TRUE(mb.saw("tf_editor:TF@ui.tf#TF")); // the backend is asked first ...
  EXPECT_TRUE(mb.saw("text_line:TF"));          // ... then the core composes the editor
  EXPECT_TRUE(mb.saw("text_value:domain=0 .. 1"));
  EXPECT_TRUE(mb.saw("text_value:colour 1=at 0")); // an endpoint is pinned: no position slider
  EXPECT_TRUE(mb.saw("slider_double:colour 2"));
  EXPECT_TRUE(mb.saw("text_value:colour 3=at 1"));
  EXPECT_EQ(mb.times("color:rgb"), 3);
  EXPECT_TRUE(mb.saw_prefix("text_value:rgb=")); // this backend draws no picker: the value as text
  EXPECT_TRUE(mb.saw("slider_double:alpha 1 at 0"));
  EXPECT_TRUE(mb.saw("slider_double:alpha 2"));
  EXPECT_EQ(mb.times("slider_double:opacity"), 1);
  EXPECT_TRUE(mb.saw("slider_double:alpha 3 at 1"));
  EXPECT_TRUE(mb.saw("slider_double:iso bone"));
  EXPECT_EQ(mb.times("button:x"), 3); // colour 2, alpha 2 and bone: endpoints cannot be deleted
  for (const char *b : {"button:+ colour", "button:+ alpha", "button:+ isocontour", "button:reset"})
    EXPECT_TRUE(mb.saw(b)) << b;
  for (const char *c : {"checkbox:opacity cubed", "checkbox:histogram", "checkbox:contour spectrum",
                        "checkbox:contour tree"})
    EXPECT_TRUE(mb.saw(c)) << c;
  EXPECT_FALSE(mb.saw_prefix("set_image:")); // no pixels on this backend: no preview
  EXPECT_EQ(tf_val(app, "ui.tf"), src);      // drawing alone writes nothing
}

// CV8c: Backend::tf_editor's default is the core's editor on canvas(); a backend that draws no
// canvas (canvas()'s default, its text form) gets the whole editor composed, as before, with
// nothing of the picture's left behind: no id pushed and not popped, no menu, no tooltip.
TEST(AriadneTfEditor, WithoutACanvasTheCoresEditorIsComposed) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  mb.tf_default = true;
  rt.set_backend(&mb);
  const std::string src = cvc::tf::to_string(tf_sample());
  tf_set(app, "ui.tf", src);
  rt.set_root(group({tf_editor("TF", "tf")}));
  rt.render();
  EXPECT_TRUE(mb.saw("tf_editor:TF@ui.tf#TF"));
  EXPECT_TRUE(mb.saw("text_line:TF"));
  EXPECT_TRUE(mb.saw("text_value:domain=0 .. 1"));
  EXPECT_TRUE(mb.saw("slider_double:colour 2"));
  EXPECT_TRUE(mb.saw("slider_double:iso bone"));
  EXPECT_TRUE(mb.saw("button:+ isocontour"));
  EXPECT_FALSE(mb.saw_prefix("text_line:canvas ")) << "no canvas's text form printed";
  EXPECT_EQ(mb.times("text_line:TF"), 1) << "the label once";
  int depth = 0;
  for (const std::string &s : mb.log) {
    if (s.rfind("push_id:", 0) == 0)
      ++depth;
    else if (s == "pop_id")
      --depth;
    EXPECT_GE(depth, 0) << s;
  }
  EXPECT_EQ(depth, 0) << "every id pushed is popped";
  EXPECT_EQ(tf_val(app, "ui.tf"), src); // drawing alone writes nothing
  rt.render();
  EXPECT_EQ(tf_val(app, "ui.tf"), src);
}

namespace {

// CV8c: a MockBackend that draws canvases, recording each one it is handed (its label, box and
// fields, and the prims it is given for a pointer over nothing), and the core's editor answering.
struct PicTf : MockBackend {
  struct Drawn {
    std::string label;
    float w = 0, h = 0, bleed = 0;
    bool interactive = false, hover_keys = false, line_width = false;
    std::vector<CanvasPrim> prims;
  };
  std::vector<Drawn> canvases;
  bool terminal = false;
  std::map<std::string, CanvasEvent> pointer; // a canvas's event by its label (its box's size set)
  double now = 0.0;                           // ui_seconds
  PicTf() { tf_default = true; }
  double ui_seconds() const override { return now; }
  Capabilities capabilities() const override {
    Capabilities c = MockBackend::capabilities();
    c.terminal = terminal;
    return c;
  }
  CanvasEvent canvas(const char *label, const CanvasSpec &spec) override {
    rec(std::string("canvas:") + (label ? label : ""));
    const auto given = pointer.find(label ? label : "");
    CanvasEvent ev = given != pointer.end() ? given->second : CanvasEvent{};
    ev.box_w = spec.w;
    ev.box_h = spec.h;
    Drawn d;
    d.label = label ? label : "";
    d.w = spec.w;
    d.h = spec.h;
    d.bleed = spec.bleed;
    d.interactive = spec.interactive;
    d.hover_keys = spec.hover_keys;
    d.line_width = spec.line_width;
    std::uint64_t rev = 0;
    if (spec.prims_for)
      if (const std::vector<CanvasPrim> *p = spec.prims_for(ev, rev))
        d.prims = *p;
    canvases.push_back(std::move(d));
    return ev;
  }
};

// A gradient fill with a colour a vertex, not all one colour: a segment of the colour ramp.
bool tf_has_ramp(const std::vector<CanvasPrim> &prims) {
  for (const CanvasPrim &p : prims) {
    const auto *f = std::get_if<CanvasFill>(&p.what);
    if (!f || !f->gradient || f->rgba.empty() || f->rgba.size() != f->xy.size() / 2)
      continue;
    for (std::uint32_t c : f->rgba)
      if (c != f->rgba.front())
        return true;
  }
  return false;
}

} // namespace

// CV8c: the core's editor is three canvases: the zoom strip (with the label above it), the
// editor's canvas (its height the widget's; Delete and Backspace over it only while a node is
// selected, which nothing is yet) and the axis line under it; the colour ramp among the canvas's
// prims; every id pushed popped.
TEST(AriadneTfEditor, ThePictureIsAStripACanvasAndAnAxis) {
  cvc::app app;
  Runtime rt(app, "ui");
  PicTf be;
  rt.set_backend(&be);
  const std::string src = cvc::tf::to_string(tf_sample());
  tf_set(app, "ui.tf", src);
  rt.set_root(group(
      {tf_editor("TF", "tf"), tf_with(tf_editor("Short", "tf"), "height", tf_scalar("120"))}));
  rt.render();
  ASSERT_EQ(be.canvases.size(), 6u);
  const PicTf::Drawn &strip = be.canvases[0], &main = be.canvases[1], &axis = be.canvases[2];
  EXPECT_EQ(strip.label, "TF");
  EXPECT_FLOAT_EQ(strip.w, 320.f);
  EXPECT_FLOAT_EQ(strip.h, 20.f);
  EXPECT_TRUE(strip.interactive && strip.line_width);
  EXPECT_FALSE(strip.hover_keys);
  EXPECT_EQ(main.label, "");
  EXPECT_FLOAT_EQ(main.w, 320.f);
  EXPECT_FLOAT_EQ(main.h, 160.f);
  EXPECT_TRUE(main.interactive && main.line_width);
  EXPECT_FALSE(main.hover_keys) << "Delete and Backspace only while a node is selected";
  EXPECT_FLOAT_EQ(main.bleed, 6.f) << "the handles reach past the canvas's edge";
  EXPECT_TRUE(tf_has_ramp(main.prims)) << "the colour ramp, a colour a vertex";
  EXPECT_FALSE(axis.interactive);
  EXPECT_FLOAT_EQ(be.canvases[4].h, 120.f) << "height: sets the second editor's canvas";
  EXPECT_FALSE(be.saw("text_line:TF")) << "the label is the strip canvas's, not a line of its own";
  EXPECT_FALSE(be.saw("slider_double:colour 2")) << "no rows under a picture outside a terminal";
  int depth = 0;
  for (const std::string &s : be.log) {
    if (s.rfind("push_id:", 0) == 0)
      ++depth;
    else if (s == "pop_id")
      --depth;
  }
  EXPECT_EQ(depth, 0);
  EXPECT_EQ(tf_val(app, "ui.tf"), src);
}

// CV8c: on a terminal the picture is laid on whole cells (no bleed past the canvas) and the core
// composes the editor's rows of sliders, pickers and buttons under it, without the label again or
// the old preview, so the keyboard reaches every node.
TEST(AriadneTfEditor, OnATerminalTheRowsFollowThePicture) {
  cvc::app app;
  Runtime rt(app, "ui");
  PicTf be;
  be.terminal = true;
  be.caps_bitmap = true;
  rt.set_backend(&be);
  tf_set(app, "ui.tf", cvc::tf::to_string(tf_sample()));
  rt.set_root(group({tf_editor("TF", "tf")}));
  rt.render();
  ASSERT_GE(be.canvases.size(), 3u);
  EXPECT_FLOAT_EQ(be.canvases[1].bleed, 0.f);
  EXPECT_TRUE(be.saw("canvas:TF"));
  EXPECT_FALSE(be.saw("text_line:TF"));
  EXPECT_TRUE(be.saw("text_value:domain=0 .. 1"));
  EXPECT_TRUE(be.saw("slider_double:colour 2"));
  EXPECT_TRUE(be.saw("slider_double:iso bone"));
  EXPECT_TRUE(be.saw("button:+ isocontour"));
  EXPECT_FALSE(be.saw_prefix("set_image:")) << "the picture replaces the preview";
  // The rows come after the picture's canvases.
  const auto at = [&](const std::string &s) {
    return std::find(be.log.begin(), be.log.end(), s) - be.log.begin();
  };
  EXPECT_LT(at("canvas:TF"), at("slider_double:colour 2"));
}

// CV8c: the zoom strip's bar under the pointer gets its tip once the pointer has rested there,
// given right after the strip, while the strip is the backend's last item (a terminal shows a tip
// only over its last item), and not again after the canvas.
TEST(AriadneTfEditor, TheStripsBarTipFollowsTheStrip) {
  cvc::app app;
  Runtime rt(app, "ui");
  PicTf be;
  rt.set_backend(&be);
  tf_set(app, "ui.tf", cvc::tf::to_string(tf_sample()));
  rt.set_root(group({tf_editor("TF", "tf")}));
  CanvasEvent over;
  over.hovered = true;
  over.x = 1.f; // the lower bar, at the strip's left edge
  over.y = 10.f;
  be.pointer["TF"] = over;
  rt.render(); // the pointer arrives on the bar
  EXPECT_FALSE(be.saw_prefix("tooltip:")) << "not before it has rested there";
  be.log.clear();
  be.now = 1.0;
  rt.render();
  const auto at = [&](const std::string &s) {
    return std::find(be.log.begin(), be.log.end(), s) - be.log.begin();
  };
  const auto tip = std::find_if(be.log.begin(), be.log.end(),
                                [](const std::string &s) { return s.rfind("tooltip:", 0) == 0; });
  ASSERT_NE(tip, be.log.end()) << "the bar's tip";
  EXPECT_NE(tip->find("Zoom from 0"), std::string::npos) << *tip;
  EXPECT_LT(at("canvas:TF"), tip - be.log.begin());
  EXPECT_LT(tip - be.log.begin(), at("canvas:")) << "before the editor's canvas";
  EXPECT_EQ(std::count_if(be.log.begin(), be.log.end(),
                          [](const std::string &s) { return s.rfind("tooltip:", 0) == 0; }),
            1);
}

// CV8c: two editors on one key in one group keep the slot they were first drawn with, so hiding
// the first changes nothing of the second's ids (its canvases, menus and drag stay its own).
TEST(AriadneTfEditor, AnEditorsSlotOutlivesTheOthers) {
  cvc::app app;
  Runtime rt(app, "ui");
  PicTf be;
  rt.set_backend(&be);
  tf_set(app, "ui.tf", cvc::tf::to_string(tf_sample()));
  cvc::state::instance(app)("ui.show").value(std::string("1"));
  Widget first = tf_editor("TF", "tf");
  first.visible_when = "(= (state-get \"show\") \"1\")";
  rt.set_root(group({first, tf_editor("TF", "tf")}));
  rt.render();
  EXPECT_EQ(std::count(be.log.begin(), be.log.end(), "push_id:#1"), 1) << "the second's slot";
  cvc::state::instance(app)("ui.show").value(std::string("0"));
  be.log.clear();
  rt.render();
  EXPECT_EQ(std::count(be.log.begin(), be.log.end(), "canvas:TF"), 1) << "the first is hidden";
  EXPECT_EQ(std::count(be.log.begin(), be.log.end(), "push_id:#1"), 1)
      << "the second keeps its slot";
}

TEST(AriadneTfEditor, ComposedSlidersAndButtonsEditTheModel) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  tf_set(app, "ui.tf", cvc::tf::to_string(tf_sample()));
  Widget w = tf_editor("TF", "tf");
  w.on = "tf_changed";
  int fired = 0;
  rt.on("tf_changed", [&] { ++fired; });
  rt.set_root(group({w}));
  rt.render();
  const std::string k = "ui.tf#TF#"; // a composed row's slider key: <backend key>#<row>
  // Slide the isocontour (no data range is published: data units = the normalized axis).
  mb.slider_double_ret[k + "ibone"] = {true, true, 0.8};
  rt.render();
  rt.drain();
  mb.slider_double_ret.clear();
  cvc::tf::model m = tf_parse(tf_val(app, "ui.tf"));
  ASSERT_EQ(m.isocontours.size(), 1u);
  EXPECT_EQ(m.isocontours[0].id, "bone");
  EXPECT_NEAR(m.isocontours[0].at, 0.8, 1e-6);
  EXPECT_EQ(fired, 1);
  // The second opacity node's opacity, and the middle colour node's position, in one frame.
  mb.slider_double_ret[k + "a1a"] = {true, true, 0.9};
  mb.slider_double_ret[k + "c1"] = {true, true, 0.3};
  rt.render();
  mb.slider_double_ret.clear();
  m = tf_parse(tf_val(app, "ui.tf"));
  ASSERT_EQ(m.alpha.size(), 3u);
  EXPECT_NEAR(m.alpha[1].a, 0.9, 1e-4);
  EXPECT_NEAR(m.alpha[1].at, 0.25, 1e-6); // the opacity slider leaves the position alone
  ASSERT_EQ(m.color.size(), 3u);
  EXPECT_NEAR(m.color[1].at, 0.3, 1e-6);
  // + isocontour adds one (in the widest gap); x deletes a non-endpoint node.
  mb.click_button = "+ isocontour";
  rt.render();
  m = tf_parse(tf_val(app, "ui.tf"));
  ASSERT_EQ(m.isocontours.size(), 2u);
  EXPECT_NE(m.isocontours[0].id, m.isocontours[1].id);
  EXPECT_GT(std::abs(m.isocontours[0].at - m.isocontours[1].at), 0.1);
  mb.click_button = "x"; // every row's x reports a click: one delete per list this frame
  rt.render();
  mb.click_button.clear();
  m = tf_parse(tf_val(app, "ui.tf"));
  ASSERT_EQ(m.color.size(), 2u); // the endpoints survive
  EXPECT_DOUBLE_EQ(m.color[0].at, 0.0);
  EXPECT_DOUBLE_EQ(m.color[1].at, 1.0);
  EXPECT_EQ(m.alpha.size(), 2u);
  EXPECT_EQ(m.isocontours.size(), 1u);
}

TEST(AriadneTfEditor, ComposedSlidersWorkInDataUnits) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  tf_set(app, "ui.tf", cvc::tf::to_string(tf_sample()));
  tf_set(app, "ui.tf.range", cvc::tf::range_to_string(-10.0, 10.0)); // the auto domain
  rt.set_root(group({tf_editor("TF", "tf")}));
  rt.render();
  EXPECT_TRUE(mb.saw("text_value:domain=-10 .. 10"));
  EXPECT_TRUE(mb.saw("text_value:colour 1=at -10"));
  mb.slider_double_ret["ui.tf#TF#ibone"] = {true, true, 5.0}; // the isovalue, in data units
  rt.render();
  const cvc::tf::model m = tf_parse(tf_val(app, "ui.tf"));
  ASSERT_EQ(m.isocontours.size(), 1u);
  EXPECT_NEAR(m.isocontours[0].at, 0.75, 1e-6); // stored normalized
}

TEST(AriadneTfEditor, ComposedResetKeepsTheDomain) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::tf::model start = tf_sample();
  start.domain.automatic = false;
  start.domain.min = -8.0;
  start.domain.max = 8.0;
  start.resolution = 512;
  tf_set(app, "ui.tf", cvc::tf::to_string(start));
  rt.set_root(group({tf_editor("TF", "tf")}));
  rt.render();
  mb.click_button = "reset";
  rt.render();
  mb.click_button.clear();
  cvc::tf::model expect = cvc::tf::model::default_model();
  expect.domain = start.domain;
  expect.resolution = 512;
  EXPECT_EQ(tf_val(app, "ui.tf"), cvc::tf::to_string(expect));
}

TEST(AriadneTfEditor, ComposedTogglesLayersAndOpacityCubed) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  tf_set(app, "ui.tf", cvc::tf::to_string(tf_sample()));
  rt.set_root(group({tf_editor("TF", "tf")}));
  rt.render();
  EXPECT_EQ(tf_val(app, "ui.tree.TF.view.contour_tree"), "0");
  EXPECT_EQ(tf_val(app, "ui.tf.overlay_request"), "");
  mb.checkbox_by_label["contour tree"] = {true, true, true};
  mb.checkbox_by_label["opacity cubed"] = {true, true, true};
  rt.render();
  mb.checkbox_by_label.clear();
  EXPECT_EQ(tf_val(app, "ui.tree.TF.view.contour_tree"), "1");
  EXPECT_EQ(tf_val(app, "ui.tf.overlay_request"),
            cvc::tf::overlay_bits_to_csv(cvc::tf::overlay_contour_tree));
  EXPECT_TRUE(tf_parse(tf_val(app, "ui.tf")).opacity_cubed);
}

TEST(AriadneTfEditor, ComposedPreviewIsRasterizedOnlyWhenItChanges) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  mb.caps_bitmap = true; // a backend that shows pixels gets the preview raster
  rt.set_backend(&mb);
  tf_set(app, "ui.tf", cvc::tf::to_string(tf_sample()));
  rt.set_root(group({tf_editor("TF", "tf")}));
  rt.render();
  rt.render();
  const std::string img = "tf_editor:ui.tf#TF";
  EXPECT_EQ(mb.times("set_image:" + img), 1); // rasterized once ...
  EXPECT_EQ(mb.times("image:" + img), 2);     // ... and drawn every frame
  tf_set(app, "ui.tf", cvc::tf::to_string(cvc::tf::model::preset("hot")));
  rt.render();
  EXPECT_EQ(mb.times("set_image:" + img), 2); // a new model re-rasterizes
  tf_set(app, "ui.tf.histogram", cvc::tf::histogram_to_string({1.0, 2.0, 3.0}));
  rt.render();
  EXPECT_EQ(mb.times("set_image:" + img), 3); // so does a newly published layer
  rt.render();
  EXPECT_EQ(mb.times("set_image:" + img), 3);
}

TEST(AriadneTfEditor, PublishedOverlaysReachTheBackend) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  tf_set(app, "ui.tf", cvc::tf::to_string(tf_sample()));
  tf_set(app, "ui.tf.range", cvc::tf::range_to_string(-2.0, 6.0));
  tf_set(app, "ui.tf.histogram", cvc::tf::histogram_to_string({1.0, 2.0, 3.0, 4.0}));
  tf_set(app, "ui.tf.overlay_status", "computing the contour tree");
  rt.set_root(group({tf_editor("TF", "tf")}));
  rt.render();
  EXPECT_TRUE(mb.last_tf_overlays.has_range);
  EXPECT_NEAR(mb.last_tf_in.lo, -2.0, 1e-9); // the auto domain follows the published range
  EXPECT_NEAR(mb.last_tf_in.hi, 6.0, 1e-9);
  EXPECT_EQ(mb.last_tf_overlays.histogram.size(), 4u);
  EXPECT_EQ(mb.last_tf_overlays.status, "computing the contour tree");
  // A later publish reaches it the next frame.
  tf_set(app, "ui.tf.histogram", cvc::tf::histogram_to_string({5.0, 6.0}));
  rt.render();
  EXPECT_EQ(mb.last_tf_overlays.histogram.size(), 2u);
  // An explicit domain wins over the published range.
  cvc::tf::model fixed = tf_sample();
  fixed.domain.automatic = false;
  fixed.domain.min = 0.0;
  fixed.domain.max = 10.0;
  tf_set(app, "ui.tf", cvc::tf::to_string(fixed));
  rt.render();
  EXPECT_NEAR(mb.last_tf_in.lo, 0.0, 1e-9);
  EXPECT_NEAR(mb.last_tf_in.hi, 10.0, 1e-9);
}

// A mesher's interval (fe_lab publishes <tf>.interval = "<id_a>,<id_b>") reaches the backend as the
// two isocontour ids, only while both are in the model; and the composed preview re-renders for it.
TEST(AriadneTfEditor, TheMeshedIntervalReachesTheBackend) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  cvc::tf::model m = tf_sample(); // bone at 0.6
  cvc::tf::isocontour skin, lung;
  skin.id = "skin";
  skin.at = 0.3;
  lung.id = "lung";
  lung.at = 0.1;
  m.isocontours.push_back(skin);
  m.isocontours.push_back(lung);
  m.normalize();
  tf_set(app, "ui.tf", cvc::tf::to_string(m));
  rt.set_root(group({tf_editor("TF", "tf")}));
  rt.render();
  EXPECT_TRUE(mb.last_tf_in.interval_a.empty()); // nothing published
  EXPECT_TRUE(mb.last_tf_in.interval_b.empty());
  tf_set(app, "ui.tf.interval", "bone,skin");
  rt.render();
  EXPECT_EQ(mb.last_tf_in.interval_a, "bone");
  EXPECT_EQ(mb.last_tf_in.interval_b, "skin");
  tf_set(app, "ui.tf.interval", "skin,bone"); // the order is the mesher's (isovalue, isovalue2)
  rt.render();
  EXPECT_EQ(mb.last_tf_in.interval_a, "skin");
  EXPECT_EQ(mb.last_tf_in.interval_b, "bone");
  // An id the model no longer has (deleted, the mesher not yet caught up): no band.
  tf_set(app, "ui.tf.interval", "skin,gone");
  rt.render();
  EXPECT_TRUE(mb.last_tf_in.interval_a.empty());
  EXPECT_TRUE(mb.last_tf_in.interval_b.empty());
  tf_set(app, "ui.tf.interval", "");
  rt.render();
  EXPECT_TRUE(mb.last_tf_in.interval_a.empty());

  // The composed editor's preview: a published interval re-rasterizes it, an unchanged one not.
  cvc::app app2;
  Runtime rt2(app2, "ui");
  MockBackend mc;
  mc.caps_bitmap = true;
  rt2.set_backend(&mc);
  tf_set(app2, "ui.tf", cvc::tf::to_string(m));
  rt2.set_root(group({tf_editor("TF", "tf")}));
  rt2.render();
  const std::string img = "set_image:tf_editor:ui.tf#TF";
  EXPECT_EQ(mc.times(img), 1);
  tf_set(app2, "ui.tf.interval", "lung,bone");
  rt2.render();
  EXPECT_EQ(mc.times(img), 2);
  rt2.render();
  EXPECT_EQ(mc.times(img), 2);
}

// Through a load: link hole the interval is read beside the hole's TARGET, like the overlays.
TEST(AriadneTfEditor, ALinkHoleReachesTheParentsInterval) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const std::filesystem::path frag =
      tf_fragment("ariadne_tf_interval_hole", "root:\n  - tf_editor: TF\n    bind: tf\n");
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  const std::string parent = "ui.demo.scene.domain.transfer_function";
  cvc::tf::model m = tf_sample();
  cvc::tf::isocontour skin;
  skin.id = "skin";
  skin.at = 0.3;
  m.isocontours.push_back(skin);
  m.normalize();
  tf_set(app, parent, cvc::tf::to_string(m));
  tf_set(app, parent + ".interval", "skin,bone");
  LoadResult lr =
      load_string(app, "windows:\n  - window: W\n    children:\n      - load: " + frag.string() +
                           "\n        as: rf\n        link:\n          tf: "
                           "scene.domain.transfer_function\n");
  ASSERT_TRUE(lr.ok) << lr.error;
  rt.set_root(std::move(lr.root));
  rt.render();
  EXPECT_EQ(mb.last_tf_in.interval_a, "skin");
  EXPECT_EQ(mb.last_tf_in.interval_b, "bone");
}

TEST(AriadneTfEditor, PropsRedirectTheOverlaySources) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  tf_set(app, "ui.tf", cvc::tf::to_string(tf_sample()));
  tf_set(app, "ui.tf.range", cvc::tf::range_to_string(0.0, 1000.0)); // not read: redirected
  tf_set(app, "ui.stats.range", cvc::tf::range_to_string(5.0, 15.0));
  tf_set(app, "ui.stats.hist", cvc::tf::histogram_to_string({1.0, 1.0, 1.0}));
  rt.set_root(group({tf_with(tf_with(tf_editor("TF", "tf"), "range", tf_scalar("stats.range")),
                             "histogram", tf_scalar("stats.hist"))}));
  rt.render();
  EXPECT_NEAR(mb.last_tf_in.lo, 5.0, 1e-9); // the redirect is a bind, resolved in the scope
  EXPECT_NEAR(mb.last_tf_in.hi, 15.0, 1e-9);
  EXPECT_EQ(mb.last_tf_overlays.histogram.size(), 3u);
}

TEST(AriadneTfEditor, TwoEditorsOnOneModelKeepTheirOwnKeyAndView) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  rt.set_root(group({tf_editor("Main", "tf"),
                     tf_with(tf_editor("Inset", "tf"), "layers", tf_list({"contour_tree"}))}));
  rt.render();
  EXPECT_TRUE(mb.saw("tf_editor:Main@ui.tf#Main")); // one model, two gestures
  EXPECT_TRUE(mb.saw("tf_editor:Inset@ui.tf#Inset"));
  EXPECT_EQ(tf_val(app, "ui.tree.Main.view.contour_tree"), "0");
  EXPECT_EQ(tf_val(app, "ui.tree.Inset.view.contour_tree"), "1");
  // An edit through one is what the other draws: both report it, it is written once.
  const cvc::tf::model cool = cvc::tf::model::preset("cool");
  mb.tf_ret.committed = mb.tf_ret.changed = true;
  mb.tf_ret.model = cool;
  rt.render();
  mb.tf_ret.committed = mb.tf_ret.changed = false;
  mb.log.clear();
  rt.render();
  EXPECT_EQ(tf_val(app, "ui.tf"), cvc::tf::to_string(cool));
  EXPECT_EQ(cvc::tf::to_string(mb.last_tf_model), cvc::tf::to_string(cool)); // Inset's frame
}

TEST(AriadneTfEditor, BindsResolveInsideALoadMount) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const std::filesystem::path frag =
      tf_fragment("ariadne_tf_mount", "root:\n  - tf_editor: TF\n    bind: tf\n"
                                      "    layers: [contour_spectrum]\n");
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  LoadResult lr =
      load_string(app, "windows:\n  - window: W\n    children:\n      - load: " + frag.string() +
                           "\n        as: rf\n");
  ASSERT_TRUE(lr.ok) << lr.error;
  rt.set_root(std::move(lr.root));
  rt.render();
  const std::string sub = "ui.demo.includes.rf.";
  EXPECT_EQ(tf_val(app, sub + "tf"), cvc::tf::to_string(cvc::tf::model::default_model()));
  EXPECT_EQ(mb.last_tf_key, sub + "tf#TF");
  EXPECT_EQ(tf_val(app, sub + "tree.TF.view.contour_spectrum"), "1");
  EXPECT_EQ(tf_val(app, sub + "tf.overlay_request"),
            cvc::tf::overlay_bits_to_csv(cvc::tf::overlay_contour_spectrum));
  EXPECT_EQ(tf_val(app, "ui.demo.tf"), ""); // nothing at the document scope
}

// A module given a parent's model through ONE link hole still sees the layers published beside the
// target (keys under a hole are its own children, not the target's) and asks the target's producer.
TEST(AriadneTfEditor, ALinkHoleReachesTheParentsModelAndLayers) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const std::filesystem::path frag =
      tf_fragment("ariadne_tf_hole", "root:\n  - tf_editor: TF\n    bind: tf\n"
                                     "    layers: [contour_spectrum]\n");
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  const std::string parent = "ui.demo.scene.vol.transfer_function";
  tf_set(app, parent, cvc::tf::to_string(tf_sample()));
  tf_set(app, parent + ".range", cvc::tf::range_to_string(-4.0, 4.0));
  tf_set(app, parent + ".histogram", cvc::tf::histogram_to_string({1.0, 2.0}));
  LoadResult lr = load_string(
      app, "windows:\n  - window: W\n    children:\n      - load: " + frag.string() +
               "\n        as: rf\n        link:\n          tf: scene.vol.transfer_function\n");
  ASSERT_TRUE(lr.ok) << lr.error;
  rt.set_root(std::move(lr.root));
  rt.render();
  EXPECT_EQ(cvc::tf::to_string(mb.last_tf_model), cvc::tf::to_string(tf_sample()));
  EXPECT_NEAR(mb.last_tf_in.lo, -4.0, 1e-9);
  EXPECT_NEAR(mb.last_tf_in.hi, 4.0, 1e-9);
  EXPECT_EQ(mb.last_tf_overlays.histogram.size(), 2u);
  EXPECT_EQ(tf_val(app, parent + ".overlay_request"),
            cvc::tf::overlay_bits_to_csv(cvc::tf::overlay_contour_spectrum));
  // An edit writes through the (read-write) hole to the parent's model.
  const cvc::tf::model hot = cvc::tf::model::preset("hot");
  mb.tf_ret.committed = mb.tf_ret.changed = true;
  mb.tf_ret.model = hot;
  rt.render();
  EXPECT_EQ(tf_val(app, parent), cvc::tf::to_string(hot));
}

// ---- §10 tf_editor: props typing, locale and no-op commits (review C6/C7/C8) -------------------

namespace {

Value tf_seq(std::vector<Value> items) {
  Value v;
  v.kind = Value::Kind::Sequence;
  v.items = std::move(items);
  return v;
}

Value tf_map(std::vector<Value::Entry> entries) {
  Value v;
  v.kind = Value::Kind::Map;
  v.entries = std::move(entries);
  return v;
}

// LC_NUMERIC switched to a decimal-comma locale for one scope (inactive when the host has none).
class DecimalCommaLocale {
public:
  DecimalCommaLocale() {
    if (const char *cur = std::setlocale(LC_NUMERIC, nullptr))
      saved_ = cur;
    for (const char *name : {"de_DE.UTF-8", "de_DE.utf8", "de_DE", "de-DE", "German_Germany.1252",
                             "fr_FR.UTF-8", "fr-FR", "French_France.1252"}) {
      if (!std::setlocale(LC_NUMERIC, name))
        continue;
      char buf[16];
      std::snprintf(buf, sizeof(buf), "%.1f", 0.5);
      if (std::string(buf) == "0,5") {
        active_ = true;
        return;
      }
    }
    restore();
  }
  ~DecimalCommaLocale() { restore(); }
  DecimalCommaLocale(const DecimalCommaLocale &) = delete;
  DecimalCommaLocale &operator=(const DecimalCommaLocale &) = delete;
  bool active() const { return active_; }

private:
  void restore() { std::setlocale(LC_NUMERIC, saved_.empty() ? "C" : saved_.c_str()); }
  std::string saved_;
  bool active_ = false;
};

} // namespace

// The inline seed lists and a YAML-map default: become model JSON in the core. A decimal-comma C
// locale must not reach that JSON ("0,5" splits one number into two and drops the whole seed).
TEST(AriadneTfEditor, InlineSeedIsLocaleIndependent) {
  DecimalCommaLocale comma;
  if (!comma.active())
    GTEST_SKIP() << "no decimal-comma locale on this host";
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  Widget a = tf_with(tf_editor("A", "a"), "alpha",
                     tf_seq({tf_list({"0", "0"}), tf_list({"0.5", "0.25"}), tf_list({"1", "1"})}));
  a = tf_with(std::move(a), "isocontours",
              tf_seq({tf_map({{"id", tf_scalar("bone")}, {"at", tf_scalar("0.6")}})}));
  a = tf_with(std::move(a), "domain", tf_list({"-1.5", "2.5"}));
  const Value dflt =
      tf_map({{"color", tf_seq({tf_list({"0", "0", "0", "0"}), tf_list({"0.5", "1", "0", "0"}),
                                tf_list({"1", "1", "1", "1"})})},
              {"domain", tf_scalar("auto")}});
  rt.set_root(group({a, tf_with(tf_editor("B", "b"), "default", dflt)}));
  rt.render();
  const cvc::tf::model ma = tf_parse(tf_val(app, "ui.a"));
  ASSERT_EQ(ma.alpha.size(), 3u);
  EXPECT_NEAR(ma.alpha[1].at, 0.5, 1e-9);
  EXPECT_NEAR(ma.alpha[1].a, 0.25, 1e-6);
  ASSERT_EQ(ma.isocontours.size(), 1u);
  EXPECT_EQ(ma.isocontours[0].id, "bone");
  EXPECT_NEAR(ma.isocontours[0].at, 0.6, 1e-9);
  EXPECT_FALSE(ma.domain.automatic);
  EXPECT_DOUBLE_EQ(ma.domain.min, -1.5);
  EXPECT_DOUBLE_EQ(ma.domain.max, 2.5);
  const cvc::tf::model mb_model = tf_parse(tf_val(app, "ui.b"));
  ASSERT_EQ(mb_model.color.size(), 3u);
  EXPECT_NEAR(mb_model.color[1].at, 0.5, 1e-9);
  EXPECT_NEAR(mb_model.color[1].r, 1.f, 1e-6);
  EXPECT_TRUE(mb_model.domain.automatic);
  const std::vector<std::string> warns = rt.take_reactive_warnings();
  EXPECT_TRUE(warns.empty()) << warns.front();
}

// Props keep no YAML type, so the core types each value by the model's schema, not by its text: an
// isocontour id is a string however it reads, a flag takes the loader's flag() spellings (any
// case; an unknown one keeps the default), a number is a number.
TEST(AriadneTfEditor, PropsAreTypedByTheSchemaNotGuessedFromTheText) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  LoadResult lr = load_string(app, R"(
windows:
  - window: W
    children:
      - tf_editor: TF
        bind: tf
        opacity_cubed: True
        alpha: [[0, 0], [0.5, 0.25], [1, 1]]
        isocontours: [{id: "01", at: 0.25}, {id: 7, at: 0.75}]
        domain: AUTO
        interactive_updates: True
        show_color: YES
        show_opacity: Off
        show_isocontours: maybe
        log_histogram: TRUE
        info: On
)");
  ASSERT_TRUE(lr.ok) << lr.error;
  rt.set_root(std::move(lr.root));
  rt.render();
  const cvc::tf::model m = tf_parse(tf_val(app, "ui.tf"));
  EXPECT_TRUE(m.opacity_cubed);  // `True` is a YAML boolean, as the scene loader reads it
  ASSERT_EQ(m.alpha.size(), 3u); // ... so the rest of the inline seed is not thrown away
  EXPECT_NEAR(m.alpha[1].a, 0.25, 1e-6);
  ASSERT_EQ(m.isocontours.size(), 2u);
  EXPECT_EQ(m.isocontours[0].id, "01"); // a string, not the number 1
  EXPECT_EQ(m.isocontours[1].id, "7");
  EXPECT_TRUE(m.domain.automatic);
  EXPECT_TRUE(mb.last_tf_in.interactive);
  EXPECT_TRUE(mb.last_tf_in.view.show_color);
  EXPECT_FALSE(mb.last_tf_in.view.show_opacity);
  EXPECT_TRUE(mb.last_tf_in.view.show_isocontours); // not a boolean: the default stays
  EXPECT_TRUE(mb.last_tf_in.view.log_histogram);
  EXPECT_TRUE(mb.last_tf_in.view.show_info);
  const std::vector<std::string> warns = rt.take_reactive_warnings();
  EXPECT_TRUE(warns.empty()) << warns.front();
}

// A commit that leaves the model as it is writes nothing and fires nothing, even when the key holds
// a valid spelling that to_string does not reproduce (the roadmap's map nodes, "{}", a script's).
TEST(AriadneTfEditor, ANoOpCommitLeavesANonCanonicalKeyAlone) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  mb.tf_ret.drawn = true;
  Widget w = tf_editor("TF", "tf");
  w.on = "tf_changed";
  int fired = 0;
  rt.on("tf_changed", [&] { ++fired; });
  const std::string map_form = R"({"color":[{"at":0,"rgb":[0,0,0]},{"at":1,"rgb":[1,1,1]}],)"
                               R"("alpha":[{"at":0,"a":0},{"at":1,"a":1}]})";
  tf_set(app, "ui.tf", map_form);
  rt.set_root(group({w}));
  rt.render();
  // The backend commits exactly what it was shown (ImGui's Reset or Presets > the current one).
  mb.tf_ret.changed = mb.tf_ret.committed = true;
  mb.tf_ret.model = mb.last_tf_model;
  rt.render();
  rt.drain();
  EXPECT_EQ(tf_val(app, "ui.tf"), map_form);
  EXPECT_EQ(fired, 0);
  // A real change still writes the canonical string and fires once.
  const cvc::tf::model hot = cvc::tf::model::preset("hot");
  mb.tf_ret.model = hot;
  rt.render();
  rt.drain();
  EXPECT_EQ(tf_val(app, "ui.tf"), cvc::tf::to_string(hot));
  EXPECT_EQ(fired, 1);
}

TEST(AriadneTfEditor, ComposedResetOfTheDefaultModelWritesNothing) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb; // no native editor: the core composes one
  rt.set_backend(&mb);
  Widget w = tf_editor("TF", "tf");
  w.on = "tf_changed";
  int fired = 0;
  rt.on("tf_changed", [&] { ++fired; });
  tf_set(app, "ui.tf", "{}"); // the default model, spelled by a script
  rt.set_root(group({w}));
  rt.render();
  mb.click_button = "reset";
  rt.render();
  mb.click_button.clear();
  rt.drain();
  EXPECT_EQ(tf_val(app, "ui.tf"), "{}");
  EXPECT_EQ(fired, 0);
}

// ── AppRuntime: host menus and the scene between documents ──────────────────────────────────────

namespace {

// Counts the adapter calls AppRuntime::load makes, in order.
struct LogSceneAdapter : SceneAdapter {
  std::vector<std::string> log;
  void realize(const Scene &, const std::string &, std::vector<std::string> *) override {
    log.push_back("realize");
  }
  void clear() override { log.push_back("clear"); }
  void no_scene() override { log.push_back("no_scene"); }
  void sync_visibility(cvc::app &) override {}
  void tick() override {}
};

// `text` as the document `name`, in this process's own folder for them.
std::string write_doc(const std::string &name, const std::string &text) {
  const std::filesystem::path dir = cvc_test::process_temp_path("ariadne_runtime_docs");
  std::filesystem::create_directories(dir);
  const std::filesystem::path p = dir / name;
  std::ofstream(p) << text;
  return p.string();
}

// The positions of the begin_menu calls in the walk, by label (-1: never begun).
long menu_at(const MockBackend &mb, const std::string &label) {
  const auto it = std::find(mb.log.begin(), mb.log.end(), "begin_menu:" + label);
  return it == mb.log.end() ? -1 : static_cast<long>(it - mb.log.begin());
}

} // namespace

namespace {

// Keeps the count function AppRuntime gives its adapter (a scene node's repeat: expression).
struct CountSceneAdapter : SceneAdapter {
  CountFn count;
  void set_count_fn(CountFn fn) override { count = std::move(fn); }
  void realize(const Scene &, const std::string &, std::vector<std::string> *) override {}
  void sync_visibility(cvc::app &) override {}
  void tick() override {}
};

} // namespace

// §5.4 a scene node's repeat: (expr) is counted on the document's read lane, as a widget's
// repeat: is: AppRuntime hands its adapter Runtime::eval_count, and takes it back when it goes.
TEST(AriadneAppRuntime, SceneRepeatCountsOnTheReadLane) {
  cvc::app app;
  CountSceneAdapter scene;
  {
    AppRuntime art(app, "ui.docs.r", &scene);
    ASSERT_TRUE(static_cast<bool>(scene.count));
    cvc::state::instance(app)("ui.docs.r.pins").value(std::string("7"));
    EXPECT_EQ(scene.count("(state-get \"pins\")"), 7); // a number string, from the prefix
    EXPECT_EQ(scene.count("(* 2 3.9)"), 7);            // a double, truncated
    EXPECT_EQ(scene.count("(- 0 5)"), 0);              // never negative
    EXPECT_EQ(scene.count("(* 1000 1000)"), 4096);     // the widget cap
    cvc::state::instance(app)("ui.docs.r.pins").value(std::string("2"));
    EXPECT_EQ(scene.count("(state-get \"pins\")"), 2); // re-read once it changed
    EXPECT_EQ(scene.count("(nope"), 0);                // broken: 0, said once
    bool said = false;
    for (const std::string &w : art.runtime().take_reactive_warnings())
      said = said || w.find("(nope") != std::string::npos;
    EXPECT_TRUE(said);
  }
  EXPECT_FALSE(static_cast<bool>(scene.count)); // the runtime went: nothing to call
}

// A host's menus (a gallery's Demos) go first in every document's menubar, and give a document
// without one a menubar of their own; set_root gets them too.
TEST(AriadneAppRuntime, HostMenusLeadEveryDocumentsMenubar) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  MockBackend mb;
  AppRuntime art(app, "ui.docs.d");
  art.set_backend(mb);
  art.set_host_menus({menu("Demos", {menu_action("other", "gallery:1")})});

  art.load(write_doc("host_menus_a.ari", "meta: {min_libcvc: 3.4.0}\n"
                                         "menubar:\n"
                                         "  - menu: File\n"
                                         "    items:\n"
                                         "      - menu_item: Quit\n"
                                         "        on: quit\n"));
  art.runtime().render();
  ASSERT_GE(menu_at(mb, "Demos"), 0);
  EXPECT_LT(menu_at(mb, "Demos"), menu_at(mb, "File"));
  EXPECT_EQ(std::count(mb.log.begin(), mb.log.end(), "begin_menubar"), 1); // one bar, not two

  mb.log.clear();
  art.load(write_doc("host_menus_b.ari", "meta: {min_libcvc: 3.4.0}\n"
                                         "root:\n"
                                         "  - text: no menubar here\n"));
  art.runtime().render();
  EXPECT_TRUE(mb.saw("begin_menubar"));
  EXPECT_GE(menu_at(mb, "Demos"), 0);
  EXPECT_TRUE(mb.saw("menu_action:other"));

  mb.log.clear();
  art.set_root(group({text("built in C++")}));
  art.runtime().render();
  EXPECT_GE(menu_at(mb, "Demos"), 0);
}

// A host's windows (set_host_windows) go in every document it mounts, closed until
// tree.<id>.open is set, and never beside a window of the document's with the same id. arigl's is
// the http_cache component, whose Clear button is AppRuntime's http_cache.clear: it empties the
// app's HTTP cache, which enable_net registered.
TEST(AriadneAppRuntime, HostWindowsAndTheHttpCacheWindowsClear) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "built without an HTTP backend";
  namespace fs = std::filesystem;
  const fs::path ariadne_dir = fs::path(__FILE__).parent_path().parent_path() / "ariadne";
  if (!fs::is_regular_file(ariadne_dir / "components" / "http_cache.ari"))
    GTEST_SKIP() << "component sources not found at " << ariadne_dir.string();
  struct Server : cvc::net::HttpClient {
    int sends = 0;
    cvc::net::HttpResponse send(const cvc::net::HttpRequest &req) override {
      ++sends;
      return http_ok(200, "body of " + req.url, {"Cache-Control: max-age=300"}, req.url);
    }
  };
  cvc::app app;
  auto *net = new Server();
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(net));
  MockBackend mb;
  AppRuntime art(app, "ui.docs.d");
  art.set_backend(mb);
  art.add_component_path(ariadne_dir.string());
  ASSERT_EQ(art.enable_net(allow({"http://api.test"})), "");
  ASSERT_TRUE(has_http_cache(app));
  register_cvc_uri_handler(app, {ariadne_dir.string()});
  LoadResult win = load_string(
      app, "import: cvc://components/http_cache.ari\nwindows:\n  - include: http_cache\n");
  ASSERT_TRUE(win.ok) << win.error;
  const auto at = std::find_if(win.root.children.begin(), win.root.children.end(),
                               [](const Widget &c) { return c.kind == Kind::Window; });
  ASSERT_NE(at, win.root.children.end());
  art.set_host_windows({*at});

  auto &st = cvc::state::instance(app);
  EXPECT_EQ(resolve(app, "http://api.test/a").content, "body of http://api.test/a");
  EXPECT_EQ(resolve(app, "http://api.test/a").content, "body of http://api.test/a");
  EXPECT_EQ(net->sends, 1) << "the second read came from the cache";
  EXPECT_EQ(st("sys.net.http_cache.stats.entries").value(), "1");

  art.load(write_doc("host_windows_a.ari", "meta: {min_libcvc: 3.4.0}\n"
                                           "root:\n"
                                           "  - text: a feed\n"));
  EXPECT_EQ(st("ui.docs.d.tree.http_cache.open").value(), "0") << "closed until asked for";
  art.runtime().render();
  EXPECT_FALSE(mb.saw("begin_window:Network cache(closable)"));

  st("ui.docs.d.tree.http_cache.open").value(1);
  mb.log.clear();
  art.runtime().render();
  ASSERT_TRUE(mb.saw("begin_window:Network cache(closable)"));
  EXPECT_TRUE(mb.saw("text_value:Entries=1")) << "it shows the app's cache";
  EXPECT_TRUE(mb.saw("text_value:Hits=1"));
  ASSERT_TRUE(mb.saw("button:Clear"));

  mb.click_button = "Clear";
  art.runtime().render();
  mb.click_button.clear();
  art.drain();
  EXPECT_EQ(st("sys.net.http_cache.stats.entries").value(), "0") << "Clear emptied it";
  EXPECT_EQ(resolve(app, "http://api.test/a").content, "body of http://api.test/a");
  EXPECT_EQ(net->sends, 2) << "cleared: fetched again";

  // A document with a window of that id keeps its own; the host's is not added beside it.
  art.load(write_doc("host_windows_b.ari", "meta: {min_libcvc: 3.4.0}\n"
                                           "import: cvc://components/http_cache.ari\n"
                                           "windows:\n"
                                           "  - include: http_cache\n"
                                           "    args: { title: Mine }\n"));
  mb.log.clear();
  art.runtime().render();
  EXPECT_TRUE(mb.saw("begin_window:Mine(closable)"));
  EXPECT_FALSE(mb.saw("begin_window:Network cache(closable)"));
}

// With document_menus("Document") among the host's menus the bar is the host's and the same for
// every document: the document's menus are submenus of Document, which is greyed out (not dropped)
// for a document without any.
TEST(AriadneAppRuntime, HostMenuBarStaysTheSameAcrossDocuments) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  MockBackend mb;
  AppRuntime art(app, "ui.docs.d");
  art.set_backend(mb);
  art.set_host_menus({menu("Demos", {menu_action("other", "gallery:1")}),
                      AppRuntime::document_menus("Document"),
                      menu("Settings", {menu_action("Grid", "grid")})});
  art.load(write_doc("host_bar_a.ari", "meta: {min_libcvc: 3.4.0}\n"
                                       "menubar:\n"
                                       "  - menu: File\n"
                                       "    items:\n"
                                       "      - menu_item: Quit\n"
                                       "        on: quit\n"
                                       "  - menu: Gallery\n"
                                       "    items:\n"
                                       "      - menu_item: Next\n"
                                       "        on: next\n"));
  art.runtime().render();
  const std::vector<std::string> top = {"Demos", "Document", "Settings"};
  ASSERT_GE(menu_at(mb, "Demos"), 0);
  EXPECT_LT(menu_at(mb, "Demos"), menu_at(mb, "Document"));
  EXPECT_LT(menu_at(mb, "Document"), menu_at(mb, "File")); // inside Document, in order
  EXPECT_LT(menu_at(mb, "File"), menu_at(mb, "Gallery"));
  EXPECT_LT(menu_at(mb, "Gallery"), menu_at(mb, "Settings"));
  EXPECT_FALSE(mb.saw("begin_disabled"));

  mb.log.clear();
  art.load(write_doc("host_bar_b.ari", "meta: {min_libcvc: 3.4.0}\n"
                                       "root:\n"
                                       "  - text: no menubar here\n"));
  art.runtime().render();
  for (const std::string &m : top)
    EXPECT_GE(menu_at(mb, m), 0) << m;
  EXPECT_EQ(menu_at(mb, "File"), -1);
  const auto dis = std::find(mb.log.begin(), mb.log.end(), "begin_disabled");
  ASSERT_NE(dis, mb.log.end());
  EXPECT_EQ(*(dis + 1), "begin_menu:Document"); // the empty Document menu, greyed out
}

// With an unlabelled document_menus() the document's menus stand in the bar as written, among the
// host's; a host menu named like one of them adds its items to it after a separator.
TEST(AriadneAppRuntime, HostMenusBesideTheDocumentsOwn) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  MockBackend mb;
  AppRuntime art(app, "ui.docs.d");
  art.set_backend(mb);
  art.set_host_menus(
      {AppRuntime::document_menus(), menu("Settings", {menu_action("Grid", "grid")})});
  art.load(write_doc("host_beside_a.ari", "meta: {min_libcvc: 3.4.0}\n"
                                          "menubar:\n"
                                          "  - menu: Sim\n"
                                          "    items:\n"
                                          "      - menu_item: Quit\n"
                                          "        on: quit\n"
                                          "  - menu: Settings\n"
                                          "    items:\n"
                                          "      - menu_item: Panel\n"
                                          "        on: panel\n"));
  art.runtime().render();
  EXPECT_LT(menu_at(mb, "Sim"), menu_at(mb, "Settings"));
  EXPECT_EQ(std::count(mb.log.begin(), mb.log.end(), "begin_menu:Settings"), 1);
  const auto at = [&](const std::string &e) {
    return std::find(mb.log.begin(), mb.log.end(), e) - mb.log.begin();
  };
  EXPECT_LT(at("menu_action:Panel"), at("separator"));
  EXPECT_LT(at("separator"), at("menu_action:Grid"));

  mb.log.clear();
  art.load(write_doc("host_beside_b.ari", "meta: {min_libcvc: 3.4.0}\n"
                                          "menubar:\n"
                                          "  - menu: Sim\n"
                                          "    items:\n"
                                          "      - menu_item: Quit\n"
                                          "        on: quit\n"));
  art.runtime().render();
  EXPECT_LT(menu_at(mb, "Sim"), menu_at(mb, "Settings")); // the host's own, after the document's
  EXPECT_FALSE(mb.saw("separator"));
}

// §5.9: a host's menus count as the document's for the Windows menu. arigl's Settings >
// Controls... opens the Controls window, so the Windows menu, after the host's menus, lists only
// the document's.
TEST(AriadneAppRuntime, TheWindowsMenuLeavesOutWhatTheHostsMenusOpen) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  MockBackend mb;
  AppRuntime art(app, "ui.docs.d");
  art.set_backend(mb);
  art.set_host_menus(
      {AppRuntime::document_menus(),
       menu("Settings", {menu_toggle("Controls...", "tree.ariadne_keys.open", false)})});
  art.set_host_keys({});
  art.load(write_doc("host_windows_menu.ari", "meta: {min_libcvc: 3.4.0}\n"
                                              "windows:\n"
                                              "  - window: Panel\n"
                                              "    closable: true\n"
                                              "    children:\n"
                                              "      - text: body\n"));
  art.runtime().render();
  ASSERT_GE(menu_at(mb, "Windows"), 0);
  EXPECT_LT(menu_at(mb, "Settings"), menu_at(mb, "Windows"));
  EXPECT_EQ(std::count(mb.log.begin(), mb.log.end(), "begin_menubar"), 1); // one bar, the host's
  EXPECT_TRUE(mb.saw("toggle:Panel"));
  EXPECT_FALSE(mb.saw("toggle:Controls")) << "Settings > Controls... opens it";

  // Without such a menu the Controls window is listed: the one way to open it.
  cvc::app app2;
  MockBackend mb2;
  AppRuntime plain(app2, "ui.docs.d");
  plain.set_backend(mb2);
  plain.set_host_keys({});
  plain.load(write_doc("host_windows_menu.ari", "meta: {min_libcvc: 3.4.0}\n"
                                                "windows:\n"
                                                "  - window: Panel\n"
                                                "    closable: true\n"
                                                "    children:\n"
                                                "      - text: body\n"));
  plain.runtime().render();
  EXPECT_TRUE(mb2.saw("toggle:Panel"));
  EXPECT_TRUE(mb2.saw("toggle:Controls"));
  EXPECT_FALSE(mb2.saw("begin_window:Controls(closable)")) << "listed, but still closed";
}

// Every document a host mounts after set_host_keys gets a Controls window: closed until
// tree.ariadne_keys.open is set, a row per binding (the document's keys:, then the host's) whose
// Change button names it in tree.ariadne_keys.capture, and each binding's default keys seeded.
// With no keys at all it says so.
TEST(AriadneAppRuntime, KeysWindowListsTheDocumentsAndTheHostsKeys) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  MockBackend mb;
  AppRuntime art(app, "ui.docs.d");
  art.set_backend(mb);
  art.set_host_keys({{"camera_forward", "Forward", "Camera", {}, "", "/cam.keys.forward"}});
  cvc::state::instance(app)("cam.keys.forward").value(std::string("w"));
  art.load(write_doc("keys_window_a.ari", "meta: {min_libcvc: 3.4.0}\n"
                                          "keys:\n"
                                          "  next:\n"
                                          "    label: Next item\n"
                                          "    key: [Right, PageDown]\n"
                                          "    on: (state-set \"n\" 1)\n"));
  auto &st = cvc::state::instance(app);
  EXPECT_EQ(st("ui.docs.d.keys.next").value(), "Right, PageDown");
  art.runtime().render();
  EXPECT_FALSE(mb.saw("begin_window:Controls(closable)")) << "closed until asked for";

  st("ui.docs.d.tree.ariadne_keys.open").value(1);
  mb.log.clear();
  art.runtime().render();
  ASSERT_TRUE(mb.saw("begin_window:Controls(closable)"));
  EXPECT_TRUE(mb.saw("text_line:Next item"));
  EXPECT_TRUE(mb.saw("text_value:=Right, PageDown"));
  EXPECT_TRUE(mb.saw("text_line:Camera"));
  EXPECT_TRUE(mb.saw("text_line:Forward"));
  EXPECT_TRUE(mb.saw("text_value:=w"));
  EXPECT_TRUE(mb.saw("push_id:key_next"));
  EXPECT_TRUE(mb.saw("push_id:key_camera_forward"));
  EXPECT_EQ(std::count(mb.log.begin(), mb.log.end(), "button:Change"), 2);

  // Change names its binding in the capture -- the key post_input then reads.
  mb.button_click = true; // the mock clicks every button: the last row's wins
  art.runtime().render();
  mb.button_click = false;
  art.drain();
  EXPECT_EQ(st("ui.docs.d.tree.ariadne_keys.capture").value(), "camera_forward");
  EXPECT_TRUE(art.runtime().key_capture_pending());
  art.drain(); // the row shows the wait from the next drain on (a bound text: nothing to evaluate)
  mb.log.clear();
  art.runtime().render();
  EXPECT_TRUE(mb.saw(std::string("text_value:=") + kKeyPrompt));
  EXPECT_TRUE(mb.saw("text_value:=Right, PageDown")) << "the other rows still show their keys";
  InputEvent up;
  up.kind = InputEvent::Kind::KeyDown;
  up.key = "Up";
  art.runtime().post_input(up);
  art.drain();
  EXPECT_EQ(st("cam.keys.forward").value(), "Up") << "the next key down is the binding's key";
  EXPECT_EQ(st("ui.docs.d.tree.ariadne_keys.capture").value(), "");
  mb.log.clear();
  art.runtime().render();
  EXPECT_TRUE(mb.saw("text_value:=Up")) << "and its row shows it";
  EXPECT_FALSE(mb.saw(std::string("text_value:=") + kKeyPrompt));

  art.set_host_keys({});
  mb.log.clear();
  art.load(write_doc("keys_window_b.ari", "meta: {min_libcvc: 3.4.0}\n"
                                          "root:\n"
                                          "  - text: no keys here\n"));
  art.runtime().render();
  EXPECT_TRUE(mb.saw("begin_window:Controls(closable)")) << "still open, and still there";
  EXPECT_TRUE(mb.saw("text_line:No keys to change here."));
}

// A binding's Change names it in the capture as its id is, whatever the id holds: the button's
// program quotes it, so a quote or a backslash in it is kept and nothing in it runs.
TEST(AriadneAppRuntime, KeysWindowChangeKeepsTheIdAsItIs) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  MockBackend mb;
  AppRuntime art(app, "ui.docs.q");
  art.set_backend(mb);
  const std::string id = "say \\\"hi\" (state-set \"ran\" 1)";
  art.set_host_keys({{id, "Odd", "", {}, "", "/odd.keys"}});
  art.load(write_doc("keys_window_q.ari", "meta: {min_libcvc: 3.4.0}\n"
                                          "root:\n"
                                          "  - text: hi\n"));
  auto &st = cvc::state::instance(app);
  st("ui.docs.q.tree.ariadne_keys.open").value(1);
  art.runtime().render();
  mb.button_click = true;
  art.runtime().render();
  mb.button_click = false;
  art.drain();
  EXPECT_EQ(st("ui.docs.q.tree.ariadne_keys.capture").value(), id);
  EXPECT_EQ(st.findDescendant("ui.docs.q.ran"), nullptr) << "nothing in the id ran";
}

// A binding the host reads a gamepad for (KeyBinding::pad_path) has a gamepad column beside its
// keys, seeded with its defaults, and a Change of its own: the next gamepad input pressed
// (post_pad_press) is its new one. Keys go on waiting, and Escape keeps the old one; a gamepad
// input pressed with no gamepad Change waiting binds nothing.
TEST(AriadneAppRuntime, KeysWindowRebindsAGamepadInput) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  MockBackend mb;
  AppRuntime art(app, "ui.docs.d");
  art.set_backend(mb);
  art.set_host_keys({{"walk_forward",
                      "Walk forward",
                      "Avatar",
                      {"W"},
                      "",
                      "/av.keys.forward",
                      {"LeftY-"},
                      "/av.pad.forward"},
                     {"camera_up", "Up", "Camera", {"E"}, "", "/cam.keys.up"}});
  art.load(write_doc("pad_window.ari", "meta: {min_libcvc: 3.4.0}\nroot:\n  - text: hi\n"));
  auto &st = cvc::state::instance(app);
  EXPECT_EQ(st("av.pad.forward").value(), "LeftY-") << "seeded with its default";
  st("ui.docs.d.tree.ariadne_keys.open").value(1);
  art.drain();
  mb.log.clear();
  art.runtime().render();
  EXPECT_TRUE(mb.saw("text_value:=W"));
  EXPECT_TRUE(mb.saw("text_value:=LeftY-")) << "the gamepad column";
  EXPECT_TRUE(mb.saw("push_id:pad"));
  EXPECT_EQ(std::count(mb.log.begin(), mb.log.end(), "button:Change"), 3)
      << "the keys' Change on each row, the gamepad's on the one row that has one";

  const std::string capture = "ui.docs.d.tree.ariadne_keys.capture";
  art.runtime().post_pad_press("A");
  art.drain();
  EXPECT_EQ(st("av.pad.forward").value(), "LeftY-") << "no gamepad Change waiting: nothing";

  st(capture).value(std::string(kPadCapture) + "walk_forward"); // its gamepad Change
  art.drain();
  mb.log.clear();
  art.runtime().render();
  EXPECT_TRUE(mb.saw(std::string("text_value:=") + kPadPrompt));
  EXPECT_TRUE(mb.saw("text_value:=W")) << "its keys still shown";
  InputEvent key;
  key.kind = InputEvent::Kind::KeyDown;
  key.key = "Up";
  art.runtime().post_input(key);
  art.drain();
  EXPECT_EQ(st("av.keys.forward").value(), "W") << "a key binds nothing to a gamepad Change";
  EXPECT_EQ(st(capture).value(), std::string(kPadCapture) + "walk_forward") << "still waiting";
  art.runtime().post_pad_press("RT");
  art.drain();
  EXPECT_EQ(st("av.pad.forward").value(), "RT");
  EXPECT_EQ(st(capture).value(), "");
  mb.log.clear();
  art.runtime().render();
  EXPECT_TRUE(mb.saw("text_value:=RT")) << "and its row shows it";

  st(capture).value(std::string(kPadCapture) + "walk_forward");
  key.key = "Escape";
  art.runtime().post_input(key);
  art.drain();
  EXPECT_EQ(st("av.pad.forward").value(), "RT") << "Escape keeps the old one";
  EXPECT_EQ(st(capture).value(), "");
}

// The Controls window shows the host's mouse settings above the keys (set_host_mouse), bound where
// its camera reads them: the look (drag to look, or mouse look), whether a drag steers, the
// sensitivity, the inverted axes, and a note on what the look does there.
TEST(AriadneAppRuntime, ControlsWindowShowsTheHostsMouseSettings) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  MockBackend mb;
  AppRuntime art(app, "ui.docs.d");
  art.set_backend(mb);
  MouseControls m;
  m.look = "/cam.settings.mouse_look";
  m.steer = "/cam.settings.primary_drag_steers";
  m.steer_label = "Drag the floor to face it";
  m.sensitivity = "/cam.settings.mouse_sensitivity";
  m.invert_y = "/cam.settings.invert_pitch";
  m.invert_x = "/cam.settings.invert_yaw";
  m.distance = "/cam.orbit.distance";
  m.first_person = "/cam.settings.first_person";
  m.note = "Click the scene to start.";
  art.set_host_mouse(m);
  auto &st = cvc::state::instance(app);
  st("cam.settings.mouse_look").value(0); // the camera's own seeds
  st("cam.settings.mouse_sensitivity").value(0.25);
  st("cam.settings.invert_pitch").value(0);
  art.load(write_doc("controls_mouse.ari", "meta: {min_libcvc: 3.4.0}\n"
                                           "root:\n"
                                           "  - text: no keys here\n"));
  st("ui.docs.d.tree.ariadne_keys.open").value(1);
  art.runtime().render();
  ASSERT_TRUE(mb.saw("begin_window:Controls(closable)")) << "set_host_mouse alone gives the window";
  EXPECT_TRUE(mb.saw("combo:Look=0")) << "drag to look, as the camera has it";
  EXPECT_TRUE(mb.saw("checkbox:Drag the floor to face it")) << "in the host's words";
  EXPECT_TRUE(mb.saw("checkbox:Mouse look in first person"));
  EXPECT_TRUE(mb.saw("slider_double:Sensitivity"));
  EXPECT_TRUE(mb.saw("checkbox:Invert up/down"));
  EXPECT_TRUE(mb.saw("checkbox:Invert left/right"));
  EXPECT_TRUE(mb.saw("slider_double:Camera distance"));
  EXPECT_TRUE(mb.saw("text_line:Click the scene to start."));
  const std::ptrdiff_t mouse = log_index(mb, "text_line:Mouse and camera"),
                       keys = log_index(mb, "text_line:No keys to change here.");
  ASSERT_GE(mouse, 0);
  EXPECT_LT(mouse, keys) << "the mouse first, then the keys";

  // Picking Mouse look, and inverting up/down, write where the camera reads them.
  mb.combo_ret = IndexEdit{true, true, 1};
  mb.checkbox_by_label["Invert up/down"] = BoolEdit{true, true, true};
  mb.checkbox_by_label["Drag the floor to face it"] = BoolEdit{true, true, true};
  art.runtime().render();
  mb.combo_ret = IndexEdit{};
  mb.checkbox_by_label.clear();
  EXPECT_EQ(st("cam.settings.mouse_look").value(), "1");
  EXPECT_EQ(st("cam.settings.invert_pitch").value(), "1");
  EXPECT_EQ(st("cam.settings.primary_drag_steers").value(), "1");
  mb.log.clear();
  art.runtime().render();
  EXPECT_TRUE(mb.saw("combo:Look=1"));

  // A host without them: no Mouse rows.
  cvc::app app2;
  MockBackend mb2;
  AppRuntime plain(app2, "ui.docs.d");
  plain.set_backend(mb2);
  plain.set_host_keys({});
  plain.load(write_doc("controls_mouse.ari", "meta: {min_libcvc: 3.4.0}\n"
                                             "root:\n"
                                             "  - text: no keys here\n"));
  cvc::state::instance(app2)("ui.docs.d.tree.ariadne_keys.open").value(1);
  plain.runtime().render();
  ASSERT_TRUE(mb2.saw("begin_window:Controls(closable)"));
  EXPECT_FALSE(mb2.saw("text_line:Mouse and camera"));
  EXPECT_FALSE(mb2.saw_prefix("combo:Look"));
}

// Documents a host loads in turn share the prefix, so each new document's key defaults replace an
// earlier one's for the same binding id, where a reload of the same file (under any spelling)
// keeps the keys the user chose. A new document's windows are laid out afresh: the backend is told
// (reset_layout), and each window's first frame takes no geometry persisted by the last document
// -- only its own authored pos, marked as authored.
TEST(AriadneAppRuntime, EachNewDocumentHasItsOwnKeyDefaultsAndLayout) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  MockBackend mb;
  AppRuntime art(app, "ui.docs.e");
  art.set_backend(mb);
  auto &st = cvc::state::instance(app);
  const std::string a = write_doc("own_keys_a.ari", "meta: {min_libcvc: 3.4.0}\n"
                                                    "keys:\n"
                                                    "  next:\n"
                                                    "    key: Right\n"
                                                    "    on: (state-set \"n\" 1)\n"
                                                    "  toggle:\n"
                                                    "    key: T\n"
                                                    "    on: (state-set \"t\" 1)\n"
                                                    "windows:\n"
                                                    "  - window: Panel\n"
                                                    "    children:\n"
                                                    "      - text: a\n");
  art.load(a);
  EXPECT_EQ(st("ui.docs.e.keys.next").value(), "Right");
  art.runtime().render();
  EXPECT_EQ(mb.layout_resets, 0) << "the first document has nothing to forget";
  st("ui.docs.e.keys.next").value(std::string("Up")); // the user's key

  const std::filesystem::path pa(a);
  art.load((pa.parent_path() / "." / pa.filename()).string()); // a reload, spelled otherwise
  EXPECT_EQ(st("ui.docs.e.keys.next").value(), "Up") << "a reload keeps the user's key";
  art.runtime().render();
  EXPECT_EQ(mb.layout_resets, 0) << "and the windows where the user put them";

  st("ui.docs.e.tree.Panel.geometry").value(std::string("300,400,200,100")); // a's Panel
  st("ui.docs.e.tree.Split.tracks").value(std::string("40,50"));             // a's Split
  art.load(write_doc("own_keys_b.ari", "meta: {min_libcvc: 3.4.0}\n"
                                       "keys:\n"
                                       "  next:\n"
                                       "    key: Space\n"
                                       "    on: (state-set \"n\" 2)\n"
                                       "  toggle:\n"
                                       "    label: Toggle\n"
                                       "    on: (state-set \"t\" 2)\n"
                                       "windows:\n"
                                       "  - window: Panel\n"
                                       "    pos: [5, 6]\n"
                                       "    children:\n"
                                       "      - text: b\n"
                                       "  - window: Split\n"
                                       "    layout:\n"
                                       "      kind: grid\n"
                                       "      row_heights: [90, auto]\n"
                                       "      resizable: true\n"
                                       "    children:\n"
                                       "      - text: top\n"
                                       "      - text: bottom\n"));
  EXPECT_EQ(st("ui.docs.e.keys.next").value(), "Space") << "b's default, not a's key";
  EXPECT_EQ(st("ui.docs.e.keys.toggle").value(), "") << "b's toggle has no key, not a's T";
  mb.seeded_geom_called = false;
  mb.seeded_tracks_called = false;
  art.runtime().render();
  EXPECT_FALSE(mb.seeded_tracks_called) << "a's Split's dragged panes are not b's";
  EXPECT_EQ(mb.layout_resets, 1);
  ASSERT_TRUE(mb.seeded_geom_called);
  EXPECT_TRUE(mb.seeded_geom.authored) << "b's own pos, not a's persisted Panel";
  EXPECT_FLOAT_EQ(mb.seeded_geom.x, 5.0f);
  EXPECT_FLOAT_EQ(mb.seeded_geom.y, 6.0f);
  mb.seeded_geom = WindowGeom{};
  art.runtime().render();
  EXPECT_EQ(mb.layout_resets, 1) << "once";
  EXPECT_FALSE(mb.seeded_geom.authored) << "then what is persisted, as before";
  EXPECT_FLOAT_EQ(mb.seeded_geom.x, 300.0f);
}

// A document's init: runs after its keys: defaults are in, so it can set a key of its own (from
// the command line, say) -- on its first load as on any other.
TEST(AriadneAppRuntime, InitCanSetAKeyOverItsDefault) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  MockBackend mb;
  AppRuntime art(app, "ui.docs.i");
  art.set_backend(mb);
  art.load(write_doc("init_key.ari", "meta: {min_libcvc: 3.4.0}\n"
                                     "init: (state-set \"keys.next\" \"Space\")\n"
                                     "keys:\n"
                                     "  next:\n"
                                     "    key: Right\n"
                                     "    on: (state-set \"n\" 1)\n"));
  EXPECT_EQ(cvc::state::instance(app)("ui.docs.i.keys.next").value(), "Space");
}

// The Controls window offers the host's UI size first (set_host_ui_size), bound where the host
// keeps it: the list shows the size the host has, and a pick writes a number the host reads back.
TEST(AriadneAppRuntime, ControlsWindowOffersTheHostsUiSize) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  MockBackend mb;
  AppRuntime art(app, "ui.docs.d");
  art.set_backend(mb);
  art.set_host_ui_size({"/view.ui.scale"});
  auto &st = cvc::state::instance(app);
  st("view.ui.scale").value(1.25); // the overlay's own, written as it writes it: a touch device's
  art.load(write_doc("controls_ui_size.ari", "meta: {min_libcvc: 3.4.0}\n"
                                             "root:\n"
                                             "  - text: no keys here\n"));
  st("ui.docs.d.tree.ariadne_keys.open").value(1);
  art.runtime().render();
  ASSERT_TRUE(mb.saw("begin_window:Controls(closable)"))
      << "set_host_ui_size alone gives the window";
  EXPECT_TRUE(mb.saw("combo:UI size=2")) << "125%, the size the host has";
  const auto at = [&](const std::string &line) {
    return std::find(mb.log.begin(), mb.log.end(), line) - mb.log.begin();
  };
  EXPECT_LT(at("text_line:Display"), at("text_line:No keys to change here."))
      << "the UI size first, then the keys";
  EXPECT_FALSE(mb.saw("slider_double:Scroll friction")) << "no friction unless the host offers it";

  mb.combo_ret = IndexEdit{true, true, 3}; // 150%
  art.runtime().render();
  mb.combo_ret = IndexEdit{};
  EXPECT_EQ(st("view.ui.scale").value(), "1.5");
  EXPECT_DOUBLE_EQ(st("view.ui.scale").value<double>(), 1.5);
  mb.log.clear();
  art.runtime().render();
  EXPECT_TRUE(mb.saw("combo:UI size=3"));

  // A host without one: no Display rows.
  cvc::app app2;
  MockBackend mb2;
  AppRuntime plain(app2, "ui.docs.d");
  plain.set_backend(mb2);
  plain.set_host_keys({});
  plain.load(write_doc("controls_ui_size.ari", "meta: {min_libcvc: 3.4.0}\n"
                                               "root:\n"
                                               "  - text: no keys here\n"));
  cvc::state::instance(app2)("ui.docs.d.tree.ariadne_keys.open").value(1);
  plain.runtime().render();
  ASSERT_TRUE(mb2.saw("begin_window:Controls(closable)"));
  EXPECT_FALSE(mb2.saw("text_line:Display"));
  EXPECT_FALSE(mb2.saw_prefix("combo:UI size"));
}

// On a touch screen the host offers how fast a finger's fling slows as well
// (UiSizeControl::scroll_friction): a slider under the UI size, bound where the host keeps it.
TEST(AriadneAppRuntime, ControlsWindowOffersTheScrollFriction) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  MockBackend mb;
  AppRuntime art(app, "ui.docs.d");
  art.set_backend(mb);
  UiSizeControl ui;
  ui.path = "/view.ui.scale";
  ui.scroll_friction = "/view.ui.scroll_friction";
  art.set_host_ui_size(ui);
  auto &st = cvc::state::instance(app);
  st("view.ui.scale").value(1.25);
  st("view.ui.scroll_friction").value(2.0); // the overlay's own
  art.load(write_doc("controls_friction.ari", "meta: {min_libcvc: 3.4.0}\n"
                                              "root:\n"
                                              "  - text: no keys here\n"));
  st("ui.docs.d.tree.ariadne_keys.open").value(1);
  art.runtime().render();
  ASSERT_TRUE(mb.saw("slider_double:Scroll friction"));
  const auto at = [&](const std::string &line) {
    return std::find(mb.log.begin(), mb.log.end(), line) - mb.log.begin();
  };
  EXPECT_LT(at("combo:UI size=2"), at("slider_double:Scroll friction")) << "under the UI size";
  EXPECT_LT(at("slider_double:Scroll friction"), at("text_line:No keys to change here."))
      << "and before the keys";

  mb.slider_double_ret["view.ui.scroll_friction"] = DoubleEdit{true, true, 8.0};
  art.runtime().render();
  mb.slider_double_ret.clear();
  EXPECT_DOUBLE_EQ(st("view.ui.scroll_friction").value<double>(), 8.0);
}

// Every load clears the last document's scene before anything is realized -- a host switching
// documents, or a reload -- and does so even when the new document declares no scene.
TEST(AriadneAppRuntime, EachLoadClearsTheLastScene) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  MockBackend mb;
  LogSceneAdapter scene;
  AppRuntime art(app, "ui.docs.s", &scene);
  art.set_backend(mb);
  const std::string with_scene =
      write_doc("clear_scene_a.ari", "meta: {min_libcvc: 3.4.0}\n"
                                     "scene:\n"
                                     "  nodes:\n"
                                     "    - node: box\n"
                                     "      source: { file: stanford.bunny }\n");
  art.load(with_scene);
  art.load(with_scene);
  art.load(write_doc("clear_scene_b.ari", "meta: {min_libcvc: 3.4.0}\nroot:\n  - text: x\n"));
  // A document without a scene is told so (a GL host hides its default grid, axes and bounds box).
  EXPECT_EQ(scene.log, (std::vector<std::string>{"clear", "realize", "clear", "realize", "clear",
                                                 "no_scene"}));
}

// Widgets a person meets first (nicotina's sign-in form): two unnamed rows in one window are two
// grids, an autofocus: field takes focus when it appears, and a password: field reaches the
// backend masked.
TEST(AriadneRuntime, UnnamedGridsInOneWindowGetDistinctIds) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  LoadResult lr = load_string(app, "windows:\n"
                                   "  - window: W\n"
                                   "    children:\n"
                                   "      - type: group\n"
                                   "        layout: {kind: horizontal}\n"
                                   "        children: [{text: a}, {text: b}]\n"
                                   "      - type: group\n"
                                   "        layout: {kind: horizontal}\n"
                                   "        children: [{text: c}]\n"
                                   "      - type: group\n"
                                   "        id: named\n"
                                   "        layout: {kind: grid, col_widths: [auto, auto]}\n"
                                   "        children: [{text: d}]\n");
  ASSERT_TRUE(lr.ok) << lr.error;
  rt.set_root(std::move(lr.root));
  rt.render();
  ASSERT_EQ(mb.grid_ids.size(), 3u);
  EXPECT_FALSE(mb.grid_ids[0].empty());
  EXPECT_EQ(mb.grid_ids[0].find('.'), std::string::npos); // one segment of tree.<id>.tracks
  EXPECT_NE(mb.grid_ids[0], mb.grid_ids[1]); // were both "", one ImGui table for two rows
  EXPECT_EQ(mb.grid_ids[2], "named");        // an id: still names its grid
  const std::vector<std::string> first = mb.grid_ids;
  mb.grid_ids.clear();
  rt.render();
  EXPECT_EQ(mb.grid_ids, first); // stable from frame to frame (a table keeps its widths by it)
}

TEST(AriadneRuntime, AutofocusTakesFocusWhenTheWidgetAppears) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  LoadResult lr = load_string(app, "windows:\n"
                                   "  - window: Sign in\n"
                                   "    children:\n"
                                   "      - input_text: Name\n"
                                   "        bind: form.name\n"
                                   "        autofocus: true\n"
                                   "        visible_when: '(= (state-get \"form.show\") \"1\")'\n");
  ASSERT_TRUE(lr.ok) << lr.error;
  cvc::state::instance(app)("ui.demo.form.show").value(std::string("1"));
  rt.set_root(std::move(lr.root));
  rt.render();
  EXPECT_EQ(mb.focus_requests, 1);
  rt.render();
  EXPECT_EQ(mb.focus_requests, 1) << "focus is taken when it appears, not on every frame";
  cvc::state::instance(app)("ui.demo.form.show").value(std::string("0"));
  rt.render();
  cvc::state::instance(app)("ui.demo.form.show").value(std::string("1"));
  rt.render();
  EXPECT_EQ(mb.focus_requests, 2) << "shown again, it takes focus again";
}

TEST(AriadneRuntime, PasswordFieldReachesTheBackendMasked) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend mb;
  rt.set_backend(&mb);
  LoadResult lr = load_string(app, "meta: {min_libcvc: 3.4.0}\n"
                                   "root:\n"
                                   "  - input_text: User\n"
                                   "    bind: u\n"
                                   "  - input_text: Password\n"
                                   "    bind: p\n"
                                   "    password: true\n");
  ASSERT_TRUE(lr.ok) << lr.error;
  EXPECT_TRUE(lr.warnings.empty()) << (lr.warnings.empty() ? "" : lr.warnings.front());
  rt.set_root(std::move(lr.root));
  rt.render(); // the last input_text drawn is the password
  EXPECT_TRUE(mb.last_input_masked);
}

// ===========================================================================
// with-lock under Ariadne (docs/STATE_EXEC_LOCKS.md 5.3, 5.5, 5.8; locks plan L1.12): documents,
// actions and residents lock on the app's lock manager through the app scheduler. Every manager
// operation checks the manager's invariants (CVC_STATE_EXEC_CHECK=1, set below before any manager
// exists; gap G-38).
// ===========================================================================

namespace {

void set_env_var_for_locks(const char *name, const char *value) {
#ifdef _WIN32
  _putenv_s(name, value);
#else
  setenv(name, value, 1);
#endif
}

// The library reads CVC_STATE_EXEC_CHECK once, when the first lock manager is made.
[[maybe_unused]] const bool g_lock_self_check = [] {
  set_env_var_for_locks("CVC_STATE_EXEC_CHECK", "1");
  return true;
}();

namespace se = cvc::state_exec;

// An unchrooted program on the app scheduler, with an intrinsics context of its own.
struct HostProgram {
  cvc::app &app;
  se::intrinsics_context ictx;
  se::environment_ptr env;
  int pid = -1;
  HostProgram(cvc::app &a, const std::string &script) : app(a) {
    se::async_scheduler &sched = app.exec_scheduler();
    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app);
    ictx.proc = se::make_process();
    ictx.proc->status = se::process_status::ready;
    env = se::builtins::make_default_environment();
    se::register_intrinsics(env, &ictx);
    se::execute_options opts;
    opts.env = env;
    opts.owner = "host";
    pid = sched.execute(script, opts);
  }
  ~HostProgram() { app.exec_scheduler().kill(pid); } // before ictx goes
  std::optional<se::process_info> info() const {
    return app.exec_scheduler().get_process_info(pid);
  }
};

// What the app scheduler's lock waiters wait on ("lock /<absolute key>").
std::vector<std::string> lock_waits(cvc::app &app) {
  std::vector<std::string> out;
  for (const se::process_info &i : app.exec_scheduler().list_processes())
    if (!se::is_finished(i.status) && i.waiting_on && i.waiting_on->rfind("lock ", 0) == 0)
      out.push_back(*i.waiting_on);
  return out;
}

// The keys held on the app's lock manager (absolute).
std::vector<std::string> held_keys(cvc::app &app) {
  std::vector<std::string> out;
  for (const se::lock_info &i : app.lock_manager()->query("", nullptr, "").held)
    out.push_back(i.key);
  return out;
}

// Posts to a program's channel, as its chroot names it.
void post_to(cvc::app &app, const std::string &root, const std::string &channel) {
  app.exec_scheduler().post_message(se::resolve_channel_key(root, channel),
                                    se::value_t(std::string("go")));
}

double seconds_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

// Every button reports one click at this render: its action is queued once.
void click_once(Runtime &rt, MockBackend &mb) {
  mb.button_click = true;
  rt.render();
  mb.button_click = false;
}

std::string node_value(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

using strings = std::vector<std::string>;

} // namespace

// LK-34: a document's section holds X x (absolute docs.A.x); an unchrooted program on the same
// scheduler asks for X docs: it waits for the section, then excludes the document's locks until
// it releases.
TEST(Locks, LK34_UnchrootedOuterLock) {
  cvc::app app;
  Runtime rt(app, "docs.A");
  MockBackend mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("ariadne.exec.lock_timeout").value(std::string("30"));
  rt.set_root(group({button("Go", "(begin (state-incr \"tries\")"
                                  " (with-lock \"x\" (begin (state-incr \"inside\")"
                                  " (msg-recv \"rel\"))))")}));
  click_once(rt, mb);
  ASSERT_TRUE(pump_until(rt, [&] { return held_keys(app) == strings{"docs.A.x"}; }));
  HostProgram outer(app, "(with-lock \"docs\" (begin (state-set \"outer\" \"in\")"
                         " (msg-recv \"outer.rel\") (state-set \"outer\" \"out\")))");
  ASSERT_TRUE(pump_until(rt, [&] {
    const auto i = outer.info();
    return i && i->waiting_on == std::optional<std::string>("lock /docs");
  }));
  EXPECT_EQ(node_value(app, "outer"), "");
  // The section ends: the outer lock is granted, and the document's next section waits for it.
  post_to(app, "docs.A", "rel");
  ASSERT_TRUE(pump_until(rt, [&] { return node_value(app, "outer") == "in"; }));
  EXPECT_EQ(held_keys(app), strings{"docs"});
  click_once(rt, mb);
  ASSERT_TRUE(pump_until(rt, [&] {
    return node_value(app, "docs.A.tries") == "2" && lock_waits(app) == strings{"lock /docs.A.x"};
  }));
  for (int i = 0; i < 20; ++i) {
    rt.render();
    rt.drain();
  }
  EXPECT_EQ(node_value(app, "docs.A.inside"), "1"); // excluded
  post_to(app, "", "outer.rel");
  ASSERT_TRUE(pump_until(rt, [&] { return node_value(app, "docs.A.inside") == "2"; }));
  EXPECT_EQ(node_value(app, "outer"), "out");
  EXPECT_EQ(held_keys(app), strings{"docs.A.x"});
  post_to(app, "docs.A", "rel");
  ASSERT_TRUE(pump_until(rt, [&] { return held_keys(app).empty(); }));
  EXPECT_NO_THROW(app.lock_manager()->check());
}

// LW-1, Ariadne's part: the reactive lane binds no with-lock: a predicate using it is a NameError,
// reported, and the widget is hidden.
TEST(Locks, LW01_ReactiveLaneHasNoWithLock) {
  cvc::app app;
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  Widget w = text("shown");
  w.visible_when = "(with-lock \"k\" #t)";
  rt.set_root(group({w}));
  rt.render();
  EXPECT_FALSE(mb.saw("text_line:shown"));
  const auto warns = rt.take_reactive_warnings();
  ASSERT_FALSE(warns.empty());
  EXPECT_NE(warns[0].find("NameError"), std::string::npos) << warns[0];
  EXPECT_NE(warns[0].find("with-lock"), std::string::npos) << warns[0];
  EXPECT_TRUE(held_keys(app).empty());
}

// LW-6, Ariadne's part: an action's fork inside with-lock is refused (LockError "fork"), and no
// child is made.
TEST(Locks, LW06_ActionFork) {
  cvc::app app;
  Runtime rt(app, "ui.f");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Fork", "(state-set \"r\" (with-lock \"k\" (try (fork)"
                                    " (catch (LockError e) (get-attr e \"reason\")))))")}));
  click_once(rt, mb);
  ASSERT_TRUE(pump_until(rt, [&] { return node_value(app, "ui.f.r") != ""; }));
  EXPECT_EQ(node_value(app, "ui.f.r"), "fork");
  EXPECT_TRUE(held_keys(app).empty());
  for (const se::process_info &i : app.exec_scheduler().list_processes())
    EXPECT_EQ(i.name.find("-fork"), std::string::npos) << i.name;
  // Outside with-lock an action's (fork) forks the running process, and the child keeps the
  // action's owner and context: AriadneAction.ForkedChildOutlivesTheAction.
}

// LW-9, the L1 part: an action waits for a resident's lock and is granted on release; with the
// action's default timeout (ariadne.exec.lock_timeout, 1 s) the outcome is TimeoutError, no
// earlier than 1 s.
TEST(Locks, LW09_ActionsWaitResidents) {
  cvc::app app;
  Runtime rt(app, "ui.doc");
  MockBackend mb;
  rt.set_backend(&mb);
  // The resident takes k at each tick and keeps it until the host posts res.rel.
  rt.set_tick_program("(with-lock \"k\" (begin (state-incr \"res.in\") (msg-recv \"res.rel\")))");
  ASSERT_TRUE(pump_until(rt, [&] { return held_keys(app) == strings{"ui.doc.k"}; }));
  rt.set_root(group({button("Go", "(with-lock \"k\" (state-set \"act\" \"granted\"))")}));
  click_once(rt, mb);
  ASSERT_TRUE(pump_until(rt, [&] { return lock_waits(app) == strings{"lock /ui.doc.k"}; }));
  post_to(app, "ui.doc", "res.rel");
  ASSERT_TRUE(pump_until(rt, [&] { return node_value(app, "ui.doc.act") == "granted"; }));
  // The resident takes k again; an action with the default timeout waits, then times out.
  ASSERT_TRUE(pump_until(rt, [&] {
    return node_value(app, "ui.doc.res.in") == "2" && held_keys(app) == strings{"ui.doc.k"};
  }));
  rt.set_root(
      group({button("Try", "(try (with-lock \"k\" (state-set \"act2\" \"granted\"))"
                           " (catch (TimeoutError e) (state-set \"act2\" \"timeout\")))")}));
  const auto t0 = std::chrono::steady_clock::now();
  click_once(rt, mb);
  ASSERT_TRUE(pump_until(rt, [&] { return node_value(app, "ui.doc.act2") != ""; }, 10000));
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::printf("LW-9: the action's default lock timeout ended its wait after %.3f s\n", took);
  EXPECT_EQ(node_value(app, "ui.doc.act2"), "timeout");
  EXPECT_GE(took, 1.0);
  EXPECT_LT(took, 10.0);
  post_to(app, "ui.doc", "res.rel");
  EXPECT_NO_THROW(app.lock_manager()->check());
}

// --- the spawn context (docs/STATE_EXEC_THREADED.md 4.15) and its locks -------------------------

// IS-1 (docs/STATE_EXEC_THREADED.md 8.5): a child an action spawns runs in the document's scope.
// Its msg-send on a document channel reaches a resident, its state-set lands under the document's
// prefix, and tearing the Runtime down reaps it with the document (kill_owner): it parks for good,
// so only the teardown ends it.
TEST(SpawnContext, IS01_ActionChildMessagesAndWrites) {
  namespace se = cvc::state_exec;
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  int child = -1;
  {
    Runtime rt(app, "doc");
    MockBackend mb;
    rt.set_backend(&mb);
    // The tick resident parks on the document channel "box" (doc.channels.box), and writes the
    // payload of the envelope msg-send delivers.
    rt.set_tick_program(R"S((state-set "got" (get-attr (msg-recv "box") "payload")))S");
    rt.set_root(group({button("Go", R"S((state-set "child" (spawn "(begin (state-set \"w\" \"1\")
                                         (msg-send \"box\" \"hello\") (msg-recv \"never\"))")))S")}));
    rt.drain(); // the resident starts and parks on "box"
    const auto t0 = std::chrono::steady_clock::now();
    click_once(rt, mb);
    for (int frame = 0; frame < 50 && root("doc.got").value() != "hello"; ++frame)
      rt.drain();
    std::printf("IS-1: %.3f ms from the click to the resident's write\n", 1e3 * seconds_since(t0));
    EXPECT_EQ(root("doc.got").value(), "hello");
    EXPECT_EQ(root("doc.w").value(), "1");
    EXPECT_EQ(root.findDescendant("w"), nullptr); // nothing outside the document's prefix
    EXPECT_EQ(root.findDescendant("got"), nullptr);
    child = std::stoi(root("doc.child").value());
    const auto info = app.exec_scheduler().get_process_info(child);
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->status, se::process_status::waiting); // parked on "never"
    EXPECT_TRUE(rt.take_reactive_warnings().empty());
  }
  // The teardown killed the parked child and erased it (its process held the document's context).
  EXPECT_FALSE(app.exec_scheduler().get_process_info(child).has_value());
}

// A finished child is reaped by the next drain, as a finished action is: its process would
// otherwise keep its whole context (an environment with every intrinsic) for the app's life.
TEST(SpawnContext, FinishedChildIsReaped) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  Runtime rt(app, "doc");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_root(group({button("Go", R"S((state-set "child" (spawn "(+ 1 2)")))S")}));
  rt.drain();
  click_once(rt, mb);
  for (int frame = 0; frame < 50 && root("doc.child").value().empty(); ++frame)
    rt.drain();
  ASSERT_FALSE(root("doc.child").value().empty());
  const int child = std::stoi(root("doc.child").value());
  for (int frame = 0; frame < 50 && app.exec_scheduler().get_process_info(child); ++frame)
    rt.drain();
  EXPECT_FALSE(app.exec_scheduler().get_process_info(child).has_value());
}

// LK-31 (docs/STATE_EXEC_LOCKS.md 13.2): a child an action spawns inherits the action's with-lock
// default. The tick resident takes k and parks holding it; an action's child asks for k with no
// :timeout and gives up with TimeoutError after ariadne.exec.lock_timeout (1 s by default). With
// the setting at 30 the same child is still waiting after 2 s, so the 1 s came from the setting.
TEST(Locks, LK31_ActionChildTimesOutOnResidentsLock) {
  namespace se = cvc::state_exec;
  const std::string spawn_child =
      R"S((state-set "child" (spawn "(try (begin (with-lock \"k\" 1) (state-set \"r\" \"granted\"))
                                       (catch (TimeoutError e) (state-set \"r\" \"timeout\")))")))S";
  {
    cvc::app app;
    cvc::state &root = cvc::state::instance(app);
    Runtime rt(app, "doc");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_tick_program(R"S((with-lock "k" (msg-recv "release")))S");
    rt.set_root(group({button("Go", spawn_child)}));
    rt.drain(); // the resident takes k and parks holding it
    const auto t0 = std::chrono::steady_clock::now();
    click_once(rt, mb);
    while (root("doc.r").value().empty() && seconds_since(t0) < 10.0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      rt.drain();
    }
    const double took = seconds_since(t0);
    std::printf("LK-31: the action's child timed out after %.3f s (ariadne.exec.lock_timeout 1)\n",
                took);
    EXPECT_EQ(root("doc.r").value(), "timeout");
    EXPECT_GE(took, 1.0);
    EXPECT_LT(took, 10.0);
    EXPECT_TRUE(rt.take_reactive_warnings().empty());
  }
  {
    cvc::app app;
    cvc::state &root = cvc::state::instance(app);
    root("ariadne.exec.lock_timeout").value(std::string("30"));
    Runtime rt(app, "doc");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_tick_program(R"S((with-lock "k" (msg-recv "release")))S");
    rt.set_root(group({button("Go", spawn_child)}));
    rt.drain();
    const auto t0 = std::chrono::steady_clock::now();
    click_once(rt, mb);
    while (seconds_since(t0) < 2.0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      rt.drain();
    }
    EXPECT_EQ(root("doc.r").value(), "");
    const int child = std::stoi(root("doc.child").value());
    const auto info = app.exec_scheduler().get_process_info(child);
    ASSERT_TRUE(info.has_value());
    EXPECT_EQ(info->status, se::process_status::waiting);
    // inspect, from the document, shows the wait relative to its prefix.
    rt.set_root(group({button("Look", "(state-set \"seen\" (get-attr (inspect " +
                                          std::to_string(child) + ") \"waiting_on\"))")}));
    click_once(rt, mb);
    rt.drain();
    std::printf(
        "LK-31: with ariadne.exec.lock_timeout 30 the child still waits after %.3f s (%s)\n",
        seconds_since(t0), root("doc.seen").value().c_str());
    EXPECT_EQ(root("doc.seen").value(), "lock k");
    EXPECT_TRUE(rt.take_reactive_warnings().empty());
  }
}

// LW-9, the L1b part (docs/STATE_EXEC_LOCKS.md 5.5): an init script's child never waits for a lock.
// The init script holds k (on the app's lock manager, from L3) while its child asks for k with
// :timeout 30. The child inherited lock_wait_allowed false, so it raises TimeoutError at once and
// writes r under the document's prefix, and the init succeeds. A child that waited would take 30 s,
// against the 10 s ceiling (the init lane's 5 s cap would stop it first, with no r).
TEST(Locks, LW09_InitChildNeverWaits) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  std::vector<std::string> errs;
  const auto t0 = std::chrono::steady_clock::now();
  const bool ok = run_init(app, "doc", R"S((with-lock "k"
      (spawn "(try (with-lock \"k\" :timeout 30 1) (catch (TimeoutError e) (state-set \"r\" \"timeout\")))")
      (sleep 0.05)))S",
                           &errs);
  const double took = seconds_since(t0);
  std::printf("LW-9: the init script and its child took %.3f s (a child that waited: 30 s)\n",
              took);
  EXPECT_TRUE(ok) << ::testing::PrintToString(errs);
  EXPECT_EQ(root("doc.r").value(), "timeout");
  EXPECT_EQ(root.findDescendant("r"), nullptr);
  EXPECT_LT(took, 10.0);
}

// LW-9, the L3 part (docs/STATE_EXEC_LOCKS.md 5.5, 13.4): the init lane is on the app's lock
// manager, so its requests meet a resident's hold. The tick resident holds k; an init script asks
// for k with no :timeout, with :timeout 30 and with :if-available, and spawns a child that asks
// with :timeout 30. Each raises TimeoutError at once (lock_wait_allowed false, which the child
// copied), and :if-available takes :else. The host thread never waited, read from the manager: the
// init queued no request (lock_stats::waits and timeouts unchanged), so no init-lane process was
// ever lock_waiting. A request that waited would take 30 s against the 10 s ceiling (the init
// lane's 5 s cap would stop it first, with no outcome written).
TEST(Locks, LW09_InitLaneNeverWaits) {
  cvc::app app;
  Runtime rt(app, "ui.doc");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_tick_program(R"S((with-lock "k" (msg-recv "res.rel")))S");
  ASSERT_TRUE(pump_until(rt, [&] { return held_keys(app) == strings{"ui.doc.k"}; }));
  const se::lock_stats before = app.lock_manager()->stats();
  std::vector<std::string> errs;
  const auto t0 = std::chrono::steady_clock::now();
  const bool ok = run_init(app, "ui.doc", R"S((begin
      (try (begin (with-lock "k" 1) (state-set "plain" "granted"))
        (catch (TimeoutError e) (state-set "plain" "timeout")))
      (try (begin (with-lock "k" :timeout 30 1) (state-set "timed" "granted"))
        (catch (TimeoutError e) (state-set "timed" "timeout")))
      (state-set "avail" (with-lock "k" :if-available :else "else" "granted"))
      (spawn "(try (begin (with-lock \"k\" :timeout 30 1) (state-set \"child\" \"granted\"))
                (catch (TimeoutError e) (state-set \"child\" \"timeout\")))")
      (sleep 0.05)))S",
                           &errs);
  const double took = seconds_since(t0);
  const se::lock_stats after = app.lock_manager()->stats();
  std::printf("LW-9: the init script and its child, against a resident's hold, took %.3f s (a "
              "request that waited: 30 s)\n",
              took);
  EXPECT_TRUE(ok) << ::testing::PrintToString(errs);
  EXPECT_EQ(node_value(app, "ui.doc.plain"), "timeout");
  EXPECT_EQ(node_value(app, "ui.doc.timed"), "timeout");
  EXPECT_EQ(node_value(app, "ui.doc.avail"), "else");
  EXPECT_EQ(node_value(app, "ui.doc.child"), "timeout");
  EXPECT_EQ(after.waits, before.waits);
  EXPECT_EQ(after.timeouts, before.timeouts);
  EXPECT_EQ(after.queued, 0u);
  EXPECT_LT(took, 10.0);
  // The resident still holds k, and the init lane's home, detached, left nothing behind.
  EXPECT_EQ(held_keys(app), strings{"ui.doc.k"});
  EXPECT_TRUE(lock_waits(app).empty());
  EXPECT_NO_THROW(app.lock_manager()->check());
  post_to(app, "ui.doc", "res.rel");
}

// --- the app lock manager's mode (docs/STATE_EXEC_LOCKS.md 8.3, 14.2 Q4) ------------------------
//
// app::lock_manager() fixes its mode at the first call, from state_exec.locks.threading (auto,
// single, shared) and, for auto, state_exec.threads and whether a threaded host announced itself
// to the app (state_exec::detail::note_threaded_host(app)). That note is the app's own: no other
// app sees it. The cases that make a shared manager need shared mode (phase L3.1).

namespace {

// A new app's lock manager mode, with the settings given (null: unset), and a threaded host's
// note when `threaded_host`.
se::lock_threading app_lock_threading(const char *threading, const char *threads = nullptr,
                                      bool threaded_host = false) {
  cvc::app app;
  if (threaded_host)
    se::detail::note_threaded_host(app);
  if (threading)
    cvc::state::instance(app)("state_exec.locks.threading").value(std::string(threading));
  if (threads)
    cvc::state::instance(app)("state_exec.threads").value(std::string(threads));
  return app.lock_manager()->threading();
}

} // namespace

// auto, unset or named, is single with no worker threads (state_exec.threads unset, 0, or not a
// whole number) and no threaded host.
TEST(AppLockManager, AutoIsSingleWithNoThreads) {
  EXPECT_EQ(app_lock_threading(nullptr), se::lock_threading::single);
  EXPECT_EQ(app_lock_threading("auto"), se::lock_threading::single);
  EXPECT_EQ(app_lock_threading("auto", "0"), se::lock_threading::single);
  EXPECT_EQ(app_lock_threading(nullptr, "-2"), se::lock_threading::single);
  EXPECT_EQ(app_lock_threading(nullptr, "2x"), se::lock_threading::single);
}

// single is honored whatever state_exec.threads says.
TEST(AppLockManager, SingleIsHonored) {
  EXPECT_EQ(app_lock_threading("single"), se::lock_threading::single);
  EXPECT_EQ(app_lock_threading("single", "4"), se::lock_threading::single);
  EXPECT_EQ(app_lock_threading("single", "auto"), se::lock_threading::single);
}

// An unknown value is logged, and auto used (as an unknown state_exec.policy is), whether
// lock_manager() or exec_scheduler() makes the manager.
TEST(AppLockManager, UnknownValueIsLoggedAndAuto) {
  for (const bool by_scheduler : {false, true}) {
    cvc::app app;
    const std::string log_key("locks_threading_log");
    app.data(log_key, std::string());
    app.properties("system.log_output", log_key);
    cvc::state::instance(app)("state_exec.locks.threading").value(std::string("multi"));
    if (by_scheduler)
      app.exec_scheduler();
    EXPECT_EQ(app.lock_manager()->threading(), se::lock_threading::single) << by_scheduler;
#ifndef USING_LOG4CPLUS_DEFAULT
    const std::string logged = app.data<std::string>(log_key);
    const std::string line = "state_exec.locks.threading: unknown value 'multi'";
    const std::size_t at = logged.find(line);
    EXPECT_NE(at, std::string::npos) << logged;
    if (at != std::string::npos) // once: the manager is made once
      EXPECT_EQ(logged.find(line, at + 1), std::string::npos) << logged;
#endif
  }
}

// The mode is fixed at the first call: a later change to the settings changes nothing. Every call
// returns the one manager, the one exec_scheduler() attaches its home to: a hold taken there is
// the manager's.
TEST(AppLockManager, ModeFixedAtFirstCall) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("state_exec.locks.threading").value(std::string("single"));
  const std::shared_ptr<se::lock_manager> mgr = app.lock_manager();
  root("state_exec.locks.threading").value(std::string("shared"));
  root("state_exec.threads").value(std::string("4"));
  EXPECT_EQ(app.lock_manager(), mgr);
  EXPECT_EQ(mgr->threading(), se::lock_threading::single);
  HostProgram holder(app, R"((with-lock "k" (msg-recv "rel")))");
  se::async_scheduler &sched = app.exec_scheduler();
  for (int i = 0; i < 1000 && mgr->stats().holds == 0; ++i) {
    sched.drain_ingress();
    sched.sync_step();
  }
  EXPECT_EQ(held_keys(app), strings{"k"});
  EXPECT_EQ(mgr->stats().holds, 1u);
}

// shared is honored (phase L3.1). On a shared manager exec_scheduler() attaches cross_thread, and
// Ariadne's init lane (this thread) attaches beside it: an init script meets a resident's hold, and
// takes a free key.
TEST(AppLockManager, SharedIsHonored) {
  EXPECT_EQ(app_lock_threading("shared"), se::lock_threading::shared);
  EXPECT_EQ(app_lock_threading("shared", "0"), se::lock_threading::shared);
  cvc::app app;
  cvc::state::instance(app)("state_exec.locks.threading").value(std::string("shared"));
  ASSERT_EQ(app.lock_manager()->threading(), se::lock_threading::shared);
  Runtime rt(app, "ui.doc");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_tick_program(R"S((with-lock "k" (msg-recv "res.rel")))S");
  ASSERT_TRUE(pump_until(rt, [&] { return held_keys(app) == strings{"ui.doc.k"}; }));
  std::vector<std::string> errs;
  EXPECT_TRUE(run_init(app, "ui.doc",
                       R"S((begin (state-set "busy" (with-lock "k" :if-available :else "else" 1))
                                  (state-set "free" (with-lock "j" "granted"))))S",
                       &errs))
      << ::testing::PrintToString(errs);
  EXPECT_EQ(node_value(app, "ui.doc.busy"), "else");
  EXPECT_EQ(node_value(app, "ui.doc.free"), "granted");
  EXPECT_EQ(held_keys(app), strings{"ui.doc.k"});
  EXPECT_NO_THROW(app.lock_manager()->check());
  post_to(app, "ui.doc", "res.rel");
}

// auto is shared when state_exec.threads asks for worker threads (a whole number above 0, or auto
// where the machine has more than one hardware thread) in a build with threads (phase L3.1).
TEST(AppLockManager, AutoIsSharedWithWorkerThreads) {
  const se::lock_threading with_threads =
      se::threads_compiled_in ? se::lock_threading::shared : se::lock_threading::single;
  EXPECT_EQ(app_lock_threading(nullptr, "2"), with_threads);
  EXPECT_EQ(app_lock_threading("auto", "1"), with_threads);
  EXPECT_EQ(app_lock_threading(nullptr, "auto"),
            std::thread::hardware_concurrency() > 1 ? with_threads : se::lock_threading::single);
}

// auto is shared once a threaded host announced itself to the app (pycvc, for each app it makes
// or runs an Exec on), in a build with threads (phase L3.1). The note is the app's: another app,
// made before, beside or after it, keeps auto's choice.
TEST(AppLockManager, AutoIsSharedForAThreadedHost) {
  const se::lock_threading want =
      se::threads_compiled_in ? se::lock_threading::shared : se::lock_threading::single;
  EXPECT_EQ(app_lock_threading(nullptr, nullptr, true), want);
  EXPECT_EQ(app_lock_threading("auto", nullptr, true), want);
  EXPECT_EQ(app_lock_threading("single", nullptr, true), se::lock_threading::single);
  EXPECT_EQ(app_lock_threading(nullptr), se::lock_threading::single) << "a later app";
  // Two apps at once, in both orders: only the noted one's manager is shared.
  for (const bool noted_first : {true, false}) {
    cvc::app a, b;
    cvc::app &noted = noted_first ? a : b;
    cvc::app &plain = noted_first ? b : a;
    se::detail::note_threaded_host(noted);
    EXPECT_TRUE(se::detail::threaded_host_noted(noted));
    EXPECT_FALSE(se::detail::threaded_host_noted(plain));
    cvc::app &first = noted_first ? noted : plain;
    cvc::app &second = noted_first ? plain : noted;
    first.lock_manager();
    second.lock_manager();
    EXPECT_EQ(noted.lock_manager()->threading(), want) << noted_first;
    EXPECT_EQ(plain.lock_manager()->threading(), se::lock_threading::single) << noted_first;
  }
}

// ── OAuth 2.0 / OpenID Connect sign-in (docs/ARIADNE.md §10.5) ─────────────────────────────────
// Every flow against a stub OpenID Provider (stub_oidc_provider.h): the document calls
// (oidc-sign-in ...), the host runs the flow from Runtime::drain, and the document sees only the
// phase and the claims under oidc.<credential>. No token the provider issued may reach the state
// tree.

namespace {

using cvc_test::FakeBrowser;
using cvc_test::StubOidcProvider;

// Collects the URLs `app` could not open, and takes the test's opener and page hooks (which hold
// its locals) off the app before those locals go.
struct OidcGuard {
  explicit OidcGuard(cvc::app &a) : app(a) {
    cvc::net::set_url_notice(app, [this](const std::string &u) { noticed.push_back(u); });
  }
  ~OidcGuard() {
    cvc::net::set_url_opener(app, nullptr);
    cvc::net::page::set_hooks(app, nullptr);
    cvc::net::set_url_notice(app, nullptr);
  }
  cvc::app &app;
  std::vector<std::string> noticed;
};

NetHostConfig oidc_config(const StubOidcProvider &op, bool no_browser = false) {
  NetHostConfig c;
  c.enabled = true;
  c.oidc.issuers = {op.issuer()};
  c.oidc.no_browser = no_browser;
  return c;
}

std::string oidc_sign_in(const StubOidcProvider &op, const std::string &extra = "",
                         const char *done = "r.started") {
  return "(state-set \"" + std::string(done) + "\" (oidc-sign-in (dict \"issuer\" \"" +
         op.issuer() + "\" \"client_id\" \"" + op.client_id() +
         "\" \"credential\" \"id\" \"scopes\" (list \"openid\" \"profile\" \"email\")" + extra +
         ")))";
}

bool wait_phase(cvc::app &app, Runtime &rt, const std::string &phase, int ms = 8000) {
  if (pump_until(rt, [&] { return sval(app, "oidc.id.phase") == phase; }, ms))
    return true;
  std::fprintf(stderr, "wait_phase(%s): the phase is '%s' (%s: %s)\n", phase.c_str(),
               sval(app, "oidc.id.phase").c_str(), sval(app, "oidc.id.error").c_str(),
               sval(app, "oidc.id.error_description").c_str());
  for (const std::string &w : rt.take_reactive_warnings())
    std::fprintf(stderr, "  %s\n", w.c_str());
  return false;
}

void expect_no_secret(cvc::app &app, const StubOidcProvider &op) {
  const std::string state = whole_state(app);
  for (const std::string &secret : op.secrets())
    EXPECT_EQ(state.find(secret), std::string::npos)
        << "a secret the provider issued reached the state tree: " << secret.substr(0, 10) << "...";
}

// (http-get /api/me (dict "auth" "id")) -> its status, in state at `key`.
std::string me_status(cvc::app &app, Runtime &rt, MockBackend &mb, const StubOidcProvider &op,
                      const std::string &key) {
  run_program(app, rt, mb,
              "(state-set \"" + key + "\" (get-attr (http-get \"" + op.url("/api/me") +
                  "\" (dict \"auth\" \"id\")) \"status\"))",
              key.c_str());
  return sval(app, key.c_str());
}

#define REQUIRE_HTTP()                                                                             \
  do {                                                                                             \
    if (!cvc::net::have_http_backend())                                                            \
      GTEST_SKIP() << "libcvc built without an HTTP backend";                                      \
  } while (0)

} // namespace

TEST(AriadneOidc, LoopbackSignsInThroughTheBrowserAndKeepsEveryToken) {
  REQUIRE_HTTP();
  StubOidcProvider op;
  cvc::app app;
  OidcGuard guard(app);
  FakeBrowser browser;
  cvc::net::set_url_opener(app, [&](const std::string &u) { return browser.open(u); });
  ASSERT_EQ(enable_net(app, oidc_config(op)), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  EXPECT_TRUE(rt.has("oidc"));
  EXPECT_TRUE(rt.has("oidc.loopback"));
  EXPECT_TRUE(rt.has("oidc.device"));
  EXPECT_FALSE(rt.has("oidc.redirect")) << "no browser page here";
  EXPECT_TRUE(rt.has("browser"));

  ASSERT_TRUE(run_program(app, rt, mb, oidc_sign_in(op), "r.started"));
  EXPECT_EQ(sval(app, "r.started"), "started");
  ASSERT_TRUE(wait_phase(app, rt, "signed_in")) << sval(app, "oidc.id.error_description");
  EXPECT_EQ(sval(app, "oidc.id.flow"), "loopback");
  EXPECT_EQ(sval(app, "oidc.id.signed_in"), "true");
  EXPECT_EQ(sval(app, "oidc.id.claims.sub"), "user-42");
  EXPECT_EQ(sval(app, "oidc.id.claims.name"), "Ada Lovelace");
  EXPECT_EQ(sval(app, "oidc.id.claims.email"), "ada@example.test");
  EXPECT_EQ(sval(app, "oidc.id.claims.preferred_username"), "ada");
  EXPECT_EQ(sval(app, "oidc.id.claims.iss"), op.issuer());
  EXPECT_EQ(sval(app, "oidc.id.has_refresh"), "true");
  EXPECT_NE(sval(app, "oidc.id.expires_at"), "0");

  // The browser was sent to the authorization endpoint with PKCE S256, state and nonce, and the
  // listener answered its tab.
  ASSERT_EQ(browser.opened().size(), 1u);
  const std::string url = browser.opened().front();
  EXPECT_EQ(url.rfind(op.url("/authorize?"), 0), 0u) << url;
  for (const char *want : {"code_challenge_method=S256",
                           "&state=", "&nonce=", "redirect_uri=http%3A%2F%2F127.0.0.1%3A"})
    EXPECT_NE(url.find(want), std::string::npos) << want;
  ASSERT_TRUE(pump_until(rt, [&] { return !browser.pages().empty(); }));
  EXPECT_EQ(browser.pages().front().rfind("200 ", 0), 0u);
  EXPECT_NE(browser.pages().front().find("close this tab"), std::string::npos);

  // The document names the credential; the host sends the access token.
  EXPECT_EQ(me_status(app, rt, mb, op, "r.me"), "200");
  run_program(app, rt, mb,
              "(begin (set s (oidc-status \"id\")) (state-set \"r.status_phase\" (get-attr s "
              "\"phase\")) (state-set \"r.status_name\" (get-attr (get-attr s \"claims\") "
              "\"name\")))",
              "r.status_name");
  EXPECT_EQ(sval(app, "r.status_phase"), "signed_in");
  EXPECT_EQ(sval(app, "r.status_name"), "Ada Lovelace");
  expect_no_secret(app, op);
}

TEST(AriadneOidc, DeviceFlowShowsTheCodeAndSignsInOnceApproved) {
  REQUIRE_HTTP();
  StubOidcProvider::Options opt;
  opt.device_pending_polls = 1;
  StubOidcProvider op(opt);
  cvc::app app;
  OidcGuard guard(app);
  ASSERT_EQ(enable_net(app, oidc_config(op, /*no_browser=*/true)), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  EXPECT_FALSE(rt.has("browser"));
  ASSERT_TRUE(run_program(app, rt, mb, oidc_sign_in(op), "r.started"));
  ASSERT_TRUE(wait_phase(app, rt, "device_code_shown")) << sval(app, "oidc.id.error_description");
  EXPECT_EQ(sval(app, "oidc.id.flow"), "device");
  EXPECT_EQ(sval(app, "oidc.id.user_code"), op.last_user_code());
  EXPECT_EQ(sval(app, "oidc.id.verification_uri"), op.url("/activate"));
  EXPECT_EQ(sval(app, "oidc.id.verification_uri_complete"),
            op.url("/activate?user_code=" + op.last_user_code()));
  EXPECT_EQ(sval(app, "oidc.id.interval"), "1");
  pump_until(rt, [&] { return op.count("/token") >= 1; }, 3000); // still pending
  EXPECT_EQ(sval(app, "oidc.id.phase"), "device_code_shown");
  op.approve(op.last_user_code());
  ASSERT_TRUE(wait_phase(app, rt, "signed_in")) << sval(app, "oidc.id.error_description");
  EXPECT_EQ(sval(app, "oidc.id.user_code"), "") << "the code is cleared once used";
  EXPECT_EQ(sval(app, "oidc.id.claims.name"), "Ada Lovelace");
  EXPECT_EQ(me_status(app, rt, mb, op, "r.me"), "200");
  expect_no_secret(app, op);
}

TEST(AriadneOidc, DeviceFlowHonoursSlowDownAndADenial) {
  REQUIRE_HTTP();
  StubOidcProvider::Options opt;
  opt.slow_down_once = true;
  StubOidcProvider op(opt);
  cvc::app app;
  OidcGuard guard(app);
  ASSERT_EQ(enable_net(app, oidc_config(op, true)), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_program(app, rt, mb, oidc_sign_in(op, " \"flow\" \"device\""), "r.started"));
  ASSERT_TRUE(wait_phase(app, rt, "device_code_shown"));
  ASSERT_TRUE(pump_until(
      rt, [&] { return sval(app, "oidc.id.interval") == "6"; }, 4000))
      << "slow_down adds 5 s to the interval (RFC 8628 3.5)";
  op.approve(op.last_user_code(), /*allow=*/false);
  ASSERT_TRUE(wait_phase(app, rt, "error", 12000));
  EXPECT_EQ(sval(app, "oidc.id.error"), "access_denied");
  EXPECT_EQ(sval(app, "oidc.id.user_code"), "");
  EXPECT_EQ(op.count("/token"), 2) << "one slow_down, then one poll six seconds later";
}

TEST(AriadneOidc, ARedirectFromABrowserPageCompletesWhenThePageComesBack) {
  REQUIRE_HTTP();
  StubOidcProvider op;
  cvc::app app;
  OidcGuard guard(app);
  // A browser page: its URL, its sessionStorage (which outlives the navigation) and where it went.
  struct Page {
    std::string url = "https://app.example/ari.html?src=main.ari";
    std::map<std::string, std::string> session;
    std::vector<std::string> navigated, replaced;
  };
  auto page = std::make_shared<Page>();
  auto hooks = std::make_shared<cvc::net::page::Hooks>();
  hooks->url = [page] { return page->url; };
  hooks->session_get = [page](const std::string &k) {
    const auto it = page->session.find(k);
    return it == page->session.end() ? std::string() : it->second;
  };
  hooks->session_set = [page](const std::string &k, const std::string &v) {
    page->session[k] = v;
    return true;
  };
  hooks->session_remove = [page](const std::string &k) { page->session.erase(k); };
  hooks->navigate = [page](const std::string &u) {
    page->navigated.push_back(u);
    return true;
  };
  hooks->replace_url = [page](const std::string &u) {
    page->replaced.push_back(u);
    page->url = u;
    return true;
  };
  cvc::net::page::set_hooks(app, hooks);

  ASSERT_EQ(enable_net(app, oidc_config(op)), "");
  {
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    EXPECT_TRUE(rt.has("oidc.redirect"));
    ASSERT_TRUE(run_program(app, rt, mb, oidc_sign_in(op), "r.started"));
    ASSERT_TRUE(wait_phase(app, rt, "redirecting")) << sval(app, "oidc.id.error_description");
    EXPECT_EQ(sval(app, "oidc.id.flow"), "redirect");
  }
  ASSERT_EQ(page->navigated.size(), 1u);
  const std::string authorize = page->navigated.front();
  EXPECT_NE(authorize.find("redirect_uri=https%3A%2F%2Fapp.example%2Fari.html%3Fsrc%3Dmain.ari"),
            std::string::npos)
      << "back to this very page: " << authorize;
  ASSERT_EQ(page->session.size(), 1u);
  EXPECT_NE(page->session.begin()->second.find("\"verifier\""), std::string::npos);

  // The provider sends the browser back; the page loads again from scratch: a new host and a new
  // document, only sessionStorage and the URL carried over.
  FakeBrowser browser;
  browser.follow(false);
  browser.open(authorize);
  for (int i = 0; i < 2500 && browser.locations().empty(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  ASSERT_FALSE(browser.locations().empty());
  page->url = browser.locations().front();
  EXPECT_EQ(page->url.rfind("https://app.example/ari.html?src=main.ari&code=", 0), 0u) << page->url;
  disable_net(app);
  clear_action_intrinsics(app);
  ASSERT_EQ(enable_net(app, oidc_config(op)), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_program(app, rt, mb, oidc_sign_in(op, " \"interactive\" #f", "r.started2"),
                          "r.started2"));
  ASSERT_TRUE(wait_phase(app, rt, "signed_in")) << sval(app, "oidc.id.error_description");
  EXPECT_EQ(sval(app, "oidc.id.flow"), "redirect");
  EXPECT_EQ(sval(app, "oidc.id.claims.name"), "Ada Lovelace");
  ASSERT_EQ(page->replaced.size(), 1u);
  EXPECT_EQ(page->replaced.front(), "https://app.example/ari.html?src=main.ari")
      << "code and state leave the address bar";
  EXPECT_TRUE(page->session.empty()) << "the verifier is gone from sessionStorage";
  EXPECT_EQ(me_status(app, rt, mb, op, "r.me"), "200");
  expect_no_secret(app, op);
}

TEST(AriadneOidc, AForgedStateOrAReplayedNonceSignsNothingIn) {
  REQUIRE_HTTP();
  for (const bool state : {true, false}) {
    SCOPED_TRACE(state ? "state" : "nonce");
    StubOidcProvider::Options opt;
    opt.tamper_state = state;
    opt.tamper_nonce = !state;
    StubOidcProvider op(opt);
    cvc::app app;
    OidcGuard guard(app);
    FakeBrowser browser;
    cvc::net::set_url_opener(app, [&](const std::string &u) { return browser.open(u); });
    ASSERT_EQ(enable_net(app, oidc_config(op)), "");
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    ASSERT_TRUE(run_program(app, rt, mb, oidc_sign_in(op), "r.started"));
    ASSERT_TRUE(wait_phase(app, rt, "error"));
    if (state) {
      EXPECT_EQ(sval(app, "oidc.id.error"), "state_mismatch");
      EXPECT_EQ(op.count("/token"), 0) << "a forged reply's code is never exchanged";
      ASSERT_TRUE(pump_until(rt, [&] { return !browser.pages().empty(); }));
      EXPECT_EQ(browser.pages().front().rfind("400 ", 0), 0u) << "the tab says it failed";
    } else {
      EXPECT_EQ(sval(app, "oidc.id.error"), "invalid_token_reply");
      EXPECT_NE(sval(app, "oidc.id.error_description").find("nonce"), std::string::npos);
    }
    EXPECT_EQ(sval(app, "oidc.id.signed_in"), "false");
    EXPECT_NE(me_status(app, rt, mb, op, "r.me"), "200");
    expect_no_secret(app, op);
  }
}

TEST(AriadneOidc, TheHostsPolicyDecidesWhichIssuers) {
  REQUIRE_HTTP();
  StubOidcProvider op, other;
  cvc::app app;
  OidcGuard guard(app);
  NetHostConfig c = oidc_config(op);
  c.allow = {other.origin()}; // allowed for requests, but sign-in is pinned to `op`
  ASSERT_EQ(enable_net(app, c), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  const auto attempt = [&](const std::string &issuer, const std::string &key) {
    run_program(
        app, rt, mb,
        "(state-set \"" + key + "\" (try (oidc-sign-in (dict \"issuer\" \"" + issuer +
            "\" \"client_id\" \"c\" \"credential\" \"id\")) (catch (e) (get-attr e \"message\"))))",
        key.c_str());
    return sval(app, key.c_str());
  };
  EXPECT_NE(attempt(other.issuer(), "r.pinned").find("signs in only with " + op.issuer()),
            std::string::npos)
      << sval(app, "r.pinned");
  EXPECT_NE(attempt("https://unlisted.example", "r.unlisted").find("does not allow"),
            std::string::npos)
      << sval(app, "r.unlisted");
  EXPECT_NE(attempt("http://evil.example", "r.http").find("not https"), std::string::npos);
  EXPECT_EQ(op.count("/"), 0) << "nothing was fetched";
  EXPECT_EQ(other.count("/"), 0);

  // Unpinned: any issuer whose origin is allowed, but its endpoints must be at its origin.
  disable_net(app);
  clear_action_intrinsics(app);
  StubOidcProvider::Options foreign;
  foreign.foreign_token_endpoint = other.url("/token");
  StubOidcProvider split(foreign);
  NetHostConfig open;
  open.enabled = true;
  open.allow = {split.origin(), other.origin()};
  ASSERT_EQ(enable_net(app, open), "");
  Runtime rt2(app, "");
  MockBackend mb2;
  rt2.set_backend(&mb2);
  ASSERT_TRUE(run_program(app, rt2, mb2,
                          "(state-set \"r.s\" (oidc-sign-in (dict \"issuer\" \"" + split.issuer() +
                              "\" \"client_id\" \"" + split.client_id() +
                              "\" \"credential\" \"id\")))",
                          "r.s"));
  ASSERT_TRUE(wait_phase(app, rt2, "error"));
  EXPECT_EQ(sval(app, "oidc.id.error"), "discovery_failed");
  EXPECT_NE(sval(app, "oidc.id.error_description").find("not the issuer's origin"),
            std::string::npos)
      << sval(app, "oidc.id.error_description");
}

TEST(AriadneOidc, AProviderWithoutTheDeviceFlowSaysSo) {
  REQUIRE_HTTP();
  StubOidcProvider::Options opt;
  opt.device = false;
  StubOidcProvider op(opt);
  cvc::app app;
  OidcGuard guard(app);
  ASSERT_EQ(enable_net(app, oidc_config(op, true)), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_program(app, rt, mb, oidc_sign_in(op, " \"flow\" \"device\""), "r.started"));
  ASSERT_TRUE(wait_phase(app, rt, "error"));
  EXPECT_EQ(sval(app, "oidc.id.error"), "unsupported_flow");
  EXPECT_NE(sval(app, "oidc.id.error_description").find("device_authorization_endpoint"),
            std::string::npos);
  // With no browser and no device flow, auto still offers the loopback flow: the user opens the
  // URL the document shows (and the host's notice prints).
  ASSERT_TRUE(run_program(app, rt, mb, oidc_sign_in(op, "", "r.again"), "r.again"));
  ASSERT_TRUE(wait_phase(app, rt, "waiting_for_browser"));
  EXPECT_EQ(sval(app, "oidc.id.browser_opened"), "false");
  EXPECT_EQ(sval(app, "oidc.id.browser_url").rfind(op.url("/authorize?"), 0), 0u);
  ASSERT_EQ(guard.noticed.size(), 1u);
  EXPECT_EQ(guard.noticed.front(), sval(app, "oidc.id.browser_url"));
  run_program(app, rt, mb, "(state-set \"r.cancel\" (oidc-cancel \"id\"))", "r.cancel");
  EXPECT_EQ(sval(app, "r.cancel"), "true");
  EXPECT_EQ(sval(app, "oidc.id.phase"), "cancelled");
}

TEST(AriadneOidc, TokensAreRefreshedBeforeExpiryAndAfterA401) {
  REQUIRE_HTTP();
  StubOidcProvider::Options opt;
  opt.expires_in = 2; // renewed once a second is left
  StubOidcProvider op(opt);
  cvc::app app;
  OidcGuard guard(app);
  FakeBrowser browser;
  cvc::net::set_url_opener(app, [&](const std::string &u) { return browser.open(u); });
  ASSERT_EQ(enable_net(app, oidc_config(op)), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_program(app, rt, mb, oidc_sign_in(op), "r.started"));
  ASSERT_TRUE(wait_phase(app, rt, "signed_in"));
  const auto refreshes = [&] {
    int n = 0;
    for (const auto &r : op.requests())
      if (r.target == "/token" && r.body.find("grant_type=refresh_token") != std::string::npos)
        ++n;
    return n;
  };
  EXPECT_EQ(refreshes(), 0);
  // Ahead of expiry the host renews on its own (the pump), and a request renews first.
  ASSERT_TRUE(pump_until(rt, [&] { return refreshes() >= 1; }, 4000));
  EXPECT_EQ(me_status(app, rt, mb, op, "r.me1"), "200");
  EXPECT_EQ(sval(app, "oidc.id.phase"), "signed_in");
  // A 401 (the provider dropped the access token early): renewed once, and sent again.
  op.expire_access_tokens();
  const int before = refreshes();
  EXPECT_EQ(me_status(app, rt, mb, op, "r.me2"), "200");
  EXPECT_GT(refreshes(), before);
  expect_no_secret(app, op);
}

TEST(AriadneOidc, SignOutForgetsTheTokensAndRevokesThem) {
  REQUIRE_HTTP();
  StubOidcProvider op;
  cvc::app app;
  OidcGuard guard(app);
  FakeBrowser browser;
  cvc::net::set_url_opener(app, [&](const std::string &u) { return browser.open(u); });
  ASSERT_EQ(enable_net(app, oidc_config(op)), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_program(app, rt, mb, oidc_sign_in(op), "r.started"));
  ASSERT_TRUE(wait_phase(app, rt, "signed_in"));
  ASSERT_TRUE(run_program(app, rt, mb,
                          "(state-set \"r.out\" (oidc-sign-out \"id\" (dict \"end_session\" #t)))",
                          "r.out"));
  EXPECT_EQ(sval(app, "r.out"), "sent");
  ASSERT_TRUE(wait_phase(app, rt, "signed_out"));
  EXPECT_EQ(sval(app, "oidc.id.claims.sub"), "");
  ASSERT_TRUE(pump_until(rt, [&] { return !op.revoked().empty(); }));
  EXPECT_EQ(op.revoked().front().rfind("oidcRT_", 0), 0u) << "the refresh token was revoked";
  // The provider's own session ends in the browser (RP-initiated logout).
  ASSERT_EQ(browser.opened().size(), 2u);
  EXPECT_EQ(browser.opened().back().rfind(op.url("/logout?client_id="), 0), 0u);
  EXPECT_NE(browser.opened().back().find("id_token_hint="), std::string::npos);
  run_program(app, rt, mb,
              "(begin (state-set \"r.has\" (net-auth-has? \"id\")) (state-set \"r.hasr\" "
              "(net-auth-has? \"id.refresh\")) (state-set \"r.me\" (get-attr (http-get \"" +
                  op.url("/api/me") + "\" (dict \"auth\" \"id\")) \"error\")))",
              "r.me");
  EXPECT_EQ(sval(app, "r.has"), "false");
  EXPECT_EQ(sval(app, "r.hasr"), "false");
  EXPECT_NE(sval(app, "r.me").find("no credential 'id'"), std::string::npos);
  expect_no_secret(app, op);
}

TEST(AriadneOidc, AKeptSessionResumesAndEndsWhenTheProviderEndsIt) {
  REQUIRE_HTTP();
  StubOidcProvider op;
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("oidc-store-" + cvc::net::oidc::random_token(6));
  const std::string store = (dir / "credentials").string();
  NetHostConfig c = oidc_config(op);
  c.credential_store = store;
  {
    cvc::app app;
    OidcGuard guard(app);
    FakeBrowser browser;
    cvc::net::set_url_opener(app, [&](const std::string &u) { return browser.open(u); });
    ASSERT_EQ(enable_net(app, c), "");
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    ASSERT_TRUE(run_program(app, rt, mb, oidc_sign_in(op), "r.started"));
    ASSERT_TRUE(wait_phase(app, rt, "signed_in", kDiskWriteBudgetMs));
  }
  {
    // The next run: no browser is opened; the kept session is refreshed and its claims shown.
    cvc::app app;
    OidcGuard guard(app);
    cvc::net::set_url_opener(app, [&](const std::string &) {
      ADD_FAILURE() << "a kept session opened a browser";
      return false;
    });
    ASSERT_EQ(enable_net(app, c), "");
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    ASSERT_TRUE(run_program(app, rt, mb, oidc_sign_in(op, " \"interactive\" #f"), "r.started"));
    ASSERT_TRUE(wait_phase(app, rt, "signed_in", kDiskWriteBudgetMs))
        << sval(app, "oidc.id.error_description");
    EXPECT_EQ(sval(app, "oidc.id.flow"), "stored");
    EXPECT_EQ(sval(app, "oidc.id.claims.name"), "Ada Lovelace");
    EXPECT_EQ(me_status(app, rt, mb, op, "r.me"), "200");
    expect_no_secret(app, op);
  }
  {
    // The provider ended the session: the refresh fails, the tokens are forgotten, and without
    // interactive the document is told it is signed out.
    op.end_sessions();
    cvc::app app;
    OidcGuard guard(app);
    ASSERT_EQ(enable_net(app, c), "");
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    ASSERT_TRUE(run_program(app, rt, mb, oidc_sign_in(op, " \"interactive\" #f"), "r.started"));
    ASSERT_TRUE(wait_phase(app, rt, "signed_out", kDiskWriteBudgetMs));
    EXPECT_EQ(sval(app, "oidc.id.error"), "session_expired");
    run_program(app, rt, mb, "(state-set \"r.has\" (net-auth-has? \"id\"))", "r.has");
    EXPECT_EQ(sval(app, "r.has"), "false");
  }
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST(AriadneOidc, OpenUrlOpensOnlyWhatThePolicyAllows) {
  StubOidcProvider op;
  cvc::app app;
  OidcGuard guard(app);
  std::vector<std::string> opened;
  cvc::net::set_url_opener(app, [&](const std::string &u) {
    opened.push_back(u);
    return true;
  });
  ASSERT_EQ(enable_net(app, oidc_config(op)), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_program(
      app, rt, mb,
      "(begin (state-set \"r.ok\" (open-url \"" + op.url("/help") +
          "\")) (state-set \"r.no\" (try (open-url \"https://elsewhere.example/?leak=1\") (catch "
          "(e) (get-attr e \"message\")))))",
      "r.no"));
  EXPECT_EQ(sval(app, "r.ok"), "true");
  EXPECT_NE(sval(app, "r.no").find("refused"), std::string::npos) << sval(app, "r.no");
  ASSERT_EQ(opened.size(), 1u);
  EXPECT_EQ(opened.front(), op.url("/help"));
}

// The launcher registered the client (--oidc-client ISSUER=ID): its id is the one sent, whatever
// the document says, and the document need not say one.
TEST(AriadneOidc, TheLaunchersClientIdWins) {
  REQUIRE_HTTP();
  StubOidcProvider op;
  cvc::app app;
  OidcGuard guard(app);
  FakeBrowser browser;
  cvc::net::set_url_opener(app, [&](const std::string &u) { return browser.open(u); });
  NetHostConfig c;
  c.enabled = true;
  c.oidc.clients = {{op.issuer(), op.client_id()}};
  ASSERT_EQ(enable_net(app, c), "");
  Runtime rt(app, "");
  MockBackend mb;
  rt.set_backend(&mb);
  ASSERT_TRUE(run_program(app, rt, mb,
                          "(state-set \"r.started\" (oidc-sign-in (dict \"issuer\" \"" +
                              op.issuer() +
                              "\" \"client_id\" \"not-registered\" \"credential\" \"id\")))",
                          "r.started"));
  ASSERT_TRUE(wait_phase(app, rt, "signed_in"));
  ASSERT_EQ(browser.opened().size(), 1u);
  EXPECT_NE(browser.opened().front().find("client_id=" + op.client_id()), std::string::npos);
  EXPECT_EQ(sval(app, "oidc.id.claims.sub"), "user-42");
}

// A browser page without threads (cvc::net::http_starts_async): a kept sign-in resumes and a 401 is
// cured by a refresh, and nothing blocks a frame. The session's own requests (discovery, the
// refresh) are started, and a request whose credential the server refuses renews it with a started
// refresh (CredentialRenewer::renew_async) and is started again: the transport sees no blocking
// send.
TEST(AriadneNetL4, AnOidcSessionRenewsWithoutBlockingAFrame) {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / ("oidc-l4-" + cvc::net::oidc::random_token(6));
  fs::create_directories(dir);
  fs::permissions(dir, fs::perms::owner_all, fs::perm_options::replace);
  const fs::path store = dir / "credentials";
  const std::string at1 = "AT1-l4-access-0123456789", rt1 = "RT1-l4-refresh-0123456789";
  {
    std::ofstream(store) << "id https://op.test " << at1 << "\nid.refresh https://op.test " << rt1
                         << "\n";
  }
  fs::permissions(store, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace);
  int minted = 1;
  std::string access = at1, refresh = rt1;
  const auto op = [&](const cvc::net::HttpRequest &req) -> cvc::net::HttpResponse {
    if (req.url == "https://op.test/.well-known/openid-configuration")
      return http_ok(200,
                     "{\"issuer\":\"https://op.test\",\"authorization_endpoint\":"
                     "\"https://op.test/auth\",\"token_endpoint\":\"https://op.test/token\"}",
                     {"Content-Type: application/json"}, req.url);
    if (req.url == "https://op.test/token") {
      if (req.body.find("refresh_token=" + refresh) == std::string::npos)
        return http_ok(400, "{\"error\":\"invalid_grant\"}", {}, req.url);
      ++minted;
      access = "AT" + std::to_string(minted) + "-l4-access-0123456789";
      refresh = "RT" + std::to_string(minted) + "-l4-refresh-0123456789";
      return http_ok(200,
                     "{\"access_token\":\"" + access +
                         "\",\"token_type\":\"Bearer\",\"expires_in\":3600,\"refresh_token\":\"" +
                         refresh + "\"}",
                     {"Content-Type: application/json"}, req.url);
    }
    if (req.url == "https://op.test/api/me") { // the third access token is the one it takes
      const bool ok =
          minted >= 3 && std::find(req.headers.begin(), req.headers.end(),
                                   "Authorization: Bearer " + access) != req.headers.end();
      return http_ok(ok ? 200 : 401, ok ? "{\"sub\":\"u\"}" : "{}", {}, req.url);
    }
    return http_ok(404, "", {}, req.url);
  };
  {
    cvc::app app;
    auto *net = new DeferredHttpClient(op);
    cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(net));
    NetHostConfig c;
    c.enabled = true;
    c.credential_store = store.string();
    c.oidc.issuers = {"https://op.test"};
    ASSERT_EQ(enable_net(app, c), "");
    Runtime rt(app, "");
    MockBackend mb;
    rt.set_backend(&mb);
    click(rt, mb,
          "(begin (oidc-sign-in (dict \"issuer\" \"https://op.test\" \"client_id\" \"c\""
          "                         \"credential\" \"id\" \"interactive\" #f))"
          "  (state-set \"r.resumed\" (get-attr (msg-recv \"oidc#id\") \"phase\"))"
          "  (set me (http-get \"https://op.test/api/me\" (dict \"auth\" \"id\")))"
          "  (state-set \"r.me\" (get-attr me \"status\")))");
    for (int i = 0; i < 400 && sval(app, "r.me").empty(); ++i) {
      frames(rt, 2);
      net->answer(); // the page's event loop delivers one reply between frames
    }
    EXPECT_EQ(sval(app, "r.resumed"), "signed_in");
    EXPECT_EQ(sval(app, "oidc.id.flow"), "stored");
    EXPECT_EQ(sval(app, "r.me"), "200") << "renewed after the 401 and sent again";
    std::vector<std::string> urls;
    for (const cvc::net::HttpRequest &r : net->answered)
      urls.push_back(r.url.substr(std::string("https://op.test").size()));
    EXPECT_EQ(urls, (std::vector<std::string>{"/.well-known/openid-configuration", "/token",
                                              "/api/me", "/token", "/api/me"}));
    EXPECT_EQ(net->sends, 0) << "no request blocked a frame";
    const std::string state = whole_state(app);
    for (const std::string &t : {at1, rt1, access, refresh})
      EXPECT_EQ(state.find(t), std::string::npos);
  }
  std::error_code ec;
  fs::remove_all(dir, ec);
}

// --- Stage 0 hazards (td 8.1) ---

// HZ-13 (td 8.1, S0.9, S0-Q6): Ariadne's init lane runs on a private sync scheduler, while its
// host verbs are async functions on the app's async host, so their futures belong to the app's
// scheduler. An init script awaiting one still gets its value, twice, as today: Stage 0 makes a
// call's finish a one-time claim, and adds no foreign-future check (that is Stage 1's).
TEST(AriadneHazards, HZ13_InitLaneAwaitsAnAppHostFuture) {
  namespace se = cvc::state_exec;
  cvc::app app;
  app.exec_async_host();    // warm it on this thread
  register_action_intrinsics(
      app, [&app](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::register_async_fn(env, app.exec_async_host(), "hz13-triple",
                              [](std::span<const se::value_t> args) -> se::async_kernel {
                                const std::int64_t n =
                                    args.empty() ? 0 : std::get<std::int64_t>(args[0].v);
                                return [n](se::async_call &) -> se::value_t {
                                  std::this_thread::sleep_for(std::chrono::milliseconds(20));
                                  return se::value_t(n * 3);
                                };
                              });
      });
  std::vector<std::string> errs;
  const auto t0 = std::chrono::steady_clock::now();
  const bool ok = run_init(app, "doc", R"S((begin (set f (hz13-triple-async 7))
      (state-set "r" (str (list (await f) (await f) (hz13-triple 2))))))S",
                           &errs);
  std::printf("HZ-13: the init script took %.3f s\n", seconds_since(t0));
  EXPECT_TRUE(ok) << ::testing::PrintToString(errs);
  EXPECT_EQ(node_value(app, "doc.r"), "(21 21 6)");
}

// HZ-8 (td 8.1, S0.11): an action's (fork) forks the running process, and both park. The child
// has the action as its parent and the action's owner (the Runtime's), read back from snapshots.
// Tearing the Runtime down stops both: ~Impl's kill_owner kills them, then it reaps every process
// of the owner, so the forked child and the action's own process both leave the table (S1-Q8).
TEST(AriadneHazards, HZ08_ForkedChildKeepsOwnerAndTeardownReapsIt) {
  namespace se = cvc::state_exec;
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  int action = -1, child = -1;
  {
    Runtime rt(app, "doc");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_root(group({button("Go", R"S((begin (set c (fork))
        (if (= c 0) (msg-recv "never") (begin (state-set "child" (str c)) (msg-recv "never")))))S")}));
    click_once(rt, mb);
    const auto parked = [&](int pid) {
      const auto i = app.exec_scheduler().get_process_info(pid);
      return i && i->status == se::process_status::waiting;
    };
    ASSERT_TRUE(pump_until(rt, [&] {
      const std::string c = node_value(app, "doc.child");
      if (c.empty())
        return false;
      child = std::stoi(c);
      const auto ci = app.exec_scheduler().get_process_info(child);
      action = ci ? ci->parent_pid : -1;
      return action >= 0 && parked(child) && parked(action);
    }));
    ASSERT_NE(action, child);
    // Both have the Runtime's owner: the same, and not empty.
    cvc::state &snap_a = root("hz08.snap.action");
    cvc::state &snap_c = root("hz08.snap.child");
    ASSERT_TRUE(app.exec_scheduler().snapshot(action, snap_a));
    ASSERT_TRUE(app.exec_scheduler().snapshot(child, snap_c));
    const std::string owner = se::decode_process(snap_a)->owner;
    EXPECT_FALSE(owner.empty());
    EXPECT_EQ(se::decode_process(snap_c)->owner, owner);
    EXPECT_TRUE(rt.take_reactive_warnings().empty());
  }
  EXPECT_FALSE(app.exec_scheduler().get_process_info(child).has_value());  // reaped
  EXPECT_FALSE(app.exec_scheduler().get_process_info(action).has_value()); // reaped too
}

// R1b-mid s-m1 (S1-Q8): a resident a reload stops (set_tick_program, as AppRuntime::load calls it)
// is killed and reaped then, so nothing of the Runtime's owner is left in group 0 after teardown.
TEST(AriadneHazards, AResidentAReloadStopsIsReaped) {
  cvc::app app;
  {
    Runtime rt(app, "docs.reload");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_tick_program("(msg-recv \"never\")");
    for (int i = 0; i < 3; ++i)
      rt.drain();
    rt.set_tick_program("(msg-recv \"never.again\")"); // a reload's set_tick_program
    for (int i = 0; i < 3; ++i)
      rt.drain();
    EXPECT_EQ(app.exec_scheduler().list_processes().size(), 1u); // the new resident only
  }
  const auto procs = app.exec_scheduler().list_processes();
  for (const auto &p : procs)
    std::printf("left: pid %d status %d\n", p.pid, static_cast<int>(p.status));
  EXPECT_EQ(procs.size(), 0u) << "a process of the torn-down Runtime's owner is left in group 0";
}

// --- Stage 1b Ariadne (td 8.2) ---
//
// Threaded Stage 1b's Ariadne cases (S1.md section 4; td 8.5, 8.6): one pump of group 0 a frame for
// several Runtimes (drain_begin, app.exec_pump_frame, drain_end), isolated documents on the app's
// pool (ariadne.exec.isolate_documents, S1-Q6), providers and posts on the caller's group (B30), a
// spawned child's context from its parent's (S1.10) and the init lane's own host (S1-Q2).

namespace {

// The sanitizer jobs set CVC_LOCKS_SANITIZER=1; their builds run 5-15x slower.
bool s1b_under_sanitizer() {
  const char *v = std::getenv("CVC_LOCKS_SANITIZER");
  return v && *v && std::string(v) != "0";
}

// Build the app's pool before anything builds group 0 or the lock manager (S1-Q1), so the manager
// is shared and the pool may use its workers. Returns the workers it has, after its clamps.
unsigned use_workers(cvc::app &app, unsigned threads, const char *who) {
  cvc::pool_options opts;
  opts.threads = threads;
  const unsigned got = app.exec_pool(opts).threads();
  if (threads == cvc::pool_options::auto_threads)
    std::printf("%s: the app's pool has %u workers (auto)\n", who, got);
  else
    std::printf("%s: the app's pool has %u workers (asked for %u)\n", who, got, threads);
  return got;
}

// A cvc::app that hands out group 0 (its exec scheduler) only when something has built it.
struct GroupZeroProbeApp : cvc::app {
  cvc::state_exec::async_scheduler *group0() {
    boost::mutex::scoped_lock lock(_execSchedulerMutex);
    return _execScheduler.get();
  }
};

// Where a test `any` native ran: (label, thread) pairs, the label being its string argument, else
// the calling document's prefix.
struct ThreadProbe {
  std::mutex m;
  std::set<std::pair<std::string, std::thread::id>> seen;
  void record(const std::string &label) {
    std::lock_guard<std::mutex> lock(m);
    seen.insert({label, std::this_thread::get_id()});
  }
  std::set<std::thread::id> threads() {
    std::lock_guard<std::mutex> lock(m);
    std::set<std::thread::id> out;
    for (const auto &s : seen)
      out.insert(s.second);
    return out;
  }
  std::set<std::string> labels() {
    std::lock_guard<std::mutex> lock(m);
    std::set<std::string> out;
    for (const auto &s : seen)
      out.insert(s.first);
    return out;
  }
};

// Register `name` on `app` as an `any` native that records where it runs: the thread probe.
void register_thread_probe(cvc::app &app, const std::shared_ptr<ThreadProbe> &probe,
                           const std::string &name) {
  namespace se = cvc::state_exec;
  register_action_intrinsics(
      app,
      [probe, name](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        const std::string doc = ictx.root_path;
        se::builtins::register_fn(
            env, name, [probe, doc](std::span<const se::value_t> args) -> se::value_t {
              const std::string *label =
                  args.empty() ? nullptr : std::get_if<std::string>(&args[0].v);
              probe->record(label ? *label : doc);
              return se::value_t(std::monostate{});
            });
      },
      se::provider_affinity::any);
}

// A gate a kernel or an HTTP handler waits at until the test opens it, so its call stays in flight
// while the test looks. It opens by itself after `seconds`: a call that runs inline on a pumping
// thread by mistake then fails the test instead of hanging it.
struct Gate {
  std::mutex m;
  std::condition_variable cv;
  bool open = false;
  int arrived = 0;
  bool timed_out = false;
  void pass(double seconds = 30.0) {
    std::unique_lock<std::mutex> lock(m);
    ++arrived;
    if (!cv.wait_for(lock, std::chrono::duration<double>(seconds), [this] { return open; }))
      timed_out = true;
  }
  void release() {
    {
      std::lock_guard<std::mutex> lock(m);
      open = true;
    }
    cv.notify_all();
  }
  int arrivals() {
    std::lock_guard<std::mutex> lock(m);
    return arrived;
  }
  bool opened_by_itself() {
    std::lock_guard<std::mutex> lock(m);
    return timed_out;
  }
};

// Opens its gates as it goes: declared after what waits at them, so it goes first.
struct GateOpener {
  std::vector<std::shared_ptr<Gate>> gates;
  ~GateOpener() {
    for (const std::shared_ptr<Gate> &g : gates)
      g->release();
  }
};

// One test's documents, under names no other process uses (the threads_auto CTest entry runs the
// binary beside the per-case entries), removed when it ends.
struct TempDocs {
  std::string tag = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  std::vector<std::filesystem::path> paths;
  ~TempDocs() {
    for (const std::filesystem::path &p : paths) {
      std::error_code ec;
      std::filesystem::remove(p, ec);
    }
  }
  std::string write(const std::string &name, const std::string &text) {
    const std::filesystem::path p =
        std::filesystem::temp_directory_path() / ("ariadne_s1b_" + name + "_" + tag + ".ari");
    std::ofstream(p) << text;
    paths.push_back(p);
    return p.string();
  }
};

const char kS1bMeta[] = "meta: {min_libcvc: 3.4.0}\n";

// Run `frame` until `done` holds or `seconds` pass (a one-sided ceiling, rule 7).
template <class Frame, class Done>
bool frames_until(Frame frame, Done done, double seconds = 10.0) {
  const auto t0 = std::chrono::steady_clock::now();
  while (!done()) {
    if (seconds_since(t0) > seconds)
      return done();
    frame();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

// A node's value, without making the node; "" when there is none.
std::string found_value(cvc::app &app, const std::string &path) {
  cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? n->value() : std::string();
}

// A node's value as an integer; -1 while it has none.
long long found_int(cvc::app &app, const std::string &path) {
  const std::string v = found_value(app, path);
  return v.empty() ? -1 : std::stoll(v);
}

// The pids in a space-separated list.
std::set<int> pid_set(const std::string &list) {
  std::set<int> out;
  std::size_t i = 0;
  while (i < list.size()) {
    std::size_t j = list.find(' ', i);
    if (j == std::string::npos)
      j = list.size();
    if (j > i)
      out.insert(std::stoi(list.substr(i, j - i)));
    i = j + 1;
  }
  return out;
}

const char *affinity_name(cvc::state_exec::group_affinity a) {
  return a == cvc::state_exec::group_affinity::host ? "host" : "any";
}

// A backend that counts the frames begun inside one of the app's pump_alls (td 8.6: render runs
// only between pumps), seen from outside; render's own debug assertion is the latch.
struct LatchBackend : MockBackend {
  explicit LatchBackend(cvc::app &a) : app(&a) {}
  cvc::app *app;
  int frames = 0;
  int in_pump = 0;
  void begin_frame() override {
    ++frames;
    if (cvc::exec_pool *pool = app->exec_pool_probe(); pool && pool->in_pump_all())
      ++in_pump;
    log.clear(); // one frame's calls are enough
    MockBackend::begin_frame();
  }
};

} // namespace

// IS-1b (td 8.5): IS-1 in an isolated document's group. The document is eligible (S1-Q6: a prefix,
// a strict channels: block, no global channel, no oidc, no hole leaving it), so with
// ariadne.exec.isolate_documents its programs run in a group of its own, which plain drain() pumps
// through the app's pool, on workers too under CVC_EXEC_FORCE_MOVE. The child's message reaches
// the resident, its write lands under the prefix, nothing of it is in group 0, and the teardown
// destroys the group with it.
TEST(SpawnContext, IS01b_InAnIsolatedDocument) {
  namespace se = cvc::state_exec;
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  // One group alone under drain() is pumped by the caller (no helper is woken for it); forced
  // moves pump it on another thread than last time, so workers pump it too (R1b-mid S-M1).
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1");
  GroupZeroProbeApp app;
  const unsigned workers = use_workers(app, 4, "IS-1b");
  cvc::state &root = cvc::state::instance(app);
  root("ariadne.exec.isolate_documents").value(std::string("1"));
  TempDocs docs;
  const std::string path =
      docs.write("is01b", std::string(kS1bMeta) +
                              "channels:\n"
                              "  - box\n"
                              "  - never\n"
                              "on_tick: |\n"
                              "  (state-set \"got\" (get-attr (msg-recv \"box\") \"payload\"))\n"
                              "root:\n"
                              "  - text: is01b\n");
  {
    MockBackend mb;
    AppRuntime art(app, "doc");
    art.set_backend(mb);
    art.load(path);
    se::exec_group *group = art.runtime().isolated_group();
    ASSERT_NE(group, nullptr) << "the document stayed in group 0: "
                              << art.runtime().isolation_reason();
    const auto frame = [&] {
      art.runtime().render();
      art.drain();
    };
    const std::uint64_t worker_pumps0 = app.exec_pool().stats().worker_pumps;
    frame(); // the resident starts and parks on "box"
    std::string outcome = "pending";
    const auto t0 = std::chrono::steady_clock::now();
    art.run_program(R"S((state-set "child" (spawn "(begin (state-set \"w\" \"1\")
                          (msg-send \"box\" \"hello\") (msg-recv \"never\"))")))S",
                    [&](const std::string &why) { outcome = why; });
    frames_until(frame,
                 [&] { return found_value(app, "doc.got") == "hello" && outcome != "pending"; });
    const std::uint64_t worker_pumps = app.exec_pool().stats().worker_pumps - worker_pumps0;
    std::printf("IS-1b: %.3f ms from the program to the resident's write (%u workers, %llu "
                "pumps on workers)\n",
                1e3 * seconds_since(t0), workers, static_cast<unsigned long long>(worker_pumps));
    if (workers > 0)
      EXPECT_GT(worker_pumps, 0u) << "no worker pumped the document's group";
    EXPECT_EQ(outcome, "") << "the action did not finish";
    EXPECT_EQ(found_value(app, "doc.got"), "hello");
    EXPECT_EQ(found_value(app, "doc.w"), "1");
    EXPECT_EQ(root.findDescendant("w"), nullptr); // nothing outside the document's prefix
    EXPECT_EQ(root.findDescendant("got"), nullptr);
    ASSERT_FALSE(found_value(app, "doc.child").empty());
    const int child = std::stoi(found_value(app, "doc.child"));
    const auto info = group->sched().get_process_info(child);
    ASSERT_TRUE(info.has_value()) << "the child is not in the document's group";
    EXPECT_EQ(info->status, se::process_status::waiting); // parked on "never"
    if (se::async_scheduler *g0 = app.group0())
      EXPECT_FALSE(g0->get_process_info(child).has_value()) << "the child is in group 0";
    const std::vector<std::string> warns = art.take_warnings();
    EXPECT_TRUE(warns.empty()) << ::testing::PrintToString(warns);
  }
  // The group, with the parked child and the contexts it held, went with the document.
  EXPECT_EQ(se::detail::live_groups(app), 0u);
}

// AR-1 (td 8.6): at threads auto with no document opted in, nothing runs on a worker. Three
// documents in group 0 run an init script, tick residents, actions, a spawned child and an await
// through drain_begin, exec_pump_frame, drain_end; an `any` native records the thread of each lane.
// Every call ran on the frame thread, and no worker pumped (the pool's stats().worker_pumps).
TEST(AriadneFrames, AR01_NoDocumentOptedInStaysOnTheFrameThread) {
  namespace se = cvc::state_exec;
  cvc::app app;
  const unsigned workers = use_workers(app, cvc::pool_options::auto_threads, "AR-1");
  cvc::state &root = cvc::state::instance(app);
  // An await is charged its call's time: no cap to run out on a loaded machine.
  root("ariadne.limits.action_max_steps").value(std::string("0"));
  root("ariadne.limits.action_max_time").value(std::string("0"));
  auto probe = std::make_shared<ThreadProbe>();
  register_thread_probe(app, probe, "ar01-probe");
  register_action_intrinsics(
      app,
      [](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        if (!ictx.host)
          return;
        se::register_async_fn(env, *ictx.host, "ar01-slow",
                              [](std::span<const se::value_t>) -> se::async_kernel {
                                return [](se::async_call &) -> se::value_t {
                                  std::this_thread::sleep_for(std::chrono::milliseconds(2));
                                  return se::value_t(std::int64_t(1));
                                };
                              });
      },
      se::provider_affinity::any);
  const std::uint64_t worker_pumps0 = app.exec_pool().stats().worker_pumps;
  std::vector<std::string> errs;
  ASSERT_TRUE(
      run_init(app, "ar1.d0", R"S((begin (ar01-probe "init") (state-set "init" 1)))S", &errs))
      << ::testing::PrintToString(errs);
  Runtime d0(app, "ar1.d0"), d1(app, "ar1.d1"), d2(app, "ar1.d2");
  MockBackend m0, m1, m2;
  d0.set_backend(&m0);
  d1.set_backend(&m1);
  d2.set_backend(&m2);
  Runtime *docs[] = {&d0, &d1, &d2};
  for (Runtime *rt : docs)
    rt->set_tick_program(R"S((begin (ar01-probe "tick") (state-incr "ticks")))S");
  std::string outcome0 = "pending", outcome1 = "pending";
  d0.run_program(R"S((begin (ar01-probe "action")
      (state-set "child" (spawn "(begin (ar01-probe \"child\") (state-set \"spawned\" 1))"))
      (state-set "r" (await (ar01-slow-async)))
      (ar01-probe "resumed")
      (state-set "done" 1)))S",
                 [&](const std::string &why) { outcome0 = why; });
  d1.run_program(R"S((begin (ar01-probe "action") (state-set "done" 1)))S",
                 [&](const std::string &why) { outcome1 = why; });
  const auto frame = [&] {
    for (Runtime *rt : docs)
      rt->render();
    for (Runtime *rt : docs)
      rt->drain_begin();
    app.exec_pump_frame();
    for (Runtime *rt : docs)
      rt->drain_end();
  };
  const auto t0 = std::chrono::steady_clock::now();
  const bool finished = frames_until(frame, [&] {
    return outcome0 != "pending" && outcome1 != "pending" &&
           found_value(app, "ar1.d0.spawned") == "1" && found_int(app, "ar1.d0.ticks") >= 3 &&
           found_int(app, "ar1.d1.ticks") >= 3 && found_int(app, "ar1.d2.ticks") >= 3;
  });
  const std::set<std::thread::id> threads = probe->threads();
  std::printf("AR-1: %.3f s at %u workers; the programs ran on %zu threads\n", seconds_since(t0),
              workers, threads.size());
  EXPECT_TRUE(finished);
  EXPECT_EQ(outcome0, "");
  EXPECT_EQ(outcome1, "");
  EXPECT_EQ(found_value(app, "ar1.d0.init"), "1");
  EXPECT_EQ(found_value(app, "ar1.d0.r"), "1");
  EXPECT_EQ(found_value(app, "ar1.d0.done"), "1");
  EXPECT_EQ(found_value(app, "ar1.d1.done"), "1");
  EXPECT_EQ(probe->labels(), (std::set<std::string>{"action", "child", "init", "resumed", "tick"}));
  EXPECT_EQ(threads, std::set<std::thread::id>{std::this_thread::get_id()})
      << "a program ran off the frame thread";
  EXPECT_EQ(app.exec_pool().stats().worker_pumps, worker_pumps0) << "a worker pumped a group";
  EXPECT_EQ(app.exec_pool().stats().worker_pumps, 0u);
}

// AR-2 (td 8.6; td 5 item 10): three Runtimes in group 0 through drain_begin, exec_pump_frame,
// drain_end. Group 0 is pumped once a frame: another component's (await #f) loop resumes once a
// frame, not once more for each Runtime's drain. An action's (await (slow-op-async)) whose call
// ends between two Runtimes' drain_end calls resumes at the next frame's pump, exactly one frame
// later, not in a later drain_end of the same frame. The call's kernel waits at a gate until then.
TEST(AriadneFrames, AR02_ThreeDocumentsInGroupZeroPumpOnceAFrame) {
  namespace se = cvc::state_exec;
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  // The call waits at the gate: no cap to run out meanwhile.
  root("ariadne.limits.action_max_steps").value(std::string("0"));
  root("ariadne.limits.action_max_time").value(std::string("0"));
  app.exec_async_host(); // warm it on this thread
  const auto gate = std::make_shared<Gate>();
  register_action_intrinsics(
      app,
      [gate](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        if (!ictx.host)
          return;
        se::register_async_fn(env, *ictx.host, "slow-op",
                              [gate](std::span<const se::value_t>) -> se::async_kernel {
                                return [gate](se::async_call &) -> se::value_t {
                                  gate->pass();
                                  return se::value_t(std::int64_t(1));
                                };
                              });
      },
      se::provider_affinity::any);
  ForeignAwaitLoop loop(app, "pump.n");
  Runtime a(app, "a"), b(app, "b"), c(app, "c");
  MockBackend ma, mb, mc;
  a.set_backend(&ma);
  b.set_backend(&mb);
  c.set_backend(&mc);
  b.set_tick_program("(state-set \"ticked\" \"1\")"); // all three run programs of their own
  c.set_tick_program("(state-set \"ticked\" \"1\")");
  a.set_root(group({button("Go", "(state-set \"r\" (await (slow-op-async)))")}));
  GateOpener opener{{gate}};
  Runtime *docs[] = {&a, &b, &c};
  const auto begin_and_pump = [&] {
    for (Runtime *rt : docs)
      rt->render();
    for (Runtime *rt : docs)
      rt->drain_begin();
    app.exec_pump_frame();
  };
  // a's drain_end, then `between`, then b's and c's.
  const auto end_frame = [&](const std::function<void()> &between) {
    a.drain_end();
    if (between)
      between();
    b.drain_end();
    c.drain_end();
  };
  const auto frame = [&] {
    begin_and_pump();
    end_frame({});
  };
  frame();
  frame(); // the loop and the ticks have started
  const long long n0 = found_int(app, "pump.n");
  ASSERT_GE(n0, 0) << "the loop never resumed";
  constexpr int kFrames = 4;
  for (int f = 0; f < kFrames; ++f)
    frame();
  EXPECT_EQ(found_int(app, "pump.n") - n0, kFrames)
      << "group 0 must be pumped once a frame, whatever the number of Runtimes";
  EXPECT_EQ(found_value(app, "b.ticked"), "1");
  EXPECT_EQ(found_value(app, "c.ticked"), "1");

  ma.button_click = true; // a's action: submitted by drain_begin, parked at its await by the pump
  begin_and_pump();
  ma.button_click = false;
  end_frame([&] {
    // The call is made: let its kernel end, and wait until its completion has been posted.
    const auto t0 = std::chrono::steady_clock::now();
    while (gate->arrivals() == 0 && seconds_since(t0) < 10.0)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    gate->release();
    app.exec_async_host().wait_idle();
  });
  EXPECT_EQ(gate->arrivals(), 1) << "the action never made its call";
  EXPECT_EQ(found_value(app, "a.r"), "") << "the await resumed in the frame its call ended in";
  begin_and_pump();
  EXPECT_EQ(found_value(app, "a.r"), "1") << "the await did not resume at the next frame's pump";
  end_frame({});
  EXPECT_TRUE(a.take_reactive_warnings().empty());
}

// AR-3 (td 8.6; S1.10): four eligible isolated documents at 4 workers, each with a busy resident (a
// fixed loop each tick), through drain_begin, exec_pump_frame, drain_end. The residents step on at
// least two threads (an `any` native records them) and workers pump; render never begins inside a
// pump_all; a quick action completes in the frame it was submitted in, or in the next when the
// frame's deadline skipped its group (td 4.10); and one document's ps,
// inspect and kill do not see another's processes (td 5 item 11). The render check here cannot
// fail: this test calls render() itself, between pump_alls. The latch S1.10 asks for is
// assert_outside_pump in Runtime::Impl::render (ariadne.cpp), a debug-build assertion: Release
// builds, this box's and the CI legs', compile it out, so no case here exercises it.
TEST(AriadneFrames, AR03_IsolatedDocumentsRunOnWorkers) {
  namespace se = cvc::state_exec;
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  const unsigned workers = use_workers(app, 4, "AR-3");
  cvc::state::instance(app)("ariadne.exec.isolate_documents").value(std::string("1"));
  auto probe = std::make_shared<ThreadProbe>();
  register_thread_probe(app, probe, "ar03-probe");
  const int spin = s1b_under_sanitizer() ? 300 : 3000;
  TempDocs paths;
  const std::string path =
      paths.write("ar03", std::string(kS1bMeta) +
                              "channels:\n"
                              "  - box\n"
                              "on_tick: |\n"
                              "  (begin (ar03-probe) (state-set \"pid\" (self-pid))\n"
                              "    (set i 0) (while (< i " +
                              std::to_string(spin) +
                              ") (set i (+ i 1))))\n"
                              "root:\n"
                              "  - text: ar03\n");
  constexpr int kDocs = 4;
  const auto prefix = [](int i) { return "docs.d" + std::to_string(i); };
  std::vector<std::unique_ptr<LatchBackend>> backends;
  std::vector<std::unique_ptr<AppRuntime>> docs;
  for (int i = 0; i < kDocs; ++i) {
    backends.push_back(std::make_unique<LatchBackend>(app));
    docs.push_back(std::make_unique<AppRuntime>(app, prefix(i)));
    docs.back()->set_backend(*backends.back());
    docs.back()->load(path);
    se::exec_group *group = docs.back()->runtime().isolated_group();
    ASSERT_NE(group, nullptr) << prefix(i) << " stayed in group 0: "
                              << docs.back()->runtime().isolation_reason();
    EXPECT_STREQ(affinity_name(group->opts().affinity), "any") << prefix(i);
  }
  const auto frame = [&] {
    for (auto &d : docs)
      d->runtime().render();
    for (auto &d : docs)
      d->drain_begin();
    app.exec_pump_frame();
    for (auto &d : docs)
      d->drain_end();
  };
  const auto pids_written = [&] {
    for (int i = 0; i < kDocs; ++i)
      if (found_value(app, prefix(i) + ".pid").empty())
        return false;
    return true;
  };
  const std::uint64_t worker_pumps0 = app.exec_pool().stats().worker_pumps;
  int frames = 0;
  const auto t0 = std::chrono::steady_clock::now();
  const bool spread = frames_until(
      [&] {
        frame();
        ++frames;
      },
      [&] {
        return frames >= 8 && pids_written() && (workers == 0 || probe->threads().size() >= 2);
      },
      20.0);
  const std::uint64_t worker_pumps = app.exec_pool().stats().worker_pumps - worker_pumps0;
  std::printf("AR-3: %d frames in %.3f s at %u workers; the residents stepped on %zu threads, "
              "%llu pumps on workers\n",
              frames, seconds_since(t0), workers, probe->threads().size(),
              static_cast<unsigned long long>(worker_pumps));
  ASSERT_TRUE(pids_written()) << "a resident never ran";
  if (workers > 0) {
    EXPECT_TRUE(spread);
    EXPECT_GE(probe->threads().size(), 2u) << "the residents all stepped on one thread";
    EXPECT_GT(worker_pumps, 0u) << "no worker pumped a group";
  } else {
    std::printf("AR-3: the pool has no workers here, so the threads are not checked\n");
  }
  for (int i = 0; i < kDocs; ++i) {
    EXPECT_GT(backends[i]->frames, 0) << prefix(i);
    EXPECT_EQ(backends[i]->in_pump, 0) << prefix(i) << " rendered inside a pump_all";
  }

  // A quick action completes in its drain (td 4.11 item 7) when the frame started its group. With
  // more groups than pumping threads and pumps that outlast the frame's 0.1 s deadline (a Debug
  // build on a 3-core runner: 2 workers and the caller for 4 busy groups), the deadline skips the
  // group that would start last (td 4.10); it starts first next frame, and its action completes
  // then. pool_link().skipped, read after the pump_all, names the groups this frame did not start.
  for (auto &d : docs)
    d->run_program("(state-set \"quick\" (+ 1 2))");
  frame();
  std::vector<int> skipped;
  for (int i = 0; i < kDocs; ++i) {
    if (docs[i]->runtime().isolated_group()->pool_link().skipped) {
      skipped.push_back(i);
      continue;
    }
    EXPECT_EQ(found_value(app, prefix(i) + ".quick"), "3")
        << prefix(i) << "'s quick action did not complete in its drain";
  }
  EXPECT_LT(skipped.size(), static_cast<std::size_t>(kDocs)) << "the frame started no group";
  if (!skipped.empty()) {
    std::printf("AR-3: the frame's deadline skipped %zu of %d groups; their actions complete in "
                "the next frame\n",
                skipped.size(), kDocs);
    frame();
    for (int i : skipped)
      EXPECT_EQ(found_value(app, prefix(i) + ".quick"), "3")
          << prefix(i) << "'s group was skipped, and its quick action did not complete in the "
          << "next frame, which starts it first";
  }

  // ps, inspect and kill see only the document's own group (td 5 item 11). Pids stay unique.
  std::vector<int> pids;
  for (int i = 0; i < kDocs; ++i)
    pids.push_back(std::stoi(found_value(app, prefix(i) + ".pid")));
  EXPECT_EQ(std::set<int>(pids.begin(), pids.end()).size(), pids.size()) << "a pid repeats";
  const std::string own = std::to_string(pids[0]), other = std::to_string(pids[1]);
  const auto either = [](const std::string &key, const std::string &test, const char *yes,
                         const char *no) {
    return " (state-set \"" + key + "\" (if " + test + " \"" + yes + "\" \"" + no + "\"))";
  };
  docs[0]->run_program("(begin (state-set \"ps\" (string.join (collections.map (ps)"
                       " (lambda (p) (str (get-attr p \"pid\")))) \" \"))" +
                       either("inspect_own", "(inspect " + own + ")", "seen", "none") +
                       either("inspect_other", "(inspect " + other + ")", "seen", "none") +
                       either("kill_other", "(kill " + other + ")", "killed", "refused") + ")");
  EXPECT_TRUE(frames_until(frame, [&] { return !found_value(app, "docs.d0.kill_other").empty(); }));
  const std::set<int> seen = pid_set(found_value(app, "docs.d0.ps"));
  std::printf("AR-3: docs.d0's ps lists %s\n", found_value(app, "docs.d0.ps").c_str());
  EXPECT_EQ(seen.count(pids[0]), 1u) << "ps does not list the document's own resident";
  for (int i = 1; i < kDocs; ++i)
    EXPECT_EQ(seen.count(pids[i]), 0u) << "docs.d0's ps lists " << prefix(i) << "'s resident";
  EXPECT_EQ(found_value(app, "docs.d0.inspect_own"), "seen");
  EXPECT_EQ(found_value(app, "docs.d0.inspect_other"), "none");
  EXPECT_EQ(found_value(app, "docs.d0.kill_other"), "refused");
  const auto other_info = docs[1]->runtime().isolated_group()->sched().get_process_info(pids[1]);
  ASSERT_TRUE(other_info.has_value());
  EXPECT_FALSE(se::is_finished(other_info->status)) << "docs.d0 killed docs.d1's resident";
}

// AR-3b (td 8.6, B30; S1.9): an isolated `any` document's providers post to its own group. At 4
// workers one action calls an AppRuntime async verb with a done channel, opens a stream, waits
// while a producer thread posts on it, closes it and makes a request to a local HTTP server. The
// verb's kernel and the server's handler wait at gates, so the test sees each call in flight: the
// document's group tracks it (its completion is posted to the call's owner) and group 0 tracks
// nothing. The verb's done message, the stream's "live" and "closed" posts and the producer's seq
// post reach a resident in the group. Group 0 takes no post across the action (its ingress count,
// ingress_posts_for_test, does not move), and drained at the end it holds no message.
// CVC_EXEC_FORCE_MOVE pumps the document's one group on another thread than last time, so workers
// pump it and the providers run there, not only on the frame thread (R1b-mid S-M1): an `any` probe
// in the action sees a thread other than the frame thread, and worker pumps move. That is what the
// TSan legs need of this case.
TEST(AriadneFrames, AR03b_ProvidersPostToTheirGroup) {
  namespace se = cvc::state_exec;
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const bool net = cvc::net::have_http_backend();
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1"); // read when the pool is built, below
  GroupZeroProbeApp app;
  const unsigned workers = use_workers(app, 4, "AR-3b");
  auto probe = std::make_shared<ThreadProbe>();
  register_thread_probe(app, probe, "ar3b-probe");
  cvc::state &root = cvc::state::instance(app);
  root("ariadne.exec.isolate_documents").value(std::string("1"));
  // The verb's kernel waits at a gate: no cap to run out meanwhile.
  root("ariadne.limits.action_max_steps").value(std::string("0"));
  root("ariadne.limits.action_max_time").value(std::string("0"));
  register_stream_intrinsics(app);
  const auto verb_gate = std::make_shared<Gate>();
  const auto net_gate = std::make_shared<Gate>();
  std::optional<LocalHttpServer> api;
  if (net)
    api.emplace([net_gate](const LocalHttpServer::Request &req) -> LocalHttpServer::Reply {
      if (req.target != "/ar3b")
        return {404, {}, ""};
      net_gate->pass();
      return {200, {}, "ar3b"};
    });
  else
    std::printf("AR-3b: libcvc built without an HTTP backend, so no request is made\n");
  TempDocs paths;
  const std::string path =
      paths.write("ar03b", std::string(kS1bMeta) +
                               "channels:\n"
                               "  - ar3b.done\n"
                               "  - ar3b.go\n"
                               "  - streams.cam0.evt\n"
                               "  - streams.cam0.seq\n"
                               "  - never\n"
                               "on_tick: |\n"
                               "  (begin (state-set \"evt1\" (msg-recv \"streams.cam0.evt\"))\n"
                               "    (state-set \"seq\" (msg-recv \"streams.cam0.seq\"))\n"
                               "    (state-set \"evt2\" (msg-recv \"streams.cam0.evt\"))\n"
                               "    (state-set \"done\" (msg-recv \"ar3b.done\"))\n"
                               "    (msg-recv \"never\"))\n"
                               "root:\n"
                               "  - text: ar03b\n");
  MockBackend mb;
  AppRuntime art(app, "docs.net");
  art.set_backend(mb);
  art.register_async_verb("ar3b-work", "ar3b.done", [verb_gate] {
    verb_gate->pass();
    return std::string("worked");
  });
  if (net)
    ASSERT_EQ(art.enable_net(allow({api->origin()})), "");
  GateOpener opener{{verb_gate, net_gate}};
  art.load(path);
  se::exec_group *group = art.runtime().isolated_group();
  ASSERT_NE(group, nullptr) << "the document stayed in group 0: "
                            << art.runtime().isolation_reason();
  EXPECT_STREQ(affinity_name(group->opts().affinity), "any");
  const auto frame = [&] {
    art.runtime().render();
    art.drain();
  };
  const auto in_flight = [&](std::size_t in_group, const char *what) {
    EXPECT_EQ(group->sched().async_calls_in_flight(), in_group) << what;
    if (se::async_scheduler *g0 = app.group0()) {
      EXPECT_EQ(g0->async_calls_in_flight(), 0u) << what << ": group 0 tracks a call";
      EXPECT_EQ(g0->process_count(), 0) << what << ": a process in group 0";
    }
  };
  for (int i = 0; i < 3; ++i)
    frame(); // the resident starts and parks
  // The action parks on ar3b.go once its stream is open, while a producer thread posts on it.
  std::string program = "(begin (ar3b-probe \"start\") (state-set \"verb\" (ar3b-work))"
                        " (ar3b-probe \"verb\")"
                        " (set h (stream-open (dict \"id\" \"cam0\" \"w\" 4 \"h\" 2"
                        " \"heartbeat_hz\" 0)))"
                        " (state-set \"opened\" (get-attr h \"ok\"))"
                        " (state-set \"token\" (get-attr h \"token\"))"
                        " (msg-recv \"ar3b.go\") (ar3b-probe \"go\")"
                        " (state-set \"closed\" (get-attr (stream-close h) \"ok\"))";
  if (net)
    program += " (state-set \"status\" (get-attr (http-get \"" + api->url("/ar3b") +
               "\") \"status\")) (ar3b-probe \"net\")";
  program += " (state-set \"finished\" 1))";
  std::string outcome = "pending";
  // Group 0's ingress before the action: 0 when nothing has built group 0 yet (a post would).
  const std::uint64_t g0_posts0 = app.group0() ? app.group0()->ingress_posts_for_test() : 0;
  const std::uint64_t worker_pumps0 = app.exec_pool().stats().worker_pumps;
  const auto t0 = std::chrono::steady_clock::now();
  art.run_program(program, [&](const std::string &why) { outcome = why; });
  ASSERT_TRUE(frames_until(frame, [&] { return verb_gate->arrivals() > 0; }))
      << "the verb's kernel never started";
  in_flight(1, "the verb's call");
  verb_gate->release();
  art.wait_idle(); // its completion and its done message are posted
  // A producer thread posts a seq on the open stream (stream::post_seq, as its producer_thread
  // does): the post goes to the group the stream was opened in, where the resident takes it.
  ASSERT_TRUE(frames_until(frame, [&] { return !found_value(app, "docs.net.token").empty(); }))
      << "the action never opened its stream";
  cvc::ariadne::stream::stream *stream =
      document_stream(&art.runtime().document_scope(), found_value(app, "docs.net.token"));
  ASSERT_NE(stream, nullptr) << "the document holds no stream "
                             << found_value(app, "docs.net.token");
  std::thread producer([stream] { stream->post_seq(7); });
  producer.join();
  EXPECT_TRUE(frames_until(frame, [&] { return !found_value(app, "docs.net.seq").empty(); }))
      << "the producer's post never reached the resident";
  group->sched().post_message(se::resolve_channel_key("docs.net", "ar3b.go"),
                              se::value_t(std::string("go")));
  if (net) {
    ASSERT_TRUE(frames_until(frame, [&] { return net_gate->arrivals() > 0; }))
        << "the request never reached the server";
    in_flight(1, "the request");
    net_gate->release();
  }
  EXPECT_TRUE(frames_until(
      frame, [&] { return outcome != "pending" && !found_value(app, "docs.net.done").empty(); }));
  const std::uint64_t worker_pumps = app.exec_pool().stats().worker_pumps - worker_pumps0;
  const std::set<std::thread::id> threads = probe->threads();
  const bool off_frame = std::any_of(threads.begin(), threads.end(), [](std::thread::id t) {
    return t != std::this_thread::get_id();
  });
  std::printf("AR-3b: %.3f s at %u workers; %llu pumps on workers; the action ran on %zu "
              "threads\n",
              seconds_since(t0), workers, static_cast<unsigned long long>(worker_pumps),
              threads.size());
  if (workers > 0) {
    EXPECT_GT(worker_pumps, 0u) << "no worker pumped the document's group";
    EXPECT_TRUE(off_frame) << "the action's providers ran only on the frame thread";
  }
  EXPECT_EQ(outcome, "") << "the action did not finish";
  EXPECT_EQ(found_value(app, "docs.net.verb"), "worked");
  EXPECT_EQ(found_value(app, "docs.net.opened"), "true");
  EXPECT_EQ(found_value(app, "docs.net.closed"), "true");
  if (net)
    EXPECT_EQ(found_value(app, "docs.net.status"), "200");
  EXPECT_EQ(found_value(app, "docs.net.finished"), "1");
  EXPECT_EQ(found_value(app, "docs.net.done"), "worked") << "the verb's done message";
  EXPECT_EQ(found_value(app, "docs.net.evt1"), "live") << "the stream's post at its open";
  EXPECT_EQ(found_value(app, "docs.net.seq"), "7") << "the producer thread's post";
  EXPECT_EQ(found_value(app, "docs.net.evt2"), "closed") << "the stream's post at its close";
  EXPECT_FALSE(verb_gate->opened_by_itself()) << "the verb's kernel waited out its gate";
  EXPECT_FALSE(net_gate->opened_by_itself()) << "the server's handler waited out its gate";
  in_flight(0, "at the end");
  if (se::async_scheduler *g0 = app.group0()) {
    EXPECT_EQ(g0->ingress_posts_for_test(), g0_posts0) << "a post or completion went to group 0";
    g0->drain_ingress();
    EXPECT_EQ(g0->total_pending_messages(), 0u) << "a post reached group 0";
  }
}

// SP-1 (S1.10; td 4.15): a spawned child takes its context from its parent's. A resident's chroot
// is deleted (state::removeChild, as state-delete unlinks), then a message makes the resident spawn
// a child that writes: the write lands in the detached node the resident's context still holds, as
// the library's default spawn context does, and no node is made at the old path. Spawning by path
// re-chrooted the child, which made a new node there.
TEST(SpawnContext, SP01_AChildOfADeletedChrootWritesTheDetachedNode) {
  namespace se = cvc::state_exec;
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  Runtime rt(app, "sp.doc");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_tick_program(
      R"S((begin (msg-recv "go") (state-set "child" (spawn "(state-set \"w\" \"1\")"))))S");
  for (int i = 0; i < 3; ++i)
    rt.drain(); // the resident starts and parks on "go"
  const cvc::state::state_ptr doc = root.findDescendantShared("sp.doc");
  ASSERT_TRUE(doc) << "the resident's chroot was never made";
  ASSERT_TRUE(root("sp").removeChild("doc")); // the document's subtree goes; the context keeps it
  ASSERT_EQ(root.findDescendant("sp.doc"), nullptr);
  app.exec_scheduler().post_message(se::resolve_channel_key("sp.doc", "go"),
                                    se::value_t(std::string("go")));
  const auto t0 = std::chrono::steady_clock::now();
  while (seconds_since(t0) < 10.0 && !doc->findDescendant("w") &&
         !root.findDescendant("sp.doc.w")) {
    rt.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  std::printf("SP-1: the child wrote after %.3f ms\n", 1e3 * seconds_since(t0));
  EXPECT_EQ(root.findDescendant("sp.doc"), nullptr) << "a node was made at the deleted path";
  EXPECT_NE(doc->findDescendant("child"), nullptr) << "the resident did not spawn";
  cvc::state *w = doc->findDescendant("w");
  ASSERT_NE(w, nullptr) << "the child's write did not land in the detached node";
  EXPECT_EQ(w->value(), "1");
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// EL-1 (S1-Q6, S2-Q16): with ariadne.exec.isolate_documents on, a document gets a group of its own
// only when it has a prefix, no oidc use and no writable link: hole whose target leaves its prefix.
// Its channels no longer matter (S2-Q16 lifted S1-Q6's channel rules: a `/` channel is homed at
// group 0 and routed): one with no channels: block, a block in warn mode, a global: true channel or
// a static `/` reference is eligible. An ineligible
// document stays in group 0 and gives a reason (its wording is not pinned), which the app's log
// shows once, however many frames it then runs (read through system.log_output; not checked in a
// log4cplus build). An eligible one's group is affinity::host when its host declared a
// thread-affine prefix at, under or above its prefix (R1b-mid S-M2: a subscriber above it is called
// for each of its writes), or its env holds a host_only native, else any. The decision is made at
// load.
TEST(AriadneFrames, EL01_IneligibleDocumentsStayInGroupZero) {
  namespace se = cvc::state_exec;
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  const std::string log_key("el01_log"); // app::log appends here (system.log_output)
  app.data(log_key, std::string());
  app.properties("system.log_output", log_key);
  use_workers(app, 4, "EL-1");
  cvc::state::instance(app)("ariadne.exec.isolate_documents").value(std::string("1"));
  TempDocs paths;
  std::optional<cvc_test::StubOidcProvider> op; // outlives the documents
  std::vector<std::unique_ptr<AppRuntime>> docs;
  int loaded = 0;
  const auto load = [&](const std::string &prefix, const std::string &text,
                        const std::function<void(AppRuntime &)> &setup = {}) -> AppRuntime & {
    docs.push_back(std::make_unique<AppRuntime>(app, prefix));
    if (setup)
      setup(*docs.back());
    docs.back()->load(paths.write("el01_" + std::to_string(loaded++), text));
    return *docs.back();
  };
  const auto expect_isolated = [](AppRuntime &doc, const char *affinity, const char *what) {
    Runtime &rt = doc.runtime();
    se::exec_group *group = rt.isolated_group();
    EXPECT_NE(group, nullptr) << what << ": stayed in group 0: " << rt.isolation_reason();
    EXPECT_EQ(rt.isolation_reason(), "") << what;
    if (group)
      EXPECT_STREQ(affinity_name(group->opts().affinity), affinity) << what;
  };
#ifndef USING_LOG4CPLUS_DEFAULT
  // The lines of the app's log that give `doc`'s reason: those naming its prefix, or, for the
  // empty prefix, those naming no other document of this case.
  const auto reason_lines = [&](AppRuntime &doc) {
    const std::string logged = app.data<std::string>(log_key);
    const std::string reason = doc.runtime().isolation_reason();
    std::size_t lines = 0;
    for (std::size_t at = 0; at < logged.size();) {
      std::size_t end = logged.find('\n', at);
      if (end == std::string::npos)
        end = logged.size();
      const std::string line = logged.substr(at, end - at);
      const bool names_it = doc.prefix().empty() ? line.find("docs.el.") == std::string::npos
                                                 : line.find(doc.prefix()) != std::string::npos;
      if (names_it && line.find(reason) != std::string::npos)
        ++lines;
      at = end + 1;
    }
    return lines;
  };
#endif
  const auto expect_group_zero = [&](AppRuntime &doc, const char *rule) {
    Runtime &rt = doc.runtime();
    for (int frame = 0; frame < 3; ++frame) // frames after the load log nothing more
      doc.drain();
    EXPECT_EQ(rt.isolated_group(), nullptr) << "isolated, though it breaks the rule: " << rule;
    EXPECT_FALSE(rt.isolation_reason().empty()) << "no reason given for the rule: " << rule;
    std::printf("EL-1: %s: %s\n", rule, rt.isolation_reason().c_str());
#ifndef USING_LOG4CPLUS_DEFAULT
    EXPECT_EQ(reason_lines(doc), 1u)
        << "the reason for the rule '" << rule << "' was not logged once:\n"
        << app.data<std::string>(log_key);
#endif
  };
  const std::string strict = std::string(kS1bMeta) + "channels:\n  - box\n";
  const std::string text = "root:\n  - text: el01\n";
  const std::string panel = paths.write(
      "el01_panel", "root:\n  - slider_int: Level\n    bind: lvl\n    lo: 0\n    hi: 100\n");
  const auto hole = [&](const std::string &target) {
    return strict + "windows:\n  - window: W\n    children:\n      - load: " + panel +
           "\n        as: rf\n        link:\n          lvl: " + target + "\n";
  };

  // Eligible.
  expect_isolated(load("docs.el.ok", strict + text), "any", "an eligible document");
  expect_isolated(load("docs.el.inside", hole("globals.level")), "any",
                  "a writable hole inside its prefix");
  expect_isolated(load("docs.el.ro", hole("{ to: /shared.level, mode: ro }")), "any",
                  "a read-only hole leaving its prefix");
  expect_isolated(load("docs.el.scene", strict + text,
                       [](AppRuntime &a) { a.declare_thread_affine_prefix("docs.el.scene.view"); }),
                  "host", "a thread-affine prefix declared under it");
  expect_isolated(load("docs.el.stage.doc", strict + text,
                       [](AppRuntime &a) { a.declare_thread_affine_prefix("docs.el.stage"); }),
                  "host", "a thread-affine prefix declared above it");
  // S1-Q6's channel rules, lifted by S2-Q16.
  expect_isolated(load("docs.el.nochannels", std::string(kS1bMeta) + text), "any",
                  "no channels: block");
  expect_isolated(load("docs.el.warn", std::string(kS1bMeta) +
                                           "lint:\n  channels: warn\nchannels:\n  - box\n" + text),
                  "any", "a channels: block in warn mode");
  expect_isolated(load("docs.el.global", std::string(kS1bMeta) +
                                             "channels:\n  - channel: app.quit\n"
                                             "    global: true\n" +
                                             text),
                  "any", "a global: true channel");
  // The load's channel lint does not read a widget's on_click; S1-Q6's rules did.
  expect_isolated(load("docs.el.slash", strict + "root:\n  - text: Clickable\n"
                                                 "    on_click: '(msg-send \"/x\" \"y\")'\n"),
                  "any", "a static / reference");
  register_action_intrinsics(
      app,
      [](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "el01-host-verb", [](std::span<const se::value_t>) {
          return se::value_t(std::monostate{});
        });
      },
      se::provider_affinity::host_only);
  AppRuntime &native = load("docs.el.native", strict + text);
  EXPECT_TRUE(native.runtime().has_function("el01-host-verb"));
  expect_isolated(native, "host", "a host_only native in its env");

  // Ineligible: each stays in group 0.
  expect_group_zero(load("docs.el.hole", hole("/shared.level")),
                    "no writable link: hole leaving its prefix");
  expect_group_zero(load("", strict + text), "a non-empty prefix");
  if (cvc::net::have_http_backend()) {
    op.emplace();
    const std::string sign_in = "root:\n  - button: Sign in\n    on: '(oidc-sign-in (dict "
                                "\"issuer\" \"" +
                                op->issuer() + "\" \"client_id\" \"" + op->client_id() +
                                "\" \"credential\" \"id\"))'\n";
    expect_group_zero(load("docs.el.oidc", strict + sign_in,
                           [&](AppRuntime &a) { EXPECT_EQ(a.enable_net(oidc_config(*op)), ""); }),
                      "no oidc use");
  } else {
    std::printf(
        "EL-1: libcvc built without an HTTP backend, so the oidc document is not checked\n");
  }
}

// FF-3, the init half (S1-Q2; td 4.9): the init lane has an inline host of its own as ictx.host, so
// a provider that registers its async functions on *ictx.host (HZ-13 registers on the app's host,
// and stays so) runs them inline on init's scheduler, charged to init's process. The script awaits
// a future twice and calls the function once: (21 21 6), as in HZ-13. The charge is read from
// init's own process with (budget-usage): its two calls, at least one step each. (A step cap that
// the charged calls exceed is not usable here: the init lane's cap, 10,000,000 steps, and its step
// rate, the 8000 default since a chrooted lane's scheduler has no watch root, are not tree
// settings, so going over the cap would take more than a second of kernel CPU.)
TEST(AriadneHazards, FF03_InitLaneRunsProviderCallsOnItsOwnHost) {
  namespace se = cvc::state_exec;
  cvc::app app;
  se::async_host *const app_host = &app.exec_async_host(); // built on this thread
  struct Seen {
    std::atomic<int> envs{0}, no_host{0}, app_host{0}, parking{0};
  };
  const auto seen = std::make_shared<Seen>();
  register_action_intrinsics(
      app,
      [seen, app_host](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        ++seen->envs;
        if (!ictx.host) {
          ++seen->no_host;
          return;
        }
        if (ictx.host == app_host)
          ++seen->app_host;
        if (ictx.host->parking_scheduler())
          ++seen->parking;
        se::register_async_fn(env, *ictx.host, "ff03-triple",
                              [](std::span<const se::value_t> args) -> se::async_kernel {
                                const std::int64_t n =
                                    args.empty() ? 0 : std::get<std::int64_t>(args[0].v);
                                return [n](se::async_call &) -> se::value_t {
                                  std::this_thread::sleep_for(std::chrono::milliseconds(20));
                                  return se::value_t(n * 3);
                                };
                              });
      },
      se::provider_affinity::any);
  std::vector<std::string> errs;
  const auto t0 = std::chrono::steady_clock::now();
  const bool ok = run_init(app, "doc", R"S((begin (set f (ff03-triple-async 7))
      (state-set "r" (str (list (await f) (await f) (ff03-triple 2))))
      (set u (budget-usage))
      (state-set "calls" (get-attr u "async_calls"))
      (state-set "steps" (get-attr u "async_steps"))))S",
                           &errs);
  std::printf("FF-3: the init script took %.3f s; init's process was charged %s calls, %s steps\n",
              seconds_since(t0), found_value(app, "doc.calls").c_str(),
              found_value(app, "doc.steps").c_str());
  EXPECT_TRUE(ok) << ::testing::PrintToString(errs);
  EXPECT_EQ(found_value(app, "doc.r"), "(21 21 6)");
  EXPECT_GE(seen->envs.load(), 1);
  EXPECT_EQ(seen->no_host.load(), 0) << "the init lane gave its providers no host";
  EXPECT_EQ(seen->app_host.load(), 0) << "the init lane's host is the app's";
  EXPECT_EQ(seen->parking.load(), 0) << "the init lane's host parks: it is not an inline host";
  EXPECT_EQ(found_value(app, "doc.calls"), "2") << "init's process was not charged its calls";
  EXPECT_GE(found_int(app, "doc.steps"), 2) << "each call is charged a step at least";
}

// ---- §5.20 rich text: runs: on a text: -----------------------------------------------------

namespace {

// One cell a byte (ASCII), so a width is a count of characters.
float rich_cells(const std::string &t, unsigned) { return static_cast<float>(t.size()); }
float rich_picture(const TextRun &) { return 2.0f; }

// The lines of a layout as text, "|" between pieces.
std::vector<std::string> rich_lines(const RichLayout &l) {
  std::vector<std::string> out;
  for (const RichLine &line : l.lines) {
    std::string s;
    for (std::size_t i = 0; i < line.pieces.size(); ++i)
      s += (i ? "|" : "") + line.pieces[i].text;
    out.push_back(s);
  }
  return out;
}

TextRun rich_run(std::string text, unsigned style = 0, int link = -1) {
  TextRun r;
  r.text = std::move(text);
  r.style = style;
  r.link = link;
  return r;
}

// Records what the core hands rich_text, and reports a link activated when told to.
struct RichMock : MockBackend {
  bool terminal = false;
  Capabilities capabilities() const override {
    Capabilities c = MockBackend::capabilities();
    c.rich_text = true;
    c.terminal = terminal;
    return c;
  }
  std::vector<std::vector<TextRun>> runs; // each rich_text this frame
  std::vector<RichTextOptions> opts;
  int click = -1; // the link the next rich_text reports activated
  RichTextEvent rich_text(const std::vector<TextRun> &r, const RichTextOptions &o) override {
    runs.push_back(r);
    opts.push_back(o);
    RichTextOptions &kept = opts.back();
    kept.rgb = nullptr; // the core's pointer is gone after the call
    rec("rich_text");
    RichTextEvent ev;
    ev.clicked = click;
    click = -1;
    return ev;
  }
  void clear() {
    runs.clear();
    opts.clear();
    log.clear();
  }
};

} // namespace

TEST(AriadneRichTextLayout, WrapsAtSpacesAndDropsTheSpaceItBreaksAt) {
  const std::vector<TextRun> runs{rich_run("the quick brown fox jumps")};
  const RichLayout l = layout_rich_text(runs, 10.0f, 0, rich_cells, rich_picture);
  EXPECT_EQ(rich_lines(l), (std::vector<std::string>{"the quick", "brown fox", "jumps"}));
  EXPECT_FALSE(l.cut);
  EXPECT_FLOAT_EQ(l.width, 9.0f);
  // No width: no wrap, one line.
  const RichLayout one = layout_rich_text(runs, 0.0f, 0, rich_cells, rich_picture);
  EXPECT_EQ(rich_lines(one), (std::vector<std::string>{"the quick brown fox jumps"}));
}

TEST(AriadneRichTextLayout, AWordAcrossRunsStaysTogetherAndPiecesKeepTheirRuns) {
  // "bold" glued to "ly" is one word: it moves to the next line whole.
  const std::vector<TextRun> runs{rich_run("a "), rich_run("bold", text_style::bold),
                                  rich_run("ly said")};
  const RichLayout l = layout_rich_text(runs, 6.0f, 0, rich_cells, rich_picture);
  EXPECT_EQ(rich_lines(l), (std::vector<std::string>{"a", "bold|ly", "said"}));
  ASSERT_EQ(l.lines[1].pieces.size(), 2u);
  EXPECT_EQ(l.lines[1].pieces[0].run, 1u);
  EXPECT_FLOAT_EQ(l.lines[1].pieces[1].x, 4.0f);
  EXPECT_EQ(l.lines[1].pieces[1].run, 2u);
}

TEST(AriadneRichTextLayout, ALongWordIsCutAndNewlinesBreakKeepingAnIndent) {
  const std::vector<TextRun> runs{rich_run("abcdefghij x\n  y")};
  const RichLayout l = layout_rich_text(runs, 4.0f, 0, rich_cells, rich_picture);
  EXPECT_EQ(rich_lines(l), (std::vector<std::string>{"abcd", "efgh", "ij x", "  y"}));
}

TEST(AriadneRichTextLayout, MaxLinesEndsTheLastLineInAnEllipsisThatFits) {
  const std::vector<TextRun> runs{rich_run("one two three four five six")};
  const RichLayout l = layout_rich_text(runs, 9.0f, 2, rich_cells, rich_picture, "~");
  EXPECT_TRUE(l.cut);
  ASSERT_EQ(l.lines.size(), 2u);
  EXPECT_EQ(rich_lines(l)[0], "one two");
  EXPECT_EQ(rich_lines(l)[1], "three|~"); // "three four" doesn't fit with it; the space goes too
  EXPECT_EQ(l.lines[1].pieces.back().run, RichPiece::kEllipsisRun);
  // A closing newline past max_lines is no cut.
  const RichLayout fits =
      layout_rich_text({rich_run("a\nb\n")}, 9.0f, 2, rich_cells, rich_picture, "~");
  EXPECT_FALSE(fits.cut);
  EXPECT_EQ(rich_lines(fits), (std::vector<std::string>{"a", "b"}));
}

TEST(AriadneRichTextLayout, APictureIsOnePieceAndTheStylesParse) {
  TextRun pic = rich_run(":party:");
  pic.image = "media:emoji";
  const RichLayout l = layout_rich_text({rich_run("hi "), pic, rich_run(" there")}, 0.0f, 0,
                                        rich_cells, rich_picture);
  ASSERT_EQ(l.lines.size(), 1u);
  ASSERT_EQ(l.lines[0].pieces.size(), 3u);
  EXPECT_TRUE(l.lines[0].pieces[1].image);
  EXPECT_FLOAT_EQ(l.lines[0].pieces[1].w, 2.0f);
  EXPECT_EQ(parse_text_style("bold italic"), text_style::bold | text_style::italic);
  EXPECT_EQ(parse_text_style("Code, BOLD"), text_style::code | text_style::bold);
  EXPECT_EQ(parse_text_style("plain"), 0u);
  EXPECT_EQ(parse_text_style("sparkly bold"), text_style::bold); // an unknown word is skipped
}

// ---- CV9 (docs/roadmap/ARIADNE_CANVAS.md 13.3): by grapheme cluster, whatever the bytes ----

namespace {
// A terminal's measure: cells by cluster, as the FTXUI backend's.
float term_cells(const std::string &t, unsigned) {
  int n = 0;
  for (std::size_t a = 0; a < t.size();) {
    const std::size_t b = cvc::text::next_grapheme(t, a);
    n += cvc::text::grapheme_width(t.substr(a, b - a));
    a = b;
  }
  return static_cast<float>(n);
}
const std::string kFamily = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D"
                            "\xF0\x9F\x91\xA7"; // man ZWJ woman ZWJ girl: one emoji
const std::string kAcute = "\xCC\x81";          // U+0301
} // namespace

TEST(AriadneRichTextLayout, AClusterIsMeasuredAndCutWhole) {
  // Three families, no space between: each two cells, so a line three cells wide holds one.
  const RichLayout l =
      layout_rich_text({rich_run(kFamily + kFamily + kFamily)}, 3.0f, 0, term_cells, rich_picture);
  EXPECT_EQ(rich_lines(l), (std::vector<std::string>{kFamily, kFamily, kFamily}));
  EXPECT_FLOAT_EQ(l.width, 2.0f);
  // An accented e is one cell, its accent never on a line without it.
  const std::string e = "e" + kAcute;
  const RichLayout acc = layout_rich_text({rich_run(e + e + e)}, 2.0f, 0, term_cells, rich_picture);
  EXPECT_EQ(rich_lines(acc), (std::vector<std::string>{e + e, e}));
  // max_lines' ellipsis takes whole clusters off too.
  const RichLayout cut = layout_rich_text({rich_run(kFamily + kFamily + " more")}, 4.0f, 1,
                                          term_cells, rich_picture, "~");
  EXPECT_EQ(rich_lines(cut), (std::vector<std::string>{kFamily + "|~"}));
}

TEST(AriadneRichTextLayout, AClusterSplitBetweenRunsStaysWithItsFirstRun) {
  // The accent in a bold run of its own, and an emoji sequence whose second half is italic: each
  // is one cluster, so it is measured once and drawn in the style its first character has.
  const std::string man_zwj = "\xF0\x9F\x91\xA8\xE2\x80\x8D", woman = "\xF0\x9F\x91\xA9";
  const RichLayout l =
      layout_rich_text({rich_run("cafe"), rich_run(kAcute + " ok", text_style::bold),
                        rich_run(" " + man_zwj), rich_run(woman + "!", text_style::italic)},
                       0.0f, 0, term_cells, rich_picture);
  ASSERT_EQ(l.lines.size(), 1u);
  const std::vector<RichPiece> &p = l.lines[0].pieces;
  ASSERT_EQ(p.size(), 4u);
  EXPECT_EQ(p[0].text, "cafe" + kAcute);
  EXPECT_EQ(p[0].run, 0u);
  EXPECT_FLOAT_EQ(p[0].w, 4.0f);
  EXPECT_EQ(p[1].text, " ok");
  EXPECT_EQ(p[2].text, " " + man_zwj + woman);
  EXPECT_FLOAT_EQ(p[2].w, 3.0f); // a space, then one emoji
  EXPECT_EQ(p[3].text, "!");
  EXPECT_EQ(p[3].run, 3u);
  EXPECT_FLOAT_EQ(l.width, 11.0f);
}

TEST(AriadneRichTextLayout, MalformedBytesAreReplacementCharactersAndALoneCrBreaks) {
  const std::string bad = "\xFF", replacement = "\xEF\xBF\xBD"; // U+FFFD
  const RichLayout l = layout_rich_text({rich_run("a" + bad + "b one\rtwo\r\nthree")}, 0.0f, 0,
                                        term_cells, rich_picture);
  EXPECT_EQ(rich_lines(l), (std::vector<std::string>{"a" + replacement + "b one", "two", "three"}));
}

TEST(AriadneRichTextLayout, ZeroWidthClustersBeforeAnEllipsisAreTakenOffInOnePass) {
  // 50,000 zero-width spaces after "abcde" fill no cell; the ellipsis has to take them all off,
  // then the e. Found one at a time from the piece's start, that was quadratic.
  std::string zw;
  for (int i = 0; i < 50000; ++i)
    zw += "\xE2\x80\x8B";
  const RichLayout l =
      layout_rich_text({rich_run("abcde" + zw + " more")}, 5.0f, 1, term_cells, rich_picture, "~");
  EXPECT_EQ(rich_lines(l), (std::vector<std::string>{"abcd|~"}));
  EXPECT_TRUE(l.cut);
}

TEST(AriadneRichText, LiteralRunsReachTheBackendStyledWithTheirLinks) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  Runtime rt(app, "ui");
  RichMock mb;
  rt.set_backend(&mb);
  LoadResult lr = load_string(app, R"yaml(
windows:
  - window: W
    children:
      - text: ""
        runs:
          - "Read "
          - {text: "the docs", href: "https://example.org/docs", tooltip: "Open the docs"}
          - {text: " now", style: "bold italic"}
          - {text: "f(x)", style: code}
          - {text: "Retry", on_click: (state-set "retried" "1")}
        max_lines: 3
        size: 400
        color: [1, 0, 0]
)yaml");
  ASSERT_TRUE(lr.ok) << lr.error;
  rt.set_root(std::move(lr.root));
  EXPECT_TRUE(rt.has("text.runs"));
  rt.render();
  ASSERT_EQ(mb.runs.size(), 1u);
  const std::vector<TextRun> &r = mb.runs[0];
  ASSERT_EQ(r.size(), 5u);
  EXPECT_EQ(r[0].text, "Read ");
  EXPECT_EQ(r[0].link, -1);
  EXPECT_EQ(r[1].link, 0);
  EXPECT_EQ(r[2].style, text_style::bold | text_style::italic);
  EXPECT_EQ(r[3].style, text_style::code);
  EXPECT_EQ(r[4].link, 1); // a run with on_click: is a link too
  const RichTextOptions &o = mb.opts[0];
  EXPECT_EQ(o.links, 2);
  EXPECT_EQ(o.max_lines, 3);
  EXPECT_FLOAT_EQ(o.max_width, 400.0f);
  EXPECT_TRUE(o.wrap);
  EXPECT_EQ(o.link_tips, (std::vector<std::string>{"Open the docs", ""}));
  // The run's own on_click runs when its link is activated.
  mb.click = 1;
  rt.render();
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("ui.retried").value(), "1");
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

TEST(AriadneRichText, RunsFromStateTakeOnLinkWithWhatTheLinkIs) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  Runtime rt(app, "ui");
  RichMock mb;
  rt.set_backend(&mb);
  LoadResult lr = load_string(app, R"yaml(
init: |
  (state-set-tree "post.runs"
    (list "hi "
          (dict "text" "@bob" "href" "/user/bob")
          " see "
          (dict "text" "#cats" "href" "/tag/cats" "style" "bold")))
windows:
  - window: W
    children:
      - text: ""
        runs: post.runs
        on_link: (begin (state-set "got.href" (get-attr event "href"))
                        (state-set "got.text" (get-attr event "text"))
                        (state-set "got.index" (get-attr event "index"))
                        (state-set "got.link" (get-attr event "link")))
)yaml");
  ASSERT_TRUE(lr.ok) << lr.error;
  ASSERT_TRUE(run_init(app, "ui", lr.init_script, nullptr));
  rt.set_root(std::move(lr.root));
  rt.render();
  ASSERT_FALSE(mb.runs.empty());
  const std::vector<TextRun> &r = mb.runs.back();
  ASSERT_EQ(r.size(), 4u);
  EXPECT_EQ(r[1].text, "@bob");
  EXPECT_EQ(r[1].link, 0);
  EXPECT_EQ(r[3].link, 1);
  EXPECT_EQ(r[3].style, text_style::bold);
  EXPECT_EQ(mb.opts.back().link_tips, (std::vector<std::string>{"/user/bob", "/tag/cats"}));
  mb.click = 1;
  rt.render();
  rt.drain();
  auto &st = cvc::state::instance(app);
  EXPECT_EQ(st("ui.got.href").value(), "/tag/cats");
  EXPECT_EQ(st("ui.got.text").value(), "#cats");
  EXPECT_EQ(st("ui.got.index").value(), "3");
  EXPECT_EQ(st("ui.got.link").value(), "1");
}

TEST(AriadneRichText, RunsAProgramComputesAreDataTheirOnClickNeverRuns) {
  cvc::app app;
  Runtime rt(app, "ui");
  RichMock mb;
  rt.set_backend(&mb);
  Widget t = text("");
  t.has_runs = true;
  t.runs_src = "(list \"plain \" (dict \"text\" \"go\" \"on_click\" \"(state-set \\\"pwned\\\" "
               "\\\"1\\\")\"))";
  rt.set_root(group({t}));
  rt.render();
  ASSERT_EQ(mb.runs.size(), 1u);
  ASSERT_EQ(mb.runs[0].size(), 2u);
  EXPECT_EQ(mb.runs[0][1].link, -1); // no href: not a link, whatever on_click it carries
  EXPECT_EQ(mb.opts[0].links, 0);
  mb.click = 0;
  rt.render();
  rt.drain();
  EXPECT_NE(cvc::state::instance(app)("ui.pwned").value(), "1");
}

TEST(AriadneRichText, ALinkClickIsNotTheTextsNorTheCardsAroundIt) {
  cvc::app app;
  Runtime rt(app, "ui");
  RichMock mb;
  rt.set_backend(&mb);
  Widget t = text("");
  t.has_runs = true;
  TextRunSpec plain{"see "};
  TextRunSpec link{"this", "", "/post/7"};
  t.runs = {plain, link};
  t.on_link = "(state-set \"opened\" (get-attr event \"href\"))";
  t.on_click = "(state-set \"text_clicked\" \"1\")";
  Widget card = group({t});
  card.on_click = "(state-set \"card_clicked\" \"1\")";
  rt.set_root(group({card}));
  mb.item_clicked_flag = true; // the backend would report the paragraph, and the card, clicked
  mb.click = 0;
  rt.render();
  rt.drain();
  auto &st = cvc::state::instance(app);
  EXPECT_EQ(st("ui.opened").value(), "/post/7");
  EXPECT_NE(st("ui.text_clicked").value(), "1");
  EXPECT_NE(st("ui.card_clicked").value(), "1");
  // A click on the paragraph away from its links is the text's own, then nothing else's.
  rt.render();
  rt.drain();
  EXPECT_EQ(st("ui.text_clicked").value(), "1");
}

TEST(AriadneRichText, ARepeatedRowsRunsAndHandlersSeeItsIndex) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  Runtime rt(app, "ui");
  RichMock mb;
  rt.set_backend(&mb);
  LoadResult lr = load_string(app, R"yaml(
init: |
  (state-set-tree "feed.items"
    (list (dict "runs" (list (dict "text" "first" "href" "a")))
          (dict "runs" (list (dict "text" "second" "href" "b")))))
windows:
  - window: W
    children:
      - type: group
        repeat: (state-get "feed.items")
        children:
          - text: ""
            runs: feed.items.{i}.runs
            on_link: (state-set "opened" (str-concat "{i}:" (get-attr event "href")))
)yaml");
  ASSERT_TRUE(lr.ok) << lr.error;
  ASSERT_TRUE(run_init(app, "ui", lr.init_script, nullptr));
  rt.set_root(std::move(lr.root));
  rt.render();
  ASSERT_EQ(mb.runs.size(), 2u);
  EXPECT_EQ(mb.runs[1][0].text, "second");
  // The second row's link activated: its own on_link runs, with its {i}.
  struct OnSecond : RichMock {
    int n = 0;
    RichTextEvent rich_text(const std::vector<TextRun> &r, const RichTextOptions &o) override {
      RichMock::rich_text(r, o);
      RichTextEvent ev;
      ev.clicked = n++ == 1 ? 0 : -1;
      return ev;
    }
  } second;
  rt.set_backend(&second);
  rt.render();
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app)("ui.opened").value(), "1:b");
}

TEST(AriadneRichText, EmojiInARunAndTheLabelBeforeIt) {
  cvc::app app;
  Runtime rt(app, "ui");
  RichMock mb;
  mb.terminal = true; // no pictures in a line: a picture's :name: stays text
  rt.set_backend(&mb);
  auto &st = cvc::state::instance(app);
  st("ui.emo.100").value(std::string("\xF0\x9F\x92\xAF"));
  st("ui.emo.party").value(std::string("https://media.example/party.gif"));
  Widget t = text("Note");
  t.has_runs = true;
  t.emoji = "emo";
  TextRunSpec a{"so :100: and :party:", "bold"};
  t.runs = {a};
  rt.set_root(group({t}));
  rt.render();
  ASSERT_EQ(mb.runs.size(), 1u);
  std::string all;
  for (const TextRun &r : mb.runs[0]) {
    all += r.text;
    if (r.text != "Note: ")
      EXPECT_EQ(r.style, text_style::bold);
  }
  EXPECT_EQ(mb.runs[0][0].text, "Note: ");
  EXPECT_EQ(all, "Note: so \xF0\x9F\x92\xAF and :party:");
}

TEST(AriadneRichText, ABackendWithoutItDrawsTheTextOnALine) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb; // the Backend default: the runs' text on one line
  rt.set_backend(&mb);
  Widget t = text("");
  t.has_runs = true;
  t.runs = {TextRunSpec{"a "}, TextRunSpec{"link", "", "/x"}};
  rt.set_root(group({t}));
  EXPECT_FALSE(rt.has("text.runs"));
  rt.render();
  EXPECT_TRUE(mb.saw("text_line:a link"));
}

TEST(AriadneRichText, AnEmptyListInStateIsNoRuns) {
  cvc::app app;
  Runtime rt(app, "ui");
  RichMock mb;
  rt.set_backend(&mb);
  // As state-set-tree writes (list): the list's node holds its count, "0", and no elements.
  cvc::state::instance(app)("ui.post.runs").value(std::string("0"));
  Widget t = text("");
  t.has_runs = true;
  t.runs_src = "post.runs";
  rt.set_root(group({t}));
  rt.render();
  ASSERT_EQ(mb.runs.size(), 1u);
  EXPECT_TRUE(mb.runs[0].empty()) << "not a run of text \"0\"";
}

// The Processes window (components/dev/processes.ari, docs/roadmap/ARIADNE_SHELL.md 4.10): its
// step, called from on_tick:, lists the document's processes by application (the document's own by
// its meta.name, a loaded document's by its name in ariadne.apps), and a row's Kill kills that
// row's process, here the loaded document's sleeping action, and leaves the rest running.
TEST(AriadneComponents, ProcessesListsByApplicationAndKillsARow) {
  namespace se = cvc::state_exec;
  struct KillBackend : TrayBackend {
    int kill_row = -1; // the row whose Kill reports a click, counted in the frame's Kill buttons
    int kills = 0;
    void begin_frame() override {
      TrayBackend::begin_frame();
      kills = 0;
    }
    bool button(const char *l) override {
      MockBackend::button(l);
      return std::string(l) == "Kill" && kills++ == kill_row;
    }
  };
  namespace fs = std::filesystem;
  const fs::path file = fs::path(__FILE__).parent_path().parent_path() / "ariadne" / "components" /
                        "dev" / "processes.ari";
  if (!fs::exists(file))
    GTEST_SKIP() << "component sources not found at " << file.string();
  cvc::app app;
  Runtime rt(app, "ui.demo");
  KillBackend be;
  rt.set_backend(&be);
  LoadResult r =
      load_string(app, "meta: { name: Shell, min_libcvc: \"0.0.0\" }\nimport: " + file.string() +
                           "\nwindows:\n  - include: processes\n    args: { rows: procs }\n");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.root.app_name, "Shell") << "the loader names the root by its meta.name";
  // A loaded document beside it, whose Remesh sleeps.
  Widget frag = group({menubar({menu("Mesh", {menu_action("Remesh", R"S((begin
                                    (state-set "remeshed" "started") (sleep 600)
                                    (state-set "remeshed" "done")))S")})}),
                       window_with_id("FE", "fe", true)});
  Widget m = group({frag});
  m.scope = "includes.fe_lab";
  m.app_name = "FE Lab";
  r.root.children.push_back(std::move(m));
  cvc::state::instance(app)("ui.demo.procs.every").value("0"); // a poll every tick
  rt.set_tick_program("(processes-step \"procs\")");
  rt.set_root(std::move(r.root));
  be.pick = "Remesh";
  rt.render();
  rt.drain();
  be.pick.clear();
  const auto field = [&](int row, const char *name) {
    return sval(app, ("ui.demo.procs." + std::to_string(row) + "." + name).c_str());
  };
  // The first row of application `name` that waits on `waits` ("" for any), or -1.
  const auto row_of = [&](const std::string &name, const char *waits) {
    const std::string n = sval(app, "ui.demo.procs.count");
    for (int i = 0; i < (n.empty() ? 0 : std::stoi(n)); ++i)
      if (field(i, "app") == name && (!*waits || field(i, "waits") == waits))
        return i;
    return -1;
  };
  ASSERT_TRUE(pump_until(rt, [&] { return row_of("FE Lab", "sleep") >= 0; }))
      << "count " << sval(app, "ui.demo.procs.count") << ", row 0: " << field(0, "app");
  EXPECT_TRUE(rt.take_reactive_warnings().empty()) << "no rows yet is no warning";
  ASSERT_GE(row_of("Shell", ""), 0) << "the document's own on_tick, by its meta.name";
  const int row = row_of("FE Lab", "sleep");
  EXPECT_EQ(field(row, "scope"), "includes.fe_lab");
  EXPECT_EQ(field(row, "status"), "waiting");
  // SDK-9: an action is named "action" and the start of its program, one line.
  EXPECT_EQ(field(row, "name").rfind("action (begin (state-set \"remeshed\"", 0), 0u)
      << field(row, "name");
  EXPECT_EQ(field(row_of("Shell", ""), "name"), "on_tick");
  const int pid = std::stoi(field(row, "pid"));
  const int ticker = std::stoi(field(row_of("Shell", ""), "pid"));
  be.kill_row = row; // its Kill
  rt.render();
  rt.drain();
  be.kill_row = -1;
  se::async_scheduler &sched = app.exec_scheduler();
  ASSERT_TRUE(pump_until(rt, [&] {
    const std::optional<se::process_info> info = sched.get_process_info(pid);
    return !info || info->status == se::process_status::killed;
  }));
  EXPECT_EQ(sval(app, "ui.demo.includes.fe_lab.remeshed"), "started") << "killed in its sleep";
  EXPECT_TRUE(pump_until(rt, [&] { return row_of("FE Lab", "") < 0; })) << "its row went";
  const std::optional<se::process_info> still = sched.get_process_info(ticker);
  ASSERT_TRUE(still.has_value());
  EXPECT_FALSE(se::is_finished(still->status)) << "the document's on_tick still runs";
}

// The Processes window's rows are one type: table: eight columns, all but Kill (a button a row)
// sorting by a key of the rows', filling its window, its rows selected by pid, Kill on its menu
// too. A click on a header writes the sort to ROWS.sort, and the next step writes the rows in that
// order. Where the window has room for fewer rows than there are (tree.<id>_table.fit), the table
// draws those, and the line under it counts the rest.
TEST(AriadneComponents, ProcessesIsATableSortedByItsHeadersShowingTheRowsThatFit) {
  namespace fs = std::filesystem;
  const fs::path file = fs::path(__FILE__).parent_path().parent_path() / "ariadne" / "components" /
                        "dev" / "processes.ari";
  if (!fs::exists(file))
    GTEST_SKIP() << "component sources not found at " << file.string();
  cvc::app app;
  Runtime rt(app, "ui.demo");
  MockBackend be;
  rt.set_backend(&be);
  LoadResult r =
      load_string(app, "meta: { name: Shell, min_libcvc: \"0.0.0\" }\nimport: " + file.string() +
                           "\nwindows:\n  - include: processes\n    args: { rows: procs }\n");
  ASSERT_TRUE(r.ok) << r.error;
  std::function<const Widget *(const Widget &)> find_id = [&](const Widget &w) -> const Widget * {
    if (w.id == "processes_table")
      return &w;
    for (const Widget &c : w.children)
      if (const Widget *f = find_id(c))
        return f;
    return nullptr;
  };
  const Widget *t = find_id(r.root);
  ASSERT_NE(t, nullptr);
  EXPECT_EQ(t->kind, Kind::Table);
  ASSERT_TRUE(t->table);
  std::vector<std::string> labels, sorts;
  for (const TableColumn &c : t->table->columns) {
    labels.push_back(c.label);
    sorts.push_back(c.sort);
  }
  EXPECT_EQ(labels, (std::vector<std::string>{"application", "pid", "name", "status", "cpu",
                                              "steps", "waits on", "memory", ""}));
  EXPECT_EQ(sorts, (std::vector<std::string>{"app", "pid", "name", "status", "cpu", "steps",
                                             "waits", "memory", ""}));
  EXPECT_TRUE(t->layout.fill);
  EXPECT_EQ(t->bind, "procs.sort");
  EXPECT_EQ(t->table->select.mode, SelectMode::Single);
  EXPECT_EQ(t->table->select.selection, "procs.selected");
  EXPECT_EQ(t->table->row_key, "procs.{i}.pid");
  ASSERT_EQ(t->children.size(), 9u);
  EXPECT_EQ(t->children[8].kind, Kind::Button);
  EXPECT_EQ(t->children[8].label, "Kill");
  ASSERT_EQ(t->context_items.size(), 1u);
  EXPECT_EQ(t->context_items[0].label, "Kill");

  cvc::state::instance(app)("ui.demo.procs.every").value("0"); // a poll every tick
  rt.set_tick_program("(processes-step \"procs\")");
  rt.set_root(std::move(r.root));
  for (int i = 0; i < 4; ++i) // four sleeping actions beside the tick
    rt.run_program("(sleep 60)", [](const std::string &) {});
  const auto count = [&] {
    const std::string n = sval(app, "ui.demo.procs.count");
    return n.empty() ? 0 : std::stoi(n);
  };
  const auto pids = [&] {
    std::vector<int> v;
    for (int i = 0; i < count(); ++i)
      v.push_back(std::stoi(sval(app, ("ui.demo.procs." + std::to_string(i) + ".pid").c_str())));
    return v;
  };
  ASSERT_TRUE(pump_until(rt, [&] { return count() >= 5; })) << "count " << count();
  EXPECT_TRUE(be.saw("table_header:pid:0:s")) << "pid sorts, unsorted yet";
  EXPECT_TRUE(be.saw("table_header::0")) << "Kill's column does not sort";

  be.click_header = "pid";
  rt.render();
  be.click_header.clear();
  EXPECT_EQ(sval(app, "ui.demo.procs.sort"), "pid");
  EXPECT_TRUE(pump_until(rt, [&] {
    const std::vector<int> v = pids();
    return v.size() >= 5 && std::is_sorted(v.begin(), v.end());
  }));
  be.click_header = "pid";
  rt.render();
  be.click_header.clear();
  EXPECT_EQ(sval(app, "ui.demo.procs.sort"), "-pid") << "the same header again: descending";
  EXPECT_TRUE(pump_until(rt, [&] {
    const std::vector<int> v = pids();
    return v.size() >= 5 && std::is_sorted(v.rbegin(), v.rend());
  }));

  // Room for two rows: the table draws two, and the line under it says how many more there are.
  be.grid_fit_rows_ret = 2;
  rt.render();
  EXPECT_EQ(sval(app, "ui.demo.tree.processes_table.fit"), "2");
  be.log.clear();
  rt.render();
  const int total = std::stoi(sval(app, "ui.demo.procs.total"));
  EXPECT_EQ(be.times("button:Kill"), 2) << "a Kill a row, for the two rows that fit";
  EXPECT_TRUE(be.saw("text_value:=and " + std::to_string(total - 2) + " more"))
      << "total " << total;
  // A window that fits its content (0): every row written.
  be.grid_fit_rows_ret = 0;
  rt.render();
  be.log.clear();
  rt.render();
  EXPECT_EQ(be.times("button:Kill"), count());
  EXPECT_FALSE(be.saw_prefix("text_value:=and ")) << "none past the rows written";
}

namespace {
// The source tree's ariadne directory (components/, worlds/), for cvc:// in a component test.
std::filesystem::path ariadne_source_dir() {
  return std::filesystem::path(__FILE__).parent_path().parent_path() / "ariadne";
}

// Run `program` in rt's document as an action, and pump until it ends: "" when it finished.
std::string run_to_end(Runtime &rt, const std::string &program) {
  std::string how = "not run";
  rt.run_program(program, [&](const std::string &h) { how = h; });
  pump_until(rt, [&] { return how != "not run"; });
  return how;
}

// The value of the row of `field` in the state inspector `insp`'s table (under `root`).
std::string inspector_row(cvc::app &app, const std::string &insp, const std::string &field) {
  const std::string n = sval(app, (insp + ".props.count").c_str());
  for (int i = 0; i < (n.empty() ? 0 : std::stoi(n)); ++i) {
    const std::string row = insp + ".props." + std::to_string(i) + ".";
    if (sval(app, (row + "field").c_str()) == field)
      return sval(app, (row + "value").c_str());
  }
  return "<no row " + field + ">";
}
} // namespace

// The state inspector (components/dev/state_inspector.ari; VOLROVER-TEXMOL-APPS-ROADMAP.md §7.3,
// SDK-8): a node shown is its (state-info) record's rows; Set writes the edit line back as the
// node's own type, refuses text that is not one and a read-only node, and keeps the type; the step
// follows a change made elsewhere; Find lists nodes by path; a node that goes clears it. A second
// app's inspector is its own.
TEST(AriadneComponents, StateInspectorShowsANodeAndWritesItBackTyped) {
  namespace fs = std::filesystem;
  const fs::path ariadne = ariadne_source_dir();
  if (!fs::exists(ariadne / "components" / "dev" / "state_inspector.ari"))
    GTEST_SKIP() << "component sources not found under " << ariadne.string();
  const std::string doc = "meta: { min_libcvc: \"0.0.0\" }\n"
                          "import: cvc://components/dev/state_inspector.ari\n"
                          "windows:\n  - include: state_inspector\n    args: { id: insp }\n";
  cvc::app app, other;
  register_cvc_uri_handler(app, {ariadne.string()});
  register_cvc_uri_handler(other, {ariadne.string()});
  Runtime rt(app, "ui.doc"), rt2(other, "ui.doc");
  MockBackend be, be2;
  rt.set_backend(&be);
  rt2.set_backend(&be2);
  LoadResult r = load_string(app, doc);
  ASSERT_TRUE(r.ok) << r.error;
  LoadResult r2 = load_string(other, doc);
  ASSERT_TRUE(r2.ok) << r2.error;
  cvc::state &st = cvc::state::instance(app);
  st("ui.doc.rig.gain").value(3); // an int, as a native writes it
  st("ui.doc.rig.gain").comment("the gain");
  st("ui.doc.rig.gain").property("max", "10");
  st("ui.doc.rig.name").value(std::string("left"));
  cvc::state::instance(other)("ui.doc.rig.gain").value(3);
  st("ui.doc.insp.every").value("0"); // follow every tick
  rt.set_tick_program("(state-inspector-step \"insp\")");
  rt.set_root(std::move(r.root));
  rt2.set_root(std::move(r2.root));
  rt.render();
  rt.drain();
  rt2.render();
  rt2.drain();
  // The tree at "." names a node "..rig.gain" in its events (its bind, then the key).
  ASSERT_EQ(run_to_end(rt, "(state-inspector-show \"insp\" \"..rig.gain\")"), "");
  EXPECT_EQ(sval(app, "ui.doc.insp.path"), "rig.gain");
  EXPECT_EQ(inspector_row(app, "ui.doc.insp", "path"), "rig.gain");
  EXPECT_EQ(inspector_row(app, "ui.doc.insp", "value"), "3");
  EXPECT_EQ(inspector_row(app, "ui.doc.insp", "type"), "int");
  EXPECT_EQ(inspector_row(app, "ui.doc.insp", "comment"), "the gain");
  EXPECT_EQ(inspector_row(app, "ui.doc.insp", "property max"), "10");
  EXPECT_EQ(inspector_row(app, "ui.doc.insp", "read-only"), "no");
  EXPECT_EQ(inspector_row(app, "ui.doc.insp", "children"), "0");
  EXPECT_EQ(sval(app, "ui.doc.insp.draft"), "3") << "the value in the edit line";
  // Set: text is refused for an int, with the reason; an integer is taken, and the type stays.
  st("ui.doc.insp.draft").value(std::string("lots"));
  ASSERT_EQ(run_to_end(rt, "(state-set \"r\" (state-inspector-apply \"insp\"))"), "");
  EXPECT_EQ(sval(app, "ui.doc.r"), "false") << "#f, the bool false";
  EXPECT_NE(sval(app, "ui.doc.insp.error").find("not an integer"), std::string::npos)
      << sval(app, "ui.doc.insp.error");
  EXPECT_EQ(st("ui.doc.rig.gain").value(), "3");
  st("ui.doc.insp.draft").value(std::string("7"));
  ASSERT_EQ(run_to_end(rt, "(state-set \"r\" (state-inspector-apply \"insp\"))"), "");
  EXPECT_EQ(sval(app, "ui.doc.r"), "true");
  EXPECT_EQ(st("ui.doc.rig.gain").value(), "7");
  EXPECT_EQ(st("ui.doc.rig.gain").valueTypeName(), "int") << "Set keeps the node's type";
  EXPECT_EQ(sval(app, "ui.doc.insp.error"), "");
  // The step follows a change made elsewhere, and so does an edit line nobody edited.
  st("ui.doc.rig.gain").value(9);
  EXPECT_TRUE(pump_until(rt, [&] { return inspector_row(app, "ui.doc.insp", "value") == "9"; }));
  EXPECT_EQ(sval(app, "ui.doc.insp.draft"), "9");
  // A read-only node can't be set.
  st("ui.doc.rig.gain").readOnly(true);
  EXPECT_TRUE(pump_until(rt, [&] { return sval(app, "ui.doc.insp.read_only") == "1"; }));
  st("ui.doc.insp.draft").value(std::string("8"));
  ASSERT_EQ(run_to_end(rt, "(state-inspector-apply \"insp\")"), "");
  EXPECT_NE(sval(app, "ui.doc.insp.error").find("read-only"), std::string::npos)
      << sval(app, "ui.doc.insp.error");
  EXPECT_EQ(st("ui.doc.rig.gain").value(), "9");
  // Find: the nodes whose path holds the text, any case, not the inspector's own.
  st("ui.doc.insp.find").value(std::string("IG.NA"));
  ASSERT_EQ(run_to_end(rt, "(state-inspector-find \"insp\" \".\")"), "");
  EXPECT_EQ(sval(app, "ui.doc.insp.found.count"), "1");
  EXPECT_EQ(sval(app, "ui.doc.insp.found.0.path"), "rig.name");
  // A node that goes clears the inspector at the next step.
  ASSERT_EQ(run_to_end(rt, "(state-inspector-show \"insp\" \"rig.name\")"), "");
  // A step that read the old path before the show may write its rows once more: the next shows it.
  EXPECT_TRUE(pump_until(rt, [&] { return inspector_row(app, "ui.doc.insp", "value") == "left"; }));
  ASSERT_EQ(run_to_end(rt, "(state-delete \"rig.name\")"), "");
  EXPECT_TRUE(pump_until(rt, [&] { return sval(app, "ui.doc.insp.path").empty(); }));
  EXPECT_EQ(sval(app, "ui.doc.insp.props.count"), "0");
  // The other app's inspector and state are its own.
  EXPECT_EQ(cvc::state::instance(other)("ui.doc.rig.gain").value(), "3");
  EXPECT_EQ(sval(other, "ui.doc.insp.path"), "");
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// The exec console (components/dev/exec_console.ari; §7.3, SDK-9): each entry runs as a process
// named "console N", which on_tick starts (so it has on_tick's bounds, not the Run action's), and
// comes back as its value, its exception or a parse error; a long one runs past an action's 5000
// steps and is in the process table (with the document's own on_tick, named since SDK-9), where
// it has a share of the scheduler's time (its cpu), a click on the cpu header twice puts it first,
// and Kill ends it and the console says so. Pause and resume act on the selected row.
TEST(AriadneComponents, ExecConsoleRunsEachEntryAsAProcess) {
  namespace se = cvc::state_exec;
  namespace fs = std::filesystem;
  const fs::path ariadne = ariadne_source_dir();
  if (!fs::exists(ariadne / "components" / "dev" / "exec_console.ari"))
    GTEST_SKIP() << "component sources not found under " << ariadne.string();
  cvc::app app;
  register_cvc_uri_handler(app, {ariadne.string()});
  Runtime rt(app, "ui.doc");
  MockBackend be;
  rt.set_backend(&be);
  LoadResult r = load_string(app, "meta: { name: Lab, min_libcvc: \"0.0.0\" }\n"
                                  "import: cvc://components/dev/exec_console.ari\n"
                                  "windows:\n  - include: exec_console\n    args: { id: con }\n");
  ASSERT_TRUE(r.ok) << r.error;
  // Its process table sorts by its headers (processes-step reads con.procs.sort) and has a cpu
  // column.
  std::function<const Widget *(const Widget &)> find_id = [&](const Widget &w) -> const Widget * {
    if (w.id == "con_procs")
      return &w;
    for (const Widget &c : w.children)
      if (const Widget *f = find_id(c))
        return f;
    return nullptr;
  };
  const Widget *table = find_id(r.root);
  ASSERT_NE(table, nullptr);
  ASSERT_TRUE(table->table);
  EXPECT_EQ(table->bind, "con.procs.sort");
  std::vector<std::string> labels, sorts;
  for (const TableColumn &c : table->table->columns) {
    labels.push_back(c.label);
    sorts.push_back(c.sort);
  }
  EXPECT_EQ(labels, (std::vector<std::string>{"pid", "application", "name", "status", "cpu",
                                              "steps", "waits on", "memory"}));
  EXPECT_EQ(sorts, (std::vector<std::string>{"pid", "app", "name", "status", "cpu", "steps",
                                             "waits", "memory"}));
  cvc::state::instance(app)("ui.doc.con.procs.every").value("0"); // a poll every tick
  rt.set_tick_program("(exec-console-step \"con\")");
  rt.set_root(std::move(r.root));
  rt.render();
  rt.drain();
  const auto log = [&] { return sval(app, "ui.doc.con.log"); };
  const auto logged = [&](const std::string &text) {
    return pump_until(rt, [&] { return log().find(text) != std::string::npos; });
  };
  // A value, printed. The run gives the entry's number; on_tick starts it.
  ASSERT_EQ(run_to_end(rt, "(state-set \"first\" (str (exec-console-run \"con\" \"(+ 1 2)\")))"),
            "");
  EXPECT_EQ(sval(app, "ui.doc.first"), "1");
  EXPECT_TRUE(logged("[1] = 3")) << log();
  EXPECT_NE(log().find("[1] > (+ 1 2)"), std::string::npos) << log();
  // A string comes back printed, a comment at the end of an entry ends there, and the entry runs
  // in the document's state.
  ASSERT_EQ(run_to_end(rt, "(exec-console-run \"con\" \"(state-set \\\"x\\\" \\\"hi\\\")\n"
                           "(state-get \\\"x\\\") ; the value\")"),
            "");
  EXPECT_TRUE(logged("[2] = \"hi\"")) << log();
  EXPECT_EQ(sval(app, "ui.doc.x"), "hi");
  // An exception, by its class and message; a syntax error at once.
  ASSERT_EQ(run_to_end(rt, "(exec-console-run \"con\" \"(int \\\"abc\\\")\")"), "");
  EXPECT_TRUE(logged("[3] ! ValueError: ")) << log();
  ASSERT_EQ(run_to_end(rt, "(exec-console-run \"con\" \"(+ 1\")"), "");
  EXPECT_TRUE(logged("[4] ! ParseError")) << log();
  // A long entry is in the table as "console 5", beside the document's on_tick. It is busy, not
  // asleep: only a ready or running process pauses.
  ASSERT_EQ(run_to_end(rt, "(exec-console-run \"con\" \"(while t (set i 1))\")"), "");
  const auto row_named = [&](const std::string &name) {
    const std::string n = sval(app, "ui.doc.con.procs.count");
    for (int i = 0; i < (n.empty() ? 0 : std::stoi(n)); ++i)
      if (sval(app, ("ui.doc.con.procs." + std::to_string(i) + ".name").c_str()) == name)
        return i;
    return -1;
  };
  ASSERT_TRUE(pump_until(rt, [&] { return row_named("console 5") >= 0; }))
      << "rows: " << sval(app, "ui.doc.con.procs.count");
  EXPECT_GE(row_named("on_tick"), 0) << "the document's on_tick is named (SDK-9)";
  const int row = row_named("console 5");
  const std::string pid = sval(app, ("ui.doc.con.procs." + std::to_string(row) + ".pid").c_str());
  EXPECT_EQ(sval(app, ("ui.doc.con.procs." + std::to_string(row) + ".app").c_str()), "Lab");
  // Busy, it runs whenever the scheduler gets to it: its cpu, its share of the time since the last
  // poll, is well above nothing.
  const auto cpu_text = [&](int i) {
    return sval(app, ("ui.doc.con.procs." + std::to_string(i) + ".cpu").c_str());
  };
  const auto cpu_of = [&](int i) {
    const std::string c = cpu_text(i);
    return c.empty() || c.back() != '%' ? -1.0 : std::stod(c.substr(0, c.size() - 1));
  };
  EXPECT_TRUE(pump_until(rt,
                         [&] {
                           const int i = row_named("console 5");
                           return i >= 0 && cpu_of(i) > 1.0;
                         }))
      << "cpu " << cpu_text(row_named("console 5"));
  // The cpu header clicked twice: by cpu, ascending, then descending. Each poll writes its rows in
  // that order. Which row is first depends on the machine: on_tick polls at every tick, and where a
  // poll takes more than half of a frame's pump (a sanitizer build) it is busier than the entry.
  const auto by_cpu = [&](bool ascending) {
    const std::string n = sval(app, "ui.doc.con.procs.count");
    for (int i = 1; i < (n.empty() ? 0 : std::stoi(n)); ++i)
      if (ascending ? cpu_of(i - 1) > cpu_of(i) : cpu_of(i - 1) < cpu_of(i))
        return false;
    const int tick = row_named("on_tick"), entry = row_named("console 5");
    return tick >= 0 && entry >= 0 && cpu_of(tick) != cpu_of(entry);
  };
  for (const char *want : {"cpu", "-cpu"}) {
    be.click_header = "cpu";
    rt.render();
    be.click_header.clear();
    EXPECT_EQ(sval(app, "ui.doc.con.procs.sort"), want);
    EXPECT_TRUE(pump_until(
        rt, [&] { return by_cpu(*want != '-'); }, 20000))
        << want << ": first row " << sval(app, "ui.doc.con.procs.0.name") << " at " << cpu_text(0)
        << ", console 5 at " << cpu_text(row_named("console 5"));
  }
  cvc::state::instance(app)("ui.doc.con.procs.sort").value("");
  // Pause and resume the selected row; then Kill it.
  cvc::state::instance(app)("ui.doc.con.proc").value(pid);
  se::async_scheduler &sched = app.exec_scheduler();
  // on_tick spawned it, so it has on_tick's bounds, with no total: it runs on past the 5000 steps
  // an action's child would be killed at (a spawned child has its parent's caps).
  EXPECT_TRUE(pump_until(rt, [&] {
    const std::optional<se::process_info> i = sched.get_process_info(std::stoi(pid));
    return i && i->step_count > 20000;
  }));
  EXPECT_FALSE(se::is_finished(sched.get_process_info(std::stoi(pid))->status));
  ASSERT_EQ(run_to_end(rt, "(exec-console-signal \"con\" \"pause\")"), "");
  EXPECT_TRUE(pump_until(rt, [&] {
    const std::optional<se::process_info> i = sched.get_process_info(std::stoi(pid));
    return i && i->status == se::process_status::paused;
  }));
  ASSERT_EQ(run_to_end(rt, "(exec-console-signal \"con\" \"resume\")"), "");
  EXPECT_TRUE(pump_until(rt, [&] {
    const std::optional<se::process_info> i = sched.get_process_info(std::stoi(pid));
    return i && i->status != se::process_status::paused;
  }));
  ASSERT_EQ(run_to_end(rt, "(exec-console-signal \"con\" \"kill\")"), "");
  EXPECT_TRUE(logged("[5] killed")) << log();
  // A sleeping entry refuses a pause, and the console says so; Kill still ends it.
  ASSERT_EQ(run_to_end(rt, "(exec-console-run \"con\" \"(sleep 600)\")"), "");
  ASSERT_TRUE(pump_until(rt, [&] { return row_named("console 6") >= 0; }));
  cvc::state::instance(app)("ui.doc.con.proc")
      .value(sval(app,
                  ("ui.doc.con.procs." + std::to_string(row_named("console 6")) + ".pid").c_str()));
  ASSERT_EQ(run_to_end(rt, "(exec-console-signal \"con\" \"pause\")"), "");
  EXPECT_NE(log().find(": refused)"), std::string::npos) << log();
  ASSERT_EQ(run_to_end(rt, "(exec-console-signal \"con\" \"kill\")"), "");
  EXPECT_TRUE(logged("[6] killed")) << log();
  EXPECT_TRUE(pump_until(rt, [&] {
    return row_named("console 5") < 0 && row_named("console 6") < 0;
  })) << "their rows went";
  EXPECT_EQ(sval(app, "ui.doc.con.pending"), "");
  // Clear empties the scrollback.
  ASSERT_EQ(run_to_end(rt, "(exec-console-clear \"con\")"), "");
  EXPECT_EQ(log(), "");
}

// The exec console's dialect box: "sexp" at first, and a pick of "clew" reads the next entries as
// clew's lines and indented blocks (docs/CLEW.md). Each entry keeps the dialect it was read in, a
// clew syntax error is reported at once, and "sexp" again reads s-expressions.
TEST(AriadneComponents, ExecConsoleReadsEntriesInItsDialect) {
  namespace fs = std::filesystem;
  const fs::path ariadne = ariadne_source_dir();
  if (!fs::exists(ariadne / "components" / "dev" / "exec_console.ari"))
    GTEST_SKIP() << "component sources not found under " << ariadne.string();
  cvc::app app;
  register_cvc_uri_handler(app, {ariadne.string()});
  Runtime rt(app, "ui.doc");
  MockBackend be;
  rt.set_backend(&be);
  LoadResult r = load_string(app, "meta: { name: Lab, min_libcvc: \"0.0.0\" }\n"
                                  "import: cvc://components/dev/exec_console.ari\n"
                                  "windows:\n  - include: exec_console\n    args: { id: con }\n");
  ASSERT_TRUE(r.ok) << r.error;
  rt.set_tick_program("(exec-console-step \"con\")");
  rt.set_root(std::move(r.root));
  rt.render();
  rt.drain();
  EXPECT_NE(std::find(be.log.begin(), be.log.end(), "combo:dialect=0"), be.log.end())
      << "the dialect box shows sexp";
  const auto log = [&] { return sval(app, "ui.doc.con.log"); };
  const auto logged = [&](const std::string &text) {
    return pump_until(rt, [&] { return log().find(text) != std::string::npos; });
  };
  // s-expressions at first.
  ASSERT_EQ(run_to_end(rt, "(exec-console-run \"con\" \"(+ 1 2)\")"), "");
  EXPECT_TRUE(logged("[1] = 3")) << log();
  EXPECT_EQ(sval(app, "ui.doc.con.runs.1.dialect"), "sexp");
  // Pick clew in the box.
  be.combo_ret = IndexEdit{/*changed*/ true, /*committed*/ true, /*index*/ 1};
  rt.render();
  be.combo_ret = IndexEdit{};
  EXPECT_EQ(sval(app, "ui.doc.con.dialect"), "clew");
  // Lines, an infix <-, and an indented block.
  ASSERT_EQ(run_to_end(rt, "(exec-console-run \"con\" \"x <- 2\nif (> x 1)\n  + x 3\n  0\")"), "");
  EXPECT_TRUE(logged("[2] = 5")) << log();
  EXPECT_EQ(sval(app, "ui.doc.con.runs.2.dialect"), "clew");
  EXPECT_NE(log().find("[2] > x <- 2\n      if (> x 1)\n        + x 3"), std::string::npos)
      << log();
  ASSERT_EQ(run_to_end(rt, "(exec-console-run \"con\" \"state-set \\\"y\\\" \\\"hi\\\"\n"
                           "state-get \\\"y\\\" ; the value\")"),
            "");
  EXPECT_TRUE(logged("[3] = \"hi\"")) << log();
  EXPECT_EQ(sval(app, "ui.doc.y"), "hi");
  // A clew syntax error at once, with no process: a dedent to a column no open block uses.
  ASSERT_EQ(run_to_end(rt, "(exec-console-run \"con\" \"list 1\n    2\n  3\")"), "");
  EXPECT_TRUE(logged("[4] ! ParseError")) << log();
  EXPECT_NE(log().find("matches no open block"), std::string::npos) << log();
  EXPECT_EQ(sval(app, "ui.doc.con.runs.4.pid"), "");
  // sexp again.
  cvc::state::instance(app)("ui.doc.con.dialect").value("sexp");
  ASSERT_EQ(run_to_end(rt, "(exec-console-run \"con\" \"(* 2 (+ 1 2))\")"), "");
  EXPECT_TRUE(logged("[5] = 6")) << log();
  EXPECT_EQ(sval(app, "ui.doc.con.runs.5.dialect"), "sexp");
  EXPECT_EQ(sval(app, "ui.doc.con.pending"), "");
}

// The conference's Audio window (components/audio_buffers.ari): a name, a graph and a line per
// person in room_users' rows, each reading that person's own media.<pid>.jb.* keys (the host's
// voice_monitor). The graphs are repeated charts, so their series take the row's index.
TEST(AriadneComponents, AudioBuffersDrawsARowPerPerson) {
  struct ChartLog : MockBackend {
    std::vector<ChartSpec> charts;
    ChartEvent chart(const char *, const ChartSpec &spec) override {
      charts.push_back(spec);
      return {};
    }
  };
  namespace fs = std::filesystem;
  const fs::path file = fs::path(__FILE__).parent_path().parent_path() / "ariadne" / "components" /
                        "audio_buffers.ari";
  if (!fs::exists(file))
    GTEST_SKIP() << "component sources not found at " << file.string();
  cvc::app app;
  Runtime rt(app, "doc");
  ChartLog be;
  rt.set_backend(&be);
  auto &st = cvc::state::instance(app);
  st("doc.peer.count").value("2");
  st("doc.peer.0.pid").value("pa");
  st("doc.peer.0.name").value("Ann");
  st("doc.peer.1.pid").value("pb");
  st("doc.peer.1.name").value("Bo");
  st("doc.media.pa.jb.buffered").value("60,70");
  st("doc.media.pa.jb.target").value("80,80");
  st("doc.media.pa.jb.now").value("Ann's line");
  st("doc.media.pb.jb.buffered").value("100,0,40");
  st("doc.media.pb.jb.target").value("120,140,140");
  st("doc.media.pb.jb.now").value("Bo's line");
  st("doc.audio.window_s").value("30");
  st("doc.audio.device_ms").value("20");
  st("doc.audio.ahead_ms").value("60");
  LoadResult r = load_string(app, "meta: { min_libcvc: \"0.0.0\" }\nimport: " + file.string() +
                                      "\nwindows:\n  - include: audio_buffers\n"
                                      "    args: { rows: peer }\n");
  ASSERT_TRUE(r.ok) << r.error;
  rt.set_root(std::move(r.root));
  rt.render();
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
  EXPECT_TRUE(be.saw("text_value:=Ann"));
  EXPECT_TRUE(be.saw("text_value:=Bo"));
  EXPECT_TRUE(be.saw("text_value:=Ann's line"));
  EXPECT_TRUE(be.saw("text_value:=Bo's line"));
  EXPECT_FALSE(be.saw("text_line:No one else is here."));
  ASSERT_EQ(be.charts.size(), 2u);
  ASSERT_EQ(be.charts[0].series.size(), 2u);
  EXPECT_EQ(be.charts[0].series[0].y, (std::vector<double>{60, 70}));
  EXPECT_EQ(be.charts[0].series[1].y, (std::vector<double>{80, 80}));
  ASSERT_EQ(be.charts[1].series.size(), 2u);
  EXPECT_EQ(be.charts[1].series[0].y, (std::vector<double>{100, 0, 40}));
  EXPECT_EQ(be.charts[1].series[1].line, ChartLine::Dashed);
}

// --- Stage 2b router (S2b.6) ---
//
// Threaded S2b.6 (S2.md section 0 rows 21-23, S2-Q16): an isolated document's group is the home of
// the channels under its prefix, and a `/` channel is homed at group 0 and routed, so its channels
// no longer keep a document out of a group of its own; group 0 is pumped for what is posted to it
// even with no live process there. Each case runs at threads 0, 1 and 2 (fork-join: a worker may
// pump the document's group inside the frame's pump_all), its frames bounded by a 30 s hang guard,
// never timed.

// S2-Q16, row 23: a document with global channels and a static `/` reference, which S1-Q6 kept in
// group 0, is isolated now. A group-0 program's send on a global channel reaches the document's
// action waiting on it (the channel is homed at group 0, the action waits in the document's group),
// and the document's send on another reaches a group-0 action. Needs the router's routing (S2b.4):
// on S2b.0's stubs neither message crosses.
TEST(AriadneRouter, S2b6_AGlobalChannelCrossesBetweenGroupZeroAndADocumentsGroup) {
  namespace se = cvc::state_exec;
  for (const unsigned threads : {0u, 1u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    cvc::app app;
    isolate_documents(app, threads);
    MockBackend doc_be, host_be;
    Runtime doc(app, "docs.glob");
    doc.set_backend(&doc_be);
    doc.set_channel_policy({}, {"bus", "back"}, /*strict=*/true, /*quiet=*/true);
    doc.set_root(group({text("glob")}));
    se::exec_group *const g = doc.isolated_group();
    ASSERT_NE(g, nullptr) << "a document with global channels stayed in group 0: "
                          << doc.isolation_reason();
    EXPECT_EQ(doc.isolation_reason(), "");
    Runtime host(app, ""); // no prefix: group 0, where a channel is its raw key
    host.set_backend(&host_be);
    host.set_root(group({text("host")}));
    const auto frame = [&] {
      doc.drain();
      host.drain();
    };
    std::string recv_how = "running", send_how = "running";
    // A msg-send's message is its envelope; its payload is what was sent.
    doc.run_program("(state-set \"got\" (get-attr (msg-recv \"/bus\") \"payload\"))",
                    [&](const std::string &h) { recv_how = h; });
    host.run_program("(msg-send \"bus\" \"hello\")", [&](const std::string &h) { send_how = h; });
    EXPECT_TRUE(frames_until(
        frame, [&] { return recv_how != "running" && send_how != "running"; }, 30.0))
        << "group 0's send never reached the document's group";
    EXPECT_EQ(send_how, "");
    EXPECT_EQ(recv_how, "");
    EXPECT_EQ(found_value(app, "docs.glob.got"), "hello");
    // The reverse: the document sends, a group-0 program receives.
    recv_how = send_how = "running";
    host.run_program("(state-set \"back\" (get-attr (msg-recv \"back\") \"payload\"))",
                     [&](const std::string &h) { recv_how = h; });
    doc.run_program("(msg-send \"/back\" \"pong\")", [&](const std::string &h) { send_how = h; });
    EXPECT_TRUE(frames_until(
        frame, [&] { return recv_how != "running" && send_how != "running"; }, 30.0))
        << "the document's send never reached group 0";
    EXPECT_EQ(send_how, "");
    EXPECT_EQ(recv_how, "");
    EXPECT_EQ(found_value(app, "back"), "pong");
    EXPECT_EQ(doc.isolated_group(), g) << "the document moved";
  }
}

// Row 22: group 0 with no live process is pumped by a document's drain while anything posted waits
// there. First a host's post to group 0: the next drain applies it there (it joins group 0's
// pending messages), which it did not while no process lived there. Then a document with no
// channels: block (eligible since S2-Q16) sends on a `/` channel, homed at group 0, and waits on
// it: the send and the wait's subscription wait in group 0's ingress, and the document's action
// gets its message back. Nothing runs on group 0. The first half fails without the fix on S2b.0
// too; the second needs the router's routing (S2b.4), and on S2b.0's stubs passes without it (the
// send and the wait meet in the document's group).
TEST(AriadneRouter, S2b6_GroupZeroWithNoLiveProcessStillDeliversARoutedMessage) {
  namespace se = cvc::state_exec;
  for (const unsigned threads : {0u, 1u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    GroupZeroProbeApp app;
    isolate_documents(app, threads);
    MockBackend mb;
    Runtime doc(app, "docs.r22");
    doc.set_backend(&mb);
    doc.set_root(group({text("r22")}));
    ASSERT_NE(doc.isolated_group(), nullptr)
        << "a document with no channels: block stayed in group 0: " << doc.isolation_reason();
    se::async_scheduler &g0 = app.exec_scheduler();
    EXPECT_TRUE(g0.post_message("s2b6.host", se::value_t(std::string("posted"))));
    ASSERT_TRUE(g0.has_pending_ingress());
    doc.drain();
    EXPECT_FALSE(g0.has_pending_ingress()) << "the document's drain did not pump group 0";
    EXPECT_EQ(g0.pending_message_count("s2b6.host"), 1u);
    std::string how = "running";
    doc.run_program("(begin (msg-send \"/r22\" \"ping\")"
                    " (state-set \"got\" (get-attr (msg-recv \"/r22\") \"payload\")))",
                    [&](const std::string &h) { how = h; });
    EXPECT_TRUE(frames_until([&] { doc.drain(); }, [&] { return how != "running"; }, 30.0))
        << "the routed message never came back: group 0 was not pumped";
    EXPECT_EQ(how, "");
    EXPECT_EQ(found_value(app, "docs.r22.got"), "ping");
    EXPECT_EQ(g0.process_count(), 0) << "a process ran in group 0";
  }
}

// Row 23 across a move: a document moved to a new group (a host verb registered while it runs,
// bound at its next load, as in AHostVerbRegisteredWhileItRunsBindsAtTheNextLoad) keeps receiving
// on its channels. Its old group is retired while a call of it still runs (a kernel held at a
// gate), so it is neither pumped nor destroyed; it leaves the router at the move all the same: a
// message it held for the document (posted before the move, never received) reaches the
// document's action in the new group, the home of its prefix now, and so does a host's post to
// group 0 after the move, both before the old group goes. Needs the router's routing and rehoming
// (S2b.4): on S2b.0's stubs neither arrives.
TEST(AriadneRouter, S2b6_AMovedDocumentKeepsReceivingOnItsChannels) {
  namespace se = cvc::state_exec;
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  for (const unsigned threads : {0u, 1u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    cvc::app app;
    isolate_documents(app, threads);
    // The held call waits at the gate until the move, charged to the action as it waits: no caps
    // to run out meanwhile (under the default 0.1 s, a loaded machine ran it out before the move).
    cvc::state &root = cvc::state::instance(app);
    root("ariadne.limits.action_max_steps").value(std::string("0"));
    root("ariadne.limits.action_max_time").value(std::string("0"));
    const auto gate = std::make_shared<Gate>();
    register_action_intrinsics(
        app,
        [gate](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
          se::register_async_fn(env, *ictx.host, "s2b6-hold",
                                [gate](std::span<const se::value_t>) -> se::async_kernel {
                                  return [gate](se::async_call &) -> se::value_t {
                                    gate->pass(120.0); // past the case's own waits
                                    return se::value_t(std::string("held"));
                                  };
                                });
        },
        se::provider_affinity::any);
    TempDocs paths;
    const std::string doc =
        paths.write("s2b6_move", std::string(kS1bMeta) + "root:\n  - text: mv\n");
    MockBackend mb;
    AppRuntime art(app, "docs.mv");
    art.set_backend(mb);
    GateOpener opener{{gate}}; // after the document: the kernel is let go before it goes
    art.load(doc);
    se::exec_group *const first = art.runtime().isolated_group();
    ASSERT_NE(first, nullptr) << art.runtime().isolation_reason();
    ASSERT_EQ(first->opts().affinity, se::group_affinity::any);
    const auto frame = [&] { art.drain(); };
    std::string held = "running";
    art.run_program("(s2b6-hold)", [&](const std::string &h) { held = h; });
    ASSERT_TRUE(frames_until(
        frame, [&] { return gate->arrivals() > 0; }, 30.0))
        << "the held call never started";
    // A message on the document's channel, with nobody waiting, joins the pending messages of its
    // home, the document's group.
    const std::string key = se::resolve_channel_key("docs.mv", "wake");
    ASSERT_TRUE(first->sched().post_message(key, se::value_t(std::string("before"))));
    frame();
    // The move: a late host verb, bound at the next load, in a host group.
    art.register_verb("s2b6-verb", [] {});
    art.load(doc);
    se::exec_group *const second = art.runtime().isolated_group();
    ASSERT_NE(second, nullptr) << art.runtime().isolation_reason();
    ASSERT_NE(second, first) << "the document did not move";
    EXPECT_EQ(second->opts().affinity, se::group_affinity::host);
    EXPECT_EQ(held, "did not complete: the document moved to another group");
    ASSERT_EQ(se::detail::live_groups(app), 2u) << "the old group is not retired";
    std::string how = "running";
    art.run_program("(state-set \"before\" (msg-recv \"wake\"))",
                    [&](const std::string &h) { how = h; });
    EXPECT_TRUE(frames_until(
        frame, [&] { return how != "running"; }, 30.0))
        << "the message the old group held never reached the new group";
    EXPECT_EQ(how, "");
    EXPECT_EQ(found_value(app, "docs.mv.before"), "before");
    how = "running";
    art.run_program("(state-set \"after\" (msg-recv \"wake\"))",
                    [&](const std::string &h) { how = h; });
    EXPECT_TRUE(app.exec_scheduler().post_message(key, se::value_t(std::string("after"))));
    EXPECT_TRUE(frames_until(
        frame, [&] { return how != "running"; }, 30.0))
        << "a host's post to group 0 after the move never reached the new group";
    EXPECT_EQ(how, "");
    EXPECT_EQ(found_value(app, "docs.mv.after"), "after");
    EXPECT_EQ(se::detail::live_groups(app), 2u) << "the old group went before its call ended";
    gate->release();
    EXPECT_TRUE(frames_until(
        frame, [&] { return se::detail::live_groups(app) == 1u; }, 30.0))
        << "the retired group never went";
    EXPECT_FALSE(gate->opened_by_itself()) << "the held call waited out its gate";
  }
}

// Group 0's token (pycvc's ExecPool.run_all drains group 0's posts under it, on its own thread,
// S2b.7): while another thread holds it, a Runtime's drain skips group 0, without throwing,
// and a message posted there waits; once that thread lets go, the next drain delivers it. The
// document is in group 0 (isolation off), so its drain pumps group 0 every frame. Without the
// token the drain pumped group 0 under the other thread.
TEST(AriadneRouter, S2b6_ADrainSkipsAGroupZeroAnotherThreadHolds) {
  namespace se = cvc::state_exec;
  cvc::app app;
  MockBackend mb;
  Runtime rt(app, "docs.held0");
  rt.set_backend(&mb);
  rt.set_root(group({text("held0")}));
  std::string how = "running";
  rt.run_program("(state-set \"got\" (msg-recv \"go\"))", [&](const std::string &h) { how = h; });
  rt.drain(); // the action starts in group 0 and waits
  se::async_scheduler &g0 = app.exec_scheduler();
  std::mutex mu;
  std::condition_variable cv;
  bool held = false, let_go = false;
  std::thread holder([&] {
    se::async_scheduler::pump_owner_scope token(g0);
    std::unique_lock<std::mutex> lock(mu);
    held = true;
    cv.notify_all();
    cv.wait(lock, [&] { return let_go; });
  });
  {
    std::unique_lock<std::mutex> lock(mu);
    cv.wait(lock, [&] { return held; });
  }
  EXPECT_TRUE(
      g0.post_message(se::resolve_channel_key("docs.held0", "go"), se::value_t(std::string("go"))));
  EXPECT_NO_THROW(rt.drain());
  EXPECT_TRUE(g0.has_pending_ingress()) << "the drain pumped group 0 while another thread held it";
  EXPECT_EQ(how, "running");
  {
    std::lock_guard<std::mutex> lock(mu);
    let_go = true;
  }
  cv.notify_all();
  holder.join();
  EXPECT_TRUE(frames_until([&] { rt.drain(); }, [&] { return how != "running"; }, 30.0))
      << "the message never came once group 0 was let go";
  EXPECT_EQ(how, "");
  EXPECT_EQ(found_value(app, "docs.held0.got"), "go");
}

// ---- §5.30 right-click menus (context_menu:) -------------------------------------------------

namespace {
// A backend whose right-click menus open when a test asks: `open_over` opens the `open_nth`
// (0-based) menu of that kind ("item", "window" or "main") asked on the next walk, reporting `via`
// and (x, y) as the place it was opened; it stays open until an item runs. `click` is an item
// label that reports a click while a menu is open.
struct MenuBackend : MockBackend {
  bool caps_menu = true;
  Capabilities capabilities() const override {
    Capabilities c = MockBackend::capabilities();
    c.context_menu = caps_menu;
    return c;
  }
  std::string open_over;
  int open_nth = 0;
  std::string via = "pointer";
  float x = 0.0f, y = 0.0f;
  std::string click;
  std::string shown;            // the open menu's id
  int shown_n = -1;             // ... and which of the menus asked in a walk it is
  std::vector<std::string> ids; // the menus asked this walk, in walk order
  std::vector<int> kind_of;     // each one's ContextMenuOver, parallel to ids
  int areas = 0;                // context areas open (balanced)
  bool in_menu = false;
  void begin_frame() override {
    MockBackend::begin_frame();
    ids.clear();
    kind_of.clear();
  }
  void begin_context_area(const char *id, ContextMenuOver over) override {
    ++areas;
    rec(std::string("ctx_area:") + id + (over == ContextMenuOver::Window ? ":window" : ":item"));
  }
  void end_context_area() override {
    --areas;
    rec("ctx_area_end");
  }
  bool begin_context_menu(const char *id, ContextMenuOver over, ContextMenuOpen &o) override {
    static const char *const kinds[] = {"item", "window", "main"};
    const int n = static_cast<int>(ids.size());
    int nth_of_kind = 0;
    for (int k : kind_of)
      nth_of_kind += k == static_cast<int>(over) ? 1 : 0;
    ids.push_back(id);
    kind_of.push_back(static_cast<int>(over));
    if (!open_over.empty() && open_over == kinds[static_cast<int>(over)] &&
        nth_of_kind == open_nth) {
      open_over.clear();
      shown = id;
      shown_n = n;
      o.now = true;
      o.via = via;
      o.x = x;
      o.y = y;
    }
    if (shown != id || shown_n != n)
      return false;
    in_menu = true;
    rec(std::string("ctx_menu:") + id);
    return true;
  }
  void end_context_menu() override {
    in_menu = false;
    rec("ctx_menu_end");
  }
  bool menu_item_action(const char *l) override {
    MockBackend::menu_item_action(l);
    if (!in_menu || click != l)
      return false;
    click.clear();
    shown.clear(); // an item that runs closes its menu
    shown_n = -1;
    return true;
  }
};

std::string ctx_val(cvc::app &app, const std::string &key) {
  return cvc::state::instance(app)(key).value();
}
} // namespace

// An item of a group's right-click menu runs with the menu's `event`: what it was opened over and
// that widget's id, the menu's id, how and where, taken when it opened and kept while it stays
// open. Over a widget that is no scene view the pick's fields are there, empty.
TEST(AriadneRuntime, ARightClickMenusItemRunsWithItsEvent) {
  cvc::app app;
  Runtime rt(app, "ui");
  MenuBackend be;
  rt.set_backend(&be);
  Widget card = group({text("a card")});
  card.id = "card";
  card = with_context_menu(
      card,
      {menu_action("Open", "(begin (state-set \"on\" (get-attr event \"on\"))"
                           " (state-set \"id\" (get-attr event \"id\"))"
                           " (state-set \"menu\" (get-attr event \"menu\"))"
                           " (state-set \"via\" (get-attr event \"via\"))"
                           " (state-set \"at\" (if (and (= (get-attr event \"px\") 12.0)"
                           " (= (get-attr event \"py\") 5.0)) \"12,5\" \"elsewhere\"))"
                           " (state-set \"hit\" (get-attr event \"hit\"))"
                           " (state-set \"node\" (get-attr event \"node\"))"
                           " (state-set \"ntags\" (length (get-attr event \"tags\"))))"),
       separator(), menu_action("Close", "(state-set \"closed\" \"1\")")},
      "card_menu");
  rt.set_root(group({window("W", {card, button("Go", "go")})}));
  rt.render();
  ASSERT_EQ(be.ids.size(), 1u) << "the group's menu is asked, once";
  EXPECT_EQ(be.areas, 0) << "its area is balanced";
  EXPECT_TRUE(be.saw("ctx_area:ctx:card:item"));
  EXPECT_FALSE(be.saw("menu_action:Open")) << "a menu that is not open draws no items";
  // Its area brackets the group: the card's text is drawn inside it, the button after it.
  const auto at = [&](const std::string &s) {
    return std::find(be.log.begin(), be.log.end(), s) - be.log.begin();
  };
  EXPECT_LT(at("ctx_area:ctx:card:item"), at("text_line:a card"));
  EXPECT_LT(at("text_line:a card"), at("ctx_area_end"));
  EXPECT_LT(at("ctx_area_end"), at("button:Go"));

  be.open_over = "item";
  be.x = 12.0f;
  be.y = 5.0f;
  be.log.clear();
  rt.render(); // it opens: the core takes its event now
  EXPECT_TRUE(be.saw("menu_action:Open"));
  EXPECT_TRUE(be.saw("separator"));
  EXPECT_TRUE(be.saw("menu_action:Close"));
  be.via = "key"; // a later walk's report does not change the event taken when it opened
  be.x = be.y = 0.0f;
  be.click = "Open";
  rt.render();
  ASSERT_TRUE(pump_until(rt, [&] { return ctx_val(app, "ui.on") == "group"; }));
  EXPECT_EQ(ctx_val(app, "ui.id"), "card");
  EXPECT_EQ(ctx_val(app, "ui.menu"), "card_menu");
  EXPECT_EQ(ctx_val(app, "ui.via"), "pointer");
  EXPECT_EQ(ctx_val(app, "ui.at"), "12,5");
  EXPECT_EQ(ctx_val(app, "ui.hit"), "0") << "no scene view under it: no hit";
  EXPECT_EQ(ctx_val(app, "ui.node"), "");
  EXPECT_EQ(ctx_val(app, "ui.ntags"), "0");
  be.log.clear();
  rt.render();
  EXPECT_FALSE(be.saw("menu_action:Open")) << "the item that ran closed it";
}

// Over a scene view (a viewport), the menu's event carries the pick at the place it opened,
// taken once, and the node's tags. An item's visible_when: reads it, so each item shows only over
// the nodes it acts on, and a menu opened over another node shows other items.
TEST(AriadneRuntime, ARightClickMenuOverAViewportGetsThePickAndItsVisibleWhenReadsIt) {
  cvc::app app;
  Runtime rt(app, "ui");
  MenuBackend be;
  rt.set_backend(&be);
  Widget flatten = menu_action("Flatten", "(begin (state-set \"node\" (get-attr event \"node\"))"
                                          " (state-set \"tag\" (nth (get-attr event \"tags\") 1))"
                                          " (state-set \"x\" (get-attr event \"x\"))"
                                          " (state-set \"on\" (get-attr event \"on\"))"
                                          " (state-set \"view\" (get-attr event \"view\")))");
  flatten.visible_when = "(= (get-attr event \"node\") \"terrain\")";
  Widget sink = menu_action("Sink", "(state-set \"sunk\" (get-attr event \"node\"))");
  sink.visible_when = "(= (get-attr event \"node\") \"boat\")";
  Widget center = menu_action("Center here", "(state-set \"centered\" \"1\")");
  center.visible_when = "(= (get-attr event \"hit\") \"1\")";
  Widget view;
  view.kind = Kind::Custom;
  view.custom_type = "viewport";
  view.id = "map";
  view = with_context_menu(view, {flatten, sink, center});
  int picks = 0;
  std::string node = "terrain";
  be.custom_ret.handled = true;
  be.custom_ret.context_pick = [&] {
    ++picks;
    return std::vector<std::pair<std::string, std::string>>{
        {"x", "1.5"},           {"y", "2"},      {"z", "0"},  {"hit", "1"}, {"node", node},
        {"tags", "ground sim"}, {"view", "map"}, {"mods", ""}};
  };
  rt.set_root(group({window("Map", {view})}));
  rt.render();
  EXPECT_TRUE(be.saw("custom_widget:viewport="));
  EXPECT_EQ(picks, 0) << "no pick until a menu opens";

  be.open_over = "item";
  be.log.clear();
  rt.render();
  EXPECT_EQ(picks, 1) << "the pick is taken as it opens";
  EXPECT_TRUE(be.saw("menu_action:Flatten"));
  EXPECT_TRUE(be.saw("menu_action:Center here"));
  EXPECT_FALSE(be.saw("menu_action:Sink")) << "Sink is for boats";
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
  be.log.clear();
  rt.render(); // still open: the same event, no second pick
  EXPECT_EQ(picks, 1);
  EXPECT_TRUE(be.saw("menu_action:Flatten"));
  be.click = "Flatten";
  rt.render();
  ASSERT_TRUE(pump_until(rt, [&] { return ctx_val(app, "ui.node") == "terrain"; }));
  EXPECT_EQ(ctx_val(app, "ui.tag"), "sim") << "tags is a list of the node's tags";
  EXPECT_EQ(ctx_val(app, "ui.x"), "1.5");
  EXPECT_EQ(ctx_val(app, "ui.on"), "viewport");
  EXPECT_EQ(ctx_val(app, "ui.view"), "map");

  // Opened again over a boat: its visible_when: is worked out against this menu's event, not the
  // last one's.
  node = "boat";
  be.open_over = "item";
  be.log.clear();
  rt.render();
  EXPECT_EQ(picks, 2);
  EXPECT_TRUE(be.saw("menu_action:Sink"));
  EXPECT_FALSE(be.saw("menu_action:Flatten"));
  be.click = "Sink";
  rt.render();
  ASSERT_TRUE(pump_until(rt, [&] { return ctx_val(app, "ui.sunk") == "boat"; }));
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// The document's own menu opens over the main view, after the walk, with the host's pick of the
// main scene. A repeated group's menus are one per instance, each item acting on its row.
TEST(AriadneRuntime, TheDocumentsMenuIsTheMainViewsAndARepeatedGroupsMenuActsOnItsRow) {
  cvc::app app;
  Runtime rt(app, "ui");
  MenuBackend be;
  rt.set_backend(&be);
  cvc::state::instance(app)("ui.rows").value("3");
  Widget row = group({text("a row")});
  row.repeat = "(int (state-get \"rows\"))";
  row = with_context_menu(row, {menu_action("Pick", "(state-set \"picked\" \"{i}\")")});
  Widget root = group({window("W", {row})});
  root = with_context_menu(
      root,
      {menu_action("Spawn here", "(begin (state-set \"on\" (get-attr event \"on\"))"
                                 " (state-set \"view\" (get-attr event \"view\"))"
                                 " (state-set \"node\" (get-attr event \"node\"))"
                                 " (state-set \"menu\" (get-attr event \"menu\")))")},
      "scene");
  int picks = 0;
  rt.set_main_view_pick([&] {
    ++picks;
    return std::vector<std::pair<std::string, std::string>>{
        {"node", "ground"}, {"hit", "1"}, {"view", "main"}};
  });
  rt.set_root(std::move(root));
  rt.render();
  ASSERT_EQ(be.ids.size(), 4u) << "three rows' menus and the main view's";
  EXPECT_EQ(be.ids.back(), "ctx:main") << "the main view's is asked after every window";
  EXPECT_EQ(be.kind_of.back(), static_cast<int>(ContextMenuOver::Main));
  EXPECT_EQ(picks, 0);

  be.open_over = "main";
  rt.render();
  EXPECT_EQ(picks, 1);
  be.click = "Spawn here";
  rt.render();
  ASSERT_TRUE(pump_until(rt, [&] { return ctx_val(app, "ui.on") == "main"; }));
  EXPECT_EQ(ctx_val(app, "ui.view"), "main");
  EXPECT_EQ(ctx_val(app, "ui.node"), "ground");
  EXPECT_EQ(ctx_val(app, "ui.menu"), "scene");

  be.open_over = "item";
  be.open_nth = 2; // the third row's
  rt.render();
  be.click = "Pick";
  rt.render();
  ASSERT_TRUE(pump_until(rt, [&] { return ctx_val(app, "ui.picked") == "2"; }));
}

// ui.context_menu: whether the backend opens right-click menus.
TEST(AriadneRuntime, UiContextMenuSaysWhetherTheBackendOpensRightClickMenus) {
  cvc::app app;
  {
    Runtime rt(app, "");
    MenuBackend be;
    rt.set_backend(&be);
    EXPECT_TRUE(rt.has("ui.context_menu"));
    EXPECT_TRUE(rt.host_facts().caps.context_menu);
  }
  {
    Runtime rt(app, "");
    MockBackend be; // the Backend default: no right-click menus
    rt.set_backend(&be);
    EXPECT_FALSE(rt.has("ui.context_menu"));
  }
}

// ---- docs/roadmap/ARIADNE_SHELL.md SH1: on-demand mounts (mounts:), their verbs and budgets
// ------

namespace {
namespace fs = std::filesystem;

// A document on disk for the mounts: tests, in `dir` (made): its path.
fs::path write_doc(const fs::path &dir, const std::string &name, const std::string &text) {
  fs::create_directories((dir / name).parent_path());
  const fs::path p = dir / name;
  std::ofstream(p, std::ios::binary) << text;
  return p;
}

// The value at `path`, or "" when there is none: unlike sval, it makes no node.
std::string peek(cvc::app &app, const std::string &path) {
  const cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? const_cast<cvc::state *>(n)->value() : std::string();
}

int ival(cvc::app &app, const std::string &path) {
  const std::string v = cvc::state::instance(app)(path).value();
  try {
    return v.empty() ? 0 : static_cast<int>(std::stod(v));
  } catch (const std::exception &) {
    return 0;
  }
}

// Every live process whose scope is `scope` or under it.
std::vector<cvc::state_exec::process_info> live_under(cvc::app &app, const std::string &scope) {
  std::vector<cvc::state_exec::process_info> out;
  for (const auto &p : app.exec_scheduler().list_processes())
    if (!cvc::state_exec::is_finished(p.status) &&
        (p.scope == scope || p.scope.rfind(scope + ".", 0) == 0))
      out.push_back(p);
  return out;
}

const Runtime::MountState *mount_named(const std::vector<Runtime::MountState> &all,
                                       const std::string &as) {
  for (const Runtime::MountState &m : all)
    if (m.as == as)
      return &m;
  return nullptr;
}

// A worker: init: counts its runs, on_tick: its ticks, a window, and its args' {who}.
const char *const kWorkerDoc = R"(meta: { name: Worker, min_libcvc: "0.0.0" }
init: (state-set "inits" (str (+ 1 (int (if (is-null (state-get "inits")) 0 (state-get "inits"))))))
on_tick: (state-set "ticks" (str (+ 1 (int (if (is-null (state-get "ticks")) 0 (state-get "ticks"))))))
windows:
  - window: Worker
    id: worker
    children:
      - text: "for {who}"
      - text: ticks
        bind: ticks
)";

const char *const kShellDoc = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
)";
} // namespace

// Open, close (its programs stopped, its widgets, budget and slot freed), and open again: it
// resumes with its state, its init: not run again.
TEST(AriadneMounts, OpenCloseAndReopenKeepItsState) {
  const TempPath dir("ariadne_mounts_open");
  const fs::path worker = write_doc(dir, "worker.ari", kWorkerDoc);
  const fs::path shell = write_doc(dir, "shell.ari", kShellDoc);
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps.w.uri").value(worker.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return ival(app, "ui.shell.includes.w.ticks") >= 3; }))
      << "status " << sval(app, "ui.shell.apps.w.status") << ": "
      << sval(app, "ui.shell.apps.w.error");
  const std::vector<Runtime::MountState> open = rt.mounts();
  ASSERT_EQ(open.size(), 1u);
  EXPECT_TRUE(open[0].mounted);
  EXPECT_EQ(open[0].scope, "ui.shell.includes.w");
  EXPECT_EQ(open[0].principal.rfind("file:", 0), 0u) << open[0].principal;
  EXPECT_NE(open[0].principal.find("ariadne_mounts_open"), std::string::npos) << open[0].principal;
  EXPECT_EQ(open[0].budget.steps, Runtime::default_mount_budget("file:x").steps);
  EXPECT_EQ(sval(app, "ui.shell.apps.w.status"), "open");
  EXPECT_EQ(sval(app, "ui.shell.ariadne.apps.w.name"), "Worker") << "an application";
  EXPECT_EQ(sval(app, "ui.shell.ariadne.apps.w.scope"), "includes.w");
  EXPECT_EQ(ival(app, "ui.shell.includes.w.inits"), 1);
  EXPECT_TRUE(be.saw_prefix("begin_window:Worker")) << be.dump();
  EXPECT_FALSE(live_under(app, "includes.w").empty()) << "its on_tick: resident";
  EXPECT_FALSE(rt.mount_sources().empty());

  // Close: its entry goes.
  tree("ui.shell.apps").removeChild("w");
  ASSERT_TRUE(
      pump_until(rt, [&] { return rt.mounts().empty() && live_under(app, "includes.w").empty(); }));
  const int at_close = ival(app, "ui.shell.includes.w.ticks");
  for (int i = 0; i < 5; ++i) {
    rt.render();
    rt.drain();
  }
  EXPECT_EQ(ival(app, "ui.shell.includes.w.ticks"), at_close) << "its programs stopped";
  EXPECT_GE(at_close, 3) << "its state stays";
  EXPECT_TRUE(rt.mount_sources().empty());
  EXPECT_EQ(app.exec_scheduler().accounts_seen(), 0u) << "its budget went with its processes";
  be.log.clear();
  rt.render();
  EXPECT_FALSE(be.saw_prefix("begin_window:Worker")) << "its widgets went";
  EXPECT_EQ(tree.findDescendant("ui.shell.ariadne.apps.w"), nullptr) << "not an application now";

  // Open again: it resumes.
  tree("ui.shell.apps.w.uri").value(worker.generic_string());
  ASSERT_TRUE(
      pump_until(rt, [&] { return ival(app, "ui.shell.includes.w.ticks") >= at_close + 3; }));
  EXPECT_EQ(ival(app, "ui.shell.includes.w.inits"), 1) << "resumed: its init: did not run again";
  fs::remove_all(dir);
}

// docs/ARIADNE.md §6.8, ARIADNE_SHELL.md 4.12: a local file runs as `local` when the slot's
// catalog: lists it or its entry's catalog flag is set, and as `file:<its directory>` otherwise.
// The flag set or cleared on an open entry opens it again as its new principal, its state kept and
// its init: not run again; when catalog: lists it as well, its principal is the same, and it runs
// on untouched.
TEST(AriadneMounts, TheCatalogFlagOrCatalogMakesALocalFileLocal) {
  const TempPath dir("ariadne_mounts_catalog");
  const fs::path worker = write_doc(dir, "worker.ari", kWorkerDoc);
  const fs::path listed = write_doc(dir, "listed/worker.ari", kWorkerDoc);
  const fs::path shell = write_doc(dir, "shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    catalog: [listed/]
)");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  cvc::state &tree = cvc::state::instance(app);
  const auto principal = [&](const std::string &as) {
    const std::vector<Runtime::MountState> all = rt.mounts();
    const Runtime::MountState *m = mount_named(all, as);
    return m && m->mounted ? m->principal : std::string();
  };
  const auto steps = [&](const std::string &as) {
    const std::vector<Runtime::MountState> all = rt.mounts();
    const Runtime::MountState *m = mount_named(all, as);
    return m ? m->budget.steps : 0;
  };
  const auto pids = [&](const std::string &as) {
    std::set<int> out;
    for (const auto &p : live_under(app, "includes." + as))
      out.insert(p.pid);
    return out;
  };
  // a: neither; b: its flag; c: under catalog:'s prefix.
  tree("ui.shell.apps.a.uri").value(worker.generic_string());
  tree("ui.shell.apps.b.uri").value(worker.generic_string());
  tree("ui.shell.apps.b.catalog").value(std::string("1"));
  tree("ui.shell.apps.c.uri").value(listed.generic_string());
  ASSERT_TRUE(pump_until(rt,
                         [&] {
                           return ival(app, "ui.shell.includes.a.ticks") >= 2 &&
                                  ival(app, "ui.shell.includes.b.ticks") >= 2 &&
                                  ival(app, "ui.shell.includes.c.ticks") >= 2;
                         }))
      << "a " << sval(app, "ui.shell.apps.a.error") << "; b " << sval(app, "ui.shell.apps.b.error")
      << "; c " << sval(app, "ui.shell.apps.c.error");
  EXPECT_EQ(principal("a").rfind("file:", 0), 0u) << principal("a");
  EXPECT_EQ(principal("b"), "local");
  EXPECT_EQ(principal("c"), "local");
  EXPECT_EQ(sval(app, "ui.shell.apps.b.principal"), "local");
  EXPECT_EQ(steps("a"), Runtime::default_mount_budget("file:x").steps);
  EXPECT_EQ(steps("b"), Runtime::default_mount_budget("local").steps);

  // The flag set on a: it opens again as local, resumed.
  tree("ui.shell.apps.a.catalog").value(std::string("true"));
  ASSERT_TRUE(pump_until(rt, [&] {
    return principal("a") == "local" && ival(app, "ui.shell.includes.a.ticks") >= 4;
  })) << principal("a");
  EXPECT_EQ(sval(app, "ui.shell.apps.a.principal"), "local");
  EXPECT_EQ(steps("a"), Runtime::default_mount_budget("local").steps);
  EXPECT_EQ(ival(app, "ui.shell.includes.a.inits"), 1) << "resumed: its init: did not run again";

  // Cleared on b: it opens again as file:.
  tree("ui.shell.apps.b.catalog").value(std::string("0"));
  ASSERT_TRUE(pump_until(rt, [&] { return principal("b").rfind("file:", 0) == 0; }))
      << principal("b");
  EXPECT_EQ(steps("b"), Runtime::default_mount_budget("file:x").steps);
  EXPECT_EQ(ival(app, "ui.shell.includes.b.inits"), 1);

  // Set on c, which catalog: lists: still local, and its programs run on (the same processes).
  const std::set<int> before = pids("c");
  ASSERT_FALSE(before.empty());
  tree("ui.shell.apps.c.catalog").value(std::string("1"));
  const int ticks = ival(app, "ui.shell.includes.c.ticks");
  ASSERT_TRUE(pump_until(rt, [&] { return ival(app, "ui.shell.includes.c.ticks") >= ticks + 3; }));
  EXPECT_EQ(principal("c"), "local");
  EXPECT_EQ(pids("c"), before) << "not opened again";
  fs::remove_all(dir);
}

// A document from the network runs as `remote:<origin>` whatever the slot says of it: its entry's
// catalog flag makes only a local file `local`.
TEST(AriadneMounts, TheCatalogFlagLeavesARemoteDocumentRemote) {
  cvc::app app;
  Runtime rt(app);
  TrayBackend be;
  rt.set_backend(&be);
  rt.set_mount_loader([](const MountRequest &rq) { // as a fetched document would load
    MountResult r;
    r.ok = true;
    r.canonical = rq.uri;
    r.wrapper.scope = "includes." + rq.as;
    r.wrapper.app_name = "Remote";
    r.wrapper.children.push_back(text("from the network"));
    return r;
  });
  Widget slot;
  slot.kind = Kind::Mounts;
  slot.bind = "apps";
  std::vector<Widget> root;
  root.push_back(std::move(slot));
  rt.set_root(group(std::move(root)));
  cvc::state &tree = cvc::state::instance(app);
  tree("apps.r.uri").value(std::string("https://apps.example.org/r.ari"));
  tree("apps.r.catalog").value(std::string("1"));
  ASSERT_TRUE(pump_until(rt, [&] { return peek(app, "apps.r.status") == "open"; }))
      << peek(app, "apps.r.error");
  const std::vector<Runtime::MountState> all = rt.mounts();
  const Runtime::MountState *m = mount_named(all, "r");
  ASSERT_NE(m, nullptr);
  EXPECT_EQ(m->principal, "remote:https://apps.example.org");
  EXPECT_EQ(m->budget.steps, Runtime::default_mount_budget("remote:x").steps);
}

// docs/ARIADNE.md §5.3: a mounts: entry's state: is written at its sub-prefix as it opens, just
// before its init: (which reads it), as a load: module's is. Reopened, it resumes with its state as
// it was; Restart drops that state and writes the seeds again.
TEST(AriadneMounts, AMountsStateBlockIsWrittenAsItOpens) {
  const TempPath dir("ariadne_mounts_state");
  const fs::path seeded =
      write_doc(dir, "seeded.ari", R"(meta: { name: Seeded, min_libcvc: "0.0.0" }
state:
  count: 5
  pos: [1, 2]
  view: { zoom: 2 }
init: (state-set "seen" (state-get "count"))
)");
  const fs::path shell = write_doc(dir, "shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
menubar:
  - menu: File
    children:
      - menu_item: New
root:
  - mounts: apps
)");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps.s.uri").value(seeded.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return peek(app, "ui.shell.includes.s.seen") == "5"; }))
      << "status " << sval(app, "ui.shell.apps.s.status") << ": "
      << sval(app, "ui.shell.apps.s.error") << "; count '" << peek(app, "ui.shell.includes.s.count")
      << "'";
  EXPECT_EQ(peek(app, "ui.shell.includes.s.count"), "5");
  EXPECT_EQ(peek(app, "ui.shell.includes.s.pos"), "1,2");
  EXPECT_EQ(peek(app, "ui.shell.includes.s.view.zoom"), "2");

  // Closed and opened again: it resumes, its state: not written again.
  tree("ui.shell.includes.s.count").value("9");
  tree("ui.shell.apps").removeChild("s");
  ASSERT_TRUE(pump_until(rt, [&] { return rt.mounts().empty(); }));
  tree("ui.shell.apps.s.uri").value(seeded.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "ui.shell.apps.s.status") == "open"; }));
  for (int i = 0; i < 3; ++i) {
    rt.render();
    rt.drain();
  }
  EXPECT_EQ(peek(app, "ui.shell.includes.s.count"), "9");

  // Restart: its state is dropped, and its state: written again before its init: runs.
  be.pick = "Restart Seeded";
  rt.render();
  rt.drain();
  be.pick.clear();
  ASSERT_TRUE(pump_until(rt, [&] { return peek(app, "ui.shell.includes.s.count") == "5"; }))
      << be.dump();
  EXPECT_EQ(peek(app, "ui.shell.includes.s.seen"), "5");
  fs::remove_all(dir);
}

// docs/ARIADNE.md §5.25 Restart starts an application again as when it was first loaded. Its
// state went, so its command line (argv, args.*, ARIADNE_SHELL.md 4.6), its keys: defaults and
// its data: links (4.3) are written at its sub-prefix again before its init: runs again: a load:
// module's as a mounts: entry's.
TEST(AriadneMounts, RestartWritesAModulesCommandLineKeysAndDataAgain) {
  const TempPath dir("ariadne_mounts_restart");
  write_doc(dir, "table.json", "{\"rows\": 3}");
  const auto module = [](const std::string &name) {
    return "meta: { name: " + name + R"(, min_libcvc: "0.0.0" }
requires: [delegate.keys]
args:
  greeting: { type: string, default: hello }
keys:
  bump: { label: Bump, key: B, on: (state-set "bumped" "1") }
data:
  table: { uri: table.json, as: json }
init: |
  (state-set "ran" "1")
  (state-set "said" (if (is-null (state-get "args.greeting")) "none" (state-get "args.greeting")))
  (state-set "key" (if (is-null (state-get "keys.bump")) "none" (state-get "keys.bump")))
  (state-set "data" (if (is-null (state-get "data.table.status")) "no" "yes"))
menubar:
  - menu: Tools
    children:
      - menu_item: Go
)";
  };
  write_doc(dir, "static.ari", module("Static"));
  const fs::path opened = write_doc(dir, "opened.ari", module("Opened"));
  const fs::path shell = write_doc(dir, "shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
menubar:
  - menu: File
    children:
      - menu_item: New
root:
  - load: static.ari
    as: st
    argv: [--greeting, hi]
    grants: [delegate.keys]
  - mounts: apps
    grants: [delegate.keys]
)");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps.o.argv").value("--greeting bonjour");
  tree("ui.shell.apps.o.uri").value(opened.generic_string());
  const auto set_up = [&](const std::string &sub, const std::string &greeting) {
    const std::string at = "ui.shell.includes." + sub + ".";
    EXPECT_EQ(peek(app, at + "said"), greeting) << sub;
    EXPECT_EQ(peek(app, at + "argv"), "--greeting " + greeting) << sub;
    EXPECT_EQ(peek(app, at + "key"), "B") << sub;
    EXPECT_EQ(peek(app, at + "keys.bump"), "B") << sub;
    EXPECT_EQ(peek(app, at + "data"), "yes") << sub;
    EXPECT_NE(tree.findDescendant(at + "data.table"), nullptr) << sub;
  };
  const auto both_ran = [&] {
    return peek(app, "ui.shell.includes.st.ran") == "1" &&
           peek(app, "ui.shell.includes.o.ran") == "1";
  };
  ASSERT_TRUE(pump_until(rt, both_ran)) << sval(app, "ui.shell.apps.o.error") << "\n" << be.dump();
  set_up("st", "hi");
  set_up("o", "bonjour");

  for (const auto &[sub, name, greeting] :
       {std::tuple<std::string, std::string, std::string>{"st", "Static", "hi"},
        std::tuple<std::string, std::string, std::string>{"o", "Opened", "bonjour"}}) {
    const std::string at = "ui.shell.includes." + sub + ".";
    tree(at + "work").value("kept");
    be.pick = "Restart " + name;
    rt.render();
    rt.drain();
    be.pick.clear();
    ASSERT_TRUE(pump_until(
        rt, [&] { return peek(app, at + "work").empty() && peek(app, at + "ran") == "1"; }))
        << name << ": its state went and its init: ran again\n"
        << be.dump();
    set_up(sub, greeting);
  }
  fs::remove_all(dir);
}

// ARIADNE_SHELL.md 4.6 a module's dataset whose uri: is { arg: <name> } loads the file its own
// command line names, linked at its sub-prefix before its init: runs: a load:'s argv relative to
// the document that holds the load:, a mounts: entry's relative to the slot's document (here
// app/other.json: the entry, opened from a file, reads only its own directory), and its args:
// default relative to the module's own directory.
TEST(AriadneMounts, AModulesArgDatasetLoadsWhatItsCommandLineNames) {
  const TempPath dir("ariadne_mounts_arg_data");
  write_doc(dir, "data/m.json", "{\"from\": \"argv\"}");
  write_doc(dir, "app/other.json", "{\"from\": \"entry\"}");
  write_doc(dir, "app/t.json", "{\"from\": \"default\"}");
  const fs::path viewer =
      write_doc(dir, "app/viewer.ari", R"(meta: { name: Viewer, min_libcvc: "0.0.0" }
args:
  model: string
  table: { type: string, default: t.json }
data:
  m: { uri: { arg: model }, as: json }
  t: { uri: { arg: table }, as: json }
init: (state-set "saw" (if (is-null (state-get "data.m.status")) "no" "yes"))
)");
  const fs::path shell = write_doc(dir, "shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - load: app/viewer.ari
    as: st
    argv: [--model, data/m.json]
  - mounts: apps
)");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps.o.argv").value("--model app/other.json");
  tree("ui.shell.apps.o.uri").value(viewer.generic_string());
  const auto file_of = [&](const std::string &key) {
    const std::vector<std::string> files = data_files(app, key);
    if (files.size() != 1)
      return std::string();
    const DataBytes b = data_file(app, key, files[0]);
    return b ? *b : std::string();
  };
  const auto ready = [&](const std::string &sub) {
    const std::string at = "ui.shell.includes." + sub + ".data.";
    return data_status(app, at + "m") == "ready" && data_status(app, at + "t") == "ready";
  };
  ASSERT_TRUE(pump_until(
      rt, [&] { return ready("st") && ready("o"); }, 30000))
      << sval(app, "ui.shell.apps.o.error") << "\n"
      << data_status(app, "ui.shell.includes.st.data.m") << "\n"
      << be.dump();
  EXPECT_EQ(peek(app, "ui.shell.includes.st.saw"), "yes") << "linked before its init: ran";
  EXPECT_EQ(file_of("ui.shell.includes.st.data.m"), "{\"from\": \"argv\"}");
  EXPECT_EQ(file_of("ui.shell.includes.st.data.t"), "{\"from\": \"default\"}");
  EXPECT_EQ(file_of("ui.shell.includes.o.data.m"), "{\"from\": \"entry\"}");
  EXPECT_EQ(file_of("ui.shell.includes.o.data.t"), "{\"from\": \"default\"}");
  fs::remove_all(dir);
}

// (app-open URI [AS [ARGS]]) writes the calling document's entry and returns its id; picking one
// already open returns it; ARGS that is not a dict is a TypeError that leaves the entry as it was;
// (app-close AS) removes it. A mounted document's programs may not.
TEST(AriadneMounts, AppOpenAndAppCloseActOnTheCallingDocument) {
  const TempPath dir("ariadne_mounts_verbs");
  const fs::path worker = write_doc(dir, "worker.ari", kWorkerDoc);
  const fs::path meddler =
      write_doc(dir, "meddler.ari", R"(meta: { name: Meddler, min_libcvc: "0.0.0" }
on_tick: (state-set "tried" (try (begin (app-open "x.ari") "opened") (catch (PermissionError e) "refused")))
)");
  const std::string w = worker.generic_string(), m = meddler.generic_string();
  const fs::path shell = write_doc(dir, "shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
windows:
  - window: Verbs
    children:
      - button: Open
        on: (state-set "id" (app-open ")" + w + R"("))
      - button: Open as
        on: (state-set "id2" (app-open ")" + w + R"(" "ada" (dict "who" "ada")))
      - button: Meddler
        on: (app-open ")" + m + R"(" "m")
      - button: Close
        on: (state-set "closed" (str (app-close "worker")))
root:
  - mounts: apps
)");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  const auto click = [&](const char *label) {
    be.click_button = label;
    rt.render();
    rt.drain();
    be.click_button.clear();
  };
  click("Open");
  ASSERT_TRUE(pump_until(rt, [&] { return ival(app, "ui.shell.includes.worker.ticks") >= 1; }))
      << sval(app, "ui.shell.id");
  EXPECT_EQ(sval(app, "ui.shell.id"), "worker") << "its id from the file's name";
  EXPECT_EQ(sval(app, "ui.shell.apps.worker.uri"), w);
  click("Open");
  rt.render();
  EXPECT_EQ(rt.mounts().size(), 1u) << "picking it again finds it open";
  click("Open as");
  ASSERT_TRUE(pump_until(rt, [&] { return be.saw("text_line:for ada"); })) << be.dump();
  EXPECT_EQ(sval(app, "ui.shell.id2"), "ada");
  EXPECT_EQ(sval(app, "ui.shell.apps.ada.args.who"), "ada") << "its args: substituted";
  rt.run_program("(state-set \"bad\" (try (begin (app-open \"" + w +
                     "\" \"ada\" \"who\") \"opened\") (catch (TypeError e) \"refused\")))",
                 {});
  ASSERT_TRUE(pump_until(rt, [&] { return !sval(app, "ui.shell.bad").empty(); }));
  EXPECT_EQ(sval(app, "ui.shell.bad"), "refused");
  EXPECT_EQ(sval(app, "ui.shell.apps.ada.args.who"), "ada") << "a bad call keeps the entry's args";
  click("Meddler");
  ASSERT_TRUE(pump_until(rt, [&] { return !sval(app, "ui.shell.includes.m.tried").empty(); }));
  EXPECT_EQ(sval(app, "ui.shell.includes.m.tried"), "refused")
      << "a mounted document opens nothing without a grant";
  EXPECT_EQ(cvc::state::instance(app).findDescendant("ui.shell.apps.x"), nullptr);
  click("Close");
  ASSERT_TRUE(pump_until(rt, [&] { return mount_named(rt.mounts(), "worker") == nullptr; }));
  EXPECT_EQ(sval(app, "ui.shell.closed"), "#t");
  EXPECT_EQ(rt.mounts().size(), 2u) << "ada and m stay open";
  fs::remove_all(dir);
}

// allow: narrows what may be mounted; a refused URI is posted to the feed and its entry says why.
TEST(AriadneMounts, ARefusedUriIsPostedToTheFeed) {
  const TempPath dir("ariadne_mounts_allow");
  const fs::path ok = write_doc(dir, "allowed/worker.ari", kWorkerDoc);
  const fs::path no = write_doc(dir, "other/worker.ari", kWorkerDoc);
  const fs::path shell = write_doc(dir, "shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    allow: [allowed/]
)");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps.a.uri").value(ok.generic_string());
  tree("ui.shell.apps.b.uri").value(no.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return rt.mounts().size() == 2; }));
  const std::vector<Runtime::MountState> both = rt.mounts();
  const Runtime::MountState *a = mount_named(both, "a");
  const Runtime::MountState *b = mount_named(both, "b");
  ASSERT_TRUE(a && b);
  EXPECT_TRUE(a->mounted) << a->refused;
  EXPECT_FALSE(b->mounted);
  EXPECT_NE(b->refused.find("allow:"), std::string::npos) << b->refused;
  EXPECT_EQ(sval(app, "ui.shell.apps.b.status"), "refused");
  EXPECT_NE(sval(app, "ui.shell.apps.b.error").find("allow:"), std::string::npos);
  bool posted = false;
  for (const cvc::notification_entry &e : cvc::notifications(app))
    posted = posted || (e.text.find("Not opened") != std::string::npos &&
                        e.text.find("other") != std::string::npos);
  EXPECT_TRUE(posted) << "the refusal is in the feed";
  EXPECT_TRUE(live_under(app, "includes.b").empty()) << "nothing of it runs";
  // allow: from a key: a list of prefixes.
  tree("ui.shell.apps").removeChild("b");
  rt.render();
  fs::remove_all(dir);
}

// The requires: check at mount time: what a static load would fail or warn on refuses the mount,
// named; an optional entry the host lacks does not.
TEST(AriadneMounts, AnUnmetRequiresRefusesTheMount) {
  const TempPath dir("ariadne_mounts_requires");
  write_doc(dir, "needs_scene.ari",
            "meta: { name: S, min_libcvc: \"0.0.0\" }\nrequires: [gl.scene]\n");
  write_doc(dir, "calls.ari",
            "meta: { name: C, min_libcvc: \"0.0.0\" }\non_tick: (no-such-verb-xyz 1)\n");
  write_doc(dir, "optional.ari",
            "meta: { name: O, min_libcvc: \"0.0.0\" }\n"
            "requires: [{name: gl.scene, optional: true}]\n");
  write_doc(dir, "scene.ari",
            "meta: { name: Sc, min_libcvc: \"0.0.0\" }\n"
            "scene:\n  nodes:\n    - { id: box, type: box }\n");
  const fs::path shell = write_doc(dir, "shell.ari", kShellDoc);
  cvc::app app;
  AppRuntime art(app, "ui.shell"); // no scene adapter: no gl.scene
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  cvc::state &tree = cvc::state::instance(app);
  for (const char *n : {"needs_scene", "calls", "optional", "scene"})
    tree(std::string("ui.shell.apps.") + n + ".uri")
        .value((dir / (std::string(n) + ".ari")).generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return rt.mounts().size() == 4; }));
  const std::vector<Runtime::MountState> all = rt.mounts();
  const Runtime::MountState *s = mount_named(all, "needs_scene");
  const Runtime::MountState *c = mount_named(all, "calls");
  const Runtime::MountState *o = mount_named(all, "optional");
  const Runtime::MountState *sc = mount_named(all, "scene");
  ASSERT_TRUE(s && c && o && sc);
  EXPECT_FALSE(s->mounted);
  EXPECT_NE(s->refused.find("gl.scene"), std::string::npos) << s->refused;
  EXPECT_FALSE(c->mounted);
  EXPECT_NE(c->refused.find("no-such-verb-xyz"), std::string::npos) << c->refused;
  EXPECT_TRUE(o->mounted) << o->refused;
  EXPECT_FALSE(sc->mounted);
  EXPECT_NE(sc->refused.find("gl.scene"), std::string::npos) << sc->refused;
  fs::remove_all(dir);
}

// Hot reload: a mount's file that changed is parsed again; its on_tick: resident stays when its
// program did not change, and starts again when it did.
TEST(AriadneMounts, HotReloadKeepsTheResidentWhenItsProgramIsTheSame) {
  const TempPath dir("ariadne_mounts_reload");
  const fs::path worker = write_doc(dir, "worker.ari", kWorkerDoc);
  const fs::path shell = write_doc(dir, "shell.ari", kShellDoc);
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  cvc::state::instance(app)("ui.shell.apps.w.uri").value(worker.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return ival(app, "ui.shell.includes.w.ticks") >= 2; }));
  std::vector<cvc::state_exec::process_info> before = live_under(app, "includes.w");
  ASSERT_EQ(before.size(), 1u);
  const int resident = before[0].pid;
  const auto touch = [&](const std::string &text, int seconds) {
    std::ofstream(worker, std::ios::binary | std::ios::trunc) << text;
    fs::last_write_time(worker, fs::last_write_time(worker) + std::chrono::seconds(seconds));
  };
  std::string renamed = kWorkerDoc;
  renamed.replace(renamed.find("window: Worker"), 14, "window: Renamed");
  touch(renamed, 5);
  EXPECT_TRUE(art.reload_if_changed());
  ASSERT_TRUE(pump_until(rt, [&] { return be.saw_prefix("begin_window:Renamed"); })) << be.dump();
  const std::optional<cvc::state_exec::process_info> same =
      app.exec_scheduler().get_process_info(resident);
  ASSERT_TRUE(same.has_value());
  EXPECT_FALSE(cvc::state_exec::is_finished(same->status)) << "the same program: the same resident";
  EXPECT_EQ(ival(app, "ui.shell.includes.w.inits"), 1) << "a reload is no reopen";

  std::string retick = renamed;
  retick.replace(retick.find("\"ticks\" (str"), 7, "\"tocks\"");
  retick.replace(retick.find("(state-get \"ticks\")) 0 (state-get \"ticks\")"), 41,
                 "(state-get \"tocks\")) 0 (state-get \"tocks\")");
  touch(retick, 10);
  EXPECT_TRUE(art.reload_if_changed());
  ASSERT_TRUE(pump_until(rt, [&] { return ival(app, "ui.shell.includes.w.tocks") >= 2; }));
  const std::optional<cvc::state_exec::process_info> old =
      app.exec_scheduler().get_process_info(resident);
  EXPECT_TRUE(!old || cvc::state_exec::is_finished(old->status)) << "a new program: a new resident";
  EXPECT_EQ(live_under(app, "includes.w").size(), 1u);
  fs::remove_all(dir);
}

// §7.5 a mounted document's action caps are its outer document's to give. Its seed of
// /ariadne.limits.action_max_steps is written in its own scope, not at the application's root; the
// outer document gives it others with the entry's limits.<cap> leaves, and lets it set its own, up
// to a most, with limits.own_max.<cap>. No entry gets more than its outer document has, one the
// entry mounts itself included. The loop fits in 5000 steps and not in 100 (as in
// ActionCapsAreTreeSettingsAndChargeAsyncCalls); time is no cap here.
TEST(AriadneMounts, AnEntrysActionCapsAreItsOuterDocumentsToGive) {
  const TempPath dir("ariadne_mounts_caps");
  const fs::path child = write_doc(dir, "child.ari", R"(meta: { name: Child, min_libcvc: "0.0.0" }
state:
  /ariadne.limits.action_max_steps: 0
windows:
  - window: Child
    id: child
    children:
      - mounts: sub
)");
  const fs::path inner = write_doc(dir, "inner.ari", kWorkerDoc);
  const fs::path shell = write_doc(dir, "shell.ari", kShellDoc);
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  TrayBackend be;
  art.set_backend(be);
  cvc::state &tree = cvc::state::instance(app);
  tree("ariadne.limits.action_max_time").value(std::string("0"));
  tree("ariadne.limits.action_max_steps").value(std::string("100"));
  art.load(shell.string());
  Runtime &rt = art.runtime();
  tree("ui.shell.apps.c.uri").value(child.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "ui.shell.apps.c.status") == "open"; }))
      << sval(app, "ui.shell.apps.c.error");
  // How the loop ended ("" when it ran to its end) in the shell ("") or the entry named `as`.
  const auto ends = [&](const std::string &as) {
    const auto how = std::make_shared<std::string>("pending");
    const std::string loop =
        "(begin (set i 0) (while (< i 200) (set i (+ i 1))) (state-set \"r\" (str i)))";
    const auto done = [how](const std::string &h) { *how = h; };
    if (as.empty())
      rt.run_program(loop, done);
    else
      EXPECT_TRUE(rt.run_program_in_mount(as, loop, done)) << as;
    EXPECT_TRUE(pump_until(rt, [&] { return *how != "pending"; })) << as;
    return *how;
  };
  const auto finishes = [&](const std::string &as) { return ends(as).empty(); };
  const auto killed = [&](const std::string &as) {
    return ends(as).find("max_steps_exceeded") != std::string::npos;
  };

  // Its seed asked for no cap: that stays in its scope, and it runs under the shell's 100 steps.
  EXPECT_EQ(sval(app, "ariadne.limits.action_max_steps"), "100") << "not at the root";
  EXPECT_EQ(sval(app, "ui.shell.includes.c.ariadne.limits.action_max_steps"), "0");
  EXPECT_TRUE(killed(""));
  EXPECT_TRUE(killed("c"));

  // With no cap at the root, the entry has the shell's: none. The shell gives it 100.
  tree("ariadne.limits.action_max_steps").value(std::string("0"));
  EXPECT_TRUE(finishes(""));
  EXPECT_TRUE(finishes("c"));
  tree("ui.shell.apps.c.limits.action_max_steps").value(std::string("100"));
  EXPECT_TRUE(killed("c"));
  EXPECT_TRUE(finishes("")) << "the shell's own stay as they were";

  // The shell lets it set its own, up to 5000: what it asked for (none) is held to that.
  tree("ui.shell.apps.c.limits.own_max.action_max_steps").value(std::string("5000"));
  EXPECT_TRUE(finishes("c"));
  tree("ui.shell.apps.c.limits.own_max.action_max_steps").value(std::string("100"));
  EXPECT_TRUE(killed("c"));

  // Never more than the shell has, whatever its leaves give.
  tree("ui.shell.apps.c.limits.own_max.action_max_steps").value(std::string("5000"));
  tree("ui.shell.apps.c.limits.action_max_steps").value(std::string("5000"));
  tree("ariadne.limits.action_max_steps").value(std::string("100"));
  EXPECT_TRUE(killed("c"));

  // ... nor a mount of the entry's more than the entry has.
  tree("ui.shell.includes.c.sub.g.uri").value(inner.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] {
    return sval(app, "ui.shell.includes.c.sub.g.status") == "open";
  })) << sval(app, "ui.shell.includes.c.sub.g.error");
  tree("ui.shell.includes.c.sub.g.limits.action_max_steps").value(std::string("0"));
  EXPECT_TRUE(killed("g")) << "the entry's 100";
  tree("ariadne.limits.action_max_steps").value(std::string("0"));
  EXPECT_TRUE(finishes("g")) << "the entry's 5000 now";
  fs::remove_all(dir);
}

// A busy mount is held to its budget while the others run: its processes wait for the next frame
// once its steps are spent (never killed), the other's on_tick: runs every frame, and after a few
// seconds at its limit the shell's notice is posted, whose Allow more doubles its budget.
//
// Its steps alone hold it (no time limit), and few of them: each frame's pump stops at its own
// backstop (kPumpMaxSeconds, 0.1 s, half of it the thread's CPU time) whatever the mounts' budgets,
// and a mount the backstop cut short has not spent its budget, so it is not held that frame. A
// loaded Debug coverage runner fit 4000 to 5000 of the busy loop's steps in a pump, so a budget of
// 5000 was held some frames and not others there. 250, and the 500 Allow more makes it, fit
// several times over.
TEST(AriadneMounts, ABusyMountIsHeldToItsBudgetWhileTheOthersRun) {
  constexpr std::uint64_t kSteps = 250;
  const TempPath dir("ariadne_mounts_budget");
  const fs::path worker = write_doc(dir, "worker.ari", kWorkerDoc);
  const fs::path busy = write_doc(dir, "busy.ari", R"(meta: { name: Busy, min_libcvc: "0.0.0" }
on_tick: |
  (state-set "spins" (str (+ 1 (int (if (is-null (state-get "spins")) 0 (state-get "spins"))))))
  (set n 0)
  (while t (set n (+ n 1)))
)");
  const fs::path shell = write_doc(dir, "shell.ari", kShellDoc);
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  struct BudgetBackend : TrayBackend {
    std::string press; // a button whose label starts with it is clicked
    bool button(const char *l) override {
      MockBackend::button(l);
      return !press.empty() && std::string(l).rfind(press, 0) == 0;
    }
  } be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  double clock = 100.0; // a frame clock of the test's: a tenth of a second a frame
  rt.set_frame_clock(clock);
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps.busy.budget.steps").value(std::to_string(kSteps));
  tree("ui.shell.apps.busy.budget.time").value("0"); // steps alone: no wall clock decides it
  tree("ui.shell.apps.busy.uri").value(busy.generic_string());
  tree("ui.shell.apps.w.uri").value(worker.generic_string());
  const auto frame = [&] {
    clock += 0.1;
    rt.set_frame_clock(clock);
    rt.render();
    rt.drain();
  };
  ASSERT_TRUE(pump_until(rt, [&] {
    return ival(app, "ui.shell.includes.w.ticks") >= 1 &&
           ival(app, "ui.shell.includes.busy.spins") >= 1;
  }));
  const std::vector<cvc::state_exec::process_info> spinning = live_under(app, "includes.busy");
  ASSERT_EQ(spinning.size(), 1u);
  const int spinner = spinning[0].pid;
  const int ticks0 = ival(app, "ui.shell.includes.w.ticks");
  std::uint64_t most = 0;
  for (int i = 0; i < 20; ++i) {
    frame();
    const std::vector<Runtime::MountState> now = rt.mounts();
    const Runtime::MountState *b = mount_named(now, "busy");
    ASSERT_TRUE(b);
    most = std::max(most, b->steps);
  }
  EXPECT_GE(ival(app, "ui.shell.includes.w.ticks"), ticks0 + 15) << "the other runs every frame";
  const std::vector<Runtime::MountState> after = rt.mounts();
  const Runtime::MountState *b = mount_named(after, "busy");
  ASSERT_TRUE(b);
  EXPECT_TRUE(b->held);
  EXPECT_GE(b->holds, 10u) << "held every frame";
  EXPECT_LE(most, kSteps + 64u) << "a frame's steps are its budget's";
  EXPECT_GE(most, kSteps * 4 / 5) << "and it uses them";
  const std::optional<cvc::state_exec::process_info> still =
      app.exec_scheduler().get_process_info(spinner);
  ASSERT_TRUE(still.has_value());
  EXPECT_FALSE(cvc::state_exec::is_finished(still->status)) << "held, not killed";
  EXPECT_EQ(ival(app, "ui.shell.includes.busy.spins"), 1) << "still in its first tick's loop";
  EXPECT_EQ(sval(app, "ui.shell.ariadne.apps.busy.budget.held"), "1") << "the Processes view's";
  EXPECT_EQ(sval(app, "ui.shell.ariadne.apps.busy.budget.max_steps"), std::to_string(kSteps));

  // Over 3 seconds at its limit: the notice, once.
  for (int i = 0; i < 20; ++i)
    frame();
  int notices = 0;
  std::string on;
  for (const cvc::notification_entry &e : cvc::notifications(app))
    if (e.text.find("Busy is using all the time it is allowed") != std::string::npos) {
      ++notices;
      on = e.on;
    }
  EXPECT_EQ(notices, 1);
  EXPECT_FALSE(on.empty()) << "its click opens the choices";
  for (const cvc::notification_entry &e : cvc::notifications(app))
    EXPECT_EQ(e.text.find("Worker is using"), std::string::npos) << "the other is not at its limit";
  // The notice's choices: Allow more doubles its budget, kept in its entry.
  tree("ui.shell.tree._budgets.open").value("1");
  be.press = "Allow more";
  frame();
  be.press.clear();
  frame();
  EXPECT_EQ(ival(app, "ui.shell.apps.busy.budget.steps"), static_cast<int>(2 * kSteps));
  const std::vector<Runtime::MountState> doubled = rt.mounts();
  const Runtime::MountState *more = mount_named(doubled, "busy");
  ASSERT_TRUE(more);
  EXPECT_EQ(more->budget.steps, 2 * kSteps);
  // Quit stops it.
  be.press = "Quit";
  frame();
  be.press.clear();
  ASSERT_TRUE(pump_until(rt, [&] { return live_under(app, "includes.busy").empty(); }));
  EXPECT_GE(ival(app, "ui.shell.includes.w.ticks"), ticks0 + 30) << "the other still runs";
  fs::remove_all(dir);
}

// A mount's memory: its processes' heap shares, measured as they run and summed by the Runtime,
// past its budget.memory holds it (it is not killed), and the notice names its memory.
TEST(AriadneMounts, AMountPastItsMemoryIsHeld) {
  const TempPath dir("ariadne_mounts_memory");
  const fs::path hoard = write_doc(dir, "hoard.ari", R"(meta: { name: Hoard, min_libcvc: "0.0.0" }
on_tick: |
  (set big (collections.range 0 20000))
  (state-set "built" (str (length big)))
  (set n 0)
  (while #t (set n (+ n 1)))
)");
  const fs::path shell = write_doc(dir, "shell.ari", kShellDoc);
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  double clock = 100.0;
  rt.set_frame_clock(clock);
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps.h.budget.memory").value("100000");
  tree("ui.shell.apps.h.budget.steps").value("0"); // no limit on steps: its memory holds it
  tree("ui.shell.apps.h.budget.time").value("0");
  tree("ui.shell.apps.h.uri").value(hoard.generic_string());
  bool held = false;
  std::uint64_t memory = 0;
  for (int i = 0; i < 80 && !held; ++i) {
    clock += 0.1;
    rt.set_frame_clock(clock);
    rt.render();
    rt.drain();
    const std::vector<Runtime::MountState> now = rt.mounts();
    if (const Runtime::MountState *h = mount_named(now, "h")) {
      memory = h->memory;
      held = h->held && h->memory > 100000;
    }
  }
  EXPECT_TRUE(held) << "memory " << memory << [&] {
    std::string all;
    for (const std::string &w : rt.take_reactive_warnings())
      all += "; " + w;
    return all;
  }();
  EXPECT_EQ(sval(app, "ui.shell.includes.h.built"), "20000");
  const std::vector<cvc::state_exec::process_info> live = live_under(app, "includes.h");
  ASSERT_EQ(live.size(), 1u) << "held, not killed";
  EXPECT_GT(live[0].heap_memory, 100000u) << "its heap share, measured without a limit of its own";
  for (int i = 0; i < 40; ++i) {
    clock += 0.1;
    rt.set_frame_clock(clock);
    rt.render();
    rt.drain();
  }
  bool noticed = false;
  for (const cvc::notification_entry &e : cvc::notifications(app))
    noticed =
        noticed || e.text.find("Hoard is using all the memory it is allowed") != std::string::npos;
  EXPECT_TRUE(noticed);
  fs::remove_all(dir);
}

// docs/roadmap/ARIADNE_SHELL.md 4.3 (SH3): every mount with a scene, a mounts: entry as it opens
// and a load: as the document runs, is realized at its own sub-prefix through the host's adapter,
// and taken down as it closes; its data: is bound at its sub-prefix before its init: reads it; its
// world holds in the background as its entry, its slot or its load: says.
TEST(AriadneMounts, AMountsSceneIsRealizedAtItsSubPrefix) {
  const TempPath dir("ariadne_mounts_scenes");
  write_doc(dir, "table.json", "{\"rows\": 3}");
  const char *const scene_doc = R"(meta: { name: "{who}", min_libcvc: "0.0.0" }
data:
  table: { uri: table.json, as: json }
init: (state-set "seen" (if (is-null (state-get "data.table.status")) "no" "yes"))
scene:
  nodes:
    - { node: "box_{who}", source: { primitive: cube }, visible: show }
scenes:
  - scene: side
    nodes:
      - { node: ball, source: { primitive: sphere } }
)";
  const fs::path spin = write_doc(dir, "spin.ari", scene_doc);
  write_doc(dir, "shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - load: spin.ari
    as: st
    args: { who: st }
    in_background: hold
  - mounts: apps
    in_background: { bind: hold_all }
)");
  struct Realized {
    std::string id, sub, node;
    std::size_t scenes = 0;
  };
  struct RecordingScene : SceneAdapter {
    bool draws_mounts() const override { return true; }
    std::vector<Realized> realized;
    std::vector<std::string> cleared;
    std::map<std::string, bool> holds;
    void realize(const Scene &, const std::string &, std::vector<std::string> *) override {}
    bool realize_mount(const std::string &id, const Scene &scene, const std::vector<Scene> &scenes,
                       const std::string &sub, std::vector<std::string> *) override {
      realized.push_back(
          {id, sub, scene.nodes.empty() ? std::string() : scene.nodes[0].id, scenes.size()});
      return true;
    }
    void clear_mount(const std::string &id) override { cleared.push_back(id); }
    void hold_mount(const std::string &id, bool hold) override { holds[id] = hold; }
    void sync_visibility(cvc::app &) override {}
    void tick() override {}
    bool has(const std::string &id) const {
      return std::any_of(realized.begin(), realized.end(),
                         [&](const Realized &r) { return r.id == id; });
    }
  } scene;
  cvc::app app;
  AppRuntime art(app, "ui.shell", &scene);
  TrayBackend be;
  art.set_backend(be);
  art.load((dir / "shell.ari").string());
  Runtime &rt = art.runtime();
  cvc::state &tree = cvc::state::instance(app);
  const auto frame = [&] {
    rt.render();
    art.drain();
  };
  tree("ui.shell.apps.a.uri").value(spin.generic_string());
  tree("ui.shell.apps.a.args.who").value("a");
  tree("ui.shell.apps.b.uri").value(spin.generic_string());
  tree("ui.shell.apps.b.args.who").value("b");
  for (int i = 0;
       i < 40 && !(scene.has("ui.shell.includes.a") && scene.has("ui.shell.includes.b") &&
                   scene.has("ui.shell.includes.st"));
       ++i)
    frame();
  ASSERT_TRUE(scene.has("ui.shell.includes.a"));
  ASSERT_TRUE(scene.has("ui.shell.includes.b"));
  ASSERT_TRUE(scene.has("ui.shell.includes.st")) << "a load:'s scene too";
  for (const Realized &r : scene.realized) {
    EXPECT_EQ(r.sub, r.id) << "realized at its own sub-prefix";
    EXPECT_EQ(r.scenes, 1u) << "with its scenes:";
    EXPECT_EQ(r.node, "box_" + r.id.substr(r.id.rfind('.') + 1)) << "its own scene";
  }
  for (const char *who : {"a", "b", "st"}) {
    const std::string sub = std::string("ui.shell.includes.") + who;
    EXPECT_EQ(sval(app, (sub + ".ariadne.scene").c_str()), "1") << sub;
    EXPECT_EQ(sval(app, (sub + ".seen").c_str()), "yes") << sub << ": its data: before its init:";
    EXPECT_NE(tree.findDescendant(sub + ".data.table"), nullptr) << sub;
  }
  // In the background: the load: holds; the entries run until the slot's key says hold, and an
  // entry's own background wins over the slot's.
  EXPECT_TRUE(scene.holds["ui.shell.includes.st"]);
  EXPECT_FALSE(scene.holds["ui.shell.includes.a"]);
  tree("ui.shell.hold_all").value("1");
  tree("ui.shell.apps.b.background").value("run");
  frame();
  frame();
  EXPECT_TRUE(scene.holds["ui.shell.includes.a"]);
  EXPECT_FALSE(scene.holds["ui.shell.includes.b"]);
  // Closing one takes its scene down; the others stay.
  tree("ui.shell.apps").removeChild("a");
  for (int i = 0; i < 10 && scene.cleared.empty(); ++i)
    frame();
  ASSERT_EQ(scene.cleared.size(), 1u);
  EXPECT_EQ(scene.cleared[0], "ui.shell.includes.a");
  EXPECT_EQ(sval(app, "ui.shell.includes.a.ariadne.scene"), "0");
  frame();
  EXPECT_EQ(scene.cleared.size(), 1u) << "b and st stay";
  fs::remove_all(dir);
}

// Whether this build runs under ThreadSanitizer. The mounted worlds' tests step a Jolt world on
// Jolt's own job threads, in libJolt, which is not built with TSan: TSan cannot see that library's
// synchronization and reports its temp allocator as racing. The sanitizer lanes leave Jolt's
// worlds out (ariadne_scene_world_test is not among their suites), and so do these two tests.
#if defined(__SANITIZE_THREAD__)
#define CVC_RUNTIME_TEST_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define CVC_RUNTIME_TEST_TSAN 1
#endif
#endif
#if defined(CVC_RUNTIME_TEST_TSAN)
constexpr bool kUnderTsan = true;
#else
constexpr bool kUnderTsan = false;
#endif

// ARIADNE_WORLDS.md section 14 ("Headless first") for a mounted scene: on a host that draws no
// scene (ari), a load:'s scene is not drawn but its world runs, on a clock of its own at its
// sub-prefix (ARIADNE_SHELL.md 4.4), as the document's own world does there. A load: that holds in
// the background does not step, its scene being drawn nowhere; both clocks go with the document.
TEST(AriadneMounts, AHostThatDrawsNoSceneRunsAMountedScenesWorld) {
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt in this build";
  if (kUnderTsan)
    GTEST_SKIP() << "Jolt's job threads are not instrumented for TSan (see kUnderTsan)";
  const TempPath dir("ariadne_mounts_headless_world");
  write_doc(dir, "fall.ari", R"(meta: { name: Fall, min_libcvc: "0.0.0" }
scene:
  physics: {}
  nodes:
    - node: ground
      source: { box: { size: [10, 1, 10] } }
      body: static
    - node: crate
      source: { box: { size: [1, 1, 1] } }
      transform: { position: [0, 4, 0] }
      body: { mass: 10 }
)");
  write_doc(dir, "host.ari", R"(meta: { name: Host, min_libcvc: "0.0.0" }
root:
  - window: Main
  - load: fall.ari
    as: run
  - load: fall.ari
    as: held
    in_background: hold
)");
  write_doc(dir, "other.ari", "meta: { name: Other, min_libcvc: \"0.0.0\" }\nroot:\n  - text: x\n");
  cvc::app app;
  AppRuntime art(app, "ui"); // no scene adapter
  TrayBackend be;
  art.set_backend(be);
  art.load((dir / "host.ari").string());
  const auto tick = [&](const char *as) {
    return sval(app, (std::string("ui.includes.") + as + ".physics.stats.tick").c_str());
  };
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while ((tick("run").empty() || tick("run") == "0") &&
         std::chrono::steady_clock::now() < deadline) {
    art.runtime().render();
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_FALSE(tick("run").empty()) << "its world runs";
  EXPECT_NE(tick("run"), "0");
  EXPECT_TRUE(tick("held").empty() || tick("held") == "0")
      << "held, drawn nowhere: " << tick("held");
  EXPECT_TRUE(cvc::has_scene_clock(app, "ui.includes.run"));
  EXPECT_TRUE(cvc::has_scene_clock(app, "ui.includes.held"));
  EXPECT_EQ(sval(app, "ui.includes.run.ariadne.scene"), "0")
      << "not drawn: its window stays hidden";
  bool warned = false;
  for (const cvc::notification_entry &e : cvc::notifications(app))
    warned = warned || e.text.find("is not drawn") != std::string::npos;
  EXPECT_TRUE(warned);
  art.load((dir / "other.ari").string());
  EXPECT_FALSE(cvc::has_scene_clock(app, "ui.includes.run")) << "the clocks go with the document";
  EXPECT_FALSE(cvc::has_scene_clock(app, "ui.includes.held"));
  fs::remove_all(dir);
}

// A mounted document's world: block (ARIADNE_SHELL.md 4.3): its vehicles go to its scene as a
// document's own do, spawned by its world at its sub-prefix (<sub>.vehicles, <sub>.entities), here
// on a host that draws no scene.
TEST(AriadneMounts, AMountedDocumentsWorldBlockSpawnsItsVehicles) {
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt in this build";
  if (kUnderTsan)
    GTEST_SKIP() << "Jolt's job threads are not instrumented for TSan (see kUnderTsan)";
  const TempPath dir("ariadne_mounts_world_block");
  write_doc(dir, "cars.ari", R"(meta: { name: Cars, min_libcvc: "0.0.0" }
world:
  vehicles:
    archetypes:
      v: { plant: kinematic, vehicle: humvee, controllers: [nav@1, none] }
    start:
      - { archetype: v, at: [10, -10], heading: 90, controller: none }
      - { archetype: v, count: 3, name: car }
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [120, 120, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)");
  write_doc(dir, "host.ari", R"(meta: { name: Host, min_libcvc: "0.0.0" }
root:
  - window: Main
  - load: cars.ari
    as: cars
)");
  cvc::app app;
  AppRuntime art(app, "ui"); // no scene adapter: its world runs undrawn
  TrayBackend be;
  art.set_backend(be);
  art.load((dir / "host.ari").string());
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (sval(app, "ui.includes.cars.entities.count") != "4" &&
         std::chrono::steady_clock::now() < deadline) {
    art.runtime().render();
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(sval(app, "ui.includes.cars.entities.count"), "4")
      << "its start: vehicles, at its sub-prefix; archetypes: "
      << sval(app, "ui.includes.cars.vehicles.archetypes.count");
  EXPECT_EQ(sval(app, "ui.entities.count"), "") << "not the document's own";
  fs::remove_all(dir);
}

// OW7g (ARIADNE_WORLDS.md §18.11): a mounted document's world that a headless runtime runs (no
// adapter draws it) goes in a local holon of its own in the runtime's mode (set_world_holon), on
// its own clock at its sub-prefix: stepped in drain() where follow() was, or on a thread of its own
// between drains. The same vehicles as the plain follow, bit for bit, and the same keys at its
// sub-prefix, stepped through its clock's own step key; the host's document has no world of its
// own.
TEST(AriadneMounts, AHeadlessRuntimeStepsAMountedWorldInAHolonOfItsOwn) {
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt in this build";
  if (kUnderTsan)
    GTEST_SKIP() << "Jolt's job threads are not instrumented for TSan (see kUnderTsan)";
  const TempPath dir("ariadne_mounts_world_holon");
  write_doc(dir, "fleet.ari", R"(meta: { name: Fleet, min_libcvc: "0.0.0" }
world:
  vehicles:
    archetypes:
      humvee: { vehicle: humvee, controllers: [nav@1, none] }
    start:
      - { fleet: kin, archetype: humvee, plant: kinematic, count: 12, spawn: opposed, seed: 3,
          rally: { count: 4 }, policy: builtin, keys: all }
      - { fleet: rig, archetype: humvee, plant: jolt, count: 3, seed: 5, policy: builtin,
          keys: summary }
scene:
  clock: { paused: true }
  physics: {}
  world: { source: square, cell: 4 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [400, 400, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)");
  write_doc(dir, "host.ari", R"(meta: { name: Host, min_libcvc: "0.0.0" }
root:
  - window: Main
  - load: fleet.ari
    as: fleet
)");
  const std::string sub = "ui.includes.fleet";
  using wh = AppRuntime::world_holon;
  struct result {
    std::vector<entity_info> ents;
    std::string x;
    std::uint64_t steps = 0;
  };
  const auto go = [&](wh m) {
    result r;
    cvc::app app;
    AppRuntime art(app, "ui"); // no scene adapter: its world runs undrawn
    TrayBackend be;
    art.set_backend(be);
    art.set_world_holon(m);
    art.load((dir / "host.ari").string());
    SceneWorld *w = nullptr;
    for (int i = 0; i < 100 && !(w = art.mount_world(sub)); ++i) {
      art.runtime().render();
      art.drain(); // the mount opens, its world anchors on its clock and its holon is made
    }
    if (!w || !w->vehicles()) {
      ADD_FAILURE() << "no mounted world";
      return r;
    }
    EXPECT_EQ(art.scene_world(), nullptr) << "the host's document has none of its own";
    EXPECT_EQ(art.running_worker(), nullptr);
    world_worker *ww = art.mount_worker(sub);
    EXPECT_EQ(ww != nullptr, m != wh::none);
    if (ww) {
      EXPECT_EQ(ww->threaded(), m == wh::thread && world_worker::available());
      EXPECT_TRUE(w->deferred());
    }
    const std::string key =
        sub + ".entities." + std::to_string(w->vehicles()->entities().at(0).id) + ".x";
    for (int i = 0; i < 20; ++i) {
      write<long long>(app, sub + ".sim.step",
                       read_or<long long>(app, sub + ".sim.step", 0) +
                           static_cast<long long>(cvc::kSimTickQuanta));
      art.runtime().render();
      art.drain();
      if (ww && ww->threaded())
        EXPECT_TRUE(ww->wait_caught_up(60.0)) << ww->error();
    }
    art.drain(); // what a holon's thread ran is published by the next drain
    r.x = read_or<std::string>(app, key, "");
    {
      const world_worker::frame_lock held = ww ? ww->lock() : world_worker::frame_lock{};
      r.ents = w->vehicles()->entities();
      if (ww) {
        EXPECT_EQ(ww->error(), "");
        r.steps = ww->steps();
        EXPECT_EQ(ww->local_holon().tick(), cvc::scene_clock(app, sub).tick());
      }
    }
    if (ww) {
      art.set_world_holon(wh::none); // its holon goes; its world back on the drain
      EXPECT_EQ(art.mount_worker(sub), nullptr);
      EXPECT_FALSE(w->deferred());
    }
    return r;
  };
  const result plain = go(wh::none);
  ASSERT_EQ(plain.ents.size(), 15u);
  EXPECT_NE(plain.x, "");
  std::vector<std::pair<const char *, wh>> holons = {{"frame", wh::frame}};
  if (world_worker::available())
    holons.push_back({"thread", wh::thread});
  for (const auto &[name, m] : holons) {
    const result got = go(m);
    ASSERT_EQ(got.ents.size(), plain.ents.size()) << name;
    for (std::size_t i = 0; i < plain.ents.size(); ++i) {
      const entity_info &a = plain.ents[i], &b = got.ents[i];
      EXPECT_EQ(a.id, b.id) << name;
      EXPECT_EQ(a.x, b.x) << name << " " << a.id; // bit for bit
      EXPECT_EQ(a.y, b.y) << name << " " << a.id;
      EXPECT_EQ(a.yaw, b.yaw) << name << " " << a.id;
      EXPECT_EQ(a.speed, b.speed) << name << " " << a.id;
    }
    EXPECT_EQ(got.x, plain.x) << name;
    EXPECT_EQ(got.steps, 20u * cvc::kSimTickQuanta) << name;
  }
  fs::remove_all(dir);
}

// A load: under repeat: (ARIADNE_SHELL.md 4.3): each instance's scene is a mount of its own at its
// instance's scope, realized as the instance appears and taken down as it goes; its scene window,
// in that instance's tree, shows once its scene is drawn.
TEST(AriadneMounts, ARepeatedLoadsInstancesEachHaveAScene) {
  const TempPath dir("ariadne_mounts_repeated_scene");
  write_doc(dir, "spin.ari", R"(meta: { name: Spinner, min_libcvc: "0.0.0" }
scene:
  nodes:
    - { node: box, source: { primitive: cube } }
)");
  write_doc(dir, "host.ari", R"(meta: { name: Host, min_libcvc: "0.0.0" }
root:
  - window: Main
  - load: spin.ari
    as: cell
    repeat: (int (state-get "n"))
)");
  struct Live : SceneAdapter {
    std::set<std::string> live;
    bool draws_mounts() const override { return true; }
    void realize(const Scene &, const std::string &, std::vector<std::string> *) override {}
    bool realize_mount(const std::string &id, const Scene &, const std::vector<Scene> &,
                       const std::string &, std::vector<std::string> *) override {
      live.insert(id);
      return true;
    }
    void clear_mount(const std::string &id) override { live.erase(id); }
    void sync_visibility(cvc::app &) override {}
    void tick() override {}
  } scene;
  cvc::app app;
  cvc::state::instance(app)("ui.n").value("3");
  AppRuntime art(app, "ui", &scene);
  TrayBackend be;
  art.set_backend(be);
  art.load((dir / "host.ari").string());
  const auto frames = [&] {
    for (int i = 0; i < 4; ++i) {
      art.runtime().render();
      art.drain();
    }
  };
  frames();
  EXPECT_EQ(scene.live, (std::set<std::string>{"ui.includes.cell.0", "ui.includes.cell.1",
                                               "ui.includes.cell.2"}));
  EXPECT_EQ(sval(app, "ui.includes.cell.1.ariadne.scene"), "1");
  cvc::state::instance(app)("ui.n").value("1");
  frames();
  EXPECT_EQ(scene.live, (std::set<std::string>{"ui.includes.cell.0"}));
  EXPECT_EQ(sval(app, "ui.includes.cell.2.ariadne.scene"), "0") << "taken down with its instance";
  fs::remove_all(dir);
}

// docs/roadmap/ARIADNE_SHELL.md 4.3 (SH3) on a host that draws no mounted scene (ari's terminals,
// with no scene adapter; an adapter whose realize_mount says no): a load:'s scene is not drawn,
// with a warning, its scene window stays hidden, and the Windows menu does not offer it. Where
// the scene is drawn, the menu lists it under the application's name.
TEST(AriadneMounts, AHostThatDrawsNoSceneListsNoSceneWindow) {
  const TempPath dir("ariadne_mounts_no_scene");
  write_doc(dir, "spin.ari", R"(meta: { name: Spinner, min_libcvc: "0.0.0" }
scene:
  nodes:
    - { node: box, source: { primitive: cube } }
)");
  const fs::path host = write_doc(dir, "host.ari", R"(meta: { name: Host, min_libcvc: "0.0.0" }
root:
  - window: Main
  - load: spin.ari
    as: sp
)");
  struct Drawn : SceneAdapter {
    bool draws = false;
    bool draws_mounts() const override { return draws; }
    void realize(const Scene &, const std::string &, std::vector<std::string> *) override {}
    bool realize_mount(const std::string &, const Scene &, const std::vector<Scene> &,
                       const std::string &, std::vector<std::string> *) override {
      return draws;
    }
    void sync_visibility(cvc::app &) override {}
    void tick() override {}
  };
  struct Case {
    const char *what;
    bool adapter, draws;
  };
  for (const Case c : {Case{"no scene adapter (ari)", false, false},
                       Case{"an adapter that draws no mounted scene", true, false},
                       Case{"an adapter that draws it", true, true}}) {
    SCOPED_TRACE(c.what);
    Drawn scene;
    scene.draws = c.draws;
    cvc::app app;
    AppRuntime art(app, "ui", c.adapter ? &scene : nullptr);
    TrayBackend be;
    art.set_backend(be);
    art.load((dir / "host.ari").string());
    for (int i = 0; i < 4; ++i) {
      be.log.clear();
      art.runtime().render();
      art.drain();
    }
    be.log.clear();
    art.runtime().render(); // a frame after the mount's scene was settled
    EXPECT_EQ(sval(app, "ui.includes.sp.ariadne.scene"), c.draws ? "1" : "0");
    EXPECT_TRUE(be.saw("toggle:Main")) << be.dump();
    EXPECT_EQ(be.saw("toggle:Spinner"), c.draws) << be.dump();
    if (!c.adapter) {
      bool warned = false;
      for (const std::string &w : art.runtime().take_reactive_warnings())
        warned = warned || w.find("this host draws no scene") != std::string::npos;
      for (const cvc::notification_entry &e : cvc::notifications(app))
        warned = warned || e.text.find("this host draws no scene") != std::string::npos;
      EXPECT_TRUE(warned) << "the scene is ignored aloud";
    }
  }
  fs::remove_all(dir);
}

// ARIADNE_SHELL.md 4.12 (SH15): a mounts: entry's document whose scene is optional (it lists
// gl.scene as optional) opens on a host that draws no scene (ari), without its scene; one that
// does not say so is refused there, naming gl.scene, as before.
TEST(AriadneMounts, AnOptionalSceneOpensWithoutItWhereNoSceneIsDrawn) {
  const TempPath dir("ariadne_mounts_optional_scene");
  const char *const scene = "scene:\n  nodes:\n    - { node: box, source: { primitive: cube } }\n";
  write_doc(dir, "needs.ari",
            std::string("meta: { name: Needs, min_libcvc: \"0.0.0\" }\n") +
                "init: (state-set \"inits\" \"1\")\nroot:\n  - window: Needs\n" + scene);
  write_doc(dir, "copes.ari",
            std::string("meta: { name: Copes, min_libcvc: \"0.0.0\" }\n") +
                "requires: [{name: gl.scene, optional: true}]\n"
                "init: (state-set \"inits\" (if (has? \"gl.scene\") \"scene\" \"none\"))\n"
                "root:\n  - window: Copes\n" +
                scene);
  const fs::path shell = write_doc(dir, "shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
)");
  cvc::app app;
  AppRuntime art(app, "ui"); // no scene adapter: ari's terminals
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.apps.needs.uri").value((dir / "needs.ari").generic_string());
  tree("ui.apps.copes.uri").value((dir / "copes.ari").generic_string());
  const auto settled = [&](const char *as) {
    const std::string s = sval(app, (std::string("ui.apps.") + as + ".status").c_str());
    return s == "open" || s == "refused";
  };
  for (int i = 0; i < 200 && !(settled("needs") && settled("copes")); ++i) {
    art.runtime().render();
    art.drain();
  }
  EXPECT_EQ(sval(app, "ui.apps.needs.status"), "refused");
  EXPECT_NE(sval(app, "ui.apps.needs.error").find("gl.scene"), std::string::npos)
      << sval(app, "ui.apps.needs.error");
  EXPECT_EQ(sval(app, "ui.includes.needs.inits"), "") << "nothing of it ran";
  ASSERT_EQ(sval(app, "ui.apps.copes.status"), "open") << sval(app, "ui.apps.copes.error");
  EXPECT_EQ(sval(app, "ui.includes.copes.inits"), "none") << "(has? \"gl.scene\") tells it";
  for (int i = 0; i < 3; ++i) {
    be.log.clear();
    art.runtime().render();
    art.drain();
  }
  EXPECT_NE(sval(app, "ui.includes.copes.ariadne.scene"), "1") << "its scene window stays hidden";
  fs::remove_all(dir);
}

// The budget defaults (Runtime::default_mount_budget) settled against the shipped examples
// (docs/roadmap/ARIADNE_SHELL.md 4.11): every example document, mounted in a shell as a catalog
// application (the local principal), runs 60 frames, and none is held to its budget. Its busiest
// frame's steps and seconds are printed: the numbers ARIADNE.md §6.8 cites. A stub scene adapter
// that says it draws mounted scenes lets the documents with a scene mount (it draws none, so
// theirs is not drawn; their programs run). A document this host refuses (it needs the network, a
// player, a relay) is listed, and counts as not held.
//
// Each entry's budget.time is 0, so a hold is its steps' or its memory's, both held to the
// defaults in every build. Its seconds are wall-clock time, which a loaded machine stretches
// without bound while it runs something else: at twice as many busy threads as cores, an optimized
// build's frames of under a millisecond took up to 184 ms now and then. So they are judged apart,
// in an optimized build (the one the default is settled for): every frame but its kSpikes busiest
// within the default. A Debug coverage build's are printed, not checked: a loaded runner spent 9.5
// to 28.6 ms in nav_fleet_swarm's busiest frame there, around the 25 ms default.
TEST(AriadneMounts, TheShippedExamplesKeepWithinTheLocalBudget) {
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define CVC_MOUNTS_TEST_SANITIZED 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define CVC_MOUNTS_TEST_SANITIZED 1
#endif
  // By the optimizer, not NDEBUG, which a Debug build can define; a sanitizer's steps cost more.
#if (defined(__OPTIMIZE__) || (defined(_MSC_VER) && !defined(_DEBUG))) &&                          \
    !defined(CVC_MOUNTS_TEST_SANITIZED)
  constexpr bool kTimed = true;
#else
  constexpr bool kTimed = false;
#endif
  constexpr std::size_t kSpikes = 5; // frames of 60 a loaded machine may stretch (2 seen)
  const fs::path root = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
  const fs::path docs = root / "examples" / "ariadne" / "documents";
  if (!fs::exists(docs))
    GTEST_SKIP() << "examples not found at " << docs.string();
  struct StubScene : SceneAdapter {
    bool draws_mounts() const override { return true; } // so the documents with a scene mount
    void realize(const Scene &, const std::string &, std::vector<std::string> *) override {}
    void sync_visibility(cvc::app &) override {}
    void tick() override {}
  } scene;
  std::vector<fs::path> examples;
  for (const fs::path &dir : {docs, docs / "apps", root / "examples" / "ariadne" / "terminal"})
    for (const auto &e : fs::directory_iterator(dir))
      if (e.path().extension() == ".ari")
        examples.push_back(e.path());
  std::sort(examples.begin(), examples.end());
  ASSERT_GE(examples.size(), 20u);
  const TempPath dir("ariadne_mounts_examples");
  std::string catalog;
  for (const fs::path &p : examples)
    catalog += "      - \"" + p.generic_string() + "\"\n";
  const fs::path shell = write_doc(dir, "shell.ari",
                                   "meta: { name: Shell, min_libcvc: \"0.0.0\" }\n"
                                   "root:\n  - mounts: apps\n    catalog:\n" +
                                       catalog);
  cvc::app app;
  AppRuntime art(app, "ui.shell", &scene);
  art.add_component_path((root / "src" / "cvc" / "ariadne").string());
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  cvc::state &tree = cvc::state::instance(app);
  std::map<std::string, std::string> names; // id -> file
  for (const fs::path &p : examples) {
    std::string id;
    for (const char c : p.stem().string())
      id.push_back(std::isalnum(static_cast<unsigned char>(c)) ? c : '_');
    if (names.count(id))
      id += "_2";
    names[id] = p.filename().string();
    tree("ui.shell.apps." + id + ".budget.time").value("0"); // its seconds are judged below
    tree("ui.shell.apps." + id + ".uri").value(p.generic_string());
  }
  struct Most {
    std::uint64_t steps = 0;
    double time = 0.0;
    std::uint64_t memory = 0;
    bool held = false;
    std::vector<double> times; // each frame's seconds
  };
  std::map<std::string, Most> most;
  for (int frame = 0; frame < 60; ++frame) {
    rt.render();
    rt.drain();
    for (const Runtime::MountState &m : rt.mounts()) {
      Most &x = most[m.as];
      x.steps = std::max(x.steps, m.steps);
      x.time = std::max(x.time, m.time);
      x.times.push_back(m.time);
      x.memory = std::max(x.memory, m.memory);
      x.held = x.held || m.held || m.holds > 0;
    }
  }
  const Runtime::MountBudget local = Runtime::default_mount_budget("local");
  std::uint64_t top_steps = 0;
  double top_time = 0.0;
  double top_usual = 0.0;
  std::cout
      << "example                          principal  steps/frame  ms/frame  ms/usual  memory\n";
  for (const Runtime::MountState &m : rt.mounts()) {
    const Most &x = most[m.as];
    if (!m.mounted) {
      std::cout << "  " << names[m.as] << ": refused here (" << m.refused.substr(0, 90) << ")\n";
      continue;
    }
    EXPECT_EQ(m.principal, "local") << names[m.as] << " is in the catalog";
    EXPECT_FALSE(x.held) << names[m.as] << " was held to its budget: " << x.steps << " steps, "
                         << x.memory << " bytes at most";
    EXPECT_LT(x.steps, local.steps / 4) << names[m.as] << ": a quarter of the default at most";
    std::vector<double> times = x.times; // the busiest first
    std::sort(times.rbegin(), times.rend());
    const double usual = times.size() > kSpikes ? times[kSpikes] : 0.0;
    if (kTimed)
      EXPECT_LT(usual, local.time) << names[m.as] << ": every frame but its " << kSpikes
                                   << " busiest within the default (busiest " << x.time << " s)";
    top_steps = std::max(top_steps, x.steps);
    top_time = std::max(top_time, x.time);
    top_usual = std::max(top_usual, usual);
    char line[256];
    std::snprintf(line, sizeof line, "  %-30s %-9s %10llu  %8.3f  %8.3f  %llu\n",
                  names[m.as].c_str(), m.principal.c_str(),
                  static_cast<unsigned long long>(x.steps), x.time * 1e3, usual * 1e3,
                  static_cast<unsigned long long>(x.memory));
    std::cout << line;
  }
  std::cout << "busiest: " << top_steps << " steps, " << top_time * 1e3 << " ms in a frame, "
            << top_usual * 1e3 << " ms in all but " << kSpikes << " (local: " << local.steps
            << " steps, " << local.time * 1e3
            << (kTimed ? " ms)\n" : " ms; seconds not checked in this build)\n");
  fs::remove_all(dir);
}

// The shell component (components/shell.ari) on the SH1 catalog, as the tmux run drives it on a
// terminal (src/ari/tests/shell_tmux_test.sh), with a mock backend in place of FTXUI: --open
// opens two catalog entries at start, the Counter's menu joins the bar and its window shows, the
// Launcher lists the three, Close frees one, and Open brings it back as it was.
TEST(AriadneComponents, ShellOpensItsCatalogOnDemand) {
  const fs::path root = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
  const fs::path shell = root / "src" / "cvc" / "ariadne" / "components" / "shell.ari";
  const fs::path catalog = root / "examples" / "ariadne" / "documents" / "shell_apps.json";
  if (!fs::exists(shell) || !fs::exists(catalog))
    GTEST_SKIP() << "sources not found at " << shell.string();
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  art.add_component_path((root / "src" / "cvc" / "ariadne").string());
  TrayBackend be;
  art.set_backend(be);
  art.set_document_args({"--catalog", catalog.string(), "--open", "counter,json_feed"},
                        "ari run shell.ari", true);
  const std::vector<std::string> warnings = art.load(shell.string());
  for (const std::string &w : warnings)
    ADD_FAILURE() << "load warning: " << w;
  Runtime &rt = art.runtime();
  ASSERT_TRUE(pump_until(rt,
                         [&] {
                           return peek(app, "ui.shell.shell.apps.counter.status") == "open" &&
                                  peek(app, "ui.shell.shell.apps.json_feed.status") == "open";
                         }))
      << "catalog " << data_status(app, "ui.shell.data.catalog") << ", indexed "
      << sval(app, "ui.shell.shell.indexed") << ", entries " << sval(app, "ui.shell.shell.catalog")
      << ", open " << sval(app, "ui.shell.args.open") << "; counter "
      << peek(app, "ui.shell.shell.apps.counter.error") << "; warnings: " << [&] {
           std::string all;
           for (const std::string &w : rt.take_reactive_warnings())
             all += w + "; ";
           for (const cvc::notification_entry &e : cvc::notifications(app))
             all += e.text + "; ";
           if (cvc::state *apps = cvc::state::instance(app).findDescendant("ui.shell.shell.apps"))
             for (const std::string &c : apps->childNames())
               all += c + "(" + peek(app, "ui.shell.shell.apps." + c + ".status") + ") ";
           return all;
         }();
  EXPECT_EQ(sval(app, "ui.shell.shell.catalog"), "3");
  EXPECT_EQ(sval(app, "ui.shell.shell.catalog.2.title"), "Counter");
  EXPECT_EQ(peek(app, "ui.shell.shell.apps.counter.principal"), "local") << "the catalog's";
  EXPECT_EQ(peek(app, "ui.shell.shell.apps.counter.catalog"), "1") << "shell-open flags it";
  be.log.clear();
  rt.render();
  EXPECT_TRUE(be.saw("begin_menu:Counter")) << "its menu joins the bar\n" << be.dump();
  EXPECT_TRUE(be.saw("begin_menu:JSON feed")) << "an application without a bar has a menu too";
  EXPECT_TRUE(be.saw_prefix("begin_window:Count")) << be.dump();
  EXPECT_TRUE(be.saw_prefix("begin_window:Feed"));
  EXPECT_TRUE(be.saw_prefix("begin_window:Launcher"));
  EXPECT_TRUE(be.saw("menu_action:Tray demo")) << "the Apps menu lists the catalog by title\n"
                                               << be.dump();
  EXPECT_EQ(sval(app, "ui.shell.includes.counter.count"), "0") << "its init: ran";
  // Its menu's Add one, run in its scope.
  be.pick = "Add one";
  rt.render();
  rt.drain();
  be.pick.clear();
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "ui.shell.includes.counter.count") == "1"; }));
  // The Launcher's Close on the Counter's row (shell-close 2): freed, its state kept.
  std::string how = "running";
  art.run_program("(shell-close 2)", [&](const std::string &h) { how = h; });
  ASSERT_TRUE(pump_until(rt, [&] { return mount_named(rt.mounts(), "counter") == nullptr; }))
      << how;
  be.log.clear();
  rt.render();
  EXPECT_FALSE(be.saw("begin_menu:Counter")) << "closed: its menu went";
  // The Apps menu's Counter opens it again, as it was.
  be.pick = "Counter";
  rt.render();
  rt.drain();
  be.pick.clear();
  ASSERT_TRUE(
      pump_until(rt, [&] { return peek(app, "ui.shell.shell.apps.counter.status") == "open"; }));
  EXPECT_EQ(sval(app, "ui.shell.includes.counter.count"), "1") << "resumed with its state";
}

// ---- docs/roadmap/ARIADNE_SHELL.md 4.9 (SH10): menu items' icons and the shell's Apps menu ------

namespace {

// The tray mock as a backend that draws icons in its menus (menu.icon), each a line `px` tall:
// every menu_item_with is logged "menu_icon:<label>|<icon>|<letter>", and each published picture
// is kept by its name.
struct IconBackend : TrayBackend {
  bool icons = true;
  int px = 20;
  std::map<std::string, cvc::image> images;
  Capabilities capabilities() const override {
    Capabilities c = TrayBackend::capabilities();
    c.menu_icon = icons;
    return c;
  }
  int menu_icon_px() const override { return icons ? px : 0; }
  bool menu_item_with(const char *label, const MenuItemLook &look) override {
    rec(std::string("menu_icon:") + label + "|" + look.icon + "|" + look.letter);
    return !pick.empty() && std::string(label).rfind(pick, 0) == 0;
  }
  bool begin_menu_with(const char *label, const MenuItemLook &look) override { // SH19 a row's
    rec(std::string("menu_icon:") + label + "|" + look.icon + "|" + look.letter);
    return TrayBackend::begin_menu(label);
  }
  void set_image(const std::string &name, const cvc::image &img) override {
    TrayBackend::set_image(name, img);
    images[name] = img;
  }
  // "<icon>|<letter>" as `label` was last drawn with one ("" when it never was).
  std::string look_of(const std::string &label) const {
    const std::string p = "menu_icon:" + label + "|";
    for (auto it = log.rbegin(); it != log.rend(); ++it)
      if (it->rfind(p, 0) == 0)
        return it->substr(p.size());
    return std::string();
  }
  // The colour at the middle of the picture `label` was last drawn with: "r,g,b", or "".
  std::string colour_of(const std::string &label) const {
    const std::string look = look_of(label);
    const auto it = images.find(look.substr(0, look.find('|')));
    if (it == images.end() || it->second.empty() || it->second.channels() < 3)
      return std::string();
    const cvc::image &img = it->second;
    const unsigned char *p = img.data() + (static_cast<std::size_t>(img.height() / 2) *
                                               static_cast<std::size_t>(img.width()) +
                                           static_cast<std::size_t>(img.width() / 2)) *
                                              static_cast<std::size_t>(img.channels());
    return std::to_string(p[0]) + "," + std::to_string(p[1]) + "," + std::to_string(p[2]);
  }
};

// A square PNG of one colour, `px` wide, at `path`.
void write_square_png(const fs::path &path, int px, unsigned char r, unsigned char g,
                      unsigned char b) {
  cvc::image img(px, px, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
  unsigned char *p = img.data();
  for (int i = 0; i < px * px; ++i) {
    p[4 * i] = r;
    p[4 * i + 1] = g;
    p[4 * i + 2] = b;
    p[4 * i + 3] = 255;
  }
  fs::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary) << cvc::encode_png(img);
}

std::string file_uri(const fs::path &p) {
  return "file://" + p.lexically_normal().generic_string();
}

} // namespace

// A menu item's icon on a backend that draws them: of a set, the smallest at least the menu's
// line, else the largest; a set with none (written empty, or a key nothing wrote yet) its label's
// first letter; a published picture by its name. A set written by a program at the bound key is
// drawn once it is there. Without menu.icon, every item is its label alone.
TEST(AriadneMenuIcons, TheIconThatFitsTheLineIsDrawnElseTheLetter) {
  const TempPath dir("ariadne_menu_icons");
  write_square_png(dir / "icons" / "small-16.png", 16, 0, 200, 0);  // green
  write_square_png(dir / "icons" / "medium-32.png", 32, 0, 0, 200); // blue
  write_square_png(dir / "icons" / "large-64.png", 64, 200, 0, 0);  // red
  const fs::path doc = write_doc(dir, "menu.ari", R"(meta: { name: Menu, min_libcvc: "0.0.0" }
menubar:
  - menu: Apps
    items:
      - menu_item: Counter
        icon:
          - { src: icons/small-16.png, size: 16 }
          - { src: icons/medium-32.png, size: 32 }
          - { src: icons/large-64.png, size: 64 }
        on: (state-set "picked" "counter")
      - menu_item: tray demo
        icon: []
        on: (state-set "picked" "tray")
      - menu_item: Bound
        icon:
          bind: apps.bound.icons
        on: (state-set "picked" "bound")
      - menu_item: Published
        icon: pub_pic
        on: (state-set "picked" "pub")
      - menu_item: Plain
        on: (state-set "picked" "plain")
)");
  cvc::app app;
  AppRuntime art(app, "ui.icons");
  IconBackend be;
  art.set_backend(be);
  for (const std::string &w : art.load(doc.string()))
    ADD_FAILURE() << "load warning: " << w;
  Runtime &rt = art.runtime();
  ASSERT_TRUE(pump_until(rt, [&] { return !be.colour_of("Counter").empty(); }))
      << be.look_of("Counter") << "\n"
      << be.dump();
  EXPECT_EQ(be.colour_of("Counter"), "0,0,200") << "a 20 px line: the 32 px icon, scaled down";
  EXPECT_EQ(be.look_of("tray demo"), "|T") << "no icon: its first letter";
  EXPECT_EQ(be.look_of("Bound"), "|B") << "nothing at its key yet: its letter";
  EXPECT_EQ(be.look_of("Published"), "pub_pic|") << "a published picture, by its name";
  EXPECT_TRUE(be.saw("menu_action:Plain")) << "an item without icon: is drawn as it always was";
  EXPECT_EQ(be.look_of("Plain"), "");

  // A program writes the bound set (as the shell does from (app-info URI)): one 16 px icon, which
  // is the largest there is, scaled up to the line.
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.icons.apps.bound.icons.0.src").value(file_uri(dir / "icons" / "small-16.png"));
  tree("ui.icons.apps.bound.icons.0.size").value("16");
  EXPECT_TRUE(pump_until(rt, [&] { return be.colour_of("Bound") == "0,200,0"; }))
      << be.look_of("Bound");

  // A display at a larger scale: a 64 px line takes the 64 px icon.
  be.px = 64;
  EXPECT_TRUE(pump_until(rt, [&] { return be.colour_of("Counter") == "200,0,0"; }))
      << be.look_of("Counter");

  // A backend that draws no pictures in a menu (a terminal): the names alone.
  be.icons = false;
  be.log.clear();
  rt.render();
  EXPECT_TRUE(be.saw("menu_action:Counter")) << be.dump();
  EXPECT_TRUE(be.saw("menu_action:tray demo"));
  EXPECT_FALSE(be.saw_prefix("menu_icon:"));

  // An item with an icon runs as any other.
  be.icons = true;
  be.pick = "Counter";
  rt.render();
  rt.drain();
  be.pick.clear();
  EXPECT_TRUE(pump_until(rt, [&] { return sval(app, "ui.icons.picked") == "counter"; }));
  fs::remove_all(dir);
}

// The shell's Apps menu (components/shell.ari, SH10): each catalog entry with its document's icon,
// read from its meta: without running it ((app-info URI)), and a tile with its first letter for one
// with none; an application opened from elsewhere (--open naming a document, not a slug) listed
// under a separator while it runs and gone when it closes; and an open one is its menu (SH19),
// whose Bring to front raises its windows.
TEST(AriadneComponents, TheShellsAppsMenuShowsIconsAndAppsFromElsewhere) {
  const fs::path root = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
  const fs::path shell = root / "src" / "cvc" / "ariadne" / "components" / "shell.ari";
  const fs::path catalog = root / "examples" / "ariadne" / "documents" / "shell_apps.json";
  if (!fs::exists(shell) || !fs::exists(catalog))
    GTEST_SKIP() << "sources not found at " << shell.string();
  const TempPath dir("ariadne_shell_elsewhere");
  const fs::path notes = write_doc(dir, "notes.ari",
                                   "meta: { name: Notes, min_libcvc: \"0.0.0\" }\n"
                                   "windows:\n  - window: Notes\n    id: notes\n    children:\n"
                                   "      - text: a note\n");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  art.add_component_path((root / "src" / "cvc" / "ariadne").string());
  IconBackend be;
  art.set_backend(be);
  art.set_document_args({"--catalog", catalog.string(), "--open",
                         "counter," + notes.lexically_normal().generic_string()},
                        "ari run shell.ari", true);
  // ARIADNE_SHELL_SH17.md SH17e-6: the one from elsewhere runs in the shell's process. A process of
  // its own, the default where the platform confines it, needs ari-sandbox next to libcvc, which a
  // build of this test alone does not make (the sanitizer jobs'); without it the shell refuses the
  // document. OwnProcessShell (ariadne_sandbox_process_test) opens shell applications that way.
  cvc::state::instance(app)("ui.shell.shell.settings.processes.own").value("0");
  for (const std::string &w : art.load(shell.string()))
    ADD_FAILURE() << "load warning: " << w;
  Runtime &rt = art.runtime();
  // The one from elsewhere is counted in shell.others once its entry's uri is written ((app-open)
  // in a drain); its mount opens, and its status is written, at a later frame's render. So wait for
  // its own status too, not only the count (under CVC_EXEC_THREADS=auto the count can come first).
  const auto other_status = [&] {
    const std::string id = peek(app, "ui.shell.shell.others.0.id");
    return id.empty() ? std::string() : peek(app, "ui.shell.shell.apps." + id + ".status");
  };
  ASSERT_TRUE(pump_until(rt,
                         [&] {
                           return peek(app, "ui.shell.shell.apps.counter.status") == "open" &&
                                  peek(app, "ui.shell.shell.others") == "1" &&
                                  other_status() == "open";
                         }))
      << "counter " << peek(app, "ui.shell.shell.apps.counter.status") << ", others "
      << peek(app, "ui.shell.shell.others") << ", the other " << other_status() << "; " << [&] {
           std::string all;
           for (const std::string &w : rt.take_reactive_warnings())
             all += w + "; ";
           for (const cvc::notification_entry &e : cvc::notifications(app))
             all += e.text + "; ";
           return all;
         }();
  // The catalog's icons, from each document's meta: (Counter has three, the tray demo none).
  const std::string counter_icon = peek(app, "ui.shell.shell.catalog.2.icons.0.src");
  EXPECT_EQ(counter_icon.rfind("file://", 0), 0u) << counter_icon;
  EXPECT_NE(counter_icon.find("/icons/counter-16.png"), std::string::npos) << counter_icon;
  EXPECT_EQ(peek(app, "ui.shell.shell.catalog.2.icons.0.size"), "16");
  EXPECT_EQ(peek(app, "ui.shell.shell.catalog.2.icons.2.size"), "64");
  EXPECT_EQ(peek(app, "ui.shell.shell.catalog.2.icons.3.src"), "") << "the set ends there";
  EXPECT_EQ(peek(app, "ui.shell.shell.catalog.0.icons.0.src"), "") << "the tray demo has none";
  // The one from elsewhere, by its meta: name.
  const std::string other = peek(app, "ui.shell.shell.others.0.id");
  EXPECT_FALSE(other.empty());
  EXPECT_EQ(peek(app, "ui.shell.shell.others.0.title"), "Notes");
  EXPECT_EQ(peek(app, "ui.shell.shell.apps." + other + ".status"), "open");
  EXPECT_NE(peek(app, "ui.shell.shell.apps." + other + ".principal"), "local")
      << "not the catalog's: a file: principal";

  // The menu: Counter's icon (the 32 px one fits a 20 px line), the tray demo's letter, then the
  // separator and Notes, with its letter.
  ASSERT_TRUE(pump_until(rt, [&] {
    const std::string look = be.look_of("Counter");
    return !look.empty() && look[0] != '|';
  })) << be.look_of("Counter");
  EXPECT_EQ(be.look_of("Tray demo"), "|T");
  EXPECT_TRUE(pump_until(rt, [&] { return be.look_of("JSON feed").rfind("media:", 0) == 0; }))
      << "JSON feed's icon: " << be.look_of("JSON feed");
  be.log.clear();
  rt.render();
  const auto at = [&](const std::string &prefix) {
    for (std::size_t i = 0; i < be.log.size(); ++i)
      if (be.log[i].rfind(prefix, 0) == 0)
        return static_cast<long>(i);
    return -1L;
  };
  const long counter_at = at("menu_icon:Counter|"), notes_at = at("menu_icon:Notes|");
  ASSERT_GE(counter_at, 0) << be.dump();
  ASSERT_GT(notes_at, counter_at) << "listed after the catalog\n" << be.dump();
  EXPECT_EQ(be.look_of("Notes"), "|N");
  bool rule = false;
  for (long i = counter_at; i < notes_at; ++i)
    rule = rule || be.log[static_cast<std::size_t>(i)] == "separator";
  EXPECT_TRUE(rule) << "under a separator\n" << be.dump();

  // A running one is its menu (SH19): Counter's holds its own items, spliced (role: app), and its
  // Bring to front raises its window.
  EXPECT_TRUE(be.saw("menu_action:Add one")) << be.dump();
  cvc::state::instance(app)("ui.shell.includes.counter.tree.count.raise").value("0");
  be.pick = "Bring to front";
  rt.render();
  rt.drain();
  be.pick.clear();
  // Raised: "1", or "" once its window has been drawn and took it.
  EXPECT_TRUE(pump_until(
      rt, [&] { return peek(app, "ui.shell.includes.counter.tree.count.raise") != "0"; }))
      << "raise " << peek(app, "ui.shell.includes.counter.tree.count.raise");
  EXPECT_EQ(peek(app, "ui.shell.shell.apps.counter.status"), "open") << "still the one";

  // Closing the one from elsewhere takes it off the menu; the catalog's entries stay.
  std::string how = "running";
  art.run_program("(app-close \"" + other + "\")", [&](const std::string &h) { how = h; });
  ASSERT_TRUE(pump_until(rt, [&] { return peek(app, "ui.shell.shell.others") == "0"; })) << how;
  be.log.clear();
  rt.render();
  EXPECT_FALSE(be.saw_prefix("menu_icon:Notes")) << be.dump();
  EXPECT_TRUE(be.saw_prefix("menu_icon:Counter|"));
  EXPECT_TRUE(be.saw_prefix("menu_icon:Tray demo|"));
  fs::remove_all(dir);
}

// ---- docs/roadmap/ARIADNE_SHELL.md SH11: a mount reaches the network as its principal
// ------

namespace {

const char *const kPlainDoc = R"(meta: { name: Plain, min_libcvc: "0.0.0" }
root:
  - text: plain
)";

// Run `program` as a program of the mount at `scope` (start_process with its chroot) and pump
// frames until it ends: "" or why not.
// `budget_ms`: kDiskWriteBudgetMs for a program that saves a credential to its store's file.
std::string run_in_mount(Runtime &rt, const std::string &scope, const std::string &program,
                         int budget_ms = 20000) {
  bool ended = false;
  std::string how = "unset";
  LaneProcess p;
  p.program = program;
  p.name = "sh11";
  p.scope = scope;
  p.done = [&](const std::string &h) {
    ended = true;
    how = h;
  };
  rt.start_process(std::move(p));
  return pump_until(rt, [&] { return ended; }, budget_ms) ? how : "timed out";
}

} // namespace

// Each mounts: entry runs as the principal SH1 fixed for it: the catalog's document as `local`,
// with the launcher's allowlist and credentials; another file as `file:<its directory>`, which
// finds none of them and reaches nothing it was not granted. Closing it drops its principal.
TEST(AriadneMountsNet, AMountReachesTheNetworkAsItsPrincipal) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  LocalHttpServer api(txwtf);
  const TempPath dir("ariadne_mounts_net");
  const fs::path feed = write_doc(dir / "catalog", "feed.ari", kPlainDoc);
  const fs::path stranger = write_doc(dir / "downloads", "stranger.ari", kPlainDoc);
  const fs::path shell = write_doc(
      dir, "shell.ari",
      std::string("meta: { name: Shell, min_libcvc: \"0.0.0\" }\nroot:\n  - mounts: apps\n"
                  "    catalog:\n      - \"") +
          feed.generic_string() + "\"\n");
  cvc::app app;
  ASSERT_EQ(enable_net(app, allow({api.origin()})), "");
  AppRuntime art(app, "ui.shell");
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps.feed.uri").value(feed.generic_string());
  tree("ui.shell.apps.stranger.uri").value(stranger.generic_string());
  ASSERT_TRUE(pump_until(rt,
                         [&] {
                           return peek(app, "ui.shell.apps.feed.status") == "open" &&
                                  peek(app, "ui.shell.apps.stranger.status") == "open";
                         }))
      << peek(app, "ui.shell.apps.feed.error") << "; " << peek(app, "ui.shell.apps.stranger.error");
  const std::string feed_scope = "ui.shell.includes.feed",
                    stranger_scope = "ui.shell.includes.stranger";
  EXPECT_EQ(cvc::ariadne::scope_principal(app, feed_scope).principal, "local");
  const std::string theirs = cvc::ariadne::scope_principal(app, stranger_scope).principal;
  EXPECT_EQ(theirs.rfind("file:", 0), 0u) << theirs;
  EXPECT_NE(theirs.find("downloads"), std::string::npos) << theirs;
  EXPECT_EQ(mount_named(rt.mounts(), "stranger")->principal, theirs) << "one spelling";

  ASSERT_EQ(run_in_mount(rt, feed_scope, login_program(api)), "");
  EXPECT_EQ(sval(app, "ui.shell.includes.feed.login.captured"), "true");
  ASSERT_EQ(run_in_mount(rt, stranger_scope,
                         "(begin (state-set \"has\" (net-auth-has? \"txwtf\"))"
                         " (state-set \"allowed\" (net-allowed? \"" +
                             api.url("/user/me") +
                             "\"))"
                             " (set r (try (http-get \"" +
                             api.url("/user/me") +
                             "\" (dict \"auth\" \"txwtf\")) (catch (e) (dict \"status\" -1))))"
                             " (state-set \"status\" (get-attr r \"status\")))"),
            "");
  EXPECT_EQ(sval(app, "ui.shell.includes.stranger.has"), "false");
  EXPECT_EQ(sval(app, "ui.shell.includes.stranger.allowed"), "false");
  EXPECT_NE(sval(app, "ui.shell.includes.stranger.status"), "200");
  EXPECT_EQ(api.requests().size(), 1u) << "only the feed's sign-in reached the site";

  // Closed: its principal goes with it.
  tree("ui.shell.apps").removeChild("stranger");
  ASSERT_TRUE(pump_until(rt, [&] { return mount_named(rt.mounts(), "stranger") == nullptr; }));
  for (const auto &[scope, p] : cvc::ariadne::scope_principals(app))
    EXPECT_NE(scope, stranger_scope);
  fs::remove_all(dir);
}

// A local application's entry may give it a network of its own (shell.apps.<as>.net_policy and
// .credential_store, as bin/nicotina's flags): it signs in into its own file. One whose policy
// does not load is refused, and so is a sandboxed one that names a store.
TEST(AriadneMountsNet, AnEntryGivesALocalApplicationItsOwnNetwork) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  LocalHttpServer api(txwtf);
  const TempPath dir("ariadne_mounts_own_net");
  const fs::path feed = write_doc(dir / "catalog", "nicotina.ari", kPlainDoc);
  const fs::path stranger = write_doc(dir / "downloads", "stranger.ari", kPlainDoc);
  const fs::path policy = write_doc(
      dir, "fleet.policy", "allow " + api.origin() + "\ncredential txwtf " + api.origin() + "\n");
  const fs::path store = dir / "nicotina" / "credentials";
  const fs::path shell = write_doc(
      dir, "shell.ari",
      std::string("meta: { name: Shell, min_libcvc: \"0.0.0\" }\nroot:\n  - mounts: apps\n"
                  "    catalog:\n      - \"") +
          feed.generic_string() + "\"\n");
  cvc::app app;
  ASSERT_EQ(enable_net(app, allow({"https://tx.wtf"})), ""); // the shell's own: not nicotina's site
  AppRuntime art(app, "ui.shell");
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps.nicotina.net_policy").value(policy.string());
  tree("ui.shell.apps.nicotina.credential_store").value(store.string());
  tree("ui.shell.apps.nicotina.uri").value(feed.generic_string());
  tree("ui.shell.apps.bad.net_policy").value((dir / "missing.policy").string());
  tree("ui.shell.apps.bad.uri").value(feed.generic_string());
  tree("ui.shell.apps.sneaky.credential_store").value(store.string());
  tree("ui.shell.apps.sneaky.uri").value(stranger.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] {
    return peek(app, "ui.shell.apps.nicotina.status") == "open" &&
           peek(app, "ui.shell.apps.bad.status") == "refused" &&
           peek(app, "ui.shell.apps.sneaky.status") == "refused";
  })) << peek(app, "ui.shell.apps.nicotina.error");
  EXPECT_NE(peek(app, "ui.shell.apps.bad.error").find("net_policy"), std::string::npos)
      << peek(app, "ui.shell.apps.bad.error");
  EXPECT_NE(peek(app, "ui.shell.apps.sneaky.error").find("sandboxed"), std::string::npos)
      << peek(app, "ui.shell.apps.sneaky.error");

  const std::string scope = "ui.shell.includes.nicotina";
  const std::optional<NetAccess> own = cvc::ariadne::net_host_access(app, scope);
  ASSERT_TRUE(own && own->credentials);
  EXPECT_EQ(fs::path(own->credentials->path()), store);
  // The login saves the credential to `store`'s file, which a busy runner's disk can hold up.
  ASSERT_EQ(run_in_mount(rt, scope, login_program(api), kDiskWriteBudgetMs), "");
  EXPECT_EQ(sval(app, "ui.shell.includes.nicotina.login.captured"), "true");
  std::ostringstream text;
  {
    std::ifstream in(store, std::ios::binary); // closed before the directory is removed
    text << in.rdbuf();
  }
  EXPECT_NE(text.str().find("local txwtf " + api.origin() + " "), std::string::npos)
      << "kept in its own file";
  EXPECT_FALSE(cvc::ariadne::net_host_access(app)->credentials->has("txwtf"))
      << "not in the shell's store";
  fs::remove_all(dir);
}

// shell.ari: a catalog entry's net_policy and credential_store (relative to the catalog) open it
// under its slug with that network.
TEST(AriadneComponents, ShellGivesACatalogEntryItsOwnNetwork) {
  const fs::path root = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
  const fs::path shell = root / "src" / "cvc" / "ariadne" / "components" / "shell.ari";
  if (!fs::exists(shell))
    GTEST_SKIP() << "sources not found at " << shell.string();
  const TempPath dir("ariadne_shell_own_net");
  write_doc(dir, "nicotina.ari", kPlainDoc);
  write_doc(dir, "fleet.policy", "allow https://tx.wtf\ncredential txwtf https://tx.wtf\n");
  const fs::path catalog =
      write_doc(dir, "apps.json",
                R"({"demos": [{"slug": "nicotina", "title": "nicotina", "desc": "TX.WTF",
  "doc": "nicotina.ari", "net_policy": "fleet.policy", "credential_store": "nicotina/credentials"}]})");
  cvc::app app;
  ASSERT_EQ(enable_net(app, allow({"https://example.test"})), "");
  AppRuntime art(app, "ui.shell");
  art.add_component_path((root / "src" / "cvc" / "ariadne").string());
  TrayBackend be;
  art.set_backend(be);
  art.set_document_args({"--catalog", catalog.string(), "--open", "nicotina"}, "ari run shell.ari",
                        true);
  for (const std::string &w : art.load(shell.string()))
    ADD_FAILURE() << "load warning: " << w;
  Runtime &rt = art.runtime();
  ASSERT_TRUE(
      pump_until(rt, [&] { return peek(app, "ui.shell.shell.apps.nicotina.status") == "open"; }))
      << "catalog " << data_status(app, "ui.shell.data.catalog") << "; "
      << peek(app, "ui.shell.shell.apps.nicotina.error");
  const std::string scope = "ui.shell.includes.nicotina";
  EXPECT_EQ(cvc::ariadne::scope_principal(app, scope).principal, "local");
  const std::optional<NetAccess> own = cvc::ariadne::net_host_access(app, scope);
  ASSERT_TRUE(own && own->credentials && own->policy);
  // weakly_canonical both: the store's path comes back resolved (long names), and the temp
  // directory may be in its short (8.3) spelling on Windows (RUNNER~1).
  EXPECT_EQ(fs::weakly_canonical(own->credentials->path()),
            fs::weakly_canonical(dir / "nicotina" / "credentials"));
  EXPECT_TRUE(own->policy->allows(*cvc::net::parse_origin("https://tx.wtf")));
  EXPECT_FALSE(own->policy->allows(*cvc::net::parse_origin("https://example.test")))
      << "its own policy, not the shell's";
  fs::remove_all(dir);
}

// ---- threaded Stage 3, S3d: parallel actions (ariadne.exec.parallel_actions, S3-Q11) ----
//
// An isolated `any` document gets k action groups beside its own group (S3.md S3d, td 4.12): its
// fire-once actions of local scopes run there, the one with the fewest live actions first; a
// mounts: entry's actions and a sandboxed principal's stay in the document's group. Oracles are
// outcomes and counts (threads seen, processes per group); nothing asserts time (rule 7), and the
// cells that count threads are skipped with no workers.

namespace {

// An app whose isolated documents get `actions` action groups each: its pool of `threads` workers
// built first, with a shared lock manager (S1-Q1; S3.md 4 for the cells that count threads), and
// the actions' time cap out of the way of a slow build.
unsigned parallel_actions(cvc::app &app, unsigned threads, const std::string &actions) {
  cvc::state &root = cvc::state::instance(app);
  root("state_exec.locks.threading").value(std::string("shared"));
  cvc::pool_options o;
  o.threads = threads;
  const unsigned got = app.exec_pool(o).threads();
  root("ariadne.exec.isolate_documents").value(std::string("true"));
  root("ariadne.exec.parallel_actions").value(actions);
  root("ariadne.limits.action_max_time").value(std::string("30"));
  return got;
}

// The S3d shell: one mounts: slot, `apps`.
const char *const kS3dShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
)";
// A mounted document that runs nothing on its own.
const char *const kS3dQuiet = R"(meta: { name: Quiet, min_libcvc: "0.0.0" }
root:
  - text: quiet
)";

// The S3d shell at `prefix`, with a local entry `loc` (its catalog flag) and a sandboxed one `sbx`
// (a file of the test's directory: file:<dir>) open. Its directory is named for the case and for
// this run: the threads_auto CTest entry runs the binary beside each case's own entry.
struct S3dShell {
  fs::path dir;
  cvc::app &app;
  MockBackend be;
  AppRuntime art;
  S3dShell(cvc::app &a, const std::string &prefix, const std::string &name)
      : dir(fs::temp_directory_path() /
            ("ariadne_s3d_" + name + "_" + cvc::net::oidc::random_token(6))),
        app(a), art(a, prefix) {
    fs::remove_all(dir);
    const fs::path shell = write_doc(dir, "shell.ari", kS3dShell);
    const fs::path quiet = write_doc(dir, "quiet.ari", kS3dQuiet);
    art.set_backend(be);
    for (const std::string &w : art.load(shell.string()))
      ADD_FAILURE() << "load warning: " << w;
    cvc::state &tree = cvc::state::instance(app);
    tree(prefix + ".apps.loc.uri").value(quiet.generic_string());
    tree(prefix + ".apps.loc.catalog").value(std::string("1"));
    tree(prefix + ".apps.sbx.uri").value(quiet.generic_string());
  }
  ~S3dShell() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  Runtime &rt() { return art.runtime(); }
  // Both entries open, `loc` as local and `sbx` sandboxed.
  bool opened() {
    const bool ok = pump_until(rt(), [&] {
      const std::vector<Runtime::MountState> all = rt().mounts();
      const Runtime::MountState *l = mount_named(all, "loc");
      const Runtime::MountState *s = mount_named(all, "sbx");
      return l && l->mounted && s && s->mounted;
    });
    const std::vector<Runtime::MountState> all = rt().mounts();
    const Runtime::MountState *l = mount_named(all, "loc");
    const Runtime::MountState *s = mount_named(all, "sbx");
    EXPECT_TRUE(l && l->principal == "local") << (l ? l->principal + l->refused : "no loc");
    EXPECT_TRUE(s && s->principal.rfind("file:", 0) == 0)
        << (s ? s->principal + s->refused : "no sbx");
    return ok;
  }
};

// The live processes of `g` whose scope is `scope` ("" for the document's own).
std::size_t live_in(cvc::state_exec::exec_group &g, const std::string &scope) {
  std::size_t n = 0;
  for (const cvc::state_exec::process_info &p : g.sched().list_processes())
    n += !cvc::state_exec::is_finished(p.status) && p.scope == scope ? 1 : 0;
  return n;
}

// The action group (by index) whose scheduler has `pid`, or -1.
int action_group_of(Runtime &rt, int pid) {
  const std::vector<cvc::state_exec::exec_group *> groups = rt.action_groups();
  for (std::size_t i = 0; i < groups.size(); ++i)
    if (groups[i]->sched().get_process_info(pid))
      return static_cast<int>(i);
  return -1;
}

// One frame as a host with several Runtimes drives it, for an AppRuntime.
void s3d_frame(cvc::app &app, AppRuntime &art) {
  art.runtime().render();
  art.drain_begin();
  app.exec_pump_frame();
  art.drain_end();
}

} // namespace

// AR-5 (td 8.6 as S3.md 4 restates it): parallel_actions 4, 8 actions of the document's own scope
// in one frame, each placed on the action group with the fewest live actions (two in each), with a
// local mount's action and a sandboxed mount's beside them in the document's group. Each ends
// without an error, usually in its drain; frames repeat until all have ended, under a frame count,
// since a slow runner's frame deadline can carry the rest over. The `any` probe saw at least two
// threads (rounds repeat until it does, under a ceiling). Then 4 actions and the local mount's
// call a host_proxied verb: each ran on the frame's thread (in an `any` group such a call parks at
// the call and completes a frame later, td 4.12). CVC_EXEC_FORCE_MOVE pumps each group on another
// thread than last time.
TEST(AriadneFrames, AR05_ParallelActions) {
  namespace se = cvc::state_exec;
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1"); // read when the pool is built, below
  cvc::app app;
  const unsigned workers = parallel_actions(app, 4, "4");
  std::printf("AR-5: the app's pool has %u workers (asked for 4)\n", workers);
  // The spin's steps are over the default per-action cap (5000).
  cvc::state::instance(app)("ariadne.limits.action_max_steps").value(std::string("0"));
  auto any_probe = std::make_shared<ThreadProbe>();
  register_thread_probe(app, any_probe, "ar05-any");
  auto host_probe = std::make_shared<ThreadProbe>();
  register_action_intrinsics(
      app,
      [host_probe](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(
            env, "ar05-host", [host_probe](std::span<const se::value_t> args) -> se::value_t {
              const std::string *label =
                  args.empty() ? nullptr : std::get_if<std::string>(&args[0].v);
              host_probe->record(label ? *label : std::string());
              return se::value_t(std::monostate{});
            });
      },
      se::provider_affinity::host_proxied);
  S3dShell shell(app, "docs.par", "ar05");
  Runtime &rt = shell.rt();
  se::exec_group *group = rt.isolated_group();
  ASSERT_NE(group, nullptr) << "the document stayed in group 0: " << rt.isolation_reason();
  EXPECT_STREQ(affinity_name(group->opts().affinity), "any");
  const std::vector<se::exec_group *> actions = rt.action_groups();
  ASSERT_EQ(actions.size(), 4u);
  for (se::exec_group *g : actions) {
    EXPECT_STREQ(affinity_name(g->opts().affinity), "any");
    EXPECT_FALSE(g->opts().island) << g->opts().name;
    EXPECT_TRUE(g->opts().channel_prefixes.empty()) << g->opts().name;
    EXPECT_EQ(g->opts().owner, group->opts().owner);
  }
  ASSERT_TRUE(shell.opened());
  ASSERT_EQ(rt.isolated_group(), group) << "opening the mounts moved the document";
  const std::thread::id frame_thread = std::this_thread::get_id();
#ifdef NDEBUG
  const int spin = s1b_under_sanitizer() ? 50 : 1000;
#else
  const int spin = 100; // a Debug build (coverage too) runs about 10x slower
#endif
  int rounds = 0;
  bool spread = false;
  std::vector<std::string> how; // outlives every round's callbacks
  const auto t0 = std::chrono::steady_clock::now();
  do {
    ++rounds;
    how.assign(10, "pending");
    for (int i = 0; i < 8; ++i) {
      const std::string n = std::to_string(i);
      rt.run_program("(begin (ar05-any \"a" + n + "\") (set i 0) (while (< i " +
                         std::to_string(spin) + ") (set i (+ i 1))) (state-set \"a" + n + "\" i))",
                     [&how, i](const std::string &h) { how[static_cast<std::size_t>(i)] = h; });
    }
    ASSERT_TRUE(rt.run_program_in_mount("loc", "(state-set \"ran\" 1)",
                                        [&how](const std::string &h) { how[8] = h; }));
    ASSERT_TRUE(rt.run_program_in_mount("sbx", "(state-set \"ran\" 1)",
                                        [&how](const std::string &h) { how[9] = h; }));
    rt.render();
    shell.art.drain_begin(); // submitted, none run yet
    for (se::exec_group *g : actions) {
      EXPECT_EQ(live_in(*g, ""), 2u) << g->opts().name << ", round " << rounds;
      EXPECT_EQ(live_in(*g, "includes.loc"), 0u) << "a local mount's action ran in an action group";
      EXPECT_EQ(live_in(*g, "includes.sbx"), 0u) << "a sandboxed action ran in an action group";
    }
    EXPECT_EQ(live_in(*group, ""), 0u) << "a document action stayed in its group";
    EXPECT_EQ(live_in(*group, "includes.loc"), 1u) << "the local mount's action";
    EXPECT_EQ(live_in(*group, "includes.sbx"), 1u) << "the sandboxed mount's action";
    app.exec_pump_frame();
    shell.art.drain_end();
    // Usually all ten end in this drain. A slow or crowded runner (a Debug build beside other
    // jobs) can reach the frame's 0.1 s deadline before a group starts or in the middle of an
    // action; the rest runs in the next frames. So frames repeat until all ten have ended, under a
    // count far past any runner's need (a frame pumps for at most 0.1 s); a hang is ctest's to
    // catch. The next round starts only once they have: its placement checks count live actions.
    constexpr int kMoreFrames = 1000;
    const auto pending = [&how] {
      return std::any_of(how.begin(), how.end(),
                         [](const std::string &h) { return h == "pending"; });
    };
    int more = 0;
    for (; more < kMoreFrames && pending(); ++more)
      s3d_frame(app, shell.art);
    if (more > 0)
      std::printf("AR-5: round %d took %d more frame(s) to end its actions\n", rounds, more);
    for (std::size_t i = 0; i < how.size(); ++i)
      EXPECT_EQ(how[i], "") << "action " << i << " (round " << rounds << ") did not end within "
                            << kMoreFrames << " frames after its own";
    if (::testing::Test::HasFailure())
      break;
    spread = workers == 0 || any_probe->threads().size() >= 2;
  } while (!spread && seconds_since(t0) < 20.0);
  std::printf("AR-5: %d rounds; the actions stepped on %zu threads\n", rounds,
              any_probe->threads().size());
  for (int i = 0; i < 8; ++i)
    EXPECT_EQ(found_value(app, "docs.par.a" + std::to_string(i)), std::to_string(spin));
  EXPECT_EQ(found_value(app, "docs.par.includes.loc.ran"), "1");
  EXPECT_EQ(found_value(app, "docs.par.includes.sbx.ran"), "1");
  if (workers > 0)
    EXPECT_GE(any_probe->threads().size(), 2u) << "the actions all stepped on one thread";
  else
    std::printf("AR-5: the pool has no workers here, so the threads are not checked\n");

  // Host-proxied verbs from the action groups and from the local mount, on the frame's thread.
  std::vector<std::string> host_how(5, "pending");
  for (int i = 0; i < 4; ++i)
    rt.run_program(
        "(begin (ar05-host \"h" + std::to_string(i) + "\") (state-set \"h" + std::to_string(i) +
            "\" 1))",
        [&host_how, i](const std::string &h) { host_how[static_cast<std::size_t>(i)] = h; });
  ASSERT_TRUE(rt.run_program_in_mount("loc", "(begin (ar05-host \"loc\") (state-set \"host\" 1))",
                                      [&host_how](const std::string &h) { host_how[4] = h; }));
  rt.render();
  shell.art.drain_begin();
  for (se::exec_group *g : actions)
    EXPECT_EQ(live_in(*g, ""), 1u) << g->opts().name << ": the host-verb actions' placement";
  app.exec_pump_frame();
  shell.art.drain_end();
  EXPECT_TRUE(frames_until([&] { s3d_frame(app, shell.art); },
                           [&] {
                             return std::all_of(
                                 host_how.begin(), host_how.end(),
                                 [](const std::string &h) { return h != "pending"; });
                           }))
      << "a host-verb action never ended";
  for (std::size_t i = 0; i < host_how.size(); ++i)
    EXPECT_EQ(host_how[i], "") << "host-verb action " << i;
  EXPECT_EQ(host_probe->labels(), (std::set<std::string>{"h0", "h1", "h2", "h3", "loc"}));
  EXPECT_EQ(host_probe->threads(), std::set<std::thread::id>{frame_thread})
      << "a host_proxied verb ran off the frame's thread";
}

// PA-1 (S3d.2, S3-Q11): a sandboxed program's kill, pause and resume answer #f for a pid its own
// scheduler does not have, though the Runtime's owner, which every group of the document shares,
// has that pid in an action group: the core verb would have posted it there (control_as), and the
// target, a document action parked in an action group, runs on.
TEST(AriadneIsolatedDocs, PA01_ASandboxCannotKillAcrossGroups) {
  namespace se = cvc::state_exec;
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  parallel_actions(app, 0, "2");
  S3dShell shell(app, "docs.pa1", "pa01");
  Runtime &rt = shell.rt();
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  ASSERT_EQ(rt.action_groups().size(), 2u);
  ASSERT_TRUE(shell.opened());
  std::string target_how = "pending";
  rt.run_program("(begin (state-set \"tpid\" (self-pid)) (msg-recv \"pa1.never\"))",
                 [&](const std::string &h) { target_how = h; });
  ASSERT_TRUE(pump_until(rt, [&] { return !peek(app, "docs.pa1.tpid").empty(); }));
  const std::string tpid = peek(app, "docs.pa1.tpid");
  const int pid = std::stoi(tpid);
  const int at = action_group_of(rt, pid);
  ASSERT_GE(at, 0) << "the document's action did not run in an action group";
  std::string how = "pending";
  ASSERT_TRUE(rt.run_program_in_mount(
      "sbx",
      "(begin (state-set \"kill\" (if (kill " + tpid +
          ") \"killed\" \"refused\")) (state-set \"pause\" (if (pause " + tpid +
          ") \"paused\" \"refused\")) (state-set \"resume\" (if (resume " + tpid +
          ") \"resumed\" \"refused\")))",
      [&](const std::string &h) { how = h; }));
  ASSERT_TRUE(pump_until(rt, [&] { return how != "pending"; }));
  EXPECT_EQ(how, "");
  EXPECT_EQ(peek(app, "docs.pa1.includes.sbx.kill"), "refused");
  EXPECT_EQ(peek(app, "docs.pa1.includes.sbx.pause"), "refused");
  EXPECT_EQ(peek(app, "docs.pa1.includes.sbx.resume"), "refused");
  for (int f = 0; f < 3; ++f) {
    rt.render();
    rt.drain();
  }
  const std::optional<se::process_info> info =
      rt.action_groups()[static_cast<std::size_t>(at)]->sched().get_process_info(pid);
  ASSERT_TRUE(info.has_value()) << "the target is gone";
  EXPECT_EQ(info->status, se::process_status::waiting) << "the sandbox stopped the target";
  EXPECT_EQ(target_how, "pending");
}

// PA-2 (S3d.1; td 4.5, 4.17): a Runtime torn down with actions running in its 4 action groups, each
// with a fork and a spawned child, all parked: the pool's kill_owner and each group's kills and
// reaps end every one before the contexts go (ASan), the directory names none of them after, and
// no group of the document is left. CVC_EXEC_FORCE_MOVE puts the groups on the workers, so the
// spawns and forks (spawn_child, finish_context, the per-group records) run on two threads at once
// (TSan). The pool's kill_owner reaches group 0 too: a process of the Runtime's owner there (a
// sliced job's, say) is killed with the document when it has action groups (S3d.R3b M2).
TEST(AriadneIsolatedDocs, PA02_TeardownWithActionGroups) {
  namespace se = cvc::state_exec;
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1"); // read when the pool is built, below
  cvc::app app;
  parallel_actions(app, 2, "4");
  std::vector<int> pids;
  // A parked process of the Runtime's owner in group 0, its context outliving it.
  se::memory_tracker g0_tracker;
  se::intrinsics_context g0_ictx;
  se::environment_ptr g0_env;
  int g0_pid = -1;
  {
    Runtime rt(app, "docs.pa2");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({"pa2.never"}, {}, true, true);
    rt.set_root(group({text("pa2")}));
    ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
    ASSERT_EQ(rt.action_groups().size(), 4u);
    // Each action, its fork and its child mark their own key, then park: 24 keys.
    for (int i = 0; i < 8; ++i) {
      const std::string n = std::to_string(i);
      rt.run_program("(begin (spawn \"(begin (state-set \\\"c" + n +
                         "\\\" 1) (msg-recv \\\"pa2.never\\\"))\") (set c (fork)) (state-set (if "
                         "(= c 0) \"f" +
                         n + "\" \"a" + n + "\") 1) (msg-recv \"pa2.never\"))",
                     [](const std::string &) {});
    }
    const auto parked = [&] {
      for (int i = 0; i < 8; ++i)
        for (const char *k : {"a", "f", "c"})
          if (isolated_value(app, "docs.pa2." + std::string(k) + std::to_string(i)) != "1")
            return false;
      return true;
    };
    for (int f = 0; f < 200 && !parked(); ++f)
      isolated_frame(app, rt);
    ASSERT_TRUE(parked()) << "not every action, fork and child parked";
    for (se::exec_group *g : rt.action_groups()) {
      EXPECT_EQ(g->sched().list_processes().size(), 6u) << g->opts().name;
      for (const se::process_info &p : g->sched().list_processes())
        pids.push_back(p.pid);
    }
    EXPECT_EQ(rt.isolated_group()->sched().list_processes().size(), 0u);
    EXPECT_EQ(se::detail::live_groups(app), 5u);
    se::async_scheduler &g0 = app.exec_scheduler();
    g0_ictx.sched = &g0;
    g0_ictx.root = &cvc::state::instance(app);
    g0_ictx.tracker = &g0_tracker;
    g0_ictx.proc = se::make_process();
    g0_ictx.proc->status = se::process_status::ready;
    g0_env = se::builtins::make_default_environment();
    se::register_intrinsics(g0_env, &g0_ictx);
    se::execute_options o;
    o.env = g0_env;
    o.owner = rt.isolated_group()->opts().owner;
    g0_pid = g0.execute(std::string("(while t (await #f))"), o); // a frame-waiter
    isolated_frame(app, rt);
    const auto parked0 = g0.get_process_info(g0_pid);
    ASSERT_TRUE(parked0.has_value());
    EXPECT_FALSE(se::is_finished(parked0->status)) << se::to_string(parked0->status);
  }
  EXPECT_EQ(se::detail::live_groups(app), 0u);
  const auto g0_after = app.exec_scheduler().get_process_info(g0_pid);
  ASSERT_TRUE(g0_after.has_value());
  EXPECT_EQ(g0_after->status, se::process_status::killed)
      << "the pool's kill_owner did not reach the owner's process in group 0";
  app.exec_scheduler().reap(g0_pid);
  ASSERT_EQ(pids.size(), 24u);
  for (const int pid : pids)
    EXPECT_FALSE(app.exec_router().directory().find(pid).has_value())
        << "pid " << pid << " is still in the directory";
  app.exec_pump_frame(); // its groups are no frame groups any more
}

// PA-3 (S3d.1): a document whose placement changes retires its action groups with its group: a
// parked action in one is told it did not complete, each leaves the router, and they go at a later
// drain. The setting is read again at the next placement (3, then 1), and a document that turns
// ineligible moves to group 0 with none.
TEST(AriadneIsolatedDocs, PA03_AMoveRetiresTheActionGroups) {
  namespace se = cvc::state_exec;
  cvc::app app;
  parallel_actions(app, 0, "3");
  {
    Runtime rt(app, "docs.pa3");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({"pa3.never"}, {}, true, true);
    rt.set_root(group({text("first")}));
    ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
    ASSERT_EQ(rt.action_groups().size(), 3u);
    EXPECT_EQ(se::detail::live_groups(app), 4u);
    std::string how = "pending";
    const std::string parked = "(begin (state-set \"pid\" (self-pid)) (msg-recv \"pa3.never\"))";
    rt.run_program(parked, [&](const std::string &h) { how = h; });
    for (int f = 0; f < 50 && isolated_value(app, "docs.pa3.pid").empty(); ++f)
      isolated_frame(app, rt);
    const int pid = std::stoi(isolated_value(app, "docs.pa3.pid"));
    ASSERT_GE(action_group_of(rt, pid), 0);

    // Read again at the next placement: one action group.
    cvc::state &tree = cvc::state::instance(app);
    tree("ariadne.exec.parallel_actions").value(std::string("1"));
    rt.set_root(group({text("second")}));
    rt.render();
    ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
    EXPECT_EQ(rt.action_groups().size(), 1u);
    EXPECT_EQ(how, "did not complete: the document moved to another group");
    isolated_frame(app, rt);
    EXPECT_EQ(se::detail::live_groups(app), 2u) << "the old groups did not go";
    EXPECT_FALSE(app.exec_router().directory().find(pid).has_value());

    // Ineligible: a writable link: hole out of the prefix.
    how = "pending";
    tree("docs.pa3.pid").value(std::string(""));
    rt.run_program(parked, [&](const std::string &h) { how = h; });
    for (int f = 0; f < 50 && isolated_value(app, "docs.pa3.pid").empty(); ++f)
      isolated_frame(app, rt);
    ASSERT_EQ(action_group_of(rt, std::stoi(isolated_value(app, "docs.pa3.pid"))), 0);
    tree("outside.v").value(std::string("seed"));
    Widget mount = group({text("module")});
    mount.scope = "mod";
    mount.links = {LinkHole{"out", "/outside.v", true}};
    rt.set_root(group({mount}));
    rt.render();
    EXPECT_EQ(rt.isolated_group(), nullptr);
    EXPECT_TRUE(rt.action_groups().empty());
    EXPECT_EQ(how, "did not complete: the document moved to another group");
    EXPECT_FALSE(app.exec_router().active()) << "a retired group is still registered";
    isolated_frame(app, rt);
    EXPECT_EQ(se::detail::live_groups(app), 0u) << "a retired group did not go";
    // In group 0 every action runs there.
    rt.run_program("(state-set \"later\" (self-pid))", [](const std::string &) {});
    isolated_frame(app, rt);
    EXPECT_FALSE(isolated_value(app, "docs.pa3.later").empty());
  }
  EXPECT_EQ(se::detail::live_groups(app), 0u);
}

// PA-4 (S3d.1): with parallel_actions unset, 0 (the default), or not a whole number of at least 1,
// an isolated document has no action group and runs its actions in its own group, as before; a
// whole number past 64 counts as 64; a host-affinity document and a group-0 one get none at any
// setting.
TEST(AriadneIsolatedDocs, PA04_ZeroIsToday) {
  namespace se = cvc::state_exec;
  for (const char *setting : {"", "0", "-2", "two", "1.5"}) {
    SCOPED_TRACE(std::string("parallel_actions: ") + setting);
    cvc::app app;
    if (*setting)
      parallel_actions(app, 0, setting);
    else
      isolate_documents(app, 0);
    Runtime rt(app, "docs.pa4");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({"pa4.never"}, {}, true, true);
    rt.set_root(group({text("pa4")}));
    se::exec_group *g = rt.isolated_group();
    ASSERT_NE(g, nullptr) << rt.isolation_reason();
    EXPECT_TRUE(rt.action_groups().empty());
    EXPECT_EQ(se::detail::live_groups(app), 1u);
    rt.run_program("(begin (state-set \"pid\" (self-pid)) (msg-recv \"pa4.never\"))",
                   [](const std::string &) {});
    for (int f = 0; f < 50 && isolated_value(app, "docs.pa4.pid").empty(); ++f)
      isolated_frame(app, rt);
    ASSERT_FALSE(isolated_value(app, "docs.pa4.pid").empty());
    EXPECT_TRUE(g->sched().get_process_info(std::stoi(isolated_value(app, "docs.pa4.pid"))))
        << "the action did not run in the document's group";
  }
  // A whole number past 64, past any integer included, counts as 64.
  for (const char *setting : {"100", "99999999999999999999999999"}) {
    SCOPED_TRACE(std::string("parallel_actions: ") + setting);
    cvc::app app;
    parallel_actions(app, 0, setting);
    Runtime rt(app, "docs.pa4m");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({}, {}, true, true);
    rt.set_root(group({text("many")}));
    ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
    EXPECT_EQ(rt.action_groups().size(), 64u);
  }
  { // a host-affinity document
    cvc::app app;
    parallel_actions(app, 0, "4");
    Runtime rt(app, "scene.pa4");
    rt.declare_thread_affine_prefix("scene");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({}, {}, true, true);
    rt.set_root(group({text("host")}));
    se::exec_group *g = rt.isolated_group();
    ASSERT_NE(g, nullptr) << rt.isolation_reason();
    EXPECT_EQ(g->opts().affinity, se::group_affinity::host);
    EXPECT_TRUE(rt.action_groups().empty());
  }
  { // group 0 (isolation off)
    cvc::app app;
    parallel_actions(app, 0, "4");
    cvc::state::instance(app)("ariadne.exec.isolate_documents").value(std::string("false"));
    Runtime rt(app, "docs.pa4z");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_root(group({text("zero")}));
    EXPECT_EQ(rt.isolated_group(), nullptr);
    EXPECT_TRUE(rt.action_groups().empty());
    EXPECT_EQ(se::detail::live_groups(app), 0u);
  }
}

// PA-5 (S3d.2, S3-Q11): a sandboxed principal's spawn-isolated raises PermissionError, naming the
// sandbox, and has? does not see it, in a program and in its init: (S3d.R3b M4: there has? answers
// a core name live, which spawn-isolated becomes in S3b); a local program's is not refused by the
// sandbox (until S3b binds the intrinsic it is unbound, a NameError).
TEST(AriadneIsolatedDocs, PA05_SandboxRefusesSpawnIsolated) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  parallel_actions(app, 0, "2");
  S3dShell shell(app, "docs.pa5", "pa05");
  Runtime &rt = shell.rt();
  ASSERT_TRUE(shell.opened());
  std::string sbx = "pending", loc = "pending", doc = "pending";
  const std::string program =
      "(begin (state-set \"has\" (if (has? \"spawn-isolated\") \"yes\" \"no\"))"
      " (state-set \"has_opts\" (if (has? \"spawn-isolated-opts\") \"yes\" \"no\"))"
      " (spawn-isolated \"(+ 1 2)\"))";
  ASSERT_TRUE(rt.run_program_in_mount("sbx", program, [&](const std::string &h) { sbx = h; }));
  ASSERT_TRUE(rt.run_program_in_mount("loc", program, [&](const std::string &h) { loc = h; }));
  rt.run_program(program, [&](const std::string &h) { doc = h; });
  ASSERT_TRUE(
      pump_until(rt, [&] { return sbx != "pending" && loc != "pending" && doc != "pending"; }));
  EXPECT_NE(sbx.find("PermissionError"), std::string::npos) << sbx;
  EXPECT_NE(sbx.find("not allowed in a sandbox"), std::string::npos) << sbx;
  EXPECT_EQ(peek(app, "docs.pa5.includes.sbx.has"), "no");
  EXPECT_EQ(peek(app, "docs.pa5.includes.sbx.has_opts"), "no"); // IO-2's spawn-isolated-opts too
  EXPECT_EQ(peek(app, "docs.pa5.includes.loc.has_opts"), "yes");
  EXPECT_EQ(loc.find("PermissionError"), std::string::npos) << loc;
  EXPECT_EQ(doc.find("PermissionError"), std::string::npos) << doc;
  // A sandboxed entry's init: (the init lane's own has?).
  const fs::path init_doc =
      write_doc(shell.dir, "init.ari", R"(meta: { name: Init, min_libcvc: "0.0.0" }
init: (begin (state-set "init_has_opts" (if (has? "spawn-isolated-opts") "yes" "no"))
             (state-set "init_has" (if (has? "spawn-isolated") "yes" "no")))
root:
  - text: init
)");
  cvc::state::instance(app)("docs.pa5.apps.sbi.uri").value(init_doc.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return !peek(app, "docs.pa5.includes.sbi.init_has").empty(); }));
  EXPECT_EQ(peek(app, "docs.pa5.includes.sbi.init_has"), "no");
  EXPECT_EQ(peek(app, "docs.pa5.includes.sbi.init_has_opts"), "no");
}

// PA-6 (S3d.1): a stream an action opened in an action group posts there; when the document turns
// ineligible, the move re-points it at group 0 with the document's other streams (no stream is left
// naming the retired action group), and a producer thread's post after the old groups went reaches
// the document's resident in group 0 (ASan: no post reaches a destroyed group).
TEST(AriadneIsolatedDocs, PA06_AStreamOpenedInAnActionGroup) {
  namespace se = cvc::state_exec;
  cvc::app app;
  parallel_actions(app, 0, "2");
  register_stream_intrinsics(app);
  cvc::state &tree = cvc::state::instance(app);
  {
    Runtime rt(app, "docs.pa6");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({"streams.cam0.seq"}, {}, true, true);
    rt.set_root(group({text("first")}));
    ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
    ASSERT_EQ(rt.action_groups().size(), 2u);
    std::string how = "running";
    rt.run_program("(state-set \"tok\" (get-attr (stream-open (dict \"id\" \"cam0\" \"w\" 4 \"h\" "
                   "2 \"heartbeat_hz\" 0)) \"token\"))",
                   [&](const std::string &h) { how = h; });
    for (int f = 0; f < 20 && how == "running"; ++f)
      isolated_frame(app, rt);
    ASSERT_EQ(how, "");
    const std::string tok = isolated_value(app, "docs.pa6.tok");
    ASSERT_FALSE(tok.empty());
    // The action is reaped: the stream says where it was opened (a re-point onto itself counts).
    se::async_scheduler *opened_in = nullptr;
    for (se::exec_group *g : rt.action_groups())
      if (retarget_document_streams(&rt.document_scope(), &g->sched(), &g->sched()) == 1)
        opened_in = &g->sched();
    ASSERT_NE(opened_in, nullptr) << "the stream does not post to an action group";

    tree("outside.v").value(std::string("seed"));
    Widget mount = group({text("m")});
    mount.scope = "mod";
    mount.links = {LinkHole{"out", "/outside.v", true}};
    rt.set_root(group({mount})); // a writable hole out of the prefix: group 0
    rt.render();
    ASSERT_EQ(rt.isolated_group(), nullptr);
    // The retired groups are alive until a later drain: no stream posts to the action group now.
    EXPECT_EQ(retarget_document_streams(&rt.document_scope(), opened_in, opened_in), 0u)
        << "a stream still posts to the retired action group";
    se::async_scheduler &g0 = app.exec_scheduler();
    EXPECT_EQ(retarget_document_streams(&rt.document_scope(), &g0, &g0), 1u)
        << "the stream was not re-pointed at group 0";
    rt.set_tick_program("(state-set \"seq\" (msg-recv \"streams.cam0.seq\"))");
    for (int f = 0; f < 3; ++f) {
      rt.render();
      isolated_frame(app, rt);
    }
    EXPECT_EQ(se::detail::live_groups(app), 0u) << "the old groups did not go";
    cvc::ariadne::stream::stream *stream = document_stream(&rt.document_scope(), tok);
    ASSERT_NE(stream, nullptr);
    std::thread producer([stream] { stream->post_seq(7); });
    producer.join();
    for (int f = 0; f < 20 && isolated_value(app, "docs.pa6.seq").empty(); ++f) {
      rt.render();
      isolated_frame(app, rt);
    }
    EXPECT_EQ(isolated_value(app, "docs.pa6.seq"), "7")
        << "the producer's post after the move never reached the resident in group 0";
  }
  EXPECT_EQ(se::detail::live_groups(app), 0u);
}

// PA-7 (S3d.1; S3d.R3b M5): Quit of a load:ed document's application stops its action where it
// runs, in an action group: quit_app kills each action on its own scheduler.
TEST(AriadneIsolatedDocs, PA07_QuitKillsAnActionInAnActionGroup) {
  cvc::app app;
  parallel_actions(app, 0, "2");
  Runtime rt(app, "ui.pa7");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, /*strict=*/true, /*quiet=*/true);
  Widget frag = group({menubar({menu("Mesh", {menu_action("Remesh", R"S((begin
                                    (state-set "remeshed" "started") (sleep 600)
                                    (state-set "remeshed" "done")))S")})}),
                       window_with_id("FE", "fe", true)});
  Widget m = group({frag});
  m.scope = "includes.fe_lab";
  m.app_name = "FE Lab";
  rt.set_root(group({menubar({menu("File", {})}), m}));
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  ASSERT_EQ(rt.action_groups().size(), 2u);
  const auto frames_until = [&](auto pred) {
    for (int frame = 0; frame < 200 && !pred(); ++frame) {
      rt.render();
      isolated_frame(app, rt);
    }
    return pred();
  };
  const auto in_action_groups = [&] {
    int n = 0;
    for (cvc::state_exec::exec_group *g : rt.action_groups())
      n += g->sched().process_count();
    return n;
  };
  mb.pick = "Remesh";
  rt.render();
  isolated_frame(app, rt);
  mb.pick.clear();
  ASSERT_TRUE(frames_until(
      [&] { return isolated_value(app, "ui.pa7.includes.fe_lab.remeshed") == "started"; }));
  EXPECT_EQ(in_action_groups(), 1) << "the Remesh action, asleep, in an action group";
  EXPECT_EQ(rt.isolated_group()->sched().process_count(), 0);
  mb.pick = "Quit FE Lab";
  rt.render();
  isolated_frame(app, rt);
  mb.pick.clear();
  EXPECT_TRUE(frames_until([&] { return in_action_groups() == 0; }))
      << "Quit left the action running in its action group";
  EXPECT_EQ(isolated_value(app, "ui.pa7.includes.fe_lab.remeshed"), "started");
}

// PA-7b (the SH12 follow-up, #1669): an action that ran in an action group and has ended leaves
// the child it spawned running there; Quit of its application stops that child too, as it stops
// the children in the document's own group.
TEST(AriadneIsolatedDocs, PA07b_QuitStopsAChildSpawnedInAnActionGroup) {
  cvc::app app;
  parallel_actions(app, 0, "2");
  Runtime rt(app, "ui.pa7b");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, /*strict=*/true, /*quiet=*/true);
  Widget frag = group({menubar({menu("Mesh", {menu_action("Spawn", R"S((begin
                                    (spawn "(while t (sleep 0.01))")
                                    (state-set "spawned" "1")))S")})}),
                       window_with_id("FE", "fe", true)});
  Widget m = group({frag});
  m.scope = "includes.fe_lab";
  m.app_name = "FE Lab";
  rt.set_root(group({menubar({menu("File", {})}), m}));
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  ASSERT_EQ(rt.action_groups().size(), 2u);
  const auto frames_until = [&](auto pred) {
    for (int frame = 0; frame < 200 && !pred(); ++frame) {
      rt.render();
      isolated_frame(app, rt);
    }
    return pred();
  };
  const auto in_action_groups = [&] {
    int n = 0;
    for (cvc::state_exec::exec_group *g : rt.action_groups())
      n += g->sched().process_count();
    return n;
  };
  mb.pick = "Spawn";
  rt.render();
  isolated_frame(app, rt);
  mb.pick.clear();
  ASSERT_TRUE(
      frames_until([&] { return isolated_value(app, "ui.pa7b.includes.fe_lab.spawned") == "1"; }));
  ASSERT_TRUE(frames_until([&] { return in_action_groups() == 1; }))
      << "the action ended; its child runs in the action group";
  mb.pick = "Quit FE Lab";
  rt.render();
  isolated_frame(app, rt);
  mb.pick.clear();
  EXPECT_TRUE(frames_until([&] { return in_action_groups() == 0; }))
      << "Quit left the spawned child running in its action group";
}

// PA-8 (S3d.1; S3d.R3b M5): a sandboxed principal's action stays in the document's group though no
// mounts: entry covers its scope (place_action's principal rule alone): the document's own scope,
// recorded as a remote principal.
TEST(AriadneIsolatedDocs, PA08_ASandboxedScopesActionStaysInTheDocumentsGroup) {
  namespace se = cvc::state_exec;
  cvc::app app;
  parallel_actions(app, 0, "2");
  ScopePrincipal who;
  who.principal = "remote:https://pa8.test";
  ASSERT_EQ(set_scope_principal(app, "docs.pa8", who), "");
  {
    Runtime rt(app, "docs.pa8");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({}, {}, true, true);
    rt.set_root(group({text("pa8")}));
    se::exec_group *g = rt.isolated_group();
    ASSERT_NE(g, nullptr) << rt.isolation_reason();
    ASSERT_EQ(rt.action_groups().size(), 2u);
    rt.run_program("(begin (state-set \"p\" 1) (sleep 600))", [](const std::string &) {});
    for (int f = 0; f < 50 && isolated_value(app, "docs.pa8.p").empty(); ++f)
      isolated_frame(app, rt);
    ASSERT_EQ(isolated_value(app, "docs.pa8.p"), "1");
    EXPECT_EQ(g->sched().process_count(), 1) << "the sandboxed action left the document's group";
    for (se::exec_group *a : rt.action_groups())
      EXPECT_EQ(a->sched().process_count(), 0) << a->opts().name;
  }
  clear_scope_principal(app, "docs.pa8");
}

// PA-9 (S3d.R3a M1; exec_group::options::host_family): a document's host_proxied bodies never run
// beside a step of its groups. With 3 action groups on the workers (CVC_EXEC_FORCE_MOVE), some
// actions call an `any` probe whose step raises a counter while it runs, and others call a
// host_proxied probe whose body samples the counter: parked calls, and calls through apply, two in
// a row (apply calls a native inline, under native nesting, so they cannot park: a worker waits for
// its body, or the frame's caller waits for the family), from steps the workers and the caller
// pump. Every body sees the counter at 0.
// Before the host family a body ran once its own group's pump ended, beside its siblings' steps.
TEST(AriadneIsolatedDocs, PA09_HostBodiesNeverRunBesideTheDocumentsSteps) {
  namespace se = cvc::state_exec;
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1"); // read when the pool is built, below
  cvc::app app;
  const unsigned workers = parallel_actions(app, 4, "3");
  cvc::state::instance(app)("ariadne.limits.action_max_steps").value(std::string("0"));
  auto in_step = std::make_shared<std::atomic<int>>(0);
  auto overlaps = std::make_shared<std::atomic<int>>(0);
  auto bodies = std::make_shared<std::atomic<int>>(0);
  register_action_intrinsics(
      app,
      [in_step](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "pa9-step",
                                  [in_step](std::span<const se::value_t>) -> se::value_t {
                                    in_step->fetch_add(1);
                                    volatile int sink = 0;
                                    for (int k = 0; k < 2000; ++k)
                                      sink = sink + k;
                                    in_step->fetch_sub(1);
                                    return se::value_t(std::monostate{});
                                  });
      },
      se::provider_affinity::any);
  register_action_intrinsics(
      app,
      [in_step, overlaps, bodies](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(
            env, "pa9-host",
            [in_step, overlaps, bodies](std::span<const se::value_t>) -> se::value_t {
              bodies->fetch_add(1);
              for (int k = 0; k < 200; ++k) {
                if (in_step->load() > 0) {
                  overlaps->fetch_add(1);
                  break;
                }
                volatile int sink = k;
                (void)sink;
              }
              return se::value_t(std::monostate{});
            });
      },
      se::provider_affinity::host_proxied);
  Runtime rt(app, "docs.pa9");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, true, true);
  rt.set_root(group({text("pa9")}));
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  ASSERT_EQ(rt.action_groups().size(), 3u);
  const int steps = s1b_under_sanitizer() ? 40 : 200;
  constexpr int kRounds = 15;
  int expected = 0;
  for (int round = 0; round < kRounds; ++round) {
    auto left = std::make_shared<int>(0);
    const auto done = [left](const std::string &) { --*left; };
    for (int i = 0; i < 3; ++i) {
      ++*left;
      rt.run_program("(begin (set i 0) (while (< i " + std::to_string(steps) +
                         ") (begin (pa9-step) (set i (+ i 1)))))",
                     done);
    }
    for (int i = 0; i < 2; ++i) {
      ++*left;
      rt.run_program("(begin (pa9-host) (pa9-host))", done);
    }
    ++*left;
    rt.run_program("(begin (apply pa9-host (list)) (apply pa9-host (list)))", done);
    expected += 6;
    ASSERT_TRUE(frames_until([&] { isolated_frame(app, rt); }, [&] { return *left == 0; }))
        << "round " << round << ": an action never ended";
  }
  std::printf("PA-9: %d host bodies at %u workers, %d beside a step of the document\n",
              bodies->load(), workers, overlaps->load());
  EXPECT_EQ(bodies->load(), expected);
  EXPECT_EQ(overlaps->load(), 0) << "a host body ran beside a step of the document's groups";
}

// PA-10 (S3d.R3a M2): (stream-info) and (stream-close) of one stream from two action groups at
// once: the info holds its stream while the close drops it from the table (no use after free: ASan,
// TSan), and both end.
TEST(AriadneIsolatedDocs, PA10_StreamInfoAndCloseFromTwoActionGroups) {
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1"); // read when the pool is built, below
  cvc::app app;
  parallel_actions(app, 2, "2");
  cvc::state::instance(app)("ariadne.limits.action_max_steps").value(std::string("0"));
  register_stream_intrinsics(app);
  Runtime rt(app, "docs.pa10");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, true, true);
  rt.set_root(group({text("pa10")}));
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  ASSERT_EQ(rt.action_groups().size(), 2u);
  const int infos = s1b_under_sanitizer() ? 60 : 300;
  for (int round = 0; round < 12; ++round) {
    const std::string id = "pa10cam" + std::to_string(round);
    std::string opened = "pending";
    rt.run_program("(state-set \"tok\" (get-attr (stream-open (dict \"id\" \"" + id +
                       "\" \"w\" 4 \"h\" 2 \"heartbeat_hz\" 0)) \"token\"))",
                   [&](const std::string &h) { opened = h; });
    ASSERT_TRUE(
        frames_until([&] { isolated_frame(app, rt); }, [&] { return opened != "pending"; }));
    ASSERT_EQ(opened, "");
    const std::string tok = isolated_value(app, "docs.pa10.tok");
    ASSERT_FALSE(tok.empty());
    std::string info = "pending", closed = "pending";
    rt.run_program("(begin (set i 0) (while (< i " + std::to_string(infos) +
                       ") (begin (stream-info \"" + tok + "\") (set i (+ i 1)))))",
                   [&](const std::string &h) { info = h; });
    rt.run_program("(begin (set i 0) (while (< i 30) (set i (+ i 1))) (stream-close \"" + tok +
                       "\"))",
                   [&](const std::string &h) { closed = h; });
    ASSERT_TRUE(frames_until([&] { isolated_frame(app, rt); },
                             [&] { return info != "pending" && closed != "pending"; }));
    EXPECT_EQ(info, "") << "round " << round;
    EXPECT_EQ(closed, "") << "round " << round;
  }
}

// PA-11 (S3d.R3b M3): AppRuntime::idle() counts a message still in a group's ingress once the
// document has action groups: an action in the action group sends on a channel its resident waits
// on in the document's group; after that frame the send waits in the document group's ingress (at
// threads 0 the groups are pumped in creation order), and idle() says so until it is delivered.
TEST(AriadneIsolatedDocs, PA11_IdleSeesAMessageBetweenGroups) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  parallel_actions(app, 0, "1");
  TempDocs paths;
  const std::string path = paths.write(
      "pa11", std::string(kS1bMeta) + "channels:\n"
                                      "  - box\n"
                                      "on_tick: |\n"
                                      "  (state-set \"got\" (get-attr (msg-recv \"box\") "
                                      "\"payload\"))\n"
                                      "root:\n"
                                      "  - text: pa11\n");
  MockBackend mb;
  AppRuntime art(app, "docs.pa11");
  art.set_backend(mb);
  art.load(path);
  ASSERT_NE(art.runtime().isolated_group(), nullptr) << art.runtime().isolation_reason();
  ASSERT_EQ(art.runtime().action_groups().size(), 1u);
  for (int f = 0; f < 3; ++f)
    s3d_frame(app, art); // the resident starts and waits on box
  std::string sent = "pending";
  art.run_program("(msg-send \"box\" \"x\")", [&](const std::string &h) { sent = h; });
  s3d_frame(app, art);
  ASSERT_EQ(sent, "");
  ASSERT_TRUE(found_value(app, "docs.pa11.got").empty())
      << "delivered in the frame it was sent: the groups were not pumped in creation order";
  EXPECT_FALSE(art.idle()) << "idle() missed the message waiting in the document group's ingress";
  EXPECT_TRUE(frames_until([&] { s3d_frame(app, art); },
                           [&] { return found_value(app, "docs.pa11.got") == "x"; }));
}

// PA-12 (S3d.R3a m3): a placement decided again between submit_action's choice of an action group
// and the action's context does not strand the action. A host handler, run in the drain before the
// program, registers a provider, so submit_action's ensure_placement decides again; its probe runs
// an `any` provider that registers a host_only one then, which a second decision would see (the
// document becomes `host`, its action groups retired). The action must run where it was placed:
// its write lands and its caller is told only after. Before the fix, make_action_context decided
// again, so a Debug build aborted on its assertion and a Release build ran the action in a retired,
// unpumped group, and told the caller it completed.
TEST(AriadneIsolatedDocs, PA12_ASecondDecisionDoesNotStrandAPlacedAction) {
  namespace se = cvc::state_exec;
  cvc::app app;
  parallel_actions(app, 0, "1");
  auto armed = std::make_shared<std::atomic<bool>>(false);
  register_action_intrinsics(
      app,
      [&app, armed](std::shared_ptr<se::environment>, se::intrinsics_context &) {
        if (armed->exchange(false))
          register_action_intrinsics(
              app,
              [](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
                se::builtins::register_fn(env, "pa12-host-only",
                                          [](std::span<const se::value_t>) -> se::value_t {
                                            return se::value_t(std::monostate{});
                                          });
              },
              se::provider_affinity::host_only);
      },
      se::provider_affinity::any);
  Runtime rt(app, "docs.pa12");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, true, true);
  rt.on("pa12-register", [&app, armed] {
    armed->store(true);
    register_action_intrinsics( // moves the providers' generation: the next submission decides
        app, [](std::shared_ptr<se::environment>, se::intrinsics_context &) {},
        se::provider_affinity::any);
  });
  rt.set_root(
      group({menubar({menu("Test", {menu_action("Register", "pa12-register")})}), text("pa12")}));
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  ASSERT_EQ(rt.action_groups().size(), 1u);
  for (int f = 0; f < 2; ++f) { // decided again with nothing running: still `any`, one group
    rt.render();
    isolated_frame(app, rt);
  }
  ASSERT_EQ(rt.action_groups().size(), 1u);
  std::string how = "pending", at_done;
  mb.pick = "Register";
  rt.render(); // queues the handler's event
  mb.pick.clear();
  rt.run_program("(state-set \"w\" 1)", [&](const std::string &h) {
    how = h;
    at_done = isolated_value(app, "docs.pa12.w");
  });
  for (int f = 0; f < 20 && how == "pending"; ++f)
    isolated_frame(app, rt);
  EXPECT_EQ(how, "");
  EXPECT_EQ(at_done, "1") << "the caller was told before the action's write";
  EXPECT_EQ(isolated_value(app, "docs.pa12.w"), "1") << "the action never ran";
}

namespace {

// For PA-13 and PA-14: an `any` probe that records the thread its step ran on, and a frame whose
// pump_all wakes no helper (each of the document's groups last pumped in 0 s, under the pool's
// inline_below), so its caller pumps the action group itself.
struct where_probe {
  std::mutex m;
  std::vector<std::thread::id> threads;
  void note() {
    std::lock_guard<std::mutex> lock(m);
    threads.push_back(std::this_thread::get_id());
  }
  bool all_on(std::thread::id t) {
    std::lock_guard<std::mutex> lock(m);
    return !threads.empty() &&
           std::all_of(threads.begin(), threads.end(), [t](std::thread::id x) { return x == t; });
  }
  void clear() {
    std::lock_guard<std::mutex> lock(m);
    threads.clear();
  }
};

void register_where_probe(cvc::app &app, const std::shared_ptr<where_probe> &w,
                          const std::string &name) {
  namespace se = cvc::state_exec;
  register_action_intrinsics(
      app,
      [w, name](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, name, [w](std::span<const se::value_t>) -> se::value_t {
          w->note();
          return se::value_t(std::monostate{});
        });
      },
      se::provider_affinity::any);
}

void caller_pumped_frame(cvc::app &app, Runtime &rt) {
  app.exec_pool().set_last_pump_for_test(*rt.isolated_group(), 0.0);
  for (cvc::state_exec::exec_group *g : rt.action_groups())
    app.exec_pool().set_last_pump_for_test(*g, 0.0);
  isolated_frame(app, rt);
}

// Turns a hang into a failure (rule 7: it bounds, it asserts no time).
struct hang_watchdog {
  std::atomic<bool> done{false};
  std::thread t;
  explicit hang_watchdog(const char *what)
      : t([this, what] {
          for (int i = 0; i < 1200 && !done.load(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
          if (!done.load()) {
            std::fprintf(stderr, "%s: hung\n", what);
            std::fflush(stderr);
            std::_Exit(3);
          }
        }) {}
  ~hang_watchdog() {
    done.store(true);
    t.join();
  }
};

} // namespace

// PA-13 (S3d skeptic #3): one group's host bodies run in the order they were queued, when the
// frame's caller pumps a group of a host family. An action's parkable call queues its body (it
// parks); a later action's call that cannot park (apply) waits for the family, then runs the
// earlier body first and its own after: it reads what the first one wrote.
TEST(AriadneIsolatedDocs, PA13_ACallThatCannotParkRunsAfterItsGroupsQueuedBodies) {
  namespace se = cvc::state_exec;
  cvc::app app;
  parallel_actions(app, 1, "1");
  auto where = std::make_shared<where_probe>();
  register_where_probe(app, where, "pa13-where");
  auto stored = std::make_shared<std::string>();
  register_action_intrinsics(
      app,
      [stored](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "pa13-set",
                                  [stored](std::span<const se::value_t> a) -> se::value_t {
                                    if (const auto *s = std::get_if<std::string>(&a[0].v))
                                      *stored = *s;
                                    return se::value_t(std::monostate{});
                                  });
        se::builtins::register_fn(
            env, "pa13-get",
            [stored](std::span<const se::value_t>) -> se::value_t { return se::value_t(*stored); });
      },
      se::provider_affinity::host_proxied);
  Runtime rt(app, "docs.pa13");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, true, true);
  rt.set_root(group({text("pa13")}));
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  ASSERT_EQ(rt.action_groups().size(), 1u);
  const std::thread::id frame_thread = std::this_thread::get_id();
  int on_caller = 0;
  for (int round = 0; round < 20 && on_caller == 0; ++round) {
    const std::string v = "v" + std::to_string(round);
    where->clear();
    std::string set_how = "pending", get_how = "pending";
    rt.run_program("(begin (pa13-where) (pa13-set \"" + v + "\"))",
                   [&](const std::string &h) { set_how = h; });
    rt.run_program("(begin (pa13-where) (state-set \"got\" (apply pa13-get (list))))",
                   [&](const std::string &h) { get_how = h; });
    caller_pumped_frame(app, rt);
    for (int f = 0; f < 20 && (set_how == "pending" || get_how == "pending"); ++f)
      isolated_frame(app, rt);
    ASSERT_EQ(set_how, "");
    ASSERT_EQ(get_how, "");
    if (!where->all_on(frame_thread))
      continue; // a worker pumped it: its bodies run in order at the join anyway
    ++on_caller;
    EXPECT_EQ(isolated_value(app, "docs.pa13.got"), v)
        << "the call that cannot park ran ahead of its group's queued body";
  }
  EXPECT_EQ(on_caller, 1) << "the frame's caller never pumped the action group";
}

// PA-14 (S3d skeptic #4): a host_proxied call made inside a body the frame's caller runs at a call
// that cannot park (its family held) runs inline, instead of waiting for the hold it is under.
TEST(AriadneIsolatedDocs, PA14_AProxiedCallInsideACallersBodyRunsInline) {
  namespace se = cvc::state_exec;
  cvc::app app;
  parallel_actions(app, 1, "1");
  auto where = std::make_shared<where_probe>();
  register_where_probe(app, where, "pa14-where");
  register_action_intrinsics(
      app,
      [](std::shared_ptr<se::environment> env, se::intrinsics_context &) {
        se::builtins::register_fn(env, "pa14-call", [](se::call_args a) -> se::value_t {
          return se::call_function(a.context(), a[0], {}, "pa14-call");
        });
        se::builtins::register_fn(env, "pa14-leaf", [](std::span<const se::value_t>) {
          return se::value_t(std::string("leaf"));
        });
      },
      se::provider_affinity::host_proxied);
  Runtime rt(app, "docs.pa14");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, true, true);
  rt.set_root(group({text("pa14")}));
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  ASSERT_EQ(rt.action_groups().size(), 1u);
  const std::thread::id frame_thread = std::this_thread::get_id();
  hang_watchdog dog("PA-14");
  int on_caller = 0;
  for (int round = 0; round < 20 && on_caller == 0; ++round) {
    where->clear();
    cvc::state::instance(app)("docs.pa14.r").value(std::string(""));
    std::string how = "pending";
    rt.run_program("(begin (pa14-where) (state-set \"r\" (apply pa14-call (list pa14-leaf))))",
                   [&](const std::string &h) { how = h; });
    caller_pumped_frame(app, rt);
    for (int f = 0; f < 20 && how == "pending"; ++f)
      isolated_frame(app, rt);
    ASSERT_EQ(how, "");
    EXPECT_EQ(isolated_value(app, "docs.pa14.r"), "leaf");
    on_caller += where->all_on(frame_thread) ? 1 : 0;
  }
  EXPECT_EQ(on_caller, 1) << "the frame's caller never pumped the action group";
}

// ---- Kind::Table's selection, Kind::Tree (SDK-7) ------------------------------------------------

namespace {
// A backend for selectable rows and trees, whose menus open as MenuBackend's do. Each
// begin_table_row is logged "row:<i>" (":sel" when drawn selected) and end_table_row "row_end";
// `row_events` holds what the user does to a row on the next walk that draws it (taken once).
// tree() logs "tree:<id>", keeps the view it was handed, and returns `tree_event` once.
struct SelectBackend : MenuBackend {
  std::map<int, TableRowEvent> row_events;
  std::map<int, TableRowOptions> row_opts; // what each row was drawn with, last walk
  TableRowEvent begin_table_row(const char *, int row, const TableRowOptions &o) override {
    rec("row:" + std::to_string(row) + (o.selected ? ":sel" : ""));
    row_opts[row] = o;
    const auto it = row_events.find(row);
    if (it == row_events.end())
      return {};
    const TableRowEvent e = it->second;
    row_events.erase(it);
    return e;
  }
  void end_table_row() override { rec("row_end"); }
  TreeView view;
  std::optional<TreeEvent> tree_event;
  TreeEvent tree(const char *, const char *id, const TreeView &v) override {
    rec(std::string("tree:") + id);
    view = v;
    const TreeEvent e = tree_event.value_or(TreeEvent{});
    tree_event.reset();
    return e;
  }
  // The nodes shown, each "<depth>:<id>", then "+" a closed branch, "-" an open one, "*" selected.
  std::vector<std::string> nodes() const {
    std::vector<std::string> out;
    for (const TreeNodeView &n : view.nodes)
      out.push_back(std::to_string(n.depth) + ":" + n.id + (n.branch ? (n.open ? "-" : "+") : "") +
                    (n.selected ? "*" : ""));
    return out;
  }
  int index_of(const std::string &id) const {
    for (std::size_t i = 0; i < view.nodes.size(); ++i)
      if (view.nodes[i].id == id)
        return static_cast<int>(i);
    return -1;
  }
};

// sample_table's columns over `rows` rows, its rows selected as `mode`.
Widget select_table(SelectMode mode, std::string rows = "3", std::string row_key = std::string()) {
  Widget t = sample_table(std::move(rows));
  auto spec = std::make_shared<TableSpec>(*t.table);
  spec->select.mode = mode;
  spec->row_key = std::move(row_key);
  t.table = std::move(spec);
  return t;
}
RowSelect &select_of(Widget &t) { return const_cast<TableSpec &>(*t.table).select; }
TableRowEvent row_click(bool ctrl = false, bool shift = false) {
  TableRowEvent e;
  e.clicked = true;
  e.ctrl = ctrl;
  e.shift = shift;
  return e;
}
void put(cvc::app &app, const std::string &path, const std::string &v) {
  cvc::state::instance(app)(path).value(v);
}
// A program that keeps the event's `row` and `key` (a table's) at <tag>.row and <tag>.key.
std::string keep_row(const std::string &tag) {
  return "(begin (state-set \"" + tag + ".row\" (get-attr event \"row\")) (state-set \"" + tag +
         ".key\" (get-attr event \"key\")))";
}
// ... and a tree node's `key`, `path`, `name` and `depth`.
std::string keep_node(const std::string &tag) {
  std::string p = "(begin";
  for (const char *f : {"key", "path", "name", "depth"})
    p += std::string(" (state-set \"") + tag + "." + f + "\" (get-attr event \"" + f + "\"))";
  return p + ")";
}

// data: two branches and a leaf at the top; volumes holds two volumes, each with a child.
void seed_tree_data(cvc::app &app) {
  put(app, "ui.data.meshes.skull.verts", "100");
  put(app, "ui.data.notes", "hi");
  put(app, "ui.data.volumes.bunny.dims", "64");
  put(app, "ui.data.volumes.head.dims", "128");
}
Widget data_tree(SelectMode mode = SelectMode::Single) { return tree("tr", "data", mode); }
TreeSpec &tree_of(Widget &w) { return const_cast<TreeSpec &>(*w.tree); }
} // namespace

// A table without select:, on_activate: or a menu draws its rows as before: no row brackets.
TEST(AriadneTableSelect, RowsThatDoNotSelectDrawAsBefore) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  rt.set_root(group({sample_table()}));
  rt.render();
  EXPECT_FALSE(be.saw_prefix("row:"));
  EXPECT_FALSE(be.saw("row_end"));
}

// begin_table_row comes in the row's first cell, before its widgets; end_table_row after its last
// cell's, before the next row's first cell.
TEST(AriadneTableSelect, EachRowIsBracketedInsideItsCells) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  rt.set_root(group({select_table(SelectMode::Single, "2")}));
  rt.render();
  EXPECT_EQ(be.times("row_end"), 2) << ::testing::PrintToString(be.log);
  const std::ptrdiff_t r0 = log_at(be, "row:0"), open0 = log_at(be, "text_line:open0"),
                       size0 = log_at(be, "text_line:size0"), r1 = log_at(be, "row:1"),
                       open1 = log_at(be, "text_line:open1");
  ASSERT_GE(r0, 1);
  EXPECT_EQ(be.log[static_cast<std::size_t>(r0 - 1)], "next_cell") << "in the row's first cell";
  EXPECT_LT(r0, open0);
  EXPECT_LT(size0, r1);
  EXPECT_LT(r1, open1);
  const auto end0 = std::find(be.log.begin() + size0, be.log.end(), "row_end") - be.log.begin();
  EXPECT_LT(end0, r1) << "the row ends before the next one begins";
  EXPECT_FALSE(be.row_opts[0].selected);
  EXPECT_TRUE(be.row_opts[0].select);
  EXPECT_FALSE(be.row_opts[0].multi);
  EXPECT_EQ(be.row_opts[0].rows, 2);
}

// A click selects the row (its index without row_key:), writes tree.<id>.selected, then runs
// on_select: with the row; never on load. The next walk draws it selected.
TEST(AriadneTableSelect, AClickSelectsTheRowAndRunsOnSelect) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  Widget t = select_table(SelectMode::Single);
  select_of(t).on_select = keep_row("got");
  rt.set_root(group({t}));
  rt.render();
  rt.drain();
  EXPECT_EQ(state_value(app, "ui.got.row"), "") << "not on load";
  be.row_events[1] = row_click();
  rt.render();
  rt.drain();
  EXPECT_EQ(state_value(app, "ui.tree.t.selected"), "1");
  EXPECT_EQ(state_value(app, "ui.got.row"), "1");
  EXPECT_EQ(state_value(app, "ui.got.key"), "1");
  be.log.clear();
  rt.render();
  EXPECT_TRUE(be.saw("row:1:sel")) << ::testing::PrintToString(be.log);
  EXPECT_TRUE(be.saw("row:0"));
  EXPECT_TRUE(be.saw("row:2"));
}

// row_key: names the rows in the selection (a cell's bind, {i} the row), and selection: is where it
// is kept; a write there from anywhere is what the rows show, and runs no on_select:.
TEST(AriadneTableSelect, RowKeyNamesTheRowsAndSelectionKeepsThem) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  put(app, "ui.items.0.name", "head");
  put(app, "ui.items.1.name", "bunny");
  put(app, "ui.items.2.name", "skull");
  Widget t = select_table(SelectMode::Single, "3", "items.{i}.name");
  select_of(t).selection = "app.current";
  select_of(t).on_select = keep_row("got");
  rt.set_root(group({t}));
  be.row_events[2] = row_click();
  rt.render();
  rt.drain();
  EXPECT_EQ(state_value(app, "ui.app.current"), "skull");
  EXPECT_EQ(state_value(app, "ui.got.key"), "skull");
  EXPECT_EQ(state_value(app, "ui.got.row"), "2");
  EXPECT_EQ(state_value(app, "ui.tree.t.selected"), "") << "selection: replaces tree.<id>.selected";
  put(app, "ui.got.key", "");
  put(app, "ui.app.current", "head");
  be.log.clear();
  rt.render();
  rt.drain();
  EXPECT_TRUE(be.saw("row:0:sel"));
  EXPECT_TRUE(be.saw("row:2"));
  EXPECT_EQ(state_value(app, "ui.got.key"), "") << "a write from elsewhere runs no on_select:";
}

// multi: a click takes the row alone, Ctrl toggles one, Shift takes the rows from the last row
// clicked, Ctrl+Shift adds them; the selection is the keys, one a line.
TEST(AriadneTableSelect, MultiCtrlTogglesAndShiftTakesARange) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  rt.set_root(group({select_table(SelectMode::Multi, "4")}));
  const auto click = [&](int row, bool ctrl, bool shift) {
    be.row_events[row] = row_click(ctrl, shift);
    rt.render();
    return state_value(app, "ui.tree.t.selected");
  };
  EXPECT_EQ(click(1, false, false), "1");
  EXPECT_EQ(click(3, false, true), "1\n2\n3") << "shift: from the last row clicked";
  EXPECT_EQ(click(2, true, false), "1\n3") << "ctrl: toggles one";
  EXPECT_EQ(click(0, true, true), "1\n3\n0\n2") << "ctrl+shift: the range added";
  EXPECT_EQ(click(2, false, false), "2") << "a plain click: the row alone";
  be.log.clear();
  put(app, "ui.tree.t.selected", "0\n3");
  rt.render();
  EXPECT_TRUE(be.saw("row:0:sel"));
  EXPECT_TRUE(be.saw("row:1"));
  EXPECT_TRUE(be.saw("row:3:sel"));
  EXPECT_TRUE(be.row_opts[0].multi);
}

// single: a click takes the row; Ctrl on the selected row clears the selection.
TEST(AriadneTableSelect, SingleCtrlOnTheSelectedRowClearsIt) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  rt.set_root(group({select_table(SelectMode::Single)}));
  be.row_events[0] = row_click();
  rt.render();
  EXPECT_EQ(state_value(app, "ui.tree.t.selected"), "0");
  be.row_events[2] = row_click(true, true);
  rt.render();
  EXPECT_EQ(state_value(app, "ui.tree.t.selected"), "2") << "single: one row, whatever is held";
  be.row_events[2] = row_click(true, false);
  rt.render();
  EXPECT_EQ(state_value(app, "ui.tree.t.selected"), "");
}

// The arrow keys' step selects the row the focus moved to, and stops at the ends.
TEST(AriadneTableSelect, AStepSelectsTheNextRow) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  Widget t = select_table(SelectMode::Single);
  select_of(t).on_select = keep_row("got");
  rt.set_root(group({t}));
  TableRowEvent down;
  down.step = 1;
  be.row_events[0] = down;
  rt.render();
  rt.drain();
  EXPECT_EQ(state_value(app, "ui.tree.t.selected"), "1");
  EXPECT_EQ(state_value(app, "ui.got.row"), "1") << "on_select: gets the row it went to";
  be.row_events[2] = down;
  rt.render();
  EXPECT_EQ(state_value(app, "ui.tree.t.selected"), "2") << "past the last row: the last";
}

// A double-click (or Enter) runs on_activate: with its row; with select: none the rows are still
// bracketed, drawn as not selecting, and a click selects nothing.
TEST(AriadneTableSelect, ADoubleClickRunsOnActivate) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  Widget t = select_table(SelectMode::Off);
  select_of(t).on_activate = keep_row("act");
  rt.set_root(group({t}));
  rt.render();
  EXPECT_TRUE(be.saw("row:0"));
  EXPECT_FALSE(be.row_opts[0].select);
  be.row_events[1] = row_click();
  rt.render();
  EXPECT_EQ(state_value(app, "ui.tree.t.selected"), "") << "select: none: a click selects nothing";
  TableRowEvent dbl;
  dbl.activated = true;
  be.row_events[2] = dbl;
  rt.render();
  rt.drain();
  EXPECT_EQ(state_value(app, "ui.act.row"), "2");
  EXPECT_EQ(state_value(app, "ui.act.key"), "2");
}

// A table's context_menu: is over the whole table (its area around the grid); asked for on a row,
// it selects that row first, and its items get the row in `event` (on: table).
TEST(AriadneTableSelect, ARowsMenuActsOnItsRowAndSelectsIt) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  put(app, "ui.items.0.name", "head");
  put(app, "ui.items.1.name", "bunny");
  put(app, "ui.items.2.name", "skull");
  Widget t = select_table(SelectMode::Multi, "3", "items.{i}.name");
  t = with_context_menu(t,
                        {menu_action("Close", "(begin (state-set \"on\" (get-attr event \"on\"))"
                                              " (state-set \"row\" (get-attr event \"row\"))"
                                              " (state-set \"key\" (get-attr event \"key\")))")});
  rt.set_root(group({window("W", {t})}));
  rt.render();
  EXPECT_EQ(be.areas, 0) << "its area is balanced";
  EXPECT_TRUE(be.saw("ctx_area:ctx:t:item"));
  EXPECT_LT(log_at(be, "ctx_area:ctx:t:item"), log_at(be, "begin_grid:cols=3"));
  EXPECT_LT(log_at(be, "end_grid"), log_at(be, "ctx_area_end"));
  put(app, "ui.tree.t.selected", "head");
  be.open_over = "item";
  TableRowEvent menu;
  menu.context = true;
  be.row_events[1] = menu;
  rt.render();
  EXPECT_TRUE(be.saw("menu_action:Close"));
  EXPECT_EQ(state_value(app, "ui.tree.t.selected"), "bunny") << "the row, alone";
  be.click = "Close";
  ASSERT_TRUE(pump_until(rt, [&] { return ctx_val(app, "ui.on") == "table"; }));
  EXPECT_EQ(ctx_val(app, "ui.row"), "1");
  EXPECT_EQ(ctx_val(app, "ui.key"), "bunny");
  // Asked for on a row already selected, the selection stays; opened by a key with no row, the
  // menu's row is the first selected one.
  put(app, "ui.tree.t.selected", "skull\nhead");
  put(app, "ui.on", "");
  be.open_over = "item";
  rt.render();
  be.click = "Close";
  ASSERT_TRUE(pump_until(rt, [&] { return ctx_val(app, "ui.on") == "table"; }));
  EXPECT_EQ(ctx_val(app, "ui.row"), "0") << "the first selected row shown";
  EXPECT_EQ(ctx_val(app, "ui.key"), "head");
  EXPECT_EQ(state_value(app, "ui.tree.t.selected"), "skull\nhead");
}

// A repeated table: the outer {i} reaches its selection: and handlers, and row_key:'s {i} stays
// the row.
TEST(AriadneTableSelect, ARepeatedTablesKeysTakeTheOuterIndexItsRowKeyTheRow) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  put(app, "ui.items.0.name", "a");
  put(app, "ui.items.1.name", "b");
  Widget t = select_table(SelectMode::Single, "2", "items.{i}.name");
  t.id = "t{i}";
  t.repeat = "2";
  select_of(t).selection = "sel.{i}";
  select_of(t).on_select = "(state-set \"last\" \"{i}\")";
  rt.set_root(group({t}));
  rt.render();
  be.row_events[1] = row_click(); // the first table's row 1 (the second table's comes after)
  rt.render();
  rt.drain();
  EXPECT_EQ(state_value(app, "ui.sel.0"), "b");
  EXPECT_EQ(state_value(app, "ui.sel.1"), "");
  EXPECT_EQ(state_value(app, "ui.last"), "0");
}

// The default row (a backend without one of its own): a checkbox, its click the row's, a toggle
// when many may be selected; a row that does not select draws none.
TEST(AriadneTableSelect, TheDefaultRowIsACheckbox) {
  MockBackend mb;
  mb.checkbox_by_label["##row"] = BoolEdit{true, true, true};
  TableRowOptions o;
  TableRowEvent e = mb.Backend::begin_table_row("r", 0, o);
  EXPECT_TRUE(mb.saw("checkbox:##row"));
  EXPECT_TRUE(e.clicked);
  EXPECT_FALSE(e.ctrl);
  o.multi = true;
  e = mb.Backend::begin_table_row("r", 0, o);
  EXPECT_TRUE(e.ctrl) << "multi: a toggle";
  mb.log.clear();
  o.select = false;
  e = mb.Backend::begin_table_row("r", 0, o);
  EXPECT_FALSE(mb.saw("checkbox:##row"));
  EXPECT_FALSE(e.clicked);
}

// --- Kind::Table, columns and cells from state (columns: {bind}, cells: {bind}) ---------------

namespace {
// A table "t" over `rows` rows whose columns are at the state key `cols` and its cells at `cells`
// ("" : none from state).
Widget state_table(std::string rows = "2", std::string cols = "runs.cols",
                   std::string cells = "runs.cells") {
  Widget t = table("t", {}, std::move(rows), {});
  auto spec = std::make_shared<TableSpec>(*t.table);
  spec->columns_bind = std::move(cols);
  spec->cells_bind = std::move(cells);
  t.table = std::move(spec);
  return t;
}
// Two columns at ui.runs.cols: world (96 px) and success (its label as its own value, sorting by
// success), over two rows of cells with row 1's success missing.
void seed_runs(cvc::app &app) {
  put(app, "ui.runs.cols.0.label", "world");
  put(app, "ui.runs.cols.0.width", "96");
  put(app, "ui.runs.cols.1", "success");
  put(app, "ui.runs.cols.1.sort", "success");
  put(app, "ui.runs.cells.0.0", "w0");
  put(app, "ui.runs.cells.0.1", "0.82");
  put(app, "ui.runs.cells.1.0", "w1");
}
} // namespace

// The columns are <key>.<j> while it exists, read each frame, the cells the text at
// <cells>.<i>.<j> (empty where there is none). A third column written between frames is drawn on
// the next, with its label from state, as a grid of its own; the same columns keep their grid.
TEST(AriadneTableFromState, TheColumnsAndCellsFollowState) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  seed_runs(app);
  rt.set_root(group({state_table()}));
  rt.render();
  EXPECT_EQ(mb.times("begin_grid:cols=2"), 1) << ::testing::PrintToString(mb.log);
  EXPECT_TRUE(mb.saw("table_header:world:0"));
  EXPECT_TRUE(mb.saw("table_header:success:0:s")) << "a column with only its label, and a sort";
  EXPECT_EQ(mb.times("next_cell"), 2 + 2 * 2) << "the header, then two rows of two";
  for (const char *cell : {"w0", "0.82", "w1"})
    EXPECT_EQ(mb.times(std::string("text_value:=") + cell), 1) << cell;
  EXPECT_EQ(mb.times("text_value:="), 1) << "row 1's success: there is none, so empty";
  EXPECT_LT(log_at(mb, "text_value:=w0"), log_at(mb, "push_id:1")) << "row 0, then row 1";
  ASSERT_EQ(mb.grid_widths.size(), 1u);
  ASSERT_EQ(mb.grid_widths[0].size(), 2u);
  EXPECT_EQ(mb.grid_widths[0][0].unit, Unit::Px);
  EXPECT_EQ(mb.grid_widths[0][0].value, 96.0f) << "width: as a col_widths entry";
  EXPECT_EQ(mb.grid_widths[0][1].unit, Unit::Auto);
  const std::string first = mb.grid_ids.at(0);
  EXPECT_EQ(first.rfind("t#", 0), 0u) << "its id, and the set of columns: " << first;

  mb.log.clear();
  mb.grid_ids.clear();
  rt.render();
  ASSERT_EQ(mb.grid_ids.size(), 1u);
  EXPECT_EQ(mb.grid_ids[0], first) << "the same columns: the same grid";

  put(app, "ui.runs.cols.2.label", "steps");
  put(app, "ui.runs.cells.0.2", "120");
  mb.log.clear();
  mb.grid_ids.clear();
  rt.render();
  EXPECT_EQ(mb.times("begin_grid:cols=3"), 1) << ::testing::PrintToString(mb.log);
  EXPECT_TRUE(mb.saw("table_header:steps:0"));
  EXPECT_EQ(mb.times("next_cell"), 3 + 2 * 3);
  EXPECT_EQ(mb.times("text_value:=120"), 1);
  EXPECT_EQ(mb.times("text_value:="), 2) << "row 1's success and steps";
  ASSERT_EQ(mb.grid_ids.size(), 1u);
  EXPECT_NE(mb.grid_ids[0], first) << "another set of columns: a grid of its own";
  EXPECT_EQ(mb.grid_ids[0].rfind("t#", 0), 0u);
  EXPECT_EQ(state_value(app, "ui.tree.t.column_labels"), "world\nsuccess\nsteps");

  // A label changed, the count not: another grid too. A sort: changed alone keeps it.
  put(app, "ui.runs.cols.2.label", "ticks");
  mb.grid_ids.clear();
  rt.render();
  const std::string relabelled = mb.grid_ids.at(0);
  EXPECT_NE(relabelled, first);
  put(app, "ui.runs.cols.2.sort", "ticks");
  mb.log.clear();
  mb.grid_ids.clear();
  rt.render();
  EXPECT_EQ(mb.grid_ids.at(0), relabelled) << "only its sort: the grid it was";
  EXPECT_TRUE(mb.saw("table_header:ticks:0:s"));
  const std::vector<std::string> w = rt.take_reactive_warnings();
  EXPECT_TRUE(w.empty()) << w.front();
}

// A sortable column from state sorts as the document's do: a click on its header writes its key
// (to bind:), then runs on:, which sees it; the header shows the way; a header with no sort does
// nothing.
TEST(AriadneTableFromState, ASortableColumnsHeaderWritesItsKey) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  seed_runs(app);
  Widget t = state_table();
  t.bind = "runs.sort";
  t.on = "(state-set \"seen\" (state-get \"runs.sort\"))";
  rt.set_root(group({t}));
  const auto click = [&](const std::string &label) {
    mb.click_header = label;
    rt.render();
    mb.click_header.clear();
    rt.drain();
  };
  click("success");
  EXPECT_EQ(state_value(app, "ui.runs.sort"), "success");
  EXPECT_EQ(state_value(app, "ui.seen"), "success") << "on: ran after the write";
  EXPECT_EQ(state_value(app, "ui.tree.t.sort"), "") << "a bind: replaces tree.<id>.sort";
  click("success");
  EXPECT_EQ(state_value(app, "ui.runs.sort"), "-success");
  mb.log.clear();
  rt.render();
  EXPECT_TRUE(mb.saw("table_header:success:-1:s")) << ::testing::PrintToString(mb.log);
  put(app, "ui.seen", "");
  click("world");
  EXPECT_EQ(state_value(app, "ui.runs.sort"), "-success") << "world has no sort";
  EXPECT_EQ(state_value(app, "ui.seen"), "");
}

// Rows of a table from state select and activate as any table's: a click selects the row by its
// row_key: and runs on_select:, a double-click runs on_activate:, both with the row in `event`.
TEST(AriadneTableFromState, SelectionAndActivationGiveTheRow) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  seed_runs(app);
  put(app, "ui.runs.keys.0", "3f2a91");
  put(app, "ui.runs.keys.1", "77c0de");
  Widget t = state_table();
  auto spec = std::make_shared<TableSpec>(*t.table);
  spec->select.mode = SelectMode::Single;
  spec->select.selection = "runs.sel";
  spec->select.on_select = keep_row("sel");
  spec->select.on_activate = keep_row("act");
  spec->row_key = "runs.keys.{i}";
  t.table = std::move(spec);
  rt.set_root(group({t}));
  rt.render();
  EXPECT_EQ(be.times("row_end"), 2) << ::testing::PrintToString(be.log);
  be.row_events[1] = row_click();
  rt.render();
  rt.drain();
  EXPECT_EQ(state_value(app, "ui.runs.sel"), "77c0de");
  EXPECT_EQ(state_value(app, "ui.sel.row"), "1");
  EXPECT_EQ(state_value(app, "ui.sel.key"), "77c0de");
  be.log.clear();
  rt.render();
  EXPECT_TRUE(be.saw("row:1:sel")) << ::testing::PrintToString(be.log);
  TableRowEvent dbl;
  dbl.activated = true;
  be.row_events[0] = dbl;
  rt.render();
  rt.drain();
  EXPECT_EQ(state_value(app, "ui.act.row"), "0");
  EXPECT_EQ(state_value(app, "ui.act.key"), "3f2a91");
}

// The widths persist at tree.<id>.columns with the labels they were drawn for at
// tree.<id>.column_labels: the same columns are seeded with them; widths with no labels, or
// another set's, are dropped (the key emptied), never applied to these columns, and the new
// columns' widths persist from the next frame on.
TEST(AriadneTableFromState, WidthsForOtherColumnsAreReseededNotMisapplied) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  seed_runs(app);
  put(app, "ui.tree.t.columns", "120,80"); // from before, for columns nobody named
  rt.set_root(group({state_table()}));
  rt.render();
  EXPECT_FALSE(mb.seeded_columns_called) << "widths with no labels are not these columns'";
  EXPECT_EQ(state_value(app, "ui.tree.t.column_labels"), "world\nsuccess");
  EXPECT_EQ(state_value(app, "ui.tree.t.columns"), "") << "dropped";

  mb.grid_columns_ret = {130.0f, 70.0f}; // as the user dragged them
  rt.render();
  EXPECT_EQ(state_value(app, "ui.tree.t.columns"), "130,70");
  mb.seeded_columns_called = false;
  rt.render();
  ASSERT_TRUE(mb.seeded_columns_called) << "the same columns: their widths";
  EXPECT_EQ(mb.seeded_columns, (std::vector<float>{130.0f, 70.0f}));

  // Another label, the same count: the widths were world's and success's, so not applied.
  put(app, "ui.runs.cols.1", "failure");
  put(app, "ui.runs.cols.1.label", "failure");
  mb.seeded_columns_called = false;
  mb.grid_columns_ret = {96.0f, 0.0f}; // the new grid's: its authored widths
  rt.render();
  EXPECT_FALSE(mb.seeded_columns_called) << "success's width is not failure's";
  EXPECT_EQ(state_value(app, "ui.tree.t.column_labels"), "world\nfailure");
  EXPECT_EQ(state_value(app, "ui.tree.t.columns"), "96,0") << "the new grid's, as drawn";
  mb.seeded_columns_called = false;
  rt.render();
  ASSERT_TRUE(mb.seeded_columns_called);
  EXPECT_EQ(mb.seeded_columns, (std::vector<float>{96.0f, 0.0f}));
}

// One from state and the other a list draws what it can: under columns from state, column j
// draws the list's cell j and a column past its end is empty; under a list of columns, the cells
// are read from state. No columns at the key draws nothing, and warns nothing.
TEST(AriadneTableFromState, MixedFormsDrawWhatTheyCanAndNoColumnsNothing) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  seed_runs(app);
  put(app, "ui.runs.cols.2.label", "steps");
  Widget listed = state_table("2", "runs.cols", "");
  listed.children = {text("a{i}"), text("b{i}")};
  rt.set_root(group({listed}));
  rt.render();
  EXPECT_EQ(mb.times("begin_grid:cols=3"), 1);
  EXPECT_EQ(mb.times("next_cell"), 3 + 2 * 3) << "every row has its three cells";
  for (const char *cell : {"a0", "b0", "a1", "b1"})
    EXPECT_TRUE(mb.saw(std::string("text_line:") + cell)) << cell;
  EXPECT_FALSE(mb.saw_prefix("text_value:")) << "the third column is empty";

  Widget fixed =
      table("t", {TableColumn{"world", Track{}, ""}, TableColumn{"success", Track{}, ""}}, "2", {});
  auto spec = std::make_shared<TableSpec>(*fixed.table);
  spec->cells_bind = "runs.cells";
  fixed.table = std::move(spec);
  mb.log.clear();
  mb.grid_ids.clear();
  rt.set_root(group({fixed}));
  rt.render();
  EXPECT_EQ(mb.times("begin_grid:cols=2"), 1);
  EXPECT_EQ(mb.grid_ids.at(0), "t") << "the document's columns: the table's own id";
  EXPECT_TRUE(mb.saw("text_value:=0.82"));
  EXPECT_EQ(mb.times("text_value:="), 1) << "row 1's success";
  EXPECT_EQ(state_value(app, "ui.tree.t.column_labels"), "world\nsuccess\nsteps")
      << "as the bound table left it: a static table writes none";

  mb.log.clear();
  rt.set_root(group({state_table("2", "runs.none")}));
  rt.render();
  EXPECT_FALSE(mb.saw_prefix("begin_grid")) << ::testing::PrintToString(mb.log);
  EXPECT_FALSE(mb.saw_prefix("table_header"));
  const std::vector<std::string> w = rt.take_reactive_warnings();
  EXPECT_TRUE(w.empty()) << w.front();
}

// A repeated table: the outer {i} reaches its columns' and cells' keys; each instance reads its
// own.
TEST(AriadneTableFromState, ARepeatedTableReadsItsOwnKeys) {
  cvc::app app;
  Runtime rt(app, "ui");
  MockBackend mb;
  rt.set_backend(&mb);
  put(app, "ui.v.0.cols.0", "alpha");
  put(app, "ui.v.0.cells.0.0", "a00");
  put(app, "ui.v.1.cols.0", "beta");
  put(app, "ui.v.1.cols.1", "gamma");
  put(app, "ui.v.1.cells.0.1", "b01");
  Widget t = state_table("1", "v.{i}.cols", "v.{i}.cells");
  t.id = "t{i}";
  t.repeat = "2";
  rt.set_root(group({t}));
  rt.render();
  EXPECT_EQ(mb.times("begin_grid:cols=1"), 1) << ::testing::PrintToString(mb.log);
  EXPECT_EQ(mb.times("begin_grid:cols=2"), 1);
  for (const char *h : {"alpha", "beta", "gamma"})
    EXPECT_TRUE(mb.saw(std::string("table_header:") + h + ":0")) << h;
  EXPECT_TRUE(mb.saw("text_value:=a00"));
  EXPECT_TRUE(mb.saw("text_value:=b01"));
  ASSERT_EQ(mb.grid_ids.size(), 2u);
  EXPECT_EQ(mb.grid_ids[0].rfind("t0#", 0), 0u) << mb.grid_ids[0];
  EXPECT_EQ(mb.grid_ids[1].rfind("t1#", 0), 0u) << mb.grid_ids[1];
}

// The root's children are the top nodes, in name order; a closed node lists no children, only
// whether it has any.
TEST(AriadneTree, TheRootsChildrenAreItsNodesInNameOrder) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  seed_tree_data(app);
  rt.set_root(group({data_tree()}));
  rt.render();
  EXPECT_TRUE(be.saw("tree:tr"));
  EXPECT_EQ(be.nodes(), (std::vector<std::string>{"0:meshes+", "0:notes", "0:volumes+"}));
  EXPECT_EQ(be.view.nodes[0].label, "meshes");
  EXPECT_TRUE(be.view.select);
  EXPECT_FALSE(be.view.multi);
}

// Opening a node writes tree.<id>.expanded and runs on_expand: with it; the next walk lists its
// children after it, a level deeper. Closing it takes them away again.
TEST(AriadneTree, OpeningANodeListsItsChildrenAndRunsOnExpand) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  seed_tree_data(app);
  Widget tr = data_tree();
  tree_of(tr).on_expand = keep_node("opened");
  rt.set_root(group({tr}));
  rt.render();
  TreeEvent open;
  open.toggled = be.index_of("volumes");
  be.tree_event = open;
  rt.render();
  rt.drain();
  EXPECT_EQ(state_value(app, "ui.tree.tr.expanded"), "volumes");
  EXPECT_EQ(state_value(app, "ui.opened.key"), "volumes");
  EXPECT_EQ(state_value(app, "ui.opened.path"), "data.volumes");
  EXPECT_EQ(state_value(app, "ui.opened.name"), "volumes");
  EXPECT_EQ(state_value(app, "ui.opened.depth"), "0");
  rt.render();
  EXPECT_EQ(be.nodes(), (std::vector<std::string>{"0:meshes+", "0:notes", "0:volumes-",
                                                  "1:volumes.bunny+", "1:volumes.head+"}));
  open.toggled = be.index_of("volumes.head");
  be.tree_event = open;
  rt.render();
  rt.render();
  EXPECT_EQ(state_value(app, "ui.tree.tr.expanded"), "volumes\nvolumes.head");
  EXPECT_EQ(be.nodes().back(), "2:volumes.head.dims");
  TreeEvent close;
  close.toggled = be.index_of("volumes");
  be.tree_event = close;
  rt.render();
  rt.render();
  EXPECT_EQ(state_value(app, "ui.tree.tr.expanded"), "volumes.head");
  EXPECT_EQ(be.nodes(), (std::vector<std::string>{"0:meshes+", "0:notes", "0:volumes+"}))
      << "a closed node's children go, though one of them stays open";
}

// A child a document adds in on_expand: shows on the next walk: a node waiting to be filled holds a
// placeholder child, so it can be opened.
TEST(AriadneTree, OnExpandCanFillTheNodeIn) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  put(app, "ui.files.docs.loading", "1");
  Widget tr = tree("files_tree", "files");
  tree_of(tr).on_expand = "(begin (state-set \"files.docs.a\" \"1\") (state-set \"files.docs.b\" "
                          "\"2\") (state-delete \"files.docs.loading\"))";
  rt.set_root(group({tr}));
  rt.render();
  ASSERT_EQ(be.nodes(), (std::vector<std::string>{"0:docs+"}));
  TreeEvent open;
  open.toggled = 0;
  be.tree_event = open;
  rt.render();
  ASSERT_TRUE(pump_until(rt, [&] { return be.nodes().size() == 3; }))
      << ::testing::PrintToString(be.nodes());
  EXPECT_EQ(be.nodes(), (std::vector<std::string>{"0:docs-", "1:docs.a", "1:docs.b"}));
}

// A click on a node selects it into tree.<id>.selected (its key, the path under the root) and
// runs on_select: with the node: key, path (as the document names it), name and depth.
TEST(AriadneTree, AClickSelectsANodeAndRunsOnSelect) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  seed_tree_data(app);
  put(app, "ui.tree.tr.expanded", "volumes");
  Widget tr = data_tree();
  tree_of(tr).select.on_select = keep_node("got");
  rt.set_root(group({tr}));
  rt.render();
  TreeEvent click;
  click.clicked = be.index_of("volumes.head");
  be.tree_event = click;
  rt.render();
  rt.drain();
  EXPECT_EQ(state_value(app, "ui.tree.tr.selected"), "volumes.head");
  EXPECT_EQ(state_value(app, "ui.got.key"), "volumes.head");
  EXPECT_EQ(state_value(app, "ui.got.path"), "data.volumes.head");
  EXPECT_EQ(state_value(app, "ui.got.name"), "head");
  EXPECT_EQ(state_value(app, "ui.got.depth"), "1");
  rt.render();
  EXPECT_TRUE(be.view.nodes[static_cast<std::size_t>(be.index_of("volumes.head"))].selected);
  // A selection: key holds it instead, and a write there is what the tree shows.
  Widget tr2 = data_tree();
  tree_of(tr2).select.selection = "app.current";
  rt.set_root(group({tr2}));
  put(app, "ui.app.current", "notes");
  rt.render();
  EXPECT_TRUE(be.view.nodes[static_cast<std::size_t>(be.index_of("notes"))].selected);
}

// multi: Shift takes the nodes shown between the last one clicked and this one; Ctrl toggles.
TEST(AriadneTree, MultiShiftTakesTheNodesShownBetween) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  seed_tree_data(app);
  put(app, "ui.tree.tr.expanded", "volumes");
  rt.set_root(group({data_tree(SelectMode::Multi)}));
  rt.render();
  const auto click = [&](const std::string &id, bool ctrl, bool shift) {
    TreeEvent e;
    e.clicked = be.index_of(id);
    e.ctrl = ctrl;
    e.shift = shift;
    be.tree_event = e;
    rt.render();
    return state_value(app, "ui.tree.tr.selected");
  };
  EXPECT_EQ(click("notes", false, false), "notes");
  EXPECT_EQ(click("volumes.bunny", false, true), "notes\nvolumes\nvolumes.bunny");
  EXPECT_EQ(click("volumes", true, false), "notes\nvolumes.bunny");
  EXPECT_TRUE(be.view.multi);
}

// field: is what a node shows, and that child is no node: a node whose only child it is has none.
TEST(AriadneTree, FieldIsTheLabelAndNoNode) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  put(app, "ui.ds.a.name", "Head volume");
  put(app, "ui.ds.b.name", "Bunny");
  put(app, "ui.ds.b.parts.ears.name", "Ears");
  Widget tr = tree("ds_tree", "ds");
  tree_of(tr).field = "name";
  put(app, "ui.tree.ds_tree.expanded", "b\nb.parts");
  rt.set_root(group({tr}));
  rt.render();
  EXPECT_EQ(be.nodes(), (std::vector<std::string>{"0:a", "0:b-", "1:b.parts-", "2:b.parts.ears"}));
  EXPECT_EQ(be.view.nodes[0].label, "Head volume");
  EXPECT_EQ(be.view.nodes[2].label, "parts") << "no field: its name";
  EXPECT_EQ(be.view.nodes[3].label, "Ears");
}

// depth: limits the levels: a node at the last level is a leaf, whatever it holds.
TEST(AriadneTree, DepthLimitsTheLevels) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  seed_tree_data(app);
  put(app, "ui.tree.tr.expanded", "volumes\nvolumes.head");
  Widget tr = data_tree();
  tree_of(tr).depth = 2;
  rt.set_root(group({tr}));
  rt.render();
  EXPECT_EQ(be.nodes(), (std::vector<std::string>{"0:meshes+", "0:notes", "0:volumes-",
                                                  "1:volumes.bunny", "1:volumes.head"}));
}

// A double-click (or Enter) runs on_activate: with the node.
TEST(AriadneTree, ADoubleClickRunsOnActivate) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  seed_tree_data(app);
  Widget tr = data_tree();
  tree_of(tr).select.on_activate = keep_node("act");
  rt.set_root(group({tr}));
  rt.render();
  TreeEvent dbl;
  dbl.activated = be.index_of("notes");
  be.tree_event = dbl;
  rt.render();
  rt.drain();
  EXPECT_EQ(state_value(app, "ui.act.path"), "data.notes");
  EXPECT_EQ(state_value(app, "ui.act.depth"), "0");
}

// A tree's context_menu: is over the whole tree; asked for on a node, it selects that node first
// and its items get the node (on: tree).
TEST(AriadneTree, ATreesMenuActsOnItsNode) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  seed_tree_data(app);
  put(app, "ui.tree.tr.expanded", "meshes");
  Widget tr = with_context_menu(
      data_tree(), {menu_action("Show", "(begin (state-set \"on\" (get-attr event \"on\"))"
                                        " (state-set \"path\" (get-attr event \"path\"))"
                                        " (state-set \"depth\" (get-attr event \"depth\")))")});
  rt.set_root(group({window("W", {tr})}));
  rt.render();
  EXPECT_EQ(be.areas, 0);
  EXPECT_LT(log_at(be, "ctx_area:ctx:tr:item"), log_at(be, "tree:tr"));
  be.open_over = "item";
  TreeEvent menu;
  menu.context = be.index_of("meshes.skull");
  be.tree_event = menu;
  rt.render();
  EXPECT_TRUE(be.saw("menu_action:Show"));
  EXPECT_EQ(state_value(app, "ui.tree.tr.selected"), "meshes.skull");
  be.click = "Show";
  ASSERT_TRUE(pump_until(rt, [&] { return ctx_val(app, "ui.on") == "tree"; }));
  EXPECT_EQ(ctx_val(app, "ui.path"), "data.meshes.skull");
  EXPECT_EQ(ctx_val(app, "ui.depth"), "1");
}

// A tree with no bind: has no root and draws nothing; a root with no children shows `empty`.
TEST(AriadneTree, NoRootDrawsNothingAndAnEmptyRootSaysSo) {
  cvc::app app;
  Runtime rt(app, "ui");
  SelectBackend be;
  rt.set_backend(&be);
  Widget none = tree("t0", "");
  Widget empty = tree("t1", "nothing.here");
  tree_of(empty).empty = "No data";
  rt.set_root(group({none, empty}));
  rt.render();
  EXPECT_FALSE(be.saw("tree:t0"));
  EXPECT_TRUE(be.saw("tree:t1"));
  EXPECT_TRUE(be.view.nodes.empty());
  EXPECT_EQ(be.view.empty, "No data");
}

// The default tree (a backend without one): a button a node, its marks and text, chosen while
// selected; a click selects it, and on a selected branch opens or closes it.
TEST(AriadneTree, TheDefaultTreeIsAButtonANode) {
  MockBackend mb;
  TreeView v;
  v.nodes = {{"a", "a", 0, true, false, false},
             {"a.x", "x", 1, false, false, true},
             {"b", "b", 0, true, true, true}};
  mb.click_button = "[-] b";
  TreeEvent e = mb.Backend::tree("Data", "t", v);
  EXPECT_TRUE(mb.saw("text_line:Data"));
  EXPECT_TRUE(mb.saw("button:[+] a"));
  EXPECT_TRUE(mb.saw("button:      x")) << ::testing::PrintToString(mb.log);
  EXPECT_EQ(e.toggled, 2) << "a selected branch: opened or closed";
  EXPECT_EQ(e.clicked, -1);
  mb.click_button = "[+] a";
  e = mb.Backend::tree("", "t", v);
  EXPECT_EQ(e.clicked, 0) << "a branch not selected: selected";
  EXPECT_EQ(e.toggled, -1);
}

// --- S3b (A) ---
//
// Threaded Stage 3, S3b.6: a document's spawn set (ariadne.exec.spawn_groups, S3-Q12). An isolated
// `any` document gets a spawn set of k groups beside its own (and its action groups), where its
// spawn-isolated children run; a group-0 or `host` document gets none, and its children run in the
// caller's group (the intrinsic's fallback). Oracles are outcomes and counts; nothing asserts time.

namespace {

// An app whose isolated documents get `spawns` spawn groups and `actions` action groups each, as
// parallel_actions (above) sets it up.
unsigned spawn_groups(cvc::app &app, unsigned threads, const std::string &spawns,
                      const std::string &actions = "0") {
  const unsigned got = parallel_actions(app, threads, actions);
  cvc::state::instance(app)("ariadne.exec.spawn_groups").value(spawns);
  return got;
}

// `text` as a DSL string literal.
std::string dsl_str(const std::string &text) {
  std::string out = "\"";
  for (const char c : text) {
    if (c == '"' || c == '\\')
      out += '\\';
    out += c;
  }
  return out + "\"";
}

// The spawn group (by index) whose scheduler has `pid`, or -1.
int spawn_group_of(Runtime &rt, int pid) {
  const std::vector<cvc::state_exec::exec_group *> groups = rt.spawn_groups();
  for (std::size_t i = 0; i < groups.size(); ++i)
    if (groups[i]->sched().get_process_info(pid))
      return static_cast<int>(i);
  return -1;
}

// The processes, live or not yet reaped, in the document's spawn groups.
std::size_t in_spawn_groups(Runtime &rt) {
  std::size_t n = 0;
  for (cvc::state_exec::exec_group *g : rt.spawn_groups())
    n += g->sched().list_processes().size();
  return n;
}

// A program that writes the pid of a spawn-isolated child of `child` at `key`, then waits on
// `channel` (strict policies declare it) for good.
std::string spawn_and_park(const std::string &child, const std::string &key,
                           const std::string &channel) {
  return "(begin (state-set " + dsl_str(key) + " (spawn-isolated " + dsl_str(child) +
         ")) (msg-recv " + dsl_str(channel) + "))";
}

} // namespace

// spawn_groups unset, 0 or not a whole number: an isolated document has no spawn set (none is
// registered for its owner), and an action's spawn-isolated child runs in the caller's group, the
// document's (the intrinsic's fallback, S3-Q4).
TEST(AriadneIsolatedDocs, S3bA_NoSpawnSetRunsTheChildInTheDocumentsGroup) {
  namespace se = cvc::state_exec;
  for (const char *setting : {"", "0", "two"}) {
    SCOPED_TRACE(std::string("spawn_groups: ") + setting);
    cvc::app app;
    if (*setting)
      spawn_groups(app, 0, setting);
    else
      isolate_documents(app, 0);
    Runtime rt(app, "docs.sa1");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({"sa1.never"}, {}, true, true);
    rt.set_root(group({text("sa1")}));
    se::exec_group *g = rt.isolated_group();
    ASSERT_NE(g, nullptr) << rt.isolation_reason();
    EXPECT_TRUE(rt.spawn_groups().empty());
    EXPECT_EQ(se::detail::live_groups(app), 1u);
    EXPECT_TRUE(app.exec_router().spawn_targets_of(g->opts().owner) == nullptr)
        << "a spawn set is registered";
    rt.run_program(spawn_and_park("(begin (msg-recv \"sa1.never\"))", "cpid", "sa1.never"),
                   [](const std::string &) {});
    for (int f = 0; f < 50 && isolated_value(app, "docs.sa1.cpid").empty(); ++f)
      isolated_frame(app, rt);
    ASSERT_FALSE(isolated_value(app, "docs.sa1.cpid").empty()) << "the action never spawned";
    const int cpid = std::stoi(isolated_value(app, "docs.sa1.cpid"));
    const std::optional<se::process_info> info = g->sched().get_process_info(cpid);
    ASSERT_TRUE(info.has_value()) << "the child did not run in the document's group";
    EXPECT_FALSE(se::is_finished(info->status)) << se::to_string(info->status);
  }
}

// spawn_groups 2 on an isolated `any` document: two spawn groups of its owner (`any`, no prefix,
// not islands, in the document's host family). Two actions each spawn-isolate a child, one after
// the other: each child runs in a spawn group, the second in the one the first left empty (the
// fewest live), and reports to its parent by message on a document channel; let go, each ends and
// the sweep reaps it from its group. A child's fork and plain spawn run in its spawn group too, and
// are reaped there (that group's own record). Driven by drain() alone: pump_frame's fallback pumps
// the spawn groups. CVC_EXEC_FORCE_MOVE pumps each group on another thread than last time (TSan).
TEST(AriadneIsolatedDocs, S3bA_ASpawnSetRunsTheChildrenAndTheSweepReapsThem) {
  namespace se = cvc::state_exec;
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1"); // read when the pool is built, below
  cvc::app app;
  spawn_groups(app, 2, "2");
  Runtime rt(app, "docs.sa2");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({"sa2.up", "sa2.go0", "sa2.go1"}, {}, true, true);
  rt.set_root(group({text("sa2")}));
  se::exec_group *g = rt.isolated_group();
  ASSERT_NE(g, nullptr) << rt.isolation_reason();
  EXPECT_TRUE(rt.action_groups().empty());
  const std::vector<se::exec_group *> spawns = rt.spawn_groups();
  ASSERT_EQ(spawns.size(), 2u);
  for (se::exec_group *s : spawns) {
    EXPECT_STREQ(affinity_name(s->opts().affinity), "any");
    EXPECT_FALSE(s->opts().island) << s->opts().name;
    EXPECT_TRUE(s->opts().channel_prefixes.empty()) << s->opts().name;
    EXPECT_EQ(s->opts().owner, g->opts().owner);
    EXPECT_TRUE(s->opts().host_family != nullptr && s->opts().host_family == g->opts().host_family)
        << s->opts().name << " is not in the document's host family";
  }
  EXPECT_EQ(se::detail::live_groups(app), 3u);
  constexpr int kBudgetMs = 30000; // a hang guard only
  int at[2] = {-1, -1};
  int cpid[2] = {-1, -1};
  for (int k = 0; k < 2; ++k) {
    const std::string n = std::to_string(k);
    const std::string child = "(begin (msg-send \"sa2.up\" \"hello " + n +
                              "\") (msg-recv \"sa2.go" + n + "\") (state-set \"end" + n + "\" 1))";
    std::string how = "pending";
    rt.run_program("(begin (state-set \"c" + n + "\" (spawn-isolated " + dsl_str(child) +
                       ")) (state-set \"got" + n +
                       "\" (get-attr (msg-recv \"sa2.up\") \"payload\")))",
                   [&how](const std::string &h) { how = h; });
    ASSERT_TRUE(pump_until(rt, [&] { return how != "pending"; }, kBudgetMs)) << "child " << n;
    EXPECT_EQ(how, "") << "child " << n;
    EXPECT_EQ(isolated_value(app, "docs.sa2.got" + n), "hello " + n);
    cpid[k] = std::stoi(isolated_value(app, "docs.sa2.c" + n));
    at[k] = spawn_group_of(rt, cpid[k]);
    EXPECT_GE(at[k], 0) << "child " << n << " did not run in a spawn group";
    EXPECT_FALSE(g->sched().get_process_info(cpid[k]).has_value())
        << "child " << n << " ran in the document's group";
  }
  EXPECT_NE(at[0], at[1]) << "the second child was not placed in the group with the fewest live";
  std::string how = "pending";
  rt.run_program("(begin (msg-send \"sa2.go0\" \"x\") (msg-send \"sa2.go1\" \"x\"))",
                 [&how](const std::string &h) { how = h; });
  const auto reaped = [&] {
    for (int k = 0; k < 2; ++k)
      if (at[k] >= 0 && spawns[static_cast<std::size_t>(at[k])]->sched().get_process_info(cpid[k]))
        return false;
    return true;
  };
  EXPECT_TRUE(pump_until(
      rt,
      [&] {
        return isolated_value(app, "docs.sa2.end0") == "1" &&
               isolated_value(app, "docs.sa2.end1") == "1" && reaped();
      },
      kBudgetMs))
      << "a child did not end, or the sweep did not reap it from its spawn group";
  EXPECT_EQ(how, "");

  // A child that spawns and forks: all three in spawn groups, all reaped there once they end.
  const std::string child = "(begin (spawn \"(state-set \\\"g\\\" 1)\") (set c (fork)) "
                            "(state-set (if (= c 0) \"f\" \"c\") 1))";
  how = "pending";
  rt.run_program("(spawn-isolated " + dsl_str(child) + ")",
                 [&how](const std::string &h) { how = h; });
  EXPECT_TRUE(pump_until(
      rt,
      [&] {
        return isolated_value(app, "docs.sa2.g") == "1" &&
               isolated_value(app, "docs.sa2.f") == "1" &&
               isolated_value(app, "docs.sa2.c") == "1" && in_spawn_groups(rt) == 0;
      },
      kBudgetMs))
      << in_spawn_groups(rt) << " process(es) left in the spawn groups";
  EXPECT_EQ(how, "");
  EXPECT_EQ(g->sched().list_processes().size(), 0u);
}

// A group-0 document and a `host` one get no spawn set at any setting: their spawn-isolated child
// runs in their own group (S3-Q12).
TEST(AriadneIsolatedDocs, S3bA_AGroupZeroOrHostDocumentHasNoSpawnSet) {
  namespace se = cvc::state_exec;
  { // a host-affinity document
    cvc::app app;
    spawn_groups(app, 0, "2");
    Runtime rt(app, "scene.sa3");
    rt.declare_thread_affine_prefix("scene");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({"sa3.never"}, {}, true, true);
    rt.set_root(group({text("host")}));
    se::exec_group *g = rt.isolated_group();
    ASSERT_NE(g, nullptr) << rt.isolation_reason();
    EXPECT_EQ(g->opts().affinity, se::group_affinity::host);
    EXPECT_TRUE(rt.spawn_groups().empty());
    EXPECT_EQ(se::detail::live_groups(app), 1u);
    EXPECT_TRUE(g->opts().host_family == nullptr)
        << "a host family with no group beside the document's";
    rt.run_program(spawn_and_park("(begin (msg-recv \"sa3.never\"))", "cpid", "sa3.never"),
                   [](const std::string &) {});
    for (int f = 0; f < 50 && isolated_value(app, "scene.sa3.cpid").empty(); ++f)
      isolated_frame(app, rt);
    ASSERT_FALSE(isolated_value(app, "scene.sa3.cpid").empty()) << "the action never spawned";
    EXPECT_TRUE(g->sched().get_process_info(std::stoi(isolated_value(app, "scene.sa3.cpid"))))
        << "the child did not run in the document's group";
  }
  { // group 0 (isolation off)
    cvc::app app;
    spawn_groups(app, 0, "2");
    cvc::state::instance(app)("ariadne.exec.isolate_documents").value(std::string("false"));
    Runtime rt(app, "docs.sa3z");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({"sa3.never"}, {}, true, true);
    rt.set_root(group({text("zero")}));
    EXPECT_EQ(rt.isolated_group(), nullptr);
    EXPECT_TRUE(rt.spawn_groups().empty());
    EXPECT_EQ(se::detail::live_groups(app), 0u);
    rt.run_program(spawn_and_park("(begin (msg-recv \"sa3.never\"))", "cpid", "sa3.never"),
                   [](const std::string &) {});
    for (int f = 0; f < 50 && isolated_value(app, "docs.sa3z.cpid").empty(); ++f)
      isolated_frame(app, rt);
    ASSERT_FALSE(isolated_value(app, "docs.sa3z.cpid").empty()) << "the action never spawned";
    EXPECT_TRUE(
        app.exec_scheduler().get_process_info(std::stoi(isolated_value(app, "docs.sa3z.cpid"))))
        << "the child did not run in group 0";
    EXPECT_EQ(se::detail::live_groups(app), 0u);
  }
}

// A placement change retires the spawn set with the document's group (S3-Q12): its child is
// killed (the pool's kill_owner) and gone from the directory, its parked parent is told it did not
// complete, a new set is made at once with the groups the setting now asks for (no "has a spawn
// set already"), and the retired groups go at the next drain. The new set takes the next child. A
// document that turns ineligible moves to group 0 with no set: none is registered, its groups have
// left the router, and its spawn-isolated runs in group 0.
TEST(AriadneIsolatedDocs, S3bA_AMoveRetiresTheSpawnSetAndMakesANewOne) {
  namespace se = cvc::state_exec;
  cvc::app app;
  spawn_groups(app, 0, "2");
  {
    Runtime rt(app, "docs.sa4");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({"sa4.never"}, {}, true, true);
    rt.set_root(group({text("first")}));
    ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
    const std::string owner = rt.isolated_group()->opts().owner;
    ASSERT_EQ(rt.spawn_groups().size(), 2u);
    EXPECT_EQ(se::detail::live_groups(app), 3u);
    const std::string parked =
        spawn_and_park("(begin (msg-recv \"sa4.never\"))", "cpid", "sa4.never");
    // Frames until the action wrote its child's pid and the child is in a spawn group (made at
    // that group's next drain): the pid, or -1.
    const auto spawned_child = [&] {
      for (int f = 0; f < 50; ++f) {
        const std::string v = isolated_value(app, "docs.sa4.cpid");
        if (!v.empty() && spawn_group_of(rt, std::stoi(v)) >= 0)
          return std::stoi(v);
        isolated_frame(app, rt);
      }
      return -1;
    };
    std::string how = "pending";
    rt.run_program(parked, [&](const std::string &h) { how = h; });
    int cpid = spawned_child();
    ASSERT_GE(cpid, 0) << "the child did not run in a spawn group";
    ASSERT_TRUE(app.exec_router().directory().find(cpid).has_value());

    // Read again at the next placement: three spawn groups, in a new set.
    cvc::state &tree = cvc::state::instance(app);
    tree("ariadne.exec.spawn_groups").value(std::string("3"));
    rt.set_root(group({text("second")}));
    rt.render();
    ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
    EXPECT_EQ(rt.isolation_reason(), "");
    EXPECT_EQ(rt.spawn_groups().size(), 3u);
    EXPECT_TRUE(app.exec_router().spawn_targets_of(owner) != nullptr)
        << "the new set is not registered";
    EXPECT_EQ(how, "did not complete: the document moved to another group");
    EXPECT_FALSE(app.exec_router().directory().find(cpid).has_value()) << "the child was left";
    EXPECT_EQ(se::detail::live_groups(app), 7u)
        << "the new groups, and the retired ones until a drain";
    isolated_frame(app, rt);
    EXPECT_EQ(se::detail::live_groups(app), 4u) << "the retired groups did not go";

    // The new set takes the next child.
    tree("docs.sa4.cpid").value(std::string(""));
    how = "pending";
    rt.run_program(parked, [&](const std::string &h) { how = h; });
    cpid = spawned_child();
    ASSERT_GE(cpid, 0) << "the child did not run in the new set";

    // Ineligible: a writable link: hole out of the prefix.
    tree("outside.v").value(std::string("seed"));
    Widget mount = group({text("module")});
    mount.scope = "mod";
    mount.links = {LinkHole{"out", "/outside.v", true}};
    rt.set_root(group({mount}));
    rt.render();
    EXPECT_EQ(rt.isolated_group(), nullptr);
    EXPECT_TRUE(rt.spawn_groups().empty());
    EXPECT_EQ(how, "did not complete: the document moved to another group");
    EXPECT_TRUE(app.exec_router().spawn_targets_of(owner) == nullptr)
        << "the retired set is registered";
    EXPECT_FALSE(app.exec_router().directory().find(cpid).has_value()) << "the child was left";
    EXPECT_FALSE(app.exec_router().active()) << "a retired group is still registered";
    isolated_frame(app, rt);
    EXPECT_EQ(se::detail::live_groups(app), 0u) << "a retired group did not go";
    // In group 0, its spawn-isolated child runs there.
    tree("docs.sa4.cpid").value(std::string(""));
    rt.run_program(parked, [](const std::string &) {});
    for (int f = 0; f < 50 && isolated_value(app, "docs.sa4.cpid").empty(); ++f)
      isolated_frame(app, rt);
    ASSERT_FALSE(isolated_value(app, "docs.sa4.cpid").empty()) << "the action never spawned";
    EXPECT_TRUE(
        app.exec_scheduler().get_process_info(std::stoi(isolated_value(app, "docs.sa4.cpid"))))
        << "the child did not run in group 0";
  }
  EXPECT_EQ(se::detail::live_groups(app), 0u);
}

// A Runtime torn down with children alive in its spawn groups, each with a fork and a plain spawn
// of its own there, beside its actions parked in its action groups (S3-Q12's ~Impl): the pool's
// kill_owner, the set's teardown and each group's kills end every one before the contexts go
// (ASan), the directory names none after, and no group of the document is left. CVC_EXEC_FORCE_MOVE
// puts the groups on the workers, so the spawns (spawn_child on the parent's thread, the records on
// the spawn groups' threads) run on several threads at once (TSan).
TEST(AriadneIsolatedDocs, S3bA_TeardownWithChildrenInTheSpawnGroups) {
  namespace se = cvc::state_exec;
  isolated_env_var force("CVC_EXEC_FORCE_MOVE", "1"); // read when the pool is built, below
  cvc::app app;
  spawn_groups(app, 2, "2", "2");
  std::vector<int> pids;
  {
    Runtime rt(app, "docs.sa5");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({"sa5.never"}, {}, true, true);
    rt.set_root(group({text("sa5")}));
    ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
    ASSERT_EQ(rt.action_groups().size(), 2u);
    ASSERT_EQ(rt.spawn_groups().size(), 2u);
    EXPECT_EQ(se::detail::live_groups(app), 5u);
    // Each action's child, its fork and its own child mark their key, then park: 16 keys.
    for (int i = 0; i < 4; ++i) {
      const std::string n = std::to_string(i);
      const std::string grand = "(begin (state-set \"g" + n + "\" 1) (msg-recv \"sa5.never\"))";
      const std::string child = "(begin (spawn " + dsl_str(grand) +
                                ") (set c (fork)) (state-set (if (= c 0) \"f" + n + "\" \"c" + n +
                                "\") 1) (msg-recv \"sa5.never\"))";
      rt.run_program("(begin (spawn-isolated " + dsl_str(child) + ") (state-set \"a" + n +
                         "\" 1) (msg-recv \"sa5.never\"))",
                     [](const std::string &) {});
    }
    const auto parked = [&] {
      for (int i = 0; i < 4; ++i)
        for (const char *k : {"a", "c", "f", "g"})
          if (isolated_value(app, "docs.sa5." + std::string(k) + std::to_string(i)) != "1")
            return false;
      return true;
    };
    for (int f = 0; f < 200 && !parked(); ++f)
      isolated_frame(app, rt);
    ASSERT_TRUE(parked()) << "not every action, child, fork and grandchild parked";
    EXPECT_EQ(in_spawn_groups(rt), 12u);
    for (se::exec_group *g : rt.spawn_groups())
      for (const se::process_info &p : g->sched().list_processes())
        pids.push_back(p.pid);
    std::size_t actions = 0;
    for (se::exec_group *g : rt.action_groups())
      actions += g->sched().list_processes().size();
    EXPECT_EQ(actions, 4u);
    EXPECT_EQ(rt.isolated_group()->sched().list_processes().size(), 0u);
  }
  EXPECT_EQ(se::detail::live_groups(app), 0u);
  ASSERT_EQ(pids.size(), 12u);
  for (const int pid : pids)
    EXPECT_FALSE(app.exec_router().directory().find(pid).has_value())
        << "pid " << pid << " is still in the directory";
  app.exec_pump_frame(); // its groups are no frame groups any more
}

// A sandboxed principal's spawn-isolated still raises PermissionError with a spawn set (S3d's
// refusal, unchanged), and has? does not see it; a local mount's and the document's own children
// run (in the spawn groups) and write their scopes.
TEST(AriadneIsolatedDocs, S3bA_ASandboxStillRefusesSpawnIsolated) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  spawn_groups(app, 0, "2", "2");
  S3dShell shell(app, "docs.sa6", "sa6");
  Runtime &rt = shell.rt();
  ASSERT_TRUE(shell.opened());
  ASSERT_EQ(rt.spawn_groups().size(), 2u);
  std::string sbx = "pending", loc = "pending", doc = "pending";
  const std::string program = "(begin (state-set \"has\" (if (has? \"spawn-isolated\") \"yes\" "
                              "\"no\")) (spawn-isolated \"(state-set \\\"ran\\\" 1)\"))";
  ASSERT_TRUE(rt.run_program_in_mount("sbx", program, [&](const std::string &h) { sbx = h; }));
  ASSERT_TRUE(rt.run_program_in_mount("loc", program, [&](const std::string &h) { loc = h; }));
  rt.run_program(program, [&](const std::string &h) { doc = h; });
  ASSERT_TRUE(pump_until(rt, [&] {
    return sbx != "pending" && loc != "pending" && doc != "pending" &&
           peek(app, "docs.sa6.ran") == "1" && peek(app, "docs.sa6.includes.loc.ran") == "1";
  }));
  EXPECT_NE(sbx.find("PermissionError"), std::string::npos) << sbx;
  EXPECT_NE(sbx.find("not allowed in a sandbox"), std::string::npos) << sbx;
  EXPECT_EQ(peek(app, "docs.sa6.includes.sbx.has"), "no");
  EXPECT_TRUE(peek(app, "docs.sa6.includes.sbx.ran").empty());
  EXPECT_EQ(loc, "");
  EXPECT_EQ(doc, "");
  EXPECT_EQ(peek(app, "docs.sa6.includes.loc.has"), "yes");
}

// A spawn-isolated child opens no stream (S3-Q4's view: the Runtime's document scope is not shared
// across threads, so the child's context has none), so the spawn groups own no stream that a move
// would have to re-point; the document's own action opens one, as before.
TEST(AriadneIsolatedDocs, S3bA_ASpawnChildHasNoDocumentScope) {
  cvc::app app;
  spawn_groups(app, 0, "1");
  register_stream_intrinsics(app);
  Runtime rt(app, "docs.sa7");
  MockBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, true, true);
  rt.set_root(group({text("sa7")}));
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  ASSERT_EQ(rt.spawn_groups().size(), 1u);
  EXPECT_FALSE(rt.document_scope().shared_across_threads());
  const std::string open =
      "(stream-open (dict \"id\" \"sa7cam\" \"w\" 4 \"h\" 2 \"heartbeat_hz\" 0))";
  rt.run_program("(spawn-isolated " +
                     dsl_str("(state-set \"err\" (get-attr " + open + " \"error\"))") + ")",
                 [](const std::string &) {});
  for (int f = 0; f < 50 && found_value(app, "docs.sa7.err").empty(); ++f)
    isolated_frame(app, rt);
  EXPECT_NE(found_value(app, "docs.sa7.err").find("no document scope"), std::string::npos)
      << found_value(app, "docs.sa7.err");
  std::string how = "pending";
  rt.run_program("(state-set \"tok\" (get-attr " + open + " \"token\"))",
                 [&](const std::string &h) { how = h; });
  for (int f = 0; f < 50 && how == "pending"; ++f)
    isolated_frame(app, rt);
  EXPECT_EQ(how, "");
  EXPECT_FALSE(found_value(app, "docs.sa7.tok").empty());
}

// AppRuntime::idle() counts the spawn groups (S3-Q12): a child's message on a document channel
// still in the document group's ingress (at threads 0 the groups are pumped in creation order, the
// spawn group after the document's), then a child still running between frames in its spawn group.
TEST(AriadneIsolatedDocs, S3bA_IdleCountsTheSpawnGroups) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  spawn_groups(app, 0, "1");
  TempDocs paths;
  const std::string path = paths.write(
      "sa8", std::string(kS1bMeta) + "channels:\n"
                                     "  - box\n"
                                     "on_tick: |\n"
                                     "  (state-set \"got\" (get-attr (msg-recv \"box\") "
                                     "\"payload\"))\n"
                                     "root:\n"
                                     "  - text: sa8\n");
  MockBackend mb;
  AppRuntime art(app, "docs.sa8");
  art.set_backend(mb);
  art.load(path);
  ASSERT_NE(art.runtime().isolated_group(), nullptr) << art.runtime().isolation_reason();
  ASSERT_TRUE(art.runtime().action_groups().empty());
  ASSERT_EQ(art.runtime().spawn_groups().size(), 1u);
  for (int f = 0; f < 3; ++f)
    s3d_frame(app, art); // the resident starts and waits on box
  std::string sent = "pending";
  art.run_program("(spawn-isolated \"(msg-send \\\"box\\\" \\\"x\\\")\")",
                  [&](const std::string &h) { sent = h; });
  s3d_frame(app, art);
  ASSERT_EQ(sent, "");
  ASSERT_TRUE(found_value(app, "docs.sa8.got").empty())
      << "delivered in the frame it was sent: the groups were not pumped in creation order";
  EXPECT_FALSE(art.idle()) << "idle() missed the child's message in the document group's ingress";
  EXPECT_TRUE(frames_until([&] { s3d_frame(app, art); },
                           [&] { return found_value(app, "docs.sa8.got") == "x"; }));
  // A child that never ends on its own: between frames it is runnable in its spawn group. It has
  // its action's caps (STATE_EXEC_DEVELOPER_GUIDE.md section 7), so the actions here have none.
  cvc::state::instance(app)("ariadne.limits.action_max_steps").value(std::string("0"));
  cvc::state::instance(app)("ariadne.limits.action_max_time").value(std::string("0"));
  art.run_program("(spawn-isolated \"(begin (set i 0) (while t (set i (+ i 1))))\")",
                  [](const std::string &) {});
  for (int f = 0; f < 2; ++f)
    s3d_frame(app, art);
  EXPECT_EQ(art.runtime().spawn_groups()[0]->sched().process_count(), 1);
  EXPECT_FALSE(art.idle()) << "idle() missed a running child in a spawn group";
  art.wait_idle(); // no kernel in flight: returns at once
}

// Quit of a load:ed document's application stops the child its action spawn-isolated into a spawn
// group: quit_app kills every process under its scope there too, as PA-07b's in an action group.
TEST(AriadneIsolatedDocs, S3bA_QuitStopsAChildInASpawnGroup) {
  cvc::app app;
  spawn_groups(app, 0, "2");
  Runtime rt(app, "ui.sa9");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, /*strict=*/true, /*quiet=*/true);
  Widget frag = group({menubar({menu("Mesh", {menu_action("Spawn", R"S((begin
                                    (spawn-isolated "(while t (sleep 0.01))")
                                    (state-set "spawned" "1")))S")})}),
                       window_with_id("FE", "fe", true)});
  Widget m = group({frag});
  m.scope = "includes.fe_lab";
  m.app_name = "FE Lab";
  rt.set_root(group({menubar({menu("File", {})}), m}));
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  ASSERT_EQ(rt.spawn_groups().size(), 2u);
  const auto until = [&](auto pred) {
    for (int frame = 0; frame < 200 && !pred(); ++frame) {
      rt.render();
      isolated_frame(app, rt);
    }
    return pred();
  };
  const auto live = [&] {
    std::size_t n = 0;
    for (cvc::state_exec::exec_group *g : rt.spawn_groups())
      n += live_in(*g, "includes.fe_lab");
    return n;
  };
  mb.pick = "Spawn";
  rt.render();
  isolated_frame(app, rt);
  mb.pick.clear();
  ASSERT_TRUE(until([&] { return isolated_value(app, "ui.sa9.includes.fe_lab.spawned") == "1"; }));
  ASSERT_TRUE(until([&] { return live() == 1; })) << "the child does not run in a spawn group";
  mb.pick = "Quit FE Lab";
  rt.render();
  isolated_frame(app, rt);
  mb.pick.clear();
  EXPECT_TRUE(until([&] { return live() == 0; }))
      << "Quit left the spawn-isolated child running in its spawn group";
}

// Closing a local mount stops the child its program spawn-isolated into a spawn group (close_mount
// quits its scope, quit_app above).
TEST(AriadneIsolatedDocs, S3bA_ClosingAMountStopsItsChildInASpawnGroup) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  spawn_groups(app, 0, "2");
  S3dShell shell(app, "docs.sa10", "sa10");
  Runtime &rt = shell.rt();
  ASSERT_TRUE(shell.opened());
  ASSERT_EQ(rt.spawn_groups().size(), 2u);
  const auto live = [&] {
    std::size_t n = 0;
    for (cvc::state_exec::exec_group *g : rt.spawn_groups())
      n += live_in(*g, "includes.loc");
    return n;
  };
  std::string how = "pending";
  ASSERT_TRUE(rt.run_program_in_mount("loc", "(spawn-isolated \"(while t (sleep 0.01))\")",
                                      [&](const std::string &h) { how = h; }));
  ASSERT_TRUE(pump_until(rt, [&] { return how != "pending" && live() == 1; }))
      << how << "; " << live() << " child(ren) in the spawn groups";
  EXPECT_EQ(how, "");
  cvc::state::instance(app)("docs.sa10.apps").removeChild("loc");
  EXPECT_TRUE(pump_until(rt, [&] {
    const std::vector<Runtime::MountState> all = rt.mounts();
    return mount_named(all, "loc") == nullptr && live() == 0;
  })) << "closing the mount left its spawn-isolated child running in a spawn group";
}

namespace {

// A program that spawn-isolates A and C, and C spawn-isolates G, which writes `g` and runs on: at
// threads 0 a frame pumps the document's group (A to spawn group 0, a tie; C to group 1, one live
// counted at its post), then group 0 (A made), then group 1 (C made, which posts G: one live in
// each group, a tie, so group 0, pumped already). So after that frame G's spawn entry waits in
// spawn group 0's ingress, to be made at the next frame's pump (R3b F1).
std::string spawn_a_queued_grandchild() {
  const std::string g = "(begin (state-set \"g\" \"1\") (while t (sleep 0.01)))";
  const std::string c = "(begin (spawn-isolated " + dsl_str(g) + ") (while t (sleep 0.01)))";
  return "(begin (spawn-isolated \"(while t (sleep 0.01))\") (spawn-isolated " + dsl_str(c) +
         ") (state-set \"spawned\" \"1\"))";
}

} // namespace

// Quit while a spawn entry of the quit application's scope still waits in a spawn group's ingress
// (R3b F1): quit_app applies the spawn groups' queued entries before it kills by scope, so the
// grandchild G is made and killed with A and C, and never runs (nor writes the app's state, which
// a Restart would have reset).
TEST(AriadneIsolatedDocs, S3bA_QuitKillsAChildStillQueuedAtItsSpawnGroup) {
  cvc::app app;
  spawn_groups(app, 0, "2");
  Runtime rt(app, "ui.sa11");
  TrayBackend mb;
  rt.set_backend(&mb);
  rt.set_channel_policy({}, {}, /*strict=*/true, /*quiet=*/true);
  Widget frag = group({menubar({menu("Mesh", {menu_action("Spawn", spawn_a_queued_grandchild())})}),
                       window_with_id("FE", "fe", true)});
  Widget m = group({frag});
  m.scope = "includes.fe_lab";
  m.app_name = "FE Lab";
  rt.set_root(group({menubar({menu("File", {})}), m}));
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  ASSERT_EQ(rt.spawn_groups().size(), 2u);
  const auto live = [&] {
    std::size_t n = 0;
    for (cvc::state_exec::exec_group *sg : rt.spawn_groups())
      n += live_in(*sg, "includes.fe_lab");
    return n;
  };
  mb.pick = "Spawn";
  rt.render();
  isolated_frame(app, rt);
  mb.pick.clear();
  // The window: A and C live, G's entry queued at spawn group 0, G not made yet.
  ASSERT_EQ(isolated_value(app, "ui.sa11.includes.fe_lab.spawned"), "1");
  ASSERT_EQ(live(), 2u);
  ASSERT_TRUE(rt.spawn_groups()[0]->sched().has_pending_ingress())
      << "G's entry was applied in the frame it was posted (no window)";
  mb.pick = "Quit FE Lab";
  rt.render();
  isolated_frame(app, rt);
  mb.pick.clear();
  for (int f = 0; f < 20; ++f) {
    rt.render();
    isolated_frame(app, rt);
  }
  EXPECT_EQ(live(), 0u) << "Quit left a spawn-isolated child (G) running in the quit app's scope";
  EXPECT_TRUE(isolated_value(app, "ui.sa11.includes.fe_lab.g").empty())
      << "G ran after Quit and wrote the quit app's state";
}

// Closing a local mount while its program's grandchild still waits in a spawn group's ingress:
// close_mount quits the scope (quit_app above), so G is made and killed, and never runs.
TEST(AriadneIsolatedDocs, S3bA_ClosingAMountKillsAChildStillQueuedAtItsSpawnGroup) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  spawn_groups(app, 0, "2");
  S3dShell shell(app, "docs.sa12", "sa12");
  Runtime &rt = shell.rt();
  ASSERT_TRUE(shell.opened());
  ASSERT_EQ(rt.spawn_groups().size(), 2u);
  const auto live = [&] {
    std::size_t n = 0;
    for (cvc::state_exec::exec_group *g : rt.spawn_groups())
      n += live_in(*g, "includes.loc");
    return n;
  };
  for (int f = 0; f < 3; ++f) { // nothing of the shell left to settle in the spawn groups
    rt.render();
    isolated_frame(app, rt);
  }
  ASSERT_EQ(in_spawn_groups(rt), 0u);
  std::string how = "pending";
  ASSERT_TRUE(rt.run_program_in_mount("loc", spawn_a_queued_grandchild(),
                                      [&](const std::string &h) { how = h; }));
  rt.render();
  isolated_frame(app, rt);
  ASSERT_EQ(how, "");
  ASSERT_EQ(live(), 2u);
  ASSERT_TRUE(rt.spawn_groups()[0]->sched().has_pending_ingress())
      << "G's entry was applied in the frame it was posted (no window)";
  cvc::state::instance(app)("docs.sa12.apps").removeChild("loc");
  rt.render(); // reconcile_mounts closes it
  for (int f = 0; f < 20; ++f) {
    rt.render();
    isolated_frame(app, rt);
  }
  const std::vector<Runtime::MountState> all = rt.mounts();
  EXPECT_EQ(mount_named(all, "loc"), nullptr);
  EXPECT_EQ(live(), 0u) << "closing the mount left a spawn-isolated child (G) running";
}

// --- S3b: isolated spawns (S3.md 4) ---
//
// K's second round (S3b.7: IS-10), against S3b.6's document spawn set (ariadne.exec.spawn_groups,
// S3-Q12) and S3b.4's kill_owner gate (S3-Q10). Oracles are outcomes and counts; nothing asserts
// time.

namespace {

// IS-10's view of its children's async calls: each child parks in (is10-park), whose kernel runs
// until its call is cancelled (its process killed), and the cancel hook records, on the thread that
// kills, whether the document's spawn set was still registered under its owner then.
struct is10_watch {
  cvc::app *app = nullptr;
  std::string owner; // set before any child is spawned, read only after
  std::thread::id host;
  std::atomic<int> started{0}, cancelled{0}, while_registered{0}, on_host{0}, ended{0};
};

} // namespace

// IS-10 (td 8.5; S3-Q12's ~Impl, S3-Q10): a Runtime torn down with eight children parked in the
// four spawn groups of its isolated `any` document (ariadne.exec.spawn_groups 4, no action group),
// each child in an async call whose kernel runs until the call is cancelled, at least one child in
// every spawn group (Runtime::spawn_groups). The oracle for "pool.kill_owner acknowledged": every
// child's call is cancelled (so the child killed) while the document's spawn set is still
// registered in the router, and on the host thread: so by the pool's kill_owner, which ~Impl calls
// before the set's teardown (which unregisters the set before it destroys its groups) and which
// drains each spawn group inline (nothing pumps them during ~Impl) and returns only when every
// group has applied it. The children are gone before the contexts are freed (ASan in CI): every
// kernel ended, no group is left, no child's pid is in the directory, no set is registered.
TEST(SpawnContext, IS10_TeardownWithChildrenInFourSpawnGroups) {
  namespace se = cvc::state_exec;
  cvc::app app;
  spawn_groups(app, 2, "4");
  app.setThreadPoolSize(16); // each child's io kernel holds a background thread until cancelled
  auto w = std::make_shared<is10_watch>();
  w->app = &app;
  w->host = std::this_thread::get_id();
  se::async_options io;
  io.io = true;
  register_action_intrinsics(
      app,
      [w, io](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        if (!ictx.host)
          return;
        se::register_async_fn(
            env, *ictx.host, "is10-park",
            [w](std::span<const se::value_t>) -> se::async_kernel {
              return [w](se::async_call &call) -> se::value_t {
                struct gate {
                  std::mutex m;
                  std::condition_variable cv;
                  bool cancelled = false;
                };
                auto g = std::make_shared<gate>();
                call.on_cancel([w, g] {
                  if (w->app->exec_router().spawn_targets_of(w->owner) != nullptr)
                    ++w->while_registered;
                  if (std::this_thread::get_id() == w->host)
                    ++w->on_host;
                  ++w->cancelled;
                  std::lock_guard<std::mutex> lock(g->m);
                  g->cancelled = true;
                  g->cv.notify_all();
                });
                ++w->started;
                {
                  std::unique_lock<std::mutex> lock(g->m);
                  g->cv.wait_for(lock, std::chrono::seconds(60), [&] { return g->cancelled; });
                }
                ++w->ended;
                return se::value_t(int64_t(0));
              };
            },
            io);
      },
      se::provider_affinity::any);
  std::vector<int> pids;
  {
    Runtime rt(app, "docs.is10");
    MockBackend mb;
    rt.set_backend(&mb);
    rt.set_channel_policy({}, {}, true, true);
    rt.set_root(group({text("is10")}));
    se::exec_group *const g = rt.isolated_group();
    ASSERT_NE(g, nullptr) << rt.isolation_reason();
    EXPECT_TRUE(rt.action_groups().empty());
    const std::vector<se::exec_group *> spawns = rt.spawn_groups();
    ASSERT_EQ(spawns.size(), 4u);
    EXPECT_EQ(se::detail::live_groups(app), 5u);
    w->owner = g->opts().owner;
    ASSERT_TRUE(app.exec_router().spawn_targets_of(w->owner) != nullptr);
    std::string how = "pending";
    rt.run_program("(for i (range 8) (spawn-isolated " + dsl_str("(begin (is10-park) \"never\")") +
                       "))",
                   [&how](const std::string &h) { how = h; });
    const auto t0 = std::chrono::steady_clock::now();
    while ((w->started.load() < 8 || how == "pending") &&
           std::chrono::steady_clock::now() - t0 < std::chrono::seconds(60)) // a hang guard only
      isolated_frame(app, rt);
    ASSERT_EQ(w->started.load(), 8) << "not every child parked in its call";
    EXPECT_EQ(how, "");
    std::vector<int> per_group(spawns.size(), 0);
    for (std::size_t k = 0; k < spawns.size(); ++k)
      for (const se::process_info &p : spawns[k]->sched().list_processes())
        if (!se::is_finished(p.status)) {
          ++per_group[k];
          pids.push_back(p.pid);
        }
    std::printf("IS-10: children per spawn group: %d %d %d %d\n", per_group[0], per_group[1],
                per_group[2], per_group[3]);
    for (std::size_t k = 0; k < spawns.size(); ++k)
      EXPECT_GE(per_group[k], 1) << "spawn group " << k << " holds no live child";
    EXPECT_EQ(pids.size(), 8u);
    EXPECT_EQ(w->cancelled.load(), 0);
  } // ~Runtime: pool.kill_owner, then the set's teardown, then the document's
  EXPECT_EQ(w->cancelled.load(), 8) << "a child's call was not cancelled: the child was not killed";
  EXPECT_EQ(w->while_registered.load(), 8)
      << "a child was killed once its set's teardown had begun: not by the pool's kill_owner";
  EXPECT_EQ(w->on_host.load(), 8) << "a child was killed off the host thread";
  EXPECT_EQ(w->ended.load(), 8) << "a kernel outlived its group";
  EXPECT_EQ(se::detail::live_groups(app), 0u) << "a group of the document was left";
  EXPECT_TRUE(app.exec_router().spawn_targets_of(w->owner) == nullptr);
  ASSERT_EQ(pids.size(), 8u);
  for (const int pid : pids)
    EXPECT_FALSE(app.exec_router().directory().find(pid).has_value())
        << "pid " << pid << " is still in the directory";
  clear_action_intrinsics(app);
}

// --- S2c (F2) ---

// R2b SF-1, PA-1's (S3d.2, S3-Q11) for the priority verbs: since S2c the core set-priority posts
// a change of a pid in another group to that group (set_priority_as) and get-priority reads its
// published row. A sandboxed program's (set-priority pid p) answers #f and its (get-priority pid)
// nil for a pid its own scheduler does not have, though the Runtime's owner, which every group of
// the document shares, has that pid in an action group; the target keeps its priority. Before,
// the change was posted and applied there, and the row read.
TEST(AriadneIsolatedDocs, F2_ASandboxCannotSetOrGetPriorityAcrossGroups) {
  namespace se = cvc::state_exec;
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  parallel_actions(app, 0, "2");
  S3dShell shell(app, "docs.paf2", "paf2");
  Runtime &rt = shell.rt();
  ASSERT_NE(rt.isolated_group(), nullptr) << rt.isolation_reason();
  ASSERT_EQ(rt.action_groups().size(), 2u);
  ASSERT_TRUE(shell.opened());
  std::string target_how = "pending";
  rt.run_program("(begin (state-set \"tpid\" (self-pid)) (msg-recv \"paf2.never\"))",
                 [&](const std::string &h) { target_how = h; });
  ASSERT_TRUE(pump_until(rt, [&] { return !peek(app, "docs.paf2.tpid").empty(); }));
  const std::string tpid = peek(app, "docs.paf2.tpid");
  const int pid = std::stoi(tpid);
  const int at = action_group_of(rt, pid);
  ASSERT_GE(at, 0) << "the document's action did not run in an action group";
  se::async_scheduler &target = rt.action_groups()[static_cast<std::size_t>(at)]->sched();
  const std::optional<se::process_info> before = target.get_process_info(pid);
  ASSERT_TRUE(before.has_value());
  ASSERT_NE(before->priority, 19);
  // Its group published its row: a read across groups would find it.
  for (int f = 0; f < 2; ++f) {
    rt.render();
    rt.drain();
  }
  std::string how = "pending";
  ASSERT_TRUE(rt.run_program_in_mount(
      "sbx",
      "(begin (state-set \"set\" (if (set-priority " + tpid +
          " 19) \"set\" \"refused\")) (state-set \"get\" (if (is-null (get-priority " + tpid +
          ")) \"nil\" \"read\")))",
      [&](const std::string &h) { how = h; }));
  ASSERT_TRUE(pump_until(rt, [&] { return how != "pending"; }));
  EXPECT_EQ(how, "");
  EXPECT_EQ(peek(app, "docs.paf2.includes.sbx.set"), "refused");
  EXPECT_EQ(peek(app, "docs.paf2.includes.sbx.get"), "nil");
  for (int f = 0; f < 3; ++f) {
    rt.render();
    rt.drain();
  }
  const std::optional<se::process_info> info = target.get_process_info(pid);
  ASSERT_TRUE(info.has_value()) << "the target is gone";
  EXPECT_EQ(info->priority, before->priority) << "the sandbox changed the target's priority";
  EXPECT_EQ(info->status, se::process_status::waiting);
  EXPECT_EQ(target_how, "pending");
}

// ===========================================================================
// IO-1 (docs/roadmap/ARIADNE_STDIO.md 5.3, 6.1): a document's channels: capacity and full policy
// hold for its programs, and the action lane's time cap bounds a sender parked on a full `wait`
// channel.
// ===========================================================================

namespace {

// (why r): a msg-send reply's reason, or "ok" when it has none (its status is the state bus's).
const std::string kWhy =
    "(defun why (r) (try (get-attr r \"reason\") (catch (KeyError e) \"ok\")))";

// Run `program` as an action and drain until it ends: "" when it finished, else why not.
std::string run_to_end(AppRuntime &art, const std::string &program, int seconds = 20) {
  bool ended = false;
  std::string how = "timed out";
  art.run_program("(begin " + kWhy + " " + program + ")", [&](const std::string &h) {
    ended = true;
    how = h;
  });
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  while (!ended && std::chrono::steady_clock::now() < until) {
    art.drain();
    if (!ended)
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return how;
}

std::string flow_value(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

const char *kFlowDoc = "meta: {min_libcvc: 3.4.0}\n"
                       "channels:\n"
                       "  - channel: jobs\n"
                       "    capacity: 1\n"
                       "    full: refuse\n"
                       "  - channel: pipe\n"
                       "    capacity: 1\n"
                       "    full: wait\n"
                       "  - channel: bus\n"
                       "    global: true\n"
                       "    capacity: 4B\n"
                       "    full: refuse\n"
                       "  - free\n"
                       "root:\n  - text: flow\n";

} // namespace

TEST(AriadneChannelFlow, ADocumentsCapacityAndFullPolicyHoldForItsPrograms) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_channel_flow.ari");
  std::ofstream(doc) << kFlowDoc;
  cvc::app app;
  AppRuntime art(app, "ui.docs.flow");
  art.load(doc.string());
  EXPECT_EQ(run_to_end(art, R"((begin
    (msg-send "jobs" "1")
    (state-set "jobs" (get-attr (msg-send "jobs" "2") "reason"))
    (msg-send "free" "1")
    (state-set "free" (why (msg-send "free" "2")))
    (msg-send "/bus" "abcd")
    (state-set "bus" (get-attr (msg-send "/bus" "e") "reason"))
    (let ((s (msg-stats "jobs")))
      (state-set "stats" (json-encode (list (get-attr s "declared") (get-attr s "capacity")
                                            (get-attr s "full") (get-attr s "refused")))))
    (state-set "free_declared" (if (get-attr (msg-stats "free") "declared") "yes" "no"))))"),
            "");
  EXPECT_EQ(flow_value(app, "ui.docs.flow.jobs"), "full");
  EXPECT_EQ(flow_value(app, "ui.docs.flow.free"), "ok");
  EXPECT_EQ(flow_value(app, "ui.docs.flow.bus"), "full");
  EXPECT_EQ(flow_value(app, "ui.docs.flow.stats"), R"([true,1,"refuse",1])");
  EXPECT_EQ(flow_value(app, "ui.docs.flow.free_declared"), "no");
}

TEST(AriadneChannelFlow, AnActionParkedOnAFullWaitChannelGoesOnOnceAnotherReceives) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_channel_flow_wait.ari");
  std::ofstream(doc) << kFlowDoc;
  cvc::app app;
  cvc::state::instance(app)("ariadne.limits.action_max_time").value(10.0);
  AppRuntime art(app, "ui.docs.flowwait");
  art.load(doc.string());
  bool sender_ended = false;
  std::string sender_how = "running";
  art.run_program("(begin " + kWhy + R"(
    (msg-send "pipe" "1")
    (state-set "second" (why (msg-send "pipe" "2")))))",
                  [&](const std::string &h) {
                    sender_ended = true;
                    sender_how = h;
                  });
  for (int i = 0; i < 50; ++i) {
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_FALSE(sender_ended) << "the second send waits for room: " << sender_how;
  EXPECT_EQ(run_to_end(art, R"((begin
    (set a (get-attr (msg-recv "pipe") "payload"))
    (set b (get-attr (msg-recv "pipe") "payload"))
    (state-set "got" (str-concat a b))))"),
            "");
  for (int i = 0; i < 500 && !sender_ended; ++i) {
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_EQ(sender_how, "");
  EXPECT_EQ(flow_value(app, "ui.docs.flowwait.got"), "12");
  EXPECT_EQ(flow_value(app, "ui.docs.flowwait.second"), "ok");
}

TEST(AriadneChannelFlow, TheActionLanesTimeCapBoundsASenderNobodyReads) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_channel_flow_cap.ari");
  std::ofstream(doc) << kFlowDoc;
  cvc::app app;
  cvc::state::instance(app)("ariadne.limits.action_max_time").value(0.3);
  AppRuntime art(app, "ui.docs.flowcap");
  art.load(doc.string());
  const auto t0 = std::chrono::steady_clock::now();
  // D3 (a default Joe can override): the wait ends the action as its time cap ends one, which a
  // try around the send can't catch.
  const std::string how = run_to_end(art, R"((begin
    (msg-send "pipe" "1")
    (try (msg-send "pipe" "2") (catch (TimeoutError e) "caught"))
    (state-set "after" "sent")))");
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_NE(how.find("time_limit_exceeded"), std::string::npos) << how;
  EXPECT_LT(took, 10.0);
  EXPECT_NE(flow_value(app, "ui.docs.flowcap.after"), "sent");
}

namespace {

const char *kHostFedDoc = "meta: {min_libcvc: 3.4.0}\n"
                          "channels:\n"
                          "  - channel: events\n"
                          "    capacity: 2\n"
                          "    full: drop\n"
                          "root:\n  - text: fed\n";

// The host posts five messages to the document's `events` channel, at the scheduler that keeps
// it, before any program of the document uses it; then a program reads its stats and receives
// the first (a host's post is the message itself, with no envelope).
void post_five_then_read(cvc::app &app, AppRuntime &art, const std::string &prefix) {
  namespace se = cvc::state_exec;
  se::exec_group *const g = art.runtime().isolated_group();
  se::async_scheduler &home = g ? g->sched() : app.exec_scheduler();
  for (int i = 1; i <= 5; ++i)
    home.post_message(prefix + ".channels.events", se::value_t(std::to_string(i)));
  for (int i = 0; i < 5; ++i)
    art.drain();
  EXPECT_EQ(run_to_end(art, R"((begin
    (let ((s (msg-stats "events")))
      (state-set "stats" (json-encode (list (get-attr s "declared") (get-attr s "queued")
                                            (get-attr s "dropped")))))
    (state-set "first" (msg-recv "events"))))"),
            "");
}

} // namespace

// A document's policy holds from its load, for a channel its programs only receive on: the host's
// posts past its capacity are dropped and counted there, not queued under the undeclared rule.
TEST(AriadneChannelFlow, APolicyHoldsFromTheLoadForAChannelOnlyReceivedOn) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_channel_flow_fed.ari");
  std::ofstream(doc) << kHostFedDoc;
  cvc::app app;
  AppRuntime art(app, "ui.docs.fed");
  art.load(doc.string());
  post_five_then_read(app, art, "ui.docs.fed");
  EXPECT_EQ(flow_value(app, "ui.docs.fed.stats"), "[true,2,3]");
  EXPECT_EQ(flow_value(app, "ui.docs.fed.first"), "1");
}

// The same in a document with a group of its own: its placement, decided after the load, moves its
// policies to that group, which keeps its channels.
TEST(AriadneChannelFlow, APolicyHoldsAtTheGroupTheDocumentIsPlacedIn) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_channel_flow_fed_iso.ari");
  std::ofstream(doc) << kHostFedDoc;
  cvc::app app;
  isolate_documents(app, 2);
  AppRuntime art(app, "ui.docs.fediso");
  art.load(doc.string());
  art.drain();
  ASSERT_NE(art.runtime().isolated_group(), nullptr) << art.runtime().isolation_reason();
  post_five_then_read(app, art, "ui.docs.fediso");
  EXPECT_EQ(flow_value(app, "ui.docs.fediso.stats"), "[true,2,3]");
  EXPECT_EQ(flow_value(app, "ui.docs.fediso.first"), "1");
}

// Unloading a document releases its channels' state in the scheduler that outlives it (group 0):
// its policies, ends and counts go with it. A global channel's is the app's, and stays.
TEST(AriadneChannelFlow, UnloadingADocumentReleasesItsChannelsState) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  namespace se = cvc::state_exec;
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_channel_flow_gone.ari");
  std::ofstream(doc) << kFlowDoc;
  cvc::app app;
  const std::string jobs = "ui.docs.flowgone.channels.jobs";
  const std::string pipe = "ui.docs.flowgone.channels.pipe";
  {
    AppRuntime art(app, "ui.docs.flowgone");
    art.load(doc.string());
    EXPECT_EQ(run_to_end(art, R"((msg-close "pipe" "gone" "left"))"), "");
    ASSERT_TRUE(app.exec_scheduler().get_channel_stats(jobs).declared) << "declared at the load";
    ASSERT_TRUE(app.exec_scheduler().get_channel_stats(pipe).closed);
  }
  EXPECT_FALSE(app.exec_scheduler().get_channel_stats(jobs).state);
  EXPECT_FALSE(app.exec_scheduler().get_channel_stats(pipe).state);
  EXPECT_TRUE(app.exec_scheduler().get_channel_stats("bus").declared) << "a global's stays";
}

// ===========================================================================
// IO-1b (docs/roadmap/ARIADNE_STDIO.md 5.5.1): a document's tee: copies what a channel takes into
// other channels; a `wait` copy paces its sender, and the action lane's cap bounds the wait.
// ===========================================================================

namespace {

const char *kTeeDoc = "meta: {min_libcvc: 3.4.0}\n"
                      "channels:\n"
                      "  - {channel: out, tee: [log, /bus]}\n"
                      "  - {channel: log, capacity: 8, full: drop}\n"
                      "  - {channel: bus, global: true}\n"
                      "  - {channel: paced, tee: [slow]}\n"
                      "  - {channel: slow, capacity: 1, full: wait}\n"
                      "root:\n  - text: tee\n";

} // namespace

TEST(AriadneChannelTee, ADocumentsTeeCopiesEachSendOnTheChannel) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_channel_tee.ari");
  std::ofstream(doc) << kTeeDoc;
  cvc::app app;
  AppRuntime art(app, "ui.docs.tee");
  art.load(doc.string());
  EXPECT_EQ(run_to_end(art, R"((begin
    (state-set "sent" (why (msg-send "out" "hello")))
    (state-set "counts" (json-encode (list (msg-pending "out") (msg-pending "log")
                                           (get-attr (msg-stats "out") "copies"))))
    (state-set "same" (if (= (get-attr (msg-recv "log") "payload")
                             (get-attr (msg-recv "out") "payload"))
                          "same" "differs"))
    (state-set "bus" (get-attr (msg-recv "/bus") "payload"))))"),
            "");
  EXPECT_EQ(flow_value(app, "ui.docs.tee.sent"), "ok");
  EXPECT_EQ(flow_value(app, "ui.docs.tee.counts"), "[1,1,2]");
  EXPECT_EQ(flow_value(app, "ui.docs.tee.same"), "same");
  EXPECT_EQ(flow_value(app, "ui.docs.tee.bus"), "hello") << "the global copy";
}

TEST(AriadneChannelTee, AnActionParkedOnAFullWaitCopyGoesOnOnceTheCopyIsRead) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_channel_tee_wait.ari");
  std::ofstream(doc) << kTeeDoc;
  cvc::app app;
  cvc::state::instance(app)("ariadne.limits.action_max_time").value(30.0);
  AppRuntime art(app, "ui.docs.teewait");
  art.load(doc.string());
  bool sender_ended = false;
  std::string sender_how = "running";
  art.run_program("(begin " + kWhy + R"(
    (msg-send "paced" "1")
    (state-set "second" (why (msg-send "paced" "2")))))",
                  [&](const std::string &h) {
                    sender_ended = true;
                    sender_how = h;
                  });
  for (int i = 0; i < 50; ++i) {
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_FALSE(sender_ended) << "the second send waits for room on its copy: " << sender_how;
  EXPECT_EQ(run_to_end(art, R"((state-set "got" (get-attr (msg-recv "slow") "payload")))"), "");
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (!sender_ended && std::chrono::steady_clock::now() < until) {
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_EQ(sender_how, "");
  EXPECT_EQ(flow_value(app, "ui.docs.teewait.got"), "1");
  EXPECT_EQ(flow_value(app, "ui.docs.teewait.second"), "ok");
}

TEST(AriadneChannelTee, TheActionLanesTimeCapBoundsASenderAWaitCopyHolds) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_channel_tee_cap.ari");
  std::ofstream(doc) << kTeeDoc;
  cvc::app app;
  cvc::state::instance(app)("ariadne.limits.action_max_time").value(0.3);
  AppRuntime art(app, "ui.docs.teecap");
  art.load(doc.string());
  const auto t0 = std::chrono::steady_clock::now();
  // IO-1's D3: the wait ends the action as its time cap ends one, which a try can't catch.
  const std::string how = run_to_end(art, R"((begin
    (msg-send "paced" "1")
    (try (msg-send "paced" "2") (catch (TimeoutError e) "caught"))
    (state-set "after" "sent")))");
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_NE(how.find("time_limit_exceeded"), std::string::npos) << how;
  EXPECT_LT(took, 10.0);
  EXPECT_NE(flow_value(app, "ui.docs.teecap.after"), "sent");
}

// A host's post to a teed channel that the document's programs only receive on is copied too: the
// document's policies, copies included, are declared when it loads (IO-1's declare_flows). A host
// can't wait, so a full `wait` copy drops its copy and counts it (default 2).
TEST(AriadneChannelTee, AHostPostToATeedChannelOnlyReceivedOnIsCopied) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_channel_tee_fed.ari");
  std::ofstream(doc) << "meta: {min_libcvc: 3.4.0}\n"
                        "channels:\n"
                        "  - {channel: in, tee: [in_log, in_slow]}\n"
                        "  - {channel: in_log}\n"
                        "  - {channel: in_slow, capacity: 1, full: wait}\n"
                        "root:\n  - text: fed\n";
  cvc::app app;
  AppRuntime art(app, "ui.docs.teefed");
  art.load(doc.string());
  namespace se = cvc::state_exec;
  for (int i = 1; i <= 3; ++i)
    app.exec_scheduler().post_message("ui.docs.teefed.channels.in", se::value_t(std::to_string(i)));
  for (int i = 0; i < 5; ++i)
    art.drain();
  EXPECT_EQ(run_to_end(art, R"((state-set "counts"
    (json-encode (list (msg-pending "in") (msg-pending "in_log") (msg-pending "in_slow")
                       (get-attr (msg-stats "in_slow") "dropped")
                       (msg-recv "in_log")))))"),
            "");
  EXPECT_EQ(flow_value(app, "ui.docs.teefed.counts"), R"([3,3,1,2,"1"])");
}

// The runtime checks each copy as a program's send is checked, whatever the lint mode: with
// lint.channels: off, a copy into a channel the document did not declare, or into a global it did
// not declare global, is left out with a warning, and the rest of the tee stands.
TEST(AriadneChannelTee, ACopyTargetTheDocumentDidNotDeclareIsLeftOutWhateverTheLint) {
  if (!have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempFiles tmp;
  const std::filesystem::path doc = tmp.add("ariadne_channel_tee_lint.ari");
  std::ofstream(doc) << "meta: {min_libcvc: 3.4.0}\n"
                        "lint: {channels: off}\n"
                        "channels:\n"
                        "  - {channel: out, tee: [log, stray, /shell]}\n"
                        "  - log\n"
                        "root:\n  - text: tee\n";
  cvc::app app;
  AppRuntime art(app, "ui.docs.teelint");
  const std::vector<std::string> warnings = art.load(doc.string());
  const auto warned = [&](const std::string &needle) {
    return std::any_of(warnings.begin(), warnings.end(), [&](const std::string &w) {
      return w.find(needle) != std::string::npos && w.find("tee") != std::string::npos;
    });
  };
  EXPECT_TRUE(warned("stray")) << "an undeclared copy target was not named";
  EXPECT_TRUE(warned("/shell")) << "an undeclared global copy target was not named";
  EXPECT_EQ(run_to_end(art, R"((begin
    (msg-send "out" "x")
    (state-set "counts" (json-encode (list (msg-pending "log") (msg-pending "stray")
                                           (msg-pending "/shell")
                                           (get-attr (msg-stats "out") "copies"))))))"),
            "");
  EXPECT_EQ(flow_value(app, "ui.docs.teelint.counts"), "[1,0,0,1]");
}

// ── §5.17 on_ready: once the data is in ─────────────────────────────────────────────────────────

namespace {
// A generator that holds its dataset back until `release`, then makes it with one output, answer.
void register_held_generator(cvc::app &app, const std::string &name,
                             std::shared_ptr<std::atomic<bool>> release) {
  cvc::ariadne::register_data_generator(app, name, [release](cvc::ariadne::DataDecode &d) {
    while (!release->load())
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    d.out("answer").value(std::string("42"));
    return std::vector<cvc::archive::file>();
  });
}

// Whether a dataset's status says it has not landed yet: "fetching" until its load's worker starts
// making it, "generating" after (which one init: sees depends on that thread).
bool still_loading(const std::string &status) {
  return status == "fetching" || status == "generating";
}

// What a document's init: and on_ready: saw of its dataset m, and how many times on_ready: ran.
const char *const kReadyBody = R"(init: (state-set "at_init" (data-status "m"))
on_ready: |
  (state-set "ready_saw" (data-status "m"))
  (state-set "answer" (state-get "data.m.answer"))
  (state-set "readies" (str (+ 1 (int (if (is-null (state-get "readies")) 0 (state-get "readies"))))))
windows:
  - window: W
    children:
      - text: hi
)";
} // namespace

// The document's init: runs while its dataset is still being made; its on_ready: runs once, after
// it has landed, and sees it. A lazy entry is not waited for.
TEST(AriadneOnReady, TheDocumentsRunsOnceItsDataHasLanded) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const TempPath dir("ariadne_on_ready_doc");
  cvc::app app;
  auto release = std::make_shared<std::atomic<bool>>(false);
  register_held_generator(app, "held", release);
  const fs::path doc =
      write_doc(dir, "doc.ari",
                std::string("meta: { min_libcvc: \"4.0.24\" }\n"
                            "data:\n  m: {generate: held}\n"
                            "  big: {generate: held, params: {n: 2}, load: lazy}\n") +
                    kReadyBody);
  AppRuntime art(app, "ui.docs.r");
  TrayBackend be;
  art.set_backend(be);
  for (const std::string &w : art.load(doc.string()))
    ADD_FAILURE() << w;
  Runtime &rt = art.runtime();
  EXPECT_TRUE(still_loading(peek(app, "ui.docs.r.at_init")))
      << "init: ran before it landed: " << peek(app, "ui.docs.r.at_init");
  for (int i = 0; i < 5; ++i) {
    rt.render();
    rt.drain();
  }
  EXPECT_EQ(peek(app, "ui.docs.r.readies"), "") << "on_ready: waits for its data";
  EXPECT_FALSE(rt.ready_due());
  release->store(true);
  ASSERT_TRUE(DataStore::of(app)->wait("ui.docs.r.data.m", 30));
  EXPECT_TRUE(rt.ready_due());
  EXPECT_FALSE(art.idle()) << "a settle runs it";
  ASSERT_TRUE(pump_until(rt, [&] { return peek(app, "ui.docs.r.readies") == "1"; }));
  EXPECT_EQ(peek(app, "ui.docs.r.ready_saw"), "ready");
  EXPECT_EQ(peek(app, "ui.docs.r.answer"), "42");
  EXPECT_EQ(data_status(app, "ui.docs.r.data.big"), "idle") << "the lazy entry was not asked for";
  for (int i = 0; i < 5; ++i) {
    rt.render();
    rt.drain();
  }
  EXPECT_EQ(peek(app, "ui.docs.r.readies"), "1") << "once";
  EXPECT_FALSE(rt.ready_due());
}

// A dataset that fails does not hold on_ready: back, and a document with no data: runs its own at
// the first frame. An on_ready: that fails is a warning.
TEST(AriadneOnReady, AFailedDatasetOrNoneAtAllDoesNotHoldItBack) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const TempPath dir("ariadne_on_ready_failed");
  cvc::app app;
  cvc::ariadne::register_data_generator(
      app, "broken", [](cvc::ariadne::DataDecode &) -> std::vector<cvc::archive::file> {
        throw std::runtime_error("no such world");
      });
  const fs::path failed = write_doc(dir, "failed.ari",
                                    std::string("meta: { min_libcvc: \"4.0.24\" }\n"
                                                "data:\n  m: {generate: broken}\n") +
                                        kReadyBody);
  AppRuntime art(app, "ui.docs.f");
  TrayBackend be;
  art.set_backend(be);
  art.load(failed.string());
  Runtime &rt = art.runtime();
  ASSERT_TRUE(pump_until(rt, [&] { return peek(app, "ui.docs.f.readies") == "1"; }));
  EXPECT_EQ(peek(app, "ui.docs.f.ready_saw"), "error");

  const fs::path none =
      write_doc(dir, "none.ari",
                "meta: { min_libcvc: \"4.0.24\" }\n"
                "on_ready: |\n  (state-set \"ran\" \"yes\")\n  (assert #f \"on purpose\")\n"
                "windows:\n  - window: W\n    children:\n      - text: hi\n");
  cvc::app app2;
  AppRuntime art2(app2, "ui.docs.n");
  TrayBackend be2;
  art2.set_backend(be2);
  art2.load(none.string());
  Runtime &rt2 = art2.runtime();
  EXPECT_TRUE(rt2.ready_due()) << "no data to wait for";
  rt2.render();
  rt2.drain();
  ASSERT_TRUE(pump_until(rt2, [&] { return peek(app2, "ui.docs.n.ran") == "yes"; }));
  std::string warned;
  ASSERT_TRUE(pump_until(rt2, [&] {
    for (const std::string &w : art2.take_warnings())
      warned += w + "\n";
    return warned.find("on_ready") != std::string::npos;
  })) << warned;
  EXPECT_NE(warned.find("on purpose"), std::string::npos) << warned;
}

// A mounts: entry runs its own on_ready: in its scope, after its own init:, once its own dataset
// has landed; reopened, it resumes with it run already, as its init: is. A catalog application,
// as nicotina is in the shell's page.
TEST(AriadneOnReady, AMountedApplicationRunsItsOwnAfterItsInit) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const TempPath dir("ariadne_on_ready_mount");
  cvc::app app;
  auto release = std::make_shared<std::atomic<bool>>(false);
  register_held_generator(app, "held", release);
  const fs::path worker = write_doc(dir, "apps/worker.ari",
                                    std::string("meta: { name: Worker, min_libcvc: \"4.0.24\" }\n"
                                                "data:\n  m: {generate: held}\n") +
                                        kReadyBody);
  const fs::path shell = write_doc(dir, "shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    catalog: [apps/]
)");
  AppRuntime art(app, "ui.shell");
  TrayBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps.w.uri").value(worker.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return !peek(app, "ui.shell.includes.w.at_init").empty(); }))
      << "status " << sval(app, "ui.shell.apps.w.status") << ": "
      << sval(app, "ui.shell.apps.w.error");
  EXPECT_TRUE(still_loading(peek(app, "ui.shell.includes.w.at_init")))
      << peek(app, "ui.shell.includes.w.at_init");
  for (int i = 0; i < 5; ++i) {
    rt.render();
    rt.drain();
  }
  EXPECT_EQ(peek(app, "ui.shell.includes.w.readies"), "");
  release->store(true);
  ASSERT_TRUE(pump_until(rt, [&] { return peek(app, "ui.shell.includes.w.readies") == "1"; }));
  EXPECT_EQ(peek(app, "ui.shell.includes.w.ready_saw"), "ready");
  EXPECT_EQ(peek(app, "ui.shell.includes.w.answer"), "42");
  EXPECT_EQ(peek(app, "ui.shell.readies"), "") << "in its own scope, not the shell's";

  // Closed and opened again: it resumes, its init: and on_ready: not run again.
  tree("ui.shell.apps").removeChild("w");
  ASSERT_TRUE(pump_until(rt, [&] { return rt.mounts().empty(); }));
  tree("ui.shell.apps.w.uri").value(worker.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "ui.shell.apps.w.status") == "open"; }));
  for (int i = 0; i < 5; ++i) {
    rt.render();
    rt.drain();
  }
  EXPECT_EQ(peek(app, "ui.shell.includes.w.readies"), "1");
}
