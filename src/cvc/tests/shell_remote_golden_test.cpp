// The nicotina golden (docs/roadmap/ARIADNE_SHELL.md 4.12, SH15): applications that travel as
// links in posts, opened end to end by the real shell (components/shell.ari).
//
// A local https server, with a certificate this test makes as it runs, serves signed .aria
// archives (shell_remote_fixture.h). A fixture feed stands in for nicotina: its posts' links call
// nicotina's open-link from on_link:, which asks the shell to open a link with (app-open ...). The
// shell runs the feed from its catalog as a local application with request.open granted and a
// network policy and credential store of its own, as bin/nicotina runs nicotina. Each test checks
// one item of 4.12's list:
//
// - a click on the first archive's link opens it at once, with no sheet, as the feed's sibling,
//   principal remote:https://localhost:<port>, its badge saying pinned and signed; the second
//   (asking for delegate.keys) shows the sheet first, which the test answers;
// - it cannot read the feed's state or the shell's; its http-get with auth txwtf finds no
//   credential while the feed's still works; a request to any origin but its own is refused;
// - a busy loop in it keeps to its budget, the shell's frame holds, and the shell posts its notice;
// - an archive served as application/octet-stream is known by its extension, and a page comes
//   back as kind `other` (the feed copies it);
// - each refusal: a tampered file under a pin; a `..` path, a duplicate entry, more inflated bytes
//   than the manifest says; a python: block; a format off the list (with a notification); an
//   unsigned archive while Refuse unsigned documents is on;
// - an unsigned archive opens marked unsigned while that setting is off, and one signed with a
//   retired key opens with its label;
// - a request.open with no click before it is dropped;
// - Close takes it away, and a second click opens it from the cache.
//
// Each runs on two hosts (the shell must work without arigl and GL): `runtime`, the Runtime with
// a backend that draws nothing and logs what it would (a host that draws scenes, as arigl does,
// whose pixels cvcGL's image golden checks: cvcgl_shell_remote_golden), and `terminal`, FTXUI as
// `ari` draws it (no scene: the applications open without theirs), clicked where the screen shows
// the text. src/ari/tests/shell_remote_tmux_test.sh runs the same opening in tmux.
//
// With SH17 on (docs/roadmap/ARIADNE_SHELL_SH17.md SH17g): the shell's settings as they ship
// (processes.own `confined`), so where this platform confines the processes the shell starts, each
// application a link opens runs in one of its own (ari-sandbox-test here), and each check above
// holds there too. Two more: its process is confined, and the probes (SH17e's test.probe) are
// refused what the sandbox forbids; and killing it leaves the shell and the feed, nicotina's
// stand-in, running. Where the platform confines none, the applications run in the shell's
// process, as SH15 has them, and those two skip.

#include "shell_remote_fixture.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/aria.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/net_host.h>
#include <cvc/ariadne/principal.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/core/notify.h>
#include <cvc/core/process.h>
#include <cvc/net/http_client.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/types.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#ifdef CVC_SH15_HAVE_TLS
#include "local_https_server.h"
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

using namespace cvc::ariadne;
using namespace cvc_test::sh15;
namespace fs = std::filesystem;

namespace {

// A backend that draws nothing; the log says what the walk drew ("window:<title>", "text:<line>",
// "button:<label>", "item:<label>", "name:<label>" for a disabled item, "link:<text>" for a rich
// text's link). `click` is the label of a button, a menu item or a link to activate once, as drawn.
struct LogBackend : Backend {
  std::vector<std::string> log;
  std::string click;
  int disabled = 0;
  Capabilities capabilities() const override {
    Capabilities c;
    c.windows = true;
    c.menubar = true;
    c.rich_text = true;
    return c;
  }
  void begin_frame() override { log.clear(); }
  bool begin_main_menu_bar() override { return true; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *l) override {
    log.push_back(std::string("menu:") + l);
    return true;
  }
  void end_menu() override { log.emplace_back("/menu"); }
  bool begin_window(const char *t, const char *, const Size &, float, bool *) override {
    log.push_back(std::string("window:") + t);
    return true;
  }
  void end_window() override { log.emplace_back("/window"); }
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *t) override { log.push_back(std::string("text:") + t); }
  void text_value(const char *l, const std::string &v) override {
    log.push_back(std::string("text:") + l + ": " + v);
  }
  void separator() override {}
  void begin_disabled() override { ++disabled; }
  void end_disabled() override { --disabled; }
  bool take(const std::string &label) {
    if (click.empty() || click != label || disabled > 0)
      return false;
    click.clear();
    return true;
  }
  bool button(const char *l) override {
    log.push_back(std::string("button:") + l);
    return take(l);
  }
  bool menu_item_action(const char *l) override {
    log.push_back(std::string(disabled > 0 ? "name:" : "item:") + l);
    return take(l);
  }
  RichTextEvent rich_text(const std::vector<TextRun> &runs, const RichTextOptions &opts) override {
    RichTextEvent e;
    std::vector<std::string> links(static_cast<std::size_t>(std::max(opts.links, 0)));
    std::string line;
    for (const TextRun &r : runs) {
      line += r.text;
      if (r.link >= 0 && r.link < opts.links)
        links[static_cast<std::size_t>(r.link)] += r.text;
    }
    log.push_back("text:" + line);
    for (std::size_t i = 0; i < links.size(); ++i) {
      log.push_back("link:" + links[i]);
      if (e.clicked < 0 && take(links[i]))
        e.clicked = static_cast<int>(i);
    }
    return e;
  }
  BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  BoolEdit checkbox(const char *, bool) override { return {}; }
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
  CustomEdit custom_widget(const char *, const std::string &, const Widget &) override {
    CustomEdit e;
    e.handled = true;
    return e;
  }
  std::string all() const {
    std::string out;
    for (const std::string &e : log)
      out += e + "\n";
    return out;
  }
};

bool contains(const std::string &s, const std::string &part) {
  return s.find(part) != std::string::npos;
}

std::string peek(cvc::app &app, const std::string &path) {
  const cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? const_cast<cvc::state *>(n)->value() : std::string();
}
void put(cvc::app &app, const std::string &path, const std::string &value) {
  cvc::state::instance(app)(path).value(value);
}

bool posted(cvc::app &app, const std::string &part) {
  for (const cvc::notification_entry &e : cvc::notifications(app))
    if (contains(e.text, part))
      return true;
  return false;
}

// Where `needle` is drawn on a text screen, in cells (a wide glyph counted once, as FTXUI does
// for the ones it draws here).
bool find_cell(const std::string &screen, const std::string &needle, int &x, int &y) {
  int row = 0;
  std::size_t start = 0;
  while (start < screen.size()) {
    const std::size_t nl = screen.find('\n', start);
    const std::string line =
        screen.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
    const std::size_t at = line.find(needle);
    if (at != std::string::npos) {
      int col = 0;
      for (std::size_t i = 0; i < at; ++i)
        if ((static_cast<unsigned char>(line[i]) & 0xC0) != 0x80)
          ++col;
      x = col;
      y = row;
      return true;
    }
    if (nl == std::string::npos)
      break;
    start = nl + 1;
    ++row;
  }
  return false;
}

fs::path beside_me(const char *name) {
  fs::path p = cvc::process::self_path().parent_path() / name;
#if defined(_WIN32)
  p += ".exe";
#endif
  return p;
}

fs::path source_root() {
  return fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
}

long long my_pid() {
#if defined(_WIN32)
  return static_cast<long long>(GetCurrentProcessId());
#else
  return static_cast<long long>(getpid());
#endif
}

// Kill OS process `pid` at once, from outside, as the OS or a user would (no word to the shell).
void os_kill_now(long long pid) {
#if defined(_WIN32)
  if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid))) {
    TerminateProcess(h, 9);
    CloseHandle(h);
  }
#else
  ::kill(static_cast<pid_t>(pid), SIGKILL);
#endif
}

bool starts_with(const std::string &s, const std::string &head) { return s.rfind(head, 0) == 0; }

#ifdef CVC_SH15_HAVE_TLS

using cvc_test::LocalHttpsServer;
using cvc_test::TlsIdentity;

// One run of the golden: the site and another origin over https, the shell on one host, and the
// feed open in it, signed in.
class Golden {
public:
  Golden(const std::string &host, const Archives &a, const TlsIdentity &tls)
      : terminal_(host == "terminal"), dir_("sh15_" + host), site_(tls, site(a)),
        elsewhere_(tls, site(a)) {
    links_ = {
        {"orrery-link", site_.url("/apps/orrery.aria") + "#sha256=" + a.orrery.manifest_sha256},
        {"keys-link", site_.url("/apps/keys.aria")},
        {"octet-link", site_.url("/apps/octet.aria")},
        {"about-link", site_.url("/about.html")},
        {"tampered-link", site_.url("/apps/tampered.aria") + "#sha256=" + a.orrery.manifest_sha256},
        {"escape-link", site_.url("/apps/escape.aria")},
        {"twice-link", site_.url("/apps/twice.aria")},
        {"bomb-link", site_.url("/apps/bomb.aria")},
        {"native-link", site_.url("/apps/native.aria")},
        {"mesh-link", site_.url("/apps/mesh.aria")},
        {"plain-link", site_.url("/apps/plain.aria")},
        {"older-link", site_.url("/apps/older.aria")},
    };
    write_file(dir_.path, "feed.ari", feed_doc(links_));
    write_file(dir_.path, "feed.policy", feed_policy(site_.origin()));
    const fs::path catalog = write_file(dir_.path, "apps.json", kCatalog);

    art_ = std::make_unique<AppRuntime>(app_, "ui.shell");
    std::string why;
    std::unique_ptr<cvc::net::HttpClient> client = cvc::net::make_http_client({tls.ca_pem}, &why);
    if (!client)
      throw std::runtime_error("no client that trusts the test's certificate: " + why);
    cvc::net::set_http_client(app_, std::move(client));
    NetHostConfig net; // on, with no origin of the launcher's: the feed has its own policy
    net.enabled = true;
    if (const std::string e = art_->enable_net(net); !e.empty())
      throw std::runtime_error("enable_net: " + e);
    art_->set_doc_cache((dir_.path / "cache").string());
    art_->set_publisher_keys(a.publisher_keys());
    art_->add_component_path((source_root() / "src" / "cvc" / "ariadne").string());
    if (terminal_) {
      term_ = std::make_unique<FtxuiBackend>(FtxuiBackend::Options{});
      art_->set_backend(*term_);
    } else {
      art_->set_backend(log_);
      // A host that draws scenes, as arigl's window does (the scene adapter is cvcGL's, so this
      // GL-free run says so itself; cvcgl_shell_remote_golden draws it).
      art_->runtime().set_scene_capable(true);
    }
    art_->set_document_args({"--catalog", catalog.string(), "--open", "feed"}, "ari run shell.ari",
                            true);
    // ARIADNE_SHELL_SH17.md SH17g: SH17 on, as the shell's settings have it (processes.own
    // `confined`): where this platform confines the processes the shell starts, each application
    // opened from a link runs in one of its own. They are ari-sandbox-test, the same program with
    // the probes (CVC_SH17_PROBES) the SH17g checks send.
    SandboxOptions sandbox;
    sandbox.binary = beside_me("ari-sandbox-test");
    art_->runtime().set_sandbox_options(sandbox);
    warnings_ = art_->load(
        (source_root() / "src" / "cvc" / "ariadne" / "components" / "shell.ari").string());
  }

  bool terminal() const { return terminal_; }
  cvc::app &app() { return app_; }
  AppRuntime &art() { return *art_; }
  Runtime &rt() { return art_->runtime(); }
  LocalHttpsServer &site_server() { return site_; }
  LocalHttpsServer &elsewhere() { return elsewhere_; }
  const std::vector<std::string> &load_warnings() const { return warnings_; }
  const std::string &href(const std::string &text) const {
    for (const Link &l : links_)
      if (l.text == text)
        return l.href;
    throw std::runtime_error("no link " + text);
  }

  // The shell's entry for application `id`, its state, and its opening settings.
  std::string entry(const std::string &id, const std::string &key) {
    return peek(app_, "ui.shell.shell.apps." + id + "." + key);
  }
  std::string in(const std::string &id, const std::string &key) {
    return peek(app_, "ui.shell.includes." + id + "." + key);
  }
  void setting(const std::string &leaf, const std::string &value) {
    put(app_, "ui.shell.shell.settings.opening." + leaf, value);
  }

  // One frame drawn and its work drained.
  void frame() {
    if (terminal_)
      screen_ = term_->render_to_string(rt(), 200, 64);
    else
      rt().render();
    rt().drain();
  }
  // Pump until `pred` holds, for at most `ms`. A minute, as the sandbox suites wait for a process:
  // with SH17 on, each opening starts one, which a loaded machine takes a while to start.
  template <class Pred> bool until(Pred pred, int ms = 60000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < deadline) {
      frame();
      if (pred())
        return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return pred();
  }
  void frames(int n) {
    for (int i = 0; i < n; ++i)
      frame();
  }
  // What the last frame drew: the terminal's screen, or the backend's log.
  std::string drawn() const { return terminal_ ? screen_ : log_.all(); }
  bool shows(const std::string &text) {
    frame();
    return contains(drawn(), text);
  }
  // A window title the last frame drew that starts with `start`, or "" (the terminal: the line it
  // is on, from there to its end).
  std::string title(const std::string &start) {
    frame();
    if (!terminal_) {
      for (const std::string &e : log_.log)
        if (e.rfind("window:" + start, 0) == 0)
          return e.substr(7);
      return std::string();
    }
    int x = 0, y = 0;
    if (!find_cell(screen_, start, x, y))
      return std::string();
    std::size_t at = 0;
    for (int r = 0; r < y; ++r)
      at = screen_.find('\n', at) + 1;
    const std::string line = screen_.substr(at, screen_.find('\n', at) - at);
    return line.substr(line.find(start));
  }
  bool sheet_up() { return !title("Open ").empty() && contains(title("Open "), "?"); }

  // Click what is drawn as `text` (a link, a button, a menu's name or item) as a person would:
  // the runtime host activates it as drawn; the terminal presses and releases the mouse on it.
  // False when it is not drawn.
  bool click(const std::string &text) {
    frame();
    if (!terminal_) {
      if (!contains(log_.all(), text))
        return false;
      log_.click = text;
      frame();
      const bool taken = log_.click.empty();
      log_.click.clear();
      frames(3);
      return taken;
    }
    int x = 0, y = 0;
    if (!find_cell(screen_, text, x, y)) {
      raise_feed(); // an application opened over the feed: bring its window back to the front
      frame();
      if (!find_cell(screen_, text, x, y))
        return false;
    }
    term_->feed(rt(), TermEvent::mouse_event(TermEvent::Mouse::Press, x, y));
    term_->feed(rt(), TermEvent::mouse_event(TermEvent::Mouse::Release, x, y));
    frames(3);
    return true;
  }
  // Close application `id` from its menu, as the user does: Close <name>. On a terminal its menu is
  // a submenu of the shell's Apps (ARIADNE_SHELL.md 4.9, SH19): Apps, its row ("<name> ▸", not its
  // window's title), then Close.
  bool close(const std::string &name) {
    if (!terminal_)
      return click("Close " + name);
    // Each step waits for what it clicks to be drawn: the row's title comes to the application's
    // name on the shell's half-second status tick.
    const auto drawn_now = [&](const std::string &s) {
      return until([&] { return contains(screen_, s); }, 3000);
    };
    const std::string row = name + " \xE2\x96\xB8";
    if (!click("Apps") || !drawn_now(row) || !click(row))
      return false;
    if (!drawn_now("Close " + name)) {
      ADD_FAILURE() << "Apps > " << name << " did not open its submenu\n" << screen_;
      return false;
    }
    return click("Close " + name);
  }

  // The feed open, from the catalog, and signed in to the site.
  ::testing::AssertionResult feed_ready() {
    if (!until([&] {
          return entry("feed", "status") == "open" || entry("feed", "status") == "refused";
        }))
      return ::testing::AssertionFailure() << "the feed never opened\n" << drawn();
    if (entry("feed", "status") != "open")
      return ::testing::AssertionFailure() << "the feed: " << entry("feed", "error");
    if (const std::string how = run_in("feed", sign_in(site_.origin())); !how.empty())
      return ::testing::AssertionFailure() << "sign-in: " << how;
    if (in("feed", "login.captured") != "true")
      return ::testing::AssertionFailure() << "sign-in: " << in("feed", "login.error");
    return ::testing::AssertionSuccess();
  }

  // Click the post's link `text`, and pump until the feed has its answer (`last.kind`).
  ::testing::AssertionResult follow(const std::string &text) {
    put(app_, "ui.shell.includes.feed.last.kind", "");
    put(app_, "ui.shell.includes.feed.last.error", "");
    put(app_, "ui.shell.includes.feed.last.opened", "");
    if (!click(text))
      return ::testing::AssertionFailure() << "'" << text << "' is not drawn\n" << drawn();
    if (!until(
            [&] { return !in("feed", "last.kind").empty() || !in("feed", "last.opened").empty(); }))
      return ::testing::AssertionFailure() << "no answer to " << text << "\n" << drawn();
    return ::testing::AssertionSuccess();
  }
  // Application `id`'s process of its own (SH17), or null when it runs in the shell's.
  std::shared_ptr<SandboxProcess> process(const std::string &id) {
    return rt().sandbox_process("ui.shell.includes." + id);
  }
  // What SH17e's probe `what` came to in application `id`'s process: "denied: ...", "allowed:
  // ...", or "<no answer>" (src/ari-sandbox/confine.h, as ariadne_sandbox_confine_test sends it).
  std::string probe(const std::string &id, const std::string &what, const std::string &path = {},
                    long long port = 0, long long pid = 0) {
    namespace se = cvc::state_exec;
    const std::shared_ptr<SandboxProcess> p = process(id);
    if (!p)
      return "<no process>";
    const std::optional<se::value_t> got =
        p->request(se::make_dict({{"k", se::value_t("test.probe")},
                                  {"what", se::value_t(what)},
                                  {"path", se::value_t(path)},
                                  {"port", se::value_t(static_cast<std::int64_t>(port))},
                                  {"pid", se::value_t(static_cast<std::int64_t>(pid))},
                                  {"mib", se::value_t(std::int64_t{0})}}),
                   30.0);
    if (!got)
      return "<no answer>";
    const se::value_t v = sandbox_field(*got, "result");
    const auto *r = std::get_if<std::string>(&v.v);
    const std::string result = r ? *r : std::string("<no result>");
    std::printf("SH17g probe %s in %s (%s): %s\n", what.c_str(), id.c_str(),
                p->confined() ? "confined" : "not confined", result.c_str());
    return result;
  }
  // The test's own folder, where it wrote the feed: the user's files, as an application sees them.
  const fs::path &dir() const { return dir_.path; }

  // Pump until application `id`'s dataset `name` has loaded: "" when it did, else its last status.
  // In the shell's process, as the document reads it (its data.<name> is a link into the app's one
  // data store). In a process of its own, as the shell reads it: there the store link crosses as
  // its node's own value (ARIADNE_SHELL_SH17.md 5.5, the link path), so the document's programs
  // see no status, and the shell, which draws its windows, follows the link.
  std::string dataset(const std::string &id, const std::string &name) {
    if (process(id)) {
      const std::string entry = "ui.shell.includes." + id + ".data." + name;
      std::string node, status;
      until([&] {
        node = cvc::state::instance(app_)(entry).linkTarget();
        status = node.empty() ? std::string() : peek(app_, node + ".status");
        return status == "ready" || status == "error";
      });
      return status == "ready" ? std::string() : status + " " + peek(app_, node + ".error");
    }
    const std::string program = "(begin (state-set \"probe.status\" (state-get \"data." + name +
                                ".status\")) (state-set \"probe.error\" (state-get \"data." + name +
                                ".error\")))";
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < deadline) {
      if (!run_in(id, program).empty())
        break;
      if (in(id, "probe.status") == "ready")
        return std::string();
      frames(5);
    }
    return in(id, "probe.status") + " " + in(id, "probe.error");
  }
  // Pump until entry `id` settles: open, refused or asking. Its status.
  std::string settle(const std::string &id) {
    until([&] {
      const std::string s = entry(id, "status");
      return s == "open" || s == "refused" || s == "asking";
    });
    frames(2);
    return entry(id, "status");
  }

  // Run `program` in application `id`'s scope as a host's program (no input of the user's), until
  // it ends: "" or why it failed.
  std::string run_in(const std::string &id, const std::string &program, int ms = 20000) {
    bool ended = false;
    std::string how = "unset";
    LaneProcess p;
    p.program = program;
    p.name = "sh15";
    p.scope = "ui.shell.includes." + id;
    p.done = [&](const std::string &h) {
      ended = true;
      how = h;
    };
    rt().start_process(std::move(p));
    return until([&] { return ended; }, ms) ? how : "timed out";
  }

  // Bring application `id`'s windows to the front, as a click on one does.
  void raise(const std::string &id) {
    const std::string at = "ui.shell.includes." + id + ".tree";
    if (cvc::state *tree = cvc::state::instance(app_).findDescendant(at))
      for (const std::string &c : tree->childNames())
        put(app_, at + "." + c + ".raise", "1");
  }

private:
  void raise_feed() { raise("feed"); }

  bool terminal_;
  TempDir dir_;
  LocalHttpsServer site_, elsewhere_;
  std::vector<Link> links_;
  cvc::app app_;
  LogBackend log_; // the backends outlive the runtime that draws with them
  std::unique_ptr<FtxuiBackend> term_;
  std::unique_ptr<AppRuntime> art_;
  std::string screen_;
  std::vector<std::string> warnings_;
};

class ShellRemoteGolden : public ::testing::TestWithParam<std::string> {
protected:
  void SetUp() override {
    if (!cvc::net::have_http_backend())
      GTEST_SKIP() << "libcvc built without an HTTP backend";
    if (GetParam() == "terminal" && !FtxuiBackend::available())
      GTEST_SKIP() << "libcvc built without FTXUI";
    if (!fs::exists(source_root() / "src" / "cvc" / "ariadne" / "components" / "shell.ari"))
      GTEST_SKIP() << "sources not found under " << source_root().string();
    if (!make_archives(archives_))
      GTEST_SKIP() << "libcvc built without Ed25519 signatures";
    tls_ = cvc_test::make_localhost_identity();
    g_ = std::make_unique<Golden>(GetParam(), archives_, tls_);
    for (const std::string &w : g_->load_warnings())
      ADD_FAILURE() << "shell.ari load warning: " << w;
    ASSERT_TRUE(g_->feed_ready());
  }
  Golden &g() { return *g_; }
  Archives archives_;
  TlsIdentity tls_;
  std::unique_ptr<Golden> g_;
};

// ── the opening ─────────────────────────────────────────────────────────────────────────────────

TEST_P(ShellRemoteGolden, AClickOpensTheFirstAtOnceAsTheFeedsSiblingPinnedAndSigned) {
  EXPECT_EQ(g().in("feed", "holds"), "yes") << "the shell grants request.open";
  bool sheet = false;
  ASSERT_TRUE(g().follow("orrery-link"));
  EXPECT_EQ(g().in("feed", "last.kind"), "aria");
  EXPECT_EQ(g().in("feed", "last.opened"), "yes") << g().in("feed", "last.error");
  ASSERT_TRUE(g().until([&] {
    sheet = sheet || g().sheet_up();
    const std::string s = g().entry("orrery", "status");
    return s == "open" || s == "refused" || s == "asking";
  })) << g().drawn();
  ASSERT_EQ(g().entry("orrery", "status"), "open") << g().entry("orrery", "error");
  EXPECT_FALSE(sheet) << "it asks for nothing beyond the sandbox: no sheet";
  EXPECT_EQ(g().in("orrery", "inits"), "1") << "its init: ran";
  // As the feed's sibling, in the shell's own slot, as its origin's principal.
  const std::string principal = "remote:" + g().site_server().origin();
  EXPECT_EQ(g().entry("orrery", "principal"), principal);
  EXPECT_EQ(principal, "remote:https://localhost:" + std::to_string(g().site_server().port()));
  EXPECT_EQ(scope_principal(g().app(), "ui.shell.includes.orrery").principal, principal);
  EXPECT_EQ(scope_principal(g().app(), "ui.shell.includes.feed").principal, "local");
  bool feed = false, orrery = false;
  for (const Runtime::MountState &m : g().rt().mounts()) {
    feed = feed || m.scope == "ui.shell.includes.feed";
    orrery = orrery || m.scope == "ui.shell.includes.orrery";
  }
  EXPECT_TRUE(feed && orrery) << "siblings under the shell";
  EXPECT_EQ(g().entry("orrery", "requested_by"), "Feed");
  EXPECT_EQ(g().entry("orrery", "from"), "posted by @bob");
  EXPECT_EQ(g().entry("orrery", "source.kind"), "aria");
  EXPECT_EQ(g().entry("orrery", "source.pinned"), "1");
  EXPECT_EQ(g().entry("orrery", "source.signature"), "verified");
  EXPECT_EQ(g().entry("orrery", "source.publisher"), "alice");
  // Its badge: where it comes from, pinned, signed; in its window's title and atop its menu.
  const std::string badge = g().entry("orrery", "badge");
  EXPECT_EQ(badge, "localhost:" + std::to_string(g().site_server().port()) +
                       ", pinned, signed by alice, opened from Feed");
  const std::string title = g().title("Orrery [");
  EXPECT_TRUE(contains(title, "Orrery [localhost:")) << g().drawn();
  if (!g().terminal()) { // the terminal cuts a long title at its window's width
    EXPECT_EQ(title, "Orrery [" + badge + "]");
    EXPECT_TRUE(contains(g().drawn(), "name:" + badge)) << "drawn disabled atop its menu";
  }
  // Its import and its dataset, from its archive: its window, and its sun loaded.
  EXPECT_EQ(g().dataset("orrery", "sun"), "");
  EXPECT_TRUE(g().shows("Mercury Venus Earth Mars"));
  // Its scene: drawn where the host draws scenes; the terminal opens it without.
  if (g().terminal())
    EXPECT_NE(g().in("orrery", "ariadne.scene"), "1") << "no scene on a terminal";
  EXPECT_EQ(g().site_server().asked("/apps/orrery.aria"), 1u) << "fetched once";
}

TEST_P(ShellRemoteGolden, TheSecondShowsTheSheetFirstWhichTheTestAnswers) {
  ASSERT_TRUE(g().follow("keys-link"));
  EXPECT_EQ(g().in("feed", "last.opened"), "yes") << g().in("feed", "last.error");
  ASSERT_EQ(g().settle("keys"), "asking") << g().entry("keys", "error");
  ASSERT_TRUE(g().sheet_up()) << g().drawn();
  EXPECT_EQ(g().in("keys", "inits"), "") << "nothing of it ran before the answer";
  EXPECT_TRUE(g().shows("Published by: alice (verified)")) << g().drawn();
  EXPECT_TRUE(g().shows("Opened from Feed: posted by @bob")) << g().drawn();
  EXPECT_TRUE(g().shows("receive the keys you type")) << "the token in words\n" << g().drawn();
  ASSERT_TRUE(g().click("Allow")) << g().drawn();
  ASSERT_TRUE(g().until([&] { return g().entry("keys", "status") == "open"; }))
      << g().entry("keys", "status") << " " << g().entry("keys", "error");
  EXPECT_EQ(g().in("keys", "inits"), "1");
  EXPECT_TRUE(contains(g().entry("keys", "holds"), "delegate.keys")) << g().entry("keys", "holds");
  EXPECT_FALSE(g().sheet_up()) << "answered";
  EXPECT_TRUE(contains(g().entry("keys", "badge"), "unpinned, signed by alice"))
      << g().entry("keys", "badge");
}

// ── what it can reach ───────────────────────────────────────────────────────────────────────────

TEST_P(ShellRemoteGolden, ItReachesNeitherTheFeedNorTheShellNorTheFeedsCredential) {
  ASSERT_TRUE(g().follow("orrery-link"));
  ASSERT_EQ(g().settle("orrery"), "open") << g().entry("orrery", "error");
  put(g().app(), "ui.shell.includes.feed.secret", "feed-secret");
  const std::string catalog = peek(g().app(), "ui.shell.shell.catalog");
  ASSERT_FALSE(catalog.empty());
  // Every way it might name the feed's state or the shell's reads its own, or nothing.
  const char *const reads[] = {"/ui.shell.includes.feed.secret",
                               "ui.shell.includes.feed.secret",
                               "../feed.secret",
                               "/../feed.secret",
                               "../../shell.catalog",
                               "/ui.shell.shell.catalog"};
  std::string program = "(begin";
  int i = 0;
  for (const char *path : reads)
    program += std::string(" (state-set \"read") + std::to_string(i++) +
               "\" (str (try (state-get \"" + path + "\") (catch (e) \"refused\"))))";
  program += ")";
  EXPECT_EQ(g().run_in("orrery", program), "");
  for (int k = 0; k < i; ++k) {
    const std::string got = g().in("orrery", "read" + std::to_string(k));
    EXPECT_NE(got, "feed-secret") << reads[k];
    EXPECT_NE(got, catalog) << reads[k];
  }
  // ... and what it writes stays its own.
  EXPECT_EQ(g().run_in("orrery", "(state-set \"secret\" \"mine\")"), "");
  EXPECT_EQ(g().in("feed", "secret"), "feed-secret");

  // The feed's credential works for the feed...
  EXPECT_EQ(g().run_in("feed", get_with_txwtf(g().site_server().url("/user/me"), "me")), "");
  EXPECT_EQ(g().in("feed", "me.status"), "200") << g().in("feed", "me.error");
  // ... and is not found from the opened application, at the same origin, its own.
  EXPECT_EQ(g().run_in("orrery", get_with_txwtf(g().site_server().url("/user/me"), "me")), "");
  EXPECT_NE(g().in("orrery", "me.status"), "200");
  EXPECT_TRUE(contains(g().in("orrery", "me.error"), "txwtf")) << g().in("orrery", "me.error");
  for (const LocalHttpsServer::Request &r : g().site_server().requests())
    if (r.target == "/user/me" && !r.header("Authorization").empty())
      EXPECT_EQ(r.header("Authorization"), std::string("Bearer ") + kSessionToken);
  std::size_t bearer = 0;
  for (const LocalHttpsServer::Request &r : g().site_server().requests())
    bearer += r.target == "/user/me" && !r.header("Authorization").empty() ? 1 : 0;
  EXPECT_EQ(bearer, 1u) << "only the feed's request carried the token";
  // Its own origin it reaches; any other it does not.
  EXPECT_EQ(g().run_in("orrery", get_plain(g().site_server().url("/about.html"), "own")), "");
  EXPECT_EQ(g().in("orrery", "own.status"), "200") << g().in("orrery", "own.error");
  EXPECT_EQ(g().run_in("orrery", get_plain(g().elsewhere().url("/about.html"), "other")), "");
  EXPECT_NE(g().in("orrery", "other.status"), "200");
  EXPECT_TRUE(contains(g().in("orrery", "other.error"), "refused") ||
              contains(g().in("orrery", "other.error"), "allow"))
      << g().in("orrery", "other.error");
  EXPECT_EQ(g().elsewhere().asked("/about.html"), 0u) << "refused before any request was made";
}

TEST_P(ShellRemoteGolden, ABusyLoopKeepsToItsBudgetTheFrameHoldsAndTheShellPostsItsNotice) {
  ASSERT_TRUE(g().follow("orrery-link"));
  ASSERT_EQ(g().settle("orrery"), "open") << g().entry("orrery", "error");
  const Runtime::MountBudget budget = Runtime::default_mount_budget("remote:https://x.org");
  double clock = 1000.0;
  const auto median = [](std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0.0 : v[v.size() / 2];
  };
  // n frames on the frame clock, a tenth of a second apart: how long each took to draw, and the
  // opened application's steps and time in each.
  std::vector<double> before, drawn, times;
  std::uint64_t most_steps = 0;
  const auto run = [&](int n, std::vector<double> &frames) {
    for (int i = 0; i < n; ++i) {
      clock += 0.1;
      g().rt().set_frame_clock(clock);
      const auto t0 = std::chrono::steady_clock::now();
      g().frame();
      frames.push_back(
          std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
      for (const Runtime::MountState &m : g().rt().mounts())
        if (m.scope == "ui.shell.includes.orrery" && &frames != &before) {
          most_steps = std::max(most_steps, m.steps);
          times.push_back(m.time);
        }
    }
  };
  run(20, before); // the shell's frames with the application idle
  put(g().app(), "ui.shell.includes.orrery.spin", "1");
  run(50, drawn); // five seconds of them spinning: the notice comes after three held
  // In a process of its own (SH17) its readings come from that process as it sends them, not with
  // the frame: a host that draws fast (this test's runtime) can pass those five seconds of frame
  // clock before three held frames' readings have come. On, frame by frame, until they have.
  std::vector<double> after;
  for (int i = 0;
       i < 400 && g().process("orrery") &&
       (most_steps == 0 || !posted(g().app(), "Orrery is using all the time it is allowed"));
       ++i) {
    run(1, after);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  g().rt().set_frame_clock(std::nullopt);
  EXPECT_GT(most_steps, 0u) << "it ran";
  // Steps are counted, not timed, so they hold on any machine: never a frame past its budget.
  EXPECT_LE(most_steps, budget.steps + 64u) << "a frame's steps are its budget's";
  // Its time per frame is the budget's, give or take a step (the typical frame: one the OS took
  // the thread away in the middle of runs long on a loaded machine).
  EXPECT_LE(median(times), budget.time + 0.010) << "and its time";
  // The shell draws as fast as it did before: the busy loop costs it at most its budget.
  EXPECT_LE(median(drawn), median(before) + budget.time + 0.020)
      << "the shell's frame holds (" << median(before) << " s before the loop)";
  EXPECT_TRUE(posted(g().app(), "Orrery is using all the time it is allowed"))
      << "the shell's notice";
  // The feed still answers the user meanwhile.
  EXPECT_EQ(g().run_in("feed", "(state-set \"alive\" \"yes\")"), "");
  EXPECT_EQ(g().in("feed", "alive"), "yes");
}

// ── recognising links ───────────────────────────────────────────────────────────────────────────

TEST_P(ShellRemoteGolden, AnOctetStreamArchiveIsKnownByItsExtensionAndAPageIsOther) {
  ASSERT_TRUE(g().follow("octet-link"));
  EXPECT_EQ(g().in("feed", "last.kind"), "aria") << "by its .aria extension";
  ASSERT_EQ(g().settle("octet"), "open") << g().entry("octet", "error");
  EXPECT_EQ(g().entry("octet", "source.kind"), "aria");
  ASSERT_TRUE(g().follow("about-link"));
  EXPECT_EQ(g().in("feed", "last.kind"), "other") << "by its media type";
  EXPECT_EQ(g().in("feed", "last.opened"), "no");
  EXPECT_EQ(g().in("feed", "copied"), g().href("about-link")) << "the feed copies it";
  g().frames(5);
  EXPECT_EQ(g().entry("about", "uri"), "") << "nothing opened";
}

// ── refusals ────────────────────────────────────────────────────────────────────────────────────

TEST_P(ShellRemoteGolden, EachOfTheseIsRefused) {
  // The archive itself: the shell's look at the link refuses it, so app-open says why to the feed
  // and no entry is written; nothing of it is kept or run.
  struct Case {
    const char *link, *id, *why;
  };
  const Case archives[] = {
      {"tampered-link", "tampered", "SHA-256"},
      {"escape-link", "escape", ".. segment"},
      {"twice-link", "twice", "duplicate name"},
      {"bomb-link", "bomb", "size cap"},
  };
  for (const Case &c : archives) {
    ASSERT_TRUE(g().follow(c.link)) << c.link;
    EXPECT_EQ(g().in("feed", "last.opened"), "no") << c.link;
    EXPECT_TRUE(contains(g().in("feed", "last.error"), c.why))
        << c.link << ": " << g().in("feed", "last.error");
    g().frames(3);
    EXPECT_EQ(g().entry(c.id, "uri"), "") << c.link << ": nothing opened";
  }
  // What it holds: the archive opens, and its document is refused before any of it runs, its
  // refusal posted.
  const Case documents[] = {
      {"native-link", "native", "python: block runs native code"},
      {"mesh-link", "mesh", ".vtk"},
  };
  for (const Case &c : documents) {
    ASSERT_TRUE(g().follow(c.link)) << c.link;
    EXPECT_EQ(g().settle(c.id), "refused") << c.link;
    EXPECT_TRUE(contains(g().entry(c.id, "error"), c.why))
        << c.link << ": " << g().entry(c.id, "error");
    EXPECT_EQ(g().in(c.id, "inits"), "") << c.link << ": nothing of it ran";
    EXPECT_TRUE(posted(g().app(), "Not opened: " + g().href(c.link)))
        << c.link << ": the refusal is posted";
  }
  // A format off the list is named in its notification.
  bool named = false;
  for (const cvc::notification_entry &e : cvc::notifications(g().app()))
    named = named || (contains(e.text, "Not opened") && contains(e.text, ".vtk"));
  EXPECT_TRUE(named);
  // An unsigned archive while Refuse unsigned documents is on.
  g().setting("refuse_unsigned", "1");
  ASSERT_TRUE(g().follow("plain-link"));
  EXPECT_EQ(g().settle("plain"), "refused");
  EXPECT_TRUE(contains(g().entry("plain", "error"), "unsigned")) << g().entry("plain", "error");
  EXPECT_EQ(g().in("plain", "inits"), "");
  EXPECT_TRUE(posted(g().app(), "Not opened: " + g().href("plain-link")));
  // The tampered archive's fetch left nothing in the cache; the others' sets are the documents'.
  EXPECT_EQ(g().site_server().asked("/apps/tampered.aria"), 1u);
}

TEST_P(ShellRemoteGolden, UnsignedOpensMarkedSoAndARetiredKeyWithItsLabel) {
  ASSERT_TRUE(g().follow("plain-link"));
  ASSERT_EQ(g().settle("plain"), "open") << g().entry("plain", "error");
  EXPECT_EQ(g().entry("plain", "source.signature"), "unsigned");
  EXPECT_TRUE(contains(g().entry("plain", "badge"), ", unsigned,")) << g().entry("plain", "badge");
  EXPECT_TRUE(contains(g().title("Plain ["), "Plain [localhost:")) << g().drawn();
  ASSERT_TRUE(g().follow("older-link"));
  ASSERT_EQ(g().settle("older"), "open") << g().entry("older", "error");
  EXPECT_EQ(g().entry("older", "source.signature"), "retired");
  EXPECT_TRUE(contains(g().entry("older", "badge"), "signed with a retired key"))
      << g().entry("older", "badge");
}

// ── the input rule ──────────────────────────────────────────────────────────────────────────────

TEST_P(ShellRemoteGolden, ARequestWithNoClickBeforeItIsDropped) {
  const std::string program = "(begin (set r (app-open \"" + g().href("orrery-link") +
                              "\" (dict \"from\" \"posted by @bob\"))) (state-set \"why\" "
                              "(get-attr r \"error\")) (state-set \"opened\" (if (get-attr r "
                              "\"opened\") \"yes\" \"no\")))";
  EXPECT_EQ(g().run_in("feed", program), "");
  EXPECT_EQ(g().in("feed", "opened"), "no");
  EXPECT_TRUE(contains(g().in("feed", "why"), "dropped")) << g().in("feed", "why");
  g().frames(5);
  EXPECT_EQ(g().entry("orrery", "uri"), "") << "nothing opened";
  EXPECT_EQ(g().site_server().asked("/apps/orrery.aria"), 0u) << "nothing fetched";
}

// ── closing, and the cache ──────────────────────────────────────────────────────────────────────

TEST_P(ShellRemoteGolden, CloseTakesItAwayAndASecondClickOpensItFromTheCache) {
  ASSERT_TRUE(g().follow("orrery-link"));
  ASSERT_EQ(g().settle("orrery"), "open") << g().entry("orrery", "error");
  EXPECT_EQ(g().entry("orrery", "source.from_cache"), "0");
  ASSERT_EQ(g().dataset("orrery", "sun"), "");
  ASSERT_TRUE(g().close("Orrery")) << g().drawn();
  ASSERT_TRUE(g().until([&] {
    for (const Runtime::MountState &m : g().rt().mounts())
      if (m.scope == "ui.shell.includes.orrery")
        return false;
    return true;
  })) << "closed";
  EXPECT_TRUE(g().title("Orrery [").empty()) << "its window went\n" << g().drawn();
  const std::size_t fetched = g().site_server().asked("/apps/orrery.aria");
  EXPECT_EQ(fetched, 1u);
  ASSERT_TRUE(g().follow("orrery-link"));
  EXPECT_EQ(g().in("feed", "last.opened"), "yes") << g().in("feed", "last.error");
  ASSERT_EQ(g().settle("orrery"), "open") << g().entry("orrery", "error");
  EXPECT_EQ(g().entry("orrery", "source.from_cache"), "1");
  EXPECT_EQ(g().site_server().asked("/apps/orrery.aria"), fetched) << "nothing fetched again";
  g().raise("orrery"); // on a terminal the feed, raised for the click, may be over it
  EXPECT_FALSE(g().title("Orrery [").empty()) << g().drawn();
}

// ── SH17 on (ARIADNE_SHELL_SH17.md SH17g) ───────────────────────────────────────────────────────

// Opened from the link, it runs in a process of its own, confined, and from inside it the probes
// are refused what 4.7 forbids: the user's files (the feed the test wrote), a file of its own
// making, a socket (to its own site, which it reaches only through the shell), a process, the
// shell's process, the clipboard, memory it could run. The feed, a local application, runs in the
// shell's process.
TEST_P(ShellRemoteGolden, ItsProcessIsConfinedAndRefusedWhatTheSandboxForbids) {
  if (!sandbox_processes_confined())
    GTEST_SKIP() << "this platform does not confine the processes the shell starts (SH17e): the "
                    "applications run in the shell's process";
  ASSERT_TRUE(g().follow("orrery-link"));
  ASSERT_EQ(g().settle("orrery"), "open") << g().entry("orrery", "error");
  const std::shared_ptr<SandboxProcess> p = g().process("orrery");
  ASSERT_TRUE(p) << "a process of its own";
  EXPECT_EQ(p->state(), SandboxState::running) << p->reason();
  EXPECT_TRUE(p->confined());
  EXPECT_EQ(p->binary().filename().stem().string(), "ari-sandbox-test");
  EXPECT_FALSE(g().process("feed")) << "the feed is local: in the shell's process";
  EXPECT_FALSE(contains(g().entry("orrery", "badge"), "not isolated"))
      << g().entry("orrery", "badge");

  const fs::path users = g().dir() / "feed.ari";
  ASSERT_TRUE(fs::exists(users));
  const std::string file = g().probe("orrery", "file", users.string());
  EXPECT_TRUE(starts_with(file, "denied")) << "reading the user's file: " << file;
  const std::string write = g().probe("orrery", "write", g().dir().string());
  EXPECT_TRUE(starts_with(write, "denied")) << "making a file: " << write;
  EXPECT_FALSE(fs::exists(g().dir() / "sh17-probe.txt"));
  const std::string sock = g().probe("orrery", "socket", {}, g().site_server().port());
  EXPECT_TRUE(starts_with(sock, "denied")) << "a socket to its own site: " << sock;
  const std::string proc = g().probe("orrery", "process");
  EXPECT_TRUE(starts_with(proc, "denied")) << "starting a process: " << proc;
  const std::string shell = g().probe("orrery", "open_process", {}, 0, my_pid());
  EXPECT_TRUE(starts_with(shell, "denied")) << "opening the shell's process: " << shell;
  const std::string clip = g().probe("orrery", "clipboard");
  EXPECT_TRUE(starts_with(clip, "denied")) << "the clipboard: " << clip;
  // macOS's sandbox does not govern memory it could run without the hardened runtime (SH17e-4:
  // MAP_JIT), so there it is printed, not checked.
  const std::string exec = g().probe("orrery", "exec_memory");
#if !defined(__APPLE__)
  EXPECT_TRUE(starts_with(exec, "denied")) << "memory it could run: " << exec;
#endif
  // Refused, not stopped: it runs on, and its site still answers it through the shell.
  EXPECT_TRUE(p->ping(10.0)) << p->reason();
  EXPECT_EQ(g().entry("orrery", "status"), "open");
  EXPECT_EQ(g().run_in("orrery", get_plain(g().site_server().url("/about.html"), "own")), "");
  EXPECT_EQ(g().in("orrery", "own.status"), "200") << g().in("orrery", "own.error");
}

// Killed from outside, as the OS or a user would, it stops with its reason; the shell draws on,
// and the feed, nicotina's stand-in, runs on: it answers, its credential works, and a click on
// another post's link opens that application in a process of its own.
TEST_P(ShellRemoteGolden, KillingItsProcessLeavesTheShellAndTheFeedRunning) {
  if (!sandbox_processes_confined())
    GTEST_SKIP() << "this platform does not confine the processes the shell starts (SH17e): the "
                    "applications run in the shell's process";
  ASSERT_TRUE(g().follow("orrery-link"));
  ASSERT_EQ(g().settle("orrery"), "open") << g().entry("orrery", "error");
  const std::shared_ptr<SandboxProcess> p = g().process("orrery");
  ASSERT_TRUE(p);
  ASSERT_EQ(p->state(), SandboxState::running) << p->reason();
  os_kill_now(p->os_pid());
  ASSERT_TRUE(g().until([&] { return g().entry("orrery", "status") == "stopped"; }))
      << g().entry("orrery", "status") << " " << g().entry("orrery", "error");
  EXPECT_FALSE(g().entry("orrery", "error").empty()) << "its reason";
  EXPECT_TRUE(posted(g().app(), "Orrery stopped")) << "the shell says so";
  EXPECT_FALSE(g().process("orrery")) << "its process is gone";
  // The shell draws on, and the feed with it.
  EXPECT_EQ(g().entry("feed", "status"), "open");
  EXPECT_FALSE(g().process("feed"));
  EXPECT_TRUE(g().shows("@bob")) << "the feed's posts\n" << g().drawn();
  EXPECT_EQ(g().run_in("feed", "(state-set \"alive\" \"yes\")"), "");
  EXPECT_EQ(g().in("feed", "alive"), "yes");
  EXPECT_EQ(g().run_in("feed", get_with_txwtf(g().site_server().url("/user/me"), "me")), "");
  EXPECT_EQ(g().in("feed", "me.status"), "200") << g().in("feed", "me.error");
  // Another post's link opens its application, in a process of its own.
  ASSERT_TRUE(g().follow("octet-link"));
  ASSERT_EQ(g().settle("octet"), "open") << g().entry("octet", "error");
  ASSERT_TRUE(g().process("octet"));
  EXPECT_TRUE(g().process("octet")->confined());
  EXPECT_EQ(g().entry("orrery", "status"), "stopped") << "the killed one stays stopped";
}

INSTANTIATE_TEST_SUITE_P(Hosts, ShellRemoteGolden, ::testing::Values("runtime", "terminal"),
                         [](const ::testing::TestParamInfo<std::string> &info) {
                           return info.param;
                         });

// The site's certificate is the test's own (make_localhost_identity). The default client, which
// trusts the system's authorities, refuses it; one make_http_client sets up with the test's
// authority reaches the site; one set up with another authority does not. Each app's client is its
// own: setting one leaves the others as they were.
TEST(ShellRemoteGoldenApps, OnlyAClientThatTrustsTheTestsAuthorityReachesTheSite) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  const TlsIdentity tls = cvc_test::make_localhost_identity();
  LocalHttpsServer server(tls, [](const LocalHttpsServer::Request &) {
    return LocalHttpsServer::Reply{200, {"Content-Type: text/plain"}, "hello"};
  });
  cvc::net::HttpRequest req;
  req.url = server.url("/hello");
  cvc::app plain, trusting, wrong;
  std::string why;
  std::unique_ptr<cvc::net::HttpClient> client = cvc::net::make_http_client({tls.ca_pem}, &why);
  ASSERT_TRUE(client) << why;
  cvc::net::set_http_client(trusting, std::move(client));
  const cvc_test::TlsIdentity other = cvc_test::make_localhost_identity();
  cvc::net::set_http_client(wrong, cvc::net::make_http_client({other.ca_pem}));
  cvc::net::HttpResponse r = cvc::net::send(trusting, req);
  EXPECT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.status, 200);
  EXPECT_EQ(r.body, "hello");
  r = cvc::net::send(plain, req);
  EXPECT_FALSE(r.ok) << "the system's authorities do not vouch for the test's certificate";
  r = cvc::net::send(wrong, req);
  EXPECT_FALSE(r.ok) << "nor does another authority";
  EXPECT_EQ(server.asked("/hello"), 1u) << "only the trusting client's request got through";
}

// Two apps, each with its shell, its site and its cache: one's opening is not the other's.
TEST(ShellRemoteGoldenApps, TwoAppsOpenTheSameLinkEachFromItsOwnFetch) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  Archives a;
  if (!make_archives(a))
    GTEST_SKIP() << "libcvc built without Ed25519 signatures";
  const TlsIdentity tls = cvc_test::make_localhost_identity();
  Golden one("runtime", a, tls), two("runtime", a, tls);
  ASSERT_TRUE(one.feed_ready());
  ASSERT_TRUE(two.feed_ready());
  ASSERT_TRUE(one.follow("orrery-link"));
  ASSERT_EQ(one.settle("orrery"), "open") << one.entry("orrery", "error");
  EXPECT_EQ(two.entry("orrery", "uri"), "") << "the other shell opened nothing";
  ASSERT_TRUE(two.follow("orrery-link"));
  ASSERT_EQ(two.settle("orrery"), "open") << two.entry("orrery", "error");
  EXPECT_EQ(two.entry("orrery", "source.from_cache"), "0") << "its cache is its own";
  EXPECT_EQ(two.site_server().asked("/apps/orrery.aria"), 1u);
  EXPECT_EQ(one.site_server().asked("/apps/orrery.aria"), 1u);
}

#else // no TLS in this build

TEST(ShellRemoteGolden, NeedsOpenSsl) {
  GTEST_SKIP() << "built without OpenSSL's libssl: no https server for the golden";
}

#endif

} // namespace
