// The nicotina golden's picture (docs/roadmap/ARIADNE_SHELL.md 4.12, SH15): the real shell
// (components/shell.ari) in arigl's runtime, offscreen, with the fixture feed open from its
// catalog. The test clicks the first post's link with ImGui's own pointer input; the shell fetches
// the signed archive over https from a localhost server with a certificate the test makes, and
// opens it at once beside the feed. Its scene window (its scene, drawn from its dataset by its own
// renderer) is compared with a golden image, within cvcgl_ari_golden's tolerance. The rest of
// 4.12's list is shell_remote_golden's (GL-free and on FTXUI), from the same fixtures
// (src/cvc/tests/shell_remote_fixture.h).
//
//   cvcgl_shell_remote_golden <golden dir> <output dir>
//
// The picture is the scene window's work area, which its viewport fills: below its title, which
// carries the document's badge, whose origin has the server's port (it differs run to run). The
// window's place is seeded (<sub-prefix>.tree.ariadne_scene.geometry) as a user's last placement
// would be.
//
// With SH17 on (docs/roadmap/ARIADNE_SHELL_SH17.md SH17g), as the shell's settings ship: where
// this platform confines the processes the shell starts, the application runs in one of its own,
// confined, and its scene window is compared with the same golden.
//
//   CVC_UPDATE_GOLDEN=1    write the golden instead of comparing (the reference one only under
//                          llvmpipe: GALLIUM_DRIVER=llvmpipe, Mesa's opengl32 beside the test)
//   CVC_GOLDEN_VARIANT=v   compare with (or write) shell_remote.v.png where one exists
//                          (default "macos" on Apple: shell_remote.macos.png, the package-macos
//                          jobs' render, whose shapes' edges land a pixel apart from llvmpipe's)
//
// On a failed comparison <output dir>/shell_remote.actual.png and .diff.png are written. Skips
// (rc 0) where nothing rasterises, unless CVC_REQUIRE_RENDER=1; and where libcvc has no HTTP
// backend, no Ed25519 signatures or no TLS for the test's server.
#include "golden_util.h"
#include "streaming_test_util.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/net_host.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/core/app.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#include <cvc/gl/ariadne/scene_realize.h>
#include <cvc/net/http_client.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>
#include <vtkOpenGLRenderWindow.h>

#ifdef CVC_SH15_HAVE_TLS
#include "local_https_server.h"
#include "shell_remote_fixture.h"
#endif
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#include <imgui_internal.h>
#endif

namespace fs = std::filesystem;
using cvcgl_golden::Image;
using cvcgl_golden::Tolerance;
using cvcgl_test::check;

namespace {

constexpr int kWidth = 960, kHeight = 720;
constexpr double kDt = 1.0 / 30.0;
constexpr int kMinFrames = 4;
constexpr int kRasterSettleFrames = 10;
const double kBackground[3] = {0.09, 0.10, 0.12};
// cvcgl_ari_golden's tolerance (measured there across Mesa versions and GPUs).
const Tolerance kTolerance{40, 0.00002};

std::string glRenderer(cvc::gl::SceneRenderer &view) {
  auto *win = vtkOpenGLRenderWindow::SafeDownCast(view.renderWindow());
  if (!win)
    return {};
  const std::string caps = win->ReportCapabilities();
  const std::string key = "OpenGL renderer string:";
  const auto at = caps.find(key);
  if (at == std::string::npos)
    return {};
  std::string r = caps.substr(at + key.size(), caps.find('\n', at) - at - key.size());
  r.erase(0, r.find_first_not_of(' '));
  return r;
}

std::string goldenVariant() {
  if (const char *v = std::getenv("CVC_GOLDEN_VARIANT"))
    return v;
#ifdef __APPLE__
  return "macos";
#else
  return "";
#endif
}

#if defined(CVC_ENABLE_IMGUI) && defined(CVC_SH15_HAVE_TLS)

using namespace cvc_test::sh15;

std::string peek(cvc::app &app, const std::string &path) {
  const cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? const_cast<cvc::state *>(n)->value() : std::string();
}

// The ImGui window drawn for window `id` of the scope `scope` (its name is
// "<title>###<id>@<scope>"), or null.
ImGuiWindow *window_of(cvc::gl::ImGuiOverlay &ui, const std::string &id, const std::string &scope) {
  ImGui::SetCurrentContext(ui.imguiContext());
  const std::string tail = "###" + id + "@" + scope;
  for (ImGuiWindow *w : ImGui::GetCurrentContext()->Windows) {
    const std::string name = w->Name;
    if (w->Active && name.size() >= tail.size() &&
        name.compare(name.size() - tail.size(), tail.size(), tail) == 0)
      return w;
  }
  return nullptr;
}

std::string window_names(cvc::gl::ImGuiOverlay &ui) {
  ImGui::SetCurrentContext(ui.imguiContext());
  std::string out;
  for (ImGuiWindow *w : ImGui::GetCurrentContext()->Windows)
    if (w->Active)
      out += std::string("    ") + w->Name + "\n";
  return out;
}

// The pixels of `img` inside `r` (ImGui's coordinates: px from the view's top-left).
Image crop(const Image &img, const ImRect &r) {
  Image out;
  const int x0 = std::max(0, static_cast<int>(r.Min.x)),
            y0 = std::max(0, static_cast<int>(r.Min.y));
  const int x1 = std::min(img.w, static_cast<int>(r.Max.x)),
            y1 = std::min(img.h, static_cast<int>(r.Max.y));
  if (x1 <= x0 || y1 <= y0)
    return out;
  out.w = x1 - x0;
  out.h = y1 - y0;
  out.rgb.resize(static_cast<std::size_t>(out.w) * out.h * 3);
  for (int y = 0; y < out.h; ++y)
    for (int x = 0; x < out.w; ++x)
      for (int k = 0; k < 3; ++k)
        out.rgb[(static_cast<std::size_t>(y) * out.w + x) * 3 + k] = img.at(x0 + x, y0 + y)[k];
  return out;
}

int run(const fs::path &goldenDir, const fs::path &outDir) {
  const std::string name = "shell_remote";
  std::printf("== %s\n", name.c_str());
  if (!cvc::net::have_http_backend()) {
    std::printf("  skipped: libcvc was built without an HTTP backend\n");
    return cvcgl_test::finish("cvcgl_shell_remote_golden");
  }
  Archives archives;
  if (!make_archives(archives)) {
    std::printf("  skipped: libcvc was built without Ed25519 signatures\n");
    return cvcgl_test::finish("cvcgl_shell_remote_golden");
  }
  const cvc_test::TlsIdentity tls = cvc_test::make_localhost_identity();
  cvc_test::LocalHttpsServer server(tls, site(archives));
  const fs::path src = fs::path(__FILE__).parent_path().parent_path().parent_path();
  TempDir dir("sh15_gl");
  write_file(dir.path, "feed.ari",
             feed_doc({{"orrery-link", server.url("/apps/orrery.aria") +
                                           "#sha256=" + archives.orrery.manifest_sha256}}));
  write_file(dir.path, "feed.policy", feed_policy(server.origin()));
  const fs::path catalog = write_file(dir.path, "apps.json", kCatalog);

  cvc::app app;
  // As cvcgl_ari_golden draws: the pinned font alone, UI scale 1, panels open, a fixed delta.
  cvc::gl::ImGuiOverlay::setUiFontPath(
      app, (goldenDir / "fonts" / "LiberationSans-Regular.ttf").string());
  cvc::gl::ImGuiOverlay::setUiFontFallbacks(app, false);
  cvc::gl::SceneGraph sg(app, "golden");
  sg.setDiagnosticChromeVisible(false);
  cvc::gl::SceneRenderer view(sg, kWidth, kHeight, /*offscreen=*/true, "main");
  view.setBackground(kBackground[0], kBackground[1], kBackground[2]);
  cvc::gl::CameraController cam(view);
  cam.setMode(cvc::gl::CameraController::Mode::Orbit);
  cvc::gl::ImGuiOverlay ui(view);
  if (!check(ui.enabled(), name + ": the ImGui overlay is enabled"))
    return cvcgl_test::finish("cvcgl_shell_remote_golden");
  ui.attachCamera(cam);
  ui.setVisible(true);
  ui.setTouchMode(false);
  ui.setUiScale(1.0f);
  ui.setToggleButtonEnabled(false);
  ui.setPanelsOpen(true);
  ui.setFixedDeltaTime(static_cast<float>(kDt));

  std::string why;
  std::unique_ptr<cvc::net::HttpClient> client = cvc::net::make_http_client({tls.ca_pem}, &why);
  if (!check(client != nullptr, name + ": a client that trusts the test's certificate", why))
    return cvcgl_test::finish("cvcgl_shell_remote_golden");
  cvc::net::set_http_client(app, std::move(client));

  cvc::gl::ariadne::AriRuntime rt(view, cam, ui);
  rt.add_component_path((src / "cvc" / "ariadne").string());
  cvc::ariadne::AppRuntime &art = rt.app_runtime();
  cvc::ariadne::NetHostConfig net;
  net.enabled = true;
  check(rt.enable_net(net).empty(), name + ": the network is on");
  art.set_doc_cache((dir.path / "cache").string());
  art.set_publisher_keys(archives.publisher_keys());
  art.set_document_args({"--catalog", catalog.string(), "--open", "feed"}, "arigl run shell.ari",
                        true);
  const std::string p = rt.prefix().empty() ? std::string() : rt.prefix() + ".";
  // Where the windows go, as a user's last placement: the feed on the left, the application's
  // scene window and its panel on the right, apart.
  cvc::state &tree = cvc::state::instance(app);
  tree(p + "includes.feed.tree.Feed.geometry").value("16,40,420,300");
  tree(p + "includes.orrery.tree.ariadne_scene.geometry").value("460,40,480,360");
  tree(p + "includes.orrery.tree.Orrery.geometry").value("16,440,420,200");
  const std::vector<std::string> warnings =
      rt.load((src / "cvc" / "ariadne" / "components" / "shell.ari").string());
  for (const std::string &w : warnings)
    std::printf("  load: %s\n", w.c_str());
  check(warnings.empty(), name + ": the shell loads without warnings");

  using clock = std::chrono::steady_clock;
  const auto step_until = [&](auto pred, std::chrono::seconds limit) {
    const auto until = clock::now() + limit;
    while (!pred() && clock::now() < until) {
      rt.step(kDt);
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return pred();
  };
  const std::string feed = p + "shell.apps.feed.status", orrery = p + "shell.apps.orrery.";
  if (!check(step_until([&] { return peek(app, feed) == "open"; }, std::chrono::seconds(20)),
             name + ": the feed opens from the catalog", peek(app, p + "shell.apps.feed.error")))
    return cvcgl_test::finish("cvcgl_shell_remote_golden");
  for (int i = 0; i < kMinFrames; ++i)
    rt.step(kDt);

  // The first post's link, where the feed draws it: its first line, past "@bob: ".
  ImGuiWindow *fw = window_of(ui, "Feed", p + "includes.feed");
  if (!check(fw != nullptr, name + ": the feed's window is drawn", window_names(ui)))
    return cvcgl_test::finish("cvcgl_shell_remote_golden");
  ImGui::SetCurrentContext(ui.imguiContext());
  const ImVec2 start = fw->DC.CursorStartPos;
  const float lx = start.x + ImGui::CalcTextSize("@bob: ").x + ImGui::CalcTextSize("orr").x;
  const float ly = start.y + ImGui::GetTextLineHeight() * 0.5f;
  std::printf("  clicking the link at (%.0f, %.0f)\n", lx, ly);
  ImGuiIO &io = ImGui::GetIO(); // one change a frame, as ImGui applies them
  io.AddMousePosEvent(lx, ly);
  rt.step(kDt);
  io.AddMouseButtonEvent(0, true);
  rt.step(kDt);
  io.AddMouseButtonEvent(0, false);
  rt.step(kDt);
  io.AddMousePosEvent(940.0f, 700.0f); // away, so nothing is hovered in the picture
  rt.step(kDt);

  const bool opened = step_until(
      [&] {
        const std::string s = peek(app, orrery + "status");
        return s == "open" || s == "refused" || s == "asking";
      },
      std::chrono::seconds(30));
  if (!check(opened && peek(app, orrery + "status") == "open",
             name + ": a click on the link opens it at once, with no sheet",
             peek(app, orrery + "status") + " " + peek(app, orrery + "error") +
                 "; the feed: " + peek(app, p + "includes.feed.last.error")))
    return cvcgl_test::finish("cvcgl_shell_remote_golden");
  check(peek(app, orrery + "principal") == "remote:" + server.origin(),
        name + ": as its origin's principal", peek(app, orrery + "principal"));
  check(peek(app, orrery + "badge").find("pinned, signed by alice") != std::string::npos,
        name + ": its badge says pinned, signed", peek(app, orrery + "badge"));
  // SH17g: where the platform confines the processes the shell starts, in one of its own.
  if (cvc::ariadne::sandbox_processes_confined()) {
    const auto proc = rt.app_runtime().runtime().sandbox_process(p + "includes.orrery");
    check(proc && proc->confined(), name + ": it runs in a process of its own, confined",
          proc ? proc->reason() : std::string("no process"));
  }

  // Its scene realized and its dataset drawn: the mounted scene's work done, then frames for the
  // window to show it (cvcgl_ari_golden's wait).
  check(step_until([&] { return !rt.mounted_scenes().empty(); }, std::chrono::seconds(20)),
        name + ": its scene is realized");
  int idle = 0;
  const auto until = clock::now() + std::chrono::seconds(60);
  while (idle <= kMinFrames && clock::now() < until) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    rt.step(kDt);
    bool busy = rt.app_runtime().runtime().media_stale();
    for (const auto *s : rt.mounted_scenes())
      for (const auto &probe : s->pending_work)
        busy = busy || (probe && probe());
    idle = busy ? 0 : idle + 1;
  }
  check(idle > kMinFrames, name + ": its scene's work has finished");
  for (int i = 0; i < kMinFrames; ++i)
    rt.step(kDt);

  ImGuiWindow *sw = window_of(ui, "ariadne_scene", p + "includes.orrery");
  if (!check(sw != nullptr, name + ": its scene window is drawn", window_names(ui)))
    return cvcgl_test::finish("cvcgl_shell_remote_golden");
  std::printf("  windows:\n%s", window_names(ui).c_str());
  // The window's work area: below its title, inside its padding, which the scene's viewport
  // fills (the padding is the window's translucent background, which shows what is behind it).
  const auto inner = [&] {
    ImGuiWindow *w = window_of(ui, "ariadne_scene", p + "includes.orrery");
    return w ? w->WorkRect : ImRect();
  };
  auto render = [&] {
    rt.frame(kDt);
    return crop(cvcgl_golden::fromFrameRGB(view.frameRGB(), view.frameWidth(), view.frameHeight()),
                inner());
  };
  Image actual = render(), next = render();
  int settle = 0;
  cvcgl_golden::Comparison same = cvcgl_golden::compare(next, actual, {0, 0.0});
  while (!same.pass && settle < kRasterSettleFrames) {
    actual = std::move(next);
    next = render();
    same = cvcgl_golden::compare(next, actual, {0, 0.0});
    ++settle;
  }
  check(same.pass, name + ": one more frame draws the same pixels",
        cvcgl_golden::describe(same, {0, 0.0}));
  for (const std::string &w : rt.take_warnings())
    std::printf("  runtime: %s\n", w.c_str());
  check(!actual.empty() && actual.w > 400 && actual.h > 300,
        name + ": captured the scene window's inside",
        std::to_string(actual.w) + "x" + std::to_string(actual.h));

  const std::string renderer = glRenderer(view);
  std::printf("  %dx%d of the scene window on %s\n", actual.w, actual.h,
              renderer.empty() ? "(unknown renderer)" : renderer.c_str());

  // Which golden: as cvcgl_ari_golden picks it, a reference one written only under llvmpipe.
  const bool update = cvcgl_golden::envFlag("CVC_UPDATE_GOLDEN");
  const std::string variant = goldenVariant();
  const fs::path reference = goldenDir / (name + ".png");
  const fs::path platform = goldenDir / (name + "." + variant + ".png");
  fs::path golden = reference;
  if ((update && !variant.empty()) || (!update && !variant.empty() && fs::exists(platform)))
    golden = platform;
  if (update && variant.empty() && renderer.find("llvmpipe") == std::string::npos) {
    check(false, name + ": refusing to write a reference golden from " + renderer,
          "make it under Mesa llvmpipe (GALLIUM_DRIVER=llvmpipe), or set CVC_GOLDEN_VARIANT");
    return cvcgl_test::finish("cvcgl_shell_remote_golden");
  }
  std::printf("  golden %s (channel +-%d, at most %.4f%% of pixels beyond it)\n",
              golden.filename().string().c_str(), kTolerance.channel,
              100.0 * kTolerance.maxFraction);
  std::string report;
  const bool ok = cvcgl_golden::checkGolden(name, actual, golden.string(), outDir.string(),
                                            kTolerance, update, report);
  check(ok, name + (update ? ": golden written" : ": matches its golden"), report);
  return cvcgl_test::finish("cvcgl_shell_remote_golden");
}

#endif

} // namespace

int main(int argc, char **argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: %s <golden dir> <output dir>\n", argv[0]);
    return 2;
  }
  const fs::path goldenDir = argv[1], outDir = argv[2];
  auto skip = [](const std::string &why) {
    if (cvcgl_golden::envFlag("CVC_REQUIRE_RENDER"))
      check(false, "CVC_REQUIRE_RENDER is set, but " + why);
    else
      std::printf("  skipped: %s\n", why.c_str());
    return cvcgl_test::finish("cvcgl_shell_remote_golden");
  };
#ifndef CVC_ENABLE_IMGUI
  return skip("cvcGL was built without CVC_ENABLE_IMGUI (no ImGui backend to render)");
#elif !defined(CVC_SH15_HAVE_TLS)
  (void)goldenDir;
  (void)outDir;
  std::printf("  skipped: built without OpenSSL's libssl (no https server for the golden)\n");
  return cvcgl_test::finish("cvcgl_shell_remote_golden");
#else
  if (!cvc::gl::ariadne::AriRuntime::have_yaml())
    return skip("libcvc was built without the .ari YAML loader");
  {
    cvc::app probe;
    if (!cvcgl_test::renderAvailable(probe))
      return cvcgl_test::finish("cvcgl_shell_remote_golden");
  }
  return run(goldenDir, outDir);
#endif
}
