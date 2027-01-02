// Comprehensive tests for the Ariadne .ari loader (cvc::ariadne): widget parsing,
// the meta/min_libcvc gate, semantic validation, and §3.0.3b size/layout/frame.
//
// Parsing tests are skipped when the build has no yaml-cpp (the loader is then a
// stub); the version/schema surface is tested unconditionally.

#include "temp_path.h"

#include <algorithm>
#include <boost/asio.hpp> // a localhost server for the http handler test
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cvc/ariadne/arena_spec.h>    // a document's arena:
#include <cvc/ariadne/ariadne.h>       // register_widget_type (customs gate tests)
#include <cvc/ariadne/ftxui_backend.h> // a deep document drawn in a terminal
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/mount_scene.h> // ARIADNE_SHELL.md 4.3 a mount's scene and datasets
#include <cvc/ariadne/net_intrinsics.h> // the network verbs mol/rcsb.ari calls
#include <cvc/ariadne/state_io.h>  // §13.10 save_state / restore_state
#include <cvc/ariadne/uri.h>       // §13 resolver (import routes through it)
#include <cvc/ariadne/uri_http.h>  // §13.6 http:// handler
#include <cvc/ariadne/uri_state.h> // §13.3 state:// handler
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>    // cvc::app (state:// handler tests build a state tree)
#include <cvc/state/state.h> // cvc::state
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>

using namespace cvc::ariadne;
using cvc_test::TempFiles;
using cvc_test::TempPath;

namespace {
// A document checked against a fresh app's registries: the built-in widget types, blocks and
// decoders only. (A test that registers its own loads against that app instead.)
[[maybe_unused]] cvc::ariadne::LoadResult fresh_load(const std::string &yaml) {
  cvc::app app;
  return cvc::ariadne::load_string(app, yaml);
}
[[maybe_unused]] cvc::ariadne::LoadResult fresh_load_file(const std::string &path) {
  cvc::app app;
  return cvc::ariadne::load_file(app, path);
}
} // namespace

namespace {

// Depth-first search for the first widget of a kind, optionally matching a label.
const Widget *find(const Widget &w, Kind k, const std::string &label = std::string()) {
  if (w.kind == k && (label.empty() || w.label == label))
    return &w;
  for (const Widget &c : w.children)
    if (const Widget *r = find(c, k, label))
      return r;
  return nullptr;
}

int count(const Widget &w, Kind k) {
  int n = (w.kind == k) ? 1 : 0;
  for (const Widget &c : w.children)
    n += count(c, k);
  return n;
}

bool has_warning(const LoadResult &r, const std::string &needle) {
  for (const std::string &w : r.warnings)
    if (w.find(needle) != std::string::npos)
      return true;
  return false;
}

// The loader's own warnings: every one but the schema's ("ari: schema: ...", which a build with
// the validator adds for the same mistakes; has_schema_issue checks those).
std::vector<std::string> loader_warnings(const LoadResult &r) {
  std::vector<std::string> out;
  for (const std::string &w : r.warnings)
    if (w.rfind("ari: schema: ", 0) != 0)
      out.push_back(w);
  return out;
}

// Whether the schema check reported the value at `pointer` (true without the validator, which
// checks nothing).
bool has_schema_issue(const LoadResult &r, const std::string &pointer) {
  if (!have_jsonschema())
    return true;
  for (const SchemaIssue &i : r.schema_issues)
    if (i.pointer == pointer)
      return true;
  return false;
}

// First widget in the tree whose mount scope equals `scope` (§12 load: wrapper).
const Widget *find_scope(const Widget &w, const std::string &scope) {
  if (w.scope == scope)
    return &w;
  for (const Widget &c : w.children)
    if (const Widget *r = find_scope(c, scope))
      return r;
  return nullptr;
}

// Write a temp .ari file (under a shared test dir) and return its path — for §12 import tests.
std::string write_temp_ari(const std::string &name, const std::string &content) {
  namespace fs = std::filesystem;
  const fs::path dir = cvc_test::process_temp_path("ariadne_import_test");
  fs::create_directories(dir);
  const fs::path p = dir / name;
  std::ofstream(p) << content;
  return p.string();
}

#define SKIP_WITHOUT_YAML()                                                                        \
  do {                                                                                             \
    if (!have_yaml())                                                                              \
      GTEST_SKIP() << "libcvc built without yaml-cpp";                                             \
  } while (0)

// A throwaway one-shot localhost HTTP server: binds an OS-assigned port on 127.0.0.1 (listening
// immediately, so a client that connects before accept() is queued), then on a background thread
// serves ONE connection a fixed 200 response with `body`. Join it via done(). For the http tests.
class OneShotHttpServer {
public:
  explicit OneShotHttpServer(std::string body)
      : acceptor_(io_,
                  boost::asio::ip::tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0)),
        body_(std::move(body)) {
    port_ = acceptor_.local_endpoint().port();
    thread_ = std::thread([this] {
      boost::system::error_code ec;
      boost::asio::ip::tcp::socket s(io_);
      acceptor_.accept(s, ec);
      if (ec)
        return;
      char buf[4096];
      s.read_some(boost::asio::buffer(buf), ec); // consume the request line/headers
      const std::string resp =
          "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body_.size()) +
          "\r\nConnection: close\r\n\r\n" + body_;
      boost::asio::write(s, boost::asio::buffer(resp), ec);
      s.shutdown(boost::asio::ip::tcp::socket::shutdown_both, ec);
    });
  }
  unsigned short port() const { return port_; }
  ~OneShotHttpServer() {
    if (thread_.joinable())
      thread_.join();
  }

private:
  boost::asio::io_context io_;
  boost::asio::ip::tcp::acceptor acceptor_;
  std::string body_;
  unsigned short port_ = 0;
  std::thread thread_;
};

// A localhost HTTP/1.1 server that CAPTURES one request (method line, headers, and the full body
// per Content-Length) for the write/header tests, then replies 200. Unlike OneShotHttpServer it
// drains the whole request across TCP segments so the PUT/POST body is complete. Read request()
// only after take_request() has joined the server thread (the join is the happens-before for
// request_).
class CapturingHttpServer {
public:
  // `reply` is the 200 body. `raw_reply`, if non-empty, is sent VERBATIM instead of the 200 (used
  // to return a 3xx redirect and prove the handler refuses to follow it). Both are fixed at
  // construction — set before the server thread reads them, so there is no data race with the
  // accept loop.
  explicit CapturingHttpServer(std::string reply = "OK", std::string raw_reply = std::string())
      : acceptor_(io_,
                  boost::asio::ip::tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0)),
        reply_(std::move(reply)), raw_reply_(std::move(raw_reply)) {
    port_ = acceptor_.local_endpoint().port();
    thread_ = std::thread([this] { run(); });
  }
  unsigned short port() const { return port_; }
  // Join the server thread, then return the full raw request it captured.
  std::string take_request() {
    if (thread_.joinable())
      thread_.join();
    return request_;
  }
  ~CapturingHttpServer() {
    if (thread_.joinable())
      thread_.join();
  }

private:
  static std::size_t content_length_of(const std::string &head) {
    std::string low = head;
    for (char &c : low)
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const std::size_t k = low.find("content-length:");
    if (k == std::string::npos)
      return 0;
    std::size_t p = k + std::string("content-length:").size();
    while (p < head.size() && (head[p] == ' ' || head[p] == '\t'))
      ++p;
    std::size_t len = 0;
    bool any = false;
    for (; p < head.size() && head[p] >= '0' && head[p] <= '9'; ++p) {
      len = len * 10 + static_cast<std::size_t>(head[p] - '0');
      any = true;
    }
    return any ? len : 0;
  }
  void run() {
    boost::system::error_code ec;
    boost::asio::ip::tcp::socket s(io_);
    acceptor_.accept(s, ec);
    if (ec)
      return;
    std::string data;
    std::size_t header_end = std::string::npos;
    std::size_t content_len = 0;
    bool have_headers = false;
    char buf[4096];
    for (;;) {
      const std::size_t n = s.read_some(boost::asio::buffer(buf), ec);
      if (n)
        data.append(buf, n);
      if (!have_headers) {
        header_end = data.find("\r\n\r\n");
        if (header_end != std::string::npos) {
          have_headers = true;
          content_len = content_length_of(data.substr(0, header_end));
        }
      }
      if (have_headers && data.size() - (header_end + 4) >= content_len)
        break;
      if (ec) // connection closed / error before we saw the whole message
        break;
    }
    request_ = std::move(data);
    const std::string resp =
        !raw_reply_.empty()
            ? raw_reply_
            : "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(reply_.size()) +
                  "\r\nConnection: close\r\n\r\n" + reply_;
    boost::asio::write(s, boost::asio::buffer(resp), ec);
    s.shutdown(boost::asio::ip::tcp::socket::shutdown_both, ec);
  }
  boost::asio::io_context io_;
  boost::asio::ip::tcp::acceptor acceptor_;
  std::string reply_;
  std::string raw_reply_;
  std::string request_;
  unsigned short port_ = 0;
  std::thread thread_;
};

// Set (or, with nullptr, unset) an environment variable for a scope and restore the caller's value
// after it, even on an ASSERT. register_cvc_uri_handler snapshots CVC_ARIADNE_PATH when it is
// called, so a guard around that call is enough to make a test's cvc:// search path hermetic.
class ScopedEnv {
public:
  ScopedEnv(const char *name, const char *value) : name_(name) {
    if (const char *old = std::getenv(name)) {
      had_ = true;
      old_ = old;
    }
    put(value);
  }
  ~ScopedEnv() { put(had_ ? old_.c_str() : nullptr); }
  ScopedEnv(const ScopedEnv &) = delete;
  ScopedEnv &operator=(const ScopedEnv &) = delete;

private:
  void put(const char *value) {
#ifdef _WIN32
    _putenv_s(name_.c_str(), value ? value : ""); // "" removes it on Windows
#else
    if (value)
      setenv(name_.c_str(), value, 1);
    else
      unsetenv(name_.c_str());
#endif
  }
  std::string name_;
  bool had_ = false;
  std::string old_;
};

} // namespace

// ---- version + schema surface (no yaml needed) ----------------------------

TEST(AriadneVersion, AtLeast) {
  EXPECT_TRUE(version_at_least("3.4.0", "3.4.0"));
  EXPECT_TRUE(version_at_least("3.4.0", "3.3.9"));
  EXPECT_TRUE(version_at_least("3.4.0", "3.4"));
  EXPECT_TRUE(version_at_least("3.4.1", "3.4.0"));
  EXPECT_TRUE(version_at_least("4.0.0", "3.9.9"));
  EXPECT_FALSE(version_at_least("3.4.0", "3.4.1"));
  EXPECT_FALSE(version_at_least("3.4.0", "9.0.0"));
  EXPECT_FALSE(version_at_least("3.4.0", "3.5"));
  // Tolerates a leading 'v' and a pre-release/build suffix.
  EXPECT_TRUE(version_at_least("v3.4.0", "3.4.0"));
  EXPECT_TRUE(version_at_least("3.4.0-rc1", "3.4.0"));
}

TEST(AriadneVersion, LibcvcAndSchema) {
  EXPECT_FALSE(libcvc_version().empty());
  EXPECT_NE(libcvc_version(), "3.0.0"); // the stale fallback is gone (§17/config.h fix)
  EXPECT_NE(ari_schema_json().find("min_libcvc"), std::string::npos);
  EXPECT_NE(ari_schema_json().find("$schema"), std::string::npos);
}

// ---- widget parsing --------------------------------------------------------

TEST(AriadneLoader, FullDocumentStructure) {
  SKIP_WITHOUT_YAML();
  const char *doc = R"(
meta: { name: T, min_libcvc: "3.4.0" }
menubar:
  - menu: Sim
    items:
      - menu_item: Paused
        bind: demo.paused
      - separator
      - menu_item: Quit
        on: quit
windows:
  - window: Controls
    id: ctrl
    children:
      - text: "hello"
      - slider_int: N
        bind: demo.n
        lo: 1
        hi: 100
        def: 10
      - combo: Belief
        bind: demo.b
        options: [a, b, c]
        default: b
      - checkbox: Wire
        bind: demo.w
      - button: Go
        on: go
)";
  LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.meta.name, "T");
  EXPECT_EQ(r.meta.min_libcvc, "3.4.0");
  EXPECT_EQ(count(r.root, Kind::Menubar), 1);
  EXPECT_EQ(count(r.root, Kind::Menu), 1);
  EXPECT_EQ(count(r.root, Kind::MenuItemToggle), 1);
  EXPECT_EQ(count(r.root, Kind::MenuItemAction), 1);
  EXPECT_EQ(count(r.root, Kind::Separator), 1);
  EXPECT_EQ(count(r.root, Kind::Window), 1);
  EXPECT_EQ(count(r.root, Kind::SliderInt), 1);
  EXPECT_EQ(count(r.root, Kind::Combo), 1);
  EXPECT_EQ(count(r.root, Kind::Checkbox), 1);
  EXPECT_EQ(count(r.root, Kind::Button), 1);

  const Widget *win = find(r.root, Kind::Window);
  ASSERT_NE(win, nullptr);
  EXPECT_EQ(win->id, "ctrl");

  const Widget *si = find(r.root, Kind::SliderInt);
  ASSERT_NE(si, nullptr);
  EXPECT_EQ(si->bind, "demo.n");
  EXPECT_EQ(si->ilo, 1);
  EXPECT_EQ(si->ihi, 100);
  EXPECT_EQ(si->idef, 10);

  const Widget *cb = find(r.root, Kind::Combo);
  ASSERT_NE(cb, nullptr);
  ASSERT_EQ(cb->options.size(), 3u);
  EXPECT_EQ(cb->options[1], "b");
  EXPECT_EQ(cb->sdef, "b");

  const Widget *tg = find(r.root, Kind::MenuItemToggle);
  ASSERT_NE(tg, nullptr);
  EXPECT_EQ(tg->bind, "demo.paused");

  const Widget *bt = find(r.root, Kind::Button);
  ASSERT_NE(bt, nullptr);
  EXPECT_EQ(bt->on, "go");
}

// §5.9: `windows_menu:` places the built-in Windows menu in a menubar (`- windows_menu: View`,
// or the bare `- windows_menu`), and at the top level turns it off (false) or renames it.
TEST(AriadneLoader, WindowsMenuPlacementAndSetting) {
  SKIP_WITHOUT_YAML();
  LoadResult placed = fresh_load(R"(
meta: { name: T, min_libcvc: "3.4.0" }
menubar:
  - menu: View
    items:
      - windows_menu: Panels
  - windows_menu
windows:
  - window: A
)");
  ASSERT_TRUE(placed.ok) << placed.error;
  EXPECT_TRUE(placed.warnings.empty());
  EXPECT_EQ(count(placed.root, Kind::WindowsMenu), 2);
  const Widget *wm = find(placed.root, Kind::WindowsMenu);
  ASSERT_NE(wm, nullptr);
  EXPECT_EQ(wm->label, "Panels");
  EXPECT_TRUE(wm->bdef);

  LoadResult off = fresh_load(R"(
meta: { name: T, min_libcvc: "3.4.0" }
windows_menu: false
windows:
  - window: A
)");
  ASSERT_TRUE(off.ok) << off.error;
  wm = find(off.root, Kind::WindowsMenu);
  ASSERT_NE(wm, nullptr);
  EXPECT_FALSE(wm->bdef);

  LoadResult renamed = fresh_load(R"(
meta: { name: T, min_libcvc: "3.4.0" }
windows_menu: Panels
)");
  ASSERT_TRUE(renamed.ok) << renamed.error;
  wm = find(renamed.root, Kind::WindowsMenu);
  ASSERT_NE(wm, nullptr);
  EXPECT_TRUE(wm->bdef);
  EXPECT_EQ(wm->label, "Panels");
}

// §5.23 `menu_collapse:` at the top level, or `collapse:` on a menubar entry: when the bar's
// menus fold into one. false reads as never; a value that is none of them warns and reads as auto.
TEST(AriadneLoader, MenuCollapseSetting) {
  SKIP_WITHOUT_YAML();
  const auto collapse_of = [](const std::string &doc) {
    LoadResult r = fresh_load("meta: { name: T, min_libcvc: \"3.4.0\" }\n" + doc);
    EXPECT_TRUE(r.ok) << r.error;
    const Widget *mb = find(r.root, Kind::Menubar);
    return std::make_pair(mb ? mb->collapse : std::string("(no menubar)"),
                          static_cast<int>(r.warnings.size()));
  };
  EXPECT_EQ(collapse_of("menubar:\n  - menu: File\n"), std::make_pair(std::string(), 0));
  EXPECT_EQ(collapse_of("menu_collapse: never\nmenubar:\n  - menu: File\n"),
            std::make_pair(std::string("never"), 0));
  EXPECT_EQ(collapse_of("menu_collapse: false\nmenubar:\n  - menu: File\n"),
            std::make_pair(std::string("never"), 0));
  EXPECT_EQ(collapse_of("menu_collapse: always\nmenubar:\n  - menu: File\n"),
            std::make_pair(std::string("always"), 0));
  EXPECT_EQ(collapse_of("menu_collapse: sometimes\nmenubar:\n  - menu: File\n"),
            std::make_pair(std::string("auto"), have_jsonschema() ? 2 : 1))
      << "the loader's warning, and the schema's where it is built";
  EXPECT_EQ(
      collapse_of("root:\n  - menubar:\n    collapse: never\n    items:\n      - menu: File\n"),
      std::make_pair(std::string("never"), 0));
}

// Phase 0a: input_text / input_int parse — both the shorthand `input_text:` key and the generic
// `type: input_text` form — carrying bind, the optional `on` (send-on-commit), `def`, and the int
// range lo/hi. These are the conference app's chat / display-name / room-id fields.
// progress: a read-only bar over [lo, hi] (default 0..1) with an optional overlay path; the
// default backend draws it as a text bar.
TEST(AriadneLoader, ProgressWidget) {
  const std::string doc = R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - progress: Work
        bind: job.progress
        hi: 100
        overlay: job.phase
      - progress: Fraction
        bind: job.fraction
)";
  LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(count(r.root, Kind::Progress), 2);
  const Widget *work = find(r.root, Kind::Progress, "Work");
  ASSERT_NE(work, nullptr);
  EXPECT_EQ(work->bind, "job.progress");
  EXPECT_EQ(work->lo, 0.0);
  EXPECT_EQ(work->hi, 100.0);
  EXPECT_EQ(work->overlay, "job.phase");
  const Widget *fraction = find(r.root, Kind::Progress, "Fraction");
  ASSERT_NE(fraction, nullptr);
  EXPECT_EQ(fraction->hi, 1.0);
  EXPECT_TRUE(fraction->overlay.empty());
}

// plot: a read-only line graph of the comma-separated numbers at bind, its range fitted to them
// unless lo < hi, with an optional caption (overlay) and height. It precedes overlay: in the short
// form, so a plot with a caption is a plot.
TEST(AriadneLoader, PlotWidget) {
  const std::string doc = R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - plot: Reserve
        bind: self.avatar.history.reserve
        lo: 0
        hi: 30
        height: 80
        overlay: self.avatar.history.window
      - plot: Power
        bind: self.avatar.history.power
)";
  LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(count(r.root, Kind::Plot), 2);
  const Widget *reserve = find(r.root, Kind::Plot, "Reserve");
  ASSERT_NE(reserve, nullptr);
  EXPECT_EQ(reserve->bind, "self.avatar.history.reserve");
  EXPECT_EQ(reserve->lo, 0.0);
  EXPECT_EQ(reserve->hi, 30.0);
  EXPECT_EQ(reserve->plot_height, 80.0);
  EXPECT_EQ(reserve->overlay, "self.avatar.history.window");
  const Widget *power = find(r.root, Kind::Plot, "Power");
  ASSERT_NE(power, nullptr);
  EXPECT_GE(power->lo, power->hi) << "no range given: fitted to the numbers";
  EXPECT_EQ(power->plot_height, 60.0);
  EXPECT_TRUE(is_builtin_widget_type("plot")) << "so requires: and (has? \"plot\") see it";
}

// chart: read-only curves from a plot subtree (bind:) and/or series: entries (a bare path, or
// {bind, label, style}), with log_y (a boolean, or a path read each frame), legend, x_label,
// cursor, pick, height and on:. Its keys name no other widget type, so the short form is a chart.
TEST(AriadneLoader, ChartWidget) {
  SKIP_WITHOUT_YAML();
  const std::string doc = R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - chart: Loss
        bind: learn.loss
        series:
          - {bind: learn.extra, label: Extra, style: "c1 dashed"}
          - learn.plain
          - {label: no bind}
        log_y: true
        legend: right
        x_label: step
        cursor: play.t
        pick: play.seek
        height: 220
        on: seek
      - chart: Switchable
        series: [a]
        log_y: view.log
        legend: none
      - chart: Defaults
        bind: b
      - chart: Bad
        legend: bottom
        height: 0
)";
  LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(count(r.root, Kind::Chart), 4);
  const Widget *loss = find(r.root, Kind::Chart, "Loss");
  ASSERT_NE(loss, nullptr);
  EXPECT_EQ(loss->bind, "learn.loss");
  ASSERT_EQ(loss->chart_series.size(), 2u) << "the entry with no bind: is skipped";
  EXPECT_EQ(loss->chart_series[0].bind, "learn.extra");
  EXPECT_EQ(loss->chart_series[0].label, "Extra");
  EXPECT_EQ(loss->chart_series[0].style, "c1 dashed");
  EXPECT_EQ(loss->chart_series[1].bind, "learn.plain");
  EXPECT_TRUE(loss->chart_series[1].label.empty());
  EXPECT_EQ(loss->log_y, "1");
  EXPECT_EQ(loss->legend, ChartLegend::Right);
  EXPECT_EQ(loss->x_label, "step");
  EXPECT_EQ(loss->cursor, "play.t");
  EXPECT_EQ(loss->pick, "play.seek");
  EXPECT_EQ(loss->plot_height, 220.0);
  EXPECT_EQ(loss->on, "seek");
  const Widget *sw = find(r.root, Kind::Chart, "Switchable");
  ASSERT_NE(sw, nullptr);
  EXPECT_EQ(sw->log_y, "view.log") << "not a boolean: a path read each frame";
  EXPECT_EQ(sw->legend, ChartLegend::Off);
  const Widget *def = find(r.root, Kind::Chart, "Defaults");
  ASSERT_NE(def, nullptr);
  EXPECT_EQ(def->log_y, "0");
  EXPECT_EQ(def->legend, ChartLegend::Top);
  EXPECT_EQ(def->plot_height, 160.0);
  EXPECT_TRUE(def->cursor.empty() && def->pick.empty());
  EXPECT_TRUE(has_warning(r, "chart 'Loss' has a series with no bind:"));
  EXPECT_TRUE(has_warning(r, "chart 'Bad' has neither bind: nor series:"));
  EXPECT_TRUE(has_warning(r, "chart 'Bad' legend: 'bottom'"));
  EXPECT_TRUE(has_warning(r, "chart 'Bad' height must be > 0"));
  EXPECT_TRUE(is_builtin_widget_type("chart")) << "so requires: and (has? \"chart\") see it";
}

// chart: x_time: utc or local (any case), a flag (true is utc), none, or a path / expression read
// each frame. Absent, the axis is plain numbers.
TEST(AriadneLoader, ChartTimeAxis) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - {chart: A, series: [a], x_time: UTC}
      - {chart: B, series: [a], x_time: local}
      - {chart: C, series: [a], x_time: true}
      - {chart: D, series: [a], x_time: false}
      - {chart: E, series: [a], x_time: none}
      - {chart: F, series: [a], x_time: view.zone}
      - {chart: G, series: [a]}
      - {chart: H, series: [a], x_time: [utc]}
)");
  ASSERT_TRUE(r.ok) << r.error;
  const auto zone = [&](const char *label) {
    const Widget *w = find(r.root, Kind::Chart, label);
    return w ? w->x_time : std::string("?");
  };
  EXPECT_EQ(zone("A"), "utc");
  EXPECT_EQ(zone("B"), "local");
  EXPECT_EQ(zone("C"), "utc");
  EXPECT_EQ(zone("D"), "");
  EXPECT_EQ(zone("E"), "");
  EXPECT_EQ(zone("F"), "view.zone") << "a path read each frame";
  EXPECT_EQ(zone("G"), "");
  EXPECT_EQ(zone("H"), "");
  EXPECT_TRUE(has_warning(r, "chart 'H' x_time: must be utc, local, a flag or a key"));
}

// settings: an editor for every key under root: (a path, or a list of them), with filter: (a
// pattern or a list), groups: (a key, {key: title} or {key: {title, help, open}}), search:,
// readouts:, open:, commit: and on:. type: settings is the same widget.
TEST(AriadneLoader, SettingsWidget) {
  SKIP_WITHOUT_YAML();
  const std::string doc = R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - settings: Tuning
        root: cfg
        filter: ["nav.*", "-nav.debug*"]
        groups:
          - world
          - nav: Navigation
          - plant: {title: The plant, help: what drives it, open: true}
          - {}
        search: true
        readouts: false
        open: true
        commit: release
        on: tuned
      - type: settings
        id: both
        root: [nav.vehicle, /plant]
        filter: seed
      - settings: Bare
)";
  LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(count(r.root, Kind::Settings), 3);
  const Widget *t = find(r.root, Kind::Settings, "Tuning");
  ASSERT_NE(t, nullptr);
  EXPECT_EQ(t->settings_roots, (std::vector<std::string>{"cfg"}));
  EXPECT_EQ(t->settings_filter, (std::vector<std::string>{"nav.*", "-nav.debug*"}));
  ASSERT_EQ(t->settings_groups.size(), 3u) << "the entry naming no key is skipped";
  EXPECT_EQ(t->settings_groups[0].key, "world");
  EXPECT_TRUE(t->settings_groups[0].title.empty());
  EXPECT_EQ(t->settings_groups[1].key, "nav");
  EXPECT_EQ(t->settings_groups[1].title, "Navigation");
  EXPECT_EQ(t->settings_groups[2].key, "plant");
  EXPECT_EQ(t->settings_groups[2].title, "The plant");
  EXPECT_EQ(t->settings_groups[2].help, "what drives it");
  EXPECT_TRUE(t->settings_groups[2].open);
  EXPECT_TRUE(t->settings_search);
  EXPECT_FALSE(t->settings_readouts);
  EXPECT_TRUE(t->settings_open);
  EXPECT_TRUE(t->commit_on_release);
  EXPECT_EQ(t->on, "tuned");
  std::function<const Widget *(const Widget &)> by_id = [&](const Widget &w) -> const Widget * {
    if (w.kind == Kind::Settings && w.id == "both")
      return &w;
    for (const Widget &c : w.children)
      if (const Widget *f = by_id(c))
        return f;
    return nullptr;
  };
  const Widget *both = by_id(r.root);
  ASSERT_NE(both, nullptr);
  EXPECT_EQ(both->settings_roots, (std::vector<std::string>{"nav.vehicle", "/plant"}));
  EXPECT_EQ(both->settings_filter, (std::vector<std::string>{"seed"}));
  EXPECT_FALSE(both->settings_search);
  EXPECT_TRUE(both->settings_readouts);
  EXPECT_FALSE(both->commit_on_release);
  const Widget *bare = find(r.root, Kind::Settings, "Bare");
  ASSERT_NE(bare, nullptr);
  EXPECT_TRUE(bare->settings_roots.empty());
  EXPECT_TRUE(has_warning(r, "settings 'Bare' has no root:"));
  EXPECT_TRUE(has_warning(r, "settings 'Tuning' has a groups: entry that names no key"));
  EXPECT_TRUE(is_builtin_widget_type("settings")) << "so requires: and (has? \"settings\") see it";
}

// type: table: its columns (label, width, sort), cells (one per column, {i} kept for the walk),
// rows:, bind:, on:, resizable: (default true) and borders:, laid out as one grid with a header
// row; a cells/columns count that differs is a warning, the extra cells dropped.
TEST(AriadneLoader, TableWidget) {
  SKIP_WITHOUT_YAML();
  const std::string doc = R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - type: table
        id: results
        bind: search.sort
        on: (state-set "req.search" "1")
        rows: (state-get "search.count")
        borders: { show: inner }
        columns:
          - { label: "", width: 64 }
          - { label: name, width: 232, sort: name }
          - { label: version, width: "40%", sort: version }
          - { label: size, sort: size }
        cells:
          - type: button
            label: Open
            on: (state-set "nav.open" (state-get "search.res.packages.{i}.name"))
          - text: ""
            bind: search.res.packages.{i}.name
          - text: ""
            bind: search.res.packages.{i}.version
          - text: ""
            bind: search.res.packages.{i}.size_text
      - type: table
        id: fixed
        resizable: false
        rows: 2
        columns: [{ label: a }, { label: b }]
        cells:
          - text: a{i}
          - text: b{i}
          - text: dropped
      - table: Short
        rows: 1
        columns: [{ label: a }, { label: b }]
        cells:
          - text: only
)";
  const LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *t = find(r.root, Kind::Table);
  ASSERT_NE(t, nullptr);
  EXPECT_EQ(t->id, "results");
  EXPECT_EQ(t->bind, "search.sort");
  EXPECT_EQ(t->on, "(state-set \"req.search\" \"1\")");
  ASSERT_TRUE(t->table);
  EXPECT_EQ(t->table->rows, "(state-get \"search.count\")");
  ASSERT_EQ(t->table->columns.size(), 4u);
  EXPECT_EQ(t->table->columns[0].label, "");
  EXPECT_EQ(t->table->columns[0].sort, "") << "no sort: key: its header doesn't sort";
  EXPECT_EQ(t->table->columns[0].width.unit, Unit::Px);
  EXPECT_EQ(t->table->columns[0].width.value, 64.0f);
  EXPECT_EQ(t->table->columns[1].label, "name");
  EXPECT_EQ(t->table->columns[1].sort, "name");
  EXPECT_EQ(t->table->columns[2].width.unit, Unit::Percent);
  EXPECT_EQ(t->table->columns[2].width.value, 40.0f);
  EXPECT_EQ(t->table->columns[3].width.unit, Unit::Auto);
  // The grid the columns make: one track a column, resizable by default, with its header row.
  EXPECT_EQ(t->layout.kind, LayoutKind::Grid);
  ASSERT_EQ(t->layout.col_widths.size(), 4u);
  EXPECT_EQ(t->layout.col_widths[1].unit, Unit::Px);
  EXPECT_EQ(t->layout.col_widths[1].value, 232.0f);
  EXPECT_TRUE(t->layout.resizable);
  EXPECT_TRUE(t->layout.header_row);
  EXPECT_EQ(t->layout.borders, BorderShow::Inner);
  // The cells, one per column, their {i} left for the walk to make the row.
  ASSERT_EQ(t->children.size(), 4u);
  EXPECT_EQ(t->children[0].kind, Kind::Button);
  EXPECT_EQ(t->children[0].label, "Open");
  EXPECT_NE(t->children[0].on.find("search.res.packages.{i}.name"), std::string::npos);
  EXPECT_EQ(t->children[1].kind, Kind::Text);
  EXPECT_EQ(t->children[1].bind, "search.res.packages.{i}.name");
  EXPECT_FALSE(has_warning(r, "table 'results'")) << ::testing::PrintToString(r.warnings);

  const Widget *win = find(r.root, Kind::Window);
  ASSERT_NE(win, nullptr);
  ASSERT_EQ(win->children.size(), 3u);
  const Widget *fixed = &win->children[1];
  ASSERT_EQ(fixed->id, "fixed");
  EXPECT_FALSE(fixed->layout.resizable);
  EXPECT_EQ(fixed->table->rows, "2");
  ASSERT_EQ(fixed->children.size(), 2u) << "the extra cell is dropped";
  EXPECT_EQ(fixed->children[1].label, "b{i}");
  EXPECT_TRUE(has_warning(r, "table 'fixed' has 3 cells: for 2 columns: — the extra cells are "
                             "dropped"));
  EXPECT_TRUE(has_warning(r, "table 'Short' has 1 cells: for 2 columns: — the missing cells are "
                             "empty"));
  const Widget *shrt = find(r.root, Kind::Table, "Short");
  ASSERT_NE(shrt, nullptr) << "table: <label> is its short form";
  EXPECT_EQ(shrt->children.size(), 1u);
  EXPECT_TRUE(r.schema_issues.empty()) << ::testing::PrintToString(r.warnings);
  EXPECT_TRUE(is_builtin_widget_type("table")) << "so requires: and (has? \"table\") see it";
}

// A table with no columns: or no rows: says so; a cell's own repeat: is dropped (rows: repeats).
TEST(AriadneLoader, TableWidgetWarnings) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - type: table
        id: empty
      - type: table
        id: rep
        rows: 3
        columns: [{ label: a }]
        cells:
          - text: x{i}
            repeat: 2
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "table 'empty' has no columns:"));
  EXPECT_TRUE(has_warning(r, "table 'empty' has no rows:"));
  EXPECT_TRUE(has_warning(r, "table 'rep': a cell's repeat: is ignored"));
  const Widget *w = find(r.root, Kind::Window);
  ASSERT_NE(w, nullptr);
  ASSERT_EQ(w->children.size(), 2u);
  ASSERT_EQ(w->children[1].children.size(), 1u);
  EXPECT_TRUE(w->children[1].children[0].repeat.empty());
}

// A table's rows' selection (SDK-7): select: (none by default; single, multi, a flag),
// selection:, row_key:, on_select:, on_activate: and a context_menu:, all valid to the schema.
TEST(AriadneLoader, TableSelection) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(
meta: { name: T, min_libcvc: 4.0.0 }
windows:
  - window: W
    children:
      - type: table
        id: data
        rows: (state-get "app.data.count")
        select: multi
        selection: app.current
        row_key: app.data.{i}.name
        on_select: (state-set "picked" "1")
        on_activate: (open-dataset (get-attr event "key"))
        columns: [name, kind]
        cells:
          - text: ""
            bind: app.data.{i}.name
          - text: ""
            bind: app.data.{i}.kind
        context_menu:
          - { menu_item: Close, on: (close-dataset (get-attr event "key")) }
      - type: table
        id: keyed
        rows: 1
        selection: sel
        columns: [a]
        cells: [{ text: a }]
      - type: table
        id: flag
        rows: 1
        select: true
        columns: [a]
        cells: [{ text: a }]
      - type: table
        id: plain
        rows: 1
        columns: [a]
        cells: [{ text: a }]
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.schema_issues.empty()) << ::testing::PrintToString(r.warnings);
  EXPECT_TRUE(r.warnings.empty()) << ::testing::PrintToString(r.warnings);
  const Widget *win = find(r.root, Kind::Window);
  ASSERT_NE(win, nullptr);
  ASSERT_EQ(win->children.size(), 4u);
  const Widget &t = win->children[0];
  ASSERT_TRUE(t.table);
  EXPECT_EQ(t.table->select.mode, SelectMode::Multi);
  EXPECT_EQ(t.table->select.selection, "app.current");
  EXPECT_EQ(t.table->row_key, "app.data.{i}.name") << "its {i} is the row's";
  EXPECT_EQ(t.table->select.on_select, "(state-set \"picked\" \"1\")");
  EXPECT_EQ(t.table->select.on_activate, "(open-dataset (get-attr event \"key\"))");
  EXPECT_TRUE(t.context_menu);
  ASSERT_EQ(t.context_items.size(), 1u);
  EXPECT_EQ(win->children[1].table->select.mode, SelectMode::Single) << "selection: alone: single";
  EXPECT_EQ(win->children[2].table->select.mode, SelectMode::Single) << "a flag: single";
  EXPECT_EQ(win->children[3].table->select.mode, SelectMode::Off) << "the default";
}

TEST(AriadneLoader, TableSelectionWarnings) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(
meta: { name: T, min_libcvc: 4.0.0 }
windows:
  - window: W
    children:
      - type: table
        id: odd
        rows: 1
        select: several
        columns: [a]
        cells: [{ text: a }]
      - type: table
        id: idle
        rows: 1
        on_select: (state-set "x" "1")
        row_key: k.{i}
        columns: [a]
        cells: [{ text: a }]
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "table 'odd': select: 'several' is not none, single or multi"));
  EXPECT_TRUE(has_warning(r, "table 'idle': on_select: with select: none never runs"));
  EXPECT_TRUE(has_warning(r, "table 'idle': row_key: names rows for a selection"));
  EXPECT_FALSE(r.schema_issues.empty()) << "select: several is not a value the schema takes";
}

// type: table with columns: {bind} and cells: {bind} (columns from state): the keys kept for the
// walk, no columns or cells of its own, valid to the schema and no warning. One from state and the
// other a list warns, saying what it draws; so do columns from state with no cells:, a {bind}
// that is no state key (an expression: none) and another key beside bind:.
TEST(AriadneLoader, TableFromState) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(
meta: { name: T, min_libcvc: 4.0.0 }
windows:
  - window: W
    children:
      - type: table
        id: runs
        rows: runs.table.count
        columns: { bind: runs.table.columns }
        cells: { bind: runs.table.cells }
        select: single
        row_key: runs.table.keys.{i}
        on_activate: (state-set "open" (get-attr event "key"))
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *t = find(r.root, Kind::Table);
  ASSERT_NE(t, nullptr);
  ASSERT_TRUE(t->table);
  EXPECT_EQ(t->table->columns_bind, "runs.table.columns");
  EXPECT_EQ(t->table->cells_bind, "runs.table.cells");
  EXPECT_TRUE(t->table->columns.empty());
  EXPECT_TRUE(t->children.empty());
  EXPECT_TRUE(t->layout.col_widths.empty()) << "the walk lays the grid out from state";
  EXPECT_TRUE(t->layout.header_row);
  EXPECT_TRUE(t->layout.resizable);
  EXPECT_EQ(t->table->select.mode, SelectMode::Single);
  EXPECT_EQ(t->table->row_key, "runs.table.keys.{i}");
  EXPECT_TRUE(r.warnings.empty()) << ::testing::PrintToString(r.warnings);
  EXPECT_TRUE(r.schema_issues.empty());

  const LoadResult m = fresh_load(R"(
meta: { name: T, min_libcvc: 4.0.0 }
windows:
  - window: W
    children:
      - type: table
        id: listed
        rows: 1
        columns: { bind: cols }
        cells:
          - text: a{i}
      - type: table
        id: fixed
        rows: 1
        columns: [a, b]
        cells: { bind: cells }
      - type: table
        id: bare
        rows: 1
        columns: { bind: cols }
      - type: table
        id: expr
        rows: 1
        columns: { bind: (state-get "k") }
        cells: { bind: cells, as: text }
)");
  ASSERT_TRUE(m.ok) << m.error;
  const Widget *w = find(m.root, Kind::Window);
  ASSERT_NE(w, nullptr);
  ASSERT_EQ(w->children.size(), 4u);
  const Widget &listed = w->children[0], &fixed = w->children[1], &expr = w->children[3];
  EXPECT_EQ(listed.table->columns_bind, "cols");
  ASSERT_EQ(listed.children.size(), 1u) << "kept: column 0 draws it";
  EXPECT_TRUE(has_warning(m, "table 'listed': columns: {bind} over a cells: list — column j "
                             "draws the list's cell j"))
      << ::testing::PrintToString(m.warnings);
  EXPECT_EQ(fixed.table->cells_bind, "cells");
  EXPECT_EQ(fixed.table->columns.size(), 2u);
  EXPECT_TRUE(has_warning(m, "table 'fixed': cells: {bind} under a columns: list — row i's "
                             "column j is the text at cells.<i>.<j>"));
  EXPECT_TRUE(has_warning(m, "table 'bare' has no cells: — its rows are empty"));
  EXPECT_FALSE(has_warning(m, "table 'listed' has 1 cells:")) << "no count to hold it to";
  EXPECT_EQ(expr.table->columns_bind, "") << "an expression is no key";
  EXPECT_TRUE(has_warning(m, "table 'expr': columns: {bind} takes a state key, not an expression"));
  EXPECT_TRUE(has_warning(m, "table 'expr' has no columns:"));
  EXPECT_EQ(expr.table->cells_bind, "cells");
  EXPECT_TRUE(has_warning(m, "table 'expr': cells: as: is not { bind } — ignored"));
  EXPECT_FALSE(m.schema_issues.empty()) << "as: is not a key of cells: {bind}";
}

// type: tree (SDK-7): its root (bind:), selection (single by default), field:, depth:, rows:,
// empty:, its handlers and its context_menu:; tree: <label> is its short form.
TEST(AriadneLoader, TreeWidget) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(
meta: { name: T, min_libcvc: 4.0.0 }
windows:
  - window: W
    children:
      - type: tree
        id: browser
        bind: app.data
        select: multi
        selection: app.picked
        field: name
        depth: 2
        rows: 12
        empty: No datasets
        on_expand: (list-dir (get-attr event "path"))
        on_select: (state-set "picked" "1")
        on_activate: (open-dataset (get-attr event "key"))
        context_menu:
          id: browser
          items:
            - { menu_item: Close, on: (close-dataset (get-attr event "key")) }
      - tree: State
        bind: /
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.schema_issues.empty()) << ::testing::PrintToString(r.warnings);
  EXPECT_TRUE(r.warnings.empty()) << ::testing::PrintToString(r.warnings);
  const Widget *t = find(r.root, Kind::Tree);
  ASSERT_NE(t, nullptr);
  ASSERT_TRUE(t->tree);
  EXPECT_EQ(t->id, "browser");
  EXPECT_EQ(t->bind, "app.data");
  EXPECT_EQ(t->tree->select.mode, SelectMode::Multi);
  EXPECT_EQ(t->tree->select.selection, "app.picked");
  EXPECT_EQ(t->tree->field, "name");
  EXPECT_EQ(t->tree->depth, 2);
  EXPECT_EQ(t->tree->rows, 12);
  EXPECT_EQ(t->tree->empty, "No datasets");
  EXPECT_EQ(t->tree->on_expand, "(list-dir (get-attr event \"path\"))");
  EXPECT_EQ(t->tree->select.on_select, "(state-set \"picked\" \"1\")");
  EXPECT_EQ(t->tree->select.on_activate, "(open-dataset (get-attr event \"key\"))");
  EXPECT_TRUE(t->context_menu);
  EXPECT_EQ(t->context_menu_id, "browser");
  const Widget *state = find(r.root, Kind::Tree, "State");
  ASSERT_NE(state, nullptr) << "tree: <label> is its short form";
  EXPECT_EQ(state->bind, "/");
  EXPECT_EQ(state->tree->select.mode, SelectMode::Single) << "a tree selects one by default";
  EXPECT_EQ(state->tree->depth, 0);
  EXPECT_TRUE(is_builtin_widget_type("tree")) << "so requires: and (has? \"tree\") see it";
}

TEST(AriadneLoader, TreeWidgetWarnings) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(
meta: { name: T, min_libcvc: 4.0.0 }
windows:
  - window: W
    children:
      - type: tree
        id: rootless
      - type: tree
        id: neg
        bind: a
        depth: -1
        select: none
        on_select: (state-set "x" "1")
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "tree 'rootless' has no bind:"));
  EXPECT_TRUE(has_warning(r, "tree 'neg': depth: is a count, 0 or more"));
  EXPECT_TRUE(has_warning(r, "tree 'neg': on_select: with select: none never runs"));
  const Widget *w = find(r.root, Kind::Window);
  ASSERT_NE(w, nullptr);
  EXPECT_EQ(w->children[1].tree->depth, 0) << "ignored";
  EXPECT_EQ(w->children[1].tree->select.mode, SelectMode::Off);
}

TEST(AriadneLoader, InputTextAndInputInt) {
  SKIP_WITHOUT_YAML();
  const char *doc = R"(
meta: { name: T, min_libcvc: "3.4.0" }
windows:
  - window: Chat
    children:
      - input_text: Message
        bind: chat.draft
        on: send
        def: "hi"
      - input_int: Port
        bind: net.port
        lo: 1
        hi: 65535
        def: 8080
      - type: input_text
        label: Room
        bind: room.name
)";
  LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(count(r.root, Kind::InputText), 2);
  EXPECT_EQ(count(r.root, Kind::InputInt), 1);

  const Widget *msg = find(r.root, Kind::InputText, "Message");
  ASSERT_NE(msg, nullptr);
  EXPECT_EQ(msg->bind, "chat.draft");
  EXPECT_EQ(msg->on, "send"); // fires on commit (Enter / focus-leave)
  EXPECT_EQ(msg->sdef, "hi");

  const Widget *port = find(r.root, Kind::InputInt);
  ASSERT_NE(port, nullptr);
  EXPECT_EQ(port->bind, "net.port");
  EXPECT_EQ(port->ilo, 1);
  EXPECT_EQ(port->ihi, 65535);
  EXPECT_EQ(port->idef, 8080);

  const Widget *room = find(r.root, Kind::InputText, "Room");
  ASSERT_NE(room, nullptr);
  EXPECT_EQ(room->bind, "room.name");
  EXPECT_TRUE(room->on.empty()); // on: is optional for input_text (no warning, unlike button)
}

// Every bound widget keeps its optional `on:` (a combo's used to be dropped, so a pick changed
// the key but never ran the program). Each fires after its committed write (see the runtime).
TEST(AriadneLoader, BoundWidgetsKeepTheirOn) {
  SKIP_WITHOUT_YAML();
  const char *doc = R"(
meta: { name: T, min_libcvc: "3.4.0" }
menubar:
  - menu: View
    items:
      - menu_item: Grid
        bind: view.grid
        on: (state-set "g" "1")
windows:
  - window: W
    children:
      - combo: Mode
        bind: mode
        options: [a, b]
        on: (state-set "x" "1")
      - checkbox: Wire
        bind: wire
        on: wire.changed
      - slider_int: N
        bind: n
        on: n.changed
      - slider_float: Speed
        bind: speed
        on: speed.changed
      - color: Tint
        bind: tint
        on: tint.changed
      - combo: Plain
        bind: plain
        options: [a, b]
)";
  LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front();
  const Widget *mode = find(r.root, Kind::Combo, "Mode");
  ASSERT_NE(mode, nullptr);
  EXPECT_EQ(mode->on, "(state-set \"x\" \"1\")");
  const Widget *plain = find(r.root, Kind::Combo, "Plain");
  ASSERT_NE(plain, nullptr);
  EXPECT_TRUE(plain->on.empty()); // on: stays optional
  const Widget *grid = find(r.root, Kind::MenuItemToggle);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(grid->bind, "view.grid");
  EXPECT_EQ(grid->on, "(state-set \"g\" \"1\")");
  ASSERT_NE(find(r.root, Kind::Checkbox), nullptr);
  EXPECT_EQ(find(r.root, Kind::Checkbox)->on, "wire.changed");
  ASSERT_NE(find(r.root, Kind::SliderInt), nullptr);
  EXPECT_EQ(find(r.root, Kind::SliderInt)->on, "n.changed");
  ASSERT_NE(find(r.root, Kind::SliderFloat), nullptr);
  EXPECT_EQ(find(r.root, Kind::SliderFloat)->on, "speed.changed");
  ASSERT_NE(find(r.root, Kind::Color), nullptr);
  EXPECT_EQ(find(r.root, Kind::Color)->on, "tint.changed");
}

// spinner: an activity indicator; its key is the label, bind: a state-bound or computed label,
// glyphs: braille (the default) or ascii; a bare `- spinner` has no label.
TEST(AriadneLoader, Spinner) {
  SKIP_WITHOUT_YAML();
  const char *doc = R"(
meta: { name: T, min_libcvc: "3.4.0" }
windows:
  - window: W
    children:
      - spinner: Loading
        visible_when: (= (state-get "busy") "1")
      - spinner: Plain
        glyphs: ascii
      - spinner: Named
        bind: (state-get "job.name")
      - spinner
      - spinner: Odd
        glyphs: emoji
)";
  LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(count(r.root, Kind::Spinner), 5);
  const Widget *loading = find(r.root, Kind::Spinner, "Loading");
  ASSERT_NE(loading, nullptr);
  EXPECT_FALSE(loading->ascii_glyphs);
  EXPECT_EQ(loading->visible_when, "(= (state-get \"busy\") \"1\")");
  const Widget *plain = find(r.root, Kind::Spinner, "Plain");
  ASSERT_NE(plain, nullptr);
  EXPECT_TRUE(plain->ascii_glyphs);
  const Widget *named = find(r.root, Kind::Spinner, "Named");
  ASSERT_NE(named, nullptr);
  EXPECT_EQ(named->bind, "(state-get \"job.name\")");
  const Widget *win = find(r.root, Kind::Window);
  ASSERT_NE(win, nullptr);
  ASSERT_EQ(win->children.size(), 5u);
  EXPECT_EQ(win->children[3].kind, Kind::Spinner) << "a bare spinner";
  EXPECT_EQ(win->children[3].label, "");
  const std::vector<std::string> warnings = loader_warnings(r);
  ASSERT_EQ(warnings.size(), 1u);
  EXPECT_NE(warnings[0].find("spinner 'Odd': glyphs 'emoji' is not braille or ascii"),
            std::string::npos)
      << warnings[0];
  EXPECT_TRUE(has_schema_issue(r, "/windows/0/children/4/glyphs"));
}

// text_view: a scrollable text buffer (height, follow, wrap, on_top); message_input: a field to
// post a message (hint, multiline, max_lines, max_length, send, on). Both are built-in types, and
// the loader says what it fixed.
TEST(AriadneLoader, TextViewAndMessageInput) {
  SKIP_WITHOUT_YAML();
  const char *doc = R"(
meta: { name: T, min_libcvc: "3.4.0" }
windows:
  - window: Chat
    children:
      - text_view: Log
        bind: chat.view.text
        height: 200
        follow: false
        wrap: false
        on_top: (chat-ui-more "chat")
      - text_view: Plain
        bind: (state-get "log")
      - message_input: Say
        bind: chat.draft
        hint: Type here
        multiline: false
        max_lines: 6
        max_length: 280
        send: Post
        on: (chat-ui-send "chat" (get-attr event "text"))
      - message_input: Odd
        bind: other.draft
        max_lines: 0
        height: -3
)";
  LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(is_builtin_widget_type("text_view"));
  EXPECT_TRUE(is_builtin_widget_type("message_input"));
  const Widget *log = find(r.root, Kind::TextView, "Log");
  ASSERT_NE(log, nullptr);
  EXPECT_EQ(log->bind, "chat.view.text");
  EXPECT_DOUBLE_EQ(log->view_height, 200.0);
  EXPECT_FALSE(log->follow);
  EXPECT_FALSE(log->wrap);
  EXPECT_EQ(log->on_top, "(chat-ui-more \"chat\")");
  const Widget *plain = find(r.root, Kind::TextView, "Plain");
  ASSERT_NE(plain, nullptr);
  EXPECT_DOUBLE_EQ(plain->view_height, 0.0) << "0: the rest of the window";
  EXPECT_TRUE(plain->follow);
  EXPECT_TRUE(plain->wrap);
  EXPECT_EQ(plain->on_top, "");
  const Widget *say = find(r.root, Kind::MessageInput, "Say");
  ASSERT_NE(say, nullptr);
  EXPECT_EQ(say->bind, "chat.draft");
  EXPECT_EQ(say->hint, "Type here");
  EXPECT_FALSE(say->multiline);
  EXPECT_EQ(say->max_lines, 6);
  EXPECT_EQ(say->max_length, 280);
  EXPECT_EQ(say->send, "Post");
  EXPECT_EQ(say->on, "(chat-ui-send \"chat\" (get-attr event \"text\"))");
  const Widget *odd = find(r.root, Kind::MessageInput, "Odd");
  ASSERT_NE(odd, nullptr);
  EXPECT_TRUE(odd->multiline) << "multi-line by default";
  EXPECT_EQ(odd->max_lines, 4);
  EXPECT_EQ(odd->send, "") << "no send button by default";
  const std::vector<std::string> warnings = loader_warnings(r);
  ASSERT_EQ(warnings.size(), 2u);
  EXPECT_NE(warnings[0].find("message_input 'Odd' has no on:"), std::string::npos) << warnings[0];
  EXPECT_NE(warnings[1].find("max_lines must be >= 1"), std::string::npos) << warnings[1];
  // The schema says so too, and that a message_input has no height: (a text_view's).
  EXPECT_TRUE(has_schema_issue(r, "/windows/0/children/3/max_lines"));
  EXPECT_TRUE(has_schema_issue(r, "/windows/0/children/3"));
}

// radio: and radio_row: take a combo's keys (options, values, def, on) and build Kind::Radio,
// stacked or side by side.
TEST(AriadneLoader, RadioAndRadioRow) {
  SKIP_WITHOUT_YAML();
  const char *doc = R"(
meta: { name: T, min_libcvc: "3.4.0" }
windows:
  - window: W
    children:
      - radio: Shading
        bind: view.shading
        options: [Flat, Smooth]
        def: Smooth
        on: shading.changed
      - radio_row: Samples
        bind: view.ss
        options: [Off, 2x, 4x]
        values: [0, 2, 4]
      - type: radio
        label: Empty
        bind: view.e
)";
  LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(count(r.root, Kind::Radio), 3);
  EXPECT_EQ(count(r.root, Kind::Combo), 0);

  const Widget *sh = find(r.root, Kind::Radio, "Shading");
  ASSERT_NE(sh, nullptr);
  EXPECT_FALSE(sh->radio_row);
  EXPECT_EQ(sh->bind, "view.shading");
  ASSERT_EQ(sh->options.size(), 2u);
  EXPECT_EQ(sh->options[1], "Smooth");
  EXPECT_EQ(sh->sdef, "Smooth");
  EXPECT_EQ(sh->on, "shading.changed");

  const Widget *ss = find(r.root, Kind::Radio, "Samples");
  ASSERT_NE(ss, nullptr);
  EXPECT_TRUE(ss->radio_row);
  ASSERT_EQ(ss->values.size(), 3u);
  EXPECT_EQ(ss->values[2], "4");

  ASSERT_EQ(r.warnings.size(), 1u);
  EXPECT_NE(r.warnings[0].find("radio 'Empty' has no options:"), std::string::npos)
      << r.warnings[0];
}

// keys: -- each entry a rebindable action with its label, its default key(s) and its on:.
TEST(AriadneLoader, KeysBlock) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
keys:
  next:
    label: Next item
    key: [Right, PageDown]
    on: (state-set "n" 1)
  quit:
    key: q
    on: quit
  idle:
    label: Nothing yet
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.keys.size(), 3u);
  EXPECT_EQ(r.keys[0].id, "next");
  EXPECT_EQ(r.keys[0].label, "Next item");
  EXPECT_EQ(r.keys[0].keys, (std::vector<std::string>{"Right", "PageDown"}));
  EXPECT_EQ(r.keys[0].on, "(state-set \"n\" 1)");
  EXPECT_EQ(r.keys[1].keys, std::vector<std::string>{"q"});
  EXPECT_EQ(r.keys[1].on, "quit");
  EXPECT_TRUE(has_warning(r, "keys.idle: no key:"));
}

// A slider's `commit:` -- live by default, `release` for a key too costly to write every frame; any
// other value warns and stays live.
TEST(AriadneLoader, SliderCommitPolicy) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
root:
  - slider_float: Live
    bind: a
  - slider_int: Held
    bind: b
    commit: release
  - slider_float: Typo
    bind: c
    commit: onrelease
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_FALSE(find(r.root, Kind::SliderFloat, "Live")->commit_on_release);
  EXPECT_TRUE(find(r.root, Kind::SliderInt, "Held")->commit_on_release);
  EXPECT_FALSE(find(r.root, Kind::SliderFloat, "Typo")->commit_on_release);
  EXPECT_TRUE(has_warning(r, "commit: 'onrelease'"));
}

// A slider_float's `log: true` moves its handle by ratio (a wide range such as 1..5000); a range
// that reaches 0 or below cannot be, so it warns and stays linear.
TEST(AriadneLoader, SliderLogScale) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
root:
  - slider_float: Linear
    bind: a
    lo: 1
    hi: 100
  - slider_float: Wide
    bind: b
    lo: 0.5
    hi: 5000
    log: true
  - slider_float: Zero
    bind: c
    lo: 0
    hi: 10
    log: true
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_FALSE(find(r.root, Kind::SliderFloat, "Linear")->log_scale);
  EXPECT_TRUE(find(r.root, Kind::SliderFloat, "Wide")->log_scale);
  EXPECT_FALSE(find(r.root, Kind::SliderFloat, "Zero")->log_scale);
  EXPECT_TRUE(has_warning(r, "log: true and lo <= 0"));
}

// §12/§3.0.3b: a window `include:` site may override the instantiated unit's geometry (pos/size/
// layout/frame) without forking the shared unit — so a demo arranges reusable panels. An override
// applies only to the keys present; the component stays layout-agnostic.
TEST(AriadneLoader, IncludeSiteGeometryOverride) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
units:
  panel:
    window: Panel
    id: panel
    children:
      - text: hi
windows:
  - include: panel
    pos: [16, 234]
    size: [340, 132]
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *win = find(r.root, Kind::Window);
  ASSERT_NE(win, nullptr);
  EXPECT_EQ(win->id, "panel"); // still the shared unit, not a fork
  EXPECT_TRUE(win->has_pos);
  EXPECT_FLOAT_EQ(win->pos_x, 16.0f);
  EXPECT_FLOAT_EQ(win->pos_y, 234.0f);
  EXPECT_TRUE(win->size.w.is_set());
  EXPECT_FLOAT_EQ(win->size.w.value, 340.0f);
  EXPECT_FLOAT_EQ(win->size.h.value, 132.0f);
}

// §5.9 `closable:` (default true): a close (X) button + tree.<id>.open state. `closable: false`
// turns it off, both as a direct window key and as an include-site override.
TEST(AriadneLoader, ClosableWindowAndIncludeOverride) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
units:
  panel:
    window: Panel
    id: panel
    children: [ { text: hi } ]
windows:
  - window: Direct
    id: direct
    closable: false
    children: [ { text: hi } ]
  - include: panel
    closable: false
  - window: Plain
    id: plain
    children: [ { text: hi } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *direct = find(r.root, Kind::Window, "Direct");
  ASSERT_NE(direct, nullptr);
  EXPECT_FALSE(direct->closable); // direct window key
  const Widget *panel = find(r.root, Kind::Window, "Panel");
  ASSERT_NE(panel, nullptr);
  EXPECT_FALSE(panel->closable); // applied at the include site onto the shared unit
  const Widget *plain = find(r.root, Kind::Window, "Plain");
  ASSERT_NE(plain, nullptr);
  EXPECT_TRUE(plain->closable); // default: closable
}

// §5.9 `maximizable:` (default true): a window's maximize button.
TEST(AriadneLoader, MaximizableWindow) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: Free
    id: free
    children: [ { text: hi } ]
  - window: Pinned
    id: pinned
    maximizable: false
    children: [ { text: hi } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *free = find(r.root, Kind::Window, "Free");
  const Widget *pinned = find(r.root, Kind::Window, "Pinned");
  ASSERT_NE(free, nullptr);
  ASSERT_NE(pinned, nullptr);
  EXPECT_TRUE(free->maximizable);
  EXPECT_FALSE(pinned->maximizable);
  for (const std::string &w : r.warnings)
    EXPECT_EQ(w.find("maximizable"), std::string::npos) << w;
}

// §5.9 `maximized:` how a window starts while tree.<id>.maximized holds nothing: true, phone
// (only on a phone's view), false; anything else warns and is false. An include may set it.
TEST(AriadneLoader, WindowMaximizedParses) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
units:
  feed:
    window: Feed
    children: [ { text: hi } ]
windows:
  - window: Always
    maximized: true
    children: [ { text: hi } ]
  - window: Phone
    maximized: phone
    children: [ { text: hi } ]
  - window: Plain
    children: [ { text: hi } ]
  - window: Odd
    maximized: sometimes
    children: [ { text: hi } ]
  - include: feed
    maximized: phone
)");
  ASSERT_TRUE(r.ok) << r.error;
  const auto start = [&](const char *title) {
    const Widget *w = find(r.root, Kind::Window, title);
    EXPECT_NE(w, nullptr) << title;
    return w ? w->start_maximized : std::string("?");
  };
  EXPECT_EQ(start("Always"), "true");
  EXPECT_EQ(start("Phone"), "phone");
  EXPECT_EQ(start("Plain"), "");
  EXPECT_EQ(start("Odd"), "");
  EXPECT_EQ(start("Feed"), "phone");
  bool warned = false;
  for (const std::string &w : r.warnings)
    warned = warned || w.find("maximized: 'sometimes'") != std::string::npos;
  EXPECT_TRUE(warned);
}

// §5.27 a button's `icon:` (a picture in place of its label, with auth: and icon_size:) and
// `selected:` (true, or an expression; false and no are none; anything else warns).
TEST(AriadneLoader, ButtonIconAndSelectedParse) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"ari(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - button: Home
        on: home
        icon: https://media.example/e/home.png
        auth: site
        icon_size: 24
        selected: true
      - button: Tags
        on: tags
        icon: (state-get "nav.icon.tags")
        selected: (= (state-get "view") "tags")
      - button: Plain
        on: plain
        selected: false
      - button: Odd
        on: odd
        selected: maybe
)ari");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *home = find(r.root, Kind::Button, "Home");
  const Widget *tags = find(r.root, Kind::Button, "Tags");
  const Widget *plain = find(r.root, Kind::Button, "Plain");
  const Widget *odd = find(r.root, Kind::Button, "Odd");
  ASSERT_NE(home, nullptr);
  ASSERT_NE(tags, nullptr);
  ASSERT_NE(plain, nullptr);
  ASSERT_NE(odd, nullptr);
  EXPECT_EQ(home->button_icon, "https://media.example/e/home.png");
  EXPECT_EQ(home->media_auth, "site");
  EXPECT_FLOAT_EQ(home->icon_size, 24.0f);
  EXPECT_EQ(home->selected, "true");
  EXPECT_EQ(tags->button_icon, "(state-get \"nav.icon.tags\")");
  EXPECT_EQ(tags->selected, "(= (state-get \"view\") \"tags\")");
  EXPECT_TRUE(plain->button_icon.empty());
  EXPECT_EQ(plain->selected, "false") << "one of the row, drawn raised, never chosen";
  EXPECT_TRUE(odd->selected.empty());
  bool warned = false;
  for (const std::string &w : r.warnings) {
    warned = warned || w.find("selected: 'maybe'") != std::string::npos;
    EXPECT_EQ(w.find("'icon'"), std::string::npos) << w; // a known key, not an unknown one
  }
  EXPECT_TRUE(warned);
}

// §5.22 a tray icon's picture (an avatar), and §5.24 `notifications: always`.
TEST(AriadneLoader, TrayIconPictureAndBellAlways) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"ari(
meta: { min_libcvc: "0.0.0" }
notifications: always
menubar:
  - tray_icon: user
    icon: (state-get "me.avatar_url")
    auth: site
    on: profile
)ari");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *you = find(r.root, Kind::TrayIcon, "user");
  ASSERT_NE(you, nullptr);
  EXPECT_EQ(you->button_icon, "(state-get \"me.avatar_url\")");
  EXPECT_EQ(you->media_auth, "site");
  // The document's bell setting, outside the bar: on, and shown with an empty feed.
  const Widget *bell = nullptr;
  for (const Widget &c : r.root.children)
    if (c.kind == Kind::TrayIcon && c.tray_bell)
      bell = &c;
  ASSERT_NE(bell, nullptr);
  EXPECT_TRUE(bell->bdef);
  EXPECT_TRUE(bell->bell_always);
  for (const std::string &w : r.warnings)
    EXPECT_EQ(w.find("notifications"), std::string::npos) << w;
}

// §5.9 `resizable:` (default true): the user resizes a window by an edge or a corner. A window's
// own key, not its `layout:`'s (which makes a split's panes or a table's columns resizable).
TEST(AriadneLoader, ResizableWindow) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
units:
  panel:
    window: Panel
    children: [ { text: hi } ]
windows:
  - window: Free
    children: [ { text: hi } ]
  - window: Fixed
    resizable: false
    layout: { kind: grid, col_widths: [100, 100], resizable: true }
    children: [ { text: a }, { text: b } ]
  - include: panel
    resizable: false
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *free = find(r.root, Kind::Window, "Free");
  const Widget *fixed = find(r.root, Kind::Window, "Fixed");
  const Widget *panel = find(r.root, Kind::Window, "Panel");
  ASSERT_NE(free, nullptr);
  ASSERT_NE(fixed, nullptr);
  ASSERT_NE(panel, nullptr);
  EXPECT_TRUE(free->resizable);
  EXPECT_FALSE(fixed->resizable);
  EXPECT_TRUE(fixed->layout.resizable) << "its layout's key is its own";
  EXPECT_FALSE(panel->resizable) << "set at the include site";
}

// §5.9 `drag_anywhere:` (default false): the window moves when dragged from anywhere in it. An
// include site may set it for that use of the unit.
TEST(AriadneLoader, DragAnywhereWindow) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
units:
  badge:
    window: Badge
    children: [ { text: hi } ]
windows:
  - window: Titled
    children: [ { text: hi } ]
  - window: Loose
    drag_anywhere: true
    children: [ { text: hi } ]
  - include: badge
    drag_anywhere: true
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << "the schema has the key, at a window and an include site: "
                                  << (r.warnings.empty() ? "" : r.warnings.front());
  const Widget *titled = find(r.root, Kind::Window, "Titled");
  const Widget *loose = find(r.root, Kind::Window, "Loose");
  const Widget *badge = find(r.root, Kind::Window, "Badge");
  ASSERT_NE(titled, nullptr);
  ASSERT_NE(loose, nullptr);
  ASSERT_NE(badge, nullptr);
  EXPECT_FALSE(titled->drag_anywhere) << "by its title bar, unless it says";
  EXPECT_TRUE(loose->drag_anywhere);
  EXPECT_TRUE(badge->drag_anywhere) << "set at the include site";
}

// An include with no geometry keys leaves the unit's own geometry untouched (no accidental
// zeroing).
TEST(AriadneLoader, IncludeWithoutGeometryKeepsUnitGeometry) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
units:
  panel:
    window: Panel
    id: panel
    pos: [8, 8]
    children:
      - text: hi
windows:
  - include: panel
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *win = find(r.root, Kind::Window);
  ASSERT_NE(win, nullptr);
  EXPECT_TRUE(win->has_pos); // the unit's own pos survives an override-free include
  EXPECT_FLOAT_EQ(win->pos_x, 8.0f);
}

// §4/§7 action lane: a program-shaped `on:` (an s-expression, like a computed bind:) is captured
// on Widget::on VERBATIM — quotes and all — so the runtime can run it through state_exec at drain.
// A bare event name stays a bare name; the runtime tells them apart by the leading '('.
TEST(AriadneLoader, ProgramOnCapturedVerbatim) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("windows:\n  - window: W\n    children:\n      - button: Toggle\n    "
                            "    on: (state-set \"paused\" \"true\")\n");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *b = find(r.root, Kind::Button);
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(b->on, "(state-set \"paused\" \"true\")"); // s-expr survives YAML intact
}

// G6: a combo `values:` list parses onto the widget parallel to `options:`; a length mismatch warns
// and drops the mapping (fail-safe to storing the label text).
TEST(AriadneLoader, ComboValuesParse) {
  SKIP_WITHOUT_YAML();
  LoadResult ok = fresh_load("windows:\n  - window: W\n    children:\n      - combo: Quality\n     "
                             "   bind: q\n        options: [Low, High]\n        values: [0, 2]\n");
  ASSERT_TRUE(ok.ok) << ok.error;
  const Widget *c = find(ok.root, Kind::Combo);
  ASSERT_NE(c, nullptr);
  ASSERT_EQ(c->values.size(), 2u);
  EXPECT_EQ(c->values[1], "2"); // a YAML int stringified
  // A mismatched length is ignored (with a warning) — the combo stays a text combo.
  LoadResult bad = fresh_load("windows:\n  - window: W\n    children:\n      - combo: Q\n        "
                              "bind: q\n        options: [a, b, c]\n        values: [0, 1]\n");
  ASSERT_TRUE(bad.ok) << bad.error;
  const Widget *cb = find(bad.root, Kind::Combo);
  ASSERT_NE(cb, nullptr);
  EXPECT_TRUE(cb->values.empty()); // mapping dropped on mismatch
}

// §G7: a `color:` widget parses to Kind::Color, bound to its "r,g,b" key with an optional default.
TEST(AriadneLoader, ColorWidgetParses) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("windows:\n  - window: W\n    children:\n      - color: Tint\n        "
                            "bind: mat.tint\n        default: \"1,0.5,0\"\n");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *c = find(r.root, Kind::Color);
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(c->bind, "mat.tint");
  EXPECT_EQ(c->sdef, "1,0.5,0");
}

// §raster viewer: an `image:` widget parses to Kind::Image with a static src, a display size, and
// an optional bind (the image name from a key).
TEST(AriadneLoader, ImageWidgetParses) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("windows:\n  - window: W\n    children:\n      - image: Belief\n       "
                            " src: belief\n        size: 320\n        bind: raster.layer\n");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *im = find(r.root, Kind::Image);
  ASSERT_NE(im, nullptr);
  EXPECT_EQ(im->src, "belief");
  EXPECT_EQ(im->bind, "raster.layer");
  EXPECT_DOUBLE_EQ(im->img_size, 320.0);
}

TEST(AriadneLoader, ColoredTextParses) {
  SKIP_WITHOUT_YAML();
  // A `color: [r,g,b]` on a text widget sets the fixed tint; the value binds as usual.
  LoadResult r = fresh_load("windows:\n  - window: W\n    children:\n      - text: Status\n     "
                            "   bind: rf.min_pdr\n        color: [0.9, 0.2, 0.2]\n");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *t = find(r.root, Kind::Text);
  ASSERT_NE(t, nullptr);
  EXPECT_EQ(t->bind, "rf.min_pdr");
  ASSERT_TRUE(t->has_text_color);
  EXPECT_FLOAT_EQ(t->text_color[0], 0.9f);
  EXPECT_FLOAT_EQ(t->text_color[1], 0.2f);
  EXPECT_FLOAT_EQ(t->text_color[2], 0.2f);
  // A text WITHOUT color: stays uncoloured (additive default — byte-identical to before).
  LoadResult r2 =
      fresh_load("windows:\n  - window: W\n    children:\n      - text: Plain\n        bind: x\n");
  ASSERT_TRUE(r2.ok) << r2.error;
  const Widget *t2 = find(r2.root, Kind::Text);
  ASSERT_NE(t2, nullptr);
  EXPECT_FALSE(t2->has_text_color);
}

// §5.26 a colour on a text, radio, button or menu item: written ([r, g, b], #rrggbb, c0..c7), from
// a key ({ bind: key }) or computed ("(expr)"); a radio's may be a list, one per option.
TEST(AriadneLoader, ComputedColorsParse) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"ari(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - text: Hot
        bind: temp
        color: "(if (> (float (state-get \"temp\")) 80) \"1,0.2,0.2\" \"\")"
      - text: Row
        color: { bind: palette.0 }
      - text: Hex
        color: "#ff8000"
      - text: Slot
        color: c3
      - text: Short
        color: "#f80"
      - text: Off
        color: none
      - button: Go
        on: go
        color: { bind: go.color }
      - menu_item: Act
        on: act
        color: c1
      - menu_item: Flag
        bind: flag
        color: [0, 1, 0]
      - radio: Follow
        bind: cam.follow
        options: [a, b, c]
        color: [c0, "#00ff00", none]
      - radio_row: Mode
        bind: mode
        options: [x, y]
        color: "c4;c5"
      - radio: Whole
        bind: whole
        options: [p, q]
        color: "(state-get \"whole.color\")"
)ari");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front();
  const Widget *hot = find(r.root, Kind::Text, "Hot");
  ASSERT_NE(hot, nullptr);
  EXPECT_EQ(hot->color_src.substr(0, 4), "(if ");
  EXPECT_FALSE(hot->has_text_color);
  EXPECT_EQ(find(r.root, Kind::Text, "Row")->color_src, "palette.0");
  const Widget *hex = find(r.root, Kind::Text, "Hex");
  ASSERT_TRUE(hex->has_text_color);
  EXPECT_FLOAT_EQ(hex->text_color[0], 1.0f);
  EXPECT_NEAR(hex->text_color[1], 128.0f / 255.0f, 1e-6);
  EXPECT_FLOAT_EQ(hex->text_color[2], 0.0f);
  const Widget *slot = find(r.root, Kind::Text, "Slot");
  ASSERT_TRUE(slot->has_text_color); // c3: the chart's yellow, 0xeda100
  EXPECT_NEAR(slot->text_color[0], 0xed / 255.0f, 1e-6);
  const Widget *shorthex = find(r.root, Kind::Text, "Short"); // #rgb: #f80 is #ff8800
  ASSERT_TRUE(shorthex->has_text_color);
  EXPECT_FLOAT_EQ(shorthex->text_color[0], 1.0f);
  EXPECT_NEAR(shorthex->text_color[1], 0x88 / 255.0f, 1e-6);
  EXPECT_FLOAT_EQ(shorthex->text_color[2], 0.0f);
  EXPECT_FALSE(find(r.root, Kind::Text, "Off")->has_text_color);
  EXPECT_TRUE(find(r.root, Kind::Text, "Off")->color_src.empty());
  // A `color:` beside `button:` is the button's colour, not a colour picker.
  const Widget *go = find(r.root, Kind::Button, "Go");
  ASSERT_NE(go, nullptr);
  EXPECT_EQ(go->color_src, "go.color");
  EXPECT_EQ(count(r.root, Kind::Color), 0);
  const Widget *act = find(r.root, Kind::MenuItemAction, "Act");
  ASSERT_NE(act, nullptr);
  EXPECT_TRUE(act->has_text_color);
  const Widget *flag = find(r.root, Kind::MenuItemToggle, "Flag");
  ASSERT_NE(flag, nullptr);
  EXPECT_TRUE(flag->has_text_color);
  EXPECT_FLOAT_EQ(flag->text_color[1], 1.0f);
  // A radio's list: one colour per option, none for the default.
  const Widget *follow = find(r.root, Kind::Radio, "Follow");
  ASSERT_NE(follow, nullptr);
  ASSERT_EQ(follow->option_colors.size(), 3u);
  EXPECT_TRUE(follow->option_colors[0].set);
  EXPECT_NEAR(follow->option_colors[0].rgb[2], 0xd6 / 255.0f, 1e-6); // c0 0x2a78d6
  EXPECT_TRUE(follow->option_colors[1].set);
  EXPECT_FLOAT_EQ(follow->option_colors[1].rgb[1], 1.0f);
  EXPECT_FALSE(follow->option_colors[2].set);
  EXPECT_FALSE(follow->has_text_color);
  const Widget *mode = find(r.root, Kind::Radio, "Mode");
  ASSERT_NE(mode, nullptr);
  EXPECT_TRUE(mode->radio_row);
  EXPECT_EQ(mode->option_colors.size(), 2u);
  EXPECT_EQ(find(r.root, Kind::Radio, "Whole")->color_src, "(state-get \"whole.color\")");
}

// §5.26 a colour that is none of the forms warns once and draws the default; the colour picker
// (`color: Tint`) is still a colour picker.
TEST(AriadneLoader, BadColorWarnsAndThePickerStays) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"ari(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - text: Bad
        color: purple
      - button: Map
        on: x
        color: { key: nope }
      - color: Tint
        bind: tint
)ari");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "'Bad' color: is [r, g, b]"));
  EXPECT_TRUE(has_warning(r, "'Map' color: is [r, g, b]"));
  EXPECT_FALSE(find(r.root, Kind::Text, "Bad")->has_text_color);
  EXPECT_TRUE(find(r.root, Kind::Button, "Map")->color_src.empty());
  const Widget *picker = find(r.root, Kind::Color);
  ASSERT_NE(picker, nullptr);
  EXPECT_EQ(picker->label, "Tint");
  EXPECT_EQ(picker->bind, "tint");
}

// §5.26 `background: { color: }` on a group (a grid's cell) or a window: a fill, written or from a
// key or an expression; `background: [r, g, b]` is short for it.
TEST(AriadneLoader, BackgroundColorParses) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"ari(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    background: [0.1, 0.1, 0.2]
    layout: { kind: grid, col_widths: [100, 100] }
    children:
      - type: group
        id: cell
        repeat: "3"
        background: { color: { bind: "palette.{i}" }, opacity: 0.5 }
        children:
          - text: "{i}"
      - type: group
        id: hot
        background: { color: "(state-get \"hot.color\")" }
        children:
          - text: hot
      - type: group
        id: pic
        background: { src: https://example.org/a.png, color: c2 }
        children:
          - text: pic
)ari");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front();
  const Widget *win = find(r.root, Kind::Window);
  ASSERT_NE(win, nullptr);
  EXPECT_TRUE(win->background.color.set);
  EXPECT_FLOAT_EQ(win->background.color.rgb[2], 0.2f);
  EXPECT_FALSE(win->background.has_picture());
  EXPECT_TRUE(win->background.any());
  ASSERT_EQ(win->children.size(), 3u);
  const Widget &cell = win->children[0];
  EXPECT_EQ(cell.background.color_src, "palette.{i}");
  EXPECT_FLOAT_EQ(cell.background.opacity, 0.5f);
  EXPECT_EQ(win->children[1].background.color_src, "(state-get \"hot.color\")");
  const Widget &pic = win->children[2];
  EXPECT_TRUE(pic.background.has_picture());
  EXPECT_TRUE(pic.background.color.set);
}

// ARIADNE_SPEC.md 10.2 `font:` on any widget: a family's name, or a map of family, size (px at UI
// size 100 %, or a percent), weight (100 to 900, normal or bold) and style. What it can't read
// warns and stays unset, so the widget keeps the font around it.
TEST(AriadneLoader, FontParses) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"ari(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    font: Liberation Sans
    children:
      - type: group
        font: mono
        children:
          - text: inside
      - type: group
        font: { size: 24, weight: bold, style: italic }
      - type: group
        font: { family: ui, size: "50%", weight: 300, style: normal }
      - type: group
        font: { size: -3, weight: heavy, style: oblique, colour: red }
      - text: sized
        font: 20
      - text: plain
)ari");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *win = find(r.root, Kind::Window);
  ASSERT_NE(win, nullptr);
  EXPECT_EQ(win->font.family, "Liberation Sans");
  EXPECT_FALSE(win->font.size.is_set());
  ASSERT_EQ(win->children.size(), 6u);
  const WidgetFont &mono = win->children[0].font;
  EXPECT_EQ(mono.family, "mono");
  EXPECT_FALSE(win->children[0].children[0].font.any()); // inherited at draw time, not copied
  const WidgetFont &big = win->children[1].font;
  EXPECT_TRUE(big.family.empty());
  EXPECT_EQ(big.size.unit, Unit::Px);
  EXPECT_FLOAT_EQ(big.size.value, 24.0f);
  EXPECT_EQ(big.weight, 700);
  EXPECT_EQ(big.italic, 1);
  const WidgetFont &half = win->children[2].font;
  EXPECT_EQ(half.family, "ui");
  EXPECT_EQ(half.size.unit, Unit::Percent);
  EXPECT_FLOAT_EQ(half.size.value, 50.0f);
  EXPECT_EQ(half.weight, 300);
  EXPECT_EQ(half.italic, 0);
  EXPECT_FALSE(win->children[3].font.any());
  EXPECT_TRUE(has_warning(r, "font size: '-3' is not px above 0"));
  EXPECT_TRUE(has_warning(r, "font weight: 'heavy' is not 100 to 900"));
  EXPECT_TRUE(has_warning(r, "font style: 'oblique' is not normal or italic"));
  EXPECT_TRUE(has_warning(r, "font: has no key 'colour'"));
  EXPECT_FALSE(win->children[4].font.any());
  EXPECT_TRUE(has_warning(r, "font: '20' is not a family's name"));
  EXPECT_FALSE(win->children[5].font.any());
  EXPECT_EQ(loader_warnings(r).size(), 5u) << ::testing::PrintToString(r.warnings);
  // The schema (where it is built) reports the bad ones, and nothing about the forms it takes.
  const auto schema_at = [&r](const std::string &prefix) {
    for (const SchemaIssue &i : r.schema_issues)
      if (i.pointer.rfind(prefix, 0) == 0)
        return true;
    return false;
  };
  if (have_jsonschema()) {
    EXPECT_TRUE(schema_at("/windows/0/children/3/font"));
    EXPECT_TRUE(schema_at("/windows/0/children/4/font"));
    for (const char *ok : {"/windows/0/font", "/windows/0/children/0/font",
                           "/windows/0/children/1/font", "/windows/0/children/2/font"})
      EXPECT_FALSE(schema_at(ok)) << ok << ": " << ::testing::PrintToString(r.warnings);
  }
}

TEST(AriadneLoader, BareScalarsAndLiteralVsBoundText) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - separator
      - text: "a literal caption"
      - text: "value ="
        bind: demo.v
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(count(r.root, Kind::Separator), 1);
  // Two Text widgets: one literal, one bound.
  EXPECT_EQ(count(r.root, Kind::Text), 2);
  const Widget *win = find(r.root, Kind::Window);
  ASSERT_NE(win, nullptr);
  bool saw_literal = false, saw_bound = false;
  for (const Widget &c : win->children) {
    if (c.kind == Kind::Text && c.literal_text)
      saw_literal = true;
    if (c.kind == Kind::Text && !c.literal_text && c.bind == "demo.v")
      saw_bound = true;
  }
  EXPECT_TRUE(saw_literal);
  EXPECT_TRUE(saw_bound);
}

// ---- the min_libcvc gate ---------------------------------------------------

TEST(AriadneLoaderGate, Passes) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("meta: { min_libcvc: \"0.0.1\" }\nwindows: []\n");
  EXPECT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.error.empty());
}

TEST(AriadneLoaderGate, FailsWhenTooNew) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("meta: { min_libcvc: \"999.0.0\" }\nwindows: []\n");
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("requires libcvc"), std::string::npos);
  // A failed gate never builds a tree.
  EXPECT_TRUE(r.root.children.empty());
}

TEST(AriadneLoaderGate, MissingMinLibcvcIsWarningNotFatal) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("windows: [ { window: W, children: [] } ]\n");
  EXPECT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "min_libcvc"));
}

// ---- semantic validation (Layer 3) ----------------------------------------

TEST(AriadneLoaderValidation, Warnings) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: Bad
    children:
      - slider_int: NoBind
        lo: 10
        hi: 5
      - combo: Empty
        bind: demo.c
      - button: Dud
      - frobnicate: Whatsit
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "no bind"));                 // slider with no bind
  EXPECT_TRUE(has_warning(r, "lo >= hi"));                // bad slider range
  EXPECT_TRUE(has_warning(r, "no options"));              // combo with no options
  EXPECT_TRUE(has_warning(r, "no on: action"));           // button with no action
  EXPECT_TRUE(has_warning(r, "unrecognized widget key")); // frobnicate
}

TEST(AriadneLoaderValidation, UnknownExplicitType) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
root:
  - type: hologram
    intensity: 0.7
)");
  ASSERT_TRUE(r.ok) << r.error;
  // An unknown `type:` is now PRESERVED as a Kind::Custom widget (not collapsed to a
  // group), carrying its props, with a warning that no handler is registered.
  EXPECT_TRUE(has_warning(r, "no registered handler"));
  const Widget *c = find(r.root, Kind::Custom);
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(c->custom_type, "hologram");
  EXPECT_DOUBLE_EQ(c->props.num("intensity", -1.0), 0.7);
}

TEST(AriadneLoaderValidation, CustomWidgetKeepsChildrenAndTypeNamedProp) {
  SKIP_WITHOUT_YAML();
  // The anti-lossy guarantee: a custom widget's nested children survive (the old
  // fallback dropped them), and a prop whose key equals the type value is kept.
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
root:
  - type: gauge
    gauge: 0.8
    children:
      - text: "a"
      - button: Go
        on: x
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *c = find(r.root, Kind::Custom);
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(c->custom_type, "gauge");
  EXPECT_DOUBLE_EQ(c->props.num("gauge", -1.0), 0.8); // prop named like the type kept
  ASSERT_EQ(c->children.size(), 2u);                  // children NOT dropped
  EXPECT_EQ(c->children[1].kind, Kind::Button);
}

// ---- errors + forward-compat ----------------------------------------------

TEST(AriadneLoaderErrors, MalformedYaml) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("windows: [ { window: W,,, ] : bad");
  EXPECT_FALSE(r.ok);
  EXPECT_FALSE(r.error.empty());
}

TEST(AriadneLoaderErrors, EmptyDocLoads) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("");
  EXPECT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.root.children.empty());
}

TEST(AriadneLoaderErrors, UnknownTopLevelKeysIgnored) {
  SKIP_WITHOUT_YAML();
  // meta carries an unknown field; a future top-level key is ignored (forward-compat).
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0", future_field: 42 }
some_future_section: { a: 1 }
windows: [ { window: W, children: [] } ]
)");
  EXPECT_TRUE(r.ok) << r.error;
  EXPECT_EQ(count(r.root, Kind::Window), 1);
}

// ---- §3.0.3b size / layout / frame ----------------------------------------

TEST(AriadneLayout, WindowSizePercentPxAutoAndMinMax) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: Inspector
    size: { hint: ["50%", "100%"], min: [280, 0], max: ["80%", 900] }
    frame: { border: 2 }
    children: []
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *w = find(r.root, Kind::Window);
  ASSERT_NE(w, nullptr);
  EXPECT_EQ(w->size.w.unit, Unit::Percent);
  EXPECT_FLOAT_EQ(w->size.w.value, 50.0f);
  EXPECT_EQ(w->size.h.unit, Unit::Percent);
  EXPECT_FLOAT_EQ(w->size.h.value, 100.0f);
  EXPECT_EQ(w->size.min_w.unit, Unit::Px);
  EXPECT_FLOAT_EQ(w->size.min_w.value, 280.0f);
  EXPECT_EQ(w->size.min_h.unit, Unit::Auto); // 0 with a min sequence -> px 0? see note
  EXPECT_EQ(w->size.max_w.unit, Unit::Percent);
  EXPECT_FLOAT_EQ(w->size.max_w.value, 80.0f);
  EXPECT_EQ(w->size.max_h.unit, Unit::Px);
  EXPECT_FLOAT_EQ(w->size.max_h.value, 900.0f);
  EXPECT_FLOAT_EQ(w->frame_border, 2.0f);
}

TEST(AriadneLayout, SizeSequenceAndFractionPercent) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    size: [0.25, 300]
    children: []
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *w = find(r.root, Kind::Window);
  ASSERT_NE(w, nullptr);
  EXPECT_EQ(w->size.w.unit, Unit::Percent); // 0.25 fraction -> 25%
  EXPECT_FLOAT_EQ(w->size.w.value, 25.0f);
  EXPECT_EQ(w->size.h.unit, Unit::Px); // 300 -> px
  EXPECT_FLOAT_EQ(w->size.h.value, 300.0f);
}

TEST(AriadneLayout, GridColTracksBordersResizable) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    layout:
      kind: grid
      col_widths: [200, "auto", "30%"]
      resizable: true
      borders: { show: inner, color: [0.3, 0.3, 0.35, 1.0] }
    children: [ { text: "a" }, { text: "b" }, { text: "c" } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *w = find(r.root, Kind::Window);
  ASSERT_NE(w, nullptr);
  EXPECT_EQ(w->layout.kind, LayoutKind::Grid);
  ASSERT_EQ(w->layout.col_widths.size(), 3u);
  EXPECT_EQ(w->layout.col_widths[0].unit, Unit::Px);
  EXPECT_FLOAT_EQ(w->layout.col_widths[0].value, 200.0f);
  EXPECT_EQ(w->layout.col_widths[1].unit, Unit::Auto);
  EXPECT_EQ(w->layout.col_widths[2].unit, Unit::Percent);
  EXPECT_FLOAT_EQ(w->layout.col_widths[2].value, 30.0f);
  EXPECT_TRUE(w->layout.resizable);
  EXPECT_EQ(w->layout.borders, BorderShow::Inner);
  EXPECT_TRUE(w->layout.has_border_color);
  EXPECT_FLOAT_EQ(w->layout.border_color[3], 1.0f);
  EXPECT_FALSE(w->layout.is_row_split()); // no row tracks
}

TEST(AriadneLayout, RowTracksAndRowSplit) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    layout:
      kind: grid
      row_heights: ["30%", 120, "auto"]
      resizable: true
    children: [ { text: "top" }, { text: "mid" }, { text: "bot" } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *w = find(r.root, Kind::Window);
  ASSERT_NE(w, nullptr);
  ASSERT_EQ(w->layout.row_heights.size(), 3u);
  EXPECT_EQ(w->layout.row_heights[0].unit, Unit::Percent);
  EXPECT_FLOAT_EQ(w->layout.row_heights[0].value, 30.0f);
  EXPECT_EQ(w->layout.row_heights[1].unit, Unit::Px);
  EXPECT_FLOAT_EQ(w->layout.row_heights[1].value, 120.0f);
  EXPECT_EQ(w->layout.row_heights[2].unit, Unit::Auto);
  // resizable + row tracks -> a row split-pane layout (§3.0.3b increment 2).
  EXPECT_TRUE(w->layout.is_row_split());
  EXPECT_TRUE(w->layout.is_set());
}

TEST(AriadneLayout, GroupCanBeAGrid) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
root:
  - type: group
    layout: { kind: grid, col_widths: ["50%", "50%"] }
    children: [ { text: "l" }, { text: "r" } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *g = find(r.root, Kind::Group, "");
  // The document root is itself a Group; find a nested grid Group.
  bool found_grid = false;
  std::function<void(const Widget &)> walk = [&](const Widget &w) {
    if (w.kind == Kind::Group && w.layout.kind == LayoutKind::Grid &&
        w.layout.col_widths.size() == 2)
      found_grid = true;
    for (const Widget &c : w.children)
      walk(c);
  };
  walk(r.root);
  (void)g;
  EXPECT_TRUE(found_grid);
}

TEST(AriadneLayout, NoLayoutMeansPlainVertical) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows: [ { window: W, children: [ { text: "x" } ] } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *w = find(r.root, Kind::Window);
  ASSERT_NE(w, nullptr);
  EXPECT_EQ(w->layout.kind, LayoutKind::Vertical);
  EXPECT_FALSE(w->layout.is_set());
  EXPECT_FALSE(w->size.any());
  EXPECT_LT(w->frame_border, 0.0f); // unset
}

// ---------------------------------------------------------------------------
// §9 scene binding — the `scene:` block parses into LoadResult::scene.
// ---------------------------------------------------------------------------

namespace {
const SceneNode *find_scene_node(const std::vector<SceneNode> &nodes, const std::string &id) {
  for (const SceneNode &n : nodes) {
    if (n.id == id)
      return &n;
    if (const SceneNode *r = find_scene_node(n.children, id))
      return r;
  }
  return nullptr;
}
} // namespace

TEST(AriadneScene, NoSceneBlockIsEmpty) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows: [ { window: W, children: [ { text: "x" } ] } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_FALSE(r.scene.any());
  EXPECT_TRUE(r.scene.nodes.empty());
  EXPECT_TRUE(r.scene.lights.empty());
}

TEST(AriadneScene, GeometryNodeSourceMaterialTransform) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: bunny
      type: geometry
      source: { file: bunny.obj }
      material: { color: [0.9, 0.1, 0.2], ambient: 0.3, diffuse: 0.7 }
      transform: { position: [1, 2, 3], rotation: [0, 90, 0], scale: [2, 2, 2] }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_TRUE(r.scene.any());
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  const SceneNode &n = r.scene.nodes[0];
  EXPECT_EQ(n.id, "bunny");
  EXPECT_EQ(n.type, "geometry");
  EXPECT_EQ(n.source_file, "bunny.obj");
  ASSERT_TRUE(n.has_material);
  EXPECT_FLOAT_EQ(n.color[0], 0.9f);
  EXPECT_FLOAT_EQ(n.color[2], 0.2f);
  EXPECT_FLOAT_EQ(n.ambient, 0.3f);
  EXPECT_FLOAT_EQ(n.diffuse, 0.7f);
  ASSERT_TRUE(n.has_transform);
  EXPECT_FLOAT_EQ(n.position[0], 1.0f);
  EXPECT_FLOAT_EQ(n.position[2], 3.0f);
  EXPECT_FLOAT_EQ(n.rotation[1], 90.0f);
  EXPECT_FLOAT_EQ(n.scale[0], 2.0f);
  EXPECT_TRUE(n.visible_default); // default visible, no bind
  EXPECT_TRUE(n.visible_bind.empty());
}

// ARIADNE_SPEC.md 4.3: a value of the wrong type only warns. The schema check says where, the
// loader leaves the key at its default, and the load goes on. A word in a scene node's position
// was a "YAML parse error ... bad conversion" that refused the whole document.
TEST(AriadneScene, AWordInAPositionWarnsAndKeepsTheDefault) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(meta: { name: pos bad, min_libcvc: 4.0.0 }
scene:
  nodes:
    - node: a
      type: geometry
      source: { file: stanford.bunny }
      transform: { position: [1, 2, high], rotation: [0, 90, 0] }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  const SceneNode &n = r.scene.nodes[0];
  EXPECT_EQ(n.source_file, "stanford.bunny");
  ASSERT_TRUE(n.has_transform);
  for (int i = 0; i < 3; ++i) // none of the list, not its first two
    EXPECT_FLOAT_EQ(n.position[i], 0.0f) << i;
  EXPECT_FLOAT_EQ(n.rotation[1], 90.0f); // the keys beside it are read
  if (have_jsonschema()) {
    const auto at =
        std::find_if(r.schema_issues.begin(), r.schema_issues.end(), [](const SchemaIssue &i) {
          return i.pointer == "/scene/nodes/0/transform/position/2";
        });
    ASSERT_NE(at, r.schema_issues.end()) << ::testing::PrintToString(r.warnings);
    EXPECT_EQ(at->line, 7);
    EXPECT_EQ(at->column, 37);
    EXPECT_EQ(at->message, "'high' is the wrong type here");
  }
}

// ... and so for every number the loader reads from a list or a scalar in the scene, a window and
// a mounts: slot (whose keys must be words): each one wrong here, the document loads and each key
// keeps its default.
TEST(AriadneScene, EveryValueOfTheWrongTypeKeepsTheDefault) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(meta: { min_libcvc: 4.0.0 }
windows:
  - window: W
    pos: [10, x]
    layout: { kind: grid, borders: { show: all, color: [1, x, 0] } }
    children: [ { text: hi } ]
root:
  - mounts: apps
    opening: { [a, b]: 1 }
    processes: { [a]: 1 }
scene:
  background: { top: [0, 0, x], bottom: [x, 0, 0] }
  lights:
    - { light: key, pos: [1, 2, x], color: [1, x, 1], stage: { center: [x, 0, 0] } }
  shadows: { enabled: true, focus: { center: [x, 0, 0] } }
  nodes:
    - node: a
      type: geometry
      source: { box: { size: [2, x, 2] } }
      material: { color: [x, 0, 0], uv: { scale: [2, x], offset: x } }
      transform: { rotation: [0, x, 0], scale: [2, x, 2] }
    - { node: b, type: geometry, source: { plane: x }, transform: { scale: x } }
    - { node: c, type: geometry, source: { sphere: x } }
    - { node: d, type: geometry, source: { box: x } }
    - node: e
      type: geometry
      source:
        heightfield:
          layers: [ { direction: [x, 1] } ]
          colors: [ { max_height: 1, color: [x, 0, 0] } ]
    - node: f
      type: volren
      source: { file: v.rawiv }
      volren:
        transfer_function: { window: [0, x], points: [ { value: 0, color: [x, 0, 0, 1] } ] }
        isosurfaces: [ { value: 1, color: [x, 0, 0] } ]
        lights: [ { color: [x, 1, 1], direction: [0, x, 0] } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  const auto same = [](const float *got, const float *want, int n, const char *what) {
    for (int i = 0; i < n; ++i)
      EXPECT_FLOAT_EQ(got[i], want[i]) << what << "[" << i << "]";
  };
  // The window: no pos, no border colour.
  const Widget *w = find(r.root, Kind::Window, "W");
  ASSERT_NE(w, nullptr);
  EXPECT_FALSE(w->has_pos);
  EXPECT_EQ(w->layout.borders, BorderShow::All);
  EXPECT_FALSE(w->layout.has_border_color);
  // The slot: a key that is not a word is no key it knows.
  EXPECT_TRUE(has_warning(r, "opening: '' is not one of")) << ::testing::PrintToString(r.warnings);
  EXPECT_TRUE(has_warning(r, "processes: '' is not one of"));
  // The scene's own keys.
  const Scene ds;
  same(r.scene.background_top, ds.background_top, 3, "background.top");
  same(r.scene.background_bottom, ds.background_bottom, 3, "background.bottom");
  ASSERT_EQ(r.scene.lights.size(), 1u);
  const SceneLight dl;
  same(r.scene.lights[0].pos, dl.pos, 3, "light.pos");
  same(r.scene.lights[0].color, dl.color, 3, "light.color");
  same(r.scene.lights[0].stage_center, dl.stage_center, 3, "light.stage.center");
  for (int i = 0; i < 3; ++i)
    EXPECT_DOUBLE_EQ(r.scene.shadow_focus.center[i], SceneShadowFocus{}.center[i]);
  // Its nodes'.
  const SceneNode dn;
  const SceneNode *a = find_scene_node(r.scene.nodes, "a");
  ASSERT_NE(a, nullptr);
  same(a->box_size, dn.box_size, 3, "a.box.size");
  same(a->color, dn.color, 3, "a.material.color");
  same(a->uv_scale, dn.uv_scale, 2, "a.uv.scale");
  same(a->uv_offset, dn.uv_offset, 2, "a.uv.offset");
  same(a->rotation, dn.rotation, 3, "a.rotation");
  same(a->scale, dn.scale, 3, "a.scale");
  const SceneNode *b = find_scene_node(r.scene.nodes, "b");
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(b->source_primitive, "plane");
  EXPECT_FLOAT_EQ(b->plane_size, dn.plane_size);
  same(b->scale, dn.scale, 3, "b.scale");
  const SceneNode *c = find_scene_node(r.scene.nodes, "c");
  ASSERT_NE(c, nullptr);
  EXPECT_FLOAT_EQ(c->sphere_radius, dn.sphere_radius);
  const SceneNode *d = find_scene_node(r.scene.nodes, "d");
  ASSERT_NE(d, nullptr);
  same(d->box_size, dn.box_size, 3, "d.box");
  const SceneNode *e = find_scene_node(r.scene.nodes, "e");
  ASSERT_NE(e, nullptr);
  ASSERT_EQ(e->heightfield.layers.size(), 1u);
  same(e->heightfield.layers[0].direction, SceneHeightLayer{}.direction, 2, "e.layer.direction");
  ASSERT_EQ(e->heightfield.colors.size(), 1u);
  same(e->heightfield.colors[0].color, SceneHeightColorBand{}.color, 3, "e.colors.color");
  const SceneNode *f = find_scene_node(r.scene.nodes, "f");
  ASSERT_NE(f, nullptr);
  EXPECT_FALSE(f->volren.tf.has_window);
  EXPECT_TRUE(f->volren.tf.auto_domain);
  ASSERT_EQ(f->volren.tf.points.size(), 1u);
  same(f->volren.tf.points[0].color, SceneTFPoint{}.color, 4, "f.tf.points.color");
  ASSERT_EQ(f->volren.isosurfaces.size(), 1u);
  same(f->volren.isosurfaces[0].color, SceneIsosurface{}.color, 3, "f.isosurfaces.color");
  ASSERT_EQ(f->volren.lights.size(), 1u);
  same(f->volren.lights[0].color, SceneVolRenLight{}.color, 3, "f.lights.color");
  same(f->volren.lights[0].direction, SceneVolRenLight{}.direction, 3, "f.lights.direction");
  // A solid background's word, too.
  const LoadResult solid = fresh_load("meta: { min_libcvc: 4.0.0 }\n"
                                      "scene: { background: [0.5, x, 0.5] }\n");
  ASSERT_TRUE(solid.ok) << solid.error;
  same(solid.scene.background_top, ds.background_top, 3, "background");
  same(solid.scene.background_bottom, ds.background_bottom, 3, "background");
}

// §9 enrichments: a procedural plane primitive, specular/single_color material, and a `fit:` block.
TEST(AriadneScene, PlanePrimitiveSpecularAndFit) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: ground
      type: geometry
      source: { plane: { size: 440 } }
      material: { color: [0.3, 0.34, 0.38], ambient: 0.35, diffuse: 0.85 }
    - node: bunny
      type: geometry
      source: { file: stanford.bunny }
      material: { color: [0.85, 0.82, 0.88], specular: 0.25, specular_power: 24, single_color: true }
      fit: { height: 100, up: y }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 2u);
  const SceneNode *g = find_scene_node(r.scene.nodes, "ground");
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(g->source_primitive, "plane");
  EXPECT_FLOAT_EQ(g->plane_size, 440.0f);
  EXPECT_TRUE(g->source_file.empty()); // a primitive has no file
  const SceneNode *b = find_scene_node(r.scene.nodes, "bunny");
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(b->source_file, "stanford.bunny");
  EXPECT_TRUE(b->has_specular);
  EXPECT_FLOAT_EQ(b->specular, 0.25f);
  EXPECT_FLOAT_EQ(b->specular_power, 24.0f);
  EXPECT_TRUE(b->use_single_color);
  ASSERT_TRUE(b->has_fit);
  EXPECT_FLOAT_EQ(b->fit_height, 100.0f);
  EXPECT_TRUE(b->fit_up_y);
}

// prototypes: and use: (gap item 6): an instance is the prototype's node with the using node's keys
// over it (material: merged, children: after the prototype's), its {name} args filled in, its
// mesh parts read once for every instance (hidden assets), nested prototypes expanded, and a cycle
// or an unknown name refused with a warning.
TEST(AriadneScene, PrototypesAndUse) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
prototypes:
  lamp:
    type: group
    args: { switch: lamps.on, label: plain }
    tags: ["{label}"]
    children:
      - node: pole
        source: { box: { size: [0.2, 0.2, 5] } }
        material: { color: [0.2, 0.2, 0.2] }
      - node: bulb
        source: { sphere: 0.4 }
        transform: { position: [0, 0, 5] }
        visible: "{switch}"
        material: { color: [1, 0.9, 0.6], ambient: 0.5 }
      - node: crate
        source: { box: 1 }
        body: static
  shade:
    source: { sphere: "{radius}" }
    args: { radius: 0.5 }
  post:
    type: group
    children:
      - { node: cap, use: shade }
  loop_a:
    children: [{ node: inner, use: loop_b }]
  loop_b:
    children: [{ node: inner, use: loop_a }]
scene:
  nodes:
    - node: lamp_a
      use: lamp
      transform: { position: [1, 2, 3] }
    - node: lamp_b
      use: lamp
      args: { switch: lamps.north, label: north }
      children:
        - { node: sign, source: { box: 0.3 } }
    - { node: big_shade, use: shade, args: { radius: 2 }, material: { color: [0, 1, 0] } }
    - { node: one_post, use: post }
    - { node: own_mesh, use: lamp, source: { box: 3 }, type: geometry }
    - { node: nowhere, use: missing }
    - { node: looped, use: loop_a }
scenes:
  - scene: other
    nodes:
      - { node: lamp_c, use: lamp }
)");
  ASSERT_TRUE(r.ok) << r.error;

  const SceneNode *a = find_scene_node(r.scene.nodes, "lamp_a");
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->type, "group");
  EXPECT_FLOAT_EQ(a->position[0], 1.0f);
  EXPECT_FLOAT_EQ(a->position[2], 3.0f);
  ASSERT_EQ(a->children.size(), 3u);
  EXPECT_EQ(a->children[0].id, "pole");
  EXPECT_EQ(a->children[1].visible_bind, "lamps.on"); // the arg's default
  ASSERT_EQ(a->tags.size(), 1u);
  EXPECT_EQ(a->tags[0], "plain");

  // The meshes every instance shares: a hidden asset per part, read once.
  EXPECT_EQ(a->children[0].source_asset, "prototype:lamp/0");
  EXPECT_EQ(a->children[1].source_asset, "prototype:lamp/1");
  EXPECT_TRUE(a->children[2].source_asset.empty()); // a part with a body keeps its own primitive
  EXPECT_EQ(a->children[2].source_primitive, "box");
  EXPECT_TRUE(a->children[2].body.present);
  EXPECT_FLOAT_EQ(a->children[1].color[0], 1.0f); // the part's other keys are its own still
  EXPECT_FLOAT_EQ(a->children[1].ambient, 0.5f);

  const SceneNode *b = find_scene_node(r.scene.nodes, "lamp_b");
  ASSERT_NE(b, nullptr);
  ASSERT_EQ(b->children.size(), 4u); // the prototype's three, then its own
  EXPECT_EQ(b->children[1].visible_bind, "lamps.north");
  EXPECT_EQ(b->children[0].source_asset, "prototype:lamp/0"); // the same asset as lamp_a's
  EXPECT_EQ(b->children[3].id, "sign");
  EXPECT_EQ(b->children[3].source_primitive, "box"); // the use site's own part: not shared
  ASSERT_EQ(b->tags.size(), 1u);
  EXPECT_EQ(b->tags[0], "north");
  EXPECT_FALSE(b->has_transform);

  // A token in a part's source: each instance reads its own, with its own radius.
  const SceneNode *s = find_scene_node(r.scene.nodes, "big_shade");
  ASSERT_NE(s, nullptr);
  EXPECT_TRUE(s->source_asset.empty());
  EXPECT_EQ(s->source_primitive, "sphere");
  EXPECT_FLOAT_EQ(s->sphere_radius, 2.0f);
  EXPECT_FLOAT_EQ(s->color[1], 1.0f); // the use site's material

  // Nested: post's cap is a shade, with shade's default radius.
  const SceneNode *cap = find_scene_node(r.scene.nodes, "cap");
  ASSERT_NE(cap, nullptr);
  EXPECT_EQ(cap->source_primitive, "sphere");
  EXPECT_FLOAT_EQ(cap->sphere_radius, 0.5f);

  // A source of the use site's own replaces the prototype's root mesh, and is not shared.
  const SceneNode *own = find_scene_node(r.scene.nodes, "own_mesh");
  ASSERT_NE(own, nullptr);
  EXPECT_EQ(own->type, "geometry");
  EXPECT_EQ(own->source_primitive, "box");
  EXPECT_TRUE(own->source_asset.empty());
  EXPECT_EQ(own->children.size(), 3u);

  EXPECT_TRUE(has_warning(r, "'nowhere': use: 'missing' names no prototype"));
  EXPECT_NE(find_scene_node(r.scene.nodes, "nowhere"), nullptr); // parsed as written
  EXPECT_TRUE(has_warning(r, "use: 'loop_a' is within itself"));

  // Each shared part is one asset, in every scene.
  const auto count = [](const std::vector<SceneAsset> &as, const std::string &id) {
    return std::count_if(as.begin(), as.end(), [&id](const SceneAsset &x) { return x.id == id; });
  };
  EXPECT_EQ(count(r.scene.assets, "prototype:lamp/0"), 1);
  EXPECT_EQ(count(r.scene.assets, "prototype:lamp/1"), 1);
  EXPECT_EQ(count(r.scene.assets, "prototype:lamp/2"), 0);
  ASSERT_EQ(r.scenes.size(), 1u);
  EXPECT_EQ(count(r.scenes[0].assets, "prototype:lamp/0"), 1);
  for (const SceneAsset &x : r.scene.assets)
    if (x.id == "prototype:lamp/1") {
      EXPECT_EQ(x.source.source_primitive, "sphere");
      EXPECT_FLOAT_EQ(x.source.sphere_radius, 0.4f);
    }
  const SceneNode *c = find_scene_node(r.scenes[0].nodes, "lamp_c");
  ASSERT_NE(c, nullptr);
  ASSERT_EQ(c->children.size(), 3u);
  EXPECT_EQ(c->children[0].source_asset, "prototype:lamp/0");
}

// scene: animations: (gap item 7): each animation's keys and tracks, keyframes put in time order,
// and a bad track left out with a warning.
TEST(AriadneScene, AnimationsParsed) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - { node: door, source: { box: 1 } }
  animations:
    - animation: swing
      loop: pingpong
      autoplay: false
      speed: 0.5
      duration: 4
      tracks:
        - node: door
          key: rotation
          interpolation: smooth
          keys: [[2, [0, 0, 90]], [0, [0, 0, 0]]]
        - { state: door.angle, interpolation: step, keys: [[0, 0], [2, 90]] }
        - { node: door, key: wobble, keys: [[0, 1]] }
        - { node: door, key: position, keys: [[0, [1, 2]]] }
        - { node: door, state: x, key: scale, keys: [[0, [1, 1, 1]]] }
        - { state: a.b, keys: [[0, 1], [1, [1, 2]]] }
    - { animation: spin, loop: true, tracks: [{ node: door, key: opacity, keys: [[0, 1], [1, 0]] }] }
    - { animation: "bad.id", tracks: [] }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.animations.size(), 2u);
  const SceneAnimation &s = r.scene.animations[0];
  EXPECT_EQ(s.id, "swing");
  EXPECT_EQ(s.loop, SceneAnimation::loop_mode::pingpong);
  EXPECT_FALSE(s.autoplay);
  EXPECT_DOUBLE_EQ(s.speed, 0.5);
  EXPECT_DOUBLE_EQ(s.length(), 4.0); // its duration, not its last key's 2
  ASSERT_EQ(s.tracks.size(), 2u);    // four bad tracks left out
  const SceneAnimationTrack &rot = s.tracks[0];
  EXPECT_EQ(rot.node, "door");
  EXPECT_EQ(rot.key, "rotation");
  EXPECT_EQ(rot.interpolation, SceneAnimationTrack::interp::smooth);
  ASSERT_EQ(rot.times.size(), 2u);
  EXPECT_DOUBLE_EQ(rot.times[0], 0.0); // in time order
  EXPECT_DOUBLE_EQ(rot.values[1][2], 90.0);
  EXPECT_EQ(s.tracks[1].state, "door.angle");
  EXPECT_EQ(s.tracks[1].interpolation, SceneAnimationTrack::interp::step);
  EXPECT_TRUE(has_warning(r, "track 2: a node's key: is position, rotation"));
  EXPECT_TRUE(has_warning(r, "track 3: keys: is a list of [seconds, value] with the value 3"));
  EXPECT_TRUE(
      has_warning(r, "track 4: names a node: (with a key: or a clip:) or a state:, one of them"));
  EXPECT_TRUE(has_warning(r, "track 5: keys: is a list of [seconds, value] with the value one"));
  const SceneAnimation &spin = r.scene.animations[1];
  EXPECT_EQ(spin.loop, SceneAnimation::loop_mode::loop);
  EXPECT_TRUE(spin.autoplay);
  EXPECT_DOUBLE_EQ(spin.length(), 1.0);
  EXPECT_TRUE(has_warning(r, "scene animation 'bad.id': its animation: name is a key segment"));
}

// sample_track: the first value before the first key, the last after the last; linear, step and
// smooth between (smooth flat at the ends, so a two-key track eases in and out).
TEST(AriadneScene, AnimationTrackSampling) {
  SceneAnimationTrack tr;
  tr.times = {1.0, 3.0, 5.0};
  tr.values = {{0.0, 10.0}, {4.0, 10.0}, {0.0, 20.0}};
  std::vector<double> v;
  sample_track(tr, 0.0, v);
  ASSERT_EQ(v.size(), 2u);
  EXPECT_DOUBLE_EQ(v[0], 0.0);
  sample_track(tr, 9.0, v);
  EXPECT_DOUBLE_EQ(v[1], 20.0);
  sample_track(tr, 2.0, v);
  EXPECT_DOUBLE_EQ(v[0], 2.0); // halfway, linear
  sample_track(tr, 4.5, v);
  EXPECT_DOUBLE_EQ(v[1], 17.5);
  tr.interpolation = SceneAnimationTrack::interp::step;
  sample_track(tr, 2.9, v);
  EXPECT_DOUBLE_EQ(v[0], 0.0);
  sample_track(tr, 3.0, v);
  EXPECT_DOUBLE_EQ(v[0], 4.0);
  tr.interpolation = SceneAnimationTrack::interp::smooth;
  sample_track(tr, 3.0, v); // through every key
  EXPECT_DOUBLE_EQ(v[0], 4.0);
  sample_track(tr, 2.0, v); // eases out of the first key: 0 tangent at 1, (0 - 0) / 4 at 3
  EXPECT_DOUBLE_EQ(v[0], 2.0);
  SceneAnimationTrack two;
  two.interpolation = SceneAnimationTrack::interp::smooth;
  two.times = {0.0, 1.0};
  two.values = {{0.0}, {1.0}};
  sample_track(two, 0.25, v);
  EXPECT_NEAR(v[0], 0.15625, 1e-12); // smoothstep: 3u^2 - 2u^3
  SceneAnimationTrack none;
  sample_track(none, 1.0, v);
  EXPECT_TRUE(v.empty());
}

// advance_animation: once stops at either end, loop wraps, pingpong turns back; a paused or
// zero-length animation holds.
TEST(AriadneScene, AnimationPlayback) {
  SceneAnimation a;
  a.duration = 2.0;
  SceneAnimationPlayhead h;
  advance_animation(a, 1.0, 0.5, h);
  EXPECT_DOUBLE_EQ(h.time, 0.5);
  advance_animation(a, 1.0, 5.0, h);
  EXPECT_DOUBLE_EQ(h.time, 2.0);
  EXPECT_FALSE(h.playing); // once: stopped at the end
  advance_animation(a, 1.0, 1.0, h);
  EXPECT_DOUBLE_EQ(h.time, 2.0); // and holds while stopped
  h.playing = true;
  advance_animation(a, -2.0, 0.5, h); // backwards
  EXPECT_DOUBLE_EQ(h.time, 1.0);
  advance_animation(a, -2.0, 1.0, h);
  EXPECT_DOUBLE_EQ(h.time, 0.0);
  EXPECT_FALSE(h.playing);

  a.loop = SceneAnimation::loop_mode::loop;
  h = SceneAnimationPlayhead{};
  advance_animation(a, 1.0, 5.5, h);
  EXPECT_DOUBLE_EQ(h.time, 1.5);
  EXPECT_TRUE(h.playing);
  advance_animation(a, -1.0, 2.0, h);
  EXPECT_DOUBLE_EQ(h.time, 1.5);

  a.loop = SceneAnimation::loop_mode::pingpong;
  h = SceneAnimationPlayhead{};
  advance_animation(a, 1.0, 2.5, h); // there, and half a second back
  EXPECT_DOUBLE_EQ(h.time, 1.5);
  EXPECT_FALSE(h.forward);
  advance_animation(a, 1.0, 2.0, h); // back to 0, and half a second out again
  EXPECT_DOUBLE_EQ(h.time, 0.5);
  EXPECT_TRUE(h.forward);

  SceneAnimation empty;
  h = SceneAnimationPlayhead{};
  advance_animation(empty, 1.0, 1.0, h);
  EXPECT_DOUBLE_EQ(h.time, 0.0);
}

// A clip: track (gap item 8) names a node and its model's clip, with no key or keys; one with no
// node is left out, and one with keys or a state: keeps the clip and says the rest is not used.
TEST(AriadneScene, AnimationClipTracks) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - { node: robot, source: { file: robot.glb } }
  animations:
    - animation: walk
      loop: true
      tracks:
        - { node: robot, clip: walk }
        - { node: robot, clip: 2, keys: [[0, 1]] }
        - { state: a.b, clip: wave }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.animations.size(), 1u);
  const SceneAnimation &a = r.scene.animations[0];
  ASSERT_EQ(a.tracks.size(), 2u);
  EXPECT_EQ(a.tracks[0].node, "robot");
  EXPECT_EQ(a.tracks[0].clip, "walk");
  EXPECT_TRUE(a.tracks[0].key.empty());
  EXPECT_TRUE(a.tracks[0].times.empty());
  EXPECT_EQ(a.tracks[1].clip, "2");
  EXPECT_TRUE(a.tracks[1].times.empty()); // its keys are not used
  EXPECT_DOUBLE_EQ(a.length(), 0.0);      // the clip's length is known once the scene reads it
  EXPECT_TRUE(has_warning(r, "track 1: a clip: track plays the node's model's clip"));
  EXPECT_TRUE(has_warning(r, "track 2: a clip: plays a node's model's clip, and names no node:"));
}

// material: { pbr: ... } and the scene's environment: (gap item 5): every key read, defaults kept,
// a bad value clamped or left out with a warning, and the Phong keys beside pbr: warned about.
TEST(AriadneScene, PbrMaterialAndEnvironment) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  environment: { sky: [0.6, 0.7, 0.9], ground: [0.1, 0.1, 0.1] }
  nodes:
    - node: car
      source: { box: 1 }
      material:
        color: [0.8, 0.1, 0.1]
        pbr: { metallic: 0.9, roughness: 0.3, emissive: [1, 0.5, 0], coat: { strength: 1, roughness: 0.1 } }
    - node: plain
      source: { box: 1 }
      material: { pbr: true }
    - node: off
      source: { box: 1 }
      material: { pbr: false, specular: 0.5 }
    - node: bad
      source: { box: 1 }
      material: { specular: 0.5, pbr: { metallic: 1.5, roughness: x, emissive: [1, 2], coat: 0.4 } }
    - node: phong
      source: { box: 1 }
      material: { color: [1, 1, 1] }
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode *car = find_scene_node(r.scene.nodes, "car");
  ASSERT_NE(car, nullptr);
  EXPECT_TRUE(car->has_pbr);
  EXPECT_FLOAT_EQ(car->pbr_metallic, 0.9f);
  EXPECT_FLOAT_EQ(car->pbr_roughness, 0.3f);
  EXPECT_FLOAT_EQ(car->pbr_emissive[0], 1.0f);
  EXPECT_FLOAT_EQ(car->pbr_emissive[1], 0.5f);
  EXPECT_FLOAT_EQ(car->pbr_emissive[2], 0.0f);
  EXPECT_FLOAT_EQ(car->pbr_coat, 1.0f);
  EXPECT_FLOAT_EQ(car->pbr_coat_roughness, 0.1f);
  EXPECT_FLOAT_EQ(car->color[0], 0.8f); // still the base colour

  const SceneNode *plain = find_scene_node(r.scene.nodes, "plain");
  ASSERT_NE(plain, nullptr);
  EXPECT_TRUE(plain->has_pbr);
  EXPECT_FLOAT_EQ(plain->pbr_metallic, 0.0f);
  EXPECT_FLOAT_EQ(plain->pbr_roughness, 0.5f);
  EXPECT_FLOAT_EQ(plain->pbr_emissive[0], 0.0f);
  EXPECT_FLOAT_EQ(plain->pbr_coat, 0.0f);

  const SceneNode *off = find_scene_node(r.scene.nodes, "off");
  ASSERT_NE(off, nullptr);
  EXPECT_FALSE(off->has_pbr);
  EXPECT_TRUE(off->has_specular);
  EXPECT_FALSE(has_warning(r, "'off': material.pbr shades it physically"));

  const SceneNode *bad = find_scene_node(r.scene.nodes, "bad");
  ASSERT_NE(bad, nullptr);
  EXPECT_TRUE(bad->has_pbr);
  EXPECT_FLOAT_EQ(bad->pbr_metallic, 1.0f);    // clamped
  EXPECT_FLOAT_EQ(bad->pbr_roughness, 0.5f);   // not a number: the default
  EXPECT_FLOAT_EQ(bad->pbr_emissive[0], 0.0f); // two channels: not used
  EXPECT_FLOAT_EQ(bad->pbr_coat, 0.4f);
  EXPECT_FLOAT_EQ(bad->pbr_coat_roughness, 0.0f);
  EXPECT_TRUE(has_warning(r, "'bad': material.pbr.metallic is 0..1, not 1.5"));
  EXPECT_TRUE(has_warning(r, "'bad': material.pbr.roughness is a number 0..1"));
  EXPECT_TRUE(has_warning(r, "'bad': material.pbr.emissive is a colour"));
  EXPECT_TRUE(has_warning(r, "'bad': material.pbr shades it physically"));

  const SceneNode *phong = find_scene_node(r.scene.nodes, "phong");
  ASSERT_NE(phong, nullptr);
  EXPECT_FALSE(phong->has_pbr);

  EXPECT_TRUE(r.scene.has_environment);
  EXPECT_FALSE(r.scene.environment_off);
  EXPECT_FLOAT_EQ(r.scene.environment_sky[2], 0.9f);
  EXPECT_FLOAT_EQ(r.scene.environment_horizon[0], 0.42f); // unset: the default
  EXPECT_FLOAT_EQ(r.scene.environment_ground[1], 0.1f);

  for (const char *spelling : {"false", "none", "true", "[1, 2]"}) {
    LoadResult e = fresh_load(std::string(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  environment: )") + spelling +
                              R"(
  nodes:
    - node: n
      source: { box: 1 }
)");
    ASSERT_TRUE(e.ok) << e.error;
    const std::string s = spelling;
    EXPECT_EQ(e.scene.has_environment, s != "[1, 2]") << s;
    EXPECT_EQ(e.scene.environment_off, s == "false" || s == "none") << s;
    EXPECT_EQ(has_warning(e, "scene environment is"), s == "[1, 2]") << s;
  }
}

// A volren/volslice volume declared as the signed distance field of a MESH:
// source: { sdf: { mesh: <uri>, dim: N } } — no pre-baked volume asset.
TEST(AriadneScene, VolumeSdfMeshSource) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: bunny_volume
      type: volren
      source: { sdf: { mesh: stanford.bunny, dim: 48 } }
      fit: { height: 100, up: y }
      volren: { distance_field: true, isosurfaces: [ { value: 0.0, color: [0.8, 0.8, 0.9] } ] }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  const SceneNode *v = find_scene_node(r.scene.nodes, "bunny_volume");
  ASSERT_NE(v, nullptr);
  EXPECT_EQ(v->type, "volren");
  EXPECT_EQ(v->source_sdf_mesh, "stanford.bunny"); // the mesh the SDF is computed from
  EXPECT_EQ(v->sdf_dim, 48);
  EXPECT_TRUE(v->source_file.empty()); // an sdf source is not a file
  ASSERT_TRUE(v->has_fit);             // fit is applied to the mesh BEFORE the SDF (framing parity)
  EXPECT_FLOAT_EQ(v->fit_height, 100.0f);
  ASSERT_TRUE(v->has_volren);
  ASSERT_EQ(v->volren.isosurfaces.size(), 1u);
  EXPECT_EQ(v->sdf_algorithm, "v2"); // the default
}

// fit: { up: x | y | z, flip } -- the dataset's up axis and an upside-down scan -- and the
// document's directory on every node (SceneNode::base_dir: where a custom node's relative
// paths resolve; empty for a document loaded from a string).
TEST(AriadneScene, FitUpAxisFlipAndBaseDir) {
  SKIP_WITHOUT_YAML();
  const std::string doc = R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: ct
      type: fe_lab
      source: { file: ../data/ct.rawiv }
      fit: { height: 100, up: X, flip: true }
      children:
        - node: inner
          source: { file: stanford.bunny }
          fit: { height: 10 }
)";
  LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode *ct = find_scene_node(r.scene.nodes, "ct");
  ASSERT_NE(ct, nullptr);
  EXPECT_EQ(ct->fit_up, "x"); // lower-cased
  EXPECT_FALSE(ct->fit_up_y);
  EXPECT_TRUE(ct->fit_flip);
  EXPECT_TRUE(ct->base_dir.empty()); // from a string: no directory
  ASSERT_EQ(ct->children.size(), 1u);
  EXPECT_EQ(ct->children[0].fit_up, "z"); // the default
  EXPECT_FALSE(ct->children[0].fit_flip);

  const std::string path = write_temp_ari("fit_base_dir.ari", doc);
  LoadResult f = fresh_load_file(path);
  ASSERT_TRUE(f.ok) << f.error;
  const SceneNode *fct = find_scene_node(f.scene.nodes, "ct");
  ASSERT_NE(fct, nullptr);
  namespace fs = std::filesystem;
  const fs::path dir = fs::weakly_canonical(fs::path(path)).parent_path();
  EXPECT_EQ(fs::path(fct->base_dir), dir);
  ASSERT_EQ(fct->children.size(), 1u);
  EXPECT_EQ(fs::path(fct->children[0].base_dir), dir); // children too
}

// source: { sdf: { ..., algorithm: v1|v2|igl } } picks the cvc::sdf implementation; the loader
// keeps it lower-cased and leaves validation (and the igl -> v2 fallback) to the realizer.
TEST(AriadneScene, VolumeSdfAlgorithm) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: a
      type: volren
      source: { sdf: { mesh: stanford.bunny, dim: 16, algorithm: IGL } }
    - node: b
      type: volslice
      source: { sdf: { mesh: stanford.bunny, algorithm: v1 } }
    - node: c
      type: fe_lab
      source: { sdf: { mesh: stanford.bunny } }
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode *a = find_scene_node(r.scene.nodes, "a");
  const SceneNode *b = find_scene_node(r.scene.nodes, "b");
  const SceneNode *c = find_scene_node(r.scene.nodes, "c");
  ASSERT_NE(a, nullptr);
  ASSERT_NE(b, nullptr);
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(a->sdf_algorithm, "igl");
  EXPECT_EQ(a->sdf_dim, 16);
  EXPECT_EQ(b->sdf_algorithm, "v1");
  EXPECT_EQ(c->sdf_algorithm, "v2");
  EXPECT_EQ(c->source_sdf_mesh, "stanford.bunny"); // a custom node type reads the same source
  EXPECT_FALSE(c->props.has("source"));            // ... which the built-in parser consumed
}

// §5.4 Level of detail. `lod: true` / `false` stays a scalar in props (the realizer reads it).
// `lod: { rungs }` on a built-in node puts each rung's nodes into its children, marked with their
// rung. Its errors are made monotone, and a rung node's body: is dropped. A custom type's lod: map
// stays its own, in props.
TEST(AriadneScene, LodRungs) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: mesh
      source: { file: m.ply }
      lod: true
    - node: tile
      type: group
      children:
        - { node: always, type: group }
      lod:
        bounds: [-1, -1, -1, 1, 1, 1]
        rungs:
          - error_m: 0
            nodes:
              - { node: q0, source: { file: q0.ply }, material: { texture: q0.jpg } }
              - { node: q1, source: { file: q1.ply }, body: { motion: static, shape: box } }
          - error_m: 500
            nodes:
              - { node: whole, source: { file: tile.ply } }
          - error_m: 100
    - node: layer
      type: entity_layer
      lod: { near_cap: 4 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode *mesh = find_scene_node(r.scene.nodes, "mesh");
  ASSERT_NE(mesh, nullptr);
  EXPECT_TRUE(mesh->props.flag("lod", false));
  EXPECT_TRUE(mesh->lod_errors.empty());
  const SceneNode *tile = find_scene_node(r.scene.nodes, "tile");
  ASSERT_NE(tile, nullptr);
  EXPECT_EQ(tile->lod_errors, (std::vector<double>{0.0, 500.0, 500.0})); // 100 raised to 500
  EXPECT_TRUE(tile->lod_has_bounds);
  EXPECT_DOUBLE_EQ(tile->lod_bounds[0], -1.0);
  EXPECT_DOUBLE_EQ(tile->lod_bounds[5], 1.0);
  ASSERT_EQ(tile->children.size(), 4u);
  EXPECT_EQ(tile->children[0].id, "always");
  EXPECT_EQ(tile->children[0].lod_rung, -1);
  EXPECT_EQ(tile->children[1].id, "q0");
  EXPECT_EQ(tile->children[1].lod_rung, 0);
  EXPECT_EQ(tile->children[1].material_texture, "q0.jpg");
  EXPECT_EQ(tile->children[2].id, "q1");
  EXPECT_EQ(tile->children[2].lod_rung, 0);
  EXPECT_FALSE(tile->children[2].body.present); // no physics in a rung
  EXPECT_EQ(tile->children[3].id, "whole");
  EXPECT_EQ(tile->children[3].lod_rung, 1);
  bool below = false, body = false;
  for (const std::string &w : r.warnings) {
    below = below || w.find("error_m is below") != std::string::npos;
    body = body || w.find("not supported in a lod: rung") != std::string::npos;
  }
  EXPECT_TRUE(below);
  EXPECT_TRUE(body);
  const SceneNode *layer = find_scene_node(r.scene.nodes, "layer");
  ASSERT_NE(layer, nullptr);
  EXPECT_TRUE(layer->lod_errors.empty());
  ASSERT_NE(layer->props.find("lod"), nullptr);
  EXPECT_TRUE(layer->props.find("lod")->is_map());
}

// material: { texture: <uri> } — an image sampled through the mesh UVs.
TEST(AriadneScene, MaterialTexture) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: ground
      type: geometry
      source: { heightfield: { size: 10, resolution: 4 } }
      material: { texture: forest_floor.png }
    - node: decal
      type: geometry
      source: { plane: { size: 5 } }
      material: { texture: { uri: "file://logo.png" } }
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode *g = find_scene_node(r.scene.nodes, "ground");
  ASSERT_NE(g, nullptr);
  EXPECT_TRUE(g->has_material);
  EXPECT_EQ(g->material_texture, "forest_floor.png"); // scalar form
  const SceneNode *d = find_scene_node(r.scene.nodes, "decal");
  ASSERT_NE(d, nullptr);
  EXPECT_EQ(d->material_texture, "file://logo.png"); // { uri: } form
}

// §5.4 live textures: material: { texture: { stream } } names a stream or a raster mirror; a
// file beside it is ignored (and said so).
TEST(AriadneScene, MaterialTextureStream) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: board
      source: { plane: 4 }
      material: { texture: { stream: streams.board } }
    - node: both
      source: { plane: 4 }
      material: { texture: { stream: fog.tint, uri: "file://x.png" } }
    - node: still
      source: { plane: 4 }
      material: { texture: { uri: "file://y.png" } }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 3u);
  EXPECT_EQ(r.scene.nodes[0].material_texture_stream, "streams.board");
  EXPECT_TRUE(r.scene.nodes[0].material_texture.empty());
  EXPECT_EQ(r.scene.nodes[1].material_texture_stream, "fog.tint");
  EXPECT_TRUE(r.scene.nodes[1].material_texture.empty());
  EXPECT_TRUE(has_warning(r, "'both': material.texture has a stream: and a file"));
  EXPECT_TRUE(r.scene.nodes[2].material_texture_stream.empty());
  EXPECT_EQ(r.scene.nodes[2].material_texture, "file://y.png");
}

// §9 shaders: a `shader:` block — the scalar preset shorthand, and the full map form with a
// disable_coord_shift flag + ordered vertex/fragment GLSL splices.
TEST(AriadneScene, ShaderPresetShorthandAndFullBlock) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: terrain
      type: geometry
      source: { plane: { size: 10 } }
      shader: terrain_bump
    - node: trunk
      type: geometry
      source: { plane: { size: 3 } }
      shader:
        disable_coord_shift: true
        vertex:
          - { at: "//VTK::Normal::Dec", code: "out vec3 c;" }
        fragment:
          - { at: "//VTK::Normal::Impl", code: "{ gl_FragData[0]=vec4(1.0); }" }
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode *t = find_scene_node(r.scene.nodes, "terrain");
  ASSERT_NE(t, nullptr);
  EXPECT_TRUE(t->shader.present);
  EXPECT_EQ(t->shader.preset, "terrain_bump"); // scalar shorthand → a named preset
  EXPECT_FALSE(t->shader.disable_coord_shift);
  EXPECT_TRUE(t->shader.vertex.empty());

  const SceneNode *k = find_scene_node(r.scene.nodes, "trunk");
  ASSERT_NE(k, nullptr);
  EXPECT_TRUE(k->shader.present);
  EXPECT_TRUE(k->shader.preset.empty());
  EXPECT_TRUE(k->shader.disable_coord_shift);
  ASSERT_EQ(k->shader.vertex.size(), 1u);
  EXPECT_EQ(k->shader.vertex[0].at, "//VTK::Normal::Dec");
  EXPECT_EQ(k->shader.vertex[0].code, "out vec3 c;");
  ASSERT_EQ(k->shader.fragment.size(), 1u);
  EXPECT_EQ(k->shader.fragment[0].at, "//VTK::Normal::Impl");
  // A node with no shader: block leaves shader.present false.
  const SceneNode *none = find_scene_node(r.scene.nodes, "terrain");
  (void)none;
}

// A node with no `shader:` block has no shader surface.
TEST(AriadneScene, NoShaderBlockIsAbsent) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: g
      type: geometry
      source: { plane: { size: 2 } }
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode *g = find_scene_node(r.scene.nodes, "g");
  ASSERT_NE(g, nullptr);
  EXPECT_FALSE(g->shader.present);
}

// §9 clip: a `clip:` block — box (list or {min,max}), planes with a literal / bound /
// {bind,default} offset, and `children:` — every coordinate in the node's own frame. `clip` is a
// known key (it is not swept into a custom node's props), and a node without one has clip.present
// false.
TEST(AriadneScene, ClipBoxPlanesOffsetsChildren) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: region
      type: group
      clip:
        box: [-1, -2, -3, 1, 2, 3]
        planes:
          - { origin: [0, 0, 0.5], normal: [0, 0, -1] }
          - { normal: [1, 0, 0], offset: 0.25 }
          - { normal: [0, 1, 0], offset: sim.cut_y }
          - { normal: [0, 0, 2], offset: { bind: sim.cut_z, default: -0.5 } }
        children: true
      children:
        - node: mesh
          type: geometry
          source: { plane: { size: 2 } }
          clip: { box: { min: [0, 0, 0], max: [1, 1, 1] } }
        - node: plain
          type: geometry
          source: { plane: { size: 2 } }
    - node: custom_thing
      type: my_custom
      clip: { planes: [ { normal: [1, 0, 0] } ] }
      size: 3
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode *g = find_scene_node(r.scene.nodes, "region");
  ASSERT_NE(g, nullptr);
  const SceneClip &c = g->clip;
  EXPECT_TRUE(c.present);
  ASSERT_TRUE(c.has_box);
  EXPECT_DOUBLE_EQ(c.box[0], -1.0);
  EXPECT_DOUBLE_EQ(c.box[4], 2.0);
  EXPECT_DOUBLE_EQ(c.box[5], 3.0);
  ASSERT_EQ(c.planes.size(), 4u);
  EXPECT_DOUBLE_EQ(c.planes[0].origin[2], 0.5);
  EXPECT_DOUBLE_EQ(c.planes[0].normal[2], -1.0);
  EXPECT_DOUBLE_EQ(c.planes[0].offset, 0.0);
  EXPECT_TRUE(c.planes[0].offset_bind.empty());
  EXPECT_DOUBLE_EQ(c.planes[1].offset, 0.25); // a literal offset
  EXPECT_TRUE(c.planes[1].offset_bind.empty());
  EXPECT_EQ(c.planes[2].offset_bind, "sim.cut_y"); // a bare path binds
  EXPECT_DOUBLE_EQ(c.planes[2].offset, 0.0);
  EXPECT_EQ(c.planes[3].offset_bind, "sim.cut_z"); // { bind, default }
  EXPECT_DOUBLE_EQ(c.planes[3].offset, -0.5);
  EXPECT_DOUBLE_EQ(c.planes[3].normal[2], 2.0); // as written; the realizer normalizes
  EXPECT_TRUE(c.children);

  const SceneNode *m = find_scene_node(r.scene.nodes, "mesh");
  ASSERT_NE(m, nullptr);
  ASSERT_TRUE(m->clip.has_box); // the { min, max } form
  EXPECT_DOUBLE_EQ(m->clip.box[0], 0.0);
  EXPECT_DOUBLE_EQ(m->clip.box[3], 1.0);
  EXPECT_TRUE(m->clip.planes.empty());
  EXPECT_FALSE(m->clip.children);

  const SceneNode *p = find_scene_node(r.scene.nodes, "plain");
  ASSERT_NE(p, nullptr);
  EXPECT_FALSE(p->clip.present);

  // A custom node keeps its own keys in props, but `clip` is parsed, not swept in there.
  const SceneNode *cu = find_scene_node(r.scene.nodes, "custom_thing");
  ASSERT_NE(cu, nullptr);
  EXPECT_TRUE(cu->clip.present);
  ASSERT_EQ(cu->clip.planes.size(), 1u);
  bool sawClip = false, sawSize = false;
  for (const auto &kv : cu->props.entries) {
    sawClip = sawClip || kv.first == "clip";
    sawSize = sawSize || kv.first == "size";
  }
  EXPECT_FALSE(sawClip);
  EXPECT_TRUE(sawSize);
}

// Malformed clip values leave fields at their defaults rather than failing the load.
TEST(AriadneScene, ClipMalformedValuesDefault) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: a
      type: group
      clip:
        box: [0, 0, 0]
        planes:
          - { normal: [x, 1, 0], origin: [1, 2] }
          - not-a-map
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode *a = find_scene_node(r.scene.nodes, "a");
  ASSERT_NE(a, nullptr);
  EXPECT_TRUE(a->clip.present);
  EXPECT_FALSE(a->clip.has_box);                      // fewer than six numbers
  ASSERT_EQ(a->clip.planes.size(), 1u);               // the scalar entry is skipped
  EXPECT_DOUBLE_EQ(a->clip.planes[0].normal[0], 0.0); // "x" is not a number: the default stays
  EXPECT_DOUBLE_EQ(a->clip.planes[0].normal[1], 1.0);
  EXPECT_DOUBLE_EQ(a->clip.planes[0].origin[0], 0.0); // a 2-vector is not an origin
}

// A procedural heightfield geometry source: source: { heightfield: { size, resolution, layers,
// colors } } — the reusable terrain primitive, authored with no asset.
TEST(AriadneScene, HeightfieldSource) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: terrain
      type: geometry
      source:
        heightfield:
          size: 240
          resolution: 48
          layers:
            - { kind: dome, amplitude: 18, radius: 90 }
            - { kind: wave, amplitude: 6, wavelength: 70, direction: [1, 0], phase: 0.5 }
          colors:
            - { max_height: 2, color: [0.80, 0.75, 0.50] }
            - { max_height: 30, color: [0.30, 0.50, 0.20] }
      material: { single_color: false }
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode *t = find_scene_node(r.scene.nodes, "terrain");
  ASSERT_NE(t, nullptr);
  EXPECT_EQ(t->type, "geometry");
  ASSERT_TRUE(t->has_heightfield);
  EXPECT_TRUE(t->source_file.empty()); // a heightfield source is not a file
  EXPECT_FLOAT_EQ(t->heightfield.size, 240.0f);
  EXPECT_EQ(t->heightfield.resolution, 48);
  ASSERT_EQ(t->heightfield.layers.size(), 2u);
  EXPECT_EQ(t->heightfield.layers[0].kind, "dome");
  EXPECT_FLOAT_EQ(t->heightfield.layers[0].amplitude, 18.0f);
  EXPECT_FLOAT_EQ(t->heightfield.layers[0].radius, 90.0f);
  EXPECT_EQ(t->heightfield.layers[1].kind, "wave");
  EXPECT_FLOAT_EQ(t->heightfield.layers[1].wavelength, 70.0f);
  EXPECT_FLOAT_EQ(t->heightfield.layers[1].direction[0], 1.0f);
  EXPECT_FLOAT_EQ(t->heightfield.layers[1].phase, 0.5f);
  ASSERT_EQ(t->heightfield.colors.size(), 2u);
  EXPECT_FLOAT_EQ(t->heightfield.colors[0].max_height, 2.0f);
  EXPECT_FLOAT_EQ(t->heightfield.colors[1].color[1], 0.50f);
}

// A generated terrain as a geometry source: source: { terrain: {...} } is a heightfield whose
// ground is a cvc::world terrain generator's (fbm by default, at a generated world's scale), and a
// heightfield may name a generator too.
TEST(AriadneScene, TerrainSource) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: hills
      source: { terrain: { size: 5000, seed: 3, amp: 120 } }
    - node: valley
      source: { terrain: { generator: dem, file: valley.npy, size: 800, resolution: 129 } }
    - node: bumpy
      source: { heightfield: { generator: fbm, size: 100, layers: [{ kind: dome, amplitude: 4, radius: 20 }] } }
    - node: plain
      source: { heightfield: { size: 10, resolution: 4 } }
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode *h = find_scene_node(r.scene.nodes, "hills");
  ASSERT_NE(h, nullptr);
  ASSERT_TRUE(h->has_heightfield);
  EXPECT_EQ(h->heightfield.generator, "fbm");
  EXPECT_FLOAT_EQ(h->heightfield.size, 5000.0f);
  EXPECT_EQ(h->heightfield.resolution, 1001); // one vertex per 5 m
  EXPECT_DOUBLE_EQ(h->heightfield.seed, 3.0);
  EXPECT_DOUBLE_EQ(h->heightfield.amp, 120.0);
  const SceneNode *v = find_scene_node(r.scene.nodes, "valley");
  ASSERT_NE(v, nullptr);
  EXPECT_EQ(v->heightfield.generator, "dem");
  EXPECT_EQ(v->heightfield.file, "valley.npy");
  EXPECT_EQ(v->heightfield.resolution, 129);
  const SceneNode *b = find_scene_node(r.scene.nodes, "bumpy");
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(b->heightfield.generator, "fbm");
  EXPECT_EQ(b->heightfield.resolution, 21);
  EXPECT_EQ(b->heightfield.layers.size(), 1u);
  const SceneNode *p = find_scene_node(r.scene.nodes, "plain");
  ASSERT_NE(p, nullptr);
  EXPECT_TRUE(p->heightfield.generator.empty()); // the layers alone, as before
  EXPECT_EQ(p->heightfield.resolution, 4);
}

// physics: and body: (WORLD-GEOMETRY-ROADMAP.md, G5) — the scene's rigid-body world and each node's
// body, plus the box and sphere primitives a crate or a ball is drawn with. Values are lower-cased;
// the realizer checks them. `body:` never lands in props.
TEST(AriadneScene, PhysicsAndBodies) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  physics:
    gravity: [0, 0, -3.7]
    fixed_dt: 0.02
    backend: Jolt
    materials:
      ice: { friction: 0.05, restitution: 0.1 }
      rubber: { friction: 1.2 }
  nodes:
    - node: ground
      source: { heightfield: { size: 10, resolution: 11 } }
      body: static
    - node: crate
      source: { box: { size: [1, 2, 0.5] } }
      body:
        mass: 12
        material: ice
        velocity: [1, 0, 0]
        linear_damping: 0.2
    - node: ball
      source: { sphere: 0.25 }
      body: { motion: Kinematic, shape: SPHERE, density: 300 }
    - node: deco
      source: { box: 2 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  const ScenePhysics &ph = r.scene.physics;
  ASSERT_TRUE(ph.present);
  EXPECT_DOUBLE_EQ(ph.gravity[2], -3.7);
  EXPECT_DOUBLE_EQ(ph.fixed_dt, 0.02);
  EXPECT_EQ(ph.backend, "jolt");
  ASSERT_EQ(ph.materials.size(), 2u);
  EXPECT_EQ(ph.materials[0].name, "ice");
  EXPECT_DOUBLE_EQ(ph.materials[0].friction, 0.05);
  EXPECT_DOUBLE_EQ(ph.materials[0].restitution, 0.1);
  EXPECT_DOUBLE_EQ(ph.materials[1].friction, 1.2);
  EXPECT_DOUBLE_EQ(ph.materials[1].restitution, 0.0);

  const SceneNode *ground = find_scene_node(r.scene.nodes, "ground");
  ASSERT_NE(ground, nullptr);
  EXPECT_TRUE(ground->body.present);
  EXPECT_EQ(ground->body.motion, "static");
  EXPECT_EQ(ground->body.shape, "auto");

  const SceneNode *crate = find_scene_node(r.scene.nodes, "crate");
  ASSERT_NE(crate, nullptr);
  EXPECT_EQ(crate->source_primitive, "box");
  EXPECT_FLOAT_EQ(crate->box_size[1], 2.0f);
  EXPECT_FLOAT_EQ(crate->box_size[2], 0.5f);
  EXPECT_TRUE(crate->body.present);
  EXPECT_TRUE(crate->body.motion.empty()); // the realizer picks: dynamic for a mesh
  EXPECT_DOUBLE_EQ(crate->body.mass, 12.0);
  EXPECT_EQ(crate->body.material, "ice");
  EXPECT_DOUBLE_EQ(crate->body.velocity[0], 1.0);
  EXPECT_TRUE(crate->body.has_linear_damping);
  EXPECT_DOUBLE_EQ(crate->body.linear_damping, 0.2);
  EXPECT_FALSE(crate->body.has_angular_damping);
  for (const auto &kv : crate->props.entries)
    EXPECT_NE(kv.first, "body") << "body: is a built-in key";

  const SceneNode *ball = find_scene_node(r.scene.nodes, "ball");
  ASSERT_NE(ball, nullptr);
  EXPECT_EQ(ball->source_primitive, "sphere");
  EXPECT_FLOAT_EQ(ball->sphere_radius, 0.25f);
  EXPECT_EQ(ball->body.motion, "kinematic");
  EXPECT_EQ(ball->body.shape, "sphere");
  EXPECT_DOUBLE_EQ(ball->body.density, 300.0);

  const SceneNode *deco = find_scene_node(r.scene.nodes, "deco");
  ASSERT_NE(deco, nullptr);
  EXPECT_FLOAT_EQ(deco->box_size[0], 2.0f);
  EXPECT_FLOAT_EQ(deco->box_size[2], 2.0f);
  EXPECT_FALSE(deco->body.present);
}

// `physics: {}` alone declares a world with the defaults (and makes the scene non-empty);
// `physics: false` declares none.
TEST(AriadneScene, PhysicsDefaultsAndOff) {
  SKIP_WITHOUT_YAML();
  LoadResult on = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  physics: {}
)");
  ASSERT_TRUE(on.ok) << on.error;
  EXPECT_TRUE(on.scene.physics.present);
  EXPECT_TRUE(on.scene.any());
  EXPECT_DOUBLE_EQ(on.scene.physics.gravity[2], -9.80665);
  EXPECT_DOUBLE_EQ(on.scene.physics.fixed_dt, 0.0); // one clock quantum
  EXPECT_EQ(on.scene.physics.backend, "auto");
  LoadResult off = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  physics: false
)");
  ASSERT_TRUE(off.ok) << off.error;
  EXPECT_FALSE(off.scene.physics.present);
  // `backend: null` is YAML's null literal: it still names the null backend (so does `none`).
  for (const char *b : {"null", "none", "Null"}) {
    LoadResult nb = fresh_load(std::string("meta: { min_libcvc: \"0.0.0\" }\nscene:\n  physics: "
                                           "{ backend: ") +
                               b + " }\n");
    ASSERT_TRUE(nb.ok) << nb.error;
    EXPECT_EQ(nb.scene.physics.backend, "null") << b;
  }
}

// `physics:` as a scalar is a flag (ARIADNE_SPEC.md 2.2, 9.11): every spelling of false declares no
// world, every spelling of true one with the defaults.
TEST(AriadneScene, PhysicsScalarIsAFlag) {
  SKIP_WITHOUT_YAML();
  const auto doc = [](const char *v) {
    return std::string("meta: { min_libcvc: \"0.0.0\" }\nscene:\n  physics: ") + v + "\n";
  };
  for (const char *v : {"false", "False", "no", "off", "n", "0", "\"0\""}) {
    LoadResult r = fresh_load(doc(v));
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_FALSE(r.scene.physics.present) << v;
  }
  for (const char *v : {"true", "yes", "on", "y", "1", "TRUE"}) {
    LoadResult r = fresh_load(doc(v));
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.scene.physics.present) << v;
  }
}

// §9 time: a `clock:` block declares the scene's simulation clock. A bare `clock: {}` registers the
// clock and keeps the sim_transport-wired defaults (bind sim.speed / sim.paused, publish sim.time).
TEST(AriadneScene, ClockBlockDefaults) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  clock: {}
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_TRUE(r.scene.any()); // a clock-only scene is non-empty (the host must realize it to drive)
  EXPECT_TRUE(r.scene.clock.present);
  EXPECT_DOUBLE_EQ(r.scene.clock.scale, 1.0);
  EXPECT_FALSE(r.scene.clock.paused);
  EXPECT_EQ(r.scene.clock.speed_key, "sim.speed");
  EXPECT_EQ(r.scene.clock.paused_key, "sim.paused");
  EXPECT_EQ(r.scene.clock.time_key, "sim.time");
  EXPECT_TRUE(r.scene.clock.tick_key.empty()); // tick not published unless asked
}

// No `clock:` block → the clock is absent and does not make an otherwise-empty scene realize.
TEST(AriadneScene, NoClockBlockIsAbsent) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: g
      type: group
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_FALSE(r.scene.clock.present);
}

// All clock fields overridden, including custom key paths and an explicit empty key (disable a
// lane).
TEST(AriadneScene, ClockBlockOverrides) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  clock:
    scale: 2.5
    paused: true
    speed_key: demo.rate
    paused_key: demo.hold
    time_key: ""
    tick_key: demo.tick
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_TRUE(r.scene.clock.present);
  EXPECT_DOUBLE_EQ(r.scene.clock.scale, 2.5);
  EXPECT_TRUE(r.scene.clock.paused);
  EXPECT_EQ(r.scene.clock.speed_key, "demo.rate");
  EXPECT_EQ(r.scene.clock.paused_key, "demo.hold");
  EXPECT_TRUE(r.scene.clock.time_key.empty()); // explicit "" disables the publish lane
  EXPECT_EQ(r.scene.clock.tick_key, "demo.tick");
  EXPECT_EQ(r.scene.clock.hz, 0.0) << "no hz: the default 120 Hz";
}

// The world's rate (ARIADNE_WORLDS.md section 18.9): clock: { hz } takes a whole number of ticks a
// second from 10 to 240; anything else is a warning, and the world runs at 120 Hz.
TEST(AriadneScene, ClockBlockTakesAWorldsRate) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  clock: { hz: 60 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.scene.clock.hz, 60.0);
  EXPECT_TRUE(r.schema_issues.empty()) << "the schema takes hz too";
  for (const char *bad : {"7", "241", "59.5", "-60", "fast"}) {
    LoadResult b = fresh_load(
        std::string("meta: { min_libcvc: \"0.0.0\" }\nscene:\n  clock: { hz: ") + bad + " }\n");
    ASSERT_TRUE(b.ok) << b.error;
    EXPECT_EQ(b.scene.clock.hz, 0.0) << bad;
    bool warned = false;
    for (const std::string &w : b.warnings)
      warned = warned || w.find("clock: hz") != std::string::npos;
    EXPECT_TRUE(warned) << bad << ": a rate it cannot run at is said";
    EXPECT_TRUE(has_schema_issue(b, "/scene/clock/hz")) << bad;
  }
}

// How far the world may fall behind its clock: clock: { max_lag } takes seconds, more than 0 and
// at most cvc::kSimCatchupMax; anything else is a warning, and the clock keeps its catch-up.
TEST(AriadneScene, ClockBlockTakesAMaxLag) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  clock: { max_lag: 0.5 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.scene.clock.max_lag, 0.5);
  LoadResult unset = fresh_load("meta: { min_libcvc: \"0.0.0\" }\nscene:\n  clock: {}\n");
  ASSERT_TRUE(unset.ok) << unset.error;
  EXPECT_EQ(unset.scene.clock.max_lag, 0.0) << "unset: the host's catch-up";
  for (const char *bad : {"0", "-0.25", "11", "slow"}) {
    LoadResult b =
        fresh_load(std::string("meta: { min_libcvc: \"0.0.0\" }\nscene:\n  clock: { max_lag: ") +
                   bad + " }\n");
    ASSERT_TRUE(b.ok) << b.error;
    EXPECT_EQ(b.scene.clock.max_lag, 0.0) << bad;
    bool warned = false;
    for (const std::string &w : b.warnings)
      warned = warned || w.find("clock: max_lag") != std::string::npos;
    EXPECT_TRUE(warned) << bad << ": a lag it cannot use is said";
  }
}

// A `type: volume` node (the VTK GPU mapper) with a transfer function + shading toggle — the
// `volume:` block the realizer feeds to VolumeNode::setTransferFunction/setShading.
TEST(AriadneScene, VolumeTransferFunctionAndShading) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: sea
      type: volume
      source: field.vol
      material: { ambient: 0.3, diffuse: 0.7, specular: 0.4, specular_power: 18 }
      volume:
        shaded: true
        transfer_function:
          points:
            - { value: 0.0, color: [0.00, 0.42, 0.78, 0.0] }
            - { value: 1.0, color: [0.01, 0.09, 0.22, 0.5] }
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode *v = find_scene_node(r.scene.nodes, "sea");
  ASSERT_NE(v, nullptr);
  EXPECT_EQ(v->type, "volume");
  ASSERT_TRUE(v->has_volume);
  EXPECT_TRUE(v->volume.has_shaded);
  EXPECT_TRUE(v->volume.shaded);
  ASSERT_EQ(v->volume.tf.points.size(), 2u);
  EXPECT_DOUBLE_EQ(v->volume.tf.points[0].value, 0.0);
  EXPECT_FLOAT_EQ(v->volume.tf.points[1].color[3], 0.5f); // opacity rides the 4th channel
  // The lighting coefficients come from the node material block (shared with geometry).
  ASSERT_TRUE(v->has_material);
  EXPECT_FLOAT_EQ(v->ambient, 0.3f);
  ASSERT_TRUE(v->has_specular);
  EXPECT_FLOAT_EQ(v->specular_power, 18.0f);
}

// An unstyled `type: volume` node: no `volume:` block ⇒ has_volume false, so the realizer leaves
// VolumeNode's default grayscale TF and tuned shading untouched.
TEST(AriadneScene, VolumeWithoutSettingsKeepsDefaults) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: plain
      type: volume
      source: field.vol
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode *v = find_scene_node(r.scene.nodes, "plain");
  ASSERT_NE(v, nullptr);
  EXPECT_FALSE(v->has_volume);
  EXPECT_FALSE(v->volume.has_shaded);
  EXPECT_TRUE(v->volume.tf.empty());
}

// §9 enrichments: a tuned StageLighting rig and shadow resolution/update-interval.
TEST(AriadneScene, RigTuningAndShadowResolution) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  lights:
    - light: studio
      rig: three_point
      sun: true
      stage: { center: [0, 0, 50], radius: 62 }
      key: { intensity: 1.9, azimuth: -38, elevation: 52, cone: 34 }
      fill: 0.85
      back: 0.6
      warmth: 0.3
      environment: 0.7
      ambient: 0.4
  shadows: { enabled: true, resolution: 2048, update_interval: 1 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.lights.size(), 1u);
  const SceneLight &l = r.scene.lights[0];
  EXPECT_EQ(l.rig, "three_point");
  ASSERT_TRUE(l.has_stage);
  EXPECT_FLOAT_EQ(l.stage_center[2], 50.0f);
  EXPECT_FLOAT_EQ(l.stage_radius, 62.0f);
  ASSERT_TRUE(l.has_key);
  EXPECT_FLOAT_EQ(l.key_intensity, 1.9f);
  EXPECT_FLOAT_EQ(l.key_azimuth, -38.0f);
  EXPECT_FLOAT_EQ(l.key_cone, 34.0f);
  EXPECT_TRUE(l.has_sun);
  EXPECT_TRUE(l.sun);
  EXPECT_TRUE(l.has_fill);
  EXPECT_FLOAT_EQ(l.fill, 0.85f);
  EXPECT_TRUE(l.has_back);
  EXPECT_TRUE(l.has_warmth);
  EXPECT_TRUE(l.has_environment);
  EXPECT_TRUE(l.has_rig_ambient);
  EXPECT_FLOAT_EQ(l.rig_ambient, 0.4f);
  EXPECT_TRUE(r.scene.has_shadows);
  EXPECT_TRUE(r.scene.shadows_enabled);
  ASSERT_TRUE(r.scene.has_shadow_resolution);
  EXPECT_EQ(r.scene.shadow_resolution, 2048);
  ASSERT_TRUE(r.scene.has_shadow_interval);
  EXPECT_EQ(r.scene.shadow_interval, 1);
  EXPECT_FALSE(l.has_wash);
  EXPECT_FALSE(r.scene.has_shadow_softness);
  EXPECT_FALSE(r.scene.shadow_focus.present);
}

// The fast render path's keys (demo3-csma's discipline): a rig without its wash, shadow softness
// and a shadow focus (fixed, or following the camera), a ground that casts no shadow, an opaque
// texture. casts_shadow is a built-in key, not a custom node's prop.
TEST(AriadneScene, FastPathShadowKeys) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  lights:
    - light: sun
      rig: three_point
      wash: 0
    - light: hall
      rig: overhead
      wash: { intensity: 0.6, count: 6, height: 2.5 }
  shadows:
    enabled: true
    softness: 3.5
    focus: { follow: camera, min_radius: 100, max_radius: 900, per_distance: 2, lead: 0.25,
             lift: 10, ground: world }
  nodes:
    - node: world
      type: generated_world
      seed: 3
      casts_shadow: false
      material: { opaque: true }
    - node: g
      source: { plane: { size: 4 } }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.lights.size(), 2u);
  ASSERT_TRUE(r.scene.lights[0].has_wash);
  EXPECT_FLOAT_EQ(r.scene.lights[0].wash, 0.0f);
  ASSERT_TRUE(r.scene.lights[1].has_wash);
  EXPECT_FLOAT_EQ(r.scene.lights[1].wash, 0.6f);
  EXPECT_EQ(r.scene.lights[1].wash_count, 6);
  EXPECT_FLOAT_EQ(r.scene.lights[1].wash_height, 2.5f);
  ASSERT_TRUE(r.scene.has_shadow_softness);
  EXPECT_DOUBLE_EQ(r.scene.shadow_softness, 3.5);
  const SceneShadowFocus &f = r.scene.shadow_focus;
  ASSERT_TRUE(f.present);
  EXPECT_TRUE(f.follow_camera);
  EXPECT_DOUBLE_EQ(f.min_radius, 100.0);
  EXPECT_DOUBLE_EQ(f.max_radius, 900.0);
  EXPECT_DOUBLE_EQ(f.per_distance, 2.0);
  EXPECT_DOUBLE_EQ(f.lead, 0.25);
  EXPECT_DOUBLE_EQ(f.lift, 10.0);
  EXPECT_EQ(f.ground, "world");
  ASSERT_EQ(r.scene.nodes.size(), 2u);
  const SceneNode &w = r.scene.nodes[0];
  ASSERT_TRUE(w.has_casts_shadow);
  EXPECT_FALSE(w.casts_shadow);
  EXPECT_TRUE(w.material_opaque);
  EXPECT_EQ(w.props.find("casts_shadow"), nullptr); // consumed, not left for the custom type
  EXPECT_EQ(w.props.num("seed", 0.0), 3.0);
  EXPECT_FALSE(r.scene.nodes[1].has_casts_shadow);
  EXPECT_FALSE(r.scene.nodes[1].material_opaque);

  LoadResult fixed = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  shadows: { enabled: true, focus: { center: [1, 2, 3], radius: 40 } }
)");
  ASSERT_TRUE(fixed.ok) << fixed.error;
  ASSERT_TRUE(fixed.scene.shadow_focus.present);
  EXPECT_FALSE(fixed.scene.shadow_focus.follow_camera);
  EXPECT_DOUBLE_EQ(fixed.scene.shadow_focus.center[1], 2.0);
  EXPECT_DOUBLE_EQ(fixed.scene.shadow_focus.radius, 40.0);

  LoadResult cam = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  shadows: { enabled: true, focus: camera }
)");
  ASSERT_TRUE(cam.ok) << cam.error;
  EXPECT_TRUE(cam.scene.shadow_focus.follow_camera);
  EXPECT_DOUBLE_EQ(cam.scene.shadow_focus.min_radius, 150.0); // demo3's defaults
  EXPECT_DOUBLE_EQ(cam.scene.shadow_focus.max_radius, 600.0);
}

// material: { opacity }: a number 0..1 (out of range clamped, with a warning), a state path to
// follow, or { bind, default }; opaque: alongside it is kept (the realizer lets opacity win).
TEST(AriadneScene, MaterialOpacity) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: dome
      source: { sphere: 5 }
      material: { color: [1, 0.3, 0.2], opacity: 0.35 }
    - node: solid
      source: { box: 1 }
      material: { opaque: true, opacity: 0.5 }
    - node: zone
      source: { box: 2 }
      material: { opacity: zones.alpha }
    - node: veil
      source: { plane: { size: 4 } }
      material: { opacity: { bind: /veil.alpha, default: 0.2 }, opaque: true }
    - node: over
      source: { box: 1 }
      material: { opacity: 1.5 }
    - node: under
      source: { box: 1 }
      material: { opacity: -2 }
    - node: plain
      source: { box: 1 }
      material: { color: [0.5, 0.5, 0.5] }
    - node: empty
      source: { box: 1 }
      material: { opacity: { default: nope } }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 8u);
  const SceneNode &dome = r.scene.nodes[0];
  EXPECT_TRUE(dome.has_opacity);
  EXPECT_FLOAT_EQ(dome.opacity, 0.35f);
  EXPECT_TRUE(dome.opacity_bind.empty());
  EXPECT_FLOAT_EQ(dome.color[0], 1.0f);
  const SceneNode &solid = r.scene.nodes[1];
  EXPECT_TRUE(solid.has_opacity);
  EXPECT_TRUE(solid.material_opaque);
  EXPECT_FLOAT_EQ(solid.opacity, 0.5f);
  const SceneNode &zone = r.scene.nodes[2];
  EXPECT_TRUE(zone.has_opacity);
  EXPECT_EQ(zone.opacity_bind, "zones.alpha");
  EXPECT_FLOAT_EQ(zone.opacity, 1.0f); // while the key is unset
  const SceneNode &veil = r.scene.nodes[3];
  EXPECT_TRUE(veil.has_opacity);
  EXPECT_EQ(veil.opacity_bind, "/veil.alpha");
  EXPECT_FLOAT_EQ(veil.opacity, 0.2f);
  EXPECT_TRUE(veil.material_opaque);
  EXPECT_FLOAT_EQ(r.scene.nodes[4].opacity, 1.0f);
  EXPECT_FLOAT_EQ(r.scene.nodes[5].opacity, 0.0f);
  EXPECT_TRUE(has_warning(r, "scene node 'over': material.opacity is 0..1, not 1.5 — clamped"));
  EXPECT_TRUE(has_warning(r, "scene node 'under': material.opacity is 0..1, not -2 — clamped"));
  EXPECT_FALSE(r.scene.nodes[6].has_opacity);
  EXPECT_FLOAT_EQ(r.scene.nodes[6].opacity, 1.0f);
  EXPECT_FALSE(r.scene.nodes[7].has_opacity);
  EXPECT_TRUE(has_warning(r, "scene node 'empty': material.opacity is a number 0..1"));
}

// assets: (id -> a node's source and fit), source: { asset } on a node, scenes: entries (each a
// whole scene with its id, and the document's assets), main_view: on a scene, and the cameras:
// a scene names.
TEST(AriadneScene, AssetsScenesAndMainView) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
assets:
  bunny: { source: { file: stanford.bunny }, fit: { height: 4, up: y } }
  crate: { source: { box: { size: 2 } } }
scene:
  main_view: { show: [courtyard], hide: debug }
  cameras:
    - { camera: overview, mode: map }
    - { camera: rig, azimuth: -30, elevation: 20, zoom: 1.5 }
  nodes:
    - { node: b, source: { asset: bunny }, tags: [courtyard] }
scenes:
  - scene: night
    background: [0.0, 0.0, 0.1]
    shadows: { enabled: true, softness: 4 }
    lights: [{ light: moon, kind: directional, azimuth: 200, elevation: 30 }]
    nodes:
      - { node: c, source: { asset: crate } }
  - { nodes: [] }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.assets.size(), 2u);
  EXPECT_EQ(r.scene.assets[0].id, "bunny");
  EXPECT_EQ(r.scene.assets[0].source.source_file, "stanford.bunny");
  EXPECT_TRUE(r.scene.assets[0].source.has_fit);
  EXPECT_EQ(r.scene.assets[1].source.source_primitive, "box");
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  EXPECT_EQ(r.scene.nodes[0].source_asset, "bunny");
  EXPECT_TRUE(r.scene.nodes[0].source_file.empty());
  EXPECT_TRUE(r.scene.has_main_view);
  EXPECT_EQ(r.scene.main_show, (std::vector<std::string>{"courtyard"}));
  EXPECT_EQ(r.scene.main_hide, (std::vector<std::string>{"debug"}));
  ASSERT_EQ(r.scene.cameras.size(), 2u);
  EXPECT_EQ(r.scene.cameras[0].id, "overview");
  EXPECT_EQ(r.scene.cameras[0].mode, "map");
  EXPECT_TRUE(r.scene.cameras[1].has_azimuth);
  EXPECT_DOUBLE_EQ(r.scene.cameras[1].azimuth, -30.0);
  EXPECT_DOUBLE_EQ(r.scene.cameras[1].zoom, 1.5);
  ASSERT_EQ(r.scenes.size(), 1u); // the unnamed entry is warned of and dropped
  const Scene &night = r.scenes[0];
  EXPECT_EQ(night.id, "night");
  EXPECT_TRUE(night.has_background);
  EXPECT_TRUE(night.shadows_enabled);
  ASSERT_EQ(night.lights.size(), 1u);
  ASSERT_EQ(night.nodes.size(), 1u);
  EXPECT_EQ(night.nodes[0].source_asset, "crate");
  EXPECT_EQ(night.assets.size(), 2u); // every scene can name every asset
  bool warned = false;
  for (const std::string &w : r.warnings)
    warned = warned || w.find("no `scene:` name") != std::string::npos;
  EXPECT_TRUE(warned);
}

// §5.18 a camera's authored viewpoint: position, target, up, fov, near, far, orthographic, height;
// a camera without them keeps the defaults, and a malformed vector or an fov out of range is left
// out rather than half read.
TEST(AriadneScene, CameraViewpoints) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  cameras:
    - camera: main
      position: [12, -9, 7.5]
      target: [1, 1, 0]
      up: [0, 1, 0]
      fov: 35
      near: 0.25
      far: 400
    - { camera: plan, orthographic: true, height: 16, target: [0, 0, 0] }
    - { camera: rig, azimuth: -30 }
    - { camera: bad, position: [1, two, 3], target: [1, 2], up: [0, 0, 0], fov: 200 }
  nodes: []
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.cameras.size(), 4u);
  const SceneCamera &m = r.scene.cameras[0];
  EXPECT_EQ(m.id, "main");
  EXPECT_TRUE(m.has_position && m.has_target && m.has_up);
  EXPECT_DOUBLE_EQ(m.position[2], 7.5);
  EXPECT_DOUBLE_EQ(m.target[0], 1.0);
  EXPECT_DOUBLE_EQ(m.up[1], 1.0);
  EXPECT_DOUBLE_EQ(m.fov, 35.0);
  EXPECT_DOUBLE_EQ(m.near_clip, 0.25);
  EXPECT_DOUBLE_EQ(m.far_clip, 400.0);
  EXPECT_FALSE(m.orthographic);
  const SceneCamera &p = r.scene.cameras[1];
  EXPECT_TRUE(p.orthographic);
  EXPECT_DOUBLE_EQ(p.height, 16.0);
  EXPECT_FALSE(p.has_position);
  EXPECT_TRUE(p.has_target);
  const SceneCamera &g = r.scene.cameras[2];
  EXPECT_FALSE(g.has_position || g.has_target || g.has_up || g.orthographic);
  EXPECT_DOUBLE_EQ(g.fov, 0.0);
  EXPECT_DOUBLE_EQ(g.near_clip, 0.0);
  EXPECT_DOUBLE_EQ(g.up[2], 1.0);
  const SceneCamera &b = r.scene.cameras[3];
  EXPECT_FALSE(b.has_position || b.has_target || b.has_up);
  EXPECT_DOUBLE_EQ(b.fov, 0.0);
}

// §9.5.1 tags: a list or one name, on any node at any depth; a built-in key, not a custom node's
// prop. A node without tags has none (it is in every view).
TEST(AriadneScene, NodeTags) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: agents
      tags: [sim, debug]
      source: { box: { size: 1 } }
      children:
        - node: label
          tags: annotation
          source: { sphere: 0.2 }
    - node: forest
      type: forest_trees
      tags: [scenery]
      count: 4
    - node: ground
      source: { plane: { size: 4 } }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 3u);
  EXPECT_EQ(r.scene.nodes[0].tags, (std::vector<std::string>{"sim", "debug"}));
  ASSERT_EQ(r.scene.nodes[0].children.size(), 1u);
  EXPECT_EQ(r.scene.nodes[0].children[0].tags, (std::vector<std::string>{"annotation"}));
  EXPECT_EQ(r.scene.nodes[1].tags, (std::vector<std::string>{"scenery"}));
  EXPECT_EQ(r.scene.nodes[1].props.find("tags"), nullptr); // consumed, not left for the custom type
  EXPECT_EQ(r.scene.nodes[1].props.num("count", 0.0), 4.0);
  EXPECT_TRUE(r.scene.nodes[2].tags.empty());
}

// §5.4 repeat: on a scene node: the count is kept as written (a number, a state key, an
// expression), the key is consumed (not a custom type's prop), and the template keeps its tags,
// visible:, transform: and children for its copies. An id without {i} gets _{i}.
TEST(AriadneScene, RepeatParsedOntoNode) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: disc_{i}
      repeat: markers
      tags: [markers, "m{i}"]
      visible: markers.{i}.on
      source: { sphere: 0.5 }
      transform: { position: [1, 2, 3] }
      children:
        - node: ring
          source: { box: 0.2 }
    - node: beacon
      type: lamp
      repeat: 3
      hue: "h{i}"
    - node: pin
      repeat: (int (state-get "pins"))
    - node: plain
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 4u);
  const SceneNode &disc = r.scene.nodes[0];
  EXPECT_EQ(disc.id, "disc_{i}");
  EXPECT_EQ(disc.repeat, "markers");
  EXPECT_EQ(disc.tags, (std::vector<std::string>{"markers", "m{i}"}));
  EXPECT_EQ(disc.visible_bind, "markers.{i}.on");
  EXPECT_TRUE(disc.has_transform);
  EXPECT_FLOAT_EQ(disc.position[2], 3.0f);
  ASSERT_EQ(disc.children.size(), 1u);
  EXPECT_EQ(disc.props.find("repeat"), nullptr); // consumed, not a prop
  const SceneNode &beacon = r.scene.nodes[1];
  EXPECT_EQ(beacon.id, "beacon_{i}"); // no {i}: each copy is still named apart
  EXPECT_EQ(beacon.repeat, "3");
  EXPECT_EQ(beacon.props.find("repeat"), nullptr);
  EXPECT_EQ(beacon.props.str("hue"), "h{i}"); // substituted per copy, not at load
  EXPECT_EQ(r.scene.nodes[2].repeat, "(int (state-get \"pins\"))");
  EXPECT_TRUE(r.scene.nodes[3].repeat.empty());
  EXPECT_EQ(r.scene.nodes[3].id, "plain");
  EXPECT_FALSE(has_warning(r, "repeat"));
}

TEST(AriadneScene, RepeatCountKinds) {
  using K = SceneRepeatCount::Kind;
  EXPECT_EQ(scene_repeat_count("").kind, K::none);
  EXPECT_EQ(scene_repeat_count(" 12 ").kind, K::literal);
  EXPECT_EQ(scene_repeat_count(" 12 ").literal, 12);
  EXPECT_EQ(scene_repeat_count("-4").literal, 0);
  EXPECT_EQ(scene_repeat_count("99999999999999999999").literal, kSceneRepeatMax);
  const SceneRepeatCount key = scene_repeat_count("sim.markers");
  EXPECT_EQ(key.kind, K::key);
  EXPECT_EQ(key.text, "sim.markers");
  EXPECT_EQ(scene_repeat_count("/abs.count").kind, K::key);
  EXPECT_EQ(scene_repeat_count("3.5").kind, K::key); // not a whole number: a key named "3.5"
  const SceneRepeatCount ex = scene_repeat_count("(length (state-get \"l\"))");
  EXPECT_EQ(ex.kind, K::expression);
  EXPECT_EQ(ex.text, "(length (state-get \"l\"))");
}

// A copy is the template with {i} filled in where a copy names its state or its data; a child with
// a repeat: of its own keeps its {i} for its own copies.
TEST(AriadneScene, RepeatInstanceSubstitutesIndex) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: m{i}
      repeat: 2
      type: lamp
      tags: [pool, "p{i}"]
      visible: { bind: "pool.{i}.on", default: false }
      source: { data: "city{i}", item: "b{i}" }
      material: { texture: "file://tex{i}.png" }
      clip: { planes: [{ origin: [0, 0, 0], normal: [0, 0, 1], offset: "pool.{i}.cut" }] }
      label: "Marker {i}"
      nested: { list: ["a{i}", 4], key: "k{i}" }
      children:
        - node: tag{i}
          visible: pool.{i}.tag
        - node: sub{i}
          repeat: 1
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  const SceneNode c = scene_node_instance(r.scene.nodes[0], 7);
  EXPECT_TRUE(c.repeat.empty());
  EXPECT_EQ(c.id, "m7");
  EXPECT_EQ(c.tags, (std::vector<std::string>{"pool", "p7"}));
  EXPECT_EQ(c.visible_bind, "pool.7.on");
  EXPECT_FALSE(c.visible_default);
  EXPECT_EQ(c.source_data, "city7");
  EXPECT_EQ(c.source_item, "b7");
  EXPECT_EQ(c.material_texture, "file://tex7.png");
  ASSERT_EQ(c.clip.planes.size(), 1u);
  EXPECT_EQ(c.clip.planes[0].offset_bind, "pool.7.cut");
  EXPECT_EQ(c.props.str("label"), "Marker 7");
  const Value *nested = c.props.find("nested");
  ASSERT_NE(nested, nullptr);
  EXPECT_EQ(nested->str("key"), "k7");
  const Value *list = nested->find("list");
  ASSERT_NE(list, nullptr);
  ASSERT_EQ(list->items.size(), 2u);
  EXPECT_EQ(list->items[0].as_string(), "a7");
  ASSERT_EQ(c.children.size(), 2u);
  EXPECT_EQ(c.children[0].id, "tag7");
  EXPECT_EQ(c.children[0].visible_bind, "pool.7.tag");
  EXPECT_EQ(c.children[1].id, "sub{i}"); // its own repeat: numbers it
  EXPECT_EQ(c.children[1].repeat, "1");
  // The template itself is unchanged.
  EXPECT_EQ(r.scene.nodes[0].id, "m{i}");
  EXPECT_EQ(r.scene.nodes[0].repeat, "2");
}

// A copy's bound opacity follows its own key.
TEST(AriadneScene, RepeatInstanceBindsItsOwnOpacity) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: glow_{i}
      repeat: 3
      source: { box: 1 }
      material: { opacity: { bind: "x.{i}.alpha", default: 0.5 } }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  EXPECT_EQ(r.scene.nodes[0].opacity_bind, "x.{i}.alpha");
  const SceneNode c = scene_node_instance(r.scene.nodes[0], 2);
  EXPECT_EQ(c.opacity_bind, "x.2.alpha");
  EXPECT_TRUE(c.has_opacity);
  EXPECT_DOUBLE_EQ(c.opacity, 0.5);
}

// A copy's live texture names its own stream (or mirror) through {i}.
TEST(AriadneScene, RepeatInstanceNamesItsOwnStreamTexture) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: tile_{i}
      repeat: 3
      source: { plane: 1 }
      material: { texture: { stream: "fog.tile{i}" } }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  EXPECT_EQ(r.scene.nodes[0].material_texture_stream, "fog.tile{i}");
  EXPECT_EQ(scene_node_instance(r.scene.nodes[0], 2).material_texture_stream, "fog.tile2");
}

// A node's on_pick: is its own (not a custom type's prop), at any depth, and a copy's names it.
TEST(AriadneScene, OnPickParsedOntoNodeAndCopies) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: shelf
      on_pick: shelf_clicked
      children:
        - node: jar
          source: { box: 1 }
    - node: crate_{i}
      repeat: 3
      source: { box: 1 }
      on_pick: (state-set "selected" "crate_{i}")
)");
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    ADD_FAILURE() << w;
  ASSERT_EQ(r.scene.nodes.size(), 2u);
  EXPECT_EQ(r.scene.nodes[0].on_pick, "shelf_clicked");
  EXPECT_EQ(r.scene.nodes[0].props.find("on_pick"), nullptr);
  ASSERT_EQ(r.scene.nodes[0].children.size(), 1u);
  EXPECT_EQ(r.scene.nodes[0].children[0].on_pick, "");
  EXPECT_EQ(r.scene.nodes[1].on_pick, "(state-set \"selected\" \"crate_{i}\")");
  EXPECT_EQ(scene_node_instance(r.scene.nodes[1], 2).on_pick,
            "(state-set \"selected\" \"crate_2\")");
}

// A copy has no body and no world (both are built once from the declared nodes), and a nested
// repeat: cannot see the outer index: each is said, not silent.
TEST(AriadneScene, RepeatDropsBodiesAndWarnsNested) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  physics: {}
  nodes:
    - node: crate_{i}
      repeat: 2
      world: north
      source: { box: 1 }
      body: dynamic
      children:
        - node: lid
          source: { box: 0.5 }
          body: dynamic
        - node: row_{i}
          repeat: rows
    - node: floor
      source: { plane: 10 }
      body: static
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode &crate = r.scene.nodes[0];
  EXPECT_FALSE(crate.body.present);
  EXPECT_TRUE(crate.world.empty());
  EXPECT_TRUE(crate.visible_bind.empty()); // no world, so no world visibility either
  EXPECT_FALSE(crate.children[0].body.present);
  EXPECT_TRUE(r.scene.nodes[1].body.present); // a plain node keeps its body
  EXPECT_TRUE(has_warning(r, "body: and world: are not supported under the repeat: node"));
  EXPECT_TRUE(has_warning(r, "nested 'repeat'"));
}

TEST(AriadneScene, RepeatThatIsNotAScalarWarns) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: a
      repeat: [1, 2]
    - node: b
      repeat: 100000
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.scene.nodes[0].repeat.empty());
  EXPECT_TRUE(has_warning(r, "repeat: is a count, a state key or an expression"));
  EXPECT_TRUE(has_warning(r, "clamped to 4096"));
}

// §9 background: a solid colour or a top→bottom gradient (a view property the host applies).
TEST(AriadneScene, BackgroundSolidAndGradient) {
  SKIP_WITHOUT_YAML();
  LoadResult solid = fresh_load("meta: { min_libcvc: \"0.0.0\" }\nscene:\n  background: [0.2, 0.3, "
                                "0.4]\n  nodes:\n    - node: g\n      source: { plane: { size: 4 } "
                                "}\n");
  ASSERT_TRUE(solid.ok) << solid.error;
  ASSERT_TRUE(solid.scene.has_background);
  EXPECT_FALSE(solid.scene.background_gradient);
  EXPECT_FLOAT_EQ(solid.scene.background_top[0], 0.2f);
  EXPECT_FLOAT_EQ(solid.scene.background_bottom[2], 0.4f); // solid: top == bottom
  LoadResult grad =
      fresh_load("meta: { min_libcvc: \"0.0.0\" }\nscene:\n  background: { top: [0.1, 0.12, 0.16], "
                 "bottom: [0.0, 0.0, 0.02] }\n  nodes:\n    - node: g\n      source: { plane: { "
                 "size: 4 } }\n");
  ASSERT_TRUE(grad.ok) << grad.error;
  ASSERT_TRUE(grad.scene.has_background);
  EXPECT_TRUE(grad.scene.background_gradient);
  EXPECT_FLOAT_EQ(grad.scene.background_top[1], 0.12f);
  EXPECT_FLOAT_EQ(grad.scene.background_bottom[2], 0.02f);
}

// §9 chrome: strip the SceneGraph diagnostic grid/axis for a clean capture.
TEST(AriadneScene, ChromeToggle) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  chrome: false
  nodes:
    - node: g
      source: { plane: { size: 4 } }
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.scene.any());
  ASSERT_TRUE(r.scene.has_chrome);
  EXPECT_FALSE(r.scene.chrome_visible);
}

// The reusable-component pattern: a `units:` window template `include:`d at the top level (the
// `windows:` list) expands to that window — the mechanism a component library leans on (a document
// `import:`s a component file then `include:`s its window unit). Same-document here; cross-file
// import is covered by AriadneModularity.ImportUnitsOverHttp.
TEST(AriadneModularity, IncludeWindowUnitAtTopLevel) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
units:
  controls:
    window: Controls
    id: controls
    children:
      - slider_float: Gain
        bind: lighting.key_intensity
        lo: 0
        hi: 4
windows:
  - include: controls
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *win = find(r.root, Kind::Window);
  ASSERT_NE(win, nullptr);
  EXPECT_EQ(win->label, "Controls"); // the unit expanded into a real window
  const Widget *sl = find(r.root, Kind::SliderFloat);
  ASSERT_NE(sl, nullptr);
  EXPECT_EQ(sl->bind, "lighting.key_intensity"); // the component's binding survived the include
}

// A PARAMETRIZED component: `include: <unit>` with `args:` substitutes `{token}` into the unit's
// binds at load time — so one component drives a chosen node/viewer (e.g. a per-volume-node volren
// panel). This is the reuse unlock: the same unit, retargeted per include.
TEST(AriadneModularity, ParametrizedIncludeSubstitutesBind) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
units:
  volren_shadows:
    window: Shadows
    children:
      - checkbox: Enabled
        bind: graphics.root.children.{node}.volren.shadows.enabled
      - slider_int: Map
        bind: graphics.root.children.{node}.volren.shadows.resolution
        lo: 256
        hi: 4096
windows:
  - include: volren_shadows
    args: { node: bunny_volume }
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *cb = find(r.root, Kind::Checkbox);
  ASSERT_NE(cb, nullptr);
  EXPECT_EQ(cb->bind,
            "graphics.root.children.bunny_volume.volren.shadows.enabled"); // {node} filled
  const Widget *sl = find(r.root, Kind::SliderInt);
  ASSERT_NE(sl, nullptr);
  EXPECT_EQ(sl->bind, "graphics.root.children.bunny_volume.volren.shadows.resolution");
}

// A document nested 40 levels deep, each level a unit included with args (a feed's window, view,
// profile, card list, card, media grid, tile, ... and more), loads, and a terminal draws its
// innermost widget. Loading recurses once a level (drawing no longer does:
// ariadne_deep_nesting_test). It took about 100 KB of stack a level, and at Windows' default 1 MB
// main-thread stack about 15 levels overflowed it (0xC00000FD), so the hosts and these tests link
// with 8 MB there, as Linux has (CMake/CvcHostStack.cmake); it takes about 1 KB now, and a document
// nests at most kMaxNesting levels (§6.7: this one is 82).
TEST(AriadneLoader, ADocumentNested40DeepThroughIncludesLoadsAndDraws) {
  SKIP_WITHOUT_YAML();
  constexpr int kDepth = 40;
  std::string doc = "meta: { min_libcvc: \"0.0.0\" }\nunits:\n";
  for (int i = 0; i < kDepth; ++i) {
    doc += "  level" + std::to_string(i) + ":\n";
    doc += "    type: group\n";
    doc += "    children:\n";
    if (i + 1 < kDepth) {
      doc += "      - include: level" + std::to_string(i + 1) + "\n";
      doc += "        args: { name: \"" + std::to_string(i + 1) + "\" }\n";
    } else {
      doc += "      - text: \"deepest {name}\"\n";
    }
  }
  doc += "windows:\n";
  doc += "  - window: Deep\n";
  doc += "    children:\n";
  doc += "      - include: level0\n";
  doc += "        args: { name: \"0\" }\n";
  LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *w = find(r.root, Kind::Window, "Deep");
  ASSERT_NE(w, nullptr);
  int depth = 0;
  while (w && !w->children.empty()) {
    const Widget *next = nullptr;
    for (const Widget &c : w->children)
      if (c.kind == Kind::Group)
        next = &c;
    if (!next)
      break;
    w = next;
    ++depth;
  }
  EXPECT_EQ(depth, kDepth);
  ASSERT_NE(w, nullptr);
  ASSERT_FALSE(w->children.empty());
  EXPECT_EQ(w->children.back().label, "deepest " + std::to_string(kDepth - 1));

  if (!FtxuiBackend::available())
    return;
  cvc::app app;
  Runtime rt(app);
  FtxuiBackend b;
  rt.set_backend(&b);
  rt.set_root(std::move(r.root));
  const std::string screen = b.render_to_string(rt, 60, 0);
  EXPECT_NE(screen.find("deepest " + std::to_string(kDepth - 1)), std::string::npos) << screen;
}

// ---- §6.7 how deep a document nests ------------------------------------------------------------
//
// Each widget is a level, and so is each include: and load: entry: the unit's or the fragment's
// widgets go on a level below it. A document whose deepest widget is at kMaxNesting loads; one a
// level deeper fails, its error at the first widget past the limit.

// The 1-based number of the first line of `doc` that holds `needle` (0 when none does).
int line_of(const std::string &doc, const std::string &needle) {
  const std::size_t at = doc.find(needle);
  return at == std::string::npos
             ? 0
             : 1 + static_cast<int>(std::count(doc.begin(), doc.begin() + at, '\n'));
}

// `inner` inside `n` groups written out inline, in flow style (each a level).
std::string inline_groups(std::size_t n, const std::string &inner) {
  std::string s;
  for (std::size_t i = 0; i < n; ++i)
    s += "{type: group, children: [";
  s += inner;
  for (std::size_t i = 0; i < n; ++i)
    s += "]}";
  return s;
}

// Units u0..u<units>: each but the last a group around an include: of the next, the last a group
// around `groups` groups written inline around a text. The window's include: of u0 is level 1, so
// the text is at level 2 * units + 3 + groups.
std::string plain_nesting_doc(std::size_t units, std::size_t groups) {
  std::string doc = "meta: { min_libcvc: \"0.0.0\" }\nwindows:\n  - include: u0\nunits:\n";
  for (std::size_t i = 0; i < units; ++i)
    doc += "  u" + std::to_string(i) + ": {type: group, children: [{include: u" +
           std::to_string(i + 1) + "}]}\n";
  doc += "  u" + std::to_string(units) + ": {type: group, children: [" +
         inline_groups(groups, "{text: deepest}") + "]}\n";
  return doc;
}

TEST(AriadneLoader, NestingLimitCountsPlainChildren) {
  SKIP_WITHOUT_YAML();
  // 30 units, then 193 groups inline: the text at 2 * 30 + 3 + 193 = 256. (One document's widgets
  // alone cannot nest 256 deep: yaml-cpp parses at most about 500 levels of YAML, two a widget.)
  ASSERT_EQ(kMaxNesting, 256u);
  LoadResult r = fresh_load(plain_nesting_doc(30, 193));
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(find(r.root, Kind::Text, "deepest"), nullptr);

  // A group more: the text is at 257, refused where it is written in the unit.
  const std::string doc = plain_nesting_doc(30, 194);
  r = fresh_load(doc);
  ASSERT_FALSE(r.ok);
  EXPECT_TRUE(r.root.children.empty());
  EXPECT_NE(r.error.find("a widget nested deeper than 256 levels"), std::string::npos) << r.error;
  EXPECT_NE(r.error.find("with 31 include: and 0 load: on the way"), std::string::npos) << r.error;
  EXPECT_EQ(r.error.find("by way of"), std::string::npos) << r.error; // all in the one document
  const int line = line_of(doc, "  u30:");
  const std::string row = doc.substr(doc.find("  u30:"));
  const int column = 1 + static_cast<int>(row.find("{text: deepest}"));
  EXPECT_EQ(r.error_source, "");
  EXPECT_EQ(r.error_line, line);
  EXPECT_EQ(r.error_column, column);
  EXPECT_EQ(
      r.error.rfind("ari: line " + std::to_string(line) + ":" + std::to_string(column) + ": ", 0),
      0u)
      << r.error;
}

// AriadneDeepNesting's include chain: units level0..level<n-1>, each a group around an include: of
// the next, the last a group around a text, in a window: the text is at 2 * n + 2.
std::string include_nesting_doc(std::size_t n) {
  std::string doc = "meta: { min_libcvc: \"0.0.0\" }\nunits:\n";
  for (std::size_t i = 0; i < n; ++i) {
    doc += "  level" + std::to_string(i) + ":\n    type: group\n    children:\n";
    if (i + 1 < n)
      doc += "      - include: level" + std::to_string(i + 1) + "\n";
    else
      doc += "      - text: deepest\n";
  }
  return doc + "windows:\n  - window: Deep\n    children:\n      - include: level0\n";
}

TEST(AriadneLoader, NestingLimitCountsIncludes) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(include_nesting_doc(127)); // the text at 256
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(find(r.root, Kind::Text, "deepest"), nullptr);

  // 128 units: level127's group is at 257, refused at the unit's top in its template.
  const std::string doc = include_nesting_doc(128);
  r = fresh_load(doc);
  ASSERT_FALSE(r.ok);
  EXPECT_NE(r.error.find("a widget nested deeper than 256 levels"), std::string::npos) << r.error;
  EXPECT_NE(r.error.find("with 128 include: and 0 load: on the way"), std::string::npos) << r.error;
  EXPECT_EQ(r.error_line, line_of(doc, "  level127:") + 1); // its `type: group`
  EXPECT_EQ(r.error_column, 5);
}

// Fragments level0.ari (the document) .. level<loads>.ari in a directory of their own: each holds
// 15 groups written inline, around a load: of the next (the 16th level), and the last `last`
// groups around a text. So the text is at 16 * loads + last + 1.
struct LoadChain {
  std::filesystem::path dir;
  LoadChain(int loads, int last) {
    dir = std::filesystem::temp_directory_path() /
          ("ari_nesting_loads_" +
           std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    for (int i = 0; i <= loads; ++i) {
      std::ofstream out(dir / ("level" + std::to_string(i) + ".ari"));
      out << "meta: { min_libcvc: \"0.0.0\" }\nchildren:\n  - ";
      out << (i < loads ? inline_groups(15, "{load: level" + std::to_string(i + 1) + ".ari}")
                        : inline_groups(last, "{text: deepest}"))
          << "\n";
    }
  }
  ~LoadChain() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }
  std::string document() const { return (dir / "level0.ari").string(); }
};

TEST(AriadneLoader, NestingLimitCountsLoads) {
  SKIP_WITHOUT_YAML();
  {
    const LoadChain chain(15, 15); // the text at 16 * 15 + 15 + 1 = 256
    const LoadResult r = fresh_load_file(chain.document());
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_NE(find(r.root, Kind::Text, "deepest"), nullptr);
  }
  const LoadChain chain(15, 16); // at 257
  const LoadResult r = fresh_load_file(chain.document());
  ASSERT_FALSE(r.ok);
  EXPECT_NE(r.error.find("a widget nested deeper than 256 levels"), std::string::npos) << r.error;
  EXPECT_NE(r.error.find("with 0 include: and 15 load: on the way, by way of "), std::string::npos)
      << r.error;
  // Each load: goes into another file, so each is named, where it is written.
  for (int i = 0; i < 15; ++i)
    EXPECT_NE(r.error.find("level" + std::to_string(i) + ".ari:3:" + std::to_string(5 + 25 * 15) +
                           " load: level" + std::to_string(i + 1) + ".ari"),
              std::string::npos)
        << r.error;
  // The text, in the last fragment.
  EXPECT_EQ(std::filesystem::path(r.error_source).filename().string(), "level15.ari");
  EXPECT_EQ(r.error_line, 3);
  EXPECT_EQ(r.error_column, 5 + 25 * 16);
}

// A scene of a use: of p0, prototypes p0..p<n-1> each a node whose child is a use: of the next, the
// last a node around `inline_nodes` nodes written inline, around a node named deepest: each use:
// and each node a level, so deepest is at 2n + inline_nodes + 1.
std::string scene_nesting_doc(std::size_t n, std::size_t inline_nodes) {
  std::string doc = "meta: { min_libcvc: \"0.0.0\" }\nprototypes:\n";
  for (std::size_t i = 0; i + 1 < n; ++i)
    doc += "  p" + std::to_string(i) + ": {node: n" + std::to_string(i) + ", children: [{use: p" +
           std::to_string(i + 1) + "}]}\n";
  std::string inner = "{node: deepest}";
  for (std::size_t i = inline_nodes; i > 0; --i)
    inner = "{node: c" + std::to_string(i - 1) + ", children: [" + inner + "]}";
  doc += "  p" + std::to_string(n - 1) + ": {node: last, children: [" + inner + "]}\n";
  return doc + "scene:\n  nodes: [{use: p0}]\n";
}

TEST(AriadneLoader, NestingLimitCountsSceneNodesAndUses) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(scene_nesting_doc(100, 55)); // deepest at 2 * 100 + 55 + 1 = 256
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(find_scene_node(r.scene.nodes, "deepest"), nullptr);

  // A node more: deepest is at 257, refused where it is written, in the last prototype.
  const std::string doc = scene_nesting_doc(100, 56);
  r = fresh_load(doc);
  ASSERT_FALSE(r.ok);
  EXPECT_TRUE(r.scene.nodes.empty());
  EXPECT_NE(r.error.find("a scene node nested deeper than 256 levels"), std::string::npos)
      << r.error;
  EXPECT_NE(r.error.find("each scene node and use: a level"), std::string::npos) << r.error;
  EXPECT_NE(r.error.find("with 100 use: on the way"), std::string::npos) << r.error;
  const int line = line_of(doc, "  p99:");
  const std::string row = doc.substr(doc.find("  p99:"));
  EXPECT_EQ(r.error_source, "");
  EXPECT_EQ(r.error_line, line);
  EXPECT_EQ(r.error_column, 1 + static_cast<int>(row.find("{node: deepest}")));
}

// A scenes: entry's tree counts the same.
TEST(AriadneLoader, NestingLimitCountsEveryScene) {
  SKIP_WITHOUT_YAML();
  std::string doc = scene_nesting_doc(120, 16); // deepest at 257
  doc.replace(doc.find("scene:\n  nodes:"), 15, "scenes:\n  - scene: deep\n    nodes:");
  const LoadResult r = fresh_load(doc);
  ASSERT_FALSE(r.ok);
  EXPECT_TRUE(r.scenes.empty());
  EXPECT_NE(r.error.find("a scene node nested deeper than 256 levels"), std::string::npos)
      << r.error;
  EXPECT_EQ(r.error_line, line_of(doc, "  p119:"));
}

TEST(AriadneScene, ScalarScaleIsUniform) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: s
      source: { file: s.obj }
      transform: { scale: 3 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  const SceneNode &n = r.scene.nodes[0];
  ASSERT_TRUE(n.has_transform);
  EXPECT_FLOAT_EQ(n.scale[0], 3.0f);
  EXPECT_FLOAT_EQ(n.scale[1], 3.0f);
  EXPECT_FLOAT_EQ(n.scale[2], 3.0f);
  EXPECT_EQ(n.type, "geometry"); // default type
}

TEST(AriadneScene, VisibleLiteralVsBind) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: hidden
      source: { file: a.obj }
      visible: false
    - node: bound
      source: { file: b.obj }
      visible: demo.show_mesh
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 2u);
  const SceneNode *hidden = find_scene_node(r.scene.nodes, "hidden");
  ASSERT_NE(hidden, nullptr);
  EXPECT_FALSE(hidden->visible_default);
  EXPECT_TRUE(hidden->visible_bind.empty());
  const SceneNode *bound = find_scene_node(r.scene.nodes, "bound");
  ASSERT_NE(bound, nullptr);
  EXPECT_EQ(bound->visible_bind, "demo.show_mesh");
}

TEST(AriadneScene, VisibleMapFormBindAndDefault) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: hiddenbound
      source: { file: a.obj }
      visible: { bind: demo.show, default: false }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  const SceneNode &n = r.scene.nodes[0];
  EXPECT_EQ(n.visible_bind, "demo.show"); // bound...
  EXPECT_FALSE(n.visible_default);        // ...AND starts hidden (map form)
}

TEST(AriadneScene, GroupNestsChildren) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: convoy
      type: group
      children:
        - node: truck1
          source: { file: truck.obj }
        - node: truck2
          source: { file: truck.obj }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  const SceneNode &g = r.scene.nodes[0];
  EXPECT_EQ(g.type, "group");
  ASSERT_EQ(g.children.size(), 2u);
  EXPECT_EQ(g.children[0].id, "truck1");
  EXPECT_NE(find_scene_node(r.scene.nodes, "truck2"), nullptr);
}

TEST(AriadneScene, NestedChildCarriesLocalTransform) {
  SKIP_WITHOUT_YAML();
  // A child under a transformed parent keeps its OWN transform; the realizer nests
  // the child under the parent so this becomes a LOCAL transform (world = parent ∘
  // child). Here we assert the parse carries both independently.
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: convoy
      type: group
      transform: { position: [100, 0, 0] }
      children:
        - node: truck
          source: { file: truck.obj }
          transform: { position: [5, 0, 0] }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  const SceneNode &convoy = r.scene.nodes[0];
  ASSERT_TRUE(convoy.has_transform);
  EXPECT_FLOAT_EQ(convoy.position[0], 100.0f);
  ASSERT_EQ(convoy.children.size(), 1u);
  const SceneNode &truck = convoy.children[0];
  ASSERT_TRUE(truck.has_transform);
  EXPECT_FLOAT_EQ(truck.position[0], 5.0f); // local to the convoy, not 105
}

TEST(AriadneScene, LightsAndShadows) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: g
      source: { file: g.obj }
  lights:
    - light: key
      kind: spot
      pos: [10, 20, 30]
      target: [1, 2, 3]
      cone: 30
      intensity: 1.5
    - light: soft
      rig: three_point
  shadows: { enabled: true }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.lights.size(), 2u);
  const SceneLight &key = r.scene.lights[0];
  EXPECT_EQ(key.id, "key");
  EXPECT_EQ(key.kind, "spot");
  EXPECT_FLOAT_EQ(key.pos[1], 20.0f);
  // Non-default target so a dropped/mistyped `target` key can't hide (the realizer
  // feeds these into LightNode::setTarget for spot/fill).
  EXPECT_FLOAT_EQ(key.target[0], 1.0f);
  EXPECT_FLOAT_EQ(key.target[1], 2.0f);
  EXPECT_FLOAT_EQ(key.target[2], 3.0f);
  EXPECT_FLOAT_EQ(key.cone, 30.0f);
  EXPECT_FLOAT_EQ(key.intensity, 1.5f);
  EXPECT_EQ(r.scene.lights[1].rig, "three_point");
  EXPECT_TRUE(r.scene.has_shadows);
  EXPECT_TRUE(r.scene.shadows_enabled);
}

TEST(AriadneScene, LightColorAzimuthElevation) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  lights:
    - light: sun
      kind: directional
      azimuth: 135
      elevation: 60
      color: [1.0, 0.9, 0.7]
      intensity: 0.8
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.lights.size(), 1u);
  const SceneLight &l = r.scene.lights[0];
  EXPECT_EQ(l.kind, "directional");
  EXPECT_FLOAT_EQ(l.azimuth, 135.0f);
  EXPECT_FLOAT_EQ(l.elevation, 60.0f);
  EXPECT_FLOAT_EQ(l.color[0], 1.0f);
  EXPECT_FLOAT_EQ(l.color[1], 0.9f);
  EXPECT_FLOAT_EQ(l.color[2], 0.7f);
  EXPECT_FLOAT_EQ(l.intensity, 0.8f);
}

TEST(AriadneScene, LightColorDefaultsWhite) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  lights: [ { light: fill, kind: fill, cone: 20 } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.lights.size(), 1u);
  const SceneLight &l = r.scene.lights[0];
  EXPECT_FLOAT_EQ(l.color[0], 1.0f); // default white
  EXPECT_FLOAT_EQ(l.color[1], 1.0f);
  EXPECT_FLOAT_EQ(l.color[2], 1.0f);
  EXPECT_FLOAT_EQ(l.elevation, 45.0f); // LightNode's own directional default
}

TEST(AriadneScene, VolumeNodeParses) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: vol
      type: volume
      source: { file: head.rawiv }
      transform: { scale: 2 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  const SceneNode &n = r.scene.nodes[0];
  EXPECT_EQ(n.type, "volume");
  EXPECT_EQ(n.source_file, "head.rawiv");
  ASSERT_TRUE(n.has_transform);
  EXPECT_FLOAT_EQ(n.scale[0], 2.0f);
  // An unstyled node must report has_material==false: the realizer applies
  // setAmbient/setDiffuse only then, so an unstyled volume keeps VolumeNode's tuned
  // transfer-function defaults. Pin the default so a parse regression can't silently
  // style every node.
  EXPECT_FALSE(n.has_material);
}

TEST(AriadneScene, VolRenNodeParses) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: vr
      type: volren
      source: { file: head.rawiv }
      volren:
        ambient: 0.3
        distance_field: true
        steps: 256
        backend: cpu
        isosurfaces:
          - { value: 0.5, opacity: 0.9, color: [0.9, 0.2, 0.1], shininess: 40 }
        transfer_function:
          window: [0.0, 1.0]
          points:
            - { value: 0.0, color: [0, 0, 0, 0] }
            - { value: 1.0, color: [1, 1, 1, 1] }
        lights:
          - { color: [1, 1, 1], direction: [0, 0, 1] }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  const SceneNode &n = r.scene.nodes[0];
  EXPECT_EQ(n.type, "volren");
  ASSERT_TRUE(n.has_volren);
  EXPECT_FLOAT_EQ(n.volren.ambient, 0.3f);
  EXPECT_TRUE(n.volren.distance_field);
  EXPECT_EQ(n.volren.steps, 256);
  ASSERT_EQ(n.volren.isosurfaces.size(), 1u);
  EXPECT_DOUBLE_EQ(n.volren.isosurfaces[0].value, 0.5); // value domain is double
  EXPECT_FLOAT_EQ(n.volren.isosurfaces[0].opacity, 0.9f);
  EXPECT_FLOAT_EQ(n.volren.isosurfaces[0].shininess, 40.0f);
  ASSERT_EQ(n.volren.tf.points.size(), 2u);
  EXPECT_TRUE(n.volren.tf.has_window);
  EXPECT_FALSE(n.volren.tf.auto_domain); // an explicit window fixes the domain
  EXPECT_DOUBLE_EQ(n.volren.tf.window_max, 1.0);
  EXPECT_FLOAT_EQ(n.volren.tf.points[1].color[3], 1.0f); // alpha
  ASSERT_EQ(n.volren.lights.size(), 1u);
  EXPECT_FLOAT_EQ(n.volren.lights[0].direction[2], 1.0f);
  EXPECT_FALSE(n.volren.shadows); // the raycaster's own shadows are off unless asked for
}

// volren: { shadows }: the raycaster's own volumetric shadows, as a flag or a map with a strength.
TEST(AriadneScene, VolRenShadowsParse) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - { node: a, type: volren, source: { file: head.rawiv }, volren: { shadows: true } }
    - { node: b, type: volren, source: { file: head.rawiv }, volren: { shadows: { strength: 0.6 } } }
    - { node: c, type: volren, source: { file: head.rawiv }, volren: { shadows: { enabled: false } } }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 3u);
  EXPECT_TRUE(r.scene.nodes[0].volren.shadows);
  EXPECT_LT(r.scene.nodes[0].volren.shadow_strength, 0.0f); // the raycaster's default
  EXPECT_TRUE(r.scene.nodes[1].volren.shadows);             // a map means on, unless it says
  EXPECT_FLOAT_EQ(r.scene.nodes[1].volren.shadow_strength, 0.6f);
  EXPECT_FALSE(r.scene.nodes[2].volren.shadows);
}

TEST(AriadneScene, VolSliceNodeParses) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: vs
      type: volslice
      source: { file: head.rawiv }
      volslice:
        quality: 0.75
        near_plane: 0.1
        filter: nearest
        opacity_correction: true
        transfer_function:
          points:
            - { value: 0.0, color: [1, 0, 0, 0] }
            - { value: 1.0, color: [1, 0, 0, 0.8] }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  const SceneNode &n = r.scene.nodes[0];
  EXPECT_EQ(n.type, "volslice");
  ASSERT_TRUE(n.has_volslice);
  EXPECT_FLOAT_EQ(n.volslice.quality, 0.75f);
  EXPECT_FLOAT_EQ(n.volslice.near_plane, 0.1f);
  EXPECT_TRUE(n.volslice.nearest_filter);
  EXPECT_TRUE(n.volslice.opacity_correction);
  ASSERT_EQ(n.volslice.tf.points.size(), 2u);
  EXPECT_TRUE(n.volslice.tf.auto_domain); // no window given
  EXPECT_FLOAT_EQ(n.volslice.tf.points[1].color[3], 0.8f);
}

TEST(AriadneScene, WidgetsAndSceneCoexist) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: mesh
      source: { file: m.obj }
windows:
  - window: Controls
    children:
      - checkbox: Show
        bind: demo.show_mesh
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.scene.nodes.size(), 1u);
  const Widget *cb = find(r.root, Kind::Checkbox);
  ASSERT_NE(cb, nullptr);
  EXPECT_EQ(cb->bind, "demo.show_mesh");
}

// ---------------------------------------------------------------------------
// Extensibility — custom scene-node props bag + custom top-level blocks.
// ---------------------------------------------------------------------------

TEST(AriadneScene, CustomNodeTypeCapturesProps) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: swarm1
      type: swarm
      count: 128
      color: [0.2, 0.4, 0.9]
      behavior: { mode: flock, speed: 2.5 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  const SceneNode &n = r.scene.nodes[0];
  EXPECT_EQ(n.type, "swarm");
  // Unknown keys land in props (a Map); known keys (node/type/...) do NOT.
  ASSERT_TRUE(n.props.is_map());
  EXPECT_DOUBLE_EQ(n.props.num("count", 0), 128.0);
  EXPECT_EQ(n.props.find("type"), nullptr); // a known key is not duplicated
  EXPECT_EQ(n.props.find("node"), nullptr);
  const Value *behavior = n.props.find("behavior"); // nested map
  ASSERT_NE(behavior, nullptr);
  EXPECT_EQ(behavior->str("mode"), "flock");
  EXPECT_DOUBLE_EQ(behavior->num("speed", 0), 2.5);
  const Value *color = n.props.find("color"); // a sequence
  ASSERT_NE(color, nullptr);
  ASSERT_TRUE(color->is_seq());
  ASSERT_EQ(color->items.size(), 3u);
  EXPECT_DOUBLE_EQ(color->items[1].as_double(), 0.4);
}

// A node's `keys:` prop moves its type's scene-wide live keys under a root of its own, so two
// forests (say) keep two panels; without it they stay where the type always put them.
TEST(AriadneScene, NodeKeysPropRootsATypesLiveKeys) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: south
      type: forest_trees
    - node: north
      type: forest_trees
      keys: north_forest
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 2u);
  const SceneNode &south = r.scene.nodes[0], &north = r.scene.nodes[1];
  EXPECT_EQ(node_key(south, "forest.seed"), "forest.seed");
  EXPECT_EQ(node_key(north, "forest.seed"), "north_forest.seed");
  EXPECT_EQ(node_key(north, "world.stats.props"), "north_forest.stats.props"); // only the root
  EXPECT_EQ(node_key(north, "seed"), "seed");                                  // no root to move
}

TEST(AriadneScene, PropsAccessorsMatchBuiltinSemantics) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: g
      type: gadget
      good: 2.5
      bad: 10px
      caption: ""
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  const Value &p = r.scene.nodes[0].props;
  EXPECT_DOUBLE_EQ(p.num("good", -1.0), 2.5);
  EXPECT_DOUBLE_EQ(p.num("bad", -1.0),
                   -1.0); // "10px" is not a whole number -> default (strict, like num())
  EXPECT_DOUBLE_EQ(p.num("missing", 7.0), 7.0); // absent -> default
  EXPECT_EQ(p.str("caption", "fallback"), "");  // an explicit "" overrides the default (like str())
  EXPECT_EQ(p.str("missing", "fallback"), "fallback"); // absent -> default
}

TEST(AriadneScene, BuiltinNodeHasEmptyProps) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
scene:
  nodes: [ { node: m, type: geometry, source: { file: m.obj } } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  EXPECT_TRUE(r.scene.nodes[0].props.empty()); // all keys consumed by the built-in
}

TEST(AriadneLoader, CustomTopLevelBlockRegistered) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  // Capture-free parser (the registry is process-global and outlives this test).
  register_ari_block(app, "mood", [](const Value &content, LoadResult &out) {
    out.extras.emplace_back("mood", content);
    out.warnings.push_back("mood applied: " + content.str("name"));
  });
  EXPECT_TRUE(has_ari_block(app, "mood"));
  LoadResult r = load_string(app, R"(
meta: { min_libcvc: "0.0.0" }
mood:
  name: midnight
  accent: [0.1, 0.2, 0.3]
windows: [ { window: W, children: [ { text: "x" } ] } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.extras.size(), 1u);
  EXPECT_EQ(r.extras[0].first, "mood");
  EXPECT_EQ(r.extras[0].second.str("name"), "midnight");
  const Value *accent = r.extras[0].second.find("accent");
  ASSERT_NE(accent, nullptr);
  EXPECT_TRUE(accent->is_seq());
  bool warned = false;
  for (const std::string &w : r.warnings)
    if (w.find("mood applied: midnight") != std::string::npos)
      warned = true;
  EXPECT_TRUE(warned);
  EXPECT_NE(find(r.root, Kind::Window), nullptr); // the built-in windows block still parsed
}

TEST(AriadneLoader, RegisterBuiltinBlockIsIgnored) {
  cvc::app app;
  register_ari_block(app, "scene", [](const Value &, LoadResult &) {}); // built-in: ignored
  EXPECT_FALSE(has_ari_block(app, "scene"));
}

// ---------------------------------------------------------------------------
// The `customs:` gate — declare custom types the doc uses; fail fast on a
// missing REQUIRED one, warn on a missing non-required one (default).
// ---------------------------------------------------------------------------

TEST(AriadneCustoms, MissingRequiredWidgetFailsLoad) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
customs:
  - widget: definitely_unregistered_xyz
    required: true
windows: [ { window: W, children: [] } ]
)");
  EXPECT_FALSE(r.ok); // fail fast
  EXPECT_NE(r.error.find("requires custom widget"), std::string::npos);
  EXPECT_TRUE(r.root.children.empty()); // no tree built on a hard custom failure
}

TEST(AriadneCustoms, MissingNonRequiredWidgetWarns) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
customs:
  - widget: some_optional_widget
windows: [ { window: W, children: [] } ]
)");
  ASSERT_TRUE(r.ok) << r.error; // non-required missing -> loads
  EXPECT_TRUE(has_warning(r, "optional custom widget"));
  ASSERT_EQ(r.customs.size(), 1u);
  EXPECT_EQ(r.customs[0].name, "some_optional_widget");
  EXPECT_FALSE(r.customs[0].required); // default is NOT required
}

TEST(AriadneCustoms, RegisteredWidgetSatisfiesRequirement) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  register_widget_type(app, "customs_ok_widget", [](const Widget &, const WidgetEmitContext &) {});
  LoadResult r = load_string(app, R"(
meta: { min_libcvc: "0.0.0" }
customs:
  - widget: customs_ok_widget
    required: true
windows: [ { window: W, children: [] } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_FALSE(has_warning(r, "custom widget")); // registered -> neither error nor warning
}

TEST(AriadneCustoms, NodeCustomIsDeferredNotCheckedAtLoad) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
customs:
  - node: unregistered_node_type
    required: true
)");
  // Node types register on the cvcGL side, so the loader records the requirement but
  // does NOT check it — cvc::gl::ariadne::verify_scene_customs does, before realize.
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.customs.size(), 1u);
  EXPECT_EQ(r.customs[0].kind, CustomRequirement::Kind::Node);
  EXPECT_TRUE(r.customs[0].required);
}

TEST(AriadneCustoms, MissingRequiredBlockFailsLoad) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
customs:
  - block: definitely_unregistered_block_xyz
    required: true
windows: [ { window: W, children: [] } ]
)");
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("requires custom block"), std::string::npos);
}

TEST(AriadneCustoms, RegisteredBlockSatisfiesRequirement) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  register_ari_block(app, "customs_ok_block", [](const Value &, LoadResult &) {});
  LoadResult r = load_string(app, R"(
meta: { min_libcvc: "0.0.0" }
customs:
  - block: customs_ok_block
    required: true
windows: [ { window: W, children: [] } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
}

TEST(AriadneCustoms, RequiredHonorsCanonicalYamlBooleanSpelling) {
  SKIP_WITHOUT_YAML();
  // `required: True` (capital) is a valid YAML boolean — it MUST still fail fast, not
  // silently downgrade to a warning (the safety-gate case-sensitivity fix).
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
customs:
  - widget: definitely_unregistered_qq
    required: True
)");
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("requires custom widget"), std::string::npos);
}

TEST(AriadneCustoms, MalformedCustomsBlockWarnsNotSilent) {
  SKIP_WITHOUT_YAML();
  // A customs: written as a MAP (dropped the sequence dash) must not be silently
  // dropped — it warns, so a botched required: declaration is visible.
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
customs:
  widget: labeled
  required: true
)");
  ASSERT_TRUE(r.ok) << r.error; // ignored, not fatal — but warned
  EXPECT_TRUE(has_warning(r, "not a sequence"));
  EXPECT_TRUE(r.customs.empty());
}

TEST(AriadneCustoms, MultipleKindKeysIgnoredWithWarning) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
customs:
  - widget: a
    node: b
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "more than one"));
  EXPECT_TRUE(r.customs.empty()); // the ambiguous entry is dropped
}

TEST(AriadneInit, BlockCapturedNotRun) {
  SKIP_WITHOUT_YAML();
  // The loader only CAPTURES the init: script verbatim (it has no app, never runs it).
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
init: |
  (state-set "demo.agents" "128")
windows: [ { window: W, children: [] } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(r.init_script.find("state-set"), std::string::npos);
}

// state: (§5.3): flattened to (path, text) in document order, every value as it is spelled.
TEST(AriadneState, BlockFlattenedInOrder) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
state:
  run:
    world: data
    crop: 600
    ratio: 1.50
    deep: { er: x }
  view.camera: follow
  /app.theme: dark
  pos: [1, 2.5, -3]
  none: []
  empty:
  quoted: "a: b"
  flag: yes
)");
  ASSERT_TRUE(r.ok) << r.error;
  const StateSeeds want = {{"run.world", "data"},
                           {"run.crop", "600"},
                           {"run.ratio", "1.50"},
                           {"run.deep.er", "x"},
                           {"view.camera", "follow"},
                           {"/app.theme", "dark"},
                           {"pos", "1,2.5,-3"},
                           {"none", ""},
                           {"empty", ""},
                           {"quoted", "a: b"},
                           {"flag", "yes"}};
  EXPECT_EQ(r.state_seeds, want);
  for (const std::string &w : r.warnings)
    EXPECT_EQ(w.find("state:"), std::string::npos) << w;
}

TEST(AriadneState, BadEntriesWarnAndAreLeftOut) {
  SKIP_WITHOUT_YAML();
  LoadResult list = fresh_load("meta: { min_libcvc: \"0.0.0\" }\nstate: [a, b]\n");
  ASSERT_TRUE(list.ok) << list.error;
  EXPECT_TRUE(list.state_seeds.empty());
  EXPECT_TRUE(has_warning(list, "state: is a map of state keys to their values"));
  LoadResult none = fresh_load("meta: { min_libcvc: \"0.0.0\" }\nstate:\n");
  ASSERT_TRUE(none.ok) << none.error;
  EXPECT_TRUE(none.state_seeds.empty());
  EXPECT_FALSE(has_warning(none, "state:")); // an empty block seeds nothing, and is no mistake
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
state:
  run:
    /abs: 1
    ok: 2
  a..b: 3
  trailing.: 4
  mixed: [1, { b: 2 }]
  twice: { a: 1 }
  twice.a: 2
)");
  ASSERT_TRUE(r.ok) << r.error;
  const StateSeeds want = {{"run.ok", "2"}, {"twice.a", "1"}, {"twice.a", "2"}};
  EXPECT_EQ(r.state_seeds, want);
  EXPECT_TRUE(has_warning(r, "state: 'run./abs' is not a state path"));
  EXPECT_TRUE(has_warning(r, "state: 'a..b' is not a state path"));
  EXPECT_TRUE(has_warning(r, "state: 'trailing.' is not a state path"));
  EXPECT_TRUE(has_warning(r, "state: 'mixed': a list's items are scalars"));
  EXPECT_TRUE(has_warning(r, "state: 'twice.a' is given twice — the later value is used"));
}

// tests: (`ari test`): name -> program, captured in document order and never run by the loader.
TEST(AriadneTests, BlockCapturedInOrder) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
root: [ { text: hi } ]
tests:
  zeta: (assert true)
  alpha: |
    (assert (= 1 1))
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.tests.size(), 2u);
  EXPECT_EQ(r.tests[0].name, "zeta");
  EXPECT_EQ(r.tests[0].program, "(assert true)");
  EXPECT_FALSE(r.tests[0].max_steps); // the run's cap
  EXPECT_EQ(r.tests[1].name, "alpha");
  EXPECT_NE(r.tests[1].program.find("(assert (= 1 1))"), std::string::npos);
  for (const std::string &w : r.warnings)
    EXPECT_EQ(w.find("tests:"), std::string::npos) << w;
}

TEST(AriadneTests, BadShapesWarn) {
  SKIP_WITHOUT_YAML();
  LoadResult seq = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
tests: [ (assert true) ]
)");
  ASSERT_TRUE(seq.ok) << seq.error;
  EXPECT_TRUE(seq.tests.empty());
  EXPECT_TRUE(has_warning(seq, "tests: must be a MAP"));
  LoadResult empty = fresh_load("meta: { min_libcvc: \"0.0.0\" }\ntests:\n");
  ASSERT_TRUE(empty.ok) << empty.error;
  EXPECT_TRUE(empty.tests.empty());
  EXPECT_FALSE(has_warning(empty, "tests:")); // an empty block is no tests, not a mistake
  LoadResult entry = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
tests:
  good: (assert true)
  nested: { not: a program }
  empty: ""
)");
  ASSERT_TRUE(entry.ok) << entry.error;
  ASSERT_EQ(entry.tests.size(), 1u);
  EXPECT_EQ(entry.tests[0].name, "good");
  EXPECT_TRUE(has_warning(entry, "tests: 'nested': 'not' is not one of run, max_steps"));
  EXPECT_TRUE(has_warning(entry, "tests: 'nested' must be a non-empty state_exec program"));
  EXPECT_TRUE(has_warning(entry, "tests: 'empty' must be a non-empty state_exec program"));
}

// A test may be a map: its program in run:, and max_steps:, the step cap it runs under in place of
// the run's (0: none). A bad cap warns and leaves the run's.
TEST(AriadneTests, AMapGivesItsOwnStepCap) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
tests:
  plain: (assert true)
  heavy:
    max_steps: 50000
    run: |
      (assert (= 1 1))
  free: { run: (assert true), max_steps: 0 }
  capless: { run: (assert true) }
  bad_cap: { run: (assert true), max_steps: lots }
  negative: { run: (assert true), max_steps: -5 }
  no_run: { max_steps: 10 }
  typo: { run: (assert true), max_step: 10 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.tests.size(), 7u); // all but no_run; typo runs, under the run's cap
  EXPECT_EQ(r.tests[0].name, "plain");
  EXPECT_FALSE(r.tests[0].max_steps);
  EXPECT_EQ(r.tests[1].name, "heavy");
  EXPECT_EQ(r.tests[1].program, "(assert (= 1 1))\n");
  ASSERT_TRUE(r.tests[1].max_steps);
  EXPECT_EQ(*r.tests[1].max_steps, 50000u);
  EXPECT_EQ(r.tests[2].name, "free");
  ASSERT_TRUE(r.tests[2].max_steps);
  EXPECT_EQ(*r.tests[2].max_steps, 0u);
  EXPECT_EQ(r.tests[3].name, "capless");
  EXPECT_FALSE(r.tests[3].max_steps);
  EXPECT_EQ(r.tests[4].name, "bad_cap");
  EXPECT_FALSE(r.tests[4].max_steps) << "the run's cap";
  EXPECT_TRUE(has_warning(r, "tests: 'bad_cap': max_steps: is a whole number of steps, 0 for no "
                             "cap, not 'lots'"));
  EXPECT_EQ(r.tests[5].name, "negative");
  EXPECT_FALSE(r.tests[5].max_steps);
  EXPECT_TRUE(has_warning(r, "tests: 'negative': max_steps: is a whole number of steps"));
  EXPECT_TRUE(has_warning(r, "tests: 'no_run' must be a non-empty state_exec program, or a map "
                             "whose run: is one"));
  EXPECT_TRUE(has_warning(r, "tests: 'typo': 'max_step' is not one of run, max_steps"));
  EXPECT_EQ(r.tests[6].name, "typo");
  EXPECT_FALSE(r.tests[6].max_steps);
  for (const TestSpec &t : r.tests)
    EXPECT_NE(t.name, "no_run");
}

TEST(AriadneInit, NonScalarInitWarns) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
init: [ not, a, script ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.init_script.empty());
  EXPECT_TRUE(has_warning(r, "init: must be a scalar"));
}

// §7.1 resident handlers: on_tick / on_key are captured verbatim as document-level scalar scripts,
// exactly like init: (the host wires on_tick via Runtime::set_tick_program).
TEST(AriadneInit, CapturesOnTickAndOnKeyScripts) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
on_tick: |
  (state-set "demo.frame" "1")
on_key: |
  (state-set "demo.key" "1")
on_pointer: |
  (state-set "demo.ptr" "1")
on_signal: |
  (state-set "demo.sig" (get-attr event "signal"))
windows: [ { window: W, children: [] } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(r.on_tick_script.find("demo.frame"), std::string::npos);
  EXPECT_NE(r.on_key_script.find("demo.key"), std::string::npos);
  EXPECT_NE(r.on_pointer_script.find("demo.ptr"), std::string::npos);
  EXPECT_NE(r.on_signal_script.find("demo.sig"), std::string::npos);
}

// on_signal: must be a scalar script, like the other document-level handlers.
TEST(AriadneInit, OnSignalMustBeAScript) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
on_signal: { SIGINT: quit }
windows: [ { window: W, children: [] } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.on_signal_script.empty());
  EXPECT_TRUE(has_warning(r, "on_signal: must be a scalar"));
}

// §4.6 widget-level on_click is captured onto the Widget (any kind), read by the walk.
TEST(AriadneInit, CapturesWidgetOnClick) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - text: Clickable
        on_click: '(state-set "hit" "1")'
)");
  ASSERT_TRUE(r.ok) << r.error;
  // Find the text widget in the tree and confirm its on_click was captured.
  bool found = false;
  std::function<void(const Widget &)> walk = [&](const Widget &w) {
    if (w.on_click.find("hit") != std::string::npos)
      found = true;
    for (const Widget &c : w.children)
      walk(c);
  };
  walk(r.root);
  EXPECT_TRUE(found);
}

// §4.6 widget-level on_hover / on_drag are captured onto the Widget (any kind), like on_click.
TEST(AriadneInit, CapturesWidgetOnHoverAndOnDrag) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - text: Interactive
        on_hover: '(state-set "hovered" "1")'
        on_drag: 'drag_event'
)");
  ASSERT_TRUE(r.ok) << r.error;
  bool hover = false, drag = false;
  std::function<void(const Widget &)> walk = [&](const Widget &w) {
    if (w.on_hover.find("hovered") != std::string::npos)
      hover = true;
    if (w.on_drag == "drag_event")
      drag = true;
    for (const Widget &c : w.children)
      walk(c);
  };
  walk(r.root);
  EXPECT_TRUE(hover);
  EXPECT_TRUE(drag);
}

// §4.6 on_drag_start / on_drag_end are captured onto the Widget like the other on_* handlers.
TEST(AriadneInit, CapturesWidgetOnDragStartEnd) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - text: Draggable
        on_drag_start: 'grab'
        on_drag_end: '(state-set "dropped" "1")'
)");
  ASSERT_TRUE(r.ok) << r.error;
  bool start = false, end = false;
  std::function<void(const Widget &)> walk = [&](const Widget &w) {
    if (w.on_drag_start == "grab")
      start = true;
    if (w.on_drag_end.find("dropped") != std::string::npos)
      end = true;
    for (const Widget &c : w.children)
      walk(c);
  };
  walk(r.root);
  EXPECT_TRUE(start);
  EXPECT_TRUE(end);
}

TEST(AriadneInit, NonScalarOnTickWarns) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
on_tick: [ not, a, script ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.on_tick_script.empty());
  EXPECT_TRUE(has_warning(r, "on_tick: must be a scalar"));
}

// ---- §4 read-lane: visible_when parsing ------------------------------------

TEST(AriadneReactive, VisibleWhenParsedOntoWidget) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
windows:
  - window: W
    children:
      - text: hello
        visible_when: (> (int (state-get "n")) 5)
      - text: plain
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *hello = find(r.root, Kind::Text, "hello");
  ASSERT_NE(hello, nullptr);
  EXPECT_EQ(hello->visible_when, "(> (int (state-get \"n\")) 5)");
  const Widget *plain = find(r.root, Kind::Text, "plain");
  ASSERT_NE(plain, nullptr);
  EXPECT_TRUE(plain->visible_when.empty()); // absent -> empty (always visible)
}

TEST(AriadneReactive, EnabledAndDisabledWhenParsedOntoWidget) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
windows:
  - window: W
    children:
      - button: Go
        on: go
        enabled_when: (state-exists "ready")
        disabled_when: (state-exists "busy")
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *b = find(r.root, Kind::Button, "Go");
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(b->enabled_when, "(state-exists \"ready\")");
  EXPECT_EQ(b->disabled_when, "(state-exists \"busy\")");
}

TEST(AriadneReactive, ComboOptionsScalarIsExpressionSequenceIsStatic) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
windows:
  - window: W
    children:
      - combo: Static
        bind: a
        options: [x, y, z]
      - combo: Computed
        bind: b
        options: (list "p" "q")
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *s = find(r.root, Kind::Combo, "Static");
  ASSERT_NE(s, nullptr);
  EXPECT_EQ(s->options.size(), 3u);
  EXPECT_TRUE(s->options_expr.empty());
  const Widget *c = find(r.root, Kind::Combo, "Computed");
  ASSERT_NE(c, nullptr);
  EXPECT_TRUE(c->options.empty());
  EXPECT_EQ(c->options_expr, "(list \"p\" \"q\")");
}

// ---- §12 modularization: units + include ----------------------------------

TEST(AriadneModularity, IncludeExpandsUnitWithArgs) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
units:
  aslider:
    slider_int: "{label}"
    bind: "{path}"
    lo: 0
    hi: 100
windows:
  - window: W
    children:
      - include: aslider
        args: { label: Agents, path: demo.agents }
      - include: aslider
        args: { label: Speed, path: demo.speed }
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(count(r.root, Kind::SliderInt), 2); // the unit instantiated twice
  const Widget *a = find(r.root, Kind::SliderInt, "Agents");
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->bind, "demo.agents"); // args substituted per instance
  const Widget *s = find(r.root, Kind::SliderInt, "Speed");
  ASSERT_NE(s, nullptr);
  EXPECT_EQ(s->bind, "demo.speed");
}

// §6.1 slots: a unit's `- slot: NAME` items take the include site's widget lists, in place; an
// unfilled slot is dropped, and args are not substituted into the include site's own widgets.
TEST(AriadneModularity, SlotsTakeTheIncludeSitesWidgets) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
units:
  framed:
    args: { title: Untitled }
    type: group
    id: framed
    children:
      - text: "{title}"
      - slot: body
      - text: "--"
      - slot: footer
      - slot: unused
windows:
  - window: W
    children:
      - include: framed
        args: { title: Hello }
        slots:
          body:
            - text: "body one {title}"
            - button: Two
              on: (state-set "x" "{title}")
          footer: { text: footer }
)");
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    EXPECT_EQ(w.find("unrecognized widget key"), std::string::npos) << w;
  const Widget *win = find(r.root, Kind::Window);
  ASSERT_TRUE(win && !win->children.empty());
  const Widget *g = &win->children.front();
  ASSERT_EQ(g->id, "framed");
  ASSERT_EQ(g->children.size(), 5u); // title, two body widgets, "--", footer; unused dropped
  EXPECT_EQ(g->children[0].label, "Hello");
  EXPECT_EQ(g->children[1].label, "body one {title}"); // the include site's own text
  EXPECT_EQ(g->children[2].kind, Kind::Button);
  EXPECT_EQ(g->children[2].on, "(state-set \"x\" \"{title}\")");
  EXPECT_EQ(g->children[3].label, "--");
  EXPECT_EQ(g->children[4].label, "footer");
}

// §6.2: an optional import that is not there is no warning; a fallback unit stands in for it,
// and yields to an import that defines the name.
TEST(AriadneModularity, OptionalImportsAndFallbackUnits) {
  SKIP_WITHOUT_YAML();
  LoadResult missing = fresh_load(R"(
import: [{uri: /nowhere/lib.ari, optional: true}]
units:
  card: {fallback: true, text: mine}
windows:
  - window: W
    children:
      - include: card
)");
  ASSERT_TRUE(missing.ok) << missing.error;
  for (const std::string &w : missing.warnings)
    EXPECT_EQ(w.find("could not be resolved"), std::string::npos) << w;
  EXPECT_NE(find(missing.root, Kind::Text, "mine"), nullptr);

  TempFiles tmp;
  const std::filesystem::path lib = tmp.add("ari_fallback_lib.ari");
  std::ofstream(lib) << "units:\n  card: {text: theirs}\n";
  LoadResult present = fresh_load("import: [{uri: " + lib.string() +
                                  ", optional: true}]\n"
                                  "units:\n  card: {fallback: true, text: mine}\n"
                                  "windows:\n  - window: W\n    children:\n"
                                  "      - include: card\n");
  ASSERT_TRUE(present.ok) << present.error;
  EXPECT_NE(find(present.root, Kind::Text, "theirs"), nullptr);
  EXPECT_EQ(find(present.root, Kind::Text, "mine"), nullptr);
  LoadResult required = fresh_load("import: /nowhere/lib.ari\nwindows: []\n");
  bool warned = false;
  for (const std::string &w : required.warnings)
    warned = warned || w.find("could not be resolved") != std::string::npos;
  EXPECT_TRUE(warned); // a plain import still says so
  std::filesystem::remove(lib);
}

TEST(AriadneModularity, IncludeUnknownUnitWarns) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
windows:
  - window: W
    children:
      - include: nope
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "unknown unit")); // surfaced, not silently dropped
}

TEST(AriadneModularity, NestedIncludeExpands) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
units:
  inner:
    checkbox: "{name}"
    bind: "flags.{name}"
  outer:
    group:
    children:
      - include: inner
        args: { name: wire }
windows:
  - window: W
    children:
      - include: outer
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *cb = find(r.root, Kind::Checkbox, "wire");
  ASSERT_NE(cb, nullptr); // a unit that includes another unit expands both
  EXPECT_EQ(cb->bind, "flags.wire");
}

TEST(AriadneModularity, RecursiveIncludeIsDepthGuarded) {
  SKIP_WITHOUT_YAML();
  // A unit that includes itself must terminate (depth guard), not hang or overflow.
  LoadResult r = fresh_load(R"(
units:
  loopy:
    group:
    children:
      - include: loopy
windows:
  - window: W
    children:
      - include: loopy
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "recursive unit")); // refused (name-based cycle guard), terminates
}

TEST(AriadneModularity, IncludedUnitReadLaneFieldsSurvive) {
  SKIP_WITHOUT_YAML();
  // A unit's own visible_when/repeat/… must NOT be erased by the include node (which has none).
  LoadResult r = fresh_load(R"(
units:
  gated:
    text: secret
    visible_when: (state-exists "show")
windows:
  - window: W
    children:
      - include: gated
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *t = find(r.root, Kind::Text, "secret");
  ASSERT_NE(t, nullptr);
  EXPECT_EQ(t->visible_when, "(state-exists \"show\")"); // preserved, not clobbered
}

TEST(AriadneModularity, IncludeArgsHandleSpecialCharsAndNoDoubleSubstitution) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
units:
  row:
    text: "{a}"
    bind: "{b}"
windows:
  - window: W
    children:
      - include: row
        args: { a: '{b}', b: 'x"y' }
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *t = find(r.root, Kind::Text);
  ASSERT_NE(t, nullptr);
  EXPECT_EQ(t->label, "{b}"); // single pass: {a}->'{b}', the value is NOT re-substituted to x"y
  EXPECT_EQ(t->bind, "x\"y"); // a value with a double-quote survives (no dump/reparse hazard)
}

// ---- §13 URI resolver (no yaml needed) -------------------------------------

TEST(AriadneUri, ParsesSchemesAndBarePaths) {
  Uri f = parse_uri("panels/rf.ari"); // bare -> file
  EXPECT_EQ(f.scheme, "file");
  EXPECT_EQ(f.path, "panels/rf.ari");
  Uri s = parse_uri("state://ui.nav.current?value");
  EXPECT_EQ(s.scheme, "state");
  EXPECT_EQ(s.path, "ui.nav.current");
  EXPECT_EQ(s.query, "value");
  Uri h = parse_uri("HTTPS://example.com/x.ari"); // scheme lowercased
  EXPECT_EQ(h.scheme, "https");
}

TEST(AriadneUri, FileHandlerReadsContent) {
  cvc::app app;
  const std::string path = write_temp_ari("uri_probe.txt", "hello-uri");
  UriResult r = resolve(app, path); // bare path -> built-in file handler
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.content, "hello-uri");
  EXPECT_FALSE(r.canonical.empty());
}

TEST(AriadneUri, UnknownSchemeHasNoHandler) {
  cvc::app app;
  EXPECT_TRUE(has_uri_handler(app, "file")); // built-in
  EXPECT_FALSE(has_uri_handler(app, "nosuch"));
  UriResult r = resolve(app, "nosuch://x");
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("no handler"), std::string::npos);
}

TEST(AriadneUri, RegisterHandlerDispatches) {
  cvc::app app;
  register_uri_handler(app, "memtest", [](const Uri &u, const std::string &) {
    return UriResult{true, "content-for-" + u.path, "memtest:" + u.path, ""};
  });
  EXPECT_TRUE(has_uri_handler(app, "memtest"));
  UriResult r = resolve(app, "memtest://abc");
  ASSERT_TRUE(r.ok);
  EXPECT_EQ(r.content, "content-for-abc");
}

TEST(AriadneUri, RelativePathAnchorsToBaseElseCwd) {
  namespace fs = std::filesystem;
  // No base (a string-loaded document has no source location) -> anchor to the CWD, not left
  // dangling as a relative path.
  const std::string cwd_anchored = resolve_file_path("sub/x.ari", "");
  EXPECT_TRUE(fs::path(cwd_anchored).is_absolute());
  EXPECT_EQ(cwd_anchored, fs::weakly_canonical(fs::current_path() / "sub" / "x.ari").string());
  // With a base directory, anchor there (base == CWD here, so the two agree).
  const std::string base_anchored = resolve_file_path("sub/x.ari", fs::current_path().string());
  EXPECT_EQ(base_anchored, cwd_anchored);
  // An absolute path stands alone regardless of base.
  EXPECT_EQ(resolve_file_path("/abs/x.ari", "/some/dir"),
            fs::weakly_canonical(fs::path("/abs/x.ari")).string());
}

TEST(AriadneUri, FileNameWithQuestionMarkIsNotSplit) {
  cvc::app app;
  // '?' is a legal POSIX filename byte, so a bare/file path is never split on it (a query
  // component belongs only to schemes that use one — state/http/custom).
  Uri u = parse_uri("data?v2.ari");
  EXPECT_EQ(u.scheme, "file");
  EXPECT_EQ(u.path, "data?v2.ari");
  EXPECT_TRUE(u.query.empty());
  // Round-trip through the file handler where the platform allows '?' in a name.
  const std::string p = write_temp_ari("q?mark.txt", "qm-content");
  if (std::filesystem::exists(p)) {
    UriResult r = resolve(app, p);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.content, "qm-content");
  }
}

TEST(AriadneUri, FileHandlerRejectsDirectoryWithoutThrowing) {
  cvc::app app;
  // A directory opens but throws on read (libstdc++); resolve() must return an error, not
  // terminate. The test process surviving this call is itself the assertion.
  const std::string probe = write_temp_ari("dir_probe.txt", "x"); // ensures the dir exists
  const std::string dir = std::filesystem::path(probe).parent_path().string();
  UriResult r = resolve(app, dir);
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("directory"), std::string::npos);
}

TEST(AriadneUri, FileExceedingCapIsRejectedByBoundedRead) {
  cvc::app app;
  // The cap is enforced during the read, not by a pre-read stat, so a file larger than the cap
  // is rejected regardless of what stat reports. A sparse file makes this cheap to construct.
  namespace fs = std::filesystem;
  const fs::path dir = cvc_test::process_temp_path("ariadne_import_test");
  fs::create_directories(dir);
  const fs::path big = dir / "toobig.bin";
  {
    std::ofstream o(big, std::ios::binary);
    o.seekp(static_cast<std::streamoff>(17) * 1024 * 1024); // 17 MiB > the 16 MiB cap
    o.put('\0');
  }
  if (fs::exists(big) && fs::file_size(big) > 16u * 1024u * 1024u) {
    UriResult r = resolve(app, big.string());
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.error.find("exceeds"), std::string::npos);
  }
  std::error_code ec;
  fs::remove(big, ec);
}

// The cvc:// scheme resolves a component name against a search path (env + extra dirs + cwd), first
// hit wins — the location-independent import path for the shared .ari component library.
TEST(AriadneUri, CvcSchemeResolvesFromSearchPath) {
  cvc::app app;
  namespace fs = std::filesystem;
  const TempPath root("ariadne_cvc_test");
  const fs::path comps = root / "components";
  fs::create_directories(comps);
  {
    std::ofstream o(comps / "unit.ari");
    o << "units:\n  cvc_ctl: { text: FromCvc }\n";
  }
  register_cvc_uri_handler(
      app, {root.string()}); // root is a search dir -> cvc://components/... resolves
  UriResult r = resolve(app, "cvc://components/unit.ari");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(r.content.find("FromCvc"), std::string::npos);
  EXPECT_FALSE(
      r.canonical.empty()); // the found file's absolute path (relative imports resolve off it)
  UriResult miss = resolve(app, "cvc://components/nope.ari");
  EXPECT_FALSE(miss.ok);
  EXPECT_NE(miss.error.find("not found"), std::string::npos); // a clear diagnostic, not a crash
  std::error_code ec;
  fs::remove_all(root, ec);
}

// End-to-end: a document imports a component by cvc:// URI and includes its unit — the
// library-import path a shipped .ari uses (import: cvc://components/foo.ari), location-independent.
TEST(AriadneModularity, ImportComponentViaCvcScheme) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  namespace fs = std::filesystem;
  const TempPath root("ariadne_cvc_import");
  const fs::path comps = root / "components";
  fs::create_directories(comps);
  {
    std::ofstream o(comps / "panel.ari");
    o << "units:\n  panel:\n    window: P\n    children:\n      - text: FromComponent\n";
  }
  {
    ScopedEnv hermetic("CVC_ARIADNE_PATH", nullptr); // only `root`, whatever the shell has set
    register_cvc_uri_handler(app, {root.string()});
  }
  LoadResult r =
      load_string(app, "import: cvc://components/panel.ari\nwindows:\n  - include: panel\n");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *win = find(r.root, Kind::Window);
  ASSERT_NE(win, nullptr);
  EXPECT_EQ(win->label, "P");
  EXPECT_NE(find(r.root, Kind::Text, "FromComponent"), nullptr);
  std::error_code ec;
  fs::remove_all(root, ec);
}

namespace {

// A component library index (components/INDEX.ari, or a collection's) read as data: its
// catalog:, collections: and moved: lists, each a sequence of maps (empty where the file has
// none). The loader leaves those blocks to tooling, so block parsers registered on a fresh app
// hand them over.
struct ComponentIndex {
  bool ok = false;
  std::string error;
  Value catalog, collections, moved;
};

ComponentIndex read_component_index(const std::filesystem::path &file) {
  cvc::app app;
  ComponentIndex out;
  register_ari_block(app, "catalog", [&out](const Value &v, LoadResult &) { out.catalog = v; });
  register_ari_block(app, "collections",
                     [&out](const Value &v, LoadResult &) { out.collections = v; });
  register_ari_block(app, "moved", [&out](const Value &v, LoadResult &) { out.moved = v; });
  const LoadResult r = load_file(app, file.string());
  out.ok = r.ok;
  out.error = r.error;
  return out;
}

// `p`'s path in the component library rooted at `comps`, '/'-separated ("" for the root itself).
std::string library_path(const std::filesystem::path &comps, const std::filesystem::path &p) {
  const std::string rel = p.lexically_relative(comps).generic_string();
  return rel == "." ? std::string() : rel;
}

// The unit names the library's files declare: each column-0 `units:` block's keys (two-space
// indented under it), read from the text the way the component files write them.
std::set<std::string> declared_unit_names(const std::filesystem::path &comps) {
  std::set<std::string> names;
  for (const auto &e : std::filesystem::recursive_directory_iterator(comps)) {
    if (!e.is_regular_file() || e.path().extension() != ".ari")
      continue;
    std::ifstream in(e.path(), std::ios::binary);
    bool in_units = false;
    for (std::string line; std::getline(in, line);) {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      if (!line.empty() && line.front() != ' ' && line.front() != '#') {
        in_units = line.rfind("units:", 0) == 0;
      } else if (in_units && line.size() > 3 && line.compare(0, 2, "  ") == 0 &&
                 (std::isalnum(static_cast<unsigned char>(line[2])) || line[2] == '_')) {
        const std::size_t colon = line.find(':');
        if (colon != std::string::npos)
          names.insert(line.substr(2, colon - 2));
      }
    }
  }
  return names;
}

// A widget tree as text, to compare two expansions: each widget's kind, id, label and bind.
std::string widget_outline(const Widget &w, int depth = 0) {
  std::string out = std::string(static_cast<std::size_t>(depth) * 2, ' ') +
                    std::to_string(static_cast<int>(w.kind)) + " " + w.id + " | " + w.label +
                    " | " + w.bind + "\n";
  for (const Widget &c : w.children)
    out += widget_outline(c, depth + 1);
  return out;
}

} // namespace

// Every SHIPPED component (src/cvc/ariadne/components, found from this file's location) is
// imported through cvc:// by its path in the library and included the way a document does: it
// must expand to a window whose widgets all parse and bind, and the INDEX.ari of its directory
// must catalog it. The walk is recursive: each subdirectory is a collection (docs/ARIADNE.md
// §6.5) the top INDEX.ari lists, with an INDEX.ari of its own, and each file is keyed by its path
// in the library (volume/volume_grid.ari). Every catalog entry names its file, its unit (or that
// it is a document of its own) and the node types it drives (nodes:). A file's window is its entry
// whose unit is named after the file, else its first. A top-level file that moved: lists is a
// forwarder, which MovedComponentsForwardToTheirCollections checks. The cvc:// search path is the
// SOURCE tree only: CVC_ARIADNE_PATH (searched first) would otherwise serve, say, a stale installed
// copy of each component -- the test plants such a decoy library on it to prove the source file is
// the one validated.
TEST(AriadneComponents, ShippedComponentsLoadClean) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  namespace fs = std::filesystem;
  const fs::path ariadne_dir = fs::path(__FILE__).parent_path().parent_path() / "ariadne";
  const fs::path comps = ariadne_dir / "components";
  if (!fs::is_directory(comps))
    GTEST_SKIP() << "component sources not found at " << comps.string();
  ASSERT_TRUE(fs::is_regular_file(comps / "INDEX.ari")) << "INDEX.ari is missing";
  const ComponentIndex top = read_component_index(comps / "INDEX.ari");
  ASSERT_TRUE(top.ok) << "INDEX.ari: " << top.error;

  // The indexes by directory ("" the top): each collection the top lists is a directory with an
  // INDEX.ari of its own, which has a catalog: only, and every directory is a listed collection.
  std::map<std::string, ComponentIndex> indexes;
  indexes.emplace("", top);
  ASSERT_TRUE(top.collections.is_seq()) << "INDEX.ari has no collections: list";
  for (const Value &c : top.collections.items) {
    const std::string name = c.str("collection");
    SCOPED_TRACE("collection " + name);
    ASSERT_FALSE(name.empty());
    EXPECT_EQ(c.str("index"), name + "/INDEX.ari");
    ASSERT_TRUE(fs::is_regular_file(comps / name / "INDEX.ari")) << "its INDEX.ari is missing";
    ComponentIndex idx = read_component_index(comps / name / "INDEX.ari");
    ASSERT_TRUE(idx.ok) << idx.error;
    EXPECT_TRUE(idx.collections.empty() && idx.moved.empty())
        << "a collection's INDEX.ari lists no collections and no forwarders";
    EXPECT_TRUE(indexes.emplace(name, std::move(idx)).second) << "listed twice";
  }
  for (const fs::directory_entry &e : fs::recursive_directory_iterator(comps))
    if (e.is_directory())
      EXPECT_EQ(indexes.count(library_path(comps, e.path())), 1u)
          << library_path(comps, e.path()) << " is not a collection the top INDEX.ari lists";

  // The forwarders at the old paths, and every catalog entry of every index.
  std::set<std::string> forwarders;
  for (const Value &m : top.moved.items)
    forwarders.insert(m.str("file"));
  for (const auto &[dir, idx] : indexes) {
    const std::string index_file = dir.empty() ? "INDEX.ari" : dir + "/INDEX.ari";
    ASSERT_TRUE(idx.catalog.is_seq()) << index_file << " has no catalog: list";
    for (const Value &entry : idx.catalog.items) {
      const std::string where = (dir.empty() ? "" : dir + "/") + entry.str("file");
      SCOPED_TRACE(index_file + ": " + entry.str("component"));
      EXPECT_TRUE(fs::is_regular_file(comps / where)) << "its file " << where << " is missing";
      EXPECT_TRUE(entry.flag("document") || !entry.str("unit").empty()) << "it has no unit:";
      const Value *nodes = entry.find("nodes");
      EXPECT_TRUE(nodes && nodes->is_seq()) << "it has no nodes: list";
      EXPECT_EQ(forwarders.count(where), 0u) << where << " is a forwarder, not a component";
    }
  }

  // A dev shell pointing CVC_ARIADNE_PATH at another component library (an installed
  // share/libcvc/ariadne): its copy of every shipped file is broken.
  const TempPath decoy("ariadne_shipped_components_decoy");
  for (const fs::directory_entry &e : fs::recursive_directory_iterator(comps)) {
    if (!e.is_regular_file())
      continue;
    const fs::path copy = decoy / "components" / e.path().lexically_relative(comps);
    fs::create_directories(copy.parent_path());
    std::ofstream o(copy, std::ios::binary);
    o << "units:\n  not_the_source: { text: Decoy }\n";
  }
  {
    ScopedEnv dev_shell("CVC_ARIADNE_PATH", decoy.string().c_str());
    ScopedEnv hermetic("CVC_ARIADNE_PATH", nullptr); // the source tree only
    register_cvc_uri_handler(app, {ariadne_dir.string()});
  }
  int checked = 0;
  for (const fs::directory_entry &e : fs::recursive_directory_iterator(comps)) {
    const std::string file = e.path().filename().string();
    if (!e.is_regular_file() || e.path().extension() != ".ari" || file == "INDEX.ari")
      continue;
    const std::string rel = library_path(comps, e.path());
    const std::string dir = library_path(comps, e.path().parent_path());
    SCOPED_TRACE(rel);
    if (dir.empty() && forwarders.count(rel))
      continue;
    const UriResult src = resolve(app, "cvc://components/" + rel);
    std::error_code eq_ec;
    EXPECT_TRUE(src.ok && fs::equivalent(fs::path(src.canonical), e.path(), eq_ec))
        << "cvc://components/" << rel << " resolved to '" << src.canonical
        << "', not the source file " << e.path().string();
    const auto idx = indexes.find(dir);
    if (idx == indexes.end())
      continue; // the directory walk above already failed it
    const std::string stem = e.path().stem().string();
    const Value *entry = nullptr;
    for (const Value &c : idx->second.catalog.items)
      if (c.str("file") == file &&
          (!entry || (c.str("unit") == stem && entry->str("unit") != stem)))
        entry = &c;
    if (!entry) {
      ADD_FAILURE() << (dir.empty() ? "INDEX.ari" : dir + "/INDEX.ari") << " does not list "
                    << file;
      continue;
    }
    // A component that is a document of its own (shell.ari: its entry says `document: true`) is
    // run, not imported: it loads clean as it is.
    if (entry->flag("document")) {
      const LoadResult d = load_file(app, e.path().string());
      ASSERT_TRUE(d.ok) << d.error;
      EXPECT_TRUE(d.schema_issues.empty()) << d.schema_issues.front().text();
      for (const std::string &w : d.warnings)
        ADD_FAILURE() << rel << ": " << w;
      ++checked;
      continue;
    }
    const std::string unit = entry->str("unit");
    LoadResult r = load_string(app, "meta: { min_libcvc: \"0.0.0\" }\nimport: cvc://components/" +
                                        rel + "\nwindows:\n  - include: " + unit + "\n");
    ASSERT_TRUE(r.ok) << r.error;
    // A window, or a widget to embed in a document's own window (card.ari's card, paged_table.ari's
    // paged_table): its own INDEX.ari entry's note says "not a window: include it".
    const bool embeddable =
        entry->str("note").find("not a window: include it") != std::string::npos;
    EXPECT_TRUE(
        find(r.root, Kind::Window) != nullptr ||
        (embeddable && !r.root.children.empty() && r.root.children.front().kind == Kind::Group))
        << "unit '" << unit << "' is not a window";
    for (const std::string &w : r.warnings) {
      EXPECT_EQ(w.find("unrecognized widget key"), std::string::npos) << w;
      EXPECT_EQ(w.find("has no bind"), std::string::npos) << w;
      EXPECT_EQ(w.find("unknown unit"), std::string::npos) << w;
      EXPECT_EQ(w.find("could not be resolved"), std::string::npos) << w;
      EXPECT_EQ(w.find("parse error"), std::string::npos) << w;
    }
    ++checked;
  }
  EXPECT_GE(checked, 40); // the library, its collections included
  std::error_code ec;
  fs::remove_all(decoy, ec);
}

// The molecule collection (components/mol, arimol's windows): every component it ships resolves at
// cvc://components/mol/<file> to the source file, its unit loads clean as a window (bare, and with
// args), and mol/INDEX.ari lists it with the node types it drives.
TEST(AriadneComponents, TheMoleculeCollectionLoadsClean) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  namespace fs = std::filesystem;
  const fs::path ariadne_dir = fs::path(__FILE__).parent_path().parent_path() / "ariadne";
  const fs::path mol = ariadne_dir / "components" / "mol";
  if (!fs::is_directory(mol))
    GTEST_SKIP() << "component sources not found at " << mol.string();
  {
    ScopedEnv hermetic("CVC_ARIADNE_PATH", nullptr); // the source tree only
    register_cvc_uri_handler(app, {ariadne_dir.string()});
  }
  // A host with the network's verbs: rcsb searches the PDB with http-get.
  cvc::ariadne::register_net_intrinsics(app);
  std::ifstream idx(mol / "INDEX.ari", std::ios::binary);
  ASSERT_TRUE(idx.good()) << "mol/INDEX.ari is missing";
  const std::string index((std::istreambuf_iterator<char>(idx)), std::istreambuf_iterator<char>());
  int checked = 0;
  for (const fs::directory_entry &e : fs::directory_iterator(mol)) {
    const std::string file = e.path().filename().string();
    if (!e.is_regular_file() || e.path().extension() != ".ari" || file == "INDEX.ari")
      continue;
    const std::string unit = e.path().stem().string();
    SCOPED_TRACE(file);
    const UriResult src = resolve(app, "cvc://components/mol/" + file);
    std::error_code eq_ec;
    EXPECT_TRUE(src.ok && fs::equivalent(fs::path(src.canonical), e.path(), eq_ec))
        << "cvc://components/mol/" << file << " resolved to '" << src.canonical << "'";
    for (const std::string args : {std::string(), std::string("\n    args: { node: protein }")}) {
      LoadResult r =
          load_string(app, "meta: { min_libcvc: \"0.0.0\" }\nimport: cvc://components/mol/" + file +
                               "\nwindows:\n  - include: " + unit + args + "\n");
      ASSERT_TRUE(r.ok) << r.error;
      EXPECT_NE(find(r.root, Kind::Window), nullptr) << "unit '" << unit << "' is not a window";
      for (const std::string &w : r.warnings)
        ADD_FAILURE() << file << ": " << w;
    }
    const std::size_t entry = index.find("file: " + file);
    ASSERT_NE(entry, std::string::npos) << "mol/INDEX.ari does not list " << file;
    // Its entry's node types (`nodes: []` for one that drives none, as `surface` and `rcsb`).
    const std::size_t next = index.find("- component:", entry);
    const std::size_t nodes = index.find("nodes: [", entry);
    EXPECT_TRUE(nodes != std::string::npos && nodes < next)
        << file << "'s entry has no nodes: list";
    ++checked;
  }
  EXPECT_GE(checked, 3); // molecule_view, surface, rcsb
}

// A python: block warns where there is no Python, unless it says it is optional (an application's
// console): then a host without Python skips it without a word, and a host with Python runs it.
TEST(AriadneLoader, AnOptionalPythonBlockIsSkippedQuietly) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  const std::string head = "meta: { min_libcvc: \"0.0.0\" }\nroot: [ { text: x } ]\n";
  const LoadResult plain = load_string(app, head + "python: |\n  x = 1\n");
  ASSERT_TRUE(plain.ok) << plain.error;
  ASSERT_EQ(plain.warnings.size(), 1u);
  EXPECT_NE(plain.warnings.front().find("no Python"), std::string::npos) << plain.warnings.front();
  const LoadResult optional = load_string(
      app, head + "python:\n  optional: true\n  console: true\n  source: |\n    x = 1\n");
  ASSERT_TRUE(optional.ok) << optional.error;
  EXPECT_TRUE(optional.warnings.empty()) << optional.warnings.front();
  // Its console's natives, which the host's check of what programs call then lets pass here.
  EXPECT_EQ(optional.optional_functions,
            (std::vector<std::string>{"python-console", "python-console-clear"}));
  EXPECT_TRUE(plain.optional_functions.empty());
  const LoadResult required =
      load_string(app, head + "python:\n  optional: false\n  source: |\n    x = 1\n");
  ASSERT_TRUE(required.ok) << required.error;
  EXPECT_EQ(required.warnings.size(), 1u);
}

// A component that moved into a collection left a forwarder at its old path (the top INDEX.ari's
// moved:): a document that imports the new path and says nothing else. Through either path a
// document gets the same units, each expanding to the same widgets, and the same functions, so one
// that names the old path loads as before (docs/ARIADNE.md §6.5). The probe includes every unit the
// library declares: the ones a path doesn't bring warn as unknown, the same ones both ways.
TEST(AriadneComponents, MovedComponentsForwardToTheirCollections) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  namespace fs = std::filesystem;
  const fs::path ariadne_dir = fs::path(__FILE__).parent_path().parent_path() / "ariadne";
  const fs::path comps = ariadne_dir / "components";
  if (!fs::is_directory(comps))
    GTEST_SKIP() << "component sources not found at " << comps.string();
  const ComponentIndex top = read_component_index(comps / "INDEX.ari");
  ASSERT_TRUE(top.ok) << top.error;
  ASSERT_GE(top.moved.items.size(), 10u); // the ten CC1 moved
  {
    ScopedEnv hermetic("CVC_ARIADNE_PATH", nullptr); // the source tree only
    register_cvc_uri_handler(app, {ariadne_dir.string()});
  }
  const std::set<std::string> units = declared_unit_names(comps);
  ASSERT_GE(units.size(), 40u);
  std::string probe = "windows:\n";
  for (const std::string &u : units)
    probe += "  - include: " + u + "\n";
  const auto function_names = [](const LoadResult &r) {
    std::vector<std::string> names;
    for (const FunctionDef &f : r.functions)
      names.push_back(f.name);
    return names;
  };
  for (const Value &m : top.moved.items) {
    const std::string file = m.str("file"), to = m.str("to");
    SCOPED_TRACE(file + " -> " + to);
    ASSERT_EQ(file.find('/'), std::string::npos) << "a forwarder sits at the top";
    EXPECT_TRUE(fs::is_regular_file(comps / to)) << "its target is missing";
    // The forwarder imports the new path, and that is all it says.
    std::ifstream in(comps / file, std::ios::binary);
    ASSERT_TRUE(in.good()) << "the forwarder is missing";
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);) {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      if (!line.empty() && line.front() != '#')
        lines.push_back(line);
    }
    EXPECT_EQ(lines, std::vector<std::string>{"import: cvc://components/" + to});
    const auto through = [&](const std::string &path) {
      return load_string(app, "meta: { min_libcvc: \"0.0.0\" }\nimport: cvc://components/" + path +
                                  "\n" + probe);
    };
    const LoadResult old_path = through(file), new_path = through(to);
    ASSERT_TRUE(old_path.ok) << old_path.error;
    ASSERT_TRUE(new_path.ok) << new_path.error;
    EXPECT_EQ(old_path.warnings, new_path.warnings);
    EXPECT_EQ(widget_outline(old_path.root), widget_outline(new_path.root));
    EXPECT_EQ(function_names(old_path), function_names(new_path));
    // ...and either path brings the unit named after the file.
    const std::string stem = fs::path(to).stem().string();
    EXPECT_FALSE(has_warning(new_path, "unknown unit '" + stem + "'"));
  }
}

// The cvc handler joins the path after cvc:// to each search directory, so it refuses a path that
// would leave the directory: a `..` segment ('/' or '\' between segments, on every platform), a
// leading separator, or a drive or a stream (':'). Collections make documents that import across
// directories common (docs/ARIADNE.md §6.5). Each app holds its own handler and search path, and
// both refuse alike.
TEST(AriadneModularity, CvcSchemeStaysInsideTheSearchPath) {
  SKIP_WITHOUT_YAML();
  namespace fs = std::filesystem;
  const TempPath root("ariadne_cvc_contained");
  std::error_code ec;
  fs::remove_all(root, ec);
  const auto write = [](const fs::path &p, const std::string &text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
  };
  for (const char *side : {"a", "b"}) {
    write(root / side / "components" / "volume" / "panel.ari",
          std::string("units:\n  panel:\n    window: ") + side + "\n");
    write(root / side / "components" / "volume" / "v..2.ari", "units:\n  v2:\n    window: V2\n");
  }
  // What each escape below would reach from root/a or root/b.
  write(root / "secret.ari", "units:\n  secret:\n    window: Secret\n");
  cvc::app a, b;
  {
    ScopedEnv hermetic("CVC_ARIADNE_PATH", nullptr);
    register_cvc_uri_handler(a, {(root / "a").string()});
    register_cvc_uri_handler(b, {(root / "b").string()});
  }
  const std::vector<std::string> refused = {
      "cvc://../secret.ari",
      "cvc://components/../../secret.ari",
      "cvc://components/volume/../../../secret.ari",
      "cvc://components\\..\\..\\secret.ari",
      "cvc://components/volume/..",
      "cvc://..",
      "cvc:///secret.ari",
      "cvc://\\secret.ari",
      "cvc://" + (root / "secret.ari").generic_string(), // '/' first on POSIX, a drive on Windows
      "cvc://C:/secret.ari",
      "cvc://components/volume/panel.ari:stream",
  };
  for (cvc::app *app : {&a, &b}) {
    const std::string side = app == &a ? "a" : "b";
    SCOPED_TRACE(side);
    const UriResult own = resolve(*app, "cvc://components/volume/panel.ari");
    ASSERT_TRUE(own.ok) << own.error;
    EXPECT_NE(own.content.find("window: " + side), std::string::npos) << "the app's own path";
    EXPECT_TRUE(resolve(*app, "cvc://components/./volume/panel.ari").ok);
    EXPECT_TRUE(resolve(*app, "cvc://components/volume/v..2.ari").ok)
        << "'..' inside a name is not a segment";
    for (const std::string &uri : refused) {
      const UriResult r = resolve(*app, uri);
      EXPECT_FALSE(r.ok) << uri << " resolved to " << r.canonical;
      EXPECT_NE(r.error.find("is refused"), std::string::npos) << uri << ": " << r.error;
    }
    // An import of an escaping path is not resolved, so its units never arrive.
    const LoadResult doc = load_string(
        *app, "import: cvc://components/../../secret.ari\nwindows:\n  - include: secret\n");
    ASSERT_TRUE(doc.ok) << doc.error;
    EXPECT_TRUE(has_warning(doc, "is refused"));
    EXPECT_EQ(find(doc.root, Kind::Window, "Secret"), nullptr);
  }
  fs::remove_all(root, ec);
}

// The baseline conference app (examples/ariadne/documents/conference_roster.ari) is the shipped
// conference library's windows (components/conference.ari, with room_users.ari, chat.ari and
// audio_buffers.ari) placed in a document, and its tick is the library's conference-step: an app
// built on the conference takes the same pieces. The windows keep the ids the app's View menu opens
// them by.
TEST(AriadneComponents, TheBaselineConferenceAppIsTheLibrarysWindows) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  namespace fs = std::filesystem;
  const fs::path src = fs::path(__FILE__).parent_path().parent_path();
  const fs::path doc = src.parent_path().parent_path() / "examples" / "ariadne" / "documents" /
                       "conference_roster.ari";
  if (!fs::is_regular_file(doc) ||
      !fs::is_regular_file(src / "ariadne" / "components" / "conference.ari"))
    GTEST_SKIP() << "the conference sources are not here";
  {
    ScopedEnv hermetic("CVC_ARIADNE_PATH", nullptr);
    register_cvc_uri_handler(app, {(src / "ariadne").string()});
  }
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings) {
    EXPECT_EQ(w.find("unknown unit"), std::string::npos) << w;
    EXPECT_EQ(w.find("could not be resolved"), std::string::npos) << w;
    EXPECT_EQ(w.find("parse error"), std::string::npos) << w;
  }
  std::vector<std::string> ids;
  for (const Widget &w : r.root.children)
    if (w.kind == Kind::Window)
      ids.push_back(w.id);
  for (const char *id : {"mycam", "myavatar", "users", "chat", "audio", "cam_{i}"})
    EXPECT_NE(std::find(ids.begin(), ids.end(), id), ids.end()) << "no window " << id;
  const Widget *peers = nullptr;
  for (const Widget &w : r.root.children)
    if (w.id == "cam_{i}")
      peers = &w;
  ASSERT_NE(peers, nullptr);
  EXPECT_EQ(peers->repeat, "(state-get \"peer.count\")") << "one per row of the Users window";
  const Widget *body = find(r.root, Kind::Combo, "Body");
  EXPECT_NE(body, nullptr) << "the Avatar window's Body picker";
  std::vector<std::string> fns;
  for (const FunctionDef &f : r.functions)
    fns.push_back(f.name);
  for (const char *f :
       {"conference-step", "conference-join", "conference-media-open", "conference-name-step",
        "conference-devices-step", "conference-avatar-step", "room-users-step", "chat-ui-step"})
    EXPECT_NE(std::find(fns.begin(), fns.end(), f), fns.end()) << "no function " << f;
  EXPECT_NE(r.on_tick_script.find("(conference-step)"), std::string::npos) << r.on_tick_script;
  bool audio_closed = false; // the Audio window waits for the View menu
  for (const FunctionDef &f : r.functions)
    if (f.name == "conference-join")
      audio_closed = f.source.find("(state-set \"tree.audio.open\" \"0\")") != std::string::npos;
  EXPECT_TRUE(audio_closed) << "conference-join seeds the Audio window closed";
}

// scene_view.ari: a window around one `viewport` widget. Its args reach the widget's props (the
// cvcGL widget reads view / show / hide / mode / camera / chrome / width / height), bare and
// overridden.
TEST(AriadneComponents, SceneViewPassesItsArgsToTheViewport) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  namespace fs = std::filesystem;
  const fs::path ariadne_dir = fs::path(__FILE__).parent_path().parent_path() / "ariadne";
  if (!fs::is_regular_file(ariadne_dir / "components" / "scene_view.ari"))
    GTEST_SKIP() << "component sources not found under " << ariadne_dir.string();
  {
    ScopedEnv hermetic("CVC_ARIADNE_PATH", nullptr);
    register_cvc_uri_handler(app, {ariadne_dir.string()});
  }
  LoadResult r = load_string(app, R"(meta: { min_libcvc: "0.0.0" }
import: cvc://components/scene_view.ari
windows:
  - include: scene_view
  - include: scene_view
    args: { view: overview, title: Overview, id: overview, show: "sim debug", hide: hud,
            mode: map, camera: plaza, chrome: false, width: 280 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  std::vector<const Widget *> views;
  for (const Widget &win : r.root.children)
    for (const Widget &c : win.children)
      if (c.kind == Kind::Custom && c.custom_type == "viewport")
        views.push_back(&c);
  ASSERT_EQ(views.size(), 2u);
  const Value &bare = views[0]->props, &over = views[1]->props;
  EXPECT_EQ(bare.str("view"), "scene_view");
  EXPECT_EQ(bare.str("show"), "");
  EXPECT_EQ(bare.str("mode"), "orbit");
  EXPECT_EQ(bare.str("camera"), "");
  EXPECT_TRUE(bare.flag("chrome", false));
  EXPECT_EQ(bare.num("width", 0.0), 360.0);
  EXPECT_EQ(bare.num("height", 0.0), 270.0);
  EXPECT_EQ(over.str("view"), "overview");
  EXPECT_EQ(over.str("show"), "sim debug");
  EXPECT_EQ(over.str("hide"), "hud");
  EXPECT_EQ(over.str("mode"), "map");
  EXPECT_EQ(over.str("camera"), "plaza");
  EXPECT_FALSE(over.flag("chrome", true));
  EXPECT_EQ(over.num("width", 0.0), 280.0);
  EXPECT_EQ(r.root.children[1].label, "Overview");
}

// world_source.ari and world_physics.ari (the lab's panels, ARIADNE_WORLDS.md section 14): the
// world runtime's keys, with their args reaching the generated world's keys, the dataset and the
// physics root.
TEST(AriadneComponents, WorldSourceAndPhysicsBindTheWorldsKeys) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  namespace fs = std::filesystem;
  const fs::path ariadne_dir = fs::path(__FILE__).parent_path().parent_path() / "ariadne";
  if (!fs::is_regular_file(ariadne_dir / "components" / "world_source.ari"))
    GTEST_SKIP() << "component sources not found under " << ariadne_dir.string();
  {
    ScopedEnv hermetic("CVC_ARIADNE_PATH", nullptr);
    register_cvc_uri_handler(app, {ariadne_dir.string()});
  }
  LoadResult r = load_string(app, R"(meta: { min_libcvc: "0.0.0" }
import:
  - cvc://components/world_source.ari
  - cvc://components/world_physics.ari
windows:
  - include: world_source
    args: { keys: island, data: austin }
  - include: world_physics
    args: { physics: sim_physics }
)");
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    EXPECT_EQ(w.find("unknown unit"), std::string::npos) << w;
  std::map<std::string, const Widget *> by_bind;
  std::vector<std::string> ons;
  const std::function<void(const Widget &)> walk = [&](const Widget &w) {
    if (!w.bind.empty())
      by_bind[w.bind] = &w;
    if (!w.on.empty())
      ons.push_back(w.on);
    for (const Widget &c : w.children)
      walk(c);
  };
  walk(r.root);
  ASSERT_TRUE(by_bind.count("scene.world.source"));
  EXPECT_EQ(by_bind["scene.world.source"]->kind, Kind::Combo);
  EXPECT_TRUE(by_bind.count("scene.world.rev"));
  EXPECT_TRUE(by_bind.count("scene.world.grid.summary"));
  EXPECT_TRUE(by_bind.count("island.seed")); // world_controls' widgets, on the node's keys
  EXPECT_TRUE(by_bind.count("island.edge")); // its Edge picker
  EXPECT_TRUE(by_bind.count("island.request") || by_bind.count("island.auto"));
  EXPECT_TRUE(by_bind.count("data.austin.status"));
  EXPECT_TRUE(by_bind.count("scene.world.file"));
  bool loads = false;
  for (const std::string &on : ons)
    loads = loads || on.find("(data-load \"austin\"") != std::string::npos;
  EXPECT_TRUE(loads);
  ASSERT_TRUE(by_bind.count("sim_physics.enabled"));
  EXPECT_EQ(by_bind["sim_physics.enabled"]->kind, Kind::Checkbox);
  EXPECT_EQ(by_bind["sim_physics.stats.step_ms_history"]->kind, Kind::Plot);
  EXPECT_TRUE(by_bind.count("sim_physics.stats.nodes"));
  EXPECT_TRUE(by_bind.count("sim_physics.stats.vehicles"));
  EXPECT_TRUE(by_bind.count("sim.paused"));
  EXPECT_NE(std::find(ons.begin(), ons.end(), "sim.restart"), ons.end());

  // Another world runtime's keys, by the world: arg (a room's, a mounted document's).
  LoadResult room = load_string(app, R"(meta: { min_libcvc: "0.0.0" }
import:
  - cvc://components/world_source.ari
windows:
  - include: world_source
    args: { world: /conf.rooms.r1.scene.world }
)");
  ASSERT_TRUE(room.ok) << room.error;
  std::set<std::string> room_binds;
  const std::function<void(const Widget &)> collect = [&](const Widget &w) {
    if (!w.bind.empty())
      room_binds.insert(w.bind);
    for (const Widget &c : w.children)
      collect(c);
  };
  collect(room.root);
  EXPECT_TRUE(room_binds.count("/conf.rooms.r1.scene.world.source"));
  EXPECT_TRUE(room_binds.count("/conf.rooms.r1.scene.world.rev"));
  EXPECT_FALSE(room_binds.count("scene.world.source"));
}

TEST(AriadneComponents, SpawnPointsBindTheSpawnsKeys) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  namespace fs = std::filesystem;
  const fs::path ariadne_dir = fs::path(__FILE__).parent_path().parent_path() / "ariadne";
  if (!fs::is_regular_file(ariadne_dir / "components" / "spawn_points.ari"))
    GTEST_SKIP() << "component sources not found under " << ariadne_dir.string();
  {
    ScopedEnv hermetic("CVC_ARIADNE_PATH", nullptr);
    register_cvc_uri_handler(app, {ariadne_dir.string()});
  }
  LoadResult r = load_string(app, R"(meta: { min_libcvc: "0.0.0" }
import:
  - cvc://components/spawn_points.ari
windows:
  - include: spawn_points
    args: { spawns: lab.spawns, view: overhead }
)");
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    EXPECT_EQ(w.find("unknown unit"), std::string::npos) << w;
  std::map<std::string, const Widget *> by_bind;
  std::vector<std::string> ons;
  const Widget *viewport = nullptr;
  const std::function<void(const Widget &)> walk = [&](const Widget &w) {
    if (!w.bind.empty())
      by_bind[w.bind] = &w;
    if (!w.on.empty())
      ons.push_back(w.on);
    if (w.kind == Kind::Custom && w.custom_type == "viewport")
      viewport = &w;
    for (const Widget &c : w.children)
      walk(c);
  };
  walk(r.root);
  // The minimap: a top-down view whose picks go under the spawns' keys.
  ASSERT_NE(viewport, nullptr);
  EXPECT_EQ(viewport->props.str("view"), "overhead");
  EXPECT_EQ(viewport->props.str("mode"), "map");
  EXPECT_EQ(viewport->props.str("input"), "pick");
  EXPECT_EQ(viewport->props.str("pick"), "lab.spawns.pick");
  ASSERT_TRUE(by_bind.count("lab.spawns.tool"));
  EXPECT_EQ(by_bind["lab.spawns.tool"]->kind, Kind::Combo);
  EXPECT_EQ(by_bind["lab.spawns.policy"]->kind, Kind::Combo);
  EXPECT_EQ(by_bind["lab.spawns.scope"]->kind, Kind::Combo);
  EXPECT_TRUE(by_bind.count("lab.spawns.heading"));
  EXPECT_TRUE(by_bind.count("lab.spawns.tag.team"));
  EXPECT_TRUE(by_bind.count("lab.spawns.tag.archetype"));
  EXPECT_TRUE(by_bind.count("lab.spawns.summary"));
  EXPECT_TRUE(by_bind.count("lab.spawns.status"));
  int requests = 0;
  for (const std::string &on : ons)
    requests += on.find("lab.spawns.suggest.request") != std::string::npos ||
                on.find("lab.spawns.accept.request") != std::string::npos ||
                on.find("lab.spawns.clear.request") != std::string::npos;
  EXPECT_EQ(requests, 3);
}

TEST(AriadneComponents, VehicleSelectorBindsTheVehiclesKeys) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  namespace fs = std::filesystem;
  const fs::path ariadne_dir = fs::path(__FILE__).parent_path().parent_path() / "ariadne";
  if (!fs::is_regular_file(ariadne_dir / "components" / "vehicle_selector.ari"))
    GTEST_SKIP() << "component sources not found under " << ariadne_dir.string();
  {
    ScopedEnv hermetic("CVC_ARIADNE_PATH", nullptr);
    register_cvc_uri_handler(app, {ariadne_dir.string()});
  }
  LoadResult r = load_string(app, R"(meta: { min_libcvc: "0.0.0" }
import:
  - cvc://components/vehicle_selector.ari
windows:
  - include: vehicle_selector
    args: { vehicles: lab.vehicles, entities: lab.entities, scene: garage }
)");
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    EXPECT_EQ(w.find("unknown unit"), std::string::npos) << w;
  std::map<std::string, const Widget *> by_bind;
  std::vector<std::string> ons;
  const Widget *viewport = nullptr;
  const std::function<void(const Widget &)> walk = [&](const Widget &w) {
    if (!w.bind.empty())
      by_bind[w.bind] = &w;
    if (!w.on.empty())
      ons.push_back(w.on);
    if (w.kind == Kind::Custom && w.custom_type == "viewport")
      viewport = &w;
    for (const Widget &c : w.children)
      walk(c);
  };
  walk(r.root);
  ASSERT_TRUE(by_bind.count("lab.vehicles.selected"));
  EXPECT_EQ(by_bind["lab.vehicles.selected"]->kind, Kind::Combo);
  EXPECT_TRUE(by_bind.count("lab.vehicles.selection.summary"));
  EXPECT_TRUE(by_bind.count("lab.vehicles.spawn.mass_t"));
  EXPECT_TRUE(by_bind.count("lab.vehicles.spawn.max_speed_t"));
  EXPECT_EQ(by_bind["lab.vehicles.spawn.controller"]->kind, Kind::Combo);
  EXPECT_TRUE(by_bind.count("lab.vehicles.spawn.policy"));
  EXPECT_TRUE(by_bind.count("lab.vehicles.spawn.name"));
  EXPECT_TRUE(by_bind.count("lab.vehicles.spawn.team"));
  EXPECT_TRUE(by_bind.count("lab.vehicles.spawn.color"));
  EXPECT_TRUE(by_bind.count("lab.vehicles.spawn.color2"));
  EXPECT_TRUE(by_bind.count("lab.vehicles.spawn.metadata"));
  EXPECT_TRUE(by_bind.count("lab.vehicles.spawn.status"));
  EXPECT_TRUE(by_bind.count("lab.entities.summary"));
  ASSERT_NE(viewport, nullptr);
  EXPECT_EQ(viewport->props.str("scene"), "garage");
  int requests = 0;
  for (const std::string &on : ons)
    requests += on.find("lab.vehicles.spawn.request") != std::string::npos ||
                on.find("lab.vehicles.remove.request") != std::string::npos ||
                on.find("lab.vehicles.clear.request") != std::string::npos;
  EXPECT_EQ(requests, 3);
}

TEST(AriadneUri, ResolveToFileFileSchemeIsInPlace) {
  cvc::app app;
  const std::string p = write_temp_ari("srcprobe.off", "OFF-DATA");
  ResolvedFile rf = resolve_to_file(app, p);
  ASSERT_TRUE(rf.ok) << rf.error;
  // file:// (bare) -> the resolved path itself, no temp copy.
  EXPECT_NE(rf.path.find("srcprobe.off"), std::string::npos);
  EXPECT_TRUE(std::filesystem::exists(rf.path));
}

TEST(AriadneUri, ResolveToFileBytesSchemeSpillsToTempThenCleansUp) {
  cvc::app app;
  register_uri_handler(app, "membytes", [](const Uri &u, const std::string &) {
    return UriResult{true, "GEOM-BYTES", "membytes:" + u.path, std::string()};
  });
  std::string temp_path;
  {
    ResolvedFile rf = resolve_to_file(app, "membytes://mesh.obj");
    ASSERT_TRUE(rf.ok) << rf.error;
    temp_path = rf.path;
    EXPECT_NE(temp_path.find(".obj"), std::string::npos); // source extension preserved
    std::ifstream in(temp_path, std::ios::binary);
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    EXPECT_EQ(content, "GEOM-BYTES");
  }
  EXPECT_FALSE(std::filesystem::exists(temp_path)); // temp removed on ResolvedFile destruction
}

TEST(AriadneUri, HttpHandlerFetchesOverLocalhost) {
  if (!have_http_uri_handler())
    GTEST_SKIP() << "libcvc built without libcurl (http handler is a stub)";
  cvc::app app;
  OneShotHttpServer server("hello-over-http");
  register_http_uri_handler(app);
  EXPECT_TRUE(has_uri_handler(app, "http"));
  EXPECT_TRUE(has_uri_handler(app, "https"));
  EXPECT_TRUE(has_uri_store_handler(app, "http")); // the write side registers alongside the reader
  EXPECT_TRUE(has_uri_store_handler(app, "https"));
  const std::string url = "http://127.0.0.1:" + std::to_string(server.port()) + "/x";
  UriResult r = resolve(app, url);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.content, "hello-over-http");
  EXPECT_FALSE(r.canonical.empty());
}

TEST(AriadneUri, HttpFetchFailureIsAnErrorNotACrash) {
  if (!have_http_uri_handler())
    GTEST_SKIP() << "libcvc built without libcurl (http handler is a stub)";
  cvc::app app;
  register_http_uri_handler(app);
  // Port 1 has nothing listening -> connection refused -> a clean error, never a throw/crash.
  UriResult r = resolve(app, "http://127.0.0.1:1/nope");
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("http fetch"), std::string::npos);
}

TEST(AriadneModularity, ImportUnitsOverHttp) {
  SKIP_WITHOUT_YAML();
  if (!have_http_uri_handler())
    GTEST_SKIP() << "libcvc built without libcurl (http handler is a stub)";
  cvc::app app;
  // A units library served over http, imported through the full §13 resolver.
  OneShotHttpServer server("units:\n  http_ctl: { text: FromHttp }\n");
  register_http_uri_handler(app);
  const std::string url = "http://127.0.0.1:" + std::to_string(server.port()) + "/lib.ari";
  LoadResult r =
      load_string(app, "import: " + url +
                           "\nwindows:\n  - window: W\n    children:\n      - include: http_ctl\n");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(find(r.root, Kind::Text, "FromHttp"), nullptr); // the http-served unit expanded
}

TEST(AriadneUri, HttpResolveSendsProviderAuthHeader) {
  if (!have_http_uri_handler())
    GTEST_SKIP() << "libcvc built without libcurl (http handler is a stub)";
  cvc::app app;
  CapturingHttpServer server("body-back");
  register_http_uri_handler(app);
  // The host injects an Authorization header out-of-band (never from the .ari doc), keyed on URL.
  set_http_options_provider(app, [](const std::string &url, bool for_write) {
    EXPECT_FALSE(for_write) << "a resolve() is a read";
    EXPECT_NE(url.find("/secret"), std::string::npos); // keyed on the request URL
    HttpRequestOptions o;
    o.headers.push_back("Authorization: Bearer read-token");
    return o;
  });
  const std::string url = "http://127.0.0.1:" + std::to_string(server.port()) + "/secret";
  UriResult r = resolve(app, url);
  const std::string req = server.take_request();
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.content, "body-back");
  EXPECT_EQ(req.rfind("GET ", 0), 0u); // the read stays a GET
  EXPECT_NE(req.find("Authorization: Bearer read-token"), std::string::npos);
}

TEST(AriadneUri, HttpStorePutsBodyWithAuthHeader) {
  if (!have_http_uri_handler())
    GTEST_SKIP() << "libcvc built without libcurl (http handler is a stub)";
  cvc::app app;
  CapturingHttpServer server("stored");
  register_http_uri_handler(app);
  set_http_options_provider(app, [](const std::string &, bool for_write) {
    EXPECT_TRUE(for_write) << "a store() is a write";
    HttpRequestOptions o;
    o.headers.push_back("Authorization: Bearer write-token");
    return o;
  });
  const std::string url = "http://127.0.0.1:" + std::to_string(server.port()) + "/save";
  // A body with an embedded NUL proves the size-before-COPYPOSTFIELDS order (no strlen truncation).
  const std::string payload = std::string("PART-A\0PART-B", 13);
  StoreResult r = store(app, url, payload);
  const std::string req = server.take_request();
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_FALSE(r.canonical.empty());
  EXPECT_EQ(req.rfind("PUT ", 0), 0u); // store defaults to PUT
  EXPECT_NE(req.find("Authorization: Bearer write-token"), std::string::npos);
  // The provider gave no Content-Type, so the writer defaults a neutral one — NOT libcurl's POST
  // default of application/x-www-form-urlencoded (which would make a server form-parse the bytes).
  EXPECT_NE(req.find("Content-Type: application/octet-stream"), std::string::npos);
  EXPECT_EQ(req.find("application/x-www-form-urlencoded"), std::string::npos);
  const std::size_t body_at = req.find("\r\n\r\n");
  ASSERT_NE(body_at, std::string::npos);
  EXPECT_EQ(req.substr(body_at + 4), payload); // full body, embedded NUL and all
}

TEST(AriadneUri, HttpStoreProviderContentTypeWins) {
  if (!have_http_uri_handler())
    GTEST_SKIP() << "libcvc built without libcurl (http handler is a stub)";
  cvc::app app;
  CapturingHttpServer server("stored");
  register_http_uri_handler(app);
  set_http_options_provider(app, [](const std::string &, bool) {
    HttpRequestOptions o;
    o.headers.push_back(
        "Content-Type: application/json"); // an explicit type must not be overridden
    return o;
  });
  const std::string url = "http://127.0.0.1:" + std::to_string(server.port()) + "/save";
  StoreResult r = store(app, url, "{\"k\":1}");
  const std::string req = server.take_request();
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(req.find("Content-Type: application/json"), std::string::npos);
  EXPECT_EQ(req.find("application/octet-stream"), std::string::npos); // default not appended
}

TEST(AriadneUri, HttpStoreRefusesRedirect) {
  if (!have_http_uri_handler())
    GTEST_SKIP() << "libcvc built without libcurl (http handler is a stub)";
  cvc::app app;
  // A 307 preserves method+body across the hop; a write must NOT be re-sent to another origin. The
  // Location target never exists — the point is that the handler does not follow it.
  CapturingHttpServer server("", "HTTP/1.1 307 Temporary Redirect\r\nLocation: http://127.0.0.1:1/"
                                 "moved\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
  register_http_uri_handler(app);
  const std::string url = "http://127.0.0.1:" + std::to_string(server.port()) + "/save";
  StoreResult r = store(app, url, "PAYLOAD");
  (void)server.take_request();
  EXPECT_FALSE(r.ok); // a 3xx on a write is an error, not a silent success
  EXPECT_NE(r.error.find("redirect"), std::string::npos);
}

TEST(AriadneUri, HttpResolveWithAuthDoesNotFollowRedirect) {
  if (!have_http_uri_handler())
    GTEST_SKIP() << "libcvc built without libcurl (http handler is a stub)";
  cvc::app app;
  // A credentialed read must not follow a redirect (the auth header would cross an origin).
  CapturingHttpServer server("", "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:1/"
                                 "elsewhere\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
  register_http_uri_handler(app);
  set_http_options_provider(app, [](const std::string &, bool) {
    HttpRequestOptions o;
    o.headers.push_back(
        "X-Api-Key: secret"); // a custom auth header libcurl would NOT strip on redirect
    return o;
  });
  const std::string url = "http://127.0.0.1:" + std::to_string(server.port()) + "/data";
  UriResult r = resolve(app, url);
  (void)server.take_request();
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("redirect"), std::string::npos);
}

TEST(AriadneUri, HttpStoreHonorsPostMethodOverride) {
  if (!have_http_uri_handler())
    GTEST_SKIP() << "libcvc built without libcurl (http handler is a stub)";
  cvc::app app;
  CapturingHttpServer server("posted");
  register_http_uri_handler(app);
  set_http_options_provider(app, [](const std::string &, bool) {
    HttpRequestOptions o;
    o.method = "POST"; // an RPC-style store endpoint
    return o;
  });
  const std::string url = "http://127.0.0.1:" + std::to_string(server.port()) + "/rpc";
  StoreResult r = store(app, url, "RPCPAYLOAD");
  const std::string req = server.take_request();
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(req.rfind("POST ", 0), 0u); // method override honoured
  const std::size_t body_at = req.find("\r\n\r\n");
  ASSERT_NE(body_at, std::string::npos);
  EXPECT_EQ(req.substr(body_at + 4), "RPCPAYLOAD");
}

TEST(AriadneUri, ResolveToFileExtractsExtFromFinalSegmentOnly) {
  cvc::app app;
  register_uri_handler(app, "memseg", [](const Uri &u, const std::string &) {
    return UriResult{true, "BODY", "memseg:" + u.path, std::string()};
  });
  // Last '.' precedes the final '/': the ext must NOT capture "/…", which would put the temp file
  // in a nonexistent subdir and fail the open. Success (ok) is the discriminating check.
  ResolvedFile a = resolve_to_file(app, "memseg://host/data.v2/model");
  ASSERT_TRUE(a.ok) << a.error;
  EXPECT_TRUE(std::filesystem::exists(a.path));
  // A real final-segment extension is preserved.
  ResolvedFile b = resolve_to_file(app, "memseg://host/x/model.obj");
  ASSERT_TRUE(b.ok) << b.error;
  EXPECT_GE(b.path.size(), 4u);
  EXPECT_EQ(b.path.substr(b.path.size() - 4), ".obj");
}

TEST(AriadneUri, ResolveToFileHonorsRegisteredFileOverride) {
  cvc::app app;
  register_uri_handler(app, "file", [](const Uri &u, const std::string &) {
    return UriResult{true, "OVERRIDDEN-BYTES", "file:override:" + u.path, std::string()};
  });
  ResolvedFile rf = resolve_to_file(app, "file://whatever.off");
  ASSERT_TRUE(rf.ok) << rf.error;
  std::ifstream in(rf.path, std::ios::binary);
  std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  EXPECT_EQ(content, "OVERRIDDEN-BYTES"); // went through the override -> temp bridge, not in-place
}

TEST(AriadneUri, StoreFileWritesAndResolvesBack) {
  cvc::app app;
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_store_test");
  fs::create_directories(dir);
  const std::string path = (dir / "out.json").string();
  EXPECT_TRUE(has_uri_store_handler(app, "file"));
  const StoreResult s = store(app, path, "STORED-BYTES");
  ASSERT_TRUE(s.ok) << s.error;
  EXPECT_FALSE(s.canonical.empty());
  const UriResult r = resolve(app, path); // round-trips through the read side
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.content, "STORED-BYTES");
  std::error_code ec;
  fs::remove(path, ec);
}

TEST(AriadneUri, StoreFileAtomicallyOverwrites) {
  cvc::app app;
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_store_test");
  fs::create_directories(dir);
  const std::string path = (dir / "ow.json").string();
  ASSERT_TRUE(store(app, path, "first").ok);
  ASSERT_TRUE(store(app, path, "second-longer").ok); // rename-over replaces atomically
  const UriResult r = resolve(app, path);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.content, "second-longer"); // fully replaced, no residue of "first"
  std::error_code ec;
  fs::remove(path, ec);
}

TEST(AriadneUri, StoreToDirectoryErrors) {
  cvc::app app;
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_store_test");
  fs::create_directories(dir);
  const StoreResult s = store(app, dir.string(), "x");
  EXPECT_FALSE(s.ok);
  EXPECT_NE(s.error.find("directory"), std::string::npos);
}

TEST(AriadneUri, StoreUnknownSchemeErrors) {
  cvc::app app;
  EXPECT_FALSE(has_uri_store_handler(app, "nostore"));
  const StoreResult s = store(app, "nostore://x", "y");
  EXPECT_FALSE(s.ok);
  EXPECT_NE(s.error.find("no store handler"), std::string::npos);
}

TEST(AriadneUri, StoreFileRejectsOversize) {
  cvc::app app;
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_store_test");
  fs::create_directories(dir);
  const std::string path = (dir / "big.bin").string();
  const std::string big(17u * 1024u * 1024u, 'x'); // > the 16 MiB cap
  const StoreResult s = store(app, path, big);
  EXPECT_FALSE(s.ok); // rejected up front (symmetric with the read cap), so it can't become
  EXPECT_NE(s.error.find("exceeds"), std::string::npos); // a file the read side could not load
  EXPECT_FALSE(fs::exists(path));                        // nothing written
}

TEST(AriadneUri, ConfigurableStoreCap) {
  cvc::app app;
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_store_test");
  fs::create_directories(dir);
  const std::string path = (dir / "cap.bin").string();
  set_store_file_byte_cap(app, 8);
  EXPECT_EQ(store_file_byte_cap(app), 8u);
  EXPECT_FALSE(store(app, path, "123456789").ok); // 9 > 8 -> rejected
  EXPECT_TRUE(store(app, path, "12345678").ok);   // 8 == cap -> ok
  set_store_file_byte_cap(app, 0);                // 0 = unlimited
  EXPECT_TRUE(store(app, path, std::string(1000, 'x')).ok);
  std::error_code ec;
  fs::remove(path, ec);
}

TEST(AriadneUri, ConfigurableResolveCap) {
  cvc::app app;
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_store_test");
  fs::create_directories(dir);
  const std::string path = (dir / "rcap.bin").string();
  set_store_file_byte_cap(app, 0); // unlimited store so the write itself is not what fails
  ASSERT_TRUE(store(app, path, "0123456789").ok); // 10 bytes on disk
  set_resolve_file_byte_cap(app, 4);
  UriResult r = resolve(app, path);
  EXPECT_FALSE(r.ok); // 10 > the 4-byte read cap
  EXPECT_NE(r.error.find("read cap"), std::string::npos);
  set_resolve_file_byte_cap(app, 0); // unlimited
  EXPECT_TRUE(resolve(app, path).ok);
  std::error_code ec;
  fs::remove(path, ec);
}

TEST(AriadneUri, OkHandlerWithEmptyCanonicalFallsBackToRawUri) {
  cvc::app app;
  // resolve() enforces the UriResult invariant: an ok result always has a non-empty canonical
  // (the dedup/cycle key), so a handler that forgets to set one cannot collapse the guard.
  register_uri_handler(app, "emptycanon", [](const Uri &, const std::string &) {
    return UriResult{true, "body", std::string(), std::string()};
  });
  UriResult r = resolve(app, "emptycanon://foo");
  ASSERT_TRUE(r.ok);
  EXPECT_EQ(r.canonical, "emptycanon://foo");
}

TEST(AriadneUri, ThrowingHandlerIsContainedNotPropagated) {
  cvc::app app;
  register_uri_handler(app, "boom", [](const Uri &, const std::string &) -> UriResult {
    throw std::runtime_error("kaboom");
  });
  UriResult r = resolve(app, "boom://x"); // must not escape the UriResult boundary
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("kaboom"), std::string::npos);
}

TEST(AriadneStateUri, ValueChannelResolvesNodeValue) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("ui.libs.controls").value(std::string("hello-from-state"));
  register_state_uri_handler(app);
  UriResult r = resolve(app, "state://ui.libs.controls?value");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.content, "hello-from-state");
  EXPECT_FALSE(r.canonical.empty());
  UriResult bare = resolve(app, "state://ui.libs.controls"); // no query defaults to ?value
  ASSERT_TRUE(bare.ok) << bare.error;
  EXPECT_EQ(bare.content, "hello-from-state");
}

TEST(AriadneStateUri, TransparentLinkAliasCollapsesToTargetCanonical) {
  // An alias (transparent link) and its target hold identical content; their canonicals must
  // match too, so the loader's import dedup collapses the two spellings into one library.
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("libs.forms").value(std::string("units:\n  u: { text: X }\n"));
  root("libs.alias").linkTo("libs.forms", cvc::state::link_mode::transparent);
  register_state_uri_handler(app);
  UriResult a = resolve(app, "state://libs.alias");
  UriResult t = resolve(app, "state://libs.forms");
  ASSERT_TRUE(a.ok) << a.error;
  ASSERT_TRUE(t.ok) << t.error;
  EXPECT_EQ(a.content, t.content);     // the link follows through to the target's value
  EXPECT_EQ(a.canonical, t.canonical); // and the canonical follows too -> they dedup as one
}

TEST(AriadneStateUri, MissingNodeErrors) {
  cvc::app app;
  register_state_uri_handler(app);
  UriResult r = resolve(app, "state://does.not.exist");
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("not found"), std::string::npos);
}

TEST(AriadneStateUri, ChildrenChannelUnsupported) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("g.mesh").value(std::string("v"));
  register_state_uri_handler(app);
  // ?value and ?data are served (see other tests); ?children still needs a richer handler.
  UriResult c = resolve(app, "state://g.mesh?children");
  EXPECT_FALSE(c.ok);
  EXPECT_NE(c.error.find("?children"), std::string::npos);
}

TEST(AriadneStateUri, UnregisterRemovesHandler) {
  cvc::app app;
  register_state_uri_handler(app);
  EXPECT_TRUE(has_uri_handler(app, "state"));
  unregister_uri_handler(app, "state");
  EXPECT_FALSE(has_uri_handler(app, "state"));
  UriResult r = resolve(app, "state://x");
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("no handler"), std::string::npos);
  unregister_uri_store_handler(app,
                               "state"); // also drop the write handler so its root can't dangle
}

TEST(AriadneStateUri, StoreWritesNodeValueAndRoundTrips) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  register_state_uri_handler(app);
  EXPECT_TRUE(has_uri_store_handler(app, "state"));
  const StoreResult s = store(app, "state://cfg.theme?value", "dark");
  ASSERT_TRUE(s.ok) << s.error;
  EXPECT_EQ(root("cfg.theme").value(), "dark"); // wrote (and created) the node
  const UriResult r = resolve(app, "state://cfg.theme");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.content, "dark"); // read back through the read handler
}

TEST(AriadneStateUri, StoreAndResolveDataChannel) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  register_state_uri_handler(app);
  const StoreResult s = store(app, "state://blob.x?data", "BINARY-ISH");
  ASSERT_TRUE(s.ok) << s.error;
  const UriResult r =
      resolve(app, "state://blob.x?data"); // ?data round-trips through the data channel
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.content, "BINARY-ISH");
}

TEST(AriadneStateUri, StoreThroughNonWritableTransparentLinkRoundTrips) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("libs.forms").value(std::string("orig"));
  // A DEFAULT transparent link is NOT writable — value()'s write-routing would shadow a store on
  // the link node, but the read follows through, so store must write the effective target too.
  root("libs.alias").linkTo("libs.forms", cvc::state::link_mode::transparent);
  register_state_uri_handler(app);
  const StoreResult s = store(app, "state://libs.alias?value", "NEW");
  ASSERT_TRUE(s.ok) << s.error;
  const UriResult r = resolve(app, "state://libs.alias?value");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.content, "NEW");                  // read-back through the link sees the stored bytes
  EXPECT_EQ(root("libs.forms").value(), "NEW"); // the store reached the effective target
  EXPECT_EQ(s.canonical, r.canonical);          // and store/resolve report the same canonical
}

TEST(AriadneStateUri, SyncResolverCapsFromState) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("sys.ariadne.resolver.read_cap_bytes").value(std::string("100"));
  root("sys.ariadne.resolver.store_cap_bytes").value(std::string("200"));
  sync_resolver_caps_from_state(app);
  EXPECT_EQ(resolve_file_byte_cap(app), 100u);
  EXPECT_EQ(store_file_byte_cap(app), 200u);
  // A non-numeric (or missing/empty) node leaves that cap unchanged — a typo can't zero the cap.
  root("sys.ariadne.resolver.read_cap_bytes").value(std::string("oops"));
  sync_resolver_caps_from_state(app);
  EXPECT_EQ(resolve_file_byte_cap(app), 100u);
  // std::stoull is lenient: it would silently take "16MiB" as 16 and WRAP "-1" to ~16 EiB. Both are
  // rejected (whole-string + sign-free), so a fat-fingered human size can neither shrink the cap to
  // a few bytes (rejecting every fragment) nor uncap the OOM guard. Cap stays at its last good 100.
  for (const char *typo : {"16MiB", "10MB", "1,048,576", "-1", "  -5", "0x10", "16 "}) {
    root("sys.ariadne.resolver.read_cap_bytes").value(std::string(typo));
    sync_resolver_caps_from_state(app);
    EXPECT_EQ(resolve_file_byte_cap(app), 100u) << "malformed cap should be ignored: " << typo;
  }
  // A clean, complete decimal still applies — including "0" (unlimited).
  root("sys.ariadne.resolver.read_cap_bytes").value(std::string("0"));
  sync_resolver_caps_from_state(app);
  EXPECT_EQ(resolve_file_byte_cap(app), 0u);
}

TEST(AriadneStateUri, UnregisterRemovesBothReadAndWrite) {
  cvc::app app;
  register_state_uri_handler(app);
  EXPECT_TRUE(has_uri_handler(app, "state"));
  EXPECT_TRUE(has_uri_store_handler(app, "state"));
  unregister_state_uri_handler(app);
  EXPECT_FALSE(has_uri_handler(app, "state"));
  EXPECT_FALSE(has_uri_store_handler(app, "state"));
}

TEST(AriadneStateIo, SaveRestoreRoundTripsViaFile) {
  namespace fs = std::filesystem;
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("doc.title").value(std::string("Hello"));
  root("doc.n").value(std::string("42"));
  TempFiles tmp;
  const std::string path = tmp.add("ariadne_state_io.json").string();
  std::string err;
  ASSERT_TRUE(save_state(app, root("doc"), path, &err)) << err; // serializes keys "title"/"n"
  // Restore into the same node of a FRESH app — the relative paths reconstruct there (nested
  // children survive the round-trip, exercising the #430 ptree deserialize fix).
  cvc::app app2;
  cvc::state &root2 = cvc::state::instance(app2);
  ASSERT_TRUE(restore_state(app2, root2("doc"), path, &err)) << err;
  EXPECT_EQ(root2("doc.title").value(), "Hello");
  EXPECT_EQ(root2("doc.n").value(), "42");
  std::error_code ec;
  fs::remove(path, ec);
}

TEST(AriadneStateIo, SaveRestoreRoundTripsViaStateScheme) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  register_state_uri_handler(app);
  root("cfg.color").value(std::string("red"));
  std::string err;
  // Snapshot the cfg subtree onto a state node (its JSON text lives on backup's value channel).
  ASSERT_TRUE(save_state(app, root("cfg"), "state://backup?value", &err)) << err;
  root("cfg.color").value(std::string("green")); // mutate after the snapshot
  // Restore into cfg reverts cfg.color — a full round-trip through state:// store+resolve.
  ASSERT_TRUE(restore_state(app, root("cfg"), "state://backup?value", &err)) << err;
  EXPECT_EQ(root("cfg.color").value(), "red");
  // Restoring into another node copies the saved subtree there.
  ASSERT_TRUE(restore_state(app, root("cfg_copy"), "state://backup?value", &err)) << err;
  EXPECT_EQ(root("cfg_copy.color").value(), "red");
}

TEST(AriadneModularity, ImportUnitsFromAnotherFile) {
  SKIP_WITHOUT_YAML();
  // A reusable LIBRARY of units in one file, imported + used from another.
  write_temp_ari("lib.ari", R"(
units:
  labeled:
    slider_int: "{label}"
    bind: "{path}"
    lo: 0
    hi: 100
)");
  const std::string main = write_temp_ari("main.ari", R"(
import: lib.ari
windows:
  - window: W
    children:
      - include: labeled
        args: { label: Agents, path: demo.agents }
)");
  LoadResult r = fresh_load_file(main); // relative import resolves against main.ari's directory
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *s = find(r.root, Kind::SliderInt, "Agents");
  ASSERT_NE(s, nullptr);
  EXPECT_EQ(s->bind, "demo.agents"); // the library unit expanded with this program's args
}

TEST(AriadneModularity, ImportCycleTerminates) {
  SKIP_WITHOUT_YAML();
  // a imports b, b imports a — the resolved-path cycle guard must terminate, and both
  // libraries' units must still be available.
  const std::string a = write_temp_ari("a.ari", R"(
import: b.ari
units:
  ua: { text: fromA }
windows:
  - window: W
    children:
      - include: ub
)");
  write_temp_ari("b.ari", R"(
import: a.ari
units:
  ub: { text: fromB }
)");
  LoadResult r = fresh_load_file(a);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(find(r.root, Kind::Text, "fromB"), nullptr); // b's unit reached through the cycle
}

TEST(AriadneModularity, ImportOfADirectoryWarnsNotFatal) {
  SKIP_WITHOUT_YAML();
  // A directory-valued import must degrade to a warning (the file handler rejects it cleanly),
  // never abort the whole document load with a fatal error.
  const std::string probe = write_temp_ari("dir_import_probe.txt", "x");
  const std::string dir = std::filesystem::path(probe).parent_path().string();
  const std::string main = write_temp_ari("main_dir_import.ari", "import: '" + dir +
                                                                     "'\n"
                                                                     "windows:\n"
                                                                     "  - window: W\n"
                                                                     "    children: []\n");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error; // NOT fatal
  EXPECT_TRUE(has_warning(r, "could not be resolved"));
}

TEST(AriadneModularity, ImportUnitsFromAStateNode) {
  SKIP_WITHOUT_YAML();
  // A reusable units LIBRARY living in the state tree (its .ari text on a node's value
  // channel), imported through the full §13 resolver via the state:// handler.
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("ui.libs.forms")
      .value(std::string("units:\n"
                         "  labeled:\n"
                         "    text: \"{label}\"\n"));
  register_state_uri_handler(app);
  LoadResult r = load_string(app, R"(
import: state://ui.libs.forms
windows:
  - window: W
    children:
      - include: labeled
        args: { label: FromState }
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(find(r.root, Kind::Text, "FromState"), nullptr);
}

TEST(AriadneModularity, DeepImportChainIsDepthCapped) {
  SKIP_WITHOUT_YAML();
  // A linear chain of DISTINCT libraries (f0 imports f1 imports … imports fN) recurses one C++
  // frame per link; the dedup set never trips (all distinct). The depth cap must stop it with a
  // warning, not a stack overflow. N exceeds kMaxImportDepth (32).
  const int N = 40;
  std::string f0;
  for (int i = 0; i <= N; ++i) {
    std::string content;
    if (i < N)
      content += "import: f" + std::to_string(i + 1) + ".ari\n";
    content += "units:\n  u" + std::to_string(i) + ": { text: T" + std::to_string(i) + " }\n";
    const std::string p = write_temp_ari("f" + std::to_string(i) + ".ari", content);
    if (i == 0)
      f0 = p;
  }
  LoadResult r = fresh_load_file(f0);
  ASSERT_TRUE(r.ok) << r.error; // capped, not crashed
  EXPECT_TRUE(has_warning(r, "maximum depth"));
}

TEST(AriadneModularity, ImportUnknownSchemeWarns) {
  SKIP_WITHOUT_YAML();
  // A scheme with no registered handler (no state/http installed) is surfaced, not fatal.
  LoadResult r = fresh_load(R"(
import: state://ui.libs.controls?value
windows:
  - window: W
    children: []
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "could not be resolved"));
}

TEST(AriadneModularity, FanOutBombIsRefusedNotExploded) {
  SKIP_WITHOUT_YAML();
  // A unit that includes itself N times would be N^depth expansions under a depth cap; the
  // name-based guard refuses re-entry, so this terminates immediately.
  LoadResult r = fresh_load(R"(
units:
  bomb:
    group:
    children:
      - include: bomb
      - include: bomb
      - include: bomb
windows:
  - window: W
    children:
      - include: bomb
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "recursive unit"));
}

TEST(AriadneMount, LoadMountsFragmentAsScopedModule) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("panel.ari", R"(
root:
  - slider_int: "{title}"
    bind: level
    lo: 0
    hi: 10
)");
  const std::string main = write_temp_ari("main_load.ari", R"(
windows:
  - window: W
    children:
      - load: panel.ari
        as: rf
        args: { title: Range }
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  // The fragment's widget mounted, with its arg substituted and its BARE bind kept (the Runtime
  // scopes it at the sub-prefix — proven in the runtime test).
  const Widget *s = find(r.root, Kind::SliderInt, "Range");
  ASSERT_NE(s, nullptr);
  EXPECT_EQ(s->bind, "level");
  // A scoped wrapper carries includes.<as>.
  const Widget *scoped = find_scope(r.root, "includes.rf");
  ASSERT_NE(scoped, nullptr);
}

// §5.25 a loaded document's name as an application: its meta.name, else its mount id.
// transfix/libcvc#1683: a fragment's relay: block. A load: module's is not joined (its document
// holds the relay), and says so, where it was dropped without a word.
TEST(AriadneMount, ALoadModulesRelayBlockWarns) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("relay_module.ari", R"(
relay:
  subscribe: [svc]
root:
  - text: module
)");
  const std::string main = write_temp_ari("main_relay_module.ari", R"(
root:
  - load: relay_module.ari
    as: m
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *scoped = find_scope(r.root, "includes.m");
  ASSERT_NE(scoped, nullptr);
  EXPECT_EQ(scoped->relay, nullptr);
  EXPECT_TRUE(
      std::any_of(r.warnings.begin(), r.warnings.end(),
                  [](const std::string &w) {
                    return w.find("relay: block is joined only when it opens as an application") !=
                           std::string::npos;
                  }))
      << "warnings: " << r.warnings.size();
}

TEST(AriadneMount, ALoadedDocumentIsNamedByItsMeta) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("named_app.ari", "meta: { name: FE Lab, min_libcvc: \"3.4.0\" }\n"
                                  "menubar:\n  - menu: Mesh\n");
  write_temp_ari("unnamed_app.ari", "menubar:\n  - menu: Mesh\n");
  const std::string main = write_temp_ari("main_apps.ari", R"(
root:
  - load: named_app.ari
    as: fe
  - load: unnamed_app.ari
    as: other
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *fe = find_scope(r.root, "includes.fe");
  ASSERT_NE(fe, nullptr);
  EXPECT_EQ(fe->app_name, "FE Lab");
  const Widget *other = find_scope(r.root, "includes.other");
  ASSERT_NE(other, nullptr);
  EXPECT_EQ(other->app_name, "other");
}

// ARIADNE_SHELL.md 4.9 (SH19) a menu's role: app is read; another role warns and is ignored.
TEST(AriadneMount, AMenusRoleAppIsRead) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("meta: { min_libcvc: \"4.0.0\" }\nmenubar:\n"
                            "  - menu: Lab\n    role: app\n    items: [ { menu_item: A, on: a } ]\n"
                            "  - menu: Other\n    items: [ { menu_item: B, on: b } ]\n");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *lab = find(r.root, Kind::Menu, "Lab");
  ASSERT_NE(lab, nullptr);
  EXPECT_TRUE(lab->app_role);
  EXPECT_FALSE(find(r.root, Kind::Menu, "Other")->app_role);
  EXPECT_TRUE(loader_warnings(r).empty());
  LoadResult bad = fresh_load("menubar:\n  - menu: Lab\n    role: main\n");
  ASSERT_TRUE(bad.ok) << bad.error;
  EXPECT_TRUE(has_warning(bad, "role: 'main' is not a role")) << bad.warnings.size();
  EXPECT_FALSE(find(bad.root, Kind::Menu, "Lab")->app_role);
}

// §5.25 a load:'s own name: (a key or an expression, `{i}` its instance) is kept for the Runtime
// to work out; and a repeated mount whose module repeats widgets of its own is not a nested
// repeat (the module's {i} is its own), so it loads without that warning.
TEST(AriadneMount, ALoadsNameIsKeptAndARepeatedMountIsNotANestedRepeat) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("site_app.ari", "meta: { name: Site, min_libcvc: \"3.4.0\" }\n"
                                 "menubar:\n  - menu_item: Home\n    on: (state-set \"h\" 1)\n"
                                 "root:\n  - type: group\n    repeat: (int 2)\n"
                                 "    children: [ { text: \"row {i}\" } ]\n");
  const std::string main = write_temp_ari("main_named_sites.ari", R"(
meta: { min_libcvc: "3.4.0" }
root:
  - load: site_app.ari
    as: site
    repeat: (int 2)
    name: slots.{i}.name
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *site = find_scope(r.root, "includes.site");
  ASSERT_NE(site, nullptr);
  EXPECT_EQ(site->app_name, "Site");
  EXPECT_EQ(site->app_name_bind, "slots.{i}.name");
  for (const std::string &w : r.warnings)
    EXPECT_EQ(w.find("nested 'repeat'"), std::string::npos) << w;
}

// §3 repeat: {children: key} on a load: — the key on the wrapper, flagged, and the mount id
// "{key}" kept for each child's instance to fill in (as its holes and its name: are), with no
// warning. The schema takes the map form on any widget.
TEST(AriadneMount, ARepeatOverAKeysChildrenKeepsItsTokensForEachChild) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("keyed_site.ari", "needs: session\n"
                                   "root: [ { text: \"site\", bind: session.host } ]\n");
  const std::string main = write_temp_ari("main_keyed_sites.ari", R"(
meta: { min_libcvc: "4.0.10" }
root:
  - load: keyed_site.ari
    as: "{key}"
    repeat: {children: sites}
    name: sites.{key}.title
    link:
      session: {to: "sessions.{key}", mode: rw}
  - text: "{i} {key}"
    repeat: {children: sites}
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front();
  EXPECT_TRUE(r.schema_issues.empty()) << r.schema_issues.front().text();
  const Widget *site = find_scope(r.root, "includes.{key}");
  ASSERT_NE(site, nullptr);
  EXPECT_EQ(site->repeat, "sites");
  EXPECT_TRUE(site->repeat_children);
  EXPECT_EQ(site->app_name, "{key}") << "named by its child, with no meta.name";
  EXPECT_EQ(site->app_name_bind, "sites.{key}.title");
  ASSERT_EQ(site->links.size(), 1u);
  EXPECT_EQ(site->links[0].target, "sessions.{key}");
  EXPECT_TRUE(site->links[0].writable);
  bool row = false;
  for (const Widget &c : r.root.children)
    row = row || (c.label == "{i} {key}" && c.repeat == "sites" && c.repeat_children);
  EXPECT_TRUE(row) << "a plain widget takes it too";
}

// What a repeat: map can get wrong: an expression or no key (not repeated), another key (warned
// and ignored), and a mount id's {key} with no repeat: {children:} to fill it in (taken
// literally). The schema reports the map's unknown key.
TEST(AriadneMount, ARepeatOverChildrenThatIsMalformedWarns) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  LoadResult r = load_string(app, R"(
root:
  - text: a
    repeat: {children: (state-children "sites")}
  - text: b
    repeat: {}
  - text: c
    repeat: {children: sites, by: name}
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "takes a state key, not an expression")) << r.warnings.front();
  EXPECT_TRUE(has_warning(r, "needs a state key"));
  EXPECT_TRUE(has_warning(r, "unknown key 'by'"));
  ASSERT_EQ(r.root.children.size(), 3u);
  EXPECT_TRUE(r.root.children[0].repeat.empty());
  EXPECT_TRUE(r.root.children[1].repeat.empty());
  EXPECT_EQ(r.root.children[2].repeat, "sites");
  EXPECT_TRUE(has_schema_issue(r, "/root/2/repeat"));

  write_temp_ari("keyed_lone.ari", "root: [ { text: hi } ]\n");
  const std::string main = write_temp_ari("main_keyed_lone.ari", R"(
root:
  - load: keyed_lone.ari
    as: "{key}"
  - load: keyed_lone.ari
    as: "slot{i}"
    repeat: 2
)");
  LoadResult m = fresh_load_file(main);
  ASSERT_TRUE(m.ok) << m.error;
  EXPECT_TRUE(has_warning(m, "only a repeat: {children: key} fills in")) << m.warnings.front();
  EXPECT_NE(find_scope(m.root, "includes._key_"), nullptr) << "taken literally";
  EXPECT_NE(find_scope(m.root, "includes.slot{i}"), nullptr) << "a count fills in its {i}";
}

TEST(AriadneMount, LoadDefaultsMountIdFromBasename) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("gauge.ari", "root: [ { text: hi } ]\n");
  const std::string main = write_temp_ari("main_default_as.ari", R"(
windows:
  - window: W
    children:
      - load: gauge.ari
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(find_scope(r.root, "includes.gauge"), nullptr); // basename, extension stripped
}

TEST(AriadneMount, LoadUnitsAreIsolatedFromHost) {
  SKIP_WITHOUT_YAML();
  // The fragment defines + uses its OWN unit; the host must NOT see it (module boundary).
  write_temp_ari("lib_panel.ari", R"(
units:
  knob: { slider_int: Knob, bind: k, lo: 0, hi: 4 }
root:
  - include: knob
)");
  const std::string main = write_temp_ari("main_iso.ari", R"(
windows:
  - window: W
    children:
      - load: lib_panel.ari
        as: p
      - include: knob        # the host cannot see the fragment's unit
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(find(r.root, Kind::SliderInt, "Knob"), nullptr); // the fragment expanded its own unit
  EXPECT_TRUE(has_warning(r, "unknown unit 'knob'"));        // the host's include did not
}

TEST(AriadneMount, LoadParsesLinkHoles) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("linked_panel.ari", "root: [ { text: hi } ]\n");
  const std::string main = write_temp_ari("main_link.ari", R"(
windows:
  - window: W
    children:
      - load: linked_panel.ari
        as: rf
        link:
          theme: /ui.theme
          fleet: { to: shared.fleet, mode: ro }
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *m = find_scope(r.root, "includes.rf");
  ASSERT_NE(m, nullptr);
  ASSERT_EQ(m->links.size(), 2u);
  const LinkHole *theme = nullptr;
  const LinkHole *fleet = nullptr;
  for (const LinkHole &h : m->links) {
    if (h.name == "theme")
      theme = &h;
    if (h.name == "fleet")
      fleet = &h;
  }
  ASSERT_NE(theme, nullptr);
  EXPECT_EQ(theme->target, "/ui.theme");
  EXPECT_TRUE(theme->writable); // scalar form defaults rw
  ASSERT_NE(fleet, nullptr);
  EXPECT_EQ(fleet->target, "shared.fleet");
  EXPECT_FALSE(fleet->writable); // mode: ro
}

TEST(AriadneMount, LinkModeFailsClosed) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("fc_panel.ari", "root: [ { text: x } ]\n");
  const std::string main = write_temp_ari("main_fc.ari", R"(
windows:
  - window: W
    children:
      - load: fc_panel.ari
        as: rf
        link:
          a: { to: p.a, mode: readonly }
          b: { to: p.b }
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *m = find_scope(r.root, "includes.rf");
  ASSERT_NE(m, nullptr);
  const LinkHole *a = nullptr, *b = nullptr;
  for (const LinkHole &h : m->links) {
    if (h.name == "a")
      a = &h;
    if (h.name == "b")
      b = &h;
  }
  ASSERT_NE(a, nullptr);
  EXPECT_FALSE(a->writable); // an unrecognized mode ('readonly') fails CLOSED to read-only
  ASSERT_NE(b, nullptr);
  EXPECT_FALSE(b->writable); // and so does a missing one (docs/ARIADNE.md §7.4)
  EXPECT_TRUE(has_warning(r, "link 'a' has unknown mode"));
  EXPECT_FALSE(has_warning(r, "link 'b'")); // a missing mode is no mistake: it means ro
}

TEST(AriadneMount, LinkNameLeadingSlashIsRejected) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("ls_panel.ari", "root: [ { text: x } ]\n");
  const std::string main = write_temp_ari("main_ls.ari", R"(
windows:
  - window: W
    children:
      - load: ls_panel.ari
        as: rf
        link:
          "/escape": /app.secret
          ok: p.val
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *m = find_scope(r.root, "includes.rf");
  ASSERT_NE(m, nullptr);
  ASSERT_EQ(m->links.size(), 1u); // the '/'-prefixed escape name was dropped
  EXPECT_EQ(m->links[0].name, "ok");
  EXPECT_TRUE(has_warning(r, "must not start with '/'"));
}

TEST(AriadneMount, LoadNonScalarInitWarns) {
  SKIP_WITHOUT_YAML();
  // A fragment's init: written as a list (a common mistake) is ignored WITH a warning, matching
  // the top-level document path — not silently dropped.
  write_temp_ari("bad_init_panel.ari",
                 "init: [ (state-set \"a\" \"1\") ]\nroot: [ { text: x } ]\n");
  const std::string main = write_temp_ari("main_bad_init.ari", R"(
windows:
  - window: W
    children:
      - load: bad_init_panel.ari
        as: rf
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "init: must be a scalar"));
}

TEST(AriadneMount, LoadNeedsPreflightWarnsOnUngranted) {
  SKIP_WITHOUT_YAML();
  // The fragment declares it needs two holes; the mount grants only one -> a warning names the
  // ungranted one, and the granted one is silent.
  write_temp_ari("needs_panel.ari", "needs: [theme, fleet]\nroot: [ { text: x } ]\n");
  const std::string main = write_temp_ari("main_needs.ari", R"(
windows:
  - window: W
    children:
      - load: needs_panel.ari
        as: rf
        link:
          theme: /ui.theme
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "needs link 'fleet'"));  // ungranted -> warned
  EXPECT_FALSE(has_warning(r, "needs link 'theme'")); // granted -> silent
}

TEST(AriadneMount, LoadTracksSourcesForHotReload) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("hr_lib.ari", "units:\n  u: { text: x }\n");
  write_temp_ari("hr_panel.ari", "root: [ { text: p } ]\n");
  const std::string main =
      write_temp_ari("hr_main.ari", "import: hr_lib.ari\n"
                                    "windows:\n  - window: W\n    children:\n"
                                    "      - load: hr_panel.ari\n        as: rf\n");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  const auto has_src = [&](const std::string &needle) {
    for (const std::string &s : r.sources)
      if (s.find(needle) != std::string::npos)
        return true;
    return false;
  };
  EXPECT_TRUE(has_src("hr_main.ari"));  // the main document
  EXPECT_TRUE(has_src("hr_lib.ari"));   // an imported library
  EXPECT_TRUE(has_src("hr_panel.ari")); // a mounted fragment
}

TEST(AriadneMount, SourcesChangedDetectsMtimeBump) {
  namespace fs = std::filesystem;
  const std::string p = write_temp_ari("hr_watch.ari", "root: []\n");
  std::vector<std::string> sources{p};
  std::map<std::string, std::int64_t> stamps;
  EXPECT_FALSE(sources_changed(sources, stamps)); // first sight = baseline, not a change
  EXPECT_FALSE(sources_changed(sources, stamps)); // still unchanged
  // Bump the mtime explicitly so the test is independent of filesystem timestamp granularity.
  const auto now = fs::last_write_time(p);
  fs::last_write_time(p, now + std::chrono::seconds(2));
  EXPECT_TRUE(sources_changed(sources, stamps));  // change detected
  EXPECT_FALSE(sources_changed(sources, stamps)); // stamp updated -> not reported again
  // A missing source is treated as unchanged (never throws).
  std::vector<std::string> missing{"/no/such/ariadne/file.ari"};
  std::map<std::string, std::int64_t> ms;
  EXPECT_FALSE(sources_changed(missing, ms));
}

TEST(AriadneMount, SourceStampsSeedTheHotReloadBaseline) {
  SKIP_WITHOUT_YAML();
  namespace fs = std::filesystem;
  const std::string main = write_temp_ari("ss_main.ari", "root: []\n");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_FALSE(r.source_stamps.empty()); // load-time mtimes captured
  // Seeding the poll with the LOAD-TIME stamps catches a change that happened after read but
  // before the first poll — which a fresh (first-sight = baseline) map would silently adopt.
  std::map<std::string, std::int64_t> stamps = r.source_stamps;
  const auto now = fs::last_write_time(main);
  fs::last_write_time(main, now + std::chrono::seconds(2));
  EXPECT_TRUE(sources_changed(r.sources, stamps));
}

TEST(AriadneMount, SourcesChangedPrunesRemovedSources) {
  const std::string a = write_temp_ari("prune_a.ari", "root: []\n");
  const std::string b = write_temp_ari("prune_b.ari", "root: []\n");
  std::map<std::string, std::int64_t> stamps;
  sources_changed({a, b}, stamps); // baseline both
  EXPECT_EQ(stamps.size(), 2u);
  sources_changed({a}, stamps); // b dropped from the graph
  EXPECT_EQ(stamps.size(), 1u); // its stamp is pruned (bounded growth; re-baseline if it returns)
  EXPECT_EQ(stamps.count(b), 0u);
}

TEST(AriadneMount, LoadMountCycleTerminates) {
  SKIP_WITHOUT_YAML();
  // a loads b loads a — the resolved-URI mount guard must terminate (warn), not recurse forever.
  const std::string a = write_temp_ari("cyc_a.ari", R"(
root:
  - load: cyc_b.ari
    as: b
)");
  write_temp_ari("cyc_b.ari", R"(
root:
  - load: cyc_a.ari
    as: a
)");
  LoadResult r = fresh_load_file(a);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "mount cycle"));
}

TEST(AriadneMount, LoadDuplicateMountIdIsDisambiguated) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("dup_panel.ari", "root: [ { text: x } ]\n");
  const std::string main = write_temp_ari("main_dup.ari", R"(
windows:
  - window: W
    children:
      - load: dup_panel.ari
        as: p
      - load: dup_panel.ari
        as: p
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(find_scope(r.root, "includes.p"), nullptr);   // first keeps the id
  EXPECT_NE(find_scope(r.root, "includes.p_2"), nullptr); // second disambiguated
  EXPECT_TRUE(has_warning(r, "duplicate mount id"));
}

TEST(AriadneMount, LoadStateSchemeDefaultMountIdKeepsDottedTail) {
  SKIP_WITHOUT_YAML();
  // A non-file scheme's path is a dotted IDENTITY, not a filename — the default mount id must
  // keep the whole tail, so two distinct state fragments do not collapse to one id.
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("libs.forms").value(std::string("root: [ { text: F } ]\n"));
  root("libs.panels").value(std::string("root: [ { text: P } ]\n"));
  register_state_uri_handler(app);
  LoadResult r = load_string(app, R"(
windows:
  - window: W
    children:
      - load: state://libs.forms
      - load: state://libs.panels
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(find_scope(r.root, "includes.libs_forms"), nullptr);
  EXPECT_NE(find_scope(r.root, "includes.libs_panels"), nullptr);
  EXPECT_FALSE(has_warning(r, "duplicate mount id")); // distinct tails -> no collision
}

TEST(AriadneMount, FailedMountDoesNotBurnItsMountId) {
  SKIP_WITHOUT_YAML();
  // A mount that fails to parse must not reserve its id, or a later valid sibling with the same
  // id would be spuriously disambiguated.
  write_temp_ari("bad_frag.ari", "root: *nope\n"); // undefined alias -> YAML parse error
  write_temp_ari("good_frag.ari", "root: [ { text: ok } ]\n");
  const std::string main = write_temp_ari("main_fail_id.ari", R"(
windows:
  - window: W
    children:
      - load: bad_frag.ari
        as: p
      - load: good_frag.ari
        as: p
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(find_scope(r.root, "includes.p"), nullptr);   // the good mount keeps `p`
  EXPECT_EQ(find_scope(r.root, "includes.p_2"), nullptr); // not bumped
  EXPECT_FALSE(has_warning(r, "duplicate mount id"));
}

TEST(AriadneMount, BranchingMountGraphIsAggregateCapped) {
  SKIP_WITHOUT_YAML();
  // A branching graph (each level mounts the next TWICE) would fan out 2^depth under only a
  // per-chain depth cap; the aggregate mount cap must stop it with a warning, not exponentially.
  const int D = 8; // 2^8 = 256 leaf mounts -> total attempts exceed kMaxMounts (256)
  std::string l0;
  for (int k = D; k >= 0; --k) {
    std::string content;
    if (k < D) {
      const std::string next = "L" + std::to_string(k + 1) + ".ari";
      content = "root:\n  - load: " + next + "\n    as: a\n  - load: " + next + "\n    as: b\n";
    } else {
      content = "root: [ { text: leaf } ]\n";
    }
    const std::string p = write_temp_ari("L" + std::to_string(k) + ".ari", content);
    if (k == 0)
      l0 = p;
  }
  LoadResult r = fresh_load_file(l0);
  ASSERT_TRUE(r.ok) << r.error; // bounded, not exponential
  EXPECT_TRUE(has_warning(r, "mount limit reached"));
}

TEST(AriadneReactive, RepeatParsedOntoWidget) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
windows:
  - window: W
    children:
      - text: "Item {i}"
        repeat: (int (state-get "n"))
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *t = find(r.root, Kind::Text);
  ASSERT_NE(t, nullptr);
  EXPECT_EQ(t->repeat, "(int (state-get \"n\"))");
  EXPECT_EQ(t->label, "Item {i}"); // template label kept verbatim; {i} substituted at emit
}

TEST(AriadneReactive, NestedRepeatWarnsUnsupported) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
windows:
  - window: W
    children:
      - group:
        repeat: (int 2)
        children:
          - checkbox: on
            bind: rows.{i}.on
            repeat: (int 3)
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "nested 'repeat'")); // single {i} index -> surfaced, not silent
}

TEST(AriadneReactive, TooltipParsedOntoWidget) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
windows:
  - window: W
    children:
      - button: Go
        on: go
        tooltip: "run the thing"
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *b = find(r.root, Kind::Button, "Go");
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(b->tooltip, "run the thing");
}

// §10.2 `tooltip:` as a map: text: is the tooltip, and the rest how it looks.
TEST(AriadneReactive, TooltipMapParsesItsOptions) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
windows:
  - window: W
    children:
      - button: Go
        tooltip:
          text: (concat 'run ' name)
          width: 320
          max_width: 40%
          max_height: 200
          font: {family: Inter, size: 18, weight: 600}
          color: "#ff0000"
          background: [0, 0, 1]
          border: {bind: edge}
          padding: [8, 4]
          image: {src: pic, bind: pic_key, auth: tok, status: pic_status}
          x-note: anyone's
      - button: Plain
        tooltip: {text: just words}
      - button: Bare
        tooltip:
          image: https://example.com/a.png
          border: none
          padding: 6
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *b = find(r.root, Kind::Button, "Go");
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(b->tooltip, "(concat 'run ' name)");
  const TooltipSpec &sp = b->tooltip_spec;
  const TooltipOptions &o = sp.look;
  EXPECT_TRUE(sp.any());
  EXPECT_FLOAT_EQ(o.width.value, 320.0f);
  EXPECT_FALSE(o.width.percent);
  EXPECT_FLOAT_EQ(o.max_width.value, 40.0f);
  EXPECT_TRUE(o.max_width.percent);
  EXPECT_FLOAT_EQ(o.max_height.value, 200.0f);
  EXPECT_FALSE(o.height.set());
  EXPECT_EQ(o.font.family, "Inter");
  EXPECT_EQ(o.font.size.unit, Unit::Px);
  EXPECT_FLOAT_EQ(o.font.size.value, 18.0f);
  EXPECT_EQ(o.font.weight, 600);
  ASSERT_TRUE(o.color.set);
  EXPECT_FLOAT_EQ(o.color.rgb[0], 1.0f);
  EXPECT_FLOAT_EQ(o.color.rgb[2], 0.0f);
  ASSERT_TRUE(o.background.set);
  EXPECT_FLOAT_EQ(o.background.rgb[2], 1.0f);
  EXPECT_FALSE(o.border.set); // read each frame, from its key
  EXPECT_FALSE(sp.border_src.empty());
  EXPECT_FALSE(o.no_border);
  EXPECT_FLOAT_EQ(o.pad_x, 8.0f);
  EXPECT_FLOAT_EQ(o.pad_y, 4.0f);
  EXPECT_EQ(sp.image_src, "pic");
  EXPECT_EQ(sp.image_bind, "pic_key");
  EXPECT_EQ(sp.image_auth, "tok");
  EXPECT_EQ(sp.image_status, "pic_status");
  EXPECT_FALSE(has_warning(r, "tooltip")) << "x- keys are anyone's";

  // text: alone is the tooltip as a scalar is: no options.
  const Widget *plain = find(r.root, Kind::Button, "Plain");
  ASSERT_NE(plain, nullptr);
  EXPECT_EQ(plain->tooltip, "just words");
  EXPECT_FALSE(plain->tooltip_spec.any());

  // A picture with no text is a tooltip.
  const Widget *bare = find(r.root, Kind::Button, "Bare");
  ASSERT_NE(bare, nullptr);
  EXPECT_TRUE(bare->tooltip.empty());
  EXPECT_EQ(bare->tooltip_spec.image_src, "https://example.com/a.png");
  EXPECT_TRUE(bare->tooltip_spec.look.no_border);
  EXPECT_FLOAT_EQ(bare->tooltip_spec.look.pad_x, 6.0f);
  EXPECT_FLOAT_EQ(bare->tooltip_spec.look.pad_y, 6.0f);
}

// §10.2 a key it does not know, or a value that does not read, warns and is left out; the rest
// of the tooltip stands. One with neither text: nor image: is no tooltip.
TEST(AriadneReactive, TooltipMapWarnsOfWhatItCannotRead) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
windows:
  - window: W
    children:
      - button: Go
        tooltip:
          text: hi
          colour: red
          max_width: 140%
          width: wide
          font: {size: 0, style: oblique}
          padding: [1, 2, 3]
          border: nope
      - button: Empty
        tooltip: {width: 300}
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "'Go' tooltip has no key 'colour'"));
  EXPECT_TRUE(has_warning(r, "'Go' tooltip max_width:"));
  EXPECT_TRUE(has_warning(r, "'Go' tooltip width:"));
  EXPECT_TRUE(has_warning(r, "'Go' tooltip font size: '0'"));
  EXPECT_TRUE(has_warning(r, "'Go' tooltip font style: 'oblique'"));
  EXPECT_TRUE(has_warning(r, "'Go' tooltip padding:"));
  EXPECT_TRUE(has_warning(r, "'Go' tooltip border:"));
  const Widget *b = find(r.root, Kind::Button, "Go");
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(b->tooltip, "hi");
  EXPECT_FALSE(b->tooltip_spec.look.max_width.set());
  EXPECT_FALSE(b->tooltip_spec.look.width.set());
  EXPECT_FALSE(b->tooltip_spec.look.font.any());
  EXPECT_LT(b->tooltip_spec.look.pad_x, 0.0f);
  EXPECT_FALSE(b->tooltip_spec.look.border.set);

  EXPECT_TRUE(has_warning(r, "'Empty' tooltip has neither text: nor image:"));
  const Widget *e = find(r.root, Kind::Button, "Empty");
  ASSERT_NE(e, nullptr);
  EXPECT_TRUE(e->tooltip.empty());
  EXPECT_FALSE(e->tooltip_spec.any());
}

// §10.2 a tooltip's font: takes a widget's font:'s forms ($defs/font): a family's name, or a map
// of family, size (px, or a percent), weight (100 to 900, normal or bold) and style. It is the
// tooltip's alone, not the widget's. A part it can't read warns, names the tooltip, and is left
// out; the rest of the font stands.
TEST(AriadneReactive, TooltipFontTakesAWidgetFontsForms) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
windows:
  - window: W
    children:
      - button: Mono
        tooltip: {text: a, font: mono}
      - button: Styled
        font: {size: 20}
        tooltip:
          text: b
          font: {family: Liberation Sans, size: "125%", weight: bold, style: italic}
      - button: Plain
        tooltip: {text: c, font: {size: 13, weight: normal, style: normal}}
      - button: Light
        tooltip: {text: d, font: {weight: 300}}
      - button: Number
        tooltip: {text: e, font: 14}
      - button: Parts
        tooltip: {text: f, font: {size: "0%", weight: 950, family: mono, x-note: hi}}
      - button: List
        tooltip: {text: g, font: [mono]}
)");
  ASSERT_TRUE(r.ok) << r.error;
  const auto font_of = [&r](const char *label) {
    const Widget *w = find(r.root, Kind::Button, label);
    EXPECT_NE(w, nullptr) << label;
    return w ? w->tooltip_spec.look.font : WidgetFont{};
  };
  const WidgetFont mono = font_of("Mono");
  EXPECT_EQ(mono.family, "mono");
  EXPECT_FALSE(mono.size.is_set());
  EXPECT_EQ(mono.weight, 0);
  EXPECT_EQ(mono.italic, -1);

  const WidgetFont styled = font_of("Styled");
  EXPECT_EQ(styled.family, "Liberation Sans");
  EXPECT_EQ(styled.size.unit, Unit::Percent);
  EXPECT_FLOAT_EQ(styled.size.value, 125.0f);
  EXPECT_EQ(styled.weight, 700);
  EXPECT_EQ(styled.italic, 1);
  const Widget *sw = find(r.root, Kind::Button, "Styled");
  ASSERT_NE(sw, nullptr);
  EXPECT_FLOAT_EQ(sw->font.size.value, 20.0f) << "the widget's own font: is its own";
  EXPECT_TRUE(sw->font.family.empty() && sw->font.weight == 0 && sw->font.italic < 0)
      << "and the tooltip's is not copied onto it";

  const WidgetFont plain = font_of("Plain");
  EXPECT_EQ(plain.size.unit, Unit::Px);
  EXPECT_FLOAT_EQ(plain.size.value, 13.0f);
  EXPECT_EQ(plain.weight, 400);
  EXPECT_EQ(plain.italic, 0);
  EXPECT_EQ(font_of("Light").weight, 300);

  EXPECT_FALSE(font_of("Number").any());
  EXPECT_TRUE(has_warning(r, "'Number' tooltip font: '14' is not a family's name"));
  const WidgetFont parts = font_of("Parts");
  EXPECT_EQ(parts.family, "mono") << "the part it reads stands";
  EXPECT_FALSE(parts.size.is_set());
  EXPECT_EQ(parts.weight, 0);
  EXPECT_TRUE(has_warning(r, "'Parts' tooltip font size: '0%' is not a percent above 0"));
  EXPECT_TRUE(has_warning(r, "'Parts' tooltip font weight: '950' is not 100 to 900"));
  EXPECT_TRUE(has_warning(r, "'Parts' tooltip font: has no key 'x-note'"));
  EXPECT_FALSE(font_of("List").any());
  EXPECT_TRUE(has_warning(r, "'List' tooltip font: must be a family's name or a map"));
  const std::vector<std::string> said = loader_warnings(r);
  EXPECT_EQ(std::count_if(said.begin(), said.end(),
                          [](const std::string &w) { return w.find(" tooltip font") != w.npos; }),
            5)
      << ::testing::PrintToString(r.warnings);
  // The schema (where it is built) takes the same forms ($defs/font) and reports the bad ones.
  const auto schema_at = [&r](const std::string &prefix) {
    for (const SchemaIssue &i : r.schema_issues)
      if (i.pointer.rfind(prefix, 0) == 0)
        return true;
    return false;
  };
  if (have_jsonschema()) {
    for (int bad : {4, 5, 6})
      EXPECT_TRUE(schema_at("/windows/0/children/" + std::to_string(bad) + "/tooltip")) << bad;
    for (int ok : {0, 1, 2, 3})
      EXPECT_FALSE(schema_at("/windows/0/children/" + std::to_string(ok) + "/tooltip"))
          << ok << ": " << ::testing::PrintToString(r.warnings);
  }
}

TEST(AriadneReactive, VisibleWhenOnCustomWidgetIsConsumedNotAProp) {
  SKIP_WITHOUT_YAML();
  // visible_when is a common field for EVERY kind, custom included — it must be captured
  // on the widget and NOT leak into a custom widget's props bag.
  LoadResult r = fresh_load(R"(
windows:
  - window: W
    children:
      - type: gauge
        gauge: 0.8
        visible_when: (state-exists "ready")
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *c = find(r.root, Kind::Custom);
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(c->custom_type, "gauge");
  EXPECT_EQ(c->visible_when, "(state-exists \"ready\")");
  EXPECT_EQ(c->props.find("visible_when"), nullptr);  // consumed, not a prop
  EXPECT_DOUBLE_EQ(c->props.num("gauge", -1.0), 0.8); // real config still captured
}

// ===========================================================================
// §12 channel scoping — the `channels:` declaration, `lint:` policy, and mount grant (PR-B)
// ===========================================================================

TEST(AriadneChannels, DeclarationParses) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
channels:
  - nav.done
  - channel: telemetry
    shared: true
  - channel: app.quit
    global: true
windows: []
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.has_channels_block);
  ASSERT_EQ(r.channels.size(), 3u);
  EXPECT_EQ(r.channels[0].name, "nav.done"); // bare-scalar shorthand
  EXPECT_FALSE(r.channels[0].shared);
  EXPECT_EQ(r.channels[1].name, "telemetry");
  EXPECT_TRUE(r.channels[1].shared);
  EXPECT_EQ(r.channels[2].name, "app.quit");
  EXPECT_TRUE(r.channels[2].global); // added to the globals allowlist
}

TEST(AriadneChannels, NoBlockMeansNoEnforcementGate) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("windows: []\n");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_FALSE(r.has_channels_block); // absent -> enforcement never runs for this doc
  EXPECT_TRUE(r.channels.empty());
}

TEST(AriadneChannels, DuplicateDeclarationWarnsAndDrops) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("channels:\n  - sig\n  - sig\nwindows: []\n");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.channels.size(), 1u); // the duplicate is dropped
}

TEST(AriadneChannels, LintBlockParses) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("lint:\n  channels: warn\n  quiet: true\nwindows: []\n");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.lint.channels, LintConfig::Mode::Warn);
  EXPECT_TRUE(r.lint.quiet);
}

TEST(AriadneChannels, LintDefaultsStrict) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("windows: []\n");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.lint.channels, LintConfig::Mode::Strict); // strict unless opted out
  EXPECT_FALSE(r.lint.quiet);
}

// IO-1 (docs/roadmap/ARIADNE_STDIO.md 5.3): a channel's capacity: and full: policy.
TEST(AriadneChannels, CapacityAndFullParse) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
channels:
  - plain
  - channel: jobs
    capacity: 256
    full: wait
  - channel: blobs
    capacity: 64KiB
    full: refuse
  - channel: log
    full: drop
  - channel: tiny
    capacity: 12B
  - channel: big
    capacity: 2 MiB
windows: []
)");
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : loader_warnings(r))
    EXPECT_EQ(w.find("channels:"), std::string::npos) << w;
  ASSERT_EQ(r.channels.size(), 6u);
  EXPECT_FALSE(r.channels[0].has_flow());
  EXPECT_TRUE(r.channels[1].has_flow());
  EXPECT_EQ(r.channels[1].capacity, 256u);
  EXPECT_FALSE(r.channels[1].capacity_bytes);
  EXPECT_EQ(r.channels[1].full, "wait");
  EXPECT_EQ(r.channels[2].capacity, 64u * 1024u);
  EXPECT_TRUE(r.channels[2].capacity_bytes);
  EXPECT_EQ(r.channels[2].full, "refuse");
  EXPECT_TRUE(r.channels[3].has_flow()); // full: alone declares a policy, capacity the default
  EXPECT_EQ(r.channels[3].capacity, 0u);
  EXPECT_EQ(r.channels[3].full, "drop");
  EXPECT_EQ(r.channels[4].capacity, 12u);
  EXPECT_TRUE(r.channels[4].capacity_bytes);
  EXPECT_EQ(r.channels[4].full, "");
  EXPECT_EQ(r.channels[5].capacity, 2u * 1024u * 1024u);
  EXPECT_TRUE(r.channels[5].capacity_bytes);
}

// D6a (a default Joe can override): a bad capacity: or full: leaves out the entry's whole policy,
// its good half too; the channel is still declared, with none.
TEST(AriadneChannels, ABadCapacityOrFullWarnsAndIsIgnored) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
channels:
  - channel: zero
    capacity: 0
  - channel: words
    capacity: lots
  - channel: huge
    capacity: 2097152
  - channel: block
    full: block
  - channel: half
    capacity: 8
    full: sometimes
  - channel: other_half
    capacity: none
    full: refuse
windows: []
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.channels.size(), 6u); // each channel is still declared
  for (const auto &c : r.channels) {
    EXPECT_FALSE(c.has_flow()) << c.name;
    EXPECT_EQ(c.capacity, 0u) << c.name << ": a good half stood";
    EXPECT_EQ(c.full, "") << c.name << ": a good half stood";
  }
  EXPECT_TRUE(has_warning(r, "'zero'")) << "capacity 0";
  EXPECT_TRUE(has_warning(r, "'words'"));
  EXPECT_TRUE(has_warning(r, "'huge'"));
  EXPECT_TRUE(has_warning(r, "'block'"));
  EXPECT_TRUE(has_warning(r, "'half'"));
  EXPECT_TRUE(has_warning(r, "'other_half'"));
}

// IO-1b (ARIADNE_STDIO.md 5.5.1): tee:, the channels that get a copy of each message, written as
// a program names them. A tee alone declares a policy, with the undeclared rule's other half.
TEST(AriadneChannels, TeeParses) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
channels:
  - {channel: stdout, tee: [stdout_log, /bus]}
  - {channel: stdout_log, capacity: 256KiB, full: drop}
  - {channel: bus, global: true}
  - {channel: pipe, capacity: 4, full: wait, tee: [stdout_log]}
windows: []
)");
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : loader_warnings(r))
    EXPECT_EQ(w.find("tee"), std::string::npos) << w;
  ASSERT_EQ(r.channels.size(), 4u);
  EXPECT_EQ(r.channels[0].tee, (std::vector<std::string>{"stdout_log", "/bus"}));
  EXPECT_TRUE(r.channels[0].has_flow()) << "a tee alone declares a policy";
  EXPECT_EQ(r.channels[0].capacity, 0u);
  EXPECT_EQ(r.channels[0].full, "");
  EXPECT_TRUE(r.channels[1].tee.empty());
  EXPECT_EQ(r.channels[3].tee, (std::vector<std::string>{"stdout_log"}));
  EXPECT_EQ(r.channels[3].full, "wait");
}

// A bad tee warns, naming its channel, and is ignored whole: more than 8, not a list, a '#'
// channel, the channel itself (its own name, or /name for a global), an empty or non-text name.
// A name given twice is only given once.
TEST(AriadneChannels, ABadTeeWarnsAndIsIgnored) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
channels:
  - {channel: nine, tee: [a, b, c, d, e, f, g, h, i]}
  - {channel: scalar, tee: a}
  - {channel: hash, tee: [a, "doc#tick"]}
  - {channel: self, tee: [a, self]}
  - {channel: gself, global: true, tee: [/gself]}
  - {channel: blank, tee: [a, ""]}
  - {channel: nested, tee: [a, [b]]}
  - {channel: twice, tee: [a, b, a]}
  - a
  - b
  - c
  - d
  - e
  - f
  - g
  - h
  - i
windows: []
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_GE(r.channels.size(), 8u);
  for (std::size_t i = 0; i < 7; ++i) {
    EXPECT_TRUE(r.channels[i].tee.empty()) << r.channels[i].name;
    EXPECT_FALSE(r.channels[i].has_flow()) << r.channels[i].name;
    EXPECT_TRUE(has_warning(r, "'" + r.channels[i].name + "' tee")) << r.channels[i].name;
  }
  EXPECT_EQ(r.channels[7].tee, (std::vector<std::string>{"a", "b"}));
  EXPECT_TRUE(has_warning(r, "'twice' tee"));
}

TEST(AriadneChannels, MountGrantLowersToLinkHole) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("ch_panel.ari", "root: [ { text: hi } ]\n");
  const std::string main = write_temp_ari("main_ch.ari", R"(
windows:
  - window: W
    children:
      - load: ch_panel.ari
        as: rf
        channels:
          done: nav.done
          risk: { to: risk.overlay, mode: ro }
          feed: { to: news.feed }
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *m = find_scope(r.root, "includes.rf");
  ASSERT_NE(m, nullptr);
  // A channel grant lowers into a transparent-link hole under the reserved channels. subtree, so
  // wire_holes plants it and resolve_channel follows it.
  const LinkHole *done = nullptr;
  const LinkHole *risk = nullptr;
  const LinkHole *feed = nullptr;
  for (const LinkHole &h : m->links) {
    if (h.name == "channels.done")
      done = &h;
    if (h.name == "channels.risk")
      risk = &h;
    if (h.name == "channels.feed")
      feed = &h;
  }
  ASSERT_NE(done, nullptr);
  EXPECT_EQ(done->target, "channels.nav.done"); // resolved against the PARENT scope by wire_holes
  EXPECT_TRUE(done->writable);                  // scalar form defaults rw
  ASSERT_NE(risk, nullptr);
  EXPECT_EQ(risk->target, "channels.risk.overlay");
  EXPECT_FALSE(risk->writable); // mode: ro
  ASSERT_NE(feed, nullptr);
  EXPECT_FALSE(feed->writable); // a map with no mode fails closed too (docs/ARIADNE.md §7.4)
  EXPECT_FALSE(has_warning(r, "channel grant 'feed'"));
}

// ===========================================================================
// §12 channel lint (A) — the load-time, fail-fast enforcement pass (PR-C)
// ===========================================================================
// Gated on a channels: block being present; strictness from lint.channels. Only STATIC (literal)
// msg-* channel refs are visible to the loader. Requires state_exec (the parser); skipped without.

TEST(AriadneChannelLint, StrictUndeclaredChannelFailsLoad) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
channels:
  - nav.done
windows:
  - window: W
    children:
      - button: Go
        on: '(msg-send "other.chan" "x")'
)");
  EXPECT_FALSE(r.ok); // strict (default): the undeclared "other.chan" fails the load
  EXPECT_NE(r.error.find("other.chan"), std::string::npos);
}

// IO-1: msg-close and msg-stats name a channel too.
// IO-1b: each tee: target is checked as a program's channel is: a declared channel, or (/x) a
// declared global.
TEST(AriadneChannelLint, ATeeTargetMustBeDeclared) {
  SKIP_WITHOUT_YAML();
  LoadResult strict = fresh_load(R"(
channels:
  - {channel: out, tee: [missing]}
windows: []
)");
  EXPECT_FALSE(strict.ok);
  EXPECT_NE(strict.error.find("missing"), std::string::npos) << strict.error;
  LoadResult warn = fresh_load(R"(
lint: {channels: warn}
channels:
  - {channel: out, tee: [missing]}
windows: []
)");
  ASSERT_TRUE(warn.ok) << warn.error;
  EXPECT_TRUE(has_warning(warn, "missing"));
  LoadResult not_global = fresh_load(R"(
channels:
  - {channel: out, tee: [/bus]}
  - bus
windows: []
)");
  EXPECT_FALSE(not_global.ok) << "/bus needs bus declared global: true";
  EXPECT_NE(not_global.error.find("/bus"), std::string::npos) << not_global.error;
  LoadResult global = fresh_load(R"(
channels:
  - {channel: out, tee: [/bus, log]}
  - {channel: bus, global: true}
  - log
windows: []
)");
  EXPECT_TRUE(global.ok) << global.error;
}

TEST(AriadneChannelLint, MsgCloseAndMsgStatsAreChecked) {
  SKIP_WITHOUT_YAML();
  for (const char *verb : {"msg-close", "msg-stats"}) {
    LoadResult r = fresh_load(std::string(R"(
channels:
  - nav.done
windows:
  - window: W
    children:
      - button: Go
        on: '()") + verb + R"( "closing.chan")'
)");
    EXPECT_FALSE(r.ok) << verb;
    EXPECT_NE(r.error.find("closing.chan"), std::string::npos) << verb << ": " << r.error;
  }
}

// IO-2: stdin, stdout and stderr are reserved names, which a strict document uses undeclared.
TEST(AriadneChannelLint, TakesTheReservedStdioNames) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
channels:
  - nav.done
windows:
  - window: W
    children:
      - button: Go
        on: '(begin (msg-send "stdout" "x") (msg-recv "stdin") (msg-stats "stderr"))'
)");
  EXPECT_TRUE(r.ok) << r.error;
}

TEST(AriadneChannelLint, SeesChannelsNestedAnyDepth) {
  // The lint walks a script on a heap stack, so a reference 1000 levels down is still checked
  // (it used to stop at 256).
  SKIP_WITHOUT_YAML();
  const int n = 1000;
  std::string on;
  for (int i = 0; i < n; ++i)
    on += "(begin ";
  on += "(msg-send \"deep.chan\" \"x\")";
  on += std::string(n, ')');
  LoadResult r = fresh_load("channels:\n  - nav.done\nwindows:\n  - window: W\n    children:\n"
                            "      - button: Go\n        on: '" +
                            on + "'\n");
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("deep.chan"), std::string::npos) << r.error;
}

TEST(AriadneChannelLint, DeclaredChannelPasses) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
channels:
  - nav.done
windows:
  - window: W
    children:
      - button: Go
        on: '(state-set "r" (msg-recv "nav.done"))'
)");
  ASSERT_TRUE(r.ok) << r.error; // "nav.done" is declared
}

TEST(AriadneChannelLint, WarnModeWarnsNotFails) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
lint:
  channels: warn
channels:
  - nav.done
windows:
  - window: W
    children:
      - button: Go
        on: '(msg-send "other.chan" "x")'
)");
  ASSERT_TRUE(r.ok) << r.error; // warn: not fatal
  const bool warned = std::any_of(r.warnings.begin(), r.warnings.end(), [](const std::string &w) {
    return w.find("other.chan") != std::string::npos;
  });
  EXPECT_TRUE(warned);
}

TEST(AriadneChannelLint, OffModeSkipsCheck) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
lint:
  channels: off
channels:
  - nav.done
windows:
  - window: W
    children:
      - button: Go
        on: '(msg-send "other.chan" "x")'
)");
  ASSERT_TRUE(r.ok) << r.error; // off: undeclared use is not checked
}

TEST(AriadneChannelLint, GlobalRefNeedsDeclaredGlobal) {
  SKIP_WITHOUT_YAML();
  LoadResult ok = fresh_load(R"(
channels:
  - channel: app.quit
    global: true
windows:
  - window: W
    children:
      - button: Q
        on: '(msg-send "/app.quit" "x")'
)");
  EXPECT_TRUE(ok.ok) << ok.error; // /app.quit is a declared global
  LoadResult bad = fresh_load(R"(
channels:
  - channel: app.quit
    global: true
windows:
  - window: W
    children:
      - button: Q
        on: '(msg-send "/other.global" "x")'
)");
  EXPECT_FALSE(bad.ok); // /other.global is not a declared global -> strict fail
  EXPECT_NE(bad.error.find("other.global"), std::string::npos);
}

TEST(AriadneChannelLint, HashChannelExempt) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
channels:
  - nav.done
windows:
  - window: W
    children:
      - button: Go
        on: '(msg-recv "sys#tick")'
)");
  ASSERT_TRUE(r.ok) << r.error; // a '#'-runtime channel is never linted, even undeclared
}

TEST(AriadneChannelLint, NoChannelsBlockNoEnforcement) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
windows:
  - window: W
    children:
      - button: Go
        on: '(msg-send "anything" "x")'
)");
  ASSERT_TRUE(r.ok) << r.error; // no channels: block -> enforcement not active
}

TEST(AriadneChannelLint, InitScriptLinted) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("channels:\n  - a\ninit: '(msg-send \"b\" \"x\")'\nwindows: []\n");
  EXPECT_FALSE(r.ok); // the init: script is linted too; "b" is undeclared -> strict fail
  EXPECT_NE(r.error.find("'b'"), std::string::npos);
}

// A channel written @b is the channel b (a path argument, path_native), so the lint reads it.
TEST(AriadneChannelLint, AnAtPathChannelIsLinted) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load("channels:\n  - a\ninit: '(msg-send @b \"x\")'\nwindows: []\n");
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("'b'"), std::string::npos) << r.error;
}

// A combo's options: may be a list or a reactive expression (a string the read lane evaluates, e.g.
// (string.split (state-get "cam.devices") "\n")). The Layer-2 schema accepts both.
TEST(AriadneLoader, ComboOptionsMayBeAReactiveExpression) {
  if (!have_yaml() || !have_jsonschema())
    GTEST_SKIP() << "libcvc built without yaml-cpp or json-schema-validator";
  const std::string doc = "windows:\n"
                          "  - window: W\n"
                          "    children:\n"
                          "      - combo: Camera\n"
                          "        bind: cam.sel\n"
                          "        options: (string.split (state-get \"cam.devices\") \"\\n\")\n"
                          "      - combo: Mode\n"
                          "        bind: mode\n"
                          "        options: [a, b]\n";
  const LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    EXPECT_EQ(w.find("schema:"), std::string::npos) << w;
}

// A data: entry names a uri or a generator: the schema takes `generate:` (and its params) in place
// of `uri:`, as the loader does, and still flags an entry that names neither.
TEST(AriadneLoader, ADataEntryNamesAUriOrAGenerator) {
  if (!have_yaml() || !have_jsonschema())
    GTEST_SKIP() << "libcvc built without yaml-cpp or json-schema-validator";
  const std::string doc = "data:\n"
                          "  made: { generate: generated_world, params: { seed: 7 } }\n"
                          "  fetched: { uri: a.bin, as: bytes }\n"
                          "  neither: { as: bytes }\n"
                          "windows: []\n";
  const LoadResult r = fresh_load(doc);
  ASSERT_TRUE(r.ok) << r.error;
  for (const SchemaIssue &i : r.schema_issues) {
    EXPECT_EQ(i.pointer.rfind("/data/made", 0), std::string::npos) << i.text();
    EXPECT_EQ(i.pointer.rfind("/data/fetched", 0), std::string::npos) << i.text();
  }
  EXPECT_TRUE(has_schema_issue(r, "/data/neither"));
}

// ---- §10 tf_editor: the transfer-function editor widget, and the loader seams it needs ---------

namespace {

// Depth-first search for the first widget with `id`.
const Widget *find_id(const Widget &w, const std::string &id) {
  if (w.id == id)
    return &w;
  for (const Widget &c : w.children)
    if (const Widget *r = find_id(c, id))
      return r;
  return nullptr;
}

// Every widget of a kind, in document order.
void collect(const Widget &w, Kind k, std::vector<const Widget *> &out) {
  if (w.kind == k)
    out.push_back(&w);
  for (const Widget &c : w.children)
    collect(c, k, out);
}

} // namespace

TEST(AriadneTfEditor, ShortFormIsABuiltinKindWithItsConfigInProps) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - tf_editor: Skull TF
        bind: graphics.root.children.skull.transfer_function
        interactive_updates: false
        height: 140
        layers: [histogram, contour_tree]
        on: tf_changed
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front();
  EXPECT_TRUE(is_builtin_widget_type("tf_editor")); // so requires: / (has? "tf_editor") see it
  const Widget *tf = find(r.root, Kind::TfEditor);
  ASSERT_NE(tf, nullptr);
  EXPECT_EQ(tf->label, "Skull TF");
  EXPECT_EQ(tf->bind, "graphics.root.children.skull.transfer_function");
  EXPECT_EQ(tf->on, "tf_changed");
  EXPECT_TRUE(tf->props.is_map());
  EXPECT_FALSE(tf->props.flag("interactive_updates", true));
  EXPECT_EQ(tf->props.num("height"), 140.0);
  const Value *layers = tf->props.find("layers");
  ASSERT_NE(layers, nullptr);
  ASSERT_TRUE(layers->is_seq());
  ASSERT_EQ(layers->items.size(), 2u);
  EXPECT_EQ(layers->items[0].scalar, "histogram");
  EXPECT_EQ(layers->items[1].scalar, "contour_tree");
  // The keys the loader consumes are fields, not config.
  EXPECT_FALSE(tf->props.has("tf_editor"));
  EXPECT_FALSE(tf->props.has("bind"));
  EXPECT_FALSE(tf->props.has("on"));
}

TEST(AriadneTfEditor, TypeFormIsTheSameBuiltinKind) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - type: tf_editor
        label: TF
        bind: tf
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front(); // no "no registered handler"
  const Widget *tf = find(r.root, Kind::TfEditor);
  ASSERT_NE(tf, nullptr);
  EXPECT_EQ(tf->label, "TF");
  EXPECT_EQ(tf->bind, "tf");
  EXPECT_EQ(find(r.root, Kind::Custom), nullptr);
  EXPECT_FALSE(tf->props.has("type"));
}

// The model vocabulary (color: / alpha: / isocontours: / domain:) on a tf_editor is config. A
// `color:` key would otherwise make the short-form scan build a builtin colour picker.
TEST(AriadneTfEditor, ModelListsDoNotHijackTheDispatchAndLandInProps) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - tf_editor: TF
        bind: tf
        color: [[0, 0,0,0], [1, 1,1,1]]
        alpha: [[0, 0], [0.5, 0.25], [1, 1]]
        isocontours: [{id: bone, at: 0.6}, 0.3]
        domain: [0, 255]
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front();
  EXPECT_EQ(count(r.root, Kind::Color), 0);
  const Widget *tf = find(r.root, Kind::TfEditor, "TF");
  ASSERT_NE(tf, nullptr);
  const Value *color = tf->props.find("color");
  ASSERT_NE(color, nullptr);
  ASSERT_TRUE(color->is_seq());
  ASSERT_EQ(color->items.size(), 2u);
  ASSERT_TRUE(color->items[1].is_seq());
  EXPECT_EQ(color->items[1].items.size(), 4u);
  const Value *alpha = tf->props.find("alpha");
  ASSERT_NE(alpha, nullptr);
  EXPECT_EQ(alpha->items.size(), 3u);
  const Value *iso = tf->props.find("isocontours");
  ASSERT_NE(iso, nullptr);
  ASSERT_EQ(iso->items.size(), 2u);
  EXPECT_TRUE(iso->items[0].is_map());
  EXPECT_EQ(iso->items[0].str("id"), "bone");
  EXPECT_EQ(iso->items[1].scalar, "0.3");
  const Value *domain = tf->props.find("domain");
  ASSERT_NE(domain, nullptr);
  EXPECT_EQ(domain->items.size(), 2u);
}

// The same with `type: tf_editor`: the explicit type must win over a `color:` config key.
// Needs widget_type() (loader.cpp) to let a `type:` naming a builtin precede the short-form scan.
TEST(AriadneTfEditor, TypeFormWithAColorListStaysATfEditor) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - type: tf_editor
        label: TF
        bind: tf
        color: [[0, 0,0,0], [1, 1,1,1]]
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(count(r.root, Kind::Color), 0);
  const Widget *tf = find(r.root, Kind::TfEditor);
  ASSERT_NE(tf, nullptr);
  EXPECT_EQ(tf->label, "TF");
  EXPECT_TRUE(tf->props.has("color"));
}

TEST(AriadneTfEditor, LayerAndPresetTyposWarn) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - tf_editor: Typos
        bind: a
        layers: [histogram, isolines]
        preset: nope
      - tf_editor: Fine
        bind: b
        layers: [contour_spectrum, contour_tree]
        preset: rainbow
      - tf_editor: Unbound
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "unknown layer 'isolines'"));
  EXPECT_TRUE(has_warning(r, "unknown preset 'nope'"));
  EXPECT_TRUE(has_warning(r, "tf_editor 'Unbound' has no bind"));
  EXPECT_FALSE(has_warning(r, "'Fine'"));
  EXPECT_EQ(count(r.root, Kind::TfEditor), 3);
}

// The Layer-2 schema types a tf_editor's own config: the documented YAML-map default: (and a model
// string), the flags in any spelling the loader's flag() reads, height, layers and the inline seed
// keys pass; a default: that is neither, a non-numeric height or an unreadable flag is caught, and
// another widget's default: is still a string.
TEST(AriadneTfEditor, SchemaTypesTheEditorsConfig) {
  if (!have_yaml() || !have_jsonschema())
    GTEST_SKIP() << "libcvc built without yaml-cpp or json-schema-validator";
  const LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - tf_editor: TF
        bind: tf
        default: {color: [[0, 0,0,0], [1, 1,1,1]], domain: auto}
        interactive_updates: True
        height: 140
        layers: [histogram, contour_tree]
        preset: rainbow
        alpha: [[0, 0], [1, 1]]
        isocontours: [{id: bone, at: 0.6}, 0.3]
        domain: [0, 255]
        opacity_cubed: yes
        resolution: 512
        show_color: false
        show_opacity: 1
        info: On
        range: stats.range
      - type: tf_editor
        label: Typed
        bind: tf2
        default: {alpha: [[0, 0], [1, 0.5]]}
      - tf_editor: Text
        bind: tf3
        default: '{"domain":"auto"}'
      - input_text: Name
        bind: name
        default: someone
)");
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    EXPECT_EQ(w.find("schema:"), std::string::npos) << w;
  EXPECT_EQ(count(r.root, Kind::TfEditor), 3);

  const LoadResult bad = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - tf_editor: TF
        bind: tf
        default: [1, 2]
        height: tall
        interactive_updates: maybe
        layers: histogram
      - input_text: Name
        bind: name
        default: {a: 1}
)");
  ASSERT_TRUE(bad.ok) << bad.error;
  EXPECT_TRUE(has_schema_issue(bad, "/windows/0/children/0/default"));
  EXPECT_TRUE(has_schema_issue(bad, "/windows/0/children/0/height"));
  EXPECT_TRUE(has_schema_issue(bad, "/windows/0/children/0/interactive_updates"));
  EXPECT_TRUE(has_schema_issue(bad, "/windows/0/children/0/layers"));
  EXPECT_TRUE(has_schema_issue(bad, "/windows/0/children/1/default"));
}

// id: names any widget (not only a window), so a backend / the core can key per-instance state.
TEST(AriadneLoader, IdIsParsedForEveryKind) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  register_widget_type(app, "tf_test_gauge", [](const Widget &, const WidgetEmitContext &) {});
  LoadResult r = load_string(app, R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    id: w1
    children:
      - checkbox: C
        id: c1
        bind: c
      - slider_float: S
        id: s1
        bind: s
      - text: T
        id: t1
      - button: B
        id: b1
        on: go
      - combo: M
        id: m1
        bind: m
        options: [a, b]
      - tf_editor: TF
        id: tf1
        bind: tf
      - type: tf_test_gauge
        id: g1
      - id: grp
        children:
          - text: inner
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front();
  const struct {
    const char *id;
    Kind kind;
  } want[] = {{"w1", Kind::Window},    {"c1", Kind::Checkbox}, {"s1", Kind::SliderFloat},
              {"t1", Kind::Text},      {"b1", Kind::Button},   {"m1", Kind::Combo},
              {"tf1", Kind::TfEditor}, {"g1", Kind::Custom},   {"grp", Kind::Group}};
  for (const auto &x : want) {
    SCOPED_TRACE(x.id);
    const Widget *w = find_id(r.root, x.id);
    ASSERT_NE(w, nullptr);
    EXPECT_EQ(w->kind, x.kind);
  }
  // An id stays out of a custom widget's props (it is a field).
  const Widget *g = find_id(r.root, "g1");
  ASSERT_NE(g, nullptr);
  EXPECT_FALSE(g->props.has("id"));
}

// A custom type's background: is one of its props, for its handler; the loader does not warn that
// background: is for a window, overlay or group, nor read it as the widget's own (ARIADNE_SPEC.md
// 10.4).
TEST(AriadneLoader, ACustomWidgetsBackgroundIsAProp) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  register_widget_type(app, "tf_test_card", [](const Widget &, const WidgetEmitContext &) {});
  LoadResult r = load_string(app, R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - type: tf_test_card
        id: card
        background: { color: [0.1, 0.2, 0.3] }
)");
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    EXPECT_EQ(w.find("background"), std::string::npos) << w;
  const Widget *card = find_id(r.root, "card");
  ASSERT_NE(card, nullptr);
  ASSERT_TRUE(card->props.has("background"));
  EXPECT_TRUE(card->props.find("background")->is_map());
  EXPECT_FALSE(card->background.any()) << "the handler's, not the widget's own";
}

TEST(AriadneModularity, IncludeSiteOverridesTheUnitId) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
units:
  editor:
    tf_editor: TF
    id: editor
    bind: tf
  panel:
    window: Panel
    id: panel
    children:
      - include: editor
windows:
  - include: panel
  - include: panel
    id: second_panel
  - window: W
    children:
      - include: editor
      - include: editor
        id: second_editor
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front();
  std::vector<const Widget *> windows, editors;
  collect(r.root, Kind::Window, windows);
  collect(r.root, Kind::TfEditor, editors);
  ASSERT_EQ(windows.size(), 3u);
  EXPECT_EQ(windows[0]->id, "panel"); // the unit's own id
  EXPECT_EQ(windows[1]->id, "second_panel");
  ASSERT_EQ(editors.size(), 4u);
  EXPECT_EQ(editors[0]->id, "editor");
  EXPECT_EQ(editors[1]->id, "editor"); // the site overrode the WINDOW's id, not its children's
  EXPECT_EQ(editors[2]->id, "editor");
  EXPECT_EQ(editors[3]->id, "second_editor");
}

// A unit declares its parameters with defaults (`args:` beside its widget keys): a bare include
// uses them, a site arg overrides one, an unknown token stays literal, and the declaration is not
// a widget key (it never reaches props).
TEST(AriadneModularity, UnitDefaultArgs) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  register_widget_type(app, "tf_test_gauge", [](const Widget &, const WidgetEmitContext &) {});
  LoadResult r = load_string(app, R"(
meta: { min_libcvc: "0.0.0" }
units:
  editor:
    args: { node: volume, label: Transfer function }
    tf_editor: "{label}"
    bind: graphics.root.children.{node}.transfer_function
    tooltip: "{node} / {unknown}"
  gauge:
    args: { v: "0.5" }
    type: tf_test_gauge
    value: "{v}"
windows:
  - window: W
    children:
      - include: editor
      - include: editor
        args: { node: skull }
      - include: editor
        args: { label: Mine, extra: unused }
      - include: gauge
      - include: gauge
        args: { v: "0.9" }
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front();
  std::vector<const Widget *> editors, gauges;
  collect(r.root, Kind::TfEditor, editors);
  collect(r.root, Kind::Custom, gauges);
  ASSERT_EQ(editors.size(), 3u);
  EXPECT_EQ(editors[0]->label, "Transfer function"); // both defaults
  EXPECT_EQ(editors[0]->bind, "graphics.root.children.volume.transfer_function");
  EXPECT_EQ(editors[0]->tooltip, "volume / {unknown}"); // an unknown token stays literal
  EXPECT_EQ(editors[1]->label, "Transfer function");    // the other default is kept
  EXPECT_EQ(editors[1]->bind, "graphics.root.children.skull.transfer_function"); // the site wins
  EXPECT_EQ(editors[2]->label, "Mine");
  EXPECT_EQ(editors[2]->bind, "graphics.root.children.volume.transfer_function");
  for (const Widget *e : editors)
    EXPECT_FALSE(e->props.has("args"));
  ASSERT_EQ(gauges.size(), 2u);
  EXPECT_EQ(gauges[0]->props.str("value"), "0.5");
  EXPECT_EQ(gauges[1]->props.str("value"), "0.9");
  for (const Widget *g : gauges)
    EXPECT_FALSE(g->props.has("args"));
}

// A unit that IS an include (an alias with fixed args) passes its args on to the inner unit: its
// `args:` is the call's, not a parameter declaration (likewise a unit that is a `load:`).
TEST(AriadneModularity, AUnitThatIsAnIncludeKeepsItsCallArgs) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
units:
  flag:
    checkbox: "{name}"
    bind: "flags.{name}"
  wire_flag:
    include: flag
    args: { name: wire }
windows:
  - window: W
    children:
      - include: wire_flag
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *cb = find(r.root, Kind::Checkbox);
  ASSERT_NE(cb, nullptr);
  EXPECT_EQ(cb->label, "wire");
  EXPECT_EQ(cb->bind, "flags.wire");
}

namespace {

// Register cvc:// against this source tree's component library only (as ShippedComponentsLoadClean
// does) on `app`; returns false when the sources are not beside this file.
bool register_source_components(cvc::app &app) {
  namespace fs = std::filesystem;
  const fs::path ariadne_dir = fs::path(__FILE__).parent_path().parent_path() / "ariadne";
  if (!fs::is_directory(ariadne_dir / "components"))
    return false;
  ScopedEnv hermetic("CVC_ARIADNE_PATH", nullptr);
  register_cvc_uri_handler(app, {ariadne_dir.string()});
  return true;
}

} // namespace

TEST(AriadneComponents, TransferFunctionUnitsTakeArgsWithDefaults) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  LoadResult r = load_string(app, R"(
meta: { min_libcvc: "0.0.0" }
import: cvc://components/volume/transfer_function.ari
windows:
  - include: transfer_function
  - include: transfer_function
    args: { node: skull, title: Skull, id: skull_tf }
  - window: Slices
    children:
      - include: transfer_function_editor
      - include: transfer_function_editor
        args: { node: slices, id: slices_tf, label: Slice TF }
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front();
  std::vector<const Widget *> windows, editors;
  collect(r.root, Kind::Window, windows);
  collect(r.root, Kind::TfEditor, editors);
  ASSERT_EQ(windows.size(), 3u);
  EXPECT_EQ(windows[0]->label, "Transfer Function");
  EXPECT_EQ(windows[0]->id, "transfer_function");
  EXPECT_EQ(windows[1]->label, "Skull");
  EXPECT_EQ(windows[1]->id, "skull_tf");
  ASSERT_EQ(editors.size(), 4u);
  EXPECT_EQ(editors[0]->bind, "graphics.root.children.volume.transfer_function");
  EXPECT_EQ(editors[0]->id, "transfer_function");
  EXPECT_EQ(editors[1]->bind, "graphics.root.children.skull.transfer_function");
  EXPECT_EQ(editors[1]->id, "skull_tf"); // the window and its editor share the instance id
  EXPECT_EQ(editors[2]->bind, "graphics.root.children.volume.transfer_function");
  EXPECT_EQ(editors[2]->id, "transfer_function_editor");
  EXPECT_EQ(editors[2]->label, "Transfer function");
  EXPECT_EQ(editors[3]->bind, "graphics.root.children.slices.transfer_function");
  EXPECT_EQ(editors[3]->id, "slices_tf");
  EXPECT_EQ(editors[3]->label, "Slice TF");
  for (const Widget *e : editors) {
    EXPECT_TRUE(e->props.flag("interactive_updates", false));
    const Value *layers = e->props.find("layers");
    ASSERT_NE(layers, nullptr);
    ASSERT_EQ(layers->items.size(), 1u);
    EXPECT_EQ(layers->items[0].scalar, "histogram");
    EXPECT_GT(e->props.num("height"), 0.0);
    EXPECT_FALSE(e->props.has("args"));
  }
}

// Every string a widget subtree carries that names a state key or runs a program.
static void collect_key_strings(const Widget &w, std::vector<std::string> &out) {
  for (const std::string *s : {&w.bind, &w.on, &w.visible_when, &w.enabled_when, &w.disabled_when,
                               &w.options_expr, &w.overlay, &w.id})
    if (!s->empty())
      out.push_back(*s);
  for (const Widget &c : w.children)
    collect_key_strings(c, out);
}

// The components that drive one node (or one viewer, or one host grid) take it as an arg whose
// default is the name they always bound, so a document can show a panel per node.
TEST(AriadneComponents, NodeComponentsTakeTheirNodeAsAnArg) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  struct Case {
    const char *unit, *args, *bare, *given;
  };
  const Case cases[] = {
      {"volren_controls", "{ node: skull }", "children.bunny_volume.volren.",
       "children.skull.volren."},
      {"volslice_controls", "{ node: skull }", "children.bunny_volume.volslice.",
       "children.skull.volslice."},
      {"mesh_tools", "{ node: part }", "children.mesh.mesh_ops.", "children.part.mesh_ops."},
      {"fe_controls", "{ node: part }", "children.domain.fe.", "children.part.fe."},
      {"forest_controls", "{ keys: north }", "forest.", "north."},
      {"sea_controls", "{ keys: bay }", "sea.", "bay."},
      {"sky_controls", "{ keys: storm }", "sky.", "storm."},
      {"weather_controls", "{ keys: squall }", "weather.", "squall."},
      {"world_controls", "{ keys: island }", "world.", "island."},
      {"raster_view", "{ keys: risk }", "raster.", "risk."},
      {"camera_controls", "{ viewer: inset }", "viewers.main.", "viewers.inset."},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.unit);
    const std::string unit = c.unit;
    LoadResult r =
        load_string(app, "meta: { min_libcvc: \"0.0.0\" }\nimport: cvc://components/" + unit +
                             ".ari\nwindows:\n  - include: " + unit + "\n  - include: " + unit +
                             "\n    args: " + c.args + "\n    id: second\n");
    ASSERT_TRUE(r.ok) << r.error;
    std::vector<const Widget *> windows;
    collect(r.root, Kind::Window, windows);
    ASSERT_EQ(windows.size(), 2u);
    EXPECT_EQ(windows[0]->id, unit);
    EXPECT_EQ(windows[1]->id, "second");
    for (int i = 0; i < 2; ++i) {
      std::vector<std::string> keys;
      collect_key_strings(*windows[i], keys);
      const std::string want = i == 0 ? c.bare : c.given;
      bool named = false;
      for (const std::string &k : keys) {
        EXPECT_EQ(k.find('{'), std::string::npos) << "an arg left unsubstituted: " << k;
        named = named || k.find(want) != std::string::npos;
        if (i == 1)
          EXPECT_EQ(k.find(c.bare), std::string::npos) << "still names the default: " << k;
      }
      EXPECT_TRUE(named) << "no key under " << want;
    }
  }
}

// weather_controls' Storm wind: a slider (0 to 30 m/s) on the weather node's weather.gust_front,
// the gust front's peak, under the node's keys when it has some.
TEST(AriadneComponents, WeatherControlsBindTheStormWind) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  LoadResult r = load_string(app, R"(
meta: { min_libcvc: "0.0.0" }
import: cvc://components/weather_controls.ari
windows:
  - include: weather_controls
  - include: weather_controls
    args: { keys: squall, id: squall_controls }
)");
  ASSERT_TRUE(r.ok) << r.error;
  std::vector<const Widget *> windows;
  collect(r.root, Kind::Window, windows);
  ASSERT_EQ(windows.size(), 2u);
  for (int i = 0; i < 2; ++i) {
    std::vector<const Widget *> sliders;
    collect(*windows[i], Kind::SliderFloat, sliders);
    const Widget *storm = nullptr;
    for (const Widget *s : sliders)
      if (s->label == "Storm wind")
        storm = s;
    ASSERT_NE(storm, nullptr) << "no Storm wind slider";
    EXPECT_EQ(storm->bind, i == 0 ? "weather.gust_front" : "squall.gust_front");
    EXPECT_EQ(storm->lo, 0.0);
    EXPECT_EQ(storm->hi, 30.0);
    EXPECT_FALSE(storm->tooltip.empty());
  }
}

// viewer_settings gathers a viewer's settings in one window, reusing camera_controls' and
// scene_controls' widgets.
TEST(AriadneComponents, ViewerSettingsBindsTheViewersKeys) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  LoadResult r = load_string(app, R"(
meta: { min_libcvc: "0.0.0" }
import: cvc://components/viewer_settings.ari
windows:
  - include: viewer_settings
  - include: viewer_settings
    args: { viewer: inset, title: Inset, id: inset_settings }
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front();
  std::vector<const Widget *> windows;
  collect(r.root, Kind::Window, windows);
  ASSERT_EQ(windows.size(), 2u);
  EXPECT_EQ(windows[0]->label, "Viewer");
  EXPECT_EQ(windows[1]->label, "Inset");
  EXPECT_EQ(windows[1]->id, "inset_settings");
  for (int i = 0; i < 2; ++i) {
    const std::string v = i == 0 ? "viewers.main." : "viewers.inset.";
    std::vector<std::string> keys;
    collect_key_strings(*windows[i], keys);
    for (const std::string &want :
         {v + "hud.enabled", v + "hud.fps", v + "ui.scale", v + "ui.scroll_friction",
          v + "camera.settings.move_speed", std::string("graphics.root.children.grid.visible"),
          std::string("graphics.root.children.axis.visible"),
          std::string("graphics.root.show_bbox"), std::string("shadows.enabled")})
      EXPECT_NE(std::find(keys.begin(), keys.end(), want), keys.end()) << want;
    for (const std::string &k : keys)
      EXPECT_EQ(k.find('{'), std::string::npos) << k;
  }
}

// volume_grid.ari (VolumeGridRover): every control drives its node's grid.* keys; the switch layout
// binds its slice view's axis to grid.view, the quad layout gives each axis a view of its own; the
// views write the node's picks and pointer and show its grid alone; the planes' sliders take their
// ranges from the keys; and the tool panel's tabs end in a slot a document fills.
TEST(AriadneComponents, VolumeGridDrivesItsNodesKeys) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  LoadResult r = load_string(app, R"(
meta: { min_libcvc: "0.0.0" }
import: cvc://components/volume/volume_grid.ari
windows:
  - include: volume_grid
  - include: volume_grid
    args: { node: skull, id: skull_grid, title: Skull, layout: quad }
  - window: Own
    children:
      - include: volume_grid_tools
        args: { node: skull, id: own }
        slots:
          tabs: [ { type: group, tab: Extra, children: [ { text: extra } ] } ]
)");
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings) // cvcGL registers the viewport widget, not this test
    EXPECT_NE(w.find("'viewport' has no registered handler"), std::string::npos) << w;
  std::vector<const Widget *> windows;
  collect(r.root, Kind::Window, windows);
  ASSERT_EQ(windows.size(), 3u);
  EXPECT_EQ(windows[0]->label, "Volume grid");
  EXPECT_EQ(windows[1]->id, "skull_grid");
  for (int i = 0; i < 2; ++i) {
    const std::string g =
        i == 0 ? "graphics.root.children.grid.grid." : "graphics.root.children.skull.grid.";
    std::vector<std::string> keys;
    collect_key_strings(*windows[i], keys);
    for (const char *want :
         {"view", "tool", "slice.x", "slice.y", "slice.z", "classes", "classes.{i}.name",
          "classes.{i}.color", "classes.{i}.radius", "selection.count", "display.point_scale",
          "display.grey", "cursor.value", "info.source", "files.classes", "files.session",
          "status"})
      EXPECT_NE(std::find(keys.begin(), keys.end(), g + want), keys.end()) << g + want;
    for (const std::string &k : keys)
      if (k.find("{i}") == std::string::npos)
        EXPECT_EQ(k.find('{'), std::string::npos) << k;
    // The Source combo: picks from the volumes the node offers, writing the key it follows; the
    // text in its place while the node offers none.
    const Widget *source = find(*windows[i], Kind::Combo, "Source");
    ASSERT_NE(source, nullptr) << g;
    EXPECT_EQ(source->bind, g + "source.volume");
    EXPECT_NE(source->options_expr.find(g + "volumes"), std::string::npos) << source->options_expr;
    EXPECT_NE(source->visible_when.find(g + "volumes"), std::string::npos);
    const Widget *said = find(*windows[i], Kind::Text, "Source");
    ASSERT_NE(said, nullptr) << g;
    EXPECT_EQ(said->bind, g + "info.source");
    EXPECT_NE(said->visible_when.find(g + "volumes"), std::string::npos);
  }
  // The views: their names, axes, picks, pointer and the grid they show.
  std::vector<const Widget *> custom;
  collect(r.root, Kind::Custom, custom);
  std::map<std::string, const Widget *> views;
  for (const Widget *w : custom)
    if (w->props.has("view"))
      views[w->props.str("view")] = w;
  for (const char *v : {"volume_grid_slice", "volume_grid_3d", "skull_grid_xy", "skull_grid_xz",
                        "skull_grid_zy", "skull_grid_quad_3d"})
    EXPECT_TRUE(views.count(v)) << v;
  ASSERT_TRUE(views.count("volume_grid_slice") && views.count("skull_grid_xz"));
  const Widget &slice = *views["volume_grid_slice"];
  EXPECT_EQ(slice.props.str("mode"), "slice");
  ASSERT_NE(slice.props.find("axis"), nullptr);
  EXPECT_EQ(slice.props.find("axis")->str("bind"), "graphics.root.children.grid.grid.view");
  EXPECT_EQ(slice.props.str("pick"), "graphics.root.children.grid.grid.pick");
  EXPECT_EQ(slice.props.str("pointer"), "graphics.root.children.grid.grid.pointer");
  const Widget &xz = *views["skull_grid_xz"];
  EXPECT_EQ(xz.props.str("axis"), "y");
  EXPECT_EQ(xz.props.str("pick"), "graphics.root.children.skull.grid.pick");
  ASSERT_NE(xz.props.find("show"), nullptr);
  ASSERT_TRUE(xz.props.find("show")->is_seq());
  EXPECT_EQ(xz.props.find("show")->items.front().scalar, "skull");
  // The planes' sliders: range: key.
  std::vector<const Widget *> sliders;
  collect(*windows[0], Kind::SliderInt, sliders);
  ASSERT_FALSE(sliders.empty());
  for (const Widget *s : sliders)
    if (s->bind.find(".slice.") != std::string::npos)
      EXPECT_TRUE(s->range_from_key) << s->label;
  // The slot: a tab of the document's own after the component's.
  const Widget *tabs = find(*windows[2], Kind::Tabs);
  ASSERT_NE(tabs, nullptr);
  ASSERT_GE(tabs->children.size(), 4u);
  EXPECT_EQ(tabs->tab_titles.back(), "Extra");
}

TEST(AriadneComponents, VolumeGridDemoLoadsClean) {
  SKIP_WITHOUT_YAML();
  namespace fs = std::filesystem;
  const fs::path doc = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path() /
                       "examples" / "ariadne" / "documents" / "volume_grid.ari";
  if (!fs::exists(doc))
    GTEST_SKIP() << "demo not found at " << doc.string();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  // cvcGL registers the viewport widget and the sdf generator (the volume, data.bunny), not this
  // test.
  for (const std::string &w : r.warnings)
    EXPECT_TRUE(w.find("'viewport' has no registered handler") != std::string::npos ||
                w.find("generate: sdf is not a generator this build has") != std::string::npos)
        << w;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  EXPECT_EQ(r.scene.nodes[0].type, "volume_grid");
  EXPECT_EQ(r.scene.nodes[0].source_data, "bunny");
  EXPECT_NE(find(r.root, Kind::Window, "Volume grid"), nullptr);
}

// volume_grid.ari's Contours tab (P10): a tab titled Contours in the tools' panel, every control
// on its node's grid.objects / grid.contour.* / grid.tile.* keys, the tool's radio with Contours,
// and the tab alone as a unit; the contours demo loads clean.
TEST(AriadneComponents, VolumeGridContoursTabDrivesItsNodesKeys) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  LoadResult r = load_string(app, R"(
meta: { min_libcvc: "0.0.0" }
import: cvc://components/volume/volume_grid.ari
windows:
  - include: volume_grid
    args: { node: skull, id: skull_grid }
  - window: Own
    children:
      - include: volume_grid_contours_tab
        args: { node: skull, id: own }
)");
  ASSERT_TRUE(r.ok) << r.error;
  std::vector<const Widget *> windows;
  collect(r.root, Kind::Window, windows);
  ASSERT_EQ(windows.size(), 2u);
  std::vector<const Widget *> all_tabs;
  collect(*windows[0], Kind::Tabs, all_tabs);
  bool titled = false; // the panel's (the view switch is a tabs: too)
  for (const Widget *t : all_tabs)
    titled = titled || std::find(t->tab_titles.begin(), t->tab_titles.end(), "Contours") !=
                           t->tab_titles.end();
  EXPECT_TRUE(titled) << "the panel has a tab titled Contours";
  for (const Widget *w : windows) {
    std::vector<std::string> keys;
    collect_key_strings(*w, keys);
    const std::string g = "graphics.root.children.skull.grid.";
    for (const char *want : {"objects",
                             "objects.{i}.name",
                             "objects.{i}.color",
                             "objects.{i}.interpolation",
                             "objects.{i}.samples",
                             "objects.{i}.visible",
                             "objects.{i}.curves",
                             "contour.active",
                             "contour.info",
                             "contour.selected",
                             "contour.show",
                             "contour.control_points",
                             "contour.show_3d",
                             "contour.snap",
                             "contour.point_size",
                             "contour.auto_tile",
                             "contour.show_surfaces",
                             "contour.surface_opacity",
                             "tile.progress",
                             "tile.phase",
                             "tile.status",
                             "tile.curation_delta",
                             "tile.cap_ends",
                             "files.contours"})
      EXPECT_NE(std::find(keys.begin(), keys.end(), g + want), keys.end())
          << w->label << ": " << g + want;
    for (const std::string &k : keys)
      if (k.find("{i}") == std::string::npos)
        EXPECT_EQ(k.find('{'), std::string::npos) << k;
  }
  std::vector<const Widget *> radios;
  collect(*windows[0], Kind::Radio, radios);
  bool contours = false;
  for (const Widget *w : radios)
    if (w->bind == "graphics.root.children.skull.grid.tool")
      contours = std::find(w->values.begin(), w->values.end(), "contours") != w->values.end();
  EXPECT_TRUE(contours) << "the tool radio offers contours";

  namespace fs = std::filesystem;
  const fs::path doc = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path() /
                       "examples" / "ariadne" / "documents" / "volume_grid_contours.ari";
  if (!fs::exists(doc))
    GTEST_SKIP() << "demo not found at " << doc.string();
  cvc::app demo_app;
  ASSERT_TRUE(register_source_components(demo_app));
  LoadResult d = load_file(demo_app, doc.string());
  ASSERT_TRUE(d.ok) << d.error;
  for (const std::string &w : d.warnings)
    EXPECT_TRUE(w.find("'viewport' has no registered handler") != std::string::npos ||
                w.find("generate: sdf is not a generator this build has") != std::string::npos)
        << w;
  ASSERT_EQ(d.scene.nodes.size(), 1u);
  EXPECT_EQ(d.scene.nodes[0].type, "volume_grid");
  EXPECT_NE(d.scene.nodes[0].props.find("objects"), nullptr);
}

// The shared-volume demo (docs/roadmap/DATA_FROM_STATE_TREE.md, D1): a volren and a volume_grid
// over one data: entry, and a Filter window.
TEST(AriadneComponents, VolumeSharedDemoLoadsClean) {
  SKIP_WITHOUT_YAML();
  namespace fs = std::filesystem;
  const fs::path doc = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path() /
                       "examples" / "ariadne" / "documents" / "volume_shared.ari";
  if (!fs::exists(doc))
    GTEST_SKIP() << "demo not found at " << doc.string();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    EXPECT_TRUE(w.find("'viewport' has no registered handler") != std::string::npos ||
                w.find("generate: sdf is not a generator this build has") != std::string::npos)
        << w;
  ASSERT_EQ(r.scene.nodes.size(), 2u);
  EXPECT_EQ(r.scene.nodes[0].type, "volren");
  EXPECT_EQ(r.scene.nodes[0].source_data, "bunny");
  EXPECT_EQ(r.scene.nodes[1].type, "volume_grid");
  EXPECT_EQ(r.scene.nodes[1].source_data, "bunny");
  EXPECT_NE(find(r.root, Kind::Window, "Filter"), nullptr);
  EXPECT_NE(find(r.root, Kind::Window, "Volume grid"), nullptr);
}

// The molecule_view demo: two molecule nodes on one data: entry (a PDB file, decoded as a
// molecule), a molecule_view window for each, and the Pick window's viewport.
TEST(AriadneComponents, MoleculeViewDemoLoadsClean) {
  SKIP_WITHOUT_YAML();
  namespace fs = std::filesystem;
  const fs::path doc = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path() /
                       "examples" / "ariadne" / "documents" / "molecule_view.ari";
  if (!fs::exists(doc))
    GTEST_SKIP() << "demo not found at " << doc.string();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    EXPECT_NE(w.find("'viewport' has no registered handler"), std::string::npos) << w;
  ASSERT_EQ(r.scene.nodes.size(), 2u);
  for (const auto &n : r.scene.nodes) {
    EXPECT_EQ(n.type, "molecule");
    EXPECT_EQ(n.source_data, "grl");
  }
  EXPECT_NE(find(r.root, Kind::Window, "Protein"), nullptr);
  EXPECT_NE(find(r.root, Kind::Window, "Hetero groups"), nullptr);
  EXPECT_NE(find(r.root, Kind::Window, "Pick"), nullptr);
}

// The protein_features_lab demo (VOLROVER-TEXMOL-APPS-ROADMAP.md T5b): the pocket_tunnel and
// secondary_structures components over one data: entry (1GRL's surface, cvcGL's mesh generator),
// each window from its args, and four scene nodes drawing the dataset's outputs.
TEST(AriadneComponents, ProteinFeaturesDemoLoadsClean) {
  SKIP_WITHOUT_YAML();
  namespace fs = std::filesystem;
  const fs::path doc = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path() /
                       "examples" / "ariadne" / "documents" / "protein_features_lab.ari";
  if (!fs::exists(doc))
    GTEST_SKIP() << "demo not found at " << doc.string();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.schema_issues.empty()) << r.schema_issues.front().text();
  // The mesh generator is cvcGL's: this core-only loader has none, and says so.
  for (const std::string &w : r.warnings)
    EXPECT_NE(w.find("generate: mesh is not a generator this build has"), std::string::npos) << w;
  ASSERT_EQ(r.scene.nodes.size(), 4u);
  for (const auto &n : r.scene.nodes)
    EXPECT_EQ(n.source_data, "grl") << n.id;
  EXPECT_NE(find(r.root, Kind::Window, "Pockets and tunnels"), nullptr);
  EXPECT_NE(find(r.root, Kind::Window, "Secondary structures"), nullptr);
}

// The volume_filters component (components/volume/volume_filters.ari,
// VOLROVER-TEXMOL-APPS-ROADMAP.md V0) resolves from its collection's path and loads clean: one
// window, its args substituted into every key, the four filters' widgets bound under its keys, and
// its functions with it.
TEST(AriadneComponents, VolumeFiltersComponentLoadsClean) {
  SKIP_WITHOUT_YAML();
  namespace fs = std::filesystem;
  const fs::path ariadne_dir = fs::path(__FILE__).parent_path().parent_path() / "ariadne";
  const fs::path file = ariadne_dir / "components" / "volume" / "volume_filters.ari";
  if (!fs::exists(file))
    GTEST_SKIP() << "component sources not found at " << file.string();
  cvc::app app;
  {
    ScopedEnv hermetic("CVC_ARIADNE_PATH", nullptr); // the source tree only
    register_cvc_uri_handler(app, {ariadne_dir.string()});
  }
  const UriResult src = resolve(app, "cvc://components/volume/volume_filters.ari");
  std::error_code ec;
  ASSERT_TRUE(src.ok) << src.error;
  EXPECT_TRUE(fs::equivalent(fs::path(src.canonical), file, ec)) << src.canonical;
  LoadResult r = load_string(app, "meta: { min_libcvc: \"4.0.0\" }\n"
                                  "import: cvc://components/volume/volume_filters.ari\n"
                                  "windows:\n  - include: volume_filters\n"
                                  "    args: { data: ct, keys: work.vf, title: CT filters }\n");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.schema_issues.empty()) << r.schema_issues.front().text();
  for (const std::string &w : r.warnings)
    ADD_FAILURE() << w;
  const Widget *win = find(r.root, Kind::Window, "CT filters");
  ASSERT_NE(win, nullptr);
  std::vector<std::string> binds;
  const std::function<void(const Widget &)> walk = [&](const Widget &w) {
    if (!w.bind.empty())
      binds.push_back(w.bind);
    for (const Widget &c : w.children)
      walk(c);
  };
  walk(*win);
  for (const char *key :
       {"work.vf.filter", "work.vf.radiometric_sigma", "work.vf.spatial_sigma", "work.vf.radius",
        "work.vf.contrast.resistor", "work.vf.anisotropic.iterations", "work.vf.gdtv.exponent",
        "work.vf.gdtv.lambda", "work.vf.gdtv.iterations", "work.vf.gdtv.neighbours",
        "work.vf.apply", "work.vf.job.progress", "work.vf.job.status", "data.ct.status"})
    EXPECT_NE(std::find(binds.begin(), binds.end(), key), binds.end()) << key;
  for (const std::string &b : binds)
    EXPECT_EQ(b.find('{'), std::string::npos) << "an arg left unsubstituted: " << b;
  for (const char *fn : {"volume-filters-run", "volume-filters-apply", "volume-filters-step",
                         "volume-filters-params"})
    EXPECT_TRUE(std::any_of(r.functions.begin(), r.functions.end(),
                            [&](const FunctionDef &f) { return f.name == fn; }))
        << fn << " comes with the import";
}

// The volume filters demo: the CT as a data: entry, its original item on the Before plane and its
// volume on the After plane and three 3D planes, the Filters window over it, the Before and after
// window and a 3D view.
TEST(AriadneComponents, VolumeFiltersDemoLoadsClean) {
  SKIP_WITHOUT_YAML();
  namespace fs = std::filesystem;
  const fs::path doc = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path() /
                       "examples" / "ariadne" / "documents" / "volume_filters.ari";
  if (!fs::exists(doc))
    GTEST_SKIP() << "demo not found at " << doc.string();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    EXPECT_NE(w.find("'viewport' has no registered handler"), std::string::npos) << w;
  ASSERT_EQ(r.scene.nodes.size(), 5u);
  for (const auto &n : r.scene.nodes) {
    EXPECT_EQ(n.type, "volume_slice");
    EXPECT_EQ(n.source_data, "ct");
    // Only the Before plane views the original item; the rest view the volume filters replace.
    EXPECT_EQ(n.source_item, n.id == "before_c" ? "original" : "") << n.id;
  }
  EXPECT_NE(find(r.root, Kind::Window, "Filters"), nullptr);
  EXPECT_NE(find(r.root, Kind::Window, "Before and after"), nullptr);
  EXPECT_NE(find(r.root, Kind::Window, "3D"), nullptr);
}

// The volume_render demo: one volume_render node on a data: entry, a Renderer combo bound to its
// renderer key, and the transfer function editor on its model.
TEST(AriadneComponents, VolumeRenderDemoLoadsClean) {
  SKIP_WITHOUT_YAML();
  namespace fs = std::filesystem;
  const fs::path doc = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path() /
                       "examples" / "ariadne" / "documents" / "volume_render.ari";
  if (!fs::exists(doc))
    GTEST_SKIP() << "demo not found at " << doc.string();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  // cvcGL registers the sdf generator (the volume, data.bunny), not this test.
  for (const std::string &w : r.warnings)
    EXPECT_NE(w.find("generate: sdf is not a generator this build has"), std::string::npos) << w;
  ASSERT_EQ(r.scene.nodes.size(), 1u);
  EXPECT_EQ(r.scene.nodes[0].type, "volume_render");
  EXPECT_EQ(r.scene.nodes[0].source_data, "bunny");
  const Widget *renderer = find(r.root, Kind::Combo, "Renderer");
  ASSERT_NE(renderer, nullptr);
  EXPECT_EQ(renderer->bind, "graphics.root.children.bunny.renderer");
}

// A slider's range: key is the bound key's min and max; anything else warns and keeps lo: / hi:.
TEST(AriadneLoader, SliderRangeFromKey) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  LoadResult r = load_string(app, R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - slider_int: Plane
        bind: grid.slice.z
        range: key
      - slider_float: Scale
        bind: grid.scale
        range: key
      - slider_int: Odd
        bind: grid.odd
        range: data
)");
  ASSERT_TRUE(r.ok) << r.error;
  const std::vector<std::string> warnings = loader_warnings(r);
  ASSERT_EQ(warnings.size(), 1u);
  EXPECT_NE(warnings[0].find("range: 'data'"), std::string::npos) << warnings[0];
  EXPECT_TRUE(has_schema_issue(r, "/windows/0/children/2/range"));
  const Widget *plane = find(r.root, Kind::SliderInt, "Plane");
  const Widget *scale = find(r.root, Kind::SliderFloat, "Scale");
  const Widget *odd = find(r.root, Kind::SliderInt, "Odd");
  ASSERT_TRUE(plane && scale && odd);
  EXPECT_TRUE(plane->range_from_key);
  EXPECT_TRUE(scale->range_from_key);
  EXPECT_FALSE(odd->range_from_key);
}

TEST(AriadneComponents, TransferFunctionDemoLoadsClean) {
  SKIP_WITHOUT_YAML();
  namespace fs = std::filesystem;
  const fs::path doc = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path() /
                       "examples" / "ariadne" / "documents" / "transfer_function.ari";
  if (!fs::exists(doc))
    GTEST_SKIP() << "demo not found at " << doc.string();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front();
  std::vector<const Widget *> editors;
  collect(r.root, Kind::TfEditor, editors);
  ASSERT_EQ(editors.size(), 2u); // one per volume node, each its own instance
  EXPECT_EQ(editors[0]->bind, "graphics.root.children.bunny_volume.transfer_function");
  EXPECT_EQ(editors[1]->bind, "graphics.root.children.bunny_slices.transfer_function");
  EXPECT_NE(editors[0]->id, editors[1]->id);
  const Widget *w = find(r.root, Kind::Window, "Raycast transfer function");
  ASSERT_NE(w, nullptr);
  EXPECT_TRUE(w->has_pos);
  ASSERT_EQ(r.scene.nodes.size(), 3u);
  EXPECT_TRUE(r.scene.nodes[0].has_volren);
  EXPECT_TRUE(r.scene.nodes[1].has_volslice);
}

// Every shipped example says what it needs from its host (requires:, roadmap §7.6), so a runner
// that lacks it refuses the load with one clear error instead of failing in the middle of a run.
// A document with a scene: needs a scene renderer, which arigl has and ari does not, unless it is a
// world that runs headless (scene.physics: its physics and bodies, on every host; world_gym.ari).
TEST(AriadneComponents, ShippedExamplesDeclareWhatTheyNeed) {
  SKIP_WITHOUT_YAML();
  namespace fs = std::filesystem;
  const fs::path dir = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path() /
                       "examples" / "ariadne";
  if (!fs::exists(dir))
    GTEST_SKIP() << "examples not found at " << dir.string();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  int seen = 0;
  for (const fs::directory_entry &e : fs::recursive_directory_iterator(dir)) {
    if (!e.is_regular_file() || e.path().extension() != ".ari")
      continue;
    const std::string name = e.path().lexically_relative(dir).generic_string();
    LoadResult r = load_file(app, e.path().string());
    ASSERT_TRUE(r.ok) << name << ": " << r.error;
    ++seen;
    EXPECT_FALSE(r.requirements.empty()) << name << " has no requires: block";
    if (r.scene.any()) {
      const auto it =
          std::find_if(r.requirements.begin(), r.requirements.end(), [](const HostRequirement &q) {
            return q.name == "gl.scene" || q.name == "scene.physics";
          });
      ASSERT_NE(it, r.requirements.end())
          << name << " has a scene: but requires neither gl.scene nor scene.physics";
      EXPECT_FALSE(it->optional) << name << " lists " << it->name << " as optional";
    }
    // A shader: block runs only where the scene runs the document's GLSL; the example says
    // whether it can do without (optional) or not.
    const std::function<bool(const std::vector<SceneNode> &)> shaded =
        [&](const std::vector<SceneNode> &nodes) {
          return std::any_of(nodes.begin(), nodes.end(), [&](const SceneNode &n) {
            return n.shader.present || shaded(n.children);
          });
        };
    if (shaded(r.scene.nodes))
      EXPECT_TRUE(
          std::any_of(r.requirements.begin(), r.requirements.end(),
                      [](const HostRequirement &q) { return q.name == "gl.scene.shaders"; }))
          << name << " has a shader: block but does not list gl.scene.shaders";
  }
  EXPECT_GE(seen, 18); // the examples under examples/ariadne
}

// ── §6.6 functions: ────────────────────────────────────────────────────────────────────────────

namespace {
std::vector<std::string> names_of(const std::vector<FunctionDef> &defs) {
  std::vector<std::string> out;
  for (const FunctionDef &d : defs)
    out.push_back(d.name);
  return out;
}
} // namespace

TEST(AriadneFunctions, BlockSplitsIntoDefunsInOrder) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"ARI(
meta: { min_libcvc: "0.0.0" }
root: [ { text: hi } ]
functions: |
  ; helpers
  (defun double (x) (* 2 x))   ; a ) in a comment
  (defun greet (name)
    (str-concat "hi (" name ")"))
)ARI");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(names_of(r.functions), (std::vector<std::string>{"double", "greet"}));
  EXPECT_EQ(r.functions[0].source, "(defun double (x) (* 2 x))");
  EXPECT_EQ(r.functions[1].source, "(defun greet (name)\n  (str-concat \"hi (\" name \")\"))");
  ASSERT_TRUE(r.root.functions);
  EXPECT_EQ(r.root.functions->prelude, r.functions[0].source + "\n" + r.functions[1].source + "\n");
  for (const std::string &w : r.warnings)
    EXPECT_EQ(w.find("functions:"), std::string::npos) << w;
}

TEST(AriadneFunctions, OnlyDefunsAndLaterWins) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
functions: |
  (defun f (x) 1)
  (set g 2)
  loose
  (defun (x) 3)
  (defun f (x) 4)
  (defun broken (x
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(names_of(r.functions), (std::vector<std::string>{"f"}));
  EXPECT_EQ(r.functions[0].source, "(defun f (x) 4)");
  EXPECT_TRUE(has_warning(r, "functions: holds only (defun name (params) body...) forms — "
                             "skipped: (set g 2)"));
  EXPECT_TRUE(has_warning(r, "skipped: loose"));
  EXPECT_TRUE(has_warning(r, "skipped: (defun (x) 3)"));
  EXPECT_TRUE(has_warning(r, "functions: 'f' is defined twice"));
  EXPECT_TRUE(has_warning(r, "functions: a form does not parse"));
  LoadResult bad = fresh_load("meta: { min_libcvc: \"0.0.0\" }\nfunctions: [ a ]\n");
  EXPECT_TRUE(bad.functions.empty());
  EXPECT_TRUE(has_warning(bad, "functions: must be a scalar"));
}

TEST(AriadneFunctions, ImportMergesAndOwnWins) {
  SKIP_WITHOUT_YAML();
  const std::string a = write_temp_ari("fn_lib_a.ari", "functions: |\n"
                                                       "  (defun one () 1)\n"
                                                       "  (defun shared () \"a\")\n");
  const std::string b = write_temp_ari("fn_lib_b.ari", "functions: |\n"
                                                       "  (defun shared () \"b\")\n"
                                                       "  (defun two () 2)\n");
  const std::string doc =
      write_temp_ari("fn_importer.ari", "meta: { min_libcvc: \"0.0.0\" }\n"
                                        "import: [fn_lib_a.ari, fn_lib_b.ari]\n"
                                        "functions: |\n  (defun one () \"mine\")\n"
                                        "root: [ { text: hi } ]\n");
  LoadResult r = fresh_load_file(doc);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(names_of(r.functions), (std::vector<std::string>{"one", "shared", "two"}));
  EXPECT_EQ(r.functions[0].source, "(defun one () \"mine\")"); // own replaces the import's
  EXPECT_EQ(r.functions[1].source, "(defun shared () \"b\")"); // the later import's
  EXPECT_TRUE(has_warning(r, "functions: 'shared' is defined by two imports"));
  EXPECT_FALSE(has_warning(r, "'one'"));
}

// §13 a test-only library (meta: test_only) is imported only while the app runs tests
// (set_test_run, as ari test's DocumentTest does): elsewhere the import is skipped with a warning,
// its units and functions with it, so a stub never replaces a host's verb in a running app.
// Loaded as the document itself, it loads either way.
TEST(AriadneFunctions, ATestOnlyLibraryIsImportedOnlyIntoATestRun) {
  SKIP_WITHOUT_YAML();
  const std::string lib =
      write_temp_ari("fn_test_only_lib.ari", "meta: { min_libcvc: \"0.0.0\", test_only: true }\n"
                                             "functions: |\n  (defun http-get (url) \"stubbed\")\n"
                                             "units:\n  stub_panel: { text: stub }\n");
  const std::string doc = write_temp_ari("fn_test_only_user.ari",
                                         "meta: { min_libcvc: \"0.0.0\" }\n"
                                         "import: [fn_test_only_lib.ari, fn_test_only_other.ari]\n"
                                         "root: [ { text: hi } ]\n");
  write_temp_ari("fn_test_only_other.ari", "functions: |\n  (defun two () 2)\n");
  cvc::app app;
  EXPECT_FALSE(test_run(app)) << "off by default";
  LoadResult r = load_file(app, doc);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(names_of(r.functions), (std::vector<std::string>{"two"})) << "the other import's";
  EXPECT_TRUE(has_warning(r, "import 'fn_test_only_lib.ari' is a test-only library (meta: "
                             "test_only), which only a test run (ari test, arigl test) imports"));
  const LoadResult alone = load_file(app, lib);
  ASSERT_TRUE(alone.ok) << alone.error;
  EXPECT_EQ(names_of(alone.functions), (std::vector<std::string>{"http-get"}));

  set_test_run(app, true);
  EXPECT_TRUE(test_run(app));
  r = load_file(app, doc);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(names_of(r.functions), (std::vector<std::string>{"http-get", "two"}));
  EXPECT_FALSE(has_warning(r, "test-only"));
  cvc::app other;
  EXPECT_FALSE(test_run(other)) << "an app's own";
}

// The shipped stubs (src/cvc/ariadne/testing): cvc://testing/stubs.ari and room.ari import clean
// into a test run, room.ari bringing stubs.ari, and neither imports into anything else.
TEST(AriadneFunctions, TheShippedStubsImportIntoATestRunOnly) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  if (!register_source_components(app))
    GTEST_SKIP() << "component sources not found";
  const std::string doc = "meta: { min_libcvc: \"0.0.0\" }\n"
                          "import: [cvc://testing/room.ari]\n"
                          "root: [ { text: hi } ]\n";
  LoadResult r = load_string(app, doc);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.functions.empty());
  EXPECT_TRUE(has_warning(r, "is a test-only library"));
  // Loaded as the document itself, room.ari imports stubs.ari: a test-only library may import
  // another.
  const UriResult room = resolve(app, "cvc://testing/room.ari");
  ASSERT_TRUE(room.ok) << room.error;
  const LoadResult direct = load_file(app, room.canonical);
  ASSERT_TRUE(direct.ok) << direct.error;
  EXPECT_FALSE(has_warning(direct, "test-only"));
  const std::vector<std::string> own = names_of(direct.functions);
  EXPECT_NE(std::find(own.begin(), own.end(), "stub-call-or"), own.end());
  set_test_run(app, true);
  r = load_string(app, doc);
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    ADD_FAILURE() << w;
  const std::vector<std::string> names = names_of(r.functions);
  for (const char *f : {"stub-call", "stub-call-or", "stub-reply", "stub-replies", "stub-raise",
                        "stub-count", "stub-calls", "stub-last", "stub-reset", "room-fake-message",
                        "room-fake-join", "chat-rev", "chat-post", "room-roster"})
    EXPECT_NE(std::find(names.begin(), names.end(), f), names.end()) << f;
}

TEST(AriadneFunctions, AMountGetsOnlyWhatItIsGranted) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("fn_mod.ari", "functions: |\n  (defun own () 0)\n"
                               "init: (state-set \"x\" (str (quad 1)))\n"
                               "root: [ { text: m } ]\n");
  write_temp_ari("fn_mod_redefines.ari", "functions: |\n  (defun quad (x) 0)\n"
                                         "root: [ { text: m } ]\n");
  const std::string doc = write_temp_ari("fn_parent.ari", R"(
meta: { min_libcvc: "0.0.0" }
functions: |
  (defun double (x) (* 2 x))
  (defun quad (x) (double (double x)))
  (defun unrelated () 7)
root:
  - load: fn_mod.ari
    as: granted
    functions: [quad]
  - load: fn_mod.ari
    as: bare
  - load: fn_mod.ari
    as: all
    functions: "*"
  - load: fn_mod.ari
    as: one
    functions: quad
  - load: fn_mod.ari
    as: missing
    functions: [nope]
  - load: fn_mod_redefines.ari
    as: redefines
    functions: [quad]
)");
  LoadResult r = fresh_load_file(doc);
  ASSERT_TRUE(r.ok) << r.error;
  const auto scope_names = [&](const char *as) {
    const Widget *m = find_scope(r.root, std::string("includes.") + as);
    EXPECT_NE(m, nullptr) << as;
    EXPECT_TRUE(m && m->functions) << as; // every mount is a function scope, even an empty one
    return m && m->functions ? names_of(m->functions->defs) : std::vector<std::string>{"?"};
  };
  // quad brings double, which it calls; the module's own come after.
  EXPECT_EQ(scope_names("granted"), (std::vector<std::string>{"double", "quad", "own"}));
  EXPECT_EQ(scope_names("bare"), (std::vector<std::string>{"own"}));
  EXPECT_EQ(scope_names("all"), (std::vector<std::string>{"double", "quad", "unrelated", "own"}));
  EXPECT_EQ(scope_names("one"), (std::vector<std::string>{"double", "quad", "own"}));
  EXPECT_EQ(scope_names("missing"), (std::vector<std::string>{"own"}));
  EXPECT_TRUE(has_warning(r, "functions: grants 'nope', which this document's functions: do not "
                             "define"));
  EXPECT_EQ(scope_names("redefines"), (std::vector<std::string>{"double", "quad"}));
  EXPECT_TRUE(has_warning(r, "functions: 'quad' replaces the function of that name its mount "
                             "granted"));
  const Widget *granted = find_scope(r.root, "includes.granted");
  ASSERT_NE(granted, nullptr);
  EXPECT_EQ(granted->functions->prelude, "(defun double (x) (* 2 x))\n"
                                         "(defun quad (x) (double (double x)))\n"
                                         "(defun own () 0)\n");
}

// A grant passes down: a module can grant on what it was granted.
TEST(AriadneFunctions, GrantsChainThroughNestedMounts) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("fn_inner.ari", "root: [ { text: inner } ]\n");
  write_temp_ari("fn_middle.ari", "root:\n  - load: fn_inner.ari\n    as: inner\n"
                                  "    functions: [double]\n");
  const std::string doc =
      write_temp_ari("fn_outer.ari", "meta: { min_libcvc: \"0.0.0\" }\n"
                                     "functions: |\n  (defun double (x) (* 2 x))\n"
                                     "root:\n  - load: fn_middle.ari\n    as: middle\n"
                                     "    functions: [double]\n");
  LoadResult r = fresh_load_file(doc);
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *inner = find_scope(r.root, "includes.inner");
  ASSERT_TRUE(inner && inner->functions);
  EXPECT_EQ(names_of(inner->functions->defs), (std::vector<std::string>{"double"}));
}

// §5.30 context_menu: on a window, a group, a viewport and the document's top level: its items as a
// menu's, its id kept for contributes: (SH9), a list or { id, items }.
TEST(AriadneLoader, ContextMenusParseOnWindowsGroupsViewportsAndTheDocument) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  register_known_widget_type(app, "viewport"); // cvcGL's, which this test has not got
  const LoadResult r = load_string(app, R"(
meta: { min_libcvc: "0.0.0" }
context_menu:
  id: scene
  items:
    - { menu_item: Spawn here, on: (state-set "spawned" "1") }
windows:
  - window: Map
    id: map
    context_menu:
      - { menu_item: Reset view, on: (state-set "reset" "1") }
      - separator
      - menu: More
        items:
          - { menu_item: Close, on: (state-set "closed" "1") }
    children:
      - group:
        id: card
        context_menu: { id: card_menu, items: [{ menu_item: Open, on: open }] }
        children: [ "a card" ]
      - type: viewport
        view: overview
        context_menu:
          - menu_item: Flatten
            visible_when: (= (get-attr event "node") "terrain")
            on: (state-set "flat" (get-attr event "node"))
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << r.warnings.front();
  // The document's own, over the main view: named, so contributes: can add to it later.
  EXPECT_TRUE(r.root.context_menu);
  EXPECT_EQ(r.root.context_menu_id, "scene");
  ASSERT_EQ(r.root.context_items.size(), 1u);
  EXPECT_EQ(r.root.context_items[0].kind, Kind::MenuItemAction);
  EXPECT_EQ(r.root.context_items[0].label, "Spawn here");
  // A window's, as a list: no id, so it takes items from no one.
  const Widget *map = find(r.root, Kind::Window, "Map");
  ASSERT_NE(map, nullptr);
  EXPECT_TRUE(map->context_menu);
  EXPECT_TRUE(map->context_menu_id.empty());
  ASSERT_EQ(map->context_items.size(), 3u);
  EXPECT_EQ(map->context_items[1].kind, Kind::Separator);
  EXPECT_EQ(map->context_items[2].kind, Kind::Menu);
  ASSERT_EQ(map->context_items[2].children.size(), 1u);
  EXPECT_EQ(map->context_items[2].children[0].label, "Close");
  // Its items are not its children: the window's body is the group and the viewport.
  EXPECT_EQ(find(*map, Kind::MenuItemAction, "Reset view"), nullptr);
  // A group's, as { id, items }.
  const Widget *card = nullptr;
  for (const Widget &c : map->children)
    if (c.kind == Kind::Group && c.id == "card")
      card = &c;
  ASSERT_NE(card, nullptr);
  EXPECT_TRUE(card->context_menu);
  EXPECT_EQ(card->context_menu_id, "card_menu");
  ASSERT_EQ(card->context_items.size(), 1u);
  EXPECT_EQ(card->context_items[0].on, "open");
  // A viewport's, its items' visible_when kept; the key does not reach the widget's props.
  const Widget *view = find(*map, Kind::Custom);
  ASSERT_NE(view, nullptr);
  EXPECT_EQ(view->custom_type, "viewport");
  EXPECT_TRUE(view->context_menu);
  EXPECT_FALSE(view->props.has("context_menu"));
  ASSERT_EQ(view->context_items.size(), 1u);
  EXPECT_EQ(view->context_items[0].visible_when, "(= (get-attr event \"node\") \"terrain\")");
  // A document without one has none.
  const LoadResult plain =
      fresh_load("meta: { min_libcvc: \"0.0.0\" }\nwindows: [{ window: W }]\n");
  ASSERT_TRUE(plain.ok) << plain.error;
  EXPECT_FALSE(plain.root.context_menu);
}

TEST(AriadneLoader, AContextMenuInTheWrongPlaceOrShapeWarns) {
  SKIP_WITHOUT_YAML();
  const auto warned = [](const LoadResult &r, const std::string &what) {
    for (const std::string &w : r.warnings)
      if (w.find(what) != std::string::npos)
        return true;
    return false;
  };
  // On a button: menus go on a window, a group, a viewport, a table, a tree or the document.
  LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: W
    children:
      - button: Go
        on: go
        context_menu: [{ menu_item: X, on: x }]
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(warned(r, "context_menu: goes on a window, a group, a viewport, a table, a tree, a "
                        "canvas or the document"));
  EXPECT_FALSE(find(r.root, Kind::Button, "Go")->context_menu);
  // A map with a key it does not take, a scalar, an id that is not a name.
  r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
windows:
  - window: A
    context_menu: { id: a, items: [], title: nope }
  - window: B
    context_menu: just text
  - window: C
    context_menu: { id: [x], items: [{ menu_item: X, on: x }] }
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(warned(r, "context_menu: has no key 'title'"));
  EXPECT_TRUE(warned(r, "context_menu: is a list of items or { id: <name>, items: [...] }"));
  EXPECT_TRUE(warned(r, "context_menu: id: is a name"));
  EXPECT_TRUE(find(r.root, Kind::Window, "A")->context_menu); // its id still names it
  EXPECT_EQ(find(r.root, Kind::Window, "A")->context_menu_id, "a");
  EXPECT_FALSE(find(r.root, Kind::Window, "B")->context_menu);
  EXPECT_EQ(find(r.root, Kind::Window, "C")->context_items.size(), 1u);
  // A loaded document's top-level menu: the main view is the outermost document's.
  const std::string frag = write_temp_ari("ctx_fragment.ari", R"(
meta: { min_libcvc: "0.0.0" }
context_menu: [{ menu_item: Mine, on: mine }]
windows:
  - window: Inner
    context_menu: [{ menu_item: Kept, on: kept }]
)");
  r = fresh_load("meta: { min_libcvc: \"0.0.0\" }\nroot:\n  - load: " + frag + "\n    as: inner\n");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(warned(r, "the fragment's top-level context_menu: is ignored"));
  EXPECT_FALSE(r.root.context_menu);
  const Widget *inner = find(r.root, Kind::Window, "Inner");
  ASSERT_NE(inner, nullptr);
  EXPECT_TRUE(inner->context_menu) << "its windows keep theirs";
}

// docs/roadmap/ARIADNE_SHELL.md 4.2 a mounts: slot: its key, allow: and catalog: (a list, or a
// bound key), the document's directory for its entries; the schema knows it; and a data: entry's
// uri from an argument (4.1).
TEST(AriadneLoader, MountsSlotAndADataUriFromAnArgument) {
  SKIP_WITHOUT_YAML();
  LoadResult r = fresh_load(R"(meta: { min_libcvc: "0.0.0" }
args:
  catalog: { type: string }
data:
  catalog: { uri: { arg: catalog }, as: json }
root:
  - mounts: shell.apps
    allow: { bind: shell.allow }
    catalog: [a.ari, apps/]
  - mounts: other
    allow: docs/
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.schema_issues.empty()) << r.schema_issues.front().text();
  const Widget *m = find(r.root, Kind::Mounts);
  ASSERT_NE(m, nullptr);
  EXPECT_EQ(m->bind, "shell.apps");
  ASSERT_TRUE(m->mounts);
  EXPECT_EQ(m->mounts->allow_bind, "shell.allow");
  EXPECT_TRUE(m->mounts->allow.empty());
  EXPECT_EQ(m->mounts->catalog, (std::vector<std::string>{"a.ari", "apps/"}));
  EXPECT_EQ(count(r.root, Kind::Mounts), 2);
  ASSERT_EQ(r.data.size(), 1u);
  EXPECT_EQ(r.data[0].uri_arg, "catalog");
  EXPECT_TRUE(r.data[0].uri.empty()) << "filled in from the command line";
  // A misspelt key under mounts: breaks the schema; a mounts: with no key warns.
  LoadResult bad =
      fresh_load("meta: { min_libcvc: \"0.0.0\" }\nroot:\n  - mounts: x\n    alow: y\n");
  ASSERT_TRUE(bad.ok);
  EXPECT_TRUE(has_schema_issue(bad, "/root/0/alow") || has_schema_issue(bad, "/root/0"));
  LoadResult empty = fresh_load("meta: { min_libcvc: \"0.0.0\" }\nroot:\n  - mounts: \"\"\n");
  ASSERT_TRUE(empty.ok);
  EXPECT_TRUE(has_warning(empty, "mounts: needs a state key"));
  LoadResult noarg =
      fresh_load("meta: { min_libcvc: \"0.0.0\" }\ndata:\n  d: { uri: { arg: \"\" } }\n");
  ASSERT_TRUE(noarg.ok);
  EXPECT_TRUE(noarg.data.empty());
}

// A mounts: slot's opening: and processes: take x- keys without a word, as the schema does; a key
// neither knows still warns.
TEST(AriadneLoader, AMountsSlotsOpeningAndProcessesSkipXKeys) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(meta: { min_libcvc: "0.0.0" }
root:
  - mounts: apps
    opening: { open: catalog, x-note: for tools }
    processes: { own: true, x-note: { any: thing } }
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << ::testing::PrintToString(r.warnings);
  EXPECT_TRUE(r.schema_issues.empty()) << r.schema_issues.front().text();
  const Widget *m = find(r.root, Kind::Mounts);
  ASSERT_NE(m, nullptr);
  ASSERT_TRUE(m->mounts && m->mounts->opening && m->mounts->processes);
  EXPECT_EQ(m->mounts->opening->open, "catalog");
  EXPECT_EQ(m->mounts->processes->own, ProcessesSpec::Own::on);
  const LoadResult bad = fresh_load(R"(meta: { min_libcvc: "0.0.0" }
root:
  - mounts: apps
    opening: { note: 1 }
    processes: { note: 1 }
)");
  ASSERT_TRUE(bad.ok) << bad.error;
  EXPECT_TRUE(has_warning(bad, "opening: 'note' is not one of"))
      << ::testing::PrintToString(bad.warnings);
  EXPECT_TRUE(has_warning(bad, "processes: 'note' is not one of"));
}

// load_mount: a mounts: entry's document through the static load:'s path, stateless: the wrapper
// at includes.<as> with the fragment's init:, on_tick:, requires:, name and args substituted; why
// one is not mounted; its sources for hot reload.
TEST(AriadneLoader, LoadMountParsesAnEntrysDocument) {
  SKIP_WITHOUT_YAML();
  const std::string frag =
      write_temp_ari("mount_frag.ari", R"(meta: { name: Frag, min_libcvc: "0.0.0" }
requires: [json-parse]
init: (state-set "seeded" "1")
on_tick: (state-set "t" "{who}")
relay: { room: ops, subscribe: [svc] }
windows:
  - window: "For {who}"
)");
  const std::string dir = std::filesystem::path(frag).parent_path().string();
  cvc::app app;
  MountRequest rq;
  rq.uri = "mount_frag.ari"; // relative to the slot's document
  rq.as = "f";
  rq.args = {{"who", "ada"}};
  rq.base_dir = dir;
  const MountResult m = load_mount(app, rq);
  ASSERT_TRUE(m.ok) << m.error;
  EXPECT_EQ(m.wrapper.scope, "includes.f");
  EXPECT_EQ(m.wrapper.app_name, "Frag");
  EXPECT_NE(m.wrapper.init_script.find("seeded"), std::string::npos);
  EXPECT_NE(m.wrapper.tick_script.find("ada"), std::string::npos) << "its args substituted";
  ASSERT_EQ(m.wrapper.requirements.size(), 1u);
  EXPECT_NE(find(m.wrapper, Kind::Window, "For ada"), nullptr);
  // transfix/libcvc#1683 its relay: block, for the host to join as the application opens.
  ASSERT_NE(m.wrapper.relay, nullptr);
  ASSERT_NE(m.wrapper.relay->find("room"), nullptr);
  EXPECT_EQ(m.wrapper.relay->find("room")->as_string(), "ops");
  EXPECT_TRUE(m.warnings.empty()) << m.warnings.front();
  EXPECT_FALSE(m.has_scene);
  ASSERT_FALSE(m.sources.empty());
  EXPECT_TRUE(std::filesystem::equivalent(m.sources.front(), frag));
  EXPECT_EQ(m.source_stamps.count(m.sources.front()), 1u);
  EXPECT_TRUE(std::filesystem::equivalent(m.canonical, frag));

  rq.uri = "no_such_document.ari";
  const MountResult missing = load_mount(app, rq);
  EXPECT_FALSE(missing.ok);
  EXPECT_NE(missing.error.find("could not be resolved"), std::string::npos) << missing.error;

  rq.uri = write_temp_ari("mount_newer.ari", "meta: { min_libcvc: \"99.0.0\" }\n");
  const MountResult newer = load_mount(app, rq);
  EXPECT_FALSE(newer.ok);
  EXPECT_NE(newer.error.find("requires libcvc >= 99.0.0"), std::string::npos) << newer.error;

  rq.uri =
      write_temp_ari("mount_scene.ari", "meta: { min_libcvc: \"0.0.0\" }\nscene:\n  nodes: []\n");
  const MountResult scene = load_mount(app, rq);
  EXPECT_TRUE(scene.ok) << scene.error;
  EXPECT_TRUE(scene.has_scene) << "the host decides (gl.scene)";
}

// docs/roadmap/ARIADNE_SHELL.md 4.3 (SH3): a fragment's scene:, scenes:, data:, assets: and keys:
// are parsed and carried on the mount, for a static load: and a mounts: entry alike, each node's
// and dataset's relative paths against the fragment's own directory; one with a scene: gets its
// scene window (a window in its tree, titled by its name, with its scene's own view); the load:'s
// view: and in_background: are kept; a dataset whose URI is an argument the fragment declares no
// args: for is left out (ariadne_grants_test: one it declares takes its own command line).
TEST(AriadneLoader, AFragmentsSceneIsParsed) {
  SKIP_WITHOUT_YAML();
  const std::string frag =
      write_temp_ari("sh3_scene_frag.ari", R"(meta: { name: Spinner, min_libcvc: "0.0.0" }
assets:
  cube: { source: { primitive: cube } }
data:
  table: { uri: table.json, as: json }
  given: { uri: { arg: file } }
keys:
  spin:
    label: Spin
    key: S
    on: (state-set "spun" "1")
scene:
  clock: { hz: 30 }
  nodes:
    - { node: box, source: { asset: cube }, visible: show_box }
scenes:
  - scene: side
    nodes:
      - { node: ball, source: { primitive: sphere } }
windows:
  - window: Controls
)");
  const std::string dir = std::filesystem::path(frag).parent_path().string();
  write_temp_ari("sh3_data_frag.ari", "meta: { min_libcvc: \"0.0.0\" }\ndata:\n  d: d.json\n");
  write_temp_ari("sh3_plain_frag.ari",
                 "meta: { min_libcvc: \"0.0.0\" }\nwindows:\n  - window: P\n");
  const std::string main = write_temp_ari("sh3_scene_main.ari", R"(meta: { min_libcvc: "0.0.0" }
root:
  - load: sh3_scene_frag.ari
    as: spin
    view: window
    in_background: hold
  - load: sh3_data_frag.ari
    as: dat
  - load: sh3_plain_frag.ari
    as: plain
  - mounts: shell.apps
    in_background: { bind: shell.settings.hold }
)");
  LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_FALSE(r.scene.any()) << "the fragment's scene is its own, not the document's";
  EXPECT_TRUE(r.scenes.empty());
  EXPECT_TRUE(r.data.empty());
  const Widget *spin = find_scope(r.root, "includes.spin");
  ASSERT_NE(spin, nullptr);
  ASSERT_NE(spin->mount_scene, nullptr);
  const MountScene &ms = *spin->mount_scene;
  ASSERT_EQ(ms.scene.nodes.size(), 1u);
  EXPECT_EQ(ms.scene.nodes[0].id, "box");
  EXPECT_EQ(ms.scene.nodes[0].visible_bind, "show_box") << "kept relative: the mount resolves it";
  EXPECT_EQ(ms.scene.clock.hz, 30.0);
  ASSERT_EQ(ms.scene.assets.size(), 1u);
  EXPECT_EQ(ms.scene.assets[0].id, "cube");
  ASSERT_EQ(ms.scenes.size(), 1u);
  EXPECT_EQ(ms.scenes[0].id, "side");
  ASSERT_EQ(ms.data.size(), 1u) << "the argument's dataset is left out: it has no args:";
  EXPECT_EQ(ms.data[0].name, "table");
  EXPECT_TRUE(std::filesystem::equivalent(ms.data[0].base, dir)) << "relative to the fragment";
  EXPECT_EQ(ms.view, "window");
  EXPECT_EQ(ms.background, "hold");
  EXPECT_TRUE(has_warning(r, "data.given: its uri is the argument 'file'"));
  // Its scene window, in its own tree: titled by its name, with its scene's own view filling it.
  const Widget *win = find(*spin, Kind::Window, "Spinner");
  ASSERT_NE(win, nullptr);
  EXPECT_EQ(win->id, kSceneWindowId);
  EXPECT_NE(win->visible_when.find("ariadne.scene"), std::string::npos);
  ASSERT_EQ(win->children.size(), 1u);
  EXPECT_EQ(win->children[0].custom_type, "viewport");
  EXPECT_TRUE(win->children[0].props.flag("scene_window", false));
  EXPECT_TRUE(win->children[0].props.flag("fill", false));
  EXPECT_NE(find(*spin, Kind::Window, "Controls"), nullptr) << "its own windows stay";
  // Datasets alone: carried, no scene window.
  const Widget *dat = find_scope(r.root, "includes.dat");
  ASSERT_NE(dat, nullptr);
  ASSERT_NE(dat->mount_scene, nullptr);
  EXPECT_FALSE(dat->mount_scene->has_scene());
  EXPECT_EQ(dat->mount_scene->data.size(), 1u);
  EXPECT_EQ(find(*dat, Kind::Window, "sh3_data_frag"), nullptr);
  // Nothing but widgets: nothing carried.
  const Widget *plain = find_scope(r.root, "includes.plain");
  ASSERT_NE(plain, nullptr);
  EXPECT_EQ(plain->mount_scene, nullptr);
  // The slot's in_background:.
  const Widget *slot = find(r.root, Kind::Mounts);
  ASSERT_NE(slot, nullptr);
  ASSERT_NE(slot->mounts, nullptr);
  EXPECT_EQ(slot->mounts->background_bind, "shell.settings.hold");

  // A mounts: entry's document carries the same.
  cvc::app app;
  MountRequest rq;
  rq.uri = "sh3_scene_frag.ari";
  rq.as = "s";
  rq.base_dir = dir;
  const MountResult m = load_mount(app, rq);
  ASSERT_TRUE(m.ok) << m.error;
  EXPECT_TRUE(m.has_scene);
  ASSERT_NE(m.wrapper.mount_scene, nullptr);
  EXPECT_EQ(m.wrapper.mount_scene->scene.nodes.size(), 1u);
  EXPECT_EQ(m.wrapper.mount_scene->scenes.size(), 1u);
  EXPECT_EQ(m.wrapper.mount_scene->background, "") << "an entry's background is its state key's";
  EXPECT_NE(find(m.wrapper, Kind::Window, "Spinner"), nullptr);

  // view: main is kept for the Runtime, which puts the mount in the main view (ARIADNE_SHELL.md
  // 4.4, SH6); any view but window and main warns, and it shows in a window.
  LoadResult v =
      fresh_load_file(write_temp_ari("sh3_view_main.ari", R"(meta: { min_libcvc: "0.0.0" }
root:
  - load: sh3_scene_frag.ari
    as: front
    view: main
  - load: sh3_scene_frag.ari
    as: side
    view: sideways
)"));
  ASSERT_TRUE(v.ok) << v.error;
  EXPECT_FALSE(has_warning(v, "view: 'main'"));
  EXPECT_TRUE(has_warning(v, "view: 'sideways' is window or main"));
  const Widget *front = find_scope(v.root, "includes.front");
  ASSERT_NE(front, nullptr);
  ASSERT_NE(front->mount_scene, nullptr);
  EXPECT_EQ(front->mount_scene->view, "main");
  const Widget *side = find_scope(v.root, "includes.side");
  ASSERT_NE(side, nullptr);
  ASSERT_NE(side->mount_scene, nullptr);
  EXPECT_EQ(side->mount_scene->view, "window");
}

// A mounts: entry's document nests at most kMaxNesting levels, counted as a document of its own's
// are (§6.7): one a level past it is not mounted, with the nesting error, rather than mounted cut
// short where its parse stopped.
TEST(AriadneLoader, LoadMountRefusesADocumentNestedPastTheLimit) {
  SKIP_WITHOUT_YAML();
  ASSERT_EQ(kMaxNesting, 256u);
  cvc::app app;
  MountRequest rq;
  rq.as = "deep";
  rq.uri = write_temp_ari("mount_at_limit.ari", plain_nesting_doc(30, 193)); // its text at 256
  rq.base_dir = std::filesystem::path(rq.uri).parent_path().string();
  const MountResult at = load_mount(app, rq);
  ASSERT_TRUE(at.ok) << at.error;
  EXPECT_NE(find(at.wrapper, Kind::Text, "deepest"), nullptr);

  rq.uri = write_temp_ari("mount_past_limit.ari", plain_nesting_doc(30, 194)); // at 257
  const MountResult past = load_mount(app, rq);
  EXPECT_FALSE(past.ok);
  EXPECT_NE(past.error.find("a widget nested deeper than 256 levels"), std::string::npos)
      << past.error;
  EXPECT_EQ(find(past.wrapper, Kind::Text, "deepest"), nullptr);
}

// The defects docs/ARIADNE_SPEC.md §9 listed, each fixed here and checked against its rule.
namespace {
std::size_t warnings_with(const LoadResult &r, const std::string &needle) {
  std::size_t n = 0;
  for (const std::string &w : r.warnings)
    n += w.find(needle) != std::string::npos ? 1 : 0;
  return n;
}
} // namespace

// Spec §3: a fragment carries its own meta: and is gated on its own, a static load: as a mounts:
// entry is. One too new for this build is not mounted, and is not read past its meta:.
TEST(AriadneSpec, AStaticLoadFragmentTooNewIsNotMounted) {
  SKIP_WITHOUT_YAML();
  const std::string newer = write_temp_ari("spec_frag_newer.ari", R"(meta: {min_libcvc: "99.0.0"}
brand_new_block: {made: later}
root:
  - text: too new
)");
  const std::string older = write_temp_ari("spec_frag_older.ari", R"(meta: {min_libcvc: "0.0.1"}
root:
  - text: old enough
)");
  const LoadResult r = fresh_load("meta: {min_libcvc: \"0.0.0\"}\nroot:\n  - load: " + newer +
                                  "\n    as: newer\n  - load: " + older + "\n    as: older\n");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "requires libcvc >= 99.0.0"));
  EXPECT_EQ(find(r.root, Kind::Text, "too new"), nullptr);
  EXPECT_NE(find(r.root, Kind::Text, "old enough"), nullptr);
  EXPECT_EQ(warnings_with(r, "brand_new_block"), 0u) << "a fragment too new is not checked";
}

// Spec §2.1: a map must not repeat a key. Each repeat warns at its place, and every reader reads
// the first: a lookup (a widget's text:), an iteration (units:) and the schema check.
TEST(AriadneSpec, ARepeatedKeyWarnsAndTheFirstIsRead) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(meta: {min_libcvc: "0.0.0"}
units:
  card: {text: mine}
  card: {text: theirs}
root:
  - text: one
    text: two
  - include: card
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has_warning(r, "line 4:3: key 'card' repeats the one at line 3"));
  EXPECT_TRUE(has_warning(r, "line 7:5: key 'text' repeats the one at line 6"));
  EXPECT_NE(find(r.root, Kind::Text, "one"), nullptr);
  EXPECT_EQ(find(r.root, Kind::Text, "two"), nullptr);
  EXPECT_NE(find(r.root, Kind::Text, "mine"), nullptr) << "units: iterated reads the first too";
  EXPECT_EQ(find(r.root, Kind::Text, "theirs"), nullptr);

  // An alias shares its anchor's map: its repeat is one warning, however often it is used.
  const LoadResult alias = fresh_load(R"(meta: {min_libcvc: "0.0.0"}
x-card: &c {text: hi, text: again}
root: [*c, *c, *c]
)");
  ASSERT_TRUE(alias.ok) << alias.error;
  EXPECT_EQ(warnings_with(alias, "key 'text' repeats"), 1u);
  EXPECT_EQ(find(alias.root, Kind::Text, "again"), nullptr);

  // The schema check, run on its own, reads the first as well.
  if (have_jsonschema()) {
    cvc::app app;
    const ValidationResult v = validate_string(app, "meta: {min_libcvc: \"0.0.0\"}\n"
                                                    "windows: []\nwindows: 5\n");
    EXPECT_TRUE(v.issues.empty()) << v.issues.front().text();
  }
}

// Spec §2.1: a file holds one YAML document. A reader reads the first and warns about the rest,
// even when a later one does not parse; one document between --- and ... is no warning.
TEST(AriadneSpec, ASecondYamlDocumentWarns) {
  SKIP_WITHOUT_YAML();
  const LoadResult two = fresh_load("meta: {min_libcvc: \"0.0.0\"}\nroot: [{text: one}]\n---\n"
                                    "root: [{text: two}]\n");
  ASSERT_TRUE(two.ok) << two.error;
  EXPECT_TRUE(has_warning(two, "the document holds more than one YAML document"));
  EXPECT_NE(find(two.root, Kind::Text, "one"), nullptr);
  EXPECT_EQ(find(two.root, Kind::Text, "two"), nullptr);

  const LoadResult bad = fresh_load("meta: {min_libcvc: \"0.0.0\"}\nroot: [{text: one}]\n---\n"
                                    "root: [unclosed\n");
  ASSERT_TRUE(bad.ok) << bad.error;
  EXPECT_TRUE(has_warning(bad, "more than one YAML document"));
  EXPECT_NE(find(bad.root, Kind::Text, "one"), nullptr);

  const LoadResult broken = fresh_load("root: [unclosed\n---\nroot: []\n");
  EXPECT_FALSE(broken.ok) << "the first document's error still refuses";

  const LoadResult one =
      fresh_load("---\nmeta: {min_libcvc: \"0.0.0\"}\nroot: [{text: one}]\n...\n");
  ASSERT_TRUE(one.ok) << one.error;
  EXPECT_EQ(warnings_with(one, "YAML document"), 0u);

  const std::string file = write_temp_ari("spec_two_documents.ari",
                                          "meta: {min_libcvc: \"0.0.0\"}\nroot: []\n---\nx: 1\n");
  const LoadResult from_file = fresh_load_file(file);
  ASSERT_TRUE(from_file.ok) << from_file.error;
  EXPECT_TRUE(has_warning(from_file, "spec_two_documents.ari holds more than one YAML document"));

  const std::string lib = write_temp_ari("spec_two_document_lib.ari",
                                         "units:\n  card: {text: from the library}\n---\nx: 1\n");
  const LoadResult imported =
      fresh_load("meta: {min_libcvc: \"0.0.0\"}\nimport: " + lib + "\nroot:\n  - include: card\n");
  ASSERT_TRUE(imported.ok) << imported.error;
  EXPECT_TRUE(has_warning(imported, "spec_two_document_lib.ari holds more than one YAML document"));
  EXPECT_NE(find(imported.root, Kind::Text, "from the library"), nullptr);
}

// Spec §2.2: an import's optional: and a unit's fallback: are flags, in any of a flag's spellings.
TEST(AriadneSpec, ImportOptionalAndUnitFallbackAreFlags) {
  SKIP_WITHOUT_YAML();
  const LoadResult missing = fresh_load(R"(meta: {min_libcvc: "0.0.0"}
import: [{uri: /nowhere/lib.ari, optional: yes}]
units:
  card: {fallback: On, text: mine}
root:
  - include: card
)");
  ASSERT_TRUE(missing.ok) << missing.error;
  EXPECT_EQ(warnings_with(missing, "could not be resolved"), 0u) << "optional: yes";
  EXPECT_NE(find(missing.root, Kind::Text, "mine"), nullptr);

  const std::string lib = write_temp_ari("spec_flag_lib.ari", "units:\n  card: {text: theirs}\n");
  const LoadResult present = fresh_load("meta: {min_libcvc: \"0.0.0\"}\nimport: [{uri: " + lib +
                                        ", optional: 1}]\nunits:\n  card: {fallback: True, text: "
                                        "mine}\nroot:\n  - include: card\n");
  ASSERT_TRUE(present.ok) << present.error;
  EXPECT_NE(find(present.root, Kind::Text, "theirs"), nullptr) << "fallback: True yields";
  EXPECT_EQ(find(present.root, Kind::Text, "mine"), nullptr);
  EXPECT_EQ(warnings_with(present, "more than one library"), 0u);

  const LoadResult no = fresh_load(R"(meta: {min_libcvc: "0.0.0"}
import: [{uri: /nowhere/lib.ari, optional: no}]
root: []
)");
  EXPECT_TRUE(has_warning(no, "could not be resolved")) << "optional: no is not optional";
}

// Spec §8.4: children: stands for root:. A document with both reads root: and warns.
TEST(AriadneSpec, RootAndChildrenTogetherWarn) {
  SKIP_WITHOUT_YAML();
  const LoadResult both = fresh_load(R"(meta: {min_libcvc: "0.0.0"}
root: [{text: from root}]
children: [{text: from children}]
)");
  ASSERT_TRUE(both.ok) << both.error;
  EXPECT_TRUE(has_warning(both, "both root: and children:"));
  EXPECT_NE(find(both.root, Kind::Text, "from root"), nullptr);
  EXPECT_EQ(find(both.root, Kind::Text, "from children"), nullptr);

  const LoadResult alone = fresh_load("meta: {min_libcvc: \"0.0.0\"}\nchildren: [{text: kids}]\n");
  ASSERT_TRUE(alone.ok) << alone.error;
  EXPECT_NE(find(alone.root, Kind::Text, "kids"), nullptr);
  EXPECT_EQ(warnings_with(alone, "root:"), 0u);
}

// Spec §8 and the schema: background: is a window's, an overlay's or a group's (a panel, an
// include: or load: site). The loader reads it there only, and says so anywhere else.
TEST(AriadneSpec, BackgroundIsReadOnWindowsAndGroupsOnly) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(meta: {min_libcvc: "0.0.0"}
windows:
  - window: W
    background: wall.png
    children:
      - text: plain
        background: wall.png
      - panel: P
        id: p
        background: [0.1, 0.2, 0.3]
        children: []
)");
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *w = find(r.root, Kind::Window, "W");
  ASSERT_NE(w, nullptr);
  EXPECT_EQ(w->background.src, "wall.png");
  const Widget *text = find(r.root, Kind::Text, "plain");
  ASSERT_NE(text, nullptr);
  EXPECT_FALSE(text->background.any());
  const Widget *panel = find_id(r.root, "p");
  ASSERT_NE(panel, nullptr);
  EXPECT_TRUE(panel->background.any());
  std::size_t ignored = 0;
  for (const std::string &m : loader_warnings(r))
    ignored += m.find("background: is for a window, overlay, group or canvas") != std::string::npos;
  EXPECT_EQ(ignored, 1u);
}

// ---- docs/roadmap/ARIADNE_SHELL.md 4.9 (SH10): applications' icons ----------------------------

// A document's meta.icons, read without running any of it: each src a file:// URI against the
// document's own directory with its size, a URL as it is, a bare string a src of no said size.
TEST(AriadneAppIcons, MetaIconsAreReadWithoutRunningTheDocument) {
  SKIP_WITHOUT_YAML();
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_app_icons_meta");
  fs::create_directories(dir / "sub");
  std::ofstream(dir / "sub" / "app.ari", std::ios::binary) << R"(meta:
  name: Icon App
  description: An application with icons
  min_libcvc: "0.0.0"
  icons:
    - { src: icons/a-16.png, size: 16 }
    - { src: ../shared/a-64.png, size: 64 }
    - https://example.invalid/a.png
init: (state-set "ran" "1")
root:
  - text: hello
)";
  cvc::app app;
  const AppInfo info = read_app_info(app, (dir / "sub" / "app.ari").string());
  ASSERT_TRUE(info.ok) << info.error;
  EXPECT_EQ(info.meta.name, "Icon App");
  EXPECT_EQ(info.meta.description, "An application with icons");
  ASSERT_EQ(info.meta.icons.size(), 3u);
  const fs::path own = fs::path(info.canonical).parent_path(); // its directory, as resolved
  EXPECT_EQ(info.meta.icons[0].src,
            "file://" + (own / "icons" / "a-16.png").lexically_normal().generic_string());
  EXPECT_EQ(info.meta.icons[0].size, 16);
  EXPECT_EQ(info.meta.icons[1].src,
            "file://" + (own / ".." / "shared" / "a-64.png").lexically_normal().generic_string());
  EXPECT_EQ(info.meta.icons[1].size, 64);
  EXPECT_EQ(info.meta.icons[2].src, "https://example.invalid/a.png");
  EXPECT_EQ(info.meta.icons[2].size, 0);
  EXPECT_EQ(cvc::state::instance(app).findDescendant("ran"), nullptr) << "nothing in it ran";
  const AppInfo missing = read_app_info(app, (dir / "none.ari").string());
  EXPECT_FALSE(missing.ok);
  EXPECT_FALSE(missing.error.empty());
  fs::remove_all(dir);
}

// The size drawn: the smallest at least the line, scaled down; none that large, the largest,
// scaled up; one whose size is not said only when there is no other.
TEST(AriadneAppIcons, TheSmallestAtLeastTheLineElseTheLargest) {
  const std::vector<AppIcon> set = {{"a64", 64}, {"a16", 16}, {"a32", 32}, {"any", 0}};
  EXPECT_EQ(choose_icon(set, 16)->src, "a16");
  EXPECT_EQ(choose_icon(set, 1)->src, "a16");
  EXPECT_EQ(choose_icon(set, 17)->src, "a32");
  EXPECT_EQ(choose_icon(set, 26)->src, "a32") << "a 13 px line on a display at 2x";
  EXPECT_EQ(choose_icon(set, 33)->src, "a64");
  EXPECT_EQ(choose_icon(set, 200)->src, "a64") << "none that large: the largest, scaled up";
  EXPECT_EQ(choose_icon({{"any", 0}}, 16)->src, "any");
  EXPECT_EQ(choose_icon({}, 16), nullptr);
  EXPECT_EQ(choose_icon({{"", 16}}, 16), nullptr) << "an empty src is no icon";
}

// The tile of an application with no icon shows its name's first letter or digit; an icon's
// path is made a URI against the document's directory.
TEST(AriadneAppIcons, TheLetterAndTheIconsUri) {
  EXPECT_EQ(icon_letter("counter"), "C");
  EXPECT_EQ(icon_letter("  json feed"), "J");
  EXPECT_EQ(icon_letter("3d viewer"), "3");
  EXPECT_EQ(icon_letter("\xC3\xA9t\xC3\xA9"), "\xC3\xA9") << "a letter beyond ASCII, whole";
  EXPECT_EQ(icon_letter("!?"), "");
  EXPECT_EQ(icon_letter(""), "");
  namespace fs = std::filesystem;
  const fs::path base = fs::temp_directory_path() / "docs";
  EXPECT_EQ(icon_uri("https://x.invalid/a.png", base.string()), "https://x.invalid/a.png");
  EXPECT_EQ(icon_uri("cvc://components/a.png", base.string()), "cvc://components/a.png");
  EXPECT_EQ(icon_uri("", base.string()), "");
  EXPECT_EQ(icon_uri("icons/a.png", base.string()),
            "file://" + (base / "icons" / "a.png").lexically_normal().generic_string());
  const std::string abs = (base / "b.png").lexically_normal().string();
  EXPECT_EQ(icon_uri(abs, "/elsewhere"),
            "file://" + fs::path(abs).lexically_normal().generic_string());
}

// A menu item's icon: a picture (as a button's), a list of {src, size} against the document's
// directory, { bind: KEY } (a set a program writes), and an empty list (no icon: its letter).
TEST(AriadneAppIcons, AMenuItemTakesAPictureASetOrABoundSet) {
  SKIP_WITHOUT_YAML();
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_app_icons_menu");
  fs::create_directories(dir);
  std::ofstream(dir / "menu.ari", std::ios::binary) << R"(meta: { name: Menu, min_libcvc: "0.0.0" }
menubar:
  - menu: Apps
    items:
      - menu_item: Pic
        icon: https://example.invalid/p.png
        on: (state-set "x" "pic")
      - menu_item: Set
        icon: [{ src: icons/s-16.png, size: 16 }, { src: icons/s-32.png, size: 32 }]
        on: (state-set "x" "set")
      - menu_item: Bound
        icon:
          bind: apps.counter.icons
        on: (state-set "x" "bound")
      - menu_item: None
        icon: []
        on: (state-set "x" "none")
      - menu_item: Plain
        on: (state-set "x" "plain")
)";
  cvc::app app;
  const LoadResult r = load_file(app, (dir / "menu.ari").string());
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    ADD_FAILURE() << w; // icon: is a menu item's key, in the loader and the schema alike
  const Widget *pic = find(r.root, Kind::MenuItemAction, "Pic");
  const Widget *set = find(r.root, Kind::MenuItemAction, "Set");
  const Widget *bound = find(r.root, Kind::MenuItemAction, "Bound");
  const Widget *none = find(r.root, Kind::MenuItemAction, "None");
  const Widget *plain = find(r.root, Kind::MenuItemAction, "Plain");
  ASSERT_TRUE(pic && set && bound && none && plain);
  EXPECT_EQ(pic->button_icon, "https://example.invalid/p.png");
  EXPECT_EQ(pic->menu_icons, nullptr);
  ASSERT_NE(set->menu_icons, nullptr);
  ASSERT_EQ(set->menu_icons->list.size(), 2u);
  EXPECT_EQ(set->menu_icons->list[0].src.rfind("file://", 0), 0u) << set->menu_icons->list[0].src;
  EXPECT_NE(set->menu_icons->list[0].src.find("/icons/s-16.png"), std::string::npos);
  EXPECT_EQ(set->menu_icons->list[1].size, 32);
  ASSERT_NE(bound->menu_icons, nullptr);
  EXPECT_EQ(bound->menu_icons->bind, "apps.counter.icons");
  EXPECT_TRUE(bound->menu_icons->list.empty());
  ASSERT_NE(none->menu_icons, nullptr) << "an empty set: an application with no icon";
  EXPECT_TRUE(none->menu_icons->list.empty());
  EXPECT_TRUE(none->menu_icons->bind.empty());
  EXPECT_EQ(plain->menu_icons, nullptr);
  EXPECT_TRUE(plain->button_icon.empty());
  fs::remove_all(dir);
}

// YAML reserves `@` at the start of a plain value, so a DSL field written `@ui.flag`
// (STATE_EXEC_GRAMMAR.md, "State references") stops the YAML parser before the DSL sees it. The
// error says how to write it. Quoted, or inside a longer expression, the field loads as written.
TEST(AriadneLoader, AFieldThatStartsWithAtMustBeQuoted) {
  SKIP_WITHOUT_YAML();
  const char *bare = R"(
meta: { name: T }
windows:
  - window: W
    children:
      - text: shown
        visible_when: @ui.flag
)";
  const LoadResult bad = fresh_load(bare);
  ASSERT_FALSE(bad.ok);
  EXPECT_NE(bad.error.find("ari: YAML parse error: "), std::string::npos) << bad.error;
  EXPECT_NE(bad.error.find("unknown token"), std::string::npos) << bad.error;
  EXPECT_NE(bad.error.find("YAML reserves @ and ` at the start of a plain value: quote a DSL field "
                           "that starts with one, as '@ui.flag', or write (ref \"ui.flag\")"),
            std::string::npos)
      << bad.error;
  const ValidationResult checked = [&] {
    cvc::app app;
    return validate_string(app, bare);
  }();
  EXPECT_NE(checked.error.find("as '@ui.flag'"), std::string::npos) << checked.error;

  const char *quoted = R"(
meta: { name: T }
windows:
  - window: W
    children:
      - text: shown
        visible_when: '@ui.flag'
      - text: also
        visible_when: (= @ui.mode "edit")
)";
  const LoadResult r = fresh_load(quoted);
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *shown = find(r.root, Kind::Text, "shown");
  const Widget *also = find(r.root, Kind::Text, "also");
  ASSERT_NE(shown, nullptr);
  ASSERT_NE(also, nullptr);
  EXPECT_EQ(shown->visible_when, "@ui.flag");
  EXPECT_EQ(also->visible_when, "(= @ui.mode \"edit\")");

  // Another YAML error keeps its own text, with no word about `@`.
  const LoadResult other = fresh_load("windows: [\n");
  ASSERT_FALSE(other.ok);
  EXPECT_EQ(other.error.find("YAML reserves"), std::string::npos) << other.error;
}

// docs/CLEW.md: a document whose dsl: is clew writes its program blocks in clew, and the loader
// reads each as the s-expressions it reads into, so every host runs them as it runs any other.
TEST(AriadneLoader, ADslClewDocumentReadsItsProgramBlocksAsClew) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(
meta: { name: T, min_libcvc: "0.0.0" }
dsl: clew
functions: |
  defun double (x)
    * x 2
  defun triple (x)
    * x 3
init: |
  state-set "n" (double 21)
on_tick: |
  if (state-get "go")
    state-set "t" (+ (state-get "t") 1)
tests:
  doubles: |
    assert (= (double 2) 4) "double"
windows:
  - window: W
    children:
      - text: (state-get "n")
)");
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    ADD_FAILURE() << w;
  ASSERT_EQ(r.functions.size(), 2u);
  EXPECT_EQ(r.functions[0].name, "double");
  EXPECT_EQ(r.functions[0].source, "(defun double (x) (* x 2))");
  EXPECT_EQ(r.functions[1].name, "triple");
  EXPECT_EQ(r.init_script, "(state-set \"n\" (double 21))\n");
  EXPECT_EQ(r.on_tick_script,
            "(if (state-get \"go\") (state-set \"t\" (+ (state-get \"t\") 1)))\n");
  ASSERT_EQ(r.tests.size(), 1u);
  EXPECT_EQ(r.tests[0].name, "doubles");
  EXPECT_EQ(r.tests[0].program, "(assert (= (double 2) 4) \"double\")\n");

  // dsl: sexp, the default, reads them as written.
  const LoadResult plain = fresh_load("dsl: sexp\ninit: (state-set \"n\" 1)\n");
  ASSERT_TRUE(plain.ok) << plain.error;
  EXPECT_EQ(plain.init_script, "(state-set \"n\" 1)");

  // Any other dsl: fails the load, at its place.
  const LoadResult lisp = fresh_load("meta: { name: T }\ndsl: lisp\n");
  ASSERT_FALSE(lisp.ok);
  EXPECT_NE(lisp.error.find("<string>:2:6: dsl: is sexp or clew, not 'lisp'"), std::string::npos)
      << lisp.error;
}

// docs/CLEW.md: under dsl: clew the handlers and predicates of the widgets and key bindings are
// clew too (kClewHandlerFields), a bare host name stays that name, and a data block (state:) and a
// widget's other fields are read as written.
TEST(AriadneLoader, ADslClewDocumentReadsItsHandlersAsClew) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(
meta: { name: T, min_libcvc: "0.0.0" }
dsl: clew
state:
  flags:
    on: a b c
windows:
  - window: W
    children:
      - button: Go
        on: state-set "n" (+ 1 2)
        visible_when: '@ui.shown'
      - button: Quit
        on: quit
      - text: plain
        enabled_when: = (state-get "mode") "edit"
keys:
  save: { label: Save, key: Ctrl+S, on: state-set "saved" 1 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    ADD_FAILURE() << w;
  const Widget *go = find(r.root, Kind::Button, "Go");
  const Widget *quit = find(r.root, Kind::Button, "Quit");
  const Widget *plain = find(r.root, Kind::Text, "plain");
  ASSERT_NE(go, nullptr);
  ASSERT_NE(quit, nullptr);
  ASSERT_NE(plain, nullptr);
  EXPECT_EQ(go->on, "(state-set \"n\" (+ 1 2))");
  EXPECT_EQ(go->visible_when, "@ui.shown");
  EXPECT_EQ(quit->on, "quit") << "a bare name a host handles";
  EXPECT_EQ(plain->enabled_when, "(= (state-get \"mode\") \"edit\")");
  ASSERT_EQ(r.keys.size(), 1u);
  EXPECT_EQ(r.keys[0].on, "(state-set \"saved\" 1)");
  const StateSeeds want{{"flags.on", "a b c"}};
  EXPECT_EQ(r.state_seeds, want) << "state: is data, not a handler";

  // Under dsl: sexp (the default) the same texts are read as written.
  const LoadResult plain_doc =
      fresh_load("windows:\n  - window: W\n    children:\n      - button: Go\n"
                 "        on: (state-set \"n\" 1)\n");
  ASSERT_TRUE(plain_doc.ok) << plain_doc.error;
  const Widget *go2 = find(plain_doc.root, Kind::Button, "Go");
  ASSERT_NE(go2, nullptr);
  EXPECT_EQ(go2->on, "(state-set \"n\" 1)");
}

// A text tagged !clew is clew in any document, wherever it is: a widget's field as well as a
// program block. On a map or a list the tag warns and is ignored.
TEST(AriadneLoader, ATextTaggedClewIsReadAsClew) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(
meta: { name: T }
init: !clew |
  state-set "a" 1
  state-set "b" 2
windows:
  - window: W
    children:
      - text: shown
        visible_when: !clew = (state-get "mode") "edit"
      - text: plain
        visible_when: (= 1 1)
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.init_script, "(state-set \"a\" 1)\n(state-set \"b\" 2)\n");
  const Widget *shown = find(r.root, Kind::Text, "shown");
  const Widget *plain = find(r.root, Kind::Text, "plain");
  ASSERT_NE(shown, nullptr);
  ASSERT_NE(plain, nullptr);
  EXPECT_EQ(shown->visible_when, "(= (state-get \"mode\") \"edit\")"); // one line, no newline
  EXPECT_EQ(plain->visible_when, "(= 1 1)");

  const LoadResult on_map = fresh_load("meta: { name: T }\nstate: !clew { a: 1 }\n");
  ASSERT_TRUE(on_map.ok) << on_map.error;
  bool warned = false;
  for (const std::string &w : on_map.warnings)
    warned = warned || w.find("<string>:2:8: !clew tags a map, not a text") != std::string::npos;
  EXPECT_TRUE(warned);
}

// A clew error fails the load like a YAML error: at its place in the file, read through the
// field's style; from a string, at the field and its place in the field's text.
TEST(AriadneLoader, AClewErrorFailsTheLoadAtItsPlace) {
  SKIP_WITHOUT_YAML();
  const std::string doc = "meta: { name: T }\n"
                          "dsl: clew\n"
                          "init: |\n"
                          "  if (state-get \"x\")\n"
                          "  \t  state-set \"y\" 1\n";
  const LoadResult from_file = fresh_load_file(write_temp_ari("clew_tab.ari", doc));
  ASSERT_FALSE(from_file.ok);
  EXPECT_NE(from_file.error.find("clew_tab.ari:5:3: clew: tab in indentation"), std::string::npos)
      << from_file.error;
  // Its place, where ari validate reports it.
  EXPECT_NE(from_file.error_source.find("clew_tab.ari"), std::string::npos);
  EXPECT_EQ(from_file.error_line, 5);
  EXPECT_EQ(from_file.error_column, 3);

  const LoadResult from_string = fresh_load(doc);
  ASSERT_FALSE(from_string.ok);
  EXPECT_NE(from_string.error.find(
                "<string>:3:7: clew, at line 2, column 1 of the field: tab in indentation"),
            std::string::npos)
      << from_string.error;
  EXPECT_EQ(from_string.error_line, 0); // no file to read the field's style from

  // A tagged one-line field: its error's column, past the tag.
  const LoadResult tagged = fresh_load_file(
      write_temp_ari("clew_paren.ari", "meta: { name: T }\ninit: !clew state-set \"a\" 1)\n"));
  ASSERT_FALSE(tagged.ok);
  EXPECT_NE(tagged.error.find("clew_paren.ari:2:"), std::string::npos) << tagged.error;
  EXPECT_NE(tagged.error.find(": clew: unexpected ')' outside parentheses"), std::string::npos)
      << tagged.error;
}

// An import:ed library and a load: fragment are documents: each one's own dsl: and !clew say how
// its fields are written. A library with a clew error is not imported, with a warning; a fragment
// with one is not mounted.
TEST(AriadneLoader, ImportsAndFragmentsReadTheirOwnClewFields) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("clew_lib.ari", R"(
dsl: clew
functions: |
  defun twice (x)
    * x 2
)");
  write_temp_ari("clew_bad_lib.ari", "dsl: clew\nfunctions: |\n  defun f (x)\n  \t* x 2\n");
  write_temp_ari("clew_frag.ari", R"(
root:
  - text: framed
    visible_when: !clew state-get "{flag}"
)");
  write_temp_ari("clew_bad_frag.ari", "root:\n  - text: never\n    visible_when: !clew + 1 2)\n");
  const std::string main = write_temp_ari("clew_main.ari", R"(
meta: { name: T }
import: [clew_lib.ari, clew_bad_lib.ari]
init: (state-set "n" (twice 2))
windows:
  - window: W
    children:
      - load: clew_frag.ari
        args: { flag: ui.on }
      - load: clew_bad_frag.ari
)");
  const LoadResult r = fresh_load_file(main);
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.functions.size(), 1u);
  EXPECT_EQ(r.functions[0].name, "twice");
  EXPECT_EQ(r.functions[0].source, "(defun twice (x) (* x 2))");
  // The main document's dsl: is sexp: its init: is read as written.
  EXPECT_EQ(r.init_script, "(state-set \"n\" (twice 2))");
  const Widget *framed = find(r.root, Kind::Text, "framed");
  ASSERT_NE(framed, nullptr);
  EXPECT_EQ(framed->visible_when, "(state-get \"ui.on\")"); // its args, then clew
  EXPECT_EQ(find(r.root, Kind::Text, "never"), nullptr);
  bool lib_warned = false, frag_warned = false;
  for (const std::string &w : r.warnings) {
    lib_warned = lib_warned ||
                 (w.find("import 'clew_bad_lib.ari': ") != std::string::npos &&
                  w.find("clew_bad_lib.ari:4:3: clew: tab in indentation") != std::string::npos);
    frag_warned =
        frag_warned || (w.find("load 'clew_bad_frag.ari': ") != std::string::npos &&
                        w.find("clew: unexpected ')' outside parentheses") != std::string::npos);
  }
  EXPECT_TRUE(lib_warned);
  EXPECT_TRUE(frag_warned);
}

// ── ARIADNE_SPEC.md 8.6 arena: ─────────────────────────────────────────────────────────────────

// A document's block is on its root, its numbers read from their text (the seed is one that no
// double holds), and a valid one warns of nothing, the schema check included.
TEST(AriadneArena, ADocumentsBlockIsOnItsRoot) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
requires: [arena]
arena:
  kind: bricks@1
  plant: kinematic
  hz: 240
  seats: 2
  start: attract
  levels: { generator: bricks_levels@1, seed: 9007199254740993 }
  rules: { lives: 5, ball_speed: 12.5 }
  bots: [3]
  controls: { group: Wall }
  draw:
    bind: game
    shapes: { score: points, banner: "" }
    frames: { brick: [5, 4, 3, 2, 1, 0], steel: 12 }
root:
  - text: hi
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << ::testing::PrintToString(r.warnings);
  ASSERT_NE(r.root.arena, nullptr);
  const arena_spec &a = *r.root.arena;
  EXPECT_EQ(a.game.kernel, "bricks@1");
  EXPECT_EQ(a.game.rules.hz, 240);
  EXPECT_EQ(a.game.rules.seats, 2u);
  EXPECT_TRUE(a.attract);
  EXPECT_EQ(a.game.rules.seed, 9007199254740993u);
  EXPECT_EQ(a.game.rules.lives, 5u);
  EXPECT_EQ(a.game.rules.ball_speed, 12.5);
  EXPECT_EQ(a.game.rules.bots, 1u << 2) << "seat 3";
  EXPECT_EQ(a.levels_key, "");
  EXPECT_EQ(a.group, "Wall");
  EXPECT_EQ(a.draw.bind, "game");
  EXPECT_EQ(a.draw.score, "points");
  EXPECT_EQ(a.draw.banner, "");
  EXPECT_EQ(a.draw.lives, "lives") << "left out: its default";
  EXPECT_EQ(a.draw.frames.brick[0], 5);
  EXPECT_EQ(a.draw.frames.steel, 12);
  // As it was written, for an application's own process.
  ASSERT_NE(a.block.find("levels"), nullptr);
  EXPECT_EQ(a.block.find("levels")->str("seed"), "9007199254740993");

  EXPECT_EQ(fresh_load("meta: { min_libcvc: \"0.0.0\" }\nroot:\n  - text: hi\n").root.arena,
            nullptr);
}

// A kernel this build does not have is one warning, which names the ones it has, whatever else the
// block says; the document runs without an arena.
TEST(AriadneArena, AnUnknownKernelIsOneWarningAndNoArena) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
arena: { kind: tiles@3, seats: 9, rules: { gravity: 1 } }
root:
  - text: hi
)");
  ASSERT_TRUE(r.ok) << r.error;
  const std::vector<std::string> own = loader_warnings(r);
  ASSERT_EQ(own.size(), 1u) << ::testing::PrintToString(own);
  EXPECT_EQ(own[0].rfind("ari: arena.kind: ", 0), 0u) << own[0];
  EXPECT_NE(own[0].find("tiles@3"), std::string::npos) << own[0];
  EXPECT_NE(own[0].find("bricks@1"), std::string::npos) << own[0];
  EXPECT_EQ(r.root.arena, nullptr);
  EXPECT_NE(find(r.root, Kind::Text, "hi"), nullptr);

  // Alone, it is the only warning: the schema leaves the names a build has to the loader.
  const LoadResult alone = fresh_load("meta: { min_libcvc: \"0.0.0\" }\n"
                                      "arena: { kind: tiles@3 }\nroot:\n  - text: hi\n");
  EXPECT_EQ(alone.warnings.size(), 1u) << ::testing::PrintToString(alone.warnings);
  EXPECT_EQ(alone.root.arena, nullptr);
}

// So is any other value the kernel or the scope refuses: one warning of its key, and no arena.
TEST(AriadneArena, ARefusedValueIsOneWarningAndNoArena) {
  SKIP_WITHOUT_YAML();
  const struct {
    const char *block, *at;
  } refused[] = {
      {"{ plant: jolt }", "ari: arena.plant: "},
      {"{ hz: 100 }", "ari: arena.hz: "},
      {"{ seats: 5 }", "ari: arena.seats: "},
      {"{ start: later }", "ari: arena.start: "},
      {"{ rules: { lives: 9 } }", "ari: arena.rules: lives: "},
      {"{ rules: { unstick_s: 0 } }", "ari: arena.rules.unstick_s: "},
      {"{ rules: { split_cos: 0.9, split_sin: 0.3 } }", "ari: arena.rules.split_cos: "},
      {"{ seats: 1, bots: [1] }", "ari: arena.bots: "},
      {"{ levels: { generator: bricks_levels@2 } }", "ari: arena.levels.generator: "},
      {"{ levels: { rows: /mine } }", "ari: arena.levels.rows: "},
      {"{ draw: { bind: ariadne.input } }", "ari: arena.draw.bind: "},
  };
  for (const auto &x : refused) {
    const LoadResult r =
        fresh_load("meta: { min_libcvc: \"0.0.0\" }\narena: " + std::string(x.block) +
                   "\nroot:\n  - text: hi\n");
    ASSERT_TRUE(r.ok) << x.block << ": " << r.error;
    ASSERT_EQ(r.warnings.size(), 1u) << x.block << ": " << ::testing::PrintToString(r.warnings);
    EXPECT_EQ(r.warnings[0].rfind(x.at, 0), 0u) << x.block << ": " << r.warnings[0];
    EXPECT_EQ(r.root.arena, nullptr) << x.block;
  }
}

// A key the block does not have warns, and the rest of the block still counts.
TEST(AriadneArena, AMisspeltKeyWarnsAndTheArenaStays) {
  SKIP_WITHOUT_YAML();
  const LoadResult r = fresh_load(R"(
meta: { min_libcvc: "0.0.0" }
arena: { kind: bricks@1, hz: 60, sets: 2 }
root:
  - text: hi
)");
  ASSERT_TRUE(r.ok) << r.error;
  const std::vector<std::string> own = loader_warnings(r);
  ASSERT_EQ(own.size(), 1u) << ::testing::PrintToString(own);
  EXPECT_NE(own[0].find("'sets'"), std::string::npos) << own[0];
  EXPECT_TRUE(has_schema_issue(r, "/arena"));
  ASSERT_NE(r.root.arena, nullptr);
  EXPECT_EQ(r.root.arena->game.rules.hz, 60);
}

// A fragment's arena goes with its mount, a load:'s and a mounts: entry's alike, with nothing else
// there to carry: no scene, and so no world, though the fragment has rules for one.
TEST(AriadneArena, AFragmentsGoesWithItsMountAndNeedsNoScene) {
  SKIP_WITHOUT_YAML();
  const std::string frag = write_temp_ari("arena_frag.ari", R"(
meta: { name: Wall, min_libcvc: "0.0.0" }
arena: { kind: bricks@1, seats: 1, draw: { bind: game } }
world: { avatars: {} }
root:
  - text: field
)");
  write_temp_ari("arena_scene_frag.ari", R"(
meta: { name: Lab, min_libcvc: "0.0.0" }
arena: { kind: bricks@1 }
world: { avatars: {} }
scene:
  nodes:
    - { node: box, source: { box: { size: [1, 1, 1] } } }
)");
  const std::string main = write_temp_ari("arena_main.ari", R"(
meta: { min_libcvc: "0.0.0" }
root:
  - load: arena_frag.ari
    as: wall
  - load: arena_scene_frag.ari
    as: lab
)");
  cvc::app app;
  register_ari_block(app, "world", [](const Value &, LoadResult &) {}); // a host that reads world:
  const LoadResult r = load_file(app, main);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_FALSE(has_warning(r, "arena")) << ::testing::PrintToString(r.warnings);
  EXPECT_EQ(r.root.arena, nullptr) << "the fragment's is its own, not the document's";
  const Widget *wall = find_scope(r.root, "includes.wall");
  ASSERT_NE(wall, nullptr);
  ASSERT_NE(wall->mount_scene, nullptr);
  ASSERT_NE(wall->mount_scene->arena, nullptr);
  EXPECT_EQ(wall->mount_scene->arena->game.rules.seats, 1u);
  EXPECT_EQ(wall->mount_scene->arena->draw.bind, "game");
  EXPECT_FALSE(wall->mount_scene->has_scene());
  EXPECT_FALSE(wall->mount_scene->has_world) << "no scene, no world to run";
  EXPECT_EQ(find(*wall, Kind::Window), nullptr) << "no scene window";
  // Beside a scene, the world is that scene's, as it is without an arena.
  const Widget *lab = find_scope(r.root, "includes.lab");
  ASSERT_NE(lab, nullptr);
  ASSERT_NE(lab->mount_scene, nullptr);
  EXPECT_NE(lab->mount_scene->arena, nullptr);
  EXPECT_TRUE(lab->mount_scene->has_scene());
  EXPECT_TRUE(lab->mount_scene->has_world);

  MountRequest rq;
  rq.uri = "arena_frag.ari";
  rq.as = "w";
  rq.base_dir = std::filesystem::path(frag).parent_path().string();
  const MountResult m = load_mount(app, rq);
  ASSERT_TRUE(m.ok) << m.error;
  EXPECT_FALSE(m.has_scene);
  ASSERT_NE(m.wrapper.mount_scene, nullptr);
  ASSERT_NE(m.wrapper.mount_scene->arena, nullptr);
  EXPECT_EQ(m.wrapper.mount_scene->arena->game.rules.seats, 1u);
  EXPECT_FALSE(m.wrapper.mount_scene->has_world);
}

// A fragment's arena that this build cannot play is one warning, which names the fragment, and the
// fragment is mounted without it.
TEST(AriadneArena, AFragmentsUnknownKernelIsOneWarning) {
  SKIP_WITHOUT_YAML();
  const std::string frag = write_temp_ari("arena_bad_frag.ari", R"(
meta: { min_libcvc: "0.0.0" }
arena: { kind: tiles@3 }
root:
  - text: field
)");
  const auto expect_one = [](const std::vector<std::string> &warnings) {
    ASSERT_EQ(warnings.size(), 1u) << ::testing::PrintToString(warnings);
    EXPECT_EQ(warnings[0].rfind("ari: load 'arena_bad_frag.ari': arena.kind: ", 0), 0u)
        << warnings[0];
    EXPECT_NE(warnings[0].find("bricks@1"), std::string::npos) << warnings[0];
  };
  const LoadResult r = fresh_load_file(write_temp_ari(
      "arena_bad_main.ari",
      "meta: { min_libcvc: \"0.0.0\" }\nroot:\n  - load: arena_bad_frag.ari\n    as: wall\n"));
  ASSERT_TRUE(r.ok) << r.error;
  expect_one(r.warnings);
  const Widget *wall = find_scope(r.root, "includes.wall");
  ASSERT_NE(wall, nullptr);
  EXPECT_EQ(wall->mount_scene, nullptr);
  EXPECT_NE(find(*wall, Kind::Text, "field"), nullptr);

  cvc::app app;
  MountRequest rq;
  rq.uri = "arena_bad_frag.ari";
  rq.as = "w";
  rq.base_dir = std::filesystem::path(frag).parent_path().string();
  const MountResult m = load_mount(app, rq);
  ASSERT_TRUE(m.ok) << m.error;
  expect_one(m.warnings);
  EXPECT_EQ(m.wrapper.mount_scene, nullptr);
}

// An imported library's arena is never played: one warning, however many documents import it.
TEST(AriadneArena, AnImportedLibrarysIsIgnoredAndSaysSoOnce) {
  SKIP_WITHOUT_YAML();
  write_temp_ari("arena_lib.ari", R"(
meta: { min_libcvc: "0.0.0" }
arena: { kind: bricks@1 }
units:
  card: { text: a card }
)");
  write_temp_ari("arena_lib2.ari", R"(
meta: { min_libcvc: "0.0.0" }
import: [arena_lib.ari]
)");
  const LoadResult r = fresh_load_file(write_temp_ari("arena_import_main.ari", R"(
meta: { min_libcvc: "0.0.0" }
import: [arena_lib.ari, arena_lib2.ari]
root:
  - include: card
)"));
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.warnings.size(), 1u) << ::testing::PrintToString(r.warnings);
  EXPECT_EQ(r.warnings[0].rfind("ari: import 'arena_lib.ari': its arena: is ignored", 0), 0u)
      << r.warnings[0];
  EXPECT_EQ(r.root.arena, nullptr);
  EXPECT_NE(find(r.root, Kind::Text, "a card"), nullptr);
}

// The loader reads arena: itself: no app's parser takes its place.
TEST(AriadneArena, IsABuiltinBlock) {
  cvc::app app;
  register_ari_block(app, "arena", [](const Value &, LoadResult &) {});
  EXPECT_FALSE(has_ari_block(app, "arena"));
  const std::vector<std::string> blocks = builtin_ari_blocks();
  EXPECT_EQ(std::count(blocks.begin(), blocks.end(), "arena"), 1);
}
