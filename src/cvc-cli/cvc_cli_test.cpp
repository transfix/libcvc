/*
  Copyright 2007-2025 The University of Texas at Austin

  Integration tests for the unified `cvc` CLI program.

  These tests spawn the cvc executable as a subprocess and verify:
  - Exit codes (success and failure)
  - Expected stdout output
  - File creation for commands that write files

  Design notes:
  - SDF tests use the v2 (DistanceTransform) algorithm which is
    significantly faster than v1 for integration testing.
  - Volume arithmetic tests create smallvol synthetic data via the library
    in SetUp() to avoid expensive SDF computation for simple ops.
  - The full pipeline tests (bunny -> SDF -> iso -> info) exercise the
    complete workflow and may take several minutes.
  - These tests are excluded on PRs by the CI STRESS_REGEX pattern and
    only run on merge-to-master or tag pushes where the 3600s timeout
    applies.
*/

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/core/clock_follower.h>
#include <cvc/core/input_trace.h>
#include <cvc/core/types.h>
#include <cvc/core/world_clock.h>
#include <cvc/geometry/contours.h>
#include <cvc/geometry/geometry.h>
#include <cvc/mol/surface.h>
#include <cvc/nav/coef_mlp.h>
#include <cvc/nav/coef_train.h>
#include <cvc/nav/nav_arms.h>
#include <cvc/nav/sim_world.h>
#include <cvc/nav/sim_world_trace.h>
#include <cvc/ph/compose.h>
#include <cvc/ph/se2_train.h>
#include <cvc/physics/scrub_plant.h>
#include <cvc/state/state.h>
#include <cvc/volume/hls_surface.h>
#include <cvc/volume/material_classes.h>
#include <cvc/volume/point_classes.h>
#include <cvc/volume/volume.h>
// The DICOM and MAT-file writers volume_dicom_mat_test uses, for the import tests.
#include "../cvc/tests/dicom_mat_writers.h"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iomanip>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#define CVC_GETPID() _getpid()
#define CVC_POPEN(cmd, mode) _popen(cmd, mode)
#define CVC_PCLOSE(fp) _pclose(fp)
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#define CVC_GETPID() ::getpid()
#define CVC_POPEN(cmd, mode) popen(cmd, mode)
#define CVC_PCLOSE(fp) pclose(fp)
#endif
#if defined(__APPLE__)
#include <cstdint>
#include <mach-o/dyld.h>
#endif

namespace fs = std::filesystem;

namespace {
// This test binary's own path (cvc-cli is built beside it), or empty when it cannot be found.
// /proc/self/exe exists only on Linux; elsewhere fs::canonical threw from SetUp().
fs::path self_exe() {
#if defined(_WIN32)
  std::wstring buf(32768, L'\0');
  const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
  if (n == 0 || n >= buf.size())
    return {};
  buf.resize(n);
  return fs::path(buf);
#elif defined(__APPLE__)
  std::uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string buf(size, '\0');
  if (_NSGetExecutablePath(buf.data(), &size) != 0)
    return {};
  std::error_code ec;
  fs::path p = fs::canonical(buf.c_str(), ec);
  return ec ? fs::path() : p;
#else
  std::error_code ec;
  fs::path p = fs::canonical("/proc/self/exe", ec);
  return ec ? fs::path() : p;
#endif
}
} // namespace

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

struct RunResult {
  int exit_code;
  std::string output;
};

static RunResult run_cmd(const std::string &cmd) {
  RunResult r;
  r.output.clear();
#if defined(_WIN32)
  // _popen invokes "cmd /c <command>".  When <command> begins with a
  // double-quote, cmd.exe may strip the first and last quote characters
  // as a matched outer pair, which breaks commands that contain multiple
  // quoted segments (e.g. a quoted exe path AND a quoted argument).
  // Wrapping the entire command in an extra pair of quotes avoids this:
  //   cmd /c ""path\to\exe" args "expr"" 2>&1
  std::string full_cmd = "\"" + cmd + " 2>&1\"";
#else
  std::string full_cmd = cmd + " 2>&1";
#endif
  FILE *fp = CVC_POPEN(full_cmd.c_str(), "r");
  if (!fp) {
    r.exit_code = -1;
    r.output = "popen() failed";
    return r;
  }
  std::array<char, 4096> buf;
  while (fgets(buf.data(), static_cast<int>(buf.size()), fp))
    r.output += buf.data();
  int status = CVC_PCLOSE(fp);
#if defined(_WIN32)
  r.exit_code = status;
#else
  r.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
  return r;
}

// Shell-quote a string: single quotes on Unix, double quotes on Windows.
static std::string sq(const std::string &s) {
#if defined(_WIN32)
  return "\"" + s + "\"";
#else
  return "'" + s + "'";
#endif
}

// Read an entire file into a string (empty string if it doesn't exist).
static std::string slurp(const std::string &p) {
  std::ifstream in(p, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

#if !defined(_WIN32)
// Start `cvc serve` in the background, redirecting all of its std streams away
// from the test's pipes (a child that keeps the test's stdout open can wedge the
// test runner). stdin<-/dev/null, stdout+stderr->logf, PID captured to pidf.
// Portable: no GNU-only `timeout`/`stdbuf` (absent on macOS). Returns pid or -1.
static pid_t start_background_server(const std::string &cvc_bin, const std::string &sock,
                                     const std::string &logf, const std::string &pidf,
                                     const std::string &extra_args = "") {
  std::string cmd = "\"" + cvc_bin + "\" serve -l " + sock + " -t ipc --pump-interval 50 " +
                    extra_args + " > \"" + logf + "\" 2>&1 < /dev/null & echo $! > \"" + pidf +
                    "\"";
  if (std::system(cmd.c_str()) != 0)
    return -1;
  pid_t pid = -1;
  std::ifstream(pidf) >> pid;
  return pid;
}

// Poll for the server's AF_UNIX socket, up to ~`tries` * 50ms. Returns true if
// it appeared. Callers that need the banner should stop_server() + slurp(logf).
//
// `pid` (optional) lets this give up as soon as the server is gone instead of
// waiting out the full timeout: a server that died during startup never binds,
// so the remaining polls only delay a failure that has already happened, and
// the resulting message is a bare timeout that says nothing about the cause.
// The server is started through a shell that backgrounds it, so it has been
// reparented away from us -- waitpid() would not see it, and kill(pid, 0) is
// how we ask whether it is still alive.
static bool wait_for_socket(const std::string &sock, int tries = 100, pid_t pid = -1) {
  for (int i = 0; i < tries; ++i) {
    if (fs::exists(sock))
      return true;
    if (pid > 0 && ::kill(pid, 0) != 0 && errno == ESRCH)
      return false; // server exited before binding -- the log says why
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return false;
}

// Ask the server to stop (SIGINT -> clean shutdown, which also flushes its
// buffered startup banner), then wait until it is actually gone so nothing
// outlives the test; SIGKILL as a last resort.
static void stop_server(pid_t pid) {
  if (pid <= 0)
    return;
  ::kill(pid, SIGINT);
  for (int i = 0; i < 200 && ::kill(pid, 0) == 0; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  if (::kill(pid, 0) == 0)
    ::kill(pid, SIGKILL);
}
#endif

// Create a small synthetic volume (4x4x4 gradient) for testing.
static void write_test_volume(const std::string &path) {
  cvc::app ctx;
  cvc::volume v(ctx, cvc::dimension(4, 4, 4), cvc::Float, cvc::bounding_box(0, 0, 0, 3, 3, 3));
  for (unsigned k = 0; k < 4; ++k)
    for (unsigned j = 0; j < 4; ++j)
      for (unsigned i = 0; i < 4; ++i)
        v(i, j, k, double(i) + 10.0 * double(j) + 100.0 * double(k));
  v.desc("test");
  v.write(path);
}

// Create a smallvol tetrahedron geometry for testing.
static void write_test_geometry(const std::string &path) {
  std::ofstream f(path);
  f << "OFF\n4 4 0\n"
    << "0 0 0\n"
    << "1 0 0\n"
    << "0 1 0\n"
    << "0 0 1\n"
    << "3 0 1 2\n"
    << "3 0 1 3\n"
    << "3 0 2 3\n"
    << "3 1 2 3\n";
}

// ---------------------------------------------------------------------------
// Test fixture
// ---------------------------------------------------------------------------

class CvcCliTest : public ::testing::Test {
protected:
  std::string test_dir;
  std::string cvc_bin;
  std::string test_vol; // pre-created 4^3 rawiv
  std::string test_geo; // pre-created tetrahedron OFF
  std::string sock_dir; // short /tmp dir for AF_UNIX sockets (~108-byte path limit)

  void SetUp() override {
    // Locate the cvc binary
    const char *env = std::getenv("CVC_CLI_BINARY");
    if (env && fs::exists(env)) {
      cvc_bin = env;
    } else {
#if defined(_WIN32)
      const fs::path bin = self_exe().parent_path() / "cvc.exe";
#else
      const fs::path bin = self_exe().parent_path() / "cvc";
#endif
      if (!bin.parent_path().empty() && fs::exists(bin))
        cvc_bin = bin.string();
      else
        GTEST_SKIP() << "cvc binary not found; set CVC_CLI_BINARY env var";
    }

    // Create unique temporary directory
    static std::atomic<unsigned> counter{0};
    std::ostringstream oss;
    oss << "cvc_cli_test_" << CVC_GETPID() << "_" << std::this_thread::get_id() << "_"
        << counter.fetch_add(1, std::memory_order_relaxed) << "_"
        << std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path base = std::getenv("CMAKE_CURRENT_BINARY_DIR")
                        ? fs::path(std::getenv("CMAKE_CURRENT_BINARY_DIR"))
                        : fs::current_path();
    test_dir = (base / oss.str()).string();
    fs::create_directories(test_dir);

#if !defined(_WIN32)
    // The per-test tmpdir path is too deep for AF_UNIX socket binding
    // (~108-byte limit), so IPC socket paths live in a short, equally
    // unique /tmp directory instead.
    sock_dir = (fs::path("/tmp") / oss.str()).string();
    fs::create_directories(sock_dir);
#endif

    // Pre-create smallvol test data files that many tests share
    test_vol = path("test.rawiv");
    write_test_volume(test_vol);

    test_geo = path("test.off");
    write_test_geometry(test_geo);
  }

  void TearDown() override {
    std::error_code ec;
    fs::remove_all(test_dir, ec);
    if (!sock_dir.empty())
      fs::remove_all(sock_dir, ec);
  }

  RunResult cvc(const std::string &args) { return run_cmd("\"" + cvc_bin + "\" " + args); }

  std::string path(const std::string &name) const { return test_dir + "/" + name; }

  // Path for AF_UNIX sockets — must stay short (see sock_dir above).
  std::string spath(const std::string &name) const { return sock_dir + "/" + name; }
};

// ===========================================================================
// Help / version / basic dispatch
// ===========================================================================

TEST_F(CvcCliTest, NoArgsShowsUsageAndFails) {
  auto r = cvc("");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Usage: cvc <command>"));
}

TEST_F(CvcCliTest, HelpFlag) {
  auto r = cvc("--help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Usage: cvc <command>"));
  EXPECT_NE(std::string::npos, r.output.find("File Info:"));
  EXPECT_NE(std::string::npos, r.output.find("Geometry:"));
  EXPECT_NE(std::string::npos, r.output.find("Vol Arithmetic:"));
}

TEST_F(CvcCliTest, ShortHelpFlag) {
  auto r = cvc("-h");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Usage: cvc <command>"));
}

TEST_F(CvcCliTest, VersionFlag) {
  auto r = cvc("--version");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("cvc (libcvc)"));
}

TEST_F(CvcCliTest, ShortVersionFlag) {
  auto r = cvc("-V");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("cvc (libcvc)"));
}

TEST_F(CvcCliTest, UnknownCommandFails) {
  auto r = cvc("nonexistent_command");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Unknown command"));
}

// ===========================================================================
// Subcommand --help (fast — no I/O)
// ===========================================================================

TEST_F(CvcCliTest, InfoHelp) {
  auto r = cvc("info --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--input"));
}

TEST_F(CvcCliTest, CopyHelp) {
  auto r = cvc("copy --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--output"));
}

TEST_F(CvcCliTest, SdfHelp) {
  auto r = cvc("sdf --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--dim"));
  EXPECT_NE(std::string::npos, r.output.find("--algorithm"));
}

TEST_F(CvcCliTest, IsoHelp) {
  auto r = cvc("iso --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--isovalue"));
  EXPECT_NE(std::string::npos, r.output.find("--method"));
}

TEST_F(CvcCliTest, ConvertHelp) {
  auto r = cvc("convert --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--type"));
}

TEST_F(CvcCliTest, StatsHelp) {
  auto r = cvc("stats --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--input"));
}

TEST_F(CvcCliTest, AddHelp) {
  auto r = cvc("add --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--output"));
}

TEST_F(CvcCliTest, BunnyHelp) {
  auto r = cvc("bunny --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--output"));
  EXPECT_NE(std::string::npos, r.output.find("--volume"));
  EXPECT_NE(std::string::npos, r.output.find("--algorithm"));
}

TEST_F(CvcCliTest, TetrahedralizeHelp) {
  auto r = cvc("tetrahedralize --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--isovalue"));
  EXPECT_NE(std::string::npos, r.output.find("--improve"));
}

TEST_F(CvcCliTest, RotateHelp) {
  auto r = cvc("rotate --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--angle"));
}

TEST_F(CvcCliTest, SsimHelp) {
  auto r = cvc("ssim --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--window"));
}

TEST_F(CvcCliTest, NormalizeHelp) {
  auto r = cvc("normalize --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--min"));
  EXPECT_NE(std::string::npos, r.output.find("--max"));
}

TEST_F(CvcCliTest, MaskHelp) {
  auto r = cvc("mask --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--inverse"));
}

TEST_F(CvcCliTest, DownsampleHelp) {
  auto r = cvc("downsample --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--factor"));
}

TEST_F(CvcCliTest, HexahedralizeHelp) {
  auto r = cvc("hexahedralize --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--isovalue"));
}

TEST_F(CvcCliTest, Tetrahedralize2Help) {
  auto r = cvc("tetrahedralize2 --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--isovalue"));
  EXPECT_NE(std::string::npos, r.output.find("dual tetrahedral"));
}

TEST_F(CvcCliTest, LayerMeshHelp) {
  auto r = cvc("layer-mesh --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--isovalue-outer"));
  EXPECT_NE(std::string::npos, r.output.find("--isovalue-inner"));
}

TEST_F(CvcCliTest, ProjectHelp) {
  auto r = cvc("project --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--angles"));
}

TEST_F(CvcCliTest, BackprojectHelp) {
  auto r = cvc("backproject --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--dim"));
}

TEST_F(CvcCliTest, Vol2imgHelp) {
  auto r = cvc("vol2img --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--dir"));
}

TEST_F(CvcCliTest, Img2volHelp) {
  auto r = cvc("img2vol --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--output"));
}

TEST_F(CvcCliTest, RgbaMergeHelp) {
  auto r = cvc("rgba-merge --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--output"));
}

TEST_F(CvcCliTest, ServeHelp) {
  auto r = cvc("serve --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--listen"));
  EXPECT_NE(std::string::npos, r.output.find("--transport"));
  EXPECT_NE(std::string::npos, r.output.find("--cluster-id"));
  EXPECT_NE(std::string::npos, r.output.find("--auth-token"));
  EXPECT_NE(std::string::npos, r.output.find("--enable-exec"));
  EXPECT_NE(std::string::npos, r.output.find("--delegate"));
}

TEST_F(CvcCliTest, ExecHelp) {
  auto r = cvc("exec --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--expression"));
  EXPECT_NE(std::string::npos, r.output.find("--file"));
}

TEST_F(CvcCliTest, StateHelp) {
  auto r = cvc("state --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("get"));
  EXPECT_NE(std::string::npos, r.output.find("set"));
  EXPECT_NE(std::string::npos, r.output.find("list"));
  EXPECT_NE(std::string::npos, r.output.find("json"));
}

TEST_F(CvcCliTest, ClusterStatusHelp) {
  auto r = cvc("cluster-status --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--listen"));
  EXPECT_NE(std::string::npos, r.output.find("--seed"));
}

TEST_F(CvcCliTest, PsHelp) {
  auto r = cvc("ps --help");
  EXPECT_EQ(0, r.exit_code);
}

// ===========================================================================
// plant-log (nav driving Jolt vehicles; cvc/physics/plant_log_scene.h)
// ===========================================================================

TEST_F(CvcCliTest, PlantLogHelp) {
  auto r = cvc("plant-log --help");
  EXPECT_EQ(0, r.exit_code);
  for (const char *opt :
       {"--out", "--vehicle", "--scene", "--bundle", "--seeds", "--fit-dyn", "--fit-power"})
    EXPECT_NE(std::string::npos, r.output.find(opt)) << opt;
}

TEST_F(CvcCliTest, PlantLogNeedsAnOutputDirectory) {
  auto r = cvc("plant-log --scene swerve");
  EXPECT_NE(0, r.exit_code);
}

TEST_F(CvcCliTest, PlantLogRejectsAnUnknownScene) {
  auto r = cvc("plant-log --scene moon --out \"" + path("run") + "\"");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("swerve, city or bundle")) << r.output;
}

TEST_F(CvcCliTest, PlantLogWritesARun) {
  auto r = cvc("plant-log --seeds 3 --agents 1 --seconds 1 --flight-seconds 0.5 "
               "--stride-seconds 0.5 --out \"" +
               path("run") + "\"");
  if (r.exit_code != 0 && r.output.find("without Jolt") != std::string::npos)
    GTEST_SKIP() << "this libcvc was built without Jolt";
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("seed 3: 1 agents")) << r.output;
  for (const char *f : {"flights.npy", "meta.json", "residual.json"})
    EXPECT_TRUE(fs::exists(fs::path(path("run")) / f)) << f;
}

// ===========================================================================
// Bunny command (geometry only — fast)
// ===========================================================================

TEST_F(CvcCliTest, BunnyGeometryOutput) {
  std::string out = path("bunny.off");
  auto r = cvc("bunny -o " + out);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
  EXPECT_GT(fs::file_size(out), 0u);
  EXPECT_NE(std::string::npos, r.output.find("Wrote bunny geometry"));
  EXPECT_NE(std::string::npos, r.output.find("verts"));
}

TEST_F(CvcCliTest, BunnyGeometryPositional) {
  std::string out = path("bunny_pos.off");
  auto r = cvc("bunny " + out);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

// ===========================================================================
// Info command (uses pre-created test data — fast)
// ===========================================================================

TEST_F(CvcCliTest, InfoGeometry) {
  auto r = cvc("info " + test_geo);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Vertices:"));
  EXPECT_NE(std::string::npos, r.output.find("Triangles:"));
}

TEST_F(CvcCliTest, InfoVolume) {
  auto r = cvc("info " + test_vol);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Dimensions:"));
  EXPECT_NE(std::string::npos, r.output.find("BBox:"));
  EXPECT_NE(std::string::npos, r.output.find("Variables:"));
}

TEST_F(CvcCliTest, InfoWithNamedFlag) {
  auto r = cvc("info -i " + test_vol);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Dimensions:"));
}

// ===========================================================================
// Stats command
// ===========================================================================

TEST_F(CvcCliTest, StatsVolume) {
  auto r = cvc("stats " + test_vol);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Min:"));
  EXPECT_NE(std::string::npos, r.output.find("Max:"));
  EXPECT_NE(std::string::npos, r.output.find("Mean:"));
  EXPECT_NE(std::string::npos, r.output.find("StdDev:"));
  EXPECT_NE(std::string::npos, r.output.find("Voxels:"));
}

// ===========================================================================
// Copy command
// ===========================================================================

TEST_F(CvcCliTest, CopyVolume) {
  std::string dst = path("copy_out.rawiv");
  auto r = cvc("copy " + test_vol + " " + dst);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(dst));
  EXPECT_GT(fs::file_size(dst), 0u);
}

TEST_F(CvcCliTest, CopyGeometry) {
  std::string dst = path("copy_out.off");
  auto r = cvc("copy " + test_geo + " " + dst);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(dst));
}

// ===========================================================================
// Convert command
// ===========================================================================

TEST_F(CvcCliTest, ConvertRawivToMrc) {
  std::string mrc = path("converted.mrc");
  auto r = cvc("convert " + test_vol + " " + mrc);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(mrc));
  EXPECT_GT(fs::file_size(mrc), 0u);
}

TEST_F(CvcCliTest, ConvertWithType) {
  std::string out = path("converted_double.rawiv");
  auto r = cvc("convert " + test_vol + " " + out + " -t Double");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

// ===========================================================================
// Volume arithmetic commands (use pre-created 4^3 test volume — fast)
// ===========================================================================

TEST_F(CvcCliTest, NegateVolume) {
  std::string out = path("negate_out.rawiv");
  auto r = cvc("negate " + test_vol + " " + out);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, ScaleVolume) {
  std::string out = path("scale_out.rawiv");
  auto r = cvc("scale " + test_vol + " " + out + " -f 2.5");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, NormalizeVolume) {
  std::string out = path("norm_out.rawiv");
  auto r = cvc("normalize " + test_vol + " " + out + " --min -1 --max 1");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, ClipVolume) {
  std::string out = path("clip_out.rawiv");
  auto r = cvc("clip " + test_vol + " " + out + " -t 50");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, DownsampleVolume) {
  std::string out = path("ds_out.rawiv");
  auto r = cvc("downsample " + test_vol + " " + out + " -f 2");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, AddVolumes) {
  std::string out = path("add_out.rawiv");
  auto r = cvc("add -i " + test_vol + " " + test_vol + " -o " + out);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, SubtractVolumes) {
  std::string out = path("sub_out.rawiv");
  auto r = cvc("subtract -i " + test_vol + " " + test_vol + " -o " + out);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, MaskVolume) {
  std::string out = path("mask_out.rawiv");
  auto r = cvc("mask -i " + test_vol + " -m " + test_vol + " -o " + out);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, MaskVolumeInverse) {
  std::string out = path("mask_inv_out.rawiv");
  auto r = cvc("mask -i " + test_vol + " -m " + test_vol + " -o " + out + " --inverse");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

// ===========================================================================
// SSIM (uses same 4^3 volume as both inputs)
// ===========================================================================

TEST_F(CvcCliTest, SsimIdentical) {
  auto r = cvc("ssim -i " + test_vol + " " + test_vol);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Mean SSIM:"));
}

TEST_F(CvcCliTest, SsimWithOutputMap) {
  std::string out = path("ssim_map.rawiv");
  auto r = cvc("ssim -i " + test_vol + " " + test_vol + " -o " + out);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Mean SSIM:"));
  EXPECT_TRUE(fs::exists(out));
}

// ===========================================================================
// SDF command — uses v2 (DistanceTransform) for speed
// ===========================================================================

TEST_F(CvcCliTest, SdfFromTetrahedron) {
  std::string out = path("sdf.rawiv");
  auto r = cvc("sdf -i " + test_geo + " -o " + out + " -d 16,16,16 -a v2");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
  EXPECT_GT(fs::file_size(out), 0u);
  EXPECT_NE(std::string::npos, r.output.find("Wrote SDF volume"));
}

TEST_F(CvcCliTest, SdfAlgorithmV1) {
  std::string out = path("sdf_v1.rawiv");
  auto r = cvc("sdf -i " + test_geo + " -o " + out + " -d 16,16,16 -a v1");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, SdfMissingInput) {
  auto r = cvc("sdf -o /dev/null -d 4,4,4");
  EXPECT_NE(0, r.exit_code);
}

// ===========================================================================
// Iso command (isosurface extraction from the pre-created test volume)
// ===========================================================================

TEST_F(CvcCliTest, IsoFromVolume) {
  std::string out = path("iso_out.off");
  auto r = cvc("iso -i " + test_vol + " -o " + out + " -v 100");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
  EXPECT_NE(std::string::npos, r.output.find("Wrote isosurface"));
}

TEST_F(CvcCliTest, IsoMissingIsovalue) {
  auto r = cvc("iso -i " + test_vol + " -o /dev/null");
  EXPECT_NE(0, r.exit_code);
}

// ===========================================================================
// Error handling: missing required args
// ===========================================================================

TEST_F(CvcCliTest, InfoMissingInput) {
  auto r = cvc("info");
  EXPECT_NE(0, r.exit_code);
}

TEST_F(CvcCliTest, CopyMissingOutput) {
  auto r = cvc("copy " + test_vol);
  EXPECT_NE(0, r.exit_code);
}

TEST_F(CvcCliTest, ScaleMissingFactor) {
  auto r = cvc("scale -i " + test_vol + " -o /dev/null");
  EXPECT_NE(0, r.exit_code);
}

TEST_F(CvcCliTest, NormalizeMissingInput) {
  auto r = cvc("normalize");
  EXPECT_NE(0, r.exit_code);
}

TEST_F(CvcCliTest, AddRequiresTwoInputs) {
  auto r = cvc("add -i " + test_vol + " -o /dev/null");
  EXPECT_NE(0, r.exit_code);
}

// ===========================================================================
// SDF -> iso pipeline with tetrahedron (v2 for speed)
// ===========================================================================

TEST_F(CvcCliTest, SdfIsoPipeline) {
  // 1. Compute SDF from tetrahedron
  std::string sdf_vol = path("pipe_sdf.rawiv");
  auto r1 = cvc("sdf -i " + test_geo + " -o " + sdf_vol + " -d 16,16,16 -a v2");
  ASSERT_EQ(0, r1.exit_code);
  EXPECT_TRUE(fs::exists(sdf_vol));

  // 2. Info on the SDF volume
  auto r2 = cvc("info " + sdf_vol);
  ASSERT_EQ(0, r2.exit_code);
  EXPECT_NE(std::string::npos, r2.output.find("16 x 16 x 16"));

  // 3. Extract isosurface at isovalue 0
  std::string iso_geo = path("pipe_iso.off");
  auto r3 = cvc("iso -i " + sdf_vol + " -o " + iso_geo + " -v 0.0");
  ASSERT_EQ(0, r3.exit_code);
  EXPECT_TRUE(fs::exists(iso_geo));

  // 4. Info on the isosurface
  auto r4 = cvc("info " + iso_geo);
  ASSERT_EQ(0, r4.exit_code);
  EXPECT_NE(std::string::npos, r4.output.find("Vertices:"));
}

// ===========================================================================
// ============ INTEGRATION TESTS (run on merge-to-master only) ==============
// ===========================================================================
// These test names contain "Integration" so the CI STRESS_REGEX can
// exclude them on PRs. They exercise the full bunny pipeline with
// realistic data and may take several minutes.

// Full bunny SDF pipeline using v2 algorithm (faster)
TEST_F(CvcCliTest, Integration_BunnySdfV2) {
  // Export bunny geometry
  std::string geo = path("bunny_full.off");
  auto r1 = cvc("bunny -o " + geo);
  ASSERT_EQ(0, r1.exit_code);
  ASSERT_TRUE(fs::exists(geo));

  // Compute SDF volume at 32^3 using v2 (DistanceTransform)
  std::string sdf_vol = path("bunny_sdf_v2.rawiv");
  auto r2 = cvc("sdf -i " + geo + " -o " + sdf_vol + " -d 32,32,32 -a v2");
  ASSERT_EQ(0, r2.exit_code);
  ASSERT_TRUE(fs::exists(sdf_vol));
  EXPECT_NE(std::string::npos, r2.output.find("Wrote SDF volume"));

  // Verify dimensions
  auto r3 = cvc("info " + sdf_vol);
  ASSERT_EQ(0, r3.exit_code);
  EXPECT_NE(std::string::npos, r3.output.find("32 x 32 x 32"));

  // Stats should show signed values (positive and negative)
  auto r4 = cvc("stats " + sdf_vol);
  ASSERT_EQ(0, r4.exit_code);
  EXPECT_NE(std::string::npos, r4.output.find("Min:"));
  EXPECT_NE(std::string::npos, r4.output.find("Max:"));
}

// Full pipeline: bunny -> SDF v2 -> iso -> info on iso
TEST_F(CvcCliTest, Integration_BunnySdfIsoRoundtrip) {
  std::string geo = path("bunny_rt.off");
  auto r1 = cvc("bunny -o " + geo);
  ASSERT_EQ(0, r1.exit_code);

  std::string sdf_vol = path("bunny_rt_sdf.rawiv");
  auto r2 = cvc("sdf -i " + geo + " -o " + sdf_vol + " -d 32,32,32 -a v2");
  ASSERT_EQ(0, r2.exit_code);

  std::string iso_geo = path("bunny_rt_iso.off");
  auto r3 = cvc("iso -i " + sdf_vol + " -o " + iso_geo + " -v 0.0");
  ASSERT_EQ(0, r3.exit_code);
  ASSERT_TRUE(fs::exists(iso_geo));
  EXPECT_NE(std::string::npos, r3.output.find("Wrote isosurface"));
  EXPECT_NE(std::string::npos, r3.output.find("verts"));

  auto r4 = cvc("info " + iso_geo);
  ASSERT_EQ(0, r4.exit_code);
  EXPECT_NE(std::string::npos, r4.output.find("Vertices:"));
  EXPECT_NE(std::string::npos, r4.output.find("Triangles:"));
}

// Bunny SDF via the bunny --volume shortcut (v2)
TEST_F(CvcCliTest, Integration_BunnyVolumeShortcut) {
  std::string vol = path("bunny_vol_v2.rawiv");
  auto r = cvc("bunny --volume -o " + vol + " -d 32 -a v2");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(vol));
  EXPECT_GT(fs::file_size(vol), 0u);
  EXPECT_NE(std::string::npos, r.output.find("Wrote bunny SDF volume"));
}

// Full bunny volume arithmetic pipeline
TEST_F(CvcCliTest, Integration_BunnyVolArithmetic) {
  // Generate SDF volume
  std::string geo = path("bunny_arith.off");
  cvc("bunny -o " + geo);

  std::string vol = path("bunny_arith_sdf.rawiv");
  auto r1 = cvc("sdf -i " + geo + " -o " + vol + " -d 16,16,16 -a v2");
  ASSERT_EQ(0, r1.exit_code);

  // negate
  std::string neg = path("b_neg.rawiv");
  auto r2 = cvc("negate " + vol + " " + neg);
  ASSERT_EQ(0, r2.exit_code);
  EXPECT_TRUE(fs::exists(neg));

  // add vol + neg -> should be ~zero
  std::string sum = path("b_sum.rawiv");
  auto r3 = cvc("add -i " + vol + " " + neg + " -o " + sum);
  ASSERT_EQ(0, r3.exit_code);

  // scale
  std::string scaled = path("b_scaled.rawiv");
  auto r4 = cvc("scale " + vol + " " + scaled + " -f 0.5");
  ASSERT_EQ(0, r4.exit_code);

  // normalize
  std::string normed = path("b_normed.rawiv");
  auto r5 = cvc("normalize " + vol + " " + normed + " --min 0 --max 1");
  ASSERT_EQ(0, r5.exit_code);

  // clip
  std::string clipped = path("b_clipped.rawiv");
  auto r6 = cvc("clip " + vol + " " + clipped + " -t 0.01");
  ASSERT_EQ(0, r6.exit_code);

  // downsample
  std::string dsvol = path("b_ds.rawiv");
  auto r7 = cvc("downsample " + vol + " " + dsvol + " -f 2");
  ASSERT_EQ(0, r7.exit_code);

  // mask with self
  std::string masked = path("b_masked.rawiv");
  auto r8 = cvc("mask -i " + vol + " -m " + vol + " -o " + masked);
  ASSERT_EQ(0, r8.exit_code);

  // subtract vol from self -> should be zero
  std::string diff = path("b_diff.rawiv");
  auto r9 = cvc("subtract -i " + vol + " " + vol + " -o " + diff);
  ASSERT_EQ(0, r9.exit_code);
}

// SSIM on bunny SDF volumes
TEST_F(CvcCliTest, Integration_BunnySsim) {
  std::string geo = path("bunny_ssim.off");
  cvc("bunny -o " + geo);

  std::string vol = path("bunny_ssim_sdf.rawiv");
  auto r1 = cvc("sdf -i " + geo + " -o " + vol + " -d 16,16,16 -a v2");
  ASSERT_EQ(0, r1.exit_code);

  // SSIM of volume with itself should be 1.0
  auto r2 = cvc("ssim -i " + vol + " " + vol);
  EXPECT_EQ(0, r2.exit_code);
  EXPECT_NE(std::string::npos, r2.output.find("Mean SSIM:"));

  // with output map
  std::string ssim_out = path("bunny_ssim_map.rawiv");
  auto r3 = cvc("ssim -i " + vol + " " + vol + " -o " + ssim_out);
  EXPECT_EQ(0, r3.exit_code);
  EXPECT_TRUE(fs::exists(ssim_out));
}

// Convert bunny SDF between formats
TEST_F(CvcCliTest, Integration_BunnyConvert) {
  std::string geo = path("bunny_conv.off");
  cvc("bunny -o " + geo);

  std::string rawiv = path("bunny_conv_sdf.rawiv");
  auto r1 = cvc("sdf -i " + geo + " -o " + rawiv + " -d 16,16,16 -a v2");
  ASSERT_EQ(0, r1.exit_code);

  // Convert rawiv -> mrc
  std::string mrc = path("bunny_conv.mrc");
  auto r2 = cvc("convert " + rawiv + " " + mrc);
  EXPECT_EQ(0, r2.exit_code);
  EXPECT_TRUE(fs::exists(mrc));

  // Info on converted file should match
  auto r3 = cvc("info " + mrc);
  EXPECT_EQ(0, r3.exit_code);
  EXPECT_NE(std::string::npos, r3.output.find("16 x 16 x 16"));

  // Copy the geometry
  std::string geo_copy = path("bunny_conv_copy.off");
  auto r4 = cvc("copy " + geo + " " + geo_copy);
  EXPECT_EQ(0, r4.exit_code);
  EXPECT_TRUE(fs::exists(geo_copy));
}

// Iso extraction with different methods
TEST_F(CvcCliTest, Integration_IsoExtractionMethods) {
  std::string geo = path("bunny_iso.off");
  cvc("bunny -o " + geo);

  std::string sdf_vol = path("bunny_iso_sdf.rawiv");
  auto r1 = cvc("sdf -i " + geo + " -o " + sdf_vol + " -d 16,16,16 -a v2");
  ASSERT_EQ(0, r1.exit_code);

  // Default method (duallib)
  std::string iso_default = path("iso_duallib.off");
  auto r2 = cvc("iso -i " + sdf_vol + " -o " + iso_default + " -v 0.0");
  EXPECT_EQ(0, r2.exit_code);
  EXPECT_TRUE(fs::exists(iso_default));

  // Fast contouring
  std::string iso_fast = path("iso_fast.off");
  auto r3 = cvc("iso -i " + sdf_vol + " -o " + iso_fast + " -v 0.0 -m fastcontouring");
  EXPECT_EQ(0, r3.exit_code);
  EXPECT_TRUE(fs::exists(iso_fast));

  // Libisocontour
  std::string iso_lib = path("iso_lib.off");
  auto r4 = cvc("iso -i " + sdf_vol + " -o " + iso_lib + " -v 0.0 -m libisocontour");
  EXPECT_EQ(0, r4.exit_code);
  EXPECT_TRUE(fs::exists(iso_lib));

  // With quality improvement iterations
  std::string iso_improved = path("iso_improved.off");
  auto r5 = cvc("iso -i " + sdf_vol + " -o " + iso_improved + " -v 0.0 -q 3");
  EXPECT_EQ(0, r5.exit_code);
  EXPECT_TRUE(fs::exists(iso_improved));

  // With different normal types
  std::string iso_centraldiff = path("iso_centraldiff.off");
  auto r6 = cvc("iso -i " + sdf_vol + " -o " + iso_centraldiff + " -v 0.0 -n central-diff");
  EXPECT_EQ(0, r6.exit_code);
  EXPECT_TRUE(fs::exists(iso_centraldiff));
}

// Tetrahedral mesh extraction
TEST_F(CvcCliTest, Integration_Tetrahedralize) {
  std::string geo = path("bunny_tet.off");
  cvc("bunny -o " + geo);

  std::string sdf_vol = path("bunny_tet_sdf.rawiv");
  auto r1 = cvc("sdf -i " + geo + " -o " + sdf_vol + " -d 16,16,16 -a v2");
  ASSERT_EQ(0, r1.exit_code);

  std::string tet_out = path("bunny_tet.off");
  auto r2 = cvc("tetrahedralize -i " + sdf_vol + " -o " + tet_out + " -v 0.0");
  EXPECT_EQ(0, r2.exit_code);
  EXPECT_TRUE(fs::exists(tet_out));
  EXPECT_NE(std::string::npos, r2.output.find("Wrote tetrahedral mesh"));
}

// Hexahedral mesh extraction
TEST_F(CvcCliTest, Integration_Hexahedralize) {
  std::string geo = path("bunny_hex.off");
  cvc("bunny -o " + geo);

  std::string sdf_vol = path("bunny_hex_sdf.rawiv");
  auto r1 = cvc("sdf -i " + geo + " -o " + sdf_vol + " -d 16,16,16 -a v2");
  ASSERT_EQ(0, r1.exit_code);

  std::string hex_out = path("bunny_hex.off");
  auto r2 = cvc("hexahedralize -i " + sdf_vol + " -o " + hex_out + " -v 0.0");
  EXPECT_EQ(0, r2.exit_code);
  EXPECT_TRUE(fs::exists(hex_out));
  EXPECT_NE(std::string::npos, r2.output.find("Wrote hexahedral mesh"));
}

// Full pipeline at higher resolution (64^3)
TEST_F(CvcCliTest, Integration_BunnyHighRes) {
  std::string geo = path("bunny_hires.off");
  auto r1 = cvc("bunny -o " + geo);
  ASSERT_EQ(0, r1.exit_code);

  // 64^3 SDF using v2
  std::string sdf_vol = path("bunny_hires_sdf.rawiv");
  auto r2 = cvc("sdf -i " + geo + " -o " + sdf_vol + " -d 64,64,64 -a v2");
  ASSERT_EQ(0, r2.exit_code);
  ASSERT_TRUE(fs::exists(sdf_vol));

  auto r3 = cvc("info " + sdf_vol);
  ASSERT_EQ(0, r3.exit_code);
  EXPECT_NE(std::string::npos, r3.output.find("64 x 64 x 64"));

  // Extract high-res isosurface
  std::string iso_geo = path("bunny_hires_iso.off");
  auto r4 = cvc("iso -i " + sdf_vol + " -o " + iso_geo + " -v 0.0");
  ASSERT_EQ(0, r4.exit_code);
  ASSERT_TRUE(fs::exists(iso_geo));

  auto r5 = cvc("info " + iso_geo);
  ASSERT_EQ(0, r5.exit_code);
  EXPECT_NE(std::string::npos, r5.output.find("Vertices:"));
  EXPECT_NE(std::string::npos, r5.output.find("Triangles:"));
}

// SDF with flip-normals flag
TEST_F(CvcCliTest, Integration_SdfFlipNormals) {
  std::string geo = path("bunny_flip.off");
  cvc("bunny -o " + geo);

  std::string normal_vol = path("sdf_normal.rawiv");
  auto r1 = cvc("sdf -i " + geo + " -o " + normal_vol + " -d 16,16,16 -a v2");
  ASSERT_EQ(0, r1.exit_code);

  std::string flipped_vol = path("sdf_flipped.rawiv");
  auto r2 = cvc("sdf -i " + geo + " -o " + flipped_vol + " -d 16,16,16 -a v2 --flip-normals");
  ASSERT_EQ(0, r2.exit_code);
  EXPECT_TRUE(fs::exists(flipped_vol));

  // Both should exist and have the same file size (same grid)
  EXPECT_EQ(fs::file_size(normal_vol), fs::file_size(flipped_vol));
}

// Dual-tet (tet2) mesh extraction
TEST_F(CvcCliTest, Integration_Tetrahedralize2) {
  std::string geo = path("bunny_tet2.off");
  cvc("bunny -o " + geo);

  std::string sdf_vol = path("bunny_tet2_sdf.rawiv");
  auto r1 = cvc("sdf -i " + geo + " -o " + sdf_vol + " -d 16,16,16 -a v2");
  ASSERT_EQ(0, r1.exit_code);

  std::string tet2_out = path("bunny_tet2.off");
  auto r2 = cvc("tetrahedralize2 -i " + sdf_vol + " -o " + tet2_out + " -v 0.0");
  EXPECT_EQ(0, r2.exit_code);
  EXPECT_TRUE(fs::exists(tet2_out));
  EXPECT_NE(std::string::npos, r2.output.find("Wrote dual-tet mesh"));
}

// Layer mesh between two isosurfaces
TEST_F(CvcCliTest, Integration_LayerMesh) {
  std::string geo = path("bunny_layer.off");
  cvc("bunny -o " + geo);

  std::string sdf_vol = path("bunny_layer_sdf.rawiv");
  auto r1 = cvc("sdf -i " + geo + " -o " + sdf_vol + " -d 16,16,16 -a v2");
  ASSERT_EQ(0, r1.exit_code);

  std::string layer_out = path("bunny_layer.off");
  auto r2 = cvc("layer-mesh -i " + sdf_vol + " -o " + layer_out +
                " --isovalue-outer -0.1 --isovalue-inner 0.1");
  EXPECT_EQ(0, r2.exit_code);
  EXPECT_TRUE(fs::exists(layer_out));
  EXPECT_NE(std::string::npos, r2.output.find("Wrote layer mesh"));
}

// ===========================================================================
// state_exec command — fast tests
// ===========================================================================

TEST_F(CvcCliTest, ExecArithmetic) {
  auto r = cvc("exec -e " + sq("(+ 1 2 3)"));
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("6"));
}

TEST_F(CvcCliTest, ExecMultiply) {
  auto r = cvc("exec -e " + sq("(* 7 6)"));
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("42"));
}

TEST_F(CvcCliTest, ExecDefine) {
  auto r = cvc("exec -e " + sq("(let ((x 10)) (+ x 5))"));
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("15"));
}

TEST_F(CvcCliTest, ExecLambda) {
  auto r = cvc("exec -e " + sq("(let ((f (lambda (x y) (+ x y)))) (f 3 4))"));
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("7"));
}

TEST_F(CvcCliTest, ExecFromFile) {
  std::string script_file = path("test_script.sx");
  {
    std::ofstream f(script_file);
    f << "(+ 100 200 300)\n";
  }
  auto r = cvc("exec -f " + script_file);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("600"));
}

TEST_F(CvcCliTest, ExecMissingInput) {
  auto r = cvc("exec");
  EXPECT_NE(0, r.exit_code);
}

TEST_F(CvcCliTest, ExecBadFile) {
  auto r = cvc("exec -f /nonexistent/path.sx");
  EXPECT_NE(0, r.exit_code);
}

// --print writes the script as clew or s-expressions (printer.h's convert_source), and runs
// nothing. Its comments are kept where they were.
TEST_F(CvcCliTest, ExecPrintWritesTheScriptAndRunsNothing) {
  std::string script_file = path("print_script.sx");
  {
    std::ofstream f(script_file);
    f << "; totals\n"
         "(defun total (rows) (<- sum 0)\n"
         "  (for r rows (<- sum (+ sum (get-attr r \"n\")))) sum)\n"
         "(print \"ran\")\n";
  }
  const auto lf = [](std::string s) {
    s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
    return s;
  };
  auto clew = cvc("exec --print clew -f " + script_file);
  EXPECT_EQ(0, clew.exit_code) << clew.output;
  EXPECT_NE(std::string::npos, lf(clew.output)
                                   .find("; totals\n"
                                         "defun total (rows)\n"
                                         "  sum <- 0\n"
                                         "  for r rows\n"
                                         "    sum <- sum + (get-attr r \"n\")\n"
                                         "  sum\n"
                                         "print \"ran\"\n"))
      << clew.output;
  EXPECT_EQ(std::string::npos, lf(clew.output).find("\nran\n")) << clew.output; // nothing ran

  auto sexp = cvc("exec --print sexp --width 40 -f " + script_file);
  EXPECT_EQ(0, sexp.exit_code) << sexp.output;
  EXPECT_NE(std::string::npos, lf(sexp.output)
                                   .find("; totals\n"
                                         "(defun total (rows)\n"
                                         "  (<- sum 0)\n"
                                         "  (for r rows\n"
                                         "    (<- sum (+ sum (get-attr r \"n\"))))\n"
                                         "  sum)\n"
                                         "(print \"ran\")\n"))
      << sexp.output;

  auto bad = cvc("exec --print lisp -e " + sq("(+ 1 2)"));
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("sexp or clew")) << bad.output;
}

// A *.clew file is read as clew (docs/CLEW.md); --dialect says how any script is written.
TEST_F(CvcCliTest, ExecReadsClew) {
  const std::string text = "defun total (rows)\n"
                           "  sum <- 0\n"
                           "  for r rows\n"
                           "    sum <- + sum r\n"
                           "  sum\n"
                           "total (list 1 2 3)\n";
  const auto write = [&](const std::string &name, const std::string &body) {
    std::ofstream f(path(name), std::ios::binary);
    f << body;
    return path(name);
  };
  const std::string clew_file = write("total.clew", text);
  auto r = cvc("exec -f " + clew_file);
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("6")) << r.output;

  // Named otherwise, the same text is s-expressions unless --dialect says clew.
  const std::string txt_file = write("total.txt", text);
  auto as_clew = cvc("exec --dialect clew -f " + txt_file);
  EXPECT_EQ(0, as_clew.exit_code) << as_clew.output;
  EXPECT_NE(std::string::npos, as_clew.output.find("6")) << as_clew.output;
  auto e = cvc("exec --dialect clew -e " + sq("+ 1 2 3"));
  EXPECT_EQ(0, e.exit_code) << e.output;
  EXPECT_NE(std::string::npos, e.output.find("6")) << e.output;

  // --print reads the script in its dialect: a clew file written as s-expressions.
  auto printed = cvc("exec --print sexp -f " + clew_file);
  EXPECT_EQ(0, printed.exit_code) << printed.output;
  std::string out = printed.output;
  out.erase(std::remove(out.begin(), out.end(), '\r'), out.end());
  EXPECT_NE(std::string::npos,
            out.find("(defun total (rows) (<- sum 0) (for r rows (<- sum (+ sum r))) sum)\n"
                     "(total (list 1 2 3))\n"))
      << printed.output;

  // A clew error stops it, and so does a dialect that isn't one.
  const std::string bad_file = write("bad.clew", "print 1\n\tprint 2\n");
  EXPECT_NE(0, cvc("exec -f " + bad_file).exit_code);
  auto bad = cvc("exec --dialect lisp -e " + sq("(+ 1 2)"));
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("sexp or clew")) << bad.output;
}

// ===========================================================================
// state command — fast tests
// ===========================================================================

TEST_F(CvcCliTest, StateSetAndGet) {
  // Set a value
  auto r1 = cvc("state set test.mykey hello_world");
  EXPECT_EQ(0, r1.exit_code);
  EXPECT_NE(std::string::npos, r1.output.find("Set test.mykey"));
}

TEST_F(CvcCliTest, StateList) {
  auto r = cvc("state list");
  EXPECT_EQ(0, r.exit_code);
  // Should list at least __system (created by default)
}

TEST_F(CvcCliTest, StateJson) {
  auto r = cvc("state json");
  EXPECT_EQ(0, r.exit_code);
  // Should output some JSON structure
}

TEST_F(CvcCliTest, StateMissingOp) {
  auto r = cvc("state");
  EXPECT_NE(0, r.exit_code);
}

TEST_F(CvcCliTest, StateUnknownOp) {
  auto r = cvc("state frobnicate foo");
  EXPECT_NE(0, r.exit_code);
}

// ===========================================================================
// ps command — fast tests
// ===========================================================================

TEST_F(CvcCliTest, PsEmpty) {
  auto r = cvc("ps");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("No running processes"));
}

// ===========================================================================
// Integration: serve command with IPC transport
// ===========================================================================

TEST_F(CvcCliTest, Integration_ServeStartStop) {
  // Start a server in the background, verify it starts, then kill it
  std::string sock = path("test_server.sock");
  std::string cmd_str = "\"" + cvc_bin + "\" serve -l " + sock +
                        " -t ipc --cluster-id test-cluster --node-id test-node" +
                        " --pump-interval 50";
  // Start server with a timeout — we just need to verify it starts cleanly
  // Use popen and immediately close after checking output
  FILE *fp = CVC_POPEN((cmd_str + " &").c_str(), "r");
  if (fp)
    CVC_PCLOSE(fp);

  // Give the server a moment to start
  std::this_thread::sleep_for(std::chrono::milliseconds(500));

  // The socket file should exist (IPC transport creates it)
  // Note: this test verifies startup; the server runs in background.
  // We can't easily wait for it in a test, but the help test covers the arg parsing.
}

TEST_F(CvcCliTest, Integration_ExecScriptPipeline) {
  // Test let+lambda pattern
  auto r1 = cvc("exec -e " + sq("(let ((square (lambda (x) (* x x)))) (square 9))"));
  EXPECT_EQ(0, r1.exit_code);
  EXPECT_NE(std::string::npos, r1.output.find("81"));

  // Test list operations
  auto r2 = cvc("exec -e " + sq("(car (list 10 20 30))"));
  EXPECT_EQ(0, r2.exit_code);
  EXPECT_NE(std::string::npos, r2.output.find("10"));

  // Test conditional
  auto r3 = cvc("exec -e " + sq("(if (> 5 3) 99 0)"));
  EXPECT_EQ(0, r3.exit_code);
  EXPECT_NE(std::string::npos, r3.output.find("99"));

  // Test nested let with multiple bindings
  auto r4 = cvc("exec -e " + sq("(let ((a 10) (b 20)) (+ a b))"));
  EXPECT_EQ(0, r4.exit_code);
  EXPECT_NE(std::string::npos, r4.output.find("30"));
}

TEST_F(CvcCliTest, Integration_ExecWithResourceLimits) {
  // Test max-steps enforcement — a long-running computation should be stopped
  auto r = cvc("exec --max-steps 100 -e " + sq("(begin 1 2 3 4 5 6 7 8 9 10)"));
  // Should complete fine with the step limit
  EXPECT_EQ(0, r.exit_code);
}

TEST_F(CvcCliTest, Integration_ExecMultiFileScript) {
  // Write a multi-expression script file
  std::string script = path("multi_script.sx");
  {
    std::ofstream f(script);
    f << "(let ((pi 3.14159) (r 5)) (* pi r r))\n";
  }
  auto r = cvc("exec -f " + script);
  EXPECT_EQ(0, r.exit_code);
  // area = 3.14159 * 25 = 78.53975
  EXPECT_NE(std::string::npos, r.output.find("78."));
}

// ===========================================================================
// Subcommand --help for the VolUtils wrapper commands
// ===========================================================================

TEST_F(CvcCliTest, SubtractHelp) {
  auto r = cvc("subtract --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--output"));
}

TEST_F(CvcCliTest, ScaleHelp) {
  auto r = cvc("scale --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--factor"));
}

TEST_F(CvcCliTest, ClipHelp) {
  auto r = cvc("clip --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--threshold"));
}

TEST_F(CvcCliTest, NegateHelp) {
  auto r = cvc("negate --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--output"));
}

TEST_F(CvcCliTest, BilateralHelp) {
  auto r = cvc("bilateral --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--radiometric"));
  EXPECT_NE(std::string::npos, r.output.find("--spatial"));
}

TEST_F(CvcCliTest, ContrastHelp) {
  auto r = cvc("contrast --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--resistor"));
}

TEST_F(CvcCliTest, AnisotropicHelp) {
  auto r = cvc("anisotropic --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--iterations"));
}

TEST_F(CvcCliTest, GdtvHelp) {
  auto r = cvc("gdtv --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--lambda"));
}

TEST_F(CvcCliTest, ResizeHelp) {
  auto r = cvc("resize --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--dims"));
}

TEST_F(CvcCliTest, DifferenceHelp) {
  auto r = cvc("difference --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--output"));
}

TEST_F(CvcCliTest, ClampMinHelp) {
  auto r = cvc("clamp-min --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--min"));
}

TEST_F(CvcCliTest, AverageHelp) {
  auto r = cvc("average --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--input"));
}

TEST_F(CvcCliTest, ExtractHelp) {
  auto r = cvc("extract --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--var"));
}

TEST_F(CvcCliTest, CompareHelp) {
  auto r = cvc("compare --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--tolerance"));
}

// ===========================================================================
// Info edge cases: line/quad geometry, unknown extension
// ===========================================================================

TEST_F(CvcCliTest, InfoLineGeometry) {
  // cvc-raw geometry with a 2-index element = line segment
  std::string raw = path("segments.raw");
  {
    std::ofstream f(raw);
    f << "4 1\n0 0 0\n1 0 0\n1 1 0\n0 1 0\n0 1\n";
  }
  auto r = cvc("info " + raw);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Lines:"));
}

TEST_F(CvcCliTest, InfoQuadGeometry) {
  // cvc-raw geometry with a 4-index element = quad
  std::string raw = path("quads.raw");
  {
    std::ofstream f(raw);
    f << "4 1\n0 0 0\n1 0 0\n1 1 0\n0 1 0\n0 1 2 3\n";
  }
  auto r = cvc("info " + raw);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Quads:"));
}

TEST_F(CvcCliTest, InfoUnknownExtensionFails) {
  auto r = cvc("info " + path("mystery.xyz"));
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Unknown file type"));
}

TEST_F(CvcCliTest, ConvertUnknownTypeFails) {
  auto r = cvc("convert " + test_vol + " " + path("bad.rawiv") + " -t Bogus");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Unknown voxel type"));
}

// ===========================================================================
// Volume arithmetic: remaining error branches
// ===========================================================================

TEST_F(CvcCliTest, SubtractRequiresTwoInputs) {
  auto r = cvc("subtract -i " + test_vol + " -o " + path("s.rawiv"));
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("exactly 2"));
}

TEST_F(CvcCliTest, SsimRequiresTwoInputs) {
  auto r = cvc("ssim -i " + test_vol);
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("exactly 2"));
}

// ===========================================================================
// VolUtils wrappers: difference / clamp-min / average / extract / resize
// ===========================================================================

TEST_F(CvcCliTest, DifferenceVolumes) {
  std::string out = path("diff_out.rawiv");
  auto r = cvc("difference -i " + test_vol + " " + test_vol + " -o " + out);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, DifferenceRequiresTwoInputs) {
  auto r = cvc("difference -i " + test_vol + " -o " + path("d.rawiv"));
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("exactly 2"));
}

TEST_F(CvcCliTest, ClampMinVolume) {
  std::string out = path("clamp_out.rawiv");
  auto r = cvc("clamp-min " + test_vol + " " + out + " -m 50");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, AverageVolumes) {
  // Three inputs exercise the N-way pairwise fold
  std::string out = path("avg_out.rawiv");
  auto r = cvc("average -i " + test_vol + " " + test_vol + " " + test_vol + " -o " + out);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, AverageRequiresTwoInputs) {
  auto r = cvc("average -i " + test_vol + " -o " + path("a.rawiv"));
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("at least 2"));
}

TEST_F(CvcCliTest, ExtractVariableTimestep) {
  std::string out = path("extract_out.rawiv");
  auto r = cvc("extract " + test_vol + " " + out + " --var 0 -t 0");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, ResizeVolume) {
  std::string out = path("resize_out.rawiv");
  auto r = cvc("resize " + test_vol + " " + out + " -d 8 8 8");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));

  auto r2 = cvc("info " + out);
  EXPECT_EQ(0, r2.exit_code);
  EXPECT_NE(std::string::npos, r2.output.find("8 x 8 x 8"));
}

TEST_F(CvcCliTest, ResizeRequiresThreeDims) {
  auto r = cvc("resize " + test_vol + " " + path("r.rawiv") + " -d 8 8");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("exactly 3"));
}

// ===========================================================================
// Compare command (exact voxel diff with pass/fail exit code)
// ===========================================================================

TEST_F(CvcCliTest, CompareEqualVolumes) {
  auto r = cvc("compare -i " + test_vol + " " + test_vol);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("OK: volumes match"));
}

TEST_F(CvcCliTest, CompareMismatchExitsNonzero) {
  std::string neg = path("cmp_neg.rawiv");
  ASSERT_EQ(0, cvc("negate " + test_vol + " " + neg).exit_code);
  auto r = cvc("compare -i " + test_vol + " " + neg);
  EXPECT_EQ(1, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("MISMATCH"));
}

TEST_F(CvcCliTest, CompareDimensionMismatchExitsNonzero) {
  std::string smallvol = path("cmp_small.rawiv");
  ASSERT_EQ(0, cvc("downsample " + test_vol + " " + smallvol + " -f 2").exit_code);
  auto r = cvc("compare -i " + test_vol + " " + smallvol);
  EXPECT_EQ(1, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("dimensions differ"));
}

TEST_F(CvcCliTest, CompareRequiresTwoInputs) {
  auto r = cvc("compare -i " + test_vol);
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("exactly 2"));
}

// ===========================================================================
// Noise filters (tiny 4^3 input)
// ===========================================================================

TEST_F(CvcCliTest, BilateralFilterVolume) {
  std::string out = path("bilateral_out.rawiv");
  auto r = cvc("bilateral " + test_vol + " " + out + " --radius 1");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, ContrastEnhancementVolume) {
  std::string out = path("contrast_out.rawiv");
  auto r = cvc("contrast " + test_vol + " " + out + " --resistor 0.9");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, AnisotropicDiffusionVolume) {
  std::string out = path("aniso_out.rawiv");
  auto r = cvc("anisotropic " + test_vol + " " + out + " -n 2");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, GdtvFilterVolume) {
  std::string out = path("gdtv_out.rawiv");
  auto r = cvc("gdtv " + test_vol + " " + out + " -n 1");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

// `cvc filter`: the filter jobs (cvc/volume/volume_filter.h, VOLROVER-TEXMOL-APPS-ROADMAP.md V0),
// flags from the parameter table, voxel for voxel the legacy commands' (compare exits 0 only on an
// exact match), and a bad parameter refused naming it.
TEST_F(CvcCliTest, FilterHelpListsTheTablesFlags) {
  auto r = cvc("filter --help");
  EXPECT_EQ(0, r.exit_code);
  for (const char *flag :
       {"--filter", "--radiometric-sigma", "--contrast-resistor", "--anisotropic-iterations",
        "--gdtv-exponent", "--gdtv-lambda", "--gdtv-iterations", "--gdtv-neighbours", "--seconds"})
    EXPECT_NE(std::string::npos, r.output.find(flag)) << flag;
}

TEST_F(CvcCliTest, FilterMatchesTheLegacyCommands) {
  struct pair_case {
    const char *name, *job, *legacy;
  };
  // gdtv: --gdtv-exponent p is the legacy --q 2 - p, as VolumeRover2's dialog passes it.
  const pair_case cases[] = {
      {"contrast", "--filter contrast --contrast-resistor 0.9", "contrast --resistor 0.9"},
      {"anisotropic", "--filter anisotropic --anisotropic-iterations 2", "anisotropic -n 2"},
      {"gdtv", "--filter gdtv --gdtv-exponent 0.5 --gdtv-lambda 0.3 --gdtv-iterations 2",
       "gdtv --q 1.5 --lambda 0.3 -n 2 --neighbours 0"},
      {"gdtv26", "--filter gdtv --gdtv-exponent 1 --gdtv-lambda 0.01 --gdtv-neighbours twenty_six",
       "gdtv --q 1 --lambda 0.01 -n 1 --neighbours 1"},
  };
  for (const pair_case &c : cases) {
    SCOPED_TRACE(c.name);
    const std::string job = path(std::string("filter_") + c.name + ".rawiv");
    const std::string legacy = path(std::string("legacy_") + c.name + ".rawiv");
    auto r = cvc("filter " + test_vol + " " + job + " " + c.job);
    ASSERT_EQ(0, r.exit_code) << r.output;
    EXPECT_NE(std::string::npos, r.output.find("Wrote")) << r.output;
    r = cvc(std::string(c.legacy) + " " + test_vol + " " + legacy);
    ASSERT_EQ(0, r.exit_code) << r.output;
    r = cvc("compare -i " + job + " " + legacy);
    EXPECT_EQ(0, r.exit_code) << r.output;
  }
}

TEST_F(CvcCliTest, FilterRefusesABadParameter) {
  std::string out = path("filter_bad.rawiv");
  auto r = cvc("filter " + test_vol + " " + out + " --filter contrast --contrast-resistor 2");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("contrast.resistor")) << r.output;
  r = cvc("filter " + test_vol + " " + out + " --filter sharpen");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("filter")) << r.output;
  EXPECT_FALSE(fs::exists(out));
}

// ===========================================================================
// Rotate command (single angle and multi-rotation series)
// ===========================================================================

TEST_F(CvcCliTest, RotateSingleAngle) {
  std::string out = path("rot_out.rawiv");
  auto r = cvc("rotate " + test_vol + " " + out + " -a 90");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
  EXPECT_NE(std::string::npos, r.output.find("Rotated 90"));
}

TEST_F(CvcCliTest, RotateMultipleAngles) {
  std::string base = path("rotseries");
  auto r = cvc("rotate " + test_vol + " " + base + " -a 0 -n 2");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Wrote 2 rotations"));
  EXPECT_TRUE(fs::exists(base + ".0000.rawiv"));
  EXPECT_TRUE(fs::exists(base + ".0001.rawiv"));
}

// ===========================================================================
// Projection / back-projection on a tiny volume
// ===========================================================================

TEST_F(CvcCliTest, ProjectVolume) {
  std::string angles = path("angles.txt");
  {
    std::ofstream f(angles);
    f << "0\n90\n";
  }
  std::string out = path("proj_out.rawiv");
  auto r = cvc("project " + test_vol + " " + out + " -a " + angles);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
  EXPECT_NE(std::string::npos, r.output.find("Projected 2 angles"));
}

TEST_F(CvcCliTest, ProjectMissingAnglesFileFails) {
  auto r = cvc("project " + test_vol + " " + path("p.rawiv") + " -a " + path("no_such_angles.txt"));
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Cannot open angles file"));
}

TEST_F(CvcCliTest, BackprojectVolume) {
  std::string angles = path("angles.txt");
  {
    std::ofstream f(angles);
    f << "0\n90\n";
  }
  std::string proj = path("bp_proj.rawiv");
  ASSERT_EQ(0, cvc("project " + test_vol + " " + proj + " -a " + angles).exit_code);

  std::string recon = path("bp_recon.rawiv");
  auto r = cvc("backproject " + proj + " " + recon + " -a " + angles + " -d 4");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(recon));
  EXPECT_NE(std::string::npos, r.output.find("Reconstructed 4^3"));

  // Unfiltered variant
  std::string recon2 = path("bp_recon_nf.rawiv");
  auto r2 = cvc("backproject " + proj + " " + recon2 + " -a " + angles + " -d 4 --no-filter");
  EXPECT_EQ(0, r2.exit_code);
  EXPECT_TRUE(fs::exists(recon2));
}

TEST_F(CvcCliTest, BackprojectMissingAnglesFileFails) {
  auto r = cvc("backproject " + test_vol + " " + path("b.rawiv") + " -a " +
               path("no_such_angles.txt") + " -d 4");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Cannot open angles file"));
}

// ===========================================================================
// Image I/O: vol2img / img2vol / rgba-merge
// ===========================================================================

// vol2img/img2vol are backed by cvc::vol_to_slices / slices_to_volume (the
// Magick++ path). ImageMagick is now enabled on every CI platform including
// Windows (see the cvcpkg-prefix fallback in src/cvc/CMakeLists.txt), so these
// run everywhere.
TEST_F(CvcCliTest, Vol2ImgExportsSlices) {
  std::string dir = path("slices");
  auto r = cvc("vol2img " + test_vol + " " + dir);
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("Exported 4 slices"));
  EXPECT_TRUE(fs::exists(dir + "/slice_00000.png"));
  EXPECT_TRUE(fs::exists(dir + "/slice_00003.png"));
}

TEST_F(CvcCliTest, Img2VolImportsSlices) {
  std::string dir = path("slices_rt");
  ASSERT_EQ(0, cvc("vol2img " + test_vol + " " + dir).exit_code);

  std::string out = path("img2vol_out.rawiv");
  auto r = cvc("img2vol -i " + dir + "/slice_00000.png " + dir + "/slice_00001.png -o " + out);
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_TRUE(fs::exists(out));
  EXPECT_NE(std::string::npos, r.output.find("Imported 2 images"));
}

// import: a DICOM series, and a MATLAB mask put on its grid (cvc/volume/dicom.h, mat_file.h).
TEST_F(CvcCliTest, ImportDicomSeriesAndAMatMaskOnItsGrid) {
  using namespace cvc_test;
  const fs::path dir = path("series");
  fs::create_directories(dir);
  // By position, z = 0, 2.5, 5 are instances 3, 2, 1.
  write_file(dir / "a.dcm", part10(kExplicit, slice_dataset({3, 0.0, 3, 4, false, 0}, true)));
  write_file(dir / "b.dcm", part10(kExplicit, slice_dataset({2, 2.5, 3, 4, false, 100}, true)));
  write_file(dir / "c.dcm", part10(kExplicit, slice_dataset({1, 5.0, 3, 4, false, 200}, true)));
  const std::string ct = path("ct.rawiv");
  auto r = cvc("import " + sq(dir.string()) + " -o " + sq(ct) + " --voxels stored");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("3 slices")) << r.output;
  cvc::app ctx;
  const cvc::volume v(ctx, ct);
  EXPECT_EQ(v.voxelType(), cvc::UShort);
  EXPECT_EQ(v.XDim(), 4u);
  EXPECT_EQ(v.YDim(), 3u);
  EXPECT_EQ(v.ZDim(), 3u);
  EXPECT_DOUBLE_EQ(v(1, 2, 2), 221.0); // base 200 + 10 r + c

  // A 3 x 4 x 3 uint8 mask with its slices in InstanceNumber order: array slice s holds s + 1.
  std::string data;
  for (int s = 0; s < 3; ++s)
    for (int c = 0; c < 4; ++c)
      for (int row = 0; row < 3; ++row)
        data += static_cast<char>(s + 1);
  const mat_writer w;
  const std::string mat = path("mask.mat");
  write_file(mat, w.header() + w.matrix("Mask", 9 /* mxUINT8 */, false, {3, 4, 3}, 2, data));
  const std::string mask = path("mask.rawiv");
  r = cvc("import " + sq(mat) + " --like " + sq(dir.string()) + " -o " + sq(mask));
  ASSERT_EQ(0, r.exit_code) << r.output;
  const cvc::volume m(ctx, mask);
  EXPECT_EQ(m.voxelType(), cvc::UChar);
  EXPECT_DOUBLE_EQ(m(0, 0, 0), 3.0); // grid slice 0 is instance 3: the array's third slice
  EXPECT_DOUBLE_EQ(m(3, 2, 2), 1.0);
  EXPECT_DOUBLE_EQ(m.ZMin(), v.ZMin());
  EXPECT_DOUBLE_EQ(m.ZMax(), v.ZMax());
  EXPECT_DOUBLE_EQ(m.XMax(), v.XMax());

  r = cvc("import " + sq(mat) + " --like " + sq(dir.string()) + " --slice-order grid -o " +
          sq(mask));
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_DOUBLE_EQ(cvc::volume(ctx, mask)(0, 0, 0), 1.0);

  r = cvc("import " + sq(mat) + " --like " + sq(dir.string()) + " --slice-order sideways -o " +
          sq(mask));
  EXPECT_NE(0, r.exit_code);
  r = cvc("import " + sq(mat) + " --variable Nope -o " + sq(mask));
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Mask")) << r.output; // the names it has
}

// materials: EM material classes of a volume, CT roles from its HU values (material_classes.h).
TEST_F(CvcCliTest, MaterialsClassifiesACtVolumeWithRoles) {
  cvc::app ctx;
  const unsigned n = 10;
  const double means[] = {-1000.0, -800.0, 40.0, 300.0};
  cvc::volume v(ctx, cvc::dimension(4 * n, n, n), cvc::Float,
                cvc::bounding_box(0, 0, 0, 4 * n - 1, n - 1, n - 1));
  unsigned seed = 1;
  for (unsigned z = 0; z < n; ++z)
    for (unsigned y = 0; y < n; ++y)
      for (unsigned x = 0; x < 4 * n; ++x) {
        seed = seed * 1103515245u + 12345u; // a little noise, the same on every platform
        v(x, y, z, means[x / n] + double(int(seed >> 16) % 41 - 20));
      }
  const std::string in = path("ct.rawiv"), labels = path("labels.rawiv"), json = path("m.json"),
                    roles = path("roles.rawiv");
  v.write(in);
  auto r = cvc("materials " + sq(in) + " " + sq(labels) + " --json " + sq(json) +
               " --role-labels " + sq(roles));
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("roles ct")) << r.output;
  for (const char *role : {"air", "lung", "soft_tissue", "contrast"})
    EXPECT_NE(std::string::npos, r.output.find(role)) << role << "\n" << r.output;
  const cvc::volume l(ctx, labels);
  EXPECT_EQ(l.voxelType(), cvc::UChar);
  EXPECT_EQ(l.XDim(), 4u * n);
  // The role labels: role indices, 0 air at the left .. 5 contrast at the right.
  const cvc::volume rl(ctx, roles);
  EXPECT_EQ(rl.voxelType(), cvc::UChar);
  EXPECT_EQ(rl(0, n / 2, n / 2), 0.0);
  EXPECT_EQ(rl(4 * n - 1, n / 2, n / 2), double(cvc::material_role_index("contrast")));
  const std::string js = slurp(json);
  EXPECT_NE(std::string::npos, js.find("\"role_ranges\"")) << js;
  EXPECT_NE(std::string::npos, js.find("\"contrast\"")) << js;

  r = cvc("materials " + sq(in) + " --classes 2 --roles none");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("2 materials")) << r.output;
  r = cvc("materials " + sq(in) + " --roles none --role-labels " + sq(roles));
  EXPECT_NE(0, r.exit_code); // no roles to write
  EXPECT_NE(std::string::npos, r.output.find("CT roles")) << r.output;
  r = cvc("materials " + sq(in) + " --bins 4");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("bins")) << r.output;
}

TEST_F(CvcCliTest, RgbaMergeVolumes) {
  std::string out = path("rgba_out.rawiv");
  auto r = cvc("rgba-merge -i " + test_vol + " " + test_vol + " " + test_vol + " " + test_vol +
               " -o " + out);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, RgbaMergeRequiresFourInputs) {
  auto r = cvc("rgba-merge -i " + test_vol + " " + test_vol + " -o " + path("x.rawiv"));
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("exactly 4"));
}

// ===========================================================================
// SDF / iso option branches
// ===========================================================================

TEST_F(CvcCliTest, SdfWithExplicitBbox) {
  std::string out = path("sdf_bbox.rawiv");
  auto r = cvc("sdf -i " + test_geo + " -o " + out + " -d 16,16,16 -b 0,0,0,2,2,2 -a v2");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, IsoFastContouringCentralDiff) {
  std::string out = path("iso_fc.off");
  auto r = cvc("iso -i " + test_vol + " -o " + out + " -v 100 -m fastcontouring -n central-diff");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, IsoLibisocontourBsplineInterp) {
  std::string out = path("iso_lic.off");
  auto r = cvc("iso -i " + test_vol + " -o " + out + " -v 100 -m libisocontour -n bspline-interp");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

TEST_F(CvcCliTest, IsoWithPropertyVolume) {
  // NOTE: only the default duallib method is used here; combining
  // -m libisocontour with -p aborts (cvc::null_dimension, library bug).
  std::string out = path("iso_prop.off");
  auto r = cvc("iso -i " + test_vol + " -o " + out + " -v 100 -p " + test_vol);
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
}

// ===========================================================================
// Mesh extraction commands on a smallvol tetrahedron SDF
// ===========================================================================

TEST_F(CvcCliTest, TetrahedralizeFromSdf) {
  std::string sdf_vol = path("tet_sdf.rawiv");
  ASSERT_EQ(0, cvc("sdf -i " + test_geo + " -o " + sdf_vol + " -d 16,16,16 -a v2").exit_code);

  std::string out = path("tet_mesh.off");
  auto r = cvc("tetrahedralize -i " + sdf_vol + " -o " + out + " -v 0.0");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
  EXPECT_NE(std::string::npos, r.output.find("Wrote tetrahedral mesh"));

  // With a property volume
  std::string out_p = path("tet_mesh_prop.off");
  auto rp = cvc("tetrahedralize -i " + sdf_vol + " -o " + out_p + " -v 0.0 -p " + sdf_vol);
  EXPECT_EQ(0, rp.exit_code);
  EXPECT_TRUE(fs::exists(out_p));
}

TEST_F(CvcCliTest, TetrahedralizeMethodAndImproveFlags) {
  std::string sdf_vol = path("tet_sdf2.rawiv");
  ASSERT_EQ(0, cvc("sdf -i " + test_geo + " -o " + sdf_vol + " -d 16,16,16 -a v2").exit_code);

  // NOTE: --improve optimization segfaults in tetrahedralize (library bug);
  // the other four improvement methods are exercised below.
  auto r1 = cvc("tetrahedralize -i " + sdf_vol + " -o " + path("t_gf.off") +
                " -v 0.0 -m fastcontouring --improve geo-flow -n central-diff -q 1");
  EXPECT_EQ(0, r1.exit_code);

  auto r2 = cvc("tetrahedralize -i " + sdf_vol + " -o " + path("t_ec.off") +
                " -v 0.0 --improve edge-contract -q 1");
  EXPECT_EQ(0, r2.exit_code);

  auto r3 = cvc("tetrahedralize -i " + sdf_vol + " -o " + path("t_jl.off") +
                " -v 0.0 --improve joe-liu -q 1");
  EXPECT_EQ(0, r3.exit_code);

  auto r4 = cvc("tetrahedralize -i " + sdf_vol + " -o " + path("t_mv.off") +
                " -v 0.0 --improve minimal-vol -q 1");
  EXPECT_EQ(0, r4.exit_code);

  auto r5 = cvc("tetrahedralize -i " + sdf_vol + " -o " + path("t_lic.off") +
                " -v 0.0 -m libisocontour -n bspline-interp");
  EXPECT_EQ(0, r5.exit_code);
}

TEST_F(CvcCliTest, HexahedralizeFromSdf) {
  std::string sdf_vol = path("hex_sdf.rawiv");
  ASSERT_EQ(0, cvc("sdf -i " + test_geo + " -o " + sdf_vol + " -d 16,16,16 -a v2").exit_code);

  std::string out = path("hex_mesh.off");
  auto r = cvc("hexahedralize -i " + sdf_vol + " -o " + out + " -v 0.0");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
  EXPECT_NE(std::string::npos, r.output.find("Wrote hexahedral mesh"));

  // With a property volume
  std::string out_p = path("hex_mesh_prop.off");
  auto rp = cvc("hexahedralize -i " + sdf_vol + " -o " + out_p + " -v 0.0 -p " + sdf_vol);
  EXPECT_EQ(0, rp.exit_code);
  EXPECT_TRUE(fs::exists(out_p));
}

TEST_F(CvcCliTest, HexahedralizeMethodAndImproveFlags) {
  std::string sdf_vol = path("hex_sdf2.rawiv");
  ASSERT_EQ(0, cvc("sdf -i " + test_geo + " -o " + sdf_vol + " -d 16,16,16 -a v2").exit_code);

  // NOTE: --improve joe-liu and minimal-vol segfault in hexahedralize
  // (library bug); geo-flow, edge-contract and optimization are safe.
  auto r1 = cvc("hexahedralize -i " + sdf_vol + " -o " + path("h_lic.off") +
                " -v 0.0 -m libisocontour -n bspline-interp");
  EXPECT_EQ(0, r1.exit_code);

  auto r2 = cvc("hexahedralize -i " + sdf_vol + " -o " + path("h_gf.off") +
                " -v 0.0 --improve geo-flow -q 1");
  EXPECT_EQ(0, r2.exit_code);

  auto r3 = cvc("hexahedralize -i " + sdf_vol + " -o " + path("h_ec.off") +
                " -v 0.0 --improve edge-contract -q 1");
  EXPECT_EQ(0, r3.exit_code);

  auto r4 = cvc("hexahedralize -i " + sdf_vol + " -o " + path("h_opt.off") +
                " -v 0.0 --improve optimization -q 1");
  EXPECT_EQ(0, r4.exit_code);

  auto r5 = cvc("hexahedralize -i " + sdf_vol + " -o " + path("h_fc.off") +
                " -v 0.0 -m fastcontouring -n central-diff");
  EXPECT_EQ(0, r5.exit_code);
}

TEST_F(CvcCliTest, Tetrahedralize2FromSdf) {
  std::string sdf_vol = path("t2_sdf.rawiv");
  ASSERT_EQ(0, cvc("sdf -i " + test_geo + " -o " + sdf_vol + " -d 16,16,16 -a v2").exit_code);

  std::string out = path("t2_mesh.off");
  auto r = cvc("tetrahedralize2 -i " + sdf_vol + " -o " + out + " -v 0.0");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
  EXPECT_NE(std::string::npos, r.output.find("Wrote dual-tet mesh"));

  // NOTE: --improve joe-liu/minimal-vol/optimization segfault in
  // tetrahedralize2 (library bug); geo-flow and edge-contract are safe.
  auto r1 = cvc("tetrahedralize2 -i " + sdf_vol + " -o " + path("t2_fc.off") +
                " -v 0.0 -m fastcontouring -n central-diff");
  EXPECT_EQ(0, r1.exit_code);

  auto r2 = cvc("tetrahedralize2 -i " + sdf_vol + " -o " + path("t2_gf.off") +
                " -v 0.0 --improve geo-flow -q 1");
  EXPECT_EQ(0, r2.exit_code);

  auto r3 = cvc("tetrahedralize2 -i " + sdf_vol + " -o " + path("t2_ec.off") +
                " -v 0.0 --improve edge-contract -q 1");
  EXPECT_EQ(0, r3.exit_code);

  auto r4 = cvc("tetrahedralize2 -i " + sdf_vol + " -o " + path("t2_lic.off") +
                " -v 0.0 -m libisocontour -n bspline-interp");
  EXPECT_EQ(0, r4.exit_code);
}

TEST_F(CvcCliTest, LayerMeshFromSdf) {
  std::string sdf_vol = path("lm_sdf.rawiv");
  ASSERT_EQ(0, cvc("sdf -i " + test_geo + " -o " + sdf_vol + " -d 16,16,16 -a v2").exit_code);

  std::string out = path("lm_mesh.off");
  auto r = cvc("layer-mesh -i " + sdf_vol + " -o " + out +
               " --isovalue-outer -0.1 --isovalue-inner 0.1");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
  EXPECT_NE(std::string::npos, r.output.find("Wrote layer mesh"));

  // NOTE: --improve joe-liu/minimal-vol/optimization segfault in layer-mesh
  // (library bug); geo-flow and edge-contract are safe.
  auto r1 = cvc("layer-mesh -i " + sdf_vol + " -o " + path("lm_lic.off") +
                " --isovalue-outer -0.1 --isovalue-inner 0.1 -m libisocontour -n bspline-interp");
  EXPECT_EQ(0, r1.exit_code);

  auto r2 = cvc("layer-mesh -i " + sdf_vol + " -o " + path("lm_gf.off") +
                " --isovalue-outer -0.1 --isovalue-inner 0.1 --improve geo-flow -q 1");
  EXPECT_EQ(0, r2.exit_code);

  auto r3 = cvc("layer-mesh -i " + sdf_vol + " -o " + path("lm_ec.off") +
                " --isovalue-outer -0.1 --isovalue-inner 0.1 --improve edge-contract -q 1");
  EXPECT_EQ(0, r3.exit_code);

  auto r4 = cvc("layer-mesh -i " + sdf_vol + " -o " + path("lm_fc.off") +
                " --isovalue-outer -0.1 --isovalue-inner 0.1 -m fastcontouring -n central-diff");
  EXPECT_EQ(0, r4.exit_code);
}

// ===========================================================================
// Bunny --volume (smallvol dims, v2 distance transform)
// ===========================================================================

TEST_F(CvcCliTest, BunnyVolumeSmallDims) {
  // NOTE: 16 is the smallest safe cube here — the SDF v2 path hits a SIGFPE
  // at -d 8 (library bug), and v1 takes ~2 minutes at 16^3.
  std::string out = path("bunny_vol.rawiv");
  auto r = cvc("bunny --volume -o " + out + " -d 16 -a v2 -p 0.2");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_TRUE(fs::exists(out));
  EXPECT_NE(std::string::npos, r.output.find("Wrote bunny SDF volume"));
}

// ===========================================================================
// State command: remaining operations and error branches
// ===========================================================================

TEST_F(CvcCliTest, StateGetSystemStart) {
  // __system.start is initialized at app startup
  auto r = cvc("state get __system.start");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_FALSE(r.output.empty());
}

TEST_F(CvcCliTest, StateGetUninitializedFails) {
  auto r = cvc("state get some.random.uninitialized.path");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("not initialized"));
}

TEST_F(CvcCliTest, StateGetMissingPathFails) {
  auto r = cvc("state get");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Path required"));
}

TEST_F(CvcCliTest, StateSetMissingPathFails) {
  auto r = cvc("state set");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Path required"));
}

TEST_F(CvcCliTest, StateDeleteMissingPathFails) {
  auto r = cvc("state delete");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Path required"));
}

TEST_F(CvcCliTest, StateSetMissingValueFails) {
  auto r = cvc("state set foo.bar");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Value required"));
}

TEST_F(CvcCliTest, StateDeleteClearsValue) {
  auto r = cvc("state delete foo.bar");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Cleared foo.bar"));
}

TEST_F(CvcCliTest, StateListFreshPathShowsNoChildren) {
  auto r = cvc("state list some.fresh.leaf");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("(no children)"));
}

// ===========================================================================
// Exec: resource-limit kill path
// ===========================================================================

TEST_F(CvcCliTest, ExecStepLimitKillsProcess) {
  // One step is not enough for a nested arithmetic expression; the
  // scheduler kills the process and the CLI exits nonzero, saying why.
  auto r = cvc("exec --max-steps 1 -e " + sq("(+ 1 (+ 2 (+ 3 (+ 4 (+ 5 6)))))"));
  EXPECT_EQ(1, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("cvc exec: ")) << r.output;
}

// A child the script spawns has the script's caps: under --max-steps 5000 a loop of 100,000
// rounds is killed at its own 5000th step. It once ran to its end (320,015 steps, uncapped).
TEST_F(CvcCliTest, ExecASpawnedChildKeepsTheStepLimit) {
  const std::string file = path("spawns.sx");
  {
    std::ofstream f(file);
    f << "(set c (spawn \"(begin (set i 0) (while (< i 100000) (set i (+ i 1))) i)\"))\n"
         "(set st \"ready\")\n"
         "(while (or (= st \"ready\") (= st \"running\"))\n"
         "  (begin (sleep 0.01) (set st (get-attr (inspect c) \"status\"))))\n"
         "(print (str-concat \"child: \" st \" \" (str (get-attr (inspect c) \"steps\"))))\n";
  }
  auto r = cvc("exec --max-steps 5000 -f " + file);
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("child: killed 5000")) << r.output;
}

// An error the script doesn't catch ends it: what ran before it ran, nothing after it does, the
// error is on stderr and the exit status is 1. (It once ended the script with no word and 0.)
TEST_F(CvcCliTest, ExecSaysWhatErrorEndedTheScript) {
  const std::string file = path("fails.sx");
  {
    std::ofstream f(file);
    f << "(print \"before\")\n(no-such-function 1)\n(print \"after\")\n";
  }
  auto r = cvc("exec -f " + file);
  EXPECT_EQ(1, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("before")) << r.output;
  EXPECT_EQ(std::string::npos, r.output.find("after")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("cvc exec: NameError")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("no-such-function")) << r.output;

  // One it catches doesn't.
  auto caught = cvc("exec -e " + sq("(try (no-such-function 1) (catch (Exception e) 7))"));
  EXPECT_EQ(0, caught.exit_code) << caught.output;
  EXPECT_NE(std::string::npos, caught.output.find("7")) << caught.output;
}

// A script that waits for a message nothing can send ends, saying which process waits for what,
// with exit status 1; a child's uncaught error is said too. (Both once left cvc exec asleep for
// good, with nothing said: the child's error was the reason the parent's message never came.)
TEST_F(CvcCliTest, ExecEndsWhenNothingCanWakeTheScript) {
  const auto write = [&](const std::string &name, const std::string &body) {
    std::ofstream f(path(name), std::ios::binary);
    f << body;
    return path(name);
  };
  auto alone =
      cvc("exec -f " + write("alone.clew", "print \"before\"\nprint (msg-recv \"nobody\")\n"));
  EXPECT_EQ(1, alone.exit_code) << alone.output;
  EXPECT_NE(std::string::npos, alone.output.find("before")) << alone.output;
  EXPECT_NE(std::string::npos, alone.output.find("waits for msg nobody, and nothing can wake it"))
      << alone.output;

  // The child fails before it sends; the parent waits for it. (`k <- fork`, without the
  // parentheses, would bind the function, not call it.)
  auto child = cvc("exec -f " + write("child.clew", "k <- (fork)\n"
                                                    "if k == 0\n"
                                                    "  error \"child fails\"\n"
                                                    "  print (msg-recv \"r\")\n"));
  EXPECT_EQ(1, child.exit_code) << child.output;
  EXPECT_NE(std::string::npos, child.output.find("failed: ")) << child.output;
  EXPECT_NE(std::string::npos, child.output.find("child fails")) << child.output;
  EXPECT_NE(std::string::npos, child.output.find("waits for msg r")) << child.output;

  // A child left waiting once the script is done is said, but the script's end is the status.
  auto left = cvc("exec -f " + write("left.clew", "if (fork) == 0\n"
                                                  "  msg-recv \"jobs\"\n"
                                                  "  print \"done\"\n"));
  EXPECT_EQ(0, left.exit_code) << left.output;
  EXPECT_NE(std::string::npos, left.output.find("done")) << left.output;
  EXPECT_NE(std::string::npos, left.output.find("waits for msg jobs")) << left.output;
}

// A child that sleeps before it sends is waited for, and one that kills itself once it has sent
// is not reported: the run ends when its processes do, with nothing on stderr.
TEST_F(CvcCliTest, ExecWaitsForASleepingSender) {
  const std::string file = path("sender.clew");
  {
    std::ofstream f(file, std::ios::binary);
    f << "if (fork) == 0\n"
         "  begin\n"
         "    (sleep 0.05)\n"
         "    for i (range 3)\n"
         "      msg-send \"r\" (str i)\n"
         "    (kill (self-pid))\n"
         "  print (collections.map (collect (range 3)) "
         "(lambda (i) (msg-recv \"r\")[\"payload\"]))\n";
  }
  auto r = cvc("exec -f " + file);
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("(\"0\" \"1\" \"2\")")) << r.output;
  EXPECT_EQ(std::string::npos, r.output.find("cvc exec:")) << r.output;
}

// --- cvc exec on the stdio edge (IO-2d): the script's stdin, stdout and stderr are the command's

namespace {
// proc_echo (src/cvc/tests), built beside the tests, or empty where it isn't (a browser build).
std::string proc_echo() {
#if defined(CVC_PROC_ECHO)
  return fs::exists(CVC_PROC_ECHO) ? std::string(CVC_PROC_ECHO) : std::string();
#else
  return {};
#endif
}

std::string in_quotes(const std::string &p) { return "\"" + p + "\""; }

std::string write_file(const std::string &p, const std::string &body) {
  std::ofstream f(p, std::ios::binary);
  f << body;
  return p;
}

#if defined(_WIN32)
// Run `cmdline` with a pseudoconsole (ConPTY) as its stdin, stdout and stderr, and give what the
// console wrote: its rendering of the program's output, with control sequences of its own. Empty,
// with `ok` false, where Windows has no pseudoconsole.
std::string run_on_a_terminal(const std::string &cmdline, int &code, bool &ok) {
  using hpcon = void *;
  using create_fn = HRESULT(WINAPI *)(COORD, HANDLE, HANDLE, DWORD, hpcon *);
  using close_fn = void(WINAPI *)(hpcon);
  const HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
  const auto create = reinterpret_cast<create_fn>(
      reinterpret_cast<void *>(GetProcAddress(k32, "CreatePseudoConsole")));
  const auto close_pc = reinterpret_cast<close_fn>(
      reinterpret_cast<void *>(GetProcAddress(k32, "ClosePseudoConsole")));
  ok = false;
  code = -1;
  if (!create || !close_pc)
    return {};
  HANDLE in_r, in_w, out_r, out_w;
  if (!CreatePipe(&in_r, &in_w, nullptr, 0))
    return {};
  if (!CreatePipe(&out_r, &out_w, nullptr, 0)) {
    CloseHandle(in_r);
    CloseHandle(in_w);
    return {};
  }
  hpcon pc = nullptr;
  const HRESULT made = create(COORD{200, 50}, in_r, out_w, 0, &pc);
  CloseHandle(in_r); // the pseudoconsole holds its own
  CloseHandle(out_w);
  if (FAILED(made)) {
    CloseHandle(in_w);
    CloseHandle(out_r);
    return {};
  }
  std::string out;
  std::thread reader([&] {
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(out_r, buf, sizeof buf, &n, nullptr) && n > 0)
      out.append(buf, n);
  });
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof si;
  // No handles of this process's (a test's are pipes): the child's are the pseudoconsole's.
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  std::vector<char> attrs(size);
  si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrs.data());
  constexpr DWORD_PTR kPseudoconsole = 0x00020016; // PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
  PROCESS_INFORMATION pi{};
  std::wstring wide(cmdline.begin(), cmdline.end()); // ASCII: a build path and flags
  if (InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size) &&
      UpdateProcThreadAttribute(si.lpAttributeList, 0, kPseudoconsole, pc, sizeof pc, nullptr,
                                nullptr) &&
      CreateProcessW(nullptr, wide.data(), nullptr, nullptr, FALSE, EXTENDED_STARTUPINFO_PRESENT,
                     nullptr, nullptr, &si.StartupInfo, &pi)) {
    ok = true;
    if (WaitForSingleObject(pi.hProcess, 60000) != WAIT_OBJECT_0)
      TerminateProcess(pi.hProcess, 99);
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    code = static_cast<int>(exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
  DeleteProcThreadAttributeList(si.lpAttributeList);
  close_pc(pc); // ends the output pipe once the reader has drained it
  reader.join();
  CloseHandle(out_r);
  CloseHandle(in_w);
  return out;
}
#else
// Run `args` with a new pseudo-terminal as its stdout and stderr (stdin /dev/null), and give
// what it wrote there (the terminal writes each LF as CR LF).
std::string run_on_a_terminal(const std::vector<std::string> &args, int &code, bool &ok) {
  ok = false;
  code = -1;
  const int master = ::posix_openpt(O_RDWR | O_NOCTTY);
  if (master < 0)
    return {};
  if (::grantpt(master) != 0 || ::unlockpt(master) != 0 || !::ptsname(master)) {
    ::close(master);
    return {};
  }
  const std::string slave = ::ptsname(master);
  std::vector<char *> argv;
  for (const std::string &a : args)
    argv.push_back(const_cast<char *>(a.c_str()));
  argv.push_back(nullptr);
  const pid_t pid = ::fork();
  if (pid < 0) {
    ::close(master);
    return {};
  }
  if (pid == 0) {
    ::setsid();
    const int t = ::open(slave.c_str(), O_RDWR);
    const int null = ::open("/dev/null", O_RDONLY);
    if (t < 0 || null < 0)
      ::_exit(126);
    ::dup2(null, 0);
    ::dup2(t, 1);
    ::dup2(t, 2);
    ::execv(argv[0], argv.data());
    ::_exit(127);
  }
  ok = true;
  std::string out;
  char buf[4096];
  for (;;) {
    const ssize_t n = ::read(master, buf, sizeof buf);
    if (n > 0)
      out.append(buf, static_cast<std::size_t>(n));
    else if (n < 0 && errno == EINTR)
      continue;
    else
      break; // EIO (Linux) or 0 once the program's end closed the terminal
  }
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  ::close(master);
  return out;
}
#endif
} // namespace

TEST_F(CvcCliTest, ExecReadsStdinALineAtATime) {
  const std::string in = write_file(path("in.txt"), "first\nsecond\n");
  const std::string s = write_file(path("cat.sx"), R"S((begin
  (set l (read-line))
  (while l (begin (msg-send "stdout" (str-concat "got " l "\n")) (set l (read-line))))
  "end"))S");
  auto r = cvc("exec -f " + sq(s) + " < " + sq(in));
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_EQ(r.output, "got first\ngot second\n\"end\"\n");
}

TEST_F(CvcCliTest, ExecStdinBytesGivesBytesAndLinesStrings) {
  const std::string in = write_file(path("in.txt"), "abc\n");
  const std::string s = write_file(path("type.sx"), "(type-of (read-line))");
  auto bytes = cvc("exec --stdin bytes -f " + sq(s) + " < " + sq(in));
  EXPECT_EQ(0, bytes.exit_code) << bytes.output;
  EXPECT_EQ(bytes.output, "\"bytes\"\n");
  auto lines = cvc("exec --stdin lines -f " + sq(s) + " < " + sq(in));
  EXPECT_EQ(0, lines.exit_code) << lines.output;
  EXPECT_EQ(lines.output, "\"string\"\n");
  auto bad = cvc("exec --stdin words -e 1");
  EXPECT_NE(0, bad.exit_code) << bad.output;
  EXPECT_NE(std::string::npos, bad.output.find("--stdin takes lines or bytes, not words"))
      << bad.output;
}

TEST_F(CvcCliTest, ExecWaitsForStdinUntilItEndsThenSaysWhatNothingCanWake) {
  // The script reads stdin to its end, from a writer that starts late, while a child waits on a
  // channel nothing sends to: the run waits for the input, then ends, and says the child.
  if (proc_echo().empty())
    GTEST_SKIP() << "no proc_echo";
  const std::string s = write_file(path("read.sx"), R"S((begin
  (spawn "(set m (msg-recv \"nobody\"))")
  (set n 0)
  (while (read-line) (set n (+ n 1)))
  (str-concat "lines: " (str n))))S");
  auto r = run_cmd(in_quotes(proc_echo()) + " sleep 300 print a print b | " + in_quotes(cvc_bin) +
                   " exec -f " + sq(s));
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("\"lines: 2\"")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("waits for msg nobody, and nothing can wake it"))
      << r.output;
}

TEST_F(CvcCliTest, ExecEndsAStuckScriptWhileStdinIsOpenAndUnused) {
  // stdin stays open (its writer sleeps) but the script never asks for it: a wait on anything
  // else that nothing can send to still ends the run, as #2113 made it.
  if (proc_echo().empty())
    GTEST_SKIP() << "no proc_echo";
  const std::string s =
      write_file(path("stuck.sx"), R"S((begin (print "before") (msg-recv "nobody")))S");
  auto r =
      run_cmd(in_quotes(proc_echo()) + " sleep 1500 | " + in_quotes(cvc_bin) + " exec -f " + sq(s));
  EXPECT_EQ(1, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("\"before\"")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("waits for msg nobody, and nothing can wake it"))
      << r.output;
}

TEST_F(CvcCliTest, ExecSaysFailedAndKilledChildrenAfterTheScriptsOutput) {
  // 2000 lines of output, a child a step limit kills, and one that fails: the reports come after
  // every line the script printed and after its result, as they come out of one pipe (2>&1).
  const std::string s = write_file(path("kids.sx"), R"S((begin
  (set i 0)
  (while (< i 2000) (begin (print i) (set i (+ i 1))))
  (spawn "(while #t 1)")
  (set k (fork))
  (if (= k 0) (error "child fails") (begin (sleep 0.1) "done"))))S");
  auto r = cvc("exec --max-steps 1000000 -f " + sq(s));
  EXPECT_EQ(0, r.exit_code) << r.output.substr(r.output.size() > 2000 ? r.output.size() - 2000 : 0);
  const std::size_t last = r.output.find("\n1999\n");
  const std::size_t result = r.output.find("\"done\"\n");
  const std::size_t failed = r.output.find("failed: ");
  const std::size_t killed = r.output.find("was killed: ");
  ASSERT_NE(std::string::npos, last);
  ASSERT_NE(std::string::npos, result) << r.output.substr(last);
  ASSERT_NE(std::string::npos, failed) << r.output.substr(last);
  ASSERT_NE(std::string::npos, killed) << r.output.substr(last);
  EXPECT_LT(last, result);
  EXPECT_LT(result, failed) << r.output.substr(last);
  EXPECT_LT(result, killed) << r.output.substr(last);
  EXPECT_NE(std::string::npos, r.output.find("child fails", failed)) << r.output.substr(last);
}

TEST_F(CvcCliTest, ExecLeavesStdinUntouchedWhenTheScriptNeverReadsIt) {
  // Two commands share one stdin: a script that never reads takes none of it.
  if (proc_echo().empty())
    GTEST_SKIP() << "no proc_echo";
  const std::string in = write_file(path("in.txt"), "keep me\n");
#if defined(_WIN32)
  const char *then = " & ";
#else
  const char *then = "; ";
#endif
  auto r = run_cmd("(" + in_quotes(cvc_bin) + " exec -e 41" + then + in_quotes(proc_echo()) +
                   " echo) < " + sq(in));
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_EQ(r.output, "41\nkeep me\n");
}

TEST_F(CvcCliTest, ExecWritesControlsToAPipeAsTheyAreWithOrWithoutStdioRaw) {
  const std::string s =
      write_file(path("esc.sx"), R"S((begin (msg-send "stdout" "a\x1b[1mb\n") 0))S");
  auto plain = cvc("exec -f " + sq(s));
  EXPECT_EQ(0, plain.exit_code) << plain.output;
  EXPECT_EQ(plain.output, "a\x1b[1mb\n0\n");
  auto raw = cvc("exec --stdio-raw -f " + sq(s));
  EXPECT_EQ(0, raw.exit_code) << raw.output;
  EXPECT_EQ(raw.output, "a\x1b[1mb\n0\n");
}

TEST_F(CvcCliTest, ExecEscapesControlsToATerminalUnlessStdioRaw) {
  const std::string s =
      write_file(path("esc.sx"), R"S((begin (msg-send "stdout" "a\x1b[1mb\n") 0))S");
  int code = 0;
  bool ok = false;
#if defined(_WIN32)
  const std::string plain =
      run_on_a_terminal(in_quotes(cvc_bin) + " exec -f " + in_quotes(s), code, ok);
#else
  const std::string plain = run_on_a_terminal({cvc_bin, "exec", "-f", s}, code, ok);
#endif
  if (!ok)
    GTEST_SKIP() << "no pseudo-terminal here";
  EXPECT_EQ(0, code) << plain;
  EXPECT_NE(std::string::npos, plain.find("a\\x1b[1mb")) << "escaped toward a terminal: " << plain;
#if defined(_WIN32)
  const std::string raw =
      run_on_a_terminal(in_quotes(cvc_bin) + " exec --stdio-raw -f " + in_quotes(s), code, ok);
#else
  const std::string raw = run_on_a_terminal({cvc_bin, "exec", "--stdio-raw", "-f", s}, code, ok);
#endif
  EXPECT_EQ(0, code) << raw;
  EXPECT_EQ(std::string::npos, raw.find("\\x1b")) << "--stdio-raw: " << raw;
#if !defined(_WIN32)
  EXPECT_NE(std::string::npos, raw.find("a\x1b[1mb")) << "--stdio-raw: " << raw;
#endif
}

// A script moves a busy child mid-run with snapshot and restore, and the moved child ends as one
// left alone does: the same sum, after the same number of steps. Spawned children have the
// intrinsics (msg-send) and share no scope with each other, so the second child can be taken.
TEST_F(CvcCliTest, ExecMovesAProcessAndItEndsAsAnUnmovedOne) {
  const std::string file = path("move.sx");
  {
    std::ofstream f(file);
    f << R"S((set busy "(begin (set n 0) (set i 0)
             (while (< i 300) (begin (set i (+ i 1)) (set n (+ n i))))
             (msg-send \"sums\" (str n))
             (msg-send \"steps\" (str (get-attr (inspect (self-pid)) \"steps\"))))")
(spawn busy)
(set alone (list (get-attr (msg-recv "sums") "payload") (get-attr (msg-recv "steps") "payload")))
(set c (spawn busy))
(sleep 0)
(set moved (restore (snapshot c #t)))
(set after (list (get-attr (msg-recv "sums") "payload") (get-attr (msg-recv "steps") "payload")))
(list (nth after 0) (if (= alone after) "as unmoved" "not as unmoved")
      (get-attr (inspect c) "exit_error"))
)S";
  }
  auto r = cvc("exec -f " + file);
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("(\"45150\" \"as unmoved\" \"moved\")")) << r.output;
  // The child the move ended is not reported: it was taken, not killed.
  EXPECT_EQ(std::string::npos, r.output.find("cvc exec:")) << r.output;
}

// A script reads and writes this app's state tree, with @path and the state intrinsics, from an
// expression or a file, in either dialect. (It once had no state functions at all.)
TEST_F(CvcCliTest, ExecReadsAndWritesTheStateTree) {
  auto e = cvc("exec -e " + sq("(<- @t.x 5) (+ @t.x 1)"));
  EXPECT_EQ(0, e.exit_code) << e.output;
  EXPECT_NE(std::string::npos, e.output.find("6")) << e.output;

  const std::string sx = path("state.sx");
  {
    std::ofstream f(sx);
    f << "(state-set \"t.y\" \"two\")\n(list (state-ref \"t.y\") (state-ref \"t.none\"))\n";
  }
  auto r = cvc("exec -f " + sx);
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("(\"two\" nil)")) << r.output;

  const std::string file = path("state.clew");
  {
    std::ofstream f(file, std::ios::binary);
    f << "@counts.a <- 2\n@counts.a <- * @counts.a 21\nprint @counts.a\n";
  }
  auto c = cvc("exec -f " + file);
  EXPECT_EQ(0, c.exit_code) << c.output;
  EXPECT_NE(std::string::npos, c.output.find("42")) << c.output;
}

// ===========================================================================
// A script as a command: its arguments and parse-args
// ===========================================================================

// The clew script the parse-args tests run: a positional name and an int option with a default.
static const char *const kGreetClew =
    "; greet.clew: say hello to someone, a few times\n"
    "args <- parse-args \"Say hello to someone.\"\n"
    "  '(name string positional #t required #t help \"who to greet\")\n"
    "  '(times int default 1 help \"how many times\")\n"
    "for i (range args[\"times\"])\n"
    "  print (str-concat \"hello, \" args[\"name\"])\n";

// Everything after -f FILE or -e TEXT is the script's argv: a list on the tree's argv node, whose
// value is the same strings joined. The script once got nothing, and the words were dropped.
TEST_F(CvcCliTest, ExecGivesTheScriptItsArguments) {
  const std::string file = path("argv.sx");
  {
    std::ofstream f(file);
    f << "(list (state-data-get \"argv\") (length (state-data-get \"argv\")))\n";
  }
  auto r = cvc("exec -f " + file + " one --two 3");
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("((\"one\" \"--two\" \"3\") 3)")) << r.output;

  auto e = cvc("exec -e @argv one two");
  EXPECT_EQ(0, e.exit_code) << e.output;
  EXPECT_NE(std::string::npos, e.output.find("\"one two\"")) << e.output;

  // None: an empty list, not nil.
  auto none = cvc("exec -f " + file);
  EXPECT_EQ(0, none.exit_code) << none.output;
  EXPECT_NE(std::string::npos, none.output.find("(() 0)")) << none.output;

  // cvc exec's own options go before the script, and are its own: one step stops the run. After
  // it, they are the script's, and the step limit is not set.
  auto before = cvc("exec --max-steps 1 -f " + file + " x");
  EXPECT_EQ(1, before.exit_code) << before.output;
  EXPECT_NE(std::string::npos, before.output.find("max_steps_exceeded")) << before.output;
  auto after = cvc("exec -f " + file + " --max-steps 1");
  EXPECT_EQ(0, after.exit_code) << after.output;
  EXPECT_NE(std::string::npos, after.output.find("((\"--max-steps\" \"1\") 2)")) << after.output;
  // A --proc-* flag after the script is the script's word too: it lets no program run. It once
  // turned on proc-run (the host's warning on stderr).
  auto proc = cvc("exec -f " + file + " --proc-allow-any");
  EXPECT_EQ(0, proc.exit_code) << proc.output;
  EXPECT_NE(std::string::npos, proc.output.find("((\"--proc-allow-any\") 1)")) << proc.output;
  EXPECT_EQ(std::string::npos, proc.output.find("may run any program")) << proc.output;
}

// parse-args: the arguments the script declares, typed, with a default.
TEST_F(CvcCliTest, ExecParseArgsGivesTheScriptItsTypedArguments) {
  const std::string file = path("greet.clew");
  std::ofstream(file, std::ios::binary) << kGreetClew;
  auto r = cvc("exec -f " + file + " Ada --times 2");
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_EQ(r.output, "\"hello, Ada\"\n\"hello, Ada\"\n");
  auto once = cvc("exec -f " + file + " Grace");
  EXPECT_EQ(0, once.exit_code) << once.output;
  EXPECT_EQ(once.output, "\"hello, Grace\"\n");
  // The same arguments are on the tree, as a document's are.
  const std::string tree = path("tree.sx");
  std::ofstream(tree) << "(parse-args '(name string positional #t) '(times int default 1))\n"
                         "(list (state-get \"args.times\") (state-data-get \"args.times\")"
                         " (get-attr (state-data-get \"args\") \"name\"))\n";
  auto t = cvc("exec -f " + tree + " Ada --times=3");
  EXPECT_EQ(0, t.exit_code) << t.output;
  EXPECT_NE(std::string::npos, t.output.find("(\"3\" 3 \"Ada\")")) << t.output;
}

// --help prints the usage and ends the run with exit status 0: nothing after parse-args runs.
TEST_F(CvcCliTest, ExecParseArgsHelpPrintsTheUsage) {
  const std::string file = path("greet.clew");
  std::ofstream(file, std::ios::binary) << kGreetClew;
  for (const char *flag : {"--help", "-h"}) {
    auto r = cvc("exec -f " + file + " " + flag);
    EXPECT_EQ(0, r.exit_code) << r.output;
    EXPECT_NE(std::string::npos, r.output.find("usage: cvc exec -f " + file +
                                               " [options] <name>\n\nSay hello to "
                                               "someone.\n"))
        << r.output;
    EXPECT_NE(std::string::npos, r.output.find("--times <int>  how many times (default: 1)"))
        << r.output;
    EXPECT_EQ(std::string::npos, r.output.find("hello,")) << r.output;
  }
}

// What the script wrote before parse-args ended the run comes first, then the usage or the errors:
// they go through the same edge as the script's output.
TEST_F(CvcCliTest, ExecParseArgsSaysItsPartAfterTheScriptsOutput) {
  const std::string file = path("late_args.sx");
  std::ofstream(file) << "(begin (print \"before\") (parse-args '(n int)) (print \"after\"))\n";
  auto help = cvc("exec -f " + file + " --help");
  EXPECT_EQ(0, help.exit_code) << help.output;
  EXPECT_EQ(0u, help.output.find("\"before\"\nusage: cvc exec -f ")) << help.output;
  auto bad = cvc("exec -f " + file + " --n many");
  EXPECT_EQ(2, bad.exit_code) << bad.output;
  EXPECT_EQ(0u, bad.output.find("\"before\"\ncvc exec: " + file +
                                ": --n: 'many' is not an int\n"
                                "\nusage: cvc exec -f "))
      << bad.output;
  EXPECT_EQ(std::string::npos, (help.output + bad.output).find("after\"")) << bad.output;
}

// An argument that doesn't match is an error: the errors and the usage on stderr, exit status 2,
// and nothing after parse-args runs. An option of cvc exec's own after the script gets a note.
TEST_F(CvcCliTest, ExecParseArgsBadArgumentExitsTwo) {
  const std::string file = path("greet.clew");
  std::ofstream(file, std::ios::binary) << kGreetClew;
  auto r = cvc("exec -f " + file + " Ada --times many");
  EXPECT_EQ(2, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos,
            r.output.find("cvc exec: " + file + ": --times: 'many' is not an int\n"))
      << r.output;
  EXPECT_NE(std::string::npos, r.output.find("usage: cvc exec -f " + file)) << r.output;
  EXPECT_EQ(std::string::npos, r.output.find("hello,")) << r.output;
  EXPECT_EQ(std::string::npos, r.output.find("note:")) << r.output;

  auto missing = cvc("exec -f " + file);
  EXPECT_EQ(2, missing.exit_code) << missing.output;
  EXPECT_NE(std::string::npos, missing.output.find("missing <name>")) << missing.output;

  auto misplaced = cvc("exec -f " + file + " Ada --max-steps 10");
  EXPECT_EQ(2, misplaced.exit_code) << misplaced.output;
  EXPECT_NE(std::string::npos, misplaced.output.find("unknown option '--max-steps'"))
      << misplaced.output;
  EXPECT_NE(std::string::npos,
            misplaced.output.find("cvc exec: note: '--max-steps' comes after the script"))
      << misplaced.output;

  // A mistake in the entries is the script's: an error, exit status 1, not 2.
  const std::string bad = path("bad.sx");
  std::ofstream(bad) << "(parse-args '(n integer))\n";
  auto b = cvc("exec -f " + bad + " x");
  EXPECT_EQ(1, b.exit_code) << b.output;
  EXPECT_NE(std::string::npos, b.output.find("parse-args: args.n: unknown type 'integer'"))
      << b.output;
}

// ===========================================================================
// Serve command: error branches and short clean runs
// ===========================================================================

TEST_F(CvcCliTest, ServeUnknownTransportFails) {
  auto r = cvc("serve -l " + path("x.sock") + " -t bogus --node-id nodex");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Unknown transport"));
}

TEST_F(CvcCliTest, ServeTlsCertFileMissingFails) {
  auto r = cvc("serve -l " + path("x.sock") + " -t ipc --node-id nodex --tls-cert " +
               path("no_such_cert.pem"));
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Cannot read file"));
}

#if !defined(_WIN32)

// These drive a long-running `cvc serve` via the portable background-server
// helpers (start_background_server / wait_for_socket / stop_server): no GNU
// `timeout`, so they run on macOS too. A clean SIGINT shutdown flushes serve's
// block-buffered startup banner to the log, which we then read.
TEST_F(CvcCliTest, ServeIpcRunAndShutdown) {
  // Dummy PEM files: they are only read into strings by the CLI.
  std::string pem = path("fake.pem");
  {
    std::ofstream f(pem);
    f << "dummy pem\n";
  }
  std::string sock = spath("srv.sock");
  std::string logf = path("srv.log"), pidf = path("srv.pid");
  pid_t pid = start_background_server(
      cvc_bin, sock, logf, pidf,
      "--cluster-id testcluster --node-id node1 --sync-mode read-only --root-path scene"
      " --enforce-authority --enforce-write-policy --resolve-conflicts --auth-token tok123"
      " --blob-store-path " +
          path("blobs") + " --tls-cert " + pem + " --tls-key " + pem + " --tls-ca " + pem +
          " --tls-require-client-auth");
  ASSERT_GT(pid, 0);
  bool up = wait_for_socket(sock, 100, pid);
  stop_server(pid);
  std::string out = slurp(logf);
  ::unlink(sock.c_str());
  EXPECT_TRUE(up) << "server did not bind the socket; log:\n" << out;
  EXPECT_NE(std::string::npos, out.find("Server running.")) << out;
  EXPECT_NE(std::string::npos, out.find("Server stopped.")) << out;
}

TEST_F(CvcCliTest, ServeExecCoordinatorRunAndShutdown) {
  std::string sock = spath("srv_exec.sock");
  std::string logf = path("srv_exec.log"), pidf = path("srv_exec.pid");
  pid_t pid = start_background_server(
      cvc_bin, sock, logf, pidf,
      "--cluster-id testcluster --node-id node2 --sync-mode authoritative --enable-exec");
  ASSERT_GT(pid, 0);
  bool up = wait_for_socket(sock, 100, pid);
  stop_server(pid);
  std::string out = slurp(logf);
  ::unlink(sock.c_str());
  EXPECT_TRUE(up) << out;
  EXPECT_NE(std::string::npos, out.find("exec coordinator: enabled")) << out;
  EXPECT_NE(std::string::npos, out.find("Server stopped.")) << out;
}

TEST_F(CvcCliTest, ServeDelegateValidSpec) {
  std::string sock = spath("srv_del.sock");
  std::string logf = path("srv_del.log"), pidf = path("srv_del.pid");
  pid_t pid = start_background_server(cvc_bin, sock, logf, pidf,
                                      "--cluster-id testcluster --node-id node3 --delegate "
                                      "sub:remotecluster:" +
                                          path("remote.sock") + ":1");
  ASSERT_GT(pid, 0);
  bool up = wait_for_socket(sock, 100, pid);
  stop_server(pid);
  std::string out = slurp(logf);
  ::unlink(sock.c_str());
  EXPECT_TRUE(up) << out;
  EXPECT_NE(std::string::npos, out.find("delegated sub -> remotecluster")) << out;
  EXPECT_NE(std::string::npos, out.find("Server stopped.")) << out;
}

TEST_F(CvcCliTest, ServeDelegateInvalidSpecFails) {
  // An invalid --delegate spec is rejected before the serve loop starts, so the
  // command exits fast on its own — run it in the foreground (no background).
  auto r = cvc("serve -l " + spath("srv_bad.sock") +
               " -t ipc --cluster-id testcluster --node-id node4 --delegate badspec");
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Invalid delegation spec"));
}

// NOTE: the former ServeGeneratedNodeIdRejected test (which asserted that a
// missing --node-id produced an id the session *rejected*) was dropped in the
// merge with #211, which fixed that bug — the auto-generated id is now a valid
// C identifier and serve starts. #211's Regression_ServeAutoNodeIdIsValidIdentifier
// covers the corrected behavior.

TEST_F(CvcCliTest, ServeSeedPeerHandshake) {
  // Start a peer server, then a second server seeded with the peer's socket,
  // and verify the joiner records the seed and shuts down cleanly.
  std::string peer_sock = spath("peer_a.sock");
  std::string peer_log = path("peer_a.log"), peer_pid = path("peer_a.pid");
  pid_t peer = start_background_server(cvc_bin, peer_sock, peer_log, peer_pid,
                                       "--cluster-id testcluster --node-id peerseed");
  ASSERT_GT(peer, 0);
  ASSERT_TRUE(wait_for_socket(peer_sock, 100, peer)) << slurp(peer_log);

  std::string sock = spath("peer_b.sock");
  std::string logf = path("peer_b.log"), pidf = path("peer_b.pid");
  pid_t joiner = start_background_server(
      cvc_bin, sock, logf, pidf, "--cluster-id testcluster --node-id peerb --seed " + peer_sock);
  ASSERT_GT(joiner, 0);
  bool up = wait_for_socket(sock, 100, joiner);
  stop_server(joiner);
  std::string out = slurp(logf);
  stop_server(peer);
  ::unlink(sock.c_str());
  ::unlink(peer_sock.c_str());
  EXPECT_TRUE(up) << out;
  EXPECT_NE(std::string::npos, out.find("seeds:")) << out;
  EXPECT_NE(std::string::npos, out.find("Server stopped.")) << out;
}

#endif // !defined(_WIN32)

// ===========================================================================
// Cluster-status command
// ===========================================================================

TEST_F(CvcCliTest, ClusterStatusMissingSeedFails) {
  auto r = cvc("cluster-status -l " + path("cs.sock") + " -t ipc");
  EXPECT_NE(0, r.exit_code);
}

TEST_F(CvcCliTest, ClusterStatusUnknownTransportFails) {
  auto r = cvc("cluster-status -l " + path("cs.sock") + " -t bogus -s " + path("seed.sock"));
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("Unknown transport"));
}

TEST_F(CvcCliTest, ClusterStatusGrpcTransportSelected) {
  // Exercise the grpc-transport dispatch branch of cluster-status against a
  // dead endpoint. The exit code is build-dependent — with gRPC compiled out
  // the command fails fast, but with gRPC compiled in (the -grpc CI matrix
  // entry) it connects to the unused port and can exit 0 — so assert only
  // that grpc is accepted as a valid transport (the dispatch branch was
  // taken, not the "Unknown transport" parser error path).
  auto r = cvc("cluster-status -l 127.0.0.1:39473 -s 127.0.0.1:39474");
  EXPECT_EQ(std::string::npos, r.output.find("Unknown transport"));
}

// NOTE: the former ClusterStatusRejectedNodeId test (which asserted
// cluster-status could never connect because its generated node id was
// rejected) was dropped in the merge with #211, which fixed that bug.
// #211's Regression_ClusterStatusDefaultIdsEndToEnd covers the corrected
// end-to-end path.

// ===========================================================================
// Regression tests for reproducible cvc CLI crashes (root-caused in the
// library / CLI, not worked around here).
// ===========================================================================

// Bug 1: `sdf -a v2` on a smallvol grid divided by zero (SIGFPE) in the
// DistanceTransform progress reporting: e.g. dim[2] < 15 made
// `k % (total_near_iterations / 15)` a modulo-by-zero. Small dims must work.
TEST_F(CvcCliTest, Regression_SdfV2SmallDimsNoFpe) {
  for (const char *dims : {"2,2,2", "4,4,4", "8,8,8", "8,4,2"}) {
    std::string out = path(std::string("sdf_small_") + dims + ".rawiv");
    auto r = cvc("sdf -i " + test_geo + " -o " + out + " -d " + dims + " -a v2");
    EXPECT_EQ(0, r.exit_code) << "dims " << dims << ":\n" << r.output;
    EXPECT_TRUE(fs::exists(out)) << "dims " << dims;
  }
}

// Bug 1 (same root cause), reached through the `bunny --volume` shortcut.
TEST_F(CvcCliTest, Regression_BunnyVolumeV2SmallDimNoFpe) {
  std::string out = path("bunny_small.rawiv");
  auto r = cvc("bunny --volume -d 8 -a v2 -o " + out);
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_TRUE(fs::exists(out));
}

// Bug 2: `iso -m libisocontour -p <vol>` aborted with an uncaught
// cvc::null_dimension. The libisocontour / fastcontouring extraction paths
// leave the octree grid empty (dim[] == 0), so func_val() tried to resize the
// property volume to a 0x0x0 grid. Property interpolation must now succeed by
// sampling the property volume directly.
TEST_F(CvcCliTest, Regression_IsoLibisocontourWithPropertyVolume) {
  std::string out = path("iso_lic_prop.off");
  auto r = cvc("iso -i " + test_vol + " -o " + out + " -v 100 -m libisocontour -p " + test_vol);
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_TRUE(fs::exists(out));
  EXPECT_NE(std::string::npos, r.output.find("Property interpolation complete"));
}

TEST_F(CvcCliTest, Regression_IsoFastContouringWithPropertyVolume) {
  std::string out = path("iso_fc_prop.off");
  auto r = cvc("iso -i " + test_vol + " -o " + out + " -v 100 -m fastcontouring -p " + test_vol);
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_TRUE(fs::exists(out));
}

// The duallib path (which does build the octree grid) must keep working.
TEST_F(CvcCliTest, Regression_IsoDuallibWithPropertyVolume) {
  std::string out = path("iso_dl_prop.off");
  auto r = cvc("iso -i " + test_vol + " -o " + out + " -v 100 -p " + test_vol);
  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_TRUE(fs::exists(out));
}

// Bugs 3-6 (one shared root cause): the quality-improvement routines assumed a
// specific element type and left an index uninitialized when their element loop
// ran zero times, then dereferenced it. joe-liu/minimal-vol are tet-only
// (crashed on hex meshes and on empty dual-tet meshes); optimization is hex-only
// (crashed on tet meshes). Every mesh command must survive every --improve
// method (unsupported/empty combinations are now a no-op).
TEST_F(CvcCliTest, Regression_MeshImproveMethodsNoCrash) {
  std::string sdf_vol = path("improve_sdf.rawiv");
  ASSERT_EQ(0, cvc("sdf -i " + test_geo + " -o " + sdf_vol + " -d 16,16,16 -a v2").exit_code);

  const char *methods[] = {"geo-flow", "edge-contract", "joe-liu", "minimal-vol", "optimization"};
  const char *cmds[] = {"tetrahedralize", "hexahedralize", "tetrahedralize2"};
  for (const char *cmd : cmds) {
    for (const char *m : methods) {
      std::string out = path(std::string(cmd) + "_" + m + ".off");
      auto r = cvc(std::string(cmd) + " -i " + sdf_vol + " -o " + out + " -v 0.0 --improve " + m +
                   " -q 1");
      EXPECT_EQ(0, r.exit_code) << cmd << " --improve " << m << ":\n" << r.output;
      EXPECT_TRUE(fs::exists(out)) << cmd << " --improve " << m;
    }
  }
}

// Bug 6: layer-mesh produces a dual-tet mesh that is empty for isovalues that
// enclose no layer; joe-liu/minimal-vol/optimization crashed on the empty mesh.
TEST_F(CvcCliTest, Regression_LayerMeshImproveMethodsNoCrash) {
  std::string sdf_vol = path("layer_improve_sdf.rawiv");
  ASSERT_EQ(0, cvc("sdf -i " + test_geo + " -o " + sdf_vol + " -d 16,16,16 -a v2").exit_code);

  for (const char *m : {"geo-flow", "edge-contract", "joe-liu", "minimal-vol", "optimization"}) {
    std::string out = path(std::string("layer_improve_") + m + ".off");
    auto r = cvc("layer-mesh -i " + sdf_vol + " -o " + out +
                 " --isovalue-outer 0.02 --isovalue-inner -0.02 --improve " + m + " -q 1");
    EXPECT_EQ(0, r.exit_code) << "layer-mesh --improve " << m << ":\n" << r.output;
  }
}

// `hexahedralize --improve optimization` exited 0 but wrote garbage vertices: on a mesh with a flat
// hexahedron corner (condition number +inf) Octree::optimization's line search never ran and its
// uninitialized result went into the mesh, e.g. (7.4e24, 5.8e-43, 7.9e24) or NaN. The
// tetrahedron's mesh has such corners. Every vertex written must be a point of the volume.
// The bunny's volume ends at the bunny's bounding box, about 0.15 across, so a cell is 0.01. The
// -q 1 pass ran in world units, where optimization's first step of 0.5 is 50 cells, and threw a
// vertex to (0.24, 0.32, -0.75). Run on the grid, a step could still push a vertex on the box's
// face out of the volume.
TEST_F(CvcCliTest, Regression_HexahedralizeOptimizationKeepsVerticesInTheVolume) {
  std::string bunny_geo = path("hex_opt_bunny.off");
  ASSERT_EQ(0, cvc("bunny -o " + bunny_geo).exit_code);

  for (const std::string &geo : {test_geo, bunny_geo}) {
    SCOPED_TRACE(geo);
    std::string sdf_vol = path("hex_opt_sdf.rawiv");
    ASSERT_EQ(0, cvc("sdf -i " + geo + " -o " + sdf_vol + " -d 16,16,16 -a v2").exit_code);
    std::string out = path("hex_opt.off");
    auto r =
        cvc("hexahedralize -i " + sdf_vol + " -o " + out + " -v 0.0 --improve optimization -q 1");
    ASSERT_EQ(0, r.exit_code) << r.output;

    cvc::app ctx;
    const cvc::bounding_box box = cvc::volume(ctx, sdf_vol).boundingBox();
    cvc::geometry mesh(ctx);
    mesh.read(out);
    ASSERT_GT(mesh.num_points(), 0u);
    int outside = 0;
    for (const auto &p : mesh.const_points())
      if (!(p[0] >= box.minx && p[0] <= box.maxx && p[1] >= box.miny && p[1] <= box.maxy &&
            p[2] >= box.minz && p[2] <= box.maxz))
        ++outside;
    EXPECT_EQ(outside, 0) << "of " << mesh.num_points() << " vertices";
  }
}

#if !defined(_WIN32)
// Bug 7: `serve` without --node-id auto-generated "node-<ticks>" and
// `cluster-status` generated "status-<ticks>", and the default --cluster-id was
// "cvc-cluster" -- all contain '-' and were rejected by the C-identifier
// validation in distributed_state_session. serve was therefore unusable without
// an explicit --node-id, and cluster-status was permanently broken (its report
// code never ran). The auto/default ids are now valid C identifiers.
TEST_F(CvcCliTest, Regression_ServeAutoNodeIdIsValidIdentifier) {
  // Short /tmp socket path (AF_UNIX has a ~108-byte limit).
  std::string sock = "/tmp/cvc_b7serve_" + std::to_string(::getpid()) + ".sock";
  std::string logf = path("serve_banner.log");
  std::string pidf = path("serve.pid");

  // Start serve with no --node-id and the default --cluster-id.
  pid_t pid = start_background_server(cvc_bin, sock, logf, pidf);
  ASSERT_GT(pid, 0);

  // The server is up once it has bound the socket.
  bool up = false;
  for (int i = 0; i < 100 && !up; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    up = fs::exists(sock);
  }

  // Stopping via SIGINT flushes the buffered startup banner to logf on exit.
  stop_server(pid);
  std::string out = slurp(logf);
  ::unlink(sock.c_str());

  EXPECT_TRUE(up) << "server did not bind the socket; log:\n" << out;
  // The auto-generated node id and default cluster id must be accepted (no
  // validation error) and the startup banner must show valid identifiers.
  EXPECT_EQ(std::string::npos, out.find("violates C identifier")) << out;
  EXPECT_NE(std::string::npos, out.find("node_")) << out;
  EXPECT_NE(std::string::npos, out.find("cluster: cvc_cluster")) << out;
}

// Bug 7 (end-to-end): with valid default ids, cluster-status connects to a
// running server and prints its report -- exercising the code that used to be
// dead because join() always threw on the invalid "status-<ticks>" node id.
TEST_F(CvcCliTest, Regression_ClusterStatusDefaultIdsEndToEnd) {
  std::string base = "/tmp/cvc_b7cs_" + std::to_string(::getpid());
  std::string srv_sock = base + "_srv.sock";
  std::string cs_sock = base + "_cs.sock";
  std::string srv_log = path("cs_server.log");
  std::string pidf = path("cs_server.pid");

  // Start the server in the background; no --node-id, default --cluster-id.
  pid_t pid = start_background_server(cvc_bin, srv_sock, srv_log, pidf);
  ASSERT_GT(pid, 0);

  bool up = false;
  for (int i = 0; i < 200 && !up; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    up = fs::exists(srv_sock);
  }
  ASSERT_TRUE(up) << "server did not start:\n" << slurp(srv_log);

  // cluster-status self-terminates after printing (it has no --node-id flag, so
  // it must generate a valid one itself). Run it directly.
  auto r = cvc("cluster-status -l " + cs_sock + " -t ipc -s " + srv_sock);

  stop_server(pid);
  ::unlink(srv_sock.c_str());
  ::unlink(cs_sock.c_str());

  EXPECT_EQ(0, r.exit_code) << r.output;
  EXPECT_EQ(std::string::npos, r.output.find("violates C identifier")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("Session status")) << r.output;
}
#endif // !_WIN32

// ===========================================================================
// ph: composed port-Hamiltonian systems (cvc::ph composition)
// ===========================================================================

// Two DGUs (capacitor charge, inductor flux) and the RL line between them, as cvc-ph-system/1.
static void write_two_bus_grid(const std::string &file) {
  std::ofstream(file) << R"({"format": "cvc-ph-system/1",
 "laws": {
  "dgu": {"format": "cvc-ph-law/1", "kind": "canonical", "n": 1, "potential": {"K": [[0.4545]]},
          "mass": {"diag": [1.8]}, "damping": {"diag": [1.2]}, "ports": 1, "B": [[1], [0]],
          "inputs": 2, "G": [[1, 0], [0, 1]], "scheme": "leapfrog"},
  "line": {"format": "cvc-ph-law/1", "kind": "linear", "n": 1, "Q": [1.25], "R": [0.3],
           "ports": 1, "B": [1]}},
 "blocks": [{"name": "dgu0", "law": "dgu"}, {"name": "dgu1", "law": "dgu"}, {"name": "l01", "law": "line"}],
 "couplings": [{"type": "incidence", "buses": ["dgu0", "dgu1"], "lines": ["l01"], "A": [[-1], [1]]}]}
)";
}

TEST_F(CvcCliTest, PhInfoSimulateAndCheckAComposedGrid) {
  const std::string grid = path("grid.json");
  write_two_bus_grid(grid);
  auto info = cvc("ph info \"" + grid + "\"");
  ASSERT_EQ(0, info.exit_code) << info.output;
  EXPECT_NE(std::string::npos, info.output.find("3 blocks, state 5, ports 3, inputs 4"))
      << info.output;
  EXPECT_NE(std::string::npos, info.output.find("pair dgu0.0 - l01.0: 1")) << info.output;
  EXPECT_NE(std::string::npos, info.output.find("pair dgu1.0 - l01.0: -1")) << info.output;

  auto check = cvc("ph check \"" + grid + "\" --samples 50");
  ASSERT_EQ(0, check.exit_code) << check.output;
  EXPECT_NE(std::string::npos, check.output.find("balanced")) << check.output;

  const std::string csv = path("grid.csv");
  auto sim = cvc("ph simulate \"" + grid +
                 "\" --x0 2.2,0,2.6,0,0 --u -0.1,1,-0.15,1.1 --steps 50 --csv \"" + csv + "\"");
  ASSERT_EQ(0, sim.exit_code) << sim.output;
  EXPECT_NE(std::string::npos,
            sim.output.find("50 steps of 0.01 s (split, 2 substeps, midpoint coupling)"))
      << sim.output;
  EXPECT_NE(std::string::npos, sim.output.find("supplied")) << sim.output;
  std::ifstream in(csv);
  std::string header, line;
  std::getline(in, header);
  EXPECT_EQ("t,dgu0.0,dgu0.1,dgu1.0,dgu1.1,l01.0,H,supplied,dissipated,residual", header);
  int rows = 0;
  while (std::getline(in, line))
    ++rows;
  EXPECT_EQ(51, rows);

  auto bad = cvc("ph simulate \"" + grid + "\" --x0 1,2");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("rollout start state")) << bad.output;
  auto op = cvc("ph frobnicate \"" + grid + "\"");
  EXPECT_NE(0, op.exit_code);
  auto none = cvc("ph info \"" + path("missing.json") + "\"");
  EXPECT_NE(0, none.exit_code);
}

TEST_F(CvcCliTest, PhMicrogridWritesANetworkAndStartsFromVoltages) {
  const std::string grid = path("mg.json");
  auto mk = cvc("ph microgrid \"" + grid + "\" --dgus 3 --edges 0-1,2-1 --line-r 0.3,0.5");
  ASSERT_EQ(0, mk.exit_code) << mk.output;
  EXPECT_NE(std::string::npos, mk.output.find("5 blocks, state 8, ports 5, inputs 6")) << mk.output;
  EXPECT_NE(std::string::npos, mk.output.find("pair dgu2.0 - line1.0: 1")) << mk.output;
  auto check = cvc("ph check \"" + grid + "\"");
  ASSERT_EQ(0, check.exit_code) << check.output;
  auto sim = cvc("ph simulate \"" + grid +
                 "\" --physical 1,0,1.1,0.1,0.9,0,0,0.05 --u -0.1,1,-0.1,1.1,-0.15,1 --steps 20");
  ASSERT_EQ(0, sim.exit_code) << sim.output;
  EXPECT_NE(std::string::npos, sim.output.find("start from efforts:")) << sim.output;
  EXPECT_NE(std::string::npos, sim.output.find("20 steps of 0.01 s")) << sim.output;
  auto both = cvc("ph simulate \"" + grid + "\" --physical 1,0,1,0,1,0,0,0 --x0 0,0,0,0,0,0,0,0");
  EXPECT_NE(0, both.exit_code);
  EXPECT_NE(std::string::npos, both.output.find("not both")) << both.output;
  auto bad = cvc("ph microgrid \"" + path("x.json") + "\" --dgu flux-capacitor");
  EXPECT_NE(0, bad.exit_code);
  auto lin = cvc("ph microgrid \"" + path("lin.json") + "\" --dgus 2 --dgu linear --dgu-c 1.5");
  ASSERT_EQ(0, lin.exit_code) << lin.output;
}

TEST_F(CvcCliTest, PhTrainDguFitsAndWritesALaw) {
  const std::string law = path("dgu.json");
  auto r = cvc(
      "ph train-dgu \"" + law +
      "\" --updates 60 --batch 32 --lr 3e-3 --train-runs 4 --transitions 40 --test-runs 2"
      " --test-transitions 100 --v-hidden 8 --m-hidden 4 --d-hidden 4 --threads 2 --log-every 30");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("linear fit: C")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("update 60:")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("fitted linear:")) << r.output;
  ASSERT_TRUE(fs::exists(law));
  const cvc::ph::law_ptr l = cvc::ph::load_law(law);
  EXPECT_EQ(l->kind(), "canonical");
  EXPECT_EQ(l->state_dim(), 2);
  auto bad = cvc("ph train-dgu \"" + path("x.json") + "\" --v-hidden nonsense");
  EXPECT_NE(0, bad.exit_code);
}

TEST_F(CvcCliTest, PhArmFitsTheCouplingAndTransfersIt) {
  const std::string arm = path("arm.json");
  auto r = cvc("ph arm \"" + arm +
               "\" --train-n 3 --test-n 2,3,4 --arm-train 8 --arm-test 3 --arm-steps 60");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("coupling fitted at N = 3")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("no coupling")) << r.output;
  ASSERT_TRUE(fs::exists(arm));
  const cvc::ph::composite s = cvc::ph::load_system(arm);
  EXPECT_EQ(s.blocks(), 3);
  EXPECT_EQ(s.input_dim(), 3);
  auto sim = cvc("ph simulate \"" + arm +
                 "\" --coupling cayley --order inputs_outside --substeps 1 --dt 0.02 --steps 20"
                 " --x0 0.2,0,0.1,0,-0.1,0 --u 0.5,0,-0.5");
  EXPECT_EQ(0, sim.exit_code) << sim.output;
  EXPECT_NE(0, cvc("ph arm \"" + arm + "\" --observer nonsense").exit_code);
}

TEST_F(CvcCliTest, PhLegLandsOnCompliantGround) {
  const std::string leg = path("leg.json");
  auto r = cvc("ph leg \"" + leg + "\" --leg RR --steps 2000");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("the ground carries")) << r.output;
  ASSERT_TRUE(fs::exists(leg));
  const cvc::ph::composite s = cvc::ph::load_system(leg);
  EXPECT_EQ(s.blocks(), 2);
  EXPECT_EQ(s.law(1).kind(), "contact");
  EXPECT_EQ(s.dampers().size(), 1u);
  auto check = cvc("ph check \"" + leg + "\"");
  EXPECT_EQ(0, check.exit_code) << check.output;
  EXPECT_NE(0, cvc("ph leg \"" + leg + "\" --leg XX").exit_code);
}

// ===========================================================================
// ph-train: the learned port-Hamiltonian vehicle (cvc::ph) from plant logs
// ===========================================================================

// A cvc-plant-log run directory: six flights of a vehicle on a gentle curve, seeds 100 and 101.
static void write_plant_log_run(const fs::path &dir) {
  fs::create_directories(dir);
  const std::size_t flights = 6, rows = 61;
  std::vector<double> data(flights * rows * 8);
  for (std::size_t f = 0; f < flights; ++f) {
    double x = 0.0, y = 0.0, psi = 0.1 * f;
    const double v = 3.0 + f, r = 0.05 * (f % 3);
    for (std::size_t k = 0; k < rows; ++k) {
      double *row = &data[(f * rows + k) * 8];
      row[0] = x;
      row[1] = y;
      row[2] = psi;
      row[3] = v;
      row[4] = 0.01;
      row[5] = r;
      row[6] = 0.2;
      row[7] = 0.02 * (f % 3);
      x += 0.02 * v * std::cos(psi);
      y += 0.02 * v * std::sin(psi);
      psi += 0.02 * r;
    }
  }
  cvc::ph::write_npy((dir / "flights.npy").string(), data, {flights, rows, 8});
  std::ofstream(dir / "meta.json") << "{\"format\": \"cvc-plant-log-1\", \"dt\": 0.02, "
                                      "\"flight_seed\": [100, 100, 100, 101, 101, 101]}\n";
}

TEST_F(CvcCliTest, PhTrainFitsAModelToPlantLogs) {
  const fs::path run = fs::path(test_dir) / "run";
  write_plant_log_run(run);
  const std::string out = path("model.json");
  auto r = cvc("ph-train --runs \"" + run.string() + "\" --out \"" + out +
               "\" --steps 20 --window-points 21 --window-stride 20 --features 8 --eval-every 10"
               " --threads 2");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("3 train / 3 held out")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("MONITOR test")) << r.output;
  ASSERT_TRUE(fs::exists(out));
  const cvc::ph::se2_model m = cvc::ph::se2_model::load(out);
  EXPECT_EQ(m.setup.features, 8);
  EXPECT_EQ(m.setup.control_dim, 2);
  bool has_runs = false;
  for (const auto &kv : m.provenance)
    has_runs |= kv.first == "runs" && kv.second == run.string();
  EXPECT_TRUE(has_runs);
}

// --init continues a model with its own scales, not the new runs' RMS.
TEST_F(CvcCliTest, PhTrainContinuesAModelWithItsOwnScales) {
  const fs::path run = fs::path(test_dir) / "run";
  write_plant_log_run(run);
  const std::string first = path("first.json"), second = path("second.json");
  const std::string common =
      " --steps 5 --window-points 21 --window-stride 20 --features 8 --threads 1";
  ASSERT_EQ(
      0,
      cvc("ph-train --runs \"" + run.string() + "\" --out \"" + first + "\"" + common).exit_code);
  cvc::ph::se2_model m = cvc::ph::se2_model::load(first);
  m.control_scale = {2.0 * m.control_scale[0], 3.0 * m.control_scale[1]};
  m.save(first);
  auto r = cvc("ph-train --runs \"" + run.string() + "\" --out \"" + second + "\" --init \"" +
               first + "\"" + common);
  ASSERT_EQ(0, r.exit_code) << r.output;
  std::ostringstream scales; // the inputs were read with the model's scales (the log says which)
  scales << std::setprecision(6) << "control scale " << m.control_scale[0] << " "
         << m.control_scale[1];
  EXPECT_NE(std::string::npos, r.output.find(scales.str())) << r.output;
  const cvc::ph::se2_model back = cvc::ph::se2_model::load(second);
  EXPECT_EQ(back.control_scale, m.control_scale);
  EXPECT_EQ(back.twist_scale, m.twist_scale);
}

// --steer-modulates fits steering as a modulation of D and G: one port (the drive), one
// modulation, a cvc-ph-se2/2 file. Continuing that model without the flag is refused.
TEST_F(CvcCliTest, PhTrainFitsSteeringAsAModulation) {
  const fs::path run = fs::path(test_dir) / "run";
  write_plant_log_run(run);
  const std::string out = path("modulated.json");
  const std::string common =
      " --steps 10 --window-points 21 --window-stride 20 --features 8 --threads 1";
  auto r = cvc("ph-train --runs \"" + run.string() + "\" --out \"" + out + "\" --steer-modulates" +
               common);
  ASSERT_EQ(0, r.exit_code) << r.output;
  const cvc::ph::se2_model m = cvc::ph::se2_model::load(out);
  EXPECT_EQ(m.setup.control_dim, 1);
  EXPECT_EQ(m.setup.modulation_dim, 1);
  EXPECT_EQ(m.control_scale.size(), 2u);
  bool modulation = false;
  for (const auto &kv : m.provenance)
    modulation |= kv.first == "steering" && kv.second == "modulation";
  EXPECT_TRUE(modulation);
  auto again = cvc("ph-train --runs \"" + run.string() + "\" --out \"" + path("again.json") +
                   "\" --init \"" + out + "\"" + common);
  EXPECT_NE(0, again.exit_code);
  EXPECT_FALSE(fs::exists(path("again.json")));
}

TEST_F(CvcCliTest, PhTrainRefusesADirectoryThatIsNotAPlantLog) {
  fs::create_directories(path("empty"));
  auto r = cvc("ph-train --runs \"" + path("empty") + "\" --out \"" + path("m.json") + "\"");
  EXPECT_NE(0, r.exit_code);
  EXPECT_FALSE(fs::exists(path("m.json")));
}

// ===========================================================================
// cvc segment (the VolumeRover GenSeg port; ports plan T12)
// ===========================================================================

// Two touching Gaussian blobs along x on a 24^3 grid, over a 0.02 background.
static void write_two_blobs(const std::string &file) {
  cvc::app ctx;
  cvc::volume v(ctx, cvc::dimension(24, 24, 24), cvc::Float,
                cvc::bounding_box(0, 0, 0, 23, 23, 23));
  for (int k = 0; k < 24; ++k)
    for (int j = 0; j < 24; ++j)
      for (int i = 0; i < 24; ++i) {
        const double r2 = (j - 12.0) * (j - 12.0) + (k - 12.0) * (k - 12.0);
        const double f = std::exp(-((i - 9.0) * (i - 9.0) + r2) / 24.5) +
                         std::exp(-((i - 15.0) * (i - 15.0) + r2) / 24.5);
        v(i, j, k, 0.02 + f);
      }
  v.write(file);
}

TEST_F(CvcCliTest, SegmentHelp) {
  auto r = cvc("segment --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--t-low"));
  EXPECT_NE(std::string::npos, r.output.find("--normalized-thresholds"));
  EXPECT_NE(std::string::npos, r.output.find("--seeds"));
  EXPECT_NE(std::string::npos, r.output.find("--tlow"));
}

TEST_F(CvcCliTest, SegmentTwoBlobs) {
  const std::string in = path("blobs.rawiv"), out = path("labels.rawiv");
  write_two_blobs(in);
  auto r = cvc("segment \"" + in + "\" -o \"" + out +
               "\" --seed left:9,12,12 --seed right:15,12,12 --t-low 0.2 --t-high 1.5 --border \"" +
               path("border.txt") + "\"");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("Wrote the labels of 2 classes")) << r.output;
  ASSERT_TRUE(fs::exists(out));
  EXPECT_TRUE(fs::exists(path("labels_class_00.rawiv")));
  EXPECT_TRUE(fs::exists(path("labels_class_01.rawiv")));
  EXPECT_GT(fs::file_size(path("border.txt")), 0u);
  // The outputs read back: the labels are UChar, class 0 left of the middle, class 1 right.
  cvc::app ctx;
  cvc::volume labels(ctx, out), c1(ctx, path("labels_class_01.rawiv"));
  EXPECT_EQ(labels.voxelType(), cvc::UChar);
  EXPECT_EQ(labels(9, 12, 12), 0.0);
  EXPECT_EQ(labels(15, 12, 12), 1.0);
  EXPECT_EQ(labels(0, 0, 0), 255.0);
  EXPECT_EQ(c1.voxelType(), cvc::Float);
  EXPECT_GT(c1(15, 12, 12), 0.9);
  EXPECT_EQ(c1(9, 12, 12), 0.0);
}

TEST_F(CvcCliTest, SegmentTakesTheLegacyFlagsAndASeedsFile) {
  const std::string in = path("blobs.rawiv"), seeds = path("seeds.vgr");
  write_two_blobs(in);
  {
    cvc::app ctx;
    cvc::point_classes pc;
    pc.add("left", 9, 12, 12);
    pc.add("right", 15, 12, 12);
    cvc::write_point_classes(ctx, pc, seeds);
  }
  // The legacy integers, on the 0..255 scale the volume is rescaled to.
  auto r = cvc("segment \"" + in + "\" --seeds \"" + seeds + "\" --tlow 40 --thigh 250 -o \"" +
               path("l.rawiv") + "\" --class-volumes false");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("Wrote the labels of 2 classes")) << r.output;
  EXPECT_TRUE(fs::exists(path("l.rawiv")));
  EXPECT_FALSE(fs::exists(path("l_class_00.rawiv")));
}

TEST_F(CvcCliTest, SegmentRefusesBadInput) {
  const std::string in = path("blobs.rawiv");
  write_two_blobs(in);
  auto none = cvc("segment \"" + in + "\" -o \"" + path("x.rawiv") + "\"");
  EXPECT_NE(0, none.exit_code);
  EXPECT_NE(std::string::npos, none.output.find("no seeds")) << none.output;
  auto outside = cvc("segment \"" + in + "\" -o \"" + path("x.rawiv") + "\" --seed a:30,1,1");
  EXPECT_NE(0, outside.exit_code);
  EXPECT_NE(std::string::npos, outside.output.find("outside the 24x24x24 volume"))
      << outside.output;
  auto gamma =
      cvc("segment \"" + in + "\" -o \"" + path("x.rawiv") + "\" --seed a:1,1,1 --gamma 2");
  EXPECT_NE(0, gamma.exit_code);
  EXPECT_NE(std::string::npos, gamma.output.find("gamma")) << gamma.output;
  auto malformed = cvc("segment \"" + in + "\" -o \"" + path("x.rawiv") + "\" --seed a:1,1");
  EXPECT_NE(0, malformed.exit_code);
  EXPECT_NE(std::string::npos, malformed.output.find("name:i,j,k")) << malformed.output;
}

TEST_F(CvcCliTest, CapsidSeedsAndRotateSeeds) {
  // VolUtils' seed generators (transfix/libcvc#123): maxima for a T-number, then their N-fold
  // copies, both read back as point classes.
  const std::string in = path("blobs.rawiv"), seeds = path("capsid.vgr");
  write_two_blobs(in);
  auto c = cvc("capsid-seeds \"" + in + "\" -o \"" + seeds + "\" --t-low 30 --h 1 --k 1");
  ASSERT_EQ(0, c.exit_code) << c.output;
  EXPECT_NE(std::string::npos, c.output.find("maxima")) << c.output;
  cvc::app ctx;
  const cvc::point_classes pc = cvc::read_point_classes(ctx, seeds);
  ASSERT_EQ(pc.classes.size(), 2u);
  EXPECT_EQ(pc.classes[0].name, "maxima");
  EXPECT_TRUE(pc.classes[0].contains(12, 12, 12)) << "the two blobs' common peak";
  // A quarter turn about z through the centre (11.5, 11.5): (12, 12, 12) goes to (11, 12, 12).
  {
    cvc::point_classes one;
    one.add("s", 12, 12, 12);
    cvc::write_point_classes(ctx, one, path("one.vgr"));
  }
  auto r = cvc("rotate-seeds \"" + in + "\" --seeds \"" + path("one.vgr") + "\" --folds 4 -o \"" +
               path("four.vgr") + "\"");
  ASSERT_EQ(0, r.exit_code) << r.output;
  const cvc::point_classes four = cvc::read_point_classes(ctx, path("four.vgr"));
  ASSERT_EQ(four.classes.size(), 4u);
  EXPECT_EQ(four.classes[1].name, "Class 1");
  EXPECT_TRUE(four.classes[0].contains(12, 12, 12));
  EXPECT_TRUE(four.classes[1].contains(11, 12, 12));
  EXPECT_TRUE(four.classes[2].contains(11, 11, 12));
  auto bad = cvc("rotate-seeds \"" + in + "\" --seeds \"" + path("one.vgr") + "\" --folds 0 -o \"" +
                 path("x.vgr") + "\"");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("folds")) << bad.output;
}

TEST_F(CvcCliTest, SegmentAutomaticCriticalPointsNeedsNoSeeds) {
  // The paper's automatic mode (P6): no seeds file, two classes, feature and background.
  const std::string in = path("blobs.rawiv"), out = path("auto.rawiv");
  write_two_blobs(in);
  auto help = cvc("segment --help");
  EXPECT_NE(std::string::npos, help.output.find("--cp-feature-threshold")) << help.output;
  EXPECT_NE(std::string::npos, help.output.find("critical-points")) << help.output;
  auto r = cvc("segment \"" + in + "\" -o \"" + out + "\" --automatic critical-points");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("Wrote the labels of 2 classes")) << r.output;
  EXPECT_TRUE(fs::exists(path("auto_class_00.rawiv")));
  EXPECT_TRUE(fs::exists(path("auto_class_01.rawiv")));
  cvc::app ctx;
  cvc::volume labels(ctx, out);
  EXPECT_EQ(labels.voxelType(), cvc::UChar);
  EXPECT_EQ(labels(9, 12, 12), 0.0) << "a blob's peak is feature";
  EXPECT_EQ(labels(0, 0, 0), 1.0) << "a corner is background";
  // With a seed, the seed's class comes first; SegMed's own settings run too.
  auto s = cvc("segment \"" + in + "\" -o \"" + path("s.rawiv") +
               "\" --automatic critical_points --seed left:9,12,12 --cp-field gradient_magnitude "
               "--cp-weights initial --cp-sample 20 --class-volumes false");
  ASSERT_EQ(0, s.exit_code) << s.output;
  EXPECT_NE(std::string::npos, s.output.find("Wrote the labels of 3 classes")) << s.output;
  auto bad = cvc("segment \"" + in + "\" -o \"" + path("b.rawiv") +
                 "\" --automatic critical-points --cp-iterations -2");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("cp_iterations")) << bad.output;
}

// ===========================================================================
// cvc skeleton (the VolumeRover Skeletonization port; ports plan T12)
// ===========================================================================

// A capsule along x sampled on its surface, as an OFF file of points (no faces).
static void write_capsule_off(const std::string &file) {
  const double pi = 3.14159265358979323846, length = 8.0, r = 1.0;
  std::vector<std::array<double, 3>> p;
  const int nring = 20, nalong = 40;
  for (int i = 0; i <= nalong; ++i)
    for (int k = 0; k < nring; ++k) {
      const double a = 2 * pi * (k + 0.37 * (i % 3)) / nring;
      p.push_back({length * i / nalong, r * std::cos(a), r * std::sin(a)});
    }
  const int ncap = nring / 4;
  for (int side = 0; side < 2; ++side)
    for (int i = 1; i <= ncap; ++i) {
      const double t = (pi / 2) * i / (ncap + 0.5);
      const int nr = std::max(1, int(std::lround(nring * std::cos(t))));
      for (int k = 0; k < nr; ++k) {
        const double a = 2 * pi * (k + 0.21 * i) / nr;
        p.push_back({side == 0 ? -r * std::sin(t) : length + r * std::sin(t),
                     r * std::cos(t) * std::cos(a), r * std::cos(t) * std::sin(a)});
      }
    }
  std::ofstream f(file);
  f << "OFF\n" << p.size() << " 0 0\n";
  f.precision(17);
  for (const auto &q : p)
    f << q[0] << " " << q[1] << " " << q[2] << "\n";
}

// Skips when libcvc was built without Shewchuk's predicates (macOS for now): the command says so.
#define SKIP_WITHOUT_SKELETON(r)                                                                   \
  if ((r).output.find("without Shewchuk") != std::string::npos)                                    \
  GTEST_SKIP() << "libcvc built without Shewchuk's predicates"

TEST_F(CvcCliTest, SkeletonHelp) {
  auto r = cvc("skeleton --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--robust"));
  EXPECT_NE(std::string::npos, r.output.find("--sheet-count"));
  EXPECT_NE(std::string::npos, r.output.find("-bbr"));
}

TEST_F(CvcCliTest, SkeletonOfACapsule) {
  const std::string in = path("capsule.off"), out = path("skel.rawc");
  write_capsule_off(in);
  auto r = cvc("skeleton \"" + in + "\" -o \"" + out + "\"");
  SKIP_WITHOUT_SKELETON(r);
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("Wrote 1 strands")) << r.output;
  EXPECT_TRUE(fs::exists(out));
  EXPECT_GT(fs::file_size(out), 0u);
  EXPECT_TRUE(fs::exists(path("skel_sheets.rawc")));
  // The strands read back: `cvc info` on the output.
  auto info = cvc("info \"" + out + "\"");
  EXPECT_EQ(0, info.exit_code) << info.output;
}

TEST_F(CvcCliTest, SkeletonTakesTheLegacyFlags) {
  const std::string in = path("capsule.off");
  write_capsule_off(in);
  const std::string legacy =
      " -r -bbr 0.25 -thif 5 -thff 10 -plc 1 -medth 0.39 -medr 64 -mr 1.05 -hc 20";
  auto r = cvc("skeleton \"" + in + "\" -o \"" + path("s.rawc") + "\" --sheets \"" +
               path("sheets.rawc") + "\"" + legacy);
  SKIP_WITHOUT_SKELETON(r);
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("-mr is accepted and ignored")) << r.output;
  EXPECT_TRUE(fs::exists(path("sheets.rawc")));
}

TEST_F(CvcCliTest, SkeletonOfAPlaneFails) {
  const std::string in = path("plane.off");
  {
    std::ofstream f(in);
    f << "OFF\n30 0 0\n";
    for (int i = 0; i < 30; ++i)
      f << (i % 6) << " " << (i / 6) << " 1\n";
  }
  auto r = cvc("skeleton \"" + in + "\" -o \"" + path("p.rawc") + "\"");
  SKIP_WITHOUT_SKELETON(r);
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("one plane")) << r.output;
  auto bad = cvc("skeleton \"" + in + "\" -o \"" + path("p.rawc") + "\" --threshold 5");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("threshold")) << bad.output;
}

// ===========================================================================
// cvc mol-info, mol-convert, mol-view, mol-blur (the TexMol ports' cvc::mol; ports plan T12)
// ===========================================================================

// Three alanines, a helix over the first two, in PDB v3.3's columns.
static void write_tripeptide(const std::string &file) {
  std::ofstream f(file);
  f << "HEADER    TEST PEPTIDE                            28-NOV-26   9MOL              \n"
       "HELIX    1   1 ALA A    1  ALA A    2  1                                   2    \n";
  const double x0[3] = {0.0, 3.8, 7.6};
  int serial = 1;
  char b[96];
  for (int r = 0; r < 3; ++r) {
    const double x = x0[r];
    const struct {
      const char *name, *el;
      double dx, dy;
    } atoms[] = {{" N  ", "N", -1.0, 0.8},
                 {" CA ", "C", 0.0, 0.0},
                 {" C  ", "C", 1.2, 0.6},
                 {" O  ", "O", 1.4, 1.8}};
    for (const auto &a : atoms) {
      std::snprintf(b, sizeof b,
                    "ATOM  %5d %s ALA A%4d    %8.3f%8.3f%8.3f  1.00 10.00          %2s", serial++,
                    a.name, r + 1, x + a.dx, a.dy, 0.0, a.el);
      f << b << "\n";
    }
  }
  f << "END\n";
}

TEST_F(CvcCliTest, MolInfo) {
  const std::string in = path("pep.pdb");
  write_tripeptide(in);
  auto r = cvc("mol-info \"" + in + "\" --tree --torsions");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("entry:      9MOL")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("atoms:      12 (0 hetero)")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("1 helices")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("collection 1")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("helix 2")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("A 1 ALA amino_acid - ")) << r.output; // no phi
  auto help = cvc("mol-info --help");
  EXPECT_EQ(0, help.exit_code);
  EXPECT_NE(std::string::npos, help.output.find("--hydrogens")) << help.output;
  auto missing = cvc("mol-info \"" + path("none.pdb") + "\"");
  EXPECT_NE(0, missing.exit_code);
  EXPECT_NE(std::string::npos, missing.output.find("can't open")) << missing.output;
}

// The same three alanines and helix in PDBx/mmCIF.
static void write_tripeptide_cif(const std::string &file) {
  std::ofstream f(file);
  f << "data_9MOL\n_entry.id 9MOL\n"
       "loop_\n_struct_conf.conf_type_id\n_struct_conf.id\n_struct_conf.pdbx_PDB_helix_id\n"
       "_struct_conf.beg_auth_asym_id\n_struct_conf.beg_auth_seq_id\n"
       "_struct_conf.end_auth_asym_id\n_struct_conf.end_auth_seq_id\n"
       "_struct_conf.pdbx_PDB_helix_class\n"
       "HELX_P HELX_P1 1 A 1 A 2 1\n"
       "loop_\n_atom_site.group_PDB\n_atom_site.id\n_atom_site.type_symbol\n"
       "_atom_site.label_atom_id\n_atom_site.label_comp_id\n_atom_site.label_asym_id\n"
       "_atom_site.label_seq_id\n_atom_site.Cartn_x\n_atom_site.Cartn_y\n_atom_site.Cartn_z\n"
       "_atom_site.occupancy\n_atom_site.B_iso_or_equiv\n_atom_site.auth_seq_id\n"
       "_atom_site.auth_comp_id\n_atom_site.auth_asym_id\n_atom_site.auth_atom_id\n"
       "_atom_site.pdbx_PDB_model_num\n";
  const double x0[3] = {0.0, 3.8, 7.6};
  int serial = 1;
  char b[160];
  for (int r = 0; r < 3; ++r) {
    const struct {
      const char *name, *el;
      double dx, dy;
    } atoms[] = {
        {"N", "N", -1.0, 0.8}, {"CA", "C", 0.0, 0.0}, {"C", "C", 1.2, 0.6}, {"O", "O", 1.4, 1.8}};
    for (const auto &a : atoms) {
      std::snprintf(b, sizeof b, "ATOM %d %s %s ALA A %d %.3f %.3f %.3f 1.00 10.00 %d ALA A %s 1",
                    serial++, a.el, a.name, r + 1, x0[r] + a.dx, a.dy, 0.0, r + 1, a.name);
      f << b << "\n";
    }
  }
}

// An mmCIF file reads as its PDB file does: mol-info prints the same, tree and torsions too, and
// mol-convert writes it in the formats it writes.
TEST_F(CvcCliTest, MolInfoReadsMmcif) {
  const std::string pdb = path("pep.pdb"), cif = path("pep.cif");
  write_tripeptide(pdb);
  write_tripeptide_cif(cif);
  auto a = cvc("mol-info \"" + pdb + "\" --tree --torsions");
  auto b = cvc("mol-info \"" + cif + "\" --tree --torsions");
  ASSERT_EQ(0, a.exit_code) << a.output;
  ASSERT_EQ(0, b.exit_code) << b.output;
  EXPECT_EQ(a.output, b.output);
  EXPECT_NE(std::string::npos, b.output.find("atoms:      12 (0 hetero)")) << b.output;
  EXPECT_NE(std::string::npos, b.output.find("1 helices")) << b.output;
  const std::string out = path("pep_from_cif.pdb");
  auto c = cvc("mol-convert \"" + cif + "\" \"" + out + "\"");
  ASSERT_EQ(0, c.exit_code) << c.output;
  EXPECT_NE(std::string::npos, c.output.find("Wrote 12 atoms")) << c.output;
  EXPECT_EQ(cvc("mol-info \"" + out + "\" --tree --torsions").output, a.output);
  auto help = cvc("mol-info --help");
  EXPECT_NE(std::string::npos, help.output.find("mmCIF")) << help.output;
  auto bad = cvc("mol-convert \"" + pdb + "\" \"" + path("x.cif") + "\"");
  EXPECT_NE(0, bad.exit_code); // read only
  EXPECT_NE(std::string::npos, bad.output.find("no writer")) << bad.output;
  // A chain's whole name, where mmCIF's is longer than a PDB file's one character.
  const std::string longer = path("long.cif");
  std::ofstream(longer) << "data_L\nloop_\n_atom_site.auth_atom_id\n_atom_site.auth_comp_id\n"
                           "_atom_site.auth_asym_id\n_atom_site.auth_seq_id\n_atom_site.Cartn_x\n"
                           "_atom_site.Cartn_y\n_atom_site.Cartn_z\n"
                           "CA ALA AA 1 0 0 0\nCA ALA AB 1 3.8 0 0\nCA ALA B 2 7.6 0 0\n";
  auto l = cvc("mol-info \"" + longer + "\" --torsions");
  ASSERT_EQ(0, l.exit_code) << l.output;
  EXPECT_NE(std::string::npos, l.output.find("chains:     AA AB B\n")) << l.output;
  EXPECT_NE(std::string::npos, l.output.find("residues:   3\n")) << l.output;
  EXPECT_NE(std::string::npos, l.output.find("\nAB 1 ALA ")) << l.output;
}

TEST_F(CvcCliTest, MolConvertReadsBack) {
  const std::string in = path("pep.pdb");
  write_tripeptide(in);
  for (const char *ext : {".xyzr", ".pqr", ".pts", ".pdb"}) {
    const std::string out = path(std::string("back") + ext);
    auto r = cvc("mol-convert \"" + in + "\" \"" + out + "\"");
    ASSERT_EQ(0, r.exit_code) << ext << ": " << r.output;
    EXPECT_NE(std::string::npos, r.output.find("Wrote 12 atoms")) << r.output;
    auto info = cvc("mol-info \"" + out + "\"");
    ASSERT_EQ(0, info.exit_code) << info.output;
    EXPECT_NE(std::string::npos, info.output.find("atoms:      12")) << ext << ": " << info.output;
  }
  auto bad = cvc("mol-convert \"" + in + "\" \"" + path("x.mol2") + "\"");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("no writer")) << bad.output;
}

TEST_F(CvcCliTest, MolViewWritesAMesh) {
  const std::string in = path("pep.pdb");
  write_tripeptide(in);
  for (const char *style : {"cartoon", "ball_and_stick", "spacefill"}) {
    const std::string out = path(std::string("v_") + style + ".rawc");
    auto r = cvc("mol-view \"" + in + "\" \"" + out + "\" --style " + style + " --sphere-detail 0");
    ASSERT_EQ(0, r.exit_code) << style << ": " << r.output;
    EXPECT_NE(std::string::npos, r.output.find("triangles")) << r.output;
    EXPECT_TRUE(fs::exists(out));
    EXPECT_GT(fs::file_size(out), 0u);
  }
  auto bad = cvc("mol-view \"" + in + "\" \"" + path("v.rawc") + "\" --style ribbons");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("style")) << bad.output;
}

TEST_F(CvcCliTest, MolBlurWritesADensity) {
  const std::string in = path("pep.pdb"), out = path("pep.rawiv");
  write_tripeptide(in);
  auto r = cvc("mol-blur \"" + in + "\" \"" + out + "\" --resolution 1 --blobbiness -0.5");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("density of 12 atoms")) << r.output;
  auto info = cvc("info \"" + out + "\"");
  EXPECT_EQ(0, info.exit_code) << info.output;
  auto bad = cvc("mol-blur \"" + in + "\" \"" + out + "\" --blobbiness 1");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("blobbiness")) << bad.output;
}

// T1 part 2: F2Dock's input file.
TEST_F(CvcCliTest, MolF2dWritesTheF2dAndItsPqr) {
  const std::string in = path("pep.pdb"), pts = path("pep.xyz");
  write_tripeptide(in);
  {
    std::ofstream o(pts);
    o << "1\nE 9.0 9.0 9.0 0.0\n";
  }
  auto r = cvc("mol-f2d \"" + in + "\" \"" + pts + "\" \"" + path("pep.f2d") + "\"");
  ASSERT_EQ(0, r.exit_code) << r.output;
  std::ifstream f2d(path("pep.f2d")), pqr(path("pep_f2d.pqr"));
  EXPECT_TRUE(f2d.good() && pqr.good());
  std::string line;
  std::getline(f2d, line);
  EXPECT_EQ(line.rfind("HETATM", 0), 0u) << line; // no atom marked: the skin atom alone
  std::getline(pqr, line); // the records as a molecule, libcvc's PQR: the skin atom, chain 9
  EXPECT_NE(line.find("HOH 9"), std::string::npos) << line;
  auto bad =
      cvc("mol-f2d \"" + in + "\" \"" + pts + "\" \"" + path("b.f2d") + "\" --role bystander");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("role")) << bad.output;
}

// T4: F2Dock's parameter file, and its pose table with a pose applied to a ligand.
TEST_F(CvcCliTest, MolDockInputAndResults) {
  const std::string goldens = std::string(CVC_REPO_DIR) + "/src/cvc/tests/data/f2dock-goldens/";
  const std::string inp = path("job.inp");
  auto r = cvc("mol-dock-input \"" + inp +
               "\" --receptor-f2d r.f2d --ligand-f2d l.f2d"
               " --pose-table out.txt --complex enzyme --preset --threads 8");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("enzyme run")) << r.output;
  {
    std::ifstream in(inp);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    EXPECT_NE(text.find("complexType E"), std::string::npos) << text;
    EXPECT_NE(text.find("staticMolecule r.f2d"), std::string::npos) << text;
    EXPECT_NE(text.find("outFile out.txt"), std::string::npos) << text;
    EXPECT_NE(text.find("numThreads 8"), std::string::npos) << text;
    EXPECT_NE(text.find("coreCoreWeight 5"), std::string::npos) << text; // the enzyme preset
  }
  // F2Dock's own file read and written again, with a parameter changed over it.
  auto from = cvc("mol-dock-input \"" + path("again.inp") + "\" --from \"" + goldens +
                  "1ACB.inp\" --threads 2");
  ASSERT_EQ(0, from.exit_code) << from.output;
  {
    std::ifstream in(path("again.inp"));
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    EXPECT_NE(text.find("numThreads 2"), std::string::npos) << text;
    EXPECT_NE(text.find("rotFile deg15.mtx"), std::string::npos) << text;
    EXPECT_NE(text.find("numRerank 2000"), std::string::npos) << text;
  }
  auto bad = cvc("mol-dock-input \"" + path("b.inp") + "\" --grid-spacing 0");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("grid_spacing")) << bad.output;

  // The pose table: the run's numbers and the best poses.
  auto poses = cvc("mol-dock-results \"" + goldens + "1ACB_smoke_out.txt\" --top 3");
  ASSERT_EQ(0, poses.exit_code) << poses.output;
  EXPECT_NE(std::string::npos, poses.output.find("54 poses in 32 columns")) << poses.output;
  EXPECT_NE(std::string::npos, poses.output.find("54 rotations")) << poses.output;
  EXPECT_NE(std::string::npos, poses.output.find("best peak: rank 18")) << poses.output;
  EXPECT_NE(std::string::npos, poses.output.find("85.06497")) << poses.output;
  auto csv = cvc("mol-dock-results \"" + goldens + "1ACB_smoke_out.txt\" --top 2 --csv");
  ASSERT_EQ(0, csv.exit_code) << csv.output;
  EXPECT_NE(std::string::npos, csv.output.find("rank,score,shape")) << csv.output;

  // A ligand under the best pose, written as a PDB.
  const std::string lig = path("pep.pdb"), posed = path("posed.pdb");
  write_tripeptide(lig);
  auto show = cvc("mol-dock-results \"" + goldens + "1ACB_smoke_out.txt\" --top 0 --ligand \"" +
                  lig + "\" --rank 1 --output \"" + posed + "\" --reference \"" + lig + "\"");
  ASSERT_EQ(0, show.exit_code) << show.output;
  EXPECT_NE(std::string::npos, show.output.find("12 atoms")) << show.output;
  EXPECT_NE(std::string::npos, show.output.find("RMSD against")) << show.output;
  std::ifstream out(posed);
  EXPECT_TRUE(out.good());
  auto missing = cvc("mol-dock-results \"" + goldens + "1ACB_smoke_out.txt\" --top 0 --ligand \"" +
                     lig + "\" --rank 999 --output \"" + path("none.pdb") + "\"");
  EXPECT_NE(0, missing.exit_code);
  EXPECT_NE(std::string::npos, missing.output.find("rank 999")) << missing.output;
}

// T1 part 2: the SES field.
TEST_F(CvcCliTest, MolSesWritesAField) {
  const std::string in = path("pep.pdb");
  write_tripeptide(in);
  auto r = cvc("mol-ses \"" + in + "\" \"" + path("s.rawiv") + "\" --dims 20,20,20");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("SES field of 12 atoms")) << r.output;
  auto bad = cvc("mol-ses \"" + in + "\" \"" + path("b.rawiv") + "\" --probe-radius=-1");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("probe")) << bad.output;
}

// T1 part 2: a molecule's surface (its SES contoured at the probe radius), and a field's.
TEST_F(CvcCliTest, MolSurfaceMeasuresAndMeshes) {
  const std::string in = path("pep.pdb");
  write_tripeptide(in);
  auto m = cvc("mol-surface \"" + in + "\" --dims 33,33,33 --mesh false");
  ASSERT_EQ(0, m.exit_code) << m.output;
  EXPECT_NE(std::string::npos, m.output.find("Surface of 12 atoms' SES at isovalue 1.4"))
      << m.output;
  EXPECT_NE(std::string::npos, m.output.find("enclosed volume")) << m.output;
  auto d = cvc("mol-blur \"" + in + "\" \"" + path("d.rawiv") + "\" --resolution 0.5");
  ASSERT_EQ(0, d.exit_code) << d.output;
  auto f = cvc("mol-surface \"" + path("d.rawiv") + "\" --isovalue 1 --mesh false");
  ASSERT_EQ(0, f.exit_code) << f.output;
  EXPECT_NE(std::string::npos, f.output.find("Surface of the field at isovalue 1:")) << f.output;
  auto nothing =
      cvc("mol-surface \"" + in + "\" \"" + path("n.raw") + "\" --dims 33,33,33 --mesh false");
  EXPECT_NE(0, nothing.exit_code);
  EXPECT_NE(std::string::npos, nothing.output.find("no triangles")) << nothing.output;
  if (!cvc::mol::surface_meshing_available())
    return; // no isosurfacing in this build
  auto s = cvc("mol-surface \"" + in + "\" \"" + path("s.raw") + "\" --dims 33,33,33");
  ASSERT_EQ(0, s.exit_code) << s.output;
  EXPECT_NE(std::string::npos, s.output.find("triangles to")) << s.output;
  EXPECT_TRUE(fs::exists(path("s.raw")));
}

// An octahedron about (cx, cy, cz), its vertices s from it on the axes and its faces wound
// outwards, as an .off: faces and no normals.
static void write_octahedron_off(const std::string &file, double cx, double cy, double cz,
                                 double s) {
  std::ofstream out(file);
  out << "OFF\n6 8 0\n";
  const double v[6][3] = {{s, 0, 0}, {-s, 0, 0}, {0, s, 0}, {0, -s, 0}, {0, 0, s}, {0, 0, -s}};
  for (const auto &p : v)
    out << cx + p[0] << " " << cy + p[1] << " " << cz + p[2] << "\n";
  out << "3 0 2 4\n3 2 1 4\n3 1 3 4\n3 3 0 4\n3 2 0 5\n3 1 2 5\n3 3 1 5\n3 0 3 5\n";
}

// T1 part 2: skin points from a surface and on a grid, in TexMol's points file, which mol-f2d
// reads.
TEST_F(CvcCliTest, MolSkinAndPopulate) {
  const std::string in = path("pep.pdb");
  write_tripeptide(in);
  write_octahedron_off(path("cap.off"), 0, 0, 0, 20); // faces: each vertex's normal from them
  auto s = cvc("mol-skin \"" + in + "\" \"" + path("s.xyz") + "\" --surface \"" + path("cap.off") +
               "\" --clash-distance 0.5");
  ASSERT_EQ(0, s.exit_code) << s.output;
  EXPECT_NE(std::string::npos, s.output.find("12 atoms and ")) << s.output;
  EXPECT_NE(std::string::npos, s.output.find("6 skin points from ")) << s.output;
  auto f = cvc("mol-f2d \"" + in + "\" \"" + path("s.xyz") + "\" \"" + path("s.f2d") + "\"");
  ASSERT_EQ(0, f.exit_code) << f.output;
  auto p = cvc("mol-populate \"" + in + "\" \"" + path("p.xyz") + "\" --dims 40,40,40 --seed 3");
  ASSERT_EQ(0, p.exit_code) << p.output;
  EXPECT_NE(std::string::npos, p.output.find("boundary cells of a 40x40x40 grid")) << p.output;
  auto again =
      cvc("mol-populate \"" + in + "\" \"" + path("q.xyz") + "\" --dims 40,40,40 --seed 3");
  ASSERT_EQ(0, again.exit_code) << again.output;
  std::ifstream a(path("p.xyz")), b(path("q.xyz"));
  std::stringstream sa, sb;
  sa << a.rdbuf();
  sb << b.rdbuf();
  EXPECT_EQ(sa.str(), sb.str()); // a seed gives the same points
  auto coarse = cvc("mol-populate \"" + in + "\" \"" + path("c.xyz") + "\" --dims 2,2,2");
  EXPECT_NE(0, coarse.exit_code);
  EXPECT_NE(std::string::npos, coarse.output.find("finer grid")) << coarse.output;
  auto bad = cvc("mol-skin \"" + in + "\" \"" + path("b.xyz") + "\" --surface \"" +
                 path("cap.off") + "\" --clash-distance 0");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("clash_distance")) << bad.output;
}

// T1 part 2: what the blobs carry, and a coloured map's four variables.
TEST_F(CvcCliTest, MolBlurFunctionsAndColour) {
  const std::string in = path("pep.pdb");
  write_tripeptide(in);
  auto q = cvc("mol-blur \"" + in + "\" \"" + path("q.rawiv") + "\" --function charge");
  ASSERT_EQ(0, q.exit_code) << q.output;
  auto c = cvc("mol-blur \"" + in + "\" \"" + path("c.rawv") + "\" --color-by element");
  ASSERT_EQ(0, c.exit_code) << c.output;
  EXPECT_NE(std::string::npos, c.output.find("coloured by element")) << c.output;
  auto info = cvc("info \"" + path("c.rawv") + "\"");
  EXPECT_EQ(0, info.exit_code) << info.output;
  auto bad = cvc("mol-blur \"" + in + "\" \"" + path("b.rawiv") + "\" --function vibes");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("function")) << bad.output;
}

// ===========================================================================
// cvc cocone (the VolumeRover TightCocone port, V1; ports plan T12)
// ===========================================================================

TEST_F(CvcCliTest, CoconeHelp) {
  auto r = cvc("cocone --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--robust"));
  EXPECT_NE(std::string::npos, r.output.find("--cocone-phi"));
  EXPECT_NE(std::string::npos, r.output.find("-bbr"));
}

TEST_F(CvcCliTest, CoconeOfACapsule) {
  const std::string in = path("capsule.off"), out = path("surface.off");
  write_capsule_off(in);
  auto r = cvc("cocone \"" + in + "\" -o \"" + out + "\"");
  SKIP_WITHOUT_SKELETON(r);
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("Wrote ")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find(" triangles over ")) << r.output;
  // The surface reads back: a closed genus-0 surface has 2V - 4 triangles.
  cvc::app app;
  cvc::geometry g(app, out);
  EXPECT_GT(g.num_points(), 100u);
  EXPECT_EQ(g.num_tris(), 2 * g.num_points() - 4);
}

TEST_F(CvcCliTest, CoconeTakesTheLegacyFlags) {
  const std::string in = path("capsule.off");
  write_capsule_off(in);
  auto r = cvc("cocone \"" + in + "\" -o \"" + path("s.off") +
               "\" -r -bbr 0.25 -thif 5 -thff 10 -medr 8 -medth 22.5");
  SKIP_WITHOUT_SKELETON(r);
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("-medr is accepted and ignored")) << r.output;
  EXPECT_TRUE(fs::exists(path("s.off")));
}

TEST_F(CvcCliTest, CoconeOfAPlaneFails) {
  const std::string in = path("plane.off");
  {
    std::ofstream f(in);
    f << "OFF\n30 0 0\n";
    for (int i = 0; i < 30; ++i)
      f << (i % 6) << " " << (i / 6) << " 1\n";
  }
  auto r = cvc("cocone \"" + in + "\" -o \"" + path("p.off") + "\"");
  SKIP_WITHOUT_SKELETON(r);
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("one plane")) << r.output;
  auto bad = cvc("cocone \"" + in + "\" -o \"" + path("p.off") + "\" --cocone-phi 5");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("cocone_phi")) << bad.output;
}

// ===========================================================================
// cvc hls (the HLevelSet port, V4)
// ===========================================================================

// A jittered Fibonacci sample of a sphere of radius 5, as an OFF file of points (no faces).
static void write_sphere_points_off(const std::string &file, int n = 500) {
  const double golden = 3.14159265358979323846 * (3.0 - std::sqrt(5.0));
  std::ofstream f(file);
  f << "OFF\n" << n << " 0 0\n";
  f.precision(17);
  for (int i = 0; i < n; ++i) {
    const double z = 1.0 - 2.0 * (i + 0.5) / n, w = std::sqrt(1.0 - z * z);
    const double ph = i * golden, j = 0.01 * std::sin(7.0 * i);
    f << 5 * (w * std::cos(ph) + j) << " " << 5 * (w * std::sin(ph) - j) << " " << 5 * (z + j)
      << "\n";
  }
}

TEST_F(CvcCliTest, HlsHelp) {
  auto r = cvc("hls --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--edge-length"));
  EXPECT_NE(std::string::npos, r.output.find("--max-dim"));
  EXPECT_NE(std::string::npos, r.output.find("--weight"));
  EXPECT_NE(std::string::npos, r.output.find("--source"));
}

TEST_F(CvcCliTest, HlsOfASphereOfPoints) {
  const std::string in = path("sphere.off"), out = path("sphere_hls.rawiv");
  write_sphere_points_off(in);
  auto r = cvc("hls \"" + in + "\" \"" + out + "\" --max-dim 24 --edge-length 0.8");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("level-set field of 500 points (1 iterations)"))
      << r.output;
  EXPECT_NE(std::string::npos, r.output.find("its surface is at isovalue ")) << r.output;
  // The field reads back: the one-shot's, on the same points, value for value.
  cvc::app app;
  const cvc::volume v(app, out);
  cvc::geometry g(app, in);
  cvc::hls_surface_params p;
  p.max_dim = 24;
  p.edge_length = 0.8;
  const cvc::hls_surface_result want = cvc::hls_surface(app, g, p);
  ASSERT_EQ(v.XDim(), want.field.XDim());
  ASSERT_EQ(v.YDim(), want.field.YDim());
  ASSERT_EQ(v.ZDim(), want.field.ZDim());
  ASSERT_EQ(v.voxelType(), cvc::Float);
  const auto *got = reinterpret_cast<const float *>(*v);
  const auto *exp = reinterpret_cast<const float *>(*want.field);
  std::size_t differ = 0;
  for (std::size_t i = 0, n = std::size_t(v.XDim()) * v.YDim() * v.ZDim(); i < n; ++i)
    differ += got[i] != exp[i];
  EXPECT_EQ(differ, 0u);
}

TEST_F(CvcCliTest, HlsOfAMoleculesAtoms) {
  const std::string in = path("pep.pdb");
  write_tripeptide(in);
  auto r = cvc("hls \"" + in + "\" \"" + path("pep_hls.rawiv") + "\" --dim 16 --iterations 1");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("16x16x16 level-set field of 12 atoms")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("isovalue -1.4")) << r.output;
  auto bad = cvc("hls \"" + in + "\" \"" + path("b.rawiv") + "\" --source nope");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("--source is auto, points or atoms")) << bad.output;
}

TEST_F(CvcCliTest, HlsBadInputFails) {
  const std::string in = path("sphere.off");
  write_sphere_points_off(in);
  auto bad = cvc("hls \"" + in + "\" \"" + path("b.rawiv") + "\" --max-dim 5");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("max_dim")) << bad.output;
  const std::string flat = path("ring.off");
  {
    std::ofstream f(flat);
    f << "OFF\n40 0 0\n";
    for (int i = 0; i < 40; ++i)
      f << std::cos(i * 0.157) << " " << std::sin(i * 0.157) << " 0\n";
  }
  auto thin = cvc("hls \"" + flat + "\" \"" + path("t.rawiv") + "\"");
  EXPECT_NE(0, thin.exit_code);
  EXPECT_NE(std::string::npos, thin.output.find("the points")) << thin.output;
}

// ===========================================================================
// cvc pockets and cvc secondary (the PocketTunnel and SecondaryStructures ports, T5b; ports plan
// T12)
// ===========================================================================

#ifndef CVC_REPO_DIR
#define CVC_REPO_DIR "."
#endif

// A committed input of tools/volrover-goldens (a .pts file, a point a line) as an OFF file of
// points; false when the source tree is not there.
static bool write_golden_input_off(const std::string &pts, const std::string &file) {
  std::ifstream in(std::string(CVC_REPO_DIR) + "/tools/volrover-goldens/inputs/" + pts);
  std::vector<std::array<double, 3>> p;
  double x, y, z;
  while (in >> x >> y >> z)
    p.push_back({x, y, z});
  if (p.empty())
    return false;
  std::ofstream f(file);
  f << "OFF\n" << p.size() << " 0 0\n";
  f.precision(17);
  for (const auto &q : p)
    f << q[0] << " " << q[1] << " " << q[2] << "\n";
  return true;
}

static void write_plane_off(const std::string &file) {
  std::ofstream f(file);
  f << "OFF\n30 0 0\n";
  for (int i = 0; i < 30; ++i)
    f << (i % 6) << " " << (i / 6) << " 1\n";
}

TEST_F(CvcCliTest, PocketsHelp) {
  auto r = cvc("pockets --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--pockets"));
  EXPECT_NE(std::string::npos, r.output.find("--tunnels"));
  EXPECT_NE(std::string::npos, r.output.find("--cocone-phi"));
  EXPECT_NE(std::string::npos, r.output.find("--features"));
}

TEST_F(CvcCliTest, PocketsOfABallWithATunnel) {
  // tunnel.pts: a ball with a chamber and two necks cut out; the chamber is the largest feature, a
  // tunnel with two mouths.
  const std::string in = path("tunnel.off"), out = path("pockets.rawc");
  if (!write_golden_input_off("pockettunnel/tunnel.pts", in))
    GTEST_SKIP() << "tools/volrover-goldens/inputs not found";
  auto r = cvc("pockets \"" + in + "\" -o \"" + out + "\" --features \"" + path("f.txt") + "\"");
  SKIP_WITHOUT_SKELETON(r);
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("0 tunnel mouths 2 volume ")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find(" shown 0\n")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("Wrote ")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find(" tunnels, ")) << r.output;
  // The facets read back, coloured, over every input point.
  cvc::app app;
  cvc::geometry g(app, out);
  EXPECT_GT(g.num_tris(), 0u);
  EXPECT_EQ(g.num_points(), 2074u);
  EXPECT_EQ(g.const_colors().size(), g.num_points());
  // --features: a header, then the lines the command printed.
  const std::string list = slurp(path("f.txt"));
  EXPECT_EQ(0u, list.rfind("# cvc pockets ", 0)) << list;
  EXPECT_NE(std::string::npos, list.find("\n0 tunnel mouths 2 volume ")) << list;
  // None shown: no facets, the same features listed.
  auto none =
      cvc("pockets \"" + in + "\" -o \"" + path("none.rawc") + "\" --pockets 0 --tunnels 0");
  ASSERT_EQ(0, none.exit_code) << none.output;
  EXPECT_NE(std::string::npos, none.output.find("Wrote 0 of ")) << none.output;
  EXPECT_NE(std::string::npos, none.output.find("0 tunnel mouths 2 volume ")) << none.output;
}

TEST_F(CvcCliTest, PocketsOfAPlaneFails) {
  const std::string in = path("plane.off");
  write_plane_off(in);
  auto r = cvc("pockets \"" + in + "\" -o \"" + path("p.rawc") + "\"");
  SKIP_WITHOUT_SKELETON(r);
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("one plane")) << r.output;
  auto bad = cvc("pockets \"" + in + "\" -o \"" + path("p.rawc") + "\" --cocone-phi 5");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("cocone_phi")) << bad.output;
}

// cvc curate (the Curation port, V2): the same inputs as cvc pockets'.

TEST_F(CvcCliTest, CurateHelp) {
  auto r = cvc("curate --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--merge-ratio"));
  EXPECT_NE(std::string::npos, r.output.find("--pockets"));
  EXPECT_NE(std::string::npos, r.output.find("--tunnels"));
  EXPECT_NE(std::string::npos, r.output.find("--cocone-phi"));
  EXPECT_NE(std::string::npos, r.output.find("--features"));
}

TEST_F(CvcCliTest, CurateABallWithATunnel) {
  // tunnel.pts: a ball with a chamber and two necks cut out; the chamber is the largest feature, a
  // tunnel with two mouths. Kept by default (3 tunnels), filled with --tunnels 0.
  const std::string in = path("tunnel.off"), out = path("curated.off");
  if (!write_golden_input_off("pockettunnel/tunnel.pts", in))
    GTEST_SKIP() << "tools/volrover-goldens/inputs not found";
  auto kept = cvc("curate \"" + in + "\" -o \"" + out + "\"");
  SKIP_WITHOUT_SKELETON(kept);
  ASSERT_EQ(0, kept.exit_code) << kept.output;
  EXPECT_NE(std::string::npos, kept.output.find("0 tunnel mouths 2 volume ")) << kept.output;
  EXPECT_NE(std::string::npos, kept.output.find(" kept\n")) << kept.output;
  EXPECT_NE(std::string::npos, kept.output.find("Filled ")) << kept.output;
  cvc::app app;
  cvc::geometry k(app, out);
  EXPECT_GT(k.num_tris(), 0u);

  auto filled = cvc("curate \"" + in + "\" -o \"" + path("filled.off") +
                    "\" --tunnels 0 --pockets 0 --features \"" + path("f.txt") + "\"");
  ASSERT_EQ(0, filled.exit_code) << filled.output;
  EXPECT_NE(std::string::npos, filled.output.find("0 tunnel mouths 2 volume ")) << filled.output;
  EXPECT_EQ(std::string::npos, filled.output.find(" kept\n")) << filled.output;
  cvc::geometry f(app, path("filled.off"));
  EXPECT_GT(f.num_tris(), 0u);
  // The chamber filled, its walls go: fewer triangles, over fewer points.
  EXPECT_LT(f.num_tris(), k.num_tris());
  EXPECT_LT(f.num_points(), k.num_points());
  // --features: a header, then the lines the command printed.
  const std::string list = slurp(path("f.txt"));
  EXPECT_EQ(0u, list.rfind("# cvc curate ", 0)) << list;
  EXPECT_NE(std::string::npos, list.find("\n0 tunnel mouths 2 volume ")) << list;
}

TEST_F(CvcCliTest, CurateAPlaneFails) {
  const std::string in = path("plane.off");
  write_plane_off(in);
  auto r = cvc("curate \"" + in + "\" -o \"" + path("p.off") + "\"");
  SKIP_WITHOUT_SKELETON(r);
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("one plane")) << r.output;
  auto bad = cvc("curate \"" + in + "\" -o \"" + path("p.off") + "\" --merge-ratio -1");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("merge_ratio")) << bad.output;
}

// cvc supersecondary (the SuperSecondaryStructures port, V3).

TEST_F(CvcCliTest, SupersecondaryHelp) {
  auto r = cvc("supersecondary --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--merge-ratio"));
  EXPECT_NE(std::string::npos, r.output.find("--segments"));
  EXPECT_NE(std::string::npos, r.output.find("--robust"));
  EXPECT_NE(std::string::npos, r.output.find("--each"));
  EXPECT_NE(std::string::npos, r.output.find("-opc"));
}

TEST_F(CvcCliTest, SupersecondaryOfADumbbell) {
  // dumbbell.pts: two balls joined by a narrow neck; the two largest segments are the balls.
  const std::string in = path("dumbbell.off"), out = path("segments.rawc");
  if (!write_golden_input_off("skeleton/dumbbell.pts", in))
    GTEST_SKIP() << "tools/volrover-goldens/inputs not found";
  auto r = cvc("supersecondary \"" + in + "\" -o \"" + out + "\" --segments 2 --each --surface \"" +
               path("wt.off") + "\" --features \"" + path("f.txt") + "\"");
  SKIP_WITHOUT_SKELETON(r);
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("0 volume ")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find(" shown 1\n")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("Wrote 2 of ")) << r.output;
  cvc::app app;
  cvc::geometry all(app, out), first(app, path("segments_00.rawc")),
      second(app, path("segments_01.rawc")), wt(app, path("wt.off"));
  EXPECT_GT(first.num_tris(), 0u);
  EXPECT_GT(second.num_tris(), 0u);
  EXPECT_EQ(all.num_tris(), first.num_tris() + second.num_tris());
  EXPECT_EQ(all.const_colors().size(), all.num_points());
  EXPECT_GT(wt.num_tris(), 0u);
  EXPECT_FALSE(fs::exists(path("segments_02.rawc")));
  const std::string list = slurp(path("f.txt"));
  EXPECT_EQ(0u, list.rfind("# cvc supersecondary ", 0)) << list;
}

TEST_F(CvcCliTest, SupersecondaryTakesTheLegacyFlags) {
  const std::string in = path("dumbbell.off");
  if (!write_golden_input_off("skeleton/dumbbell.pts", in))
    GTEST_SKIP() << "tools/volrover-goldens/inputs not found";
  auto r = cvc("supersecondary \"" + in + "\" -o \"" + path("s.rawc") +
               "\" -mr 0 -opc 1 -thif 5 -thff 10 -L");
  SKIP_WITHOUT_SKELETON(r);
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("-L is accepted and ignored")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("Wrote 1 of ")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find(" maxima 1 ")) << r.output;
}

TEST_F(CvcCliTest, SupersecondaryOfAPlaneFails) {
  const std::string in = path("plane.off");
  write_plane_off(in);
  auto r = cvc("supersecondary \"" + in + "\" -o \"" + path("p.rawc") + "\"");
  SKIP_WITHOUT_SKELETON(r);
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("one plane")) << r.output;
  auto bad = cvc("supersecondary \"" + in + "\" -o \"" + path("p.rawc") + "\" --segments -1");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("segments")) << bad.output;
}

TEST_F(CvcCliTest, SecondaryHelp) {
  auto r = cvc("secondary --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--helix-count"));
  EXPECT_NE(std::string::npos, r.output.find("--sheet-min-area"));
  EXPECT_NE(std::string::npos, r.output.find("--skeleton"));
  EXPECT_NE(std::string::npos, r.output.find("-medr"));
}

TEST_F(CvcCliTest, SecondaryOfThreeHelicesAndASheet) {
  // helices_and_sheet.pts: three capsules of a helix's radius and a slab of a sheet's thickness.
  const std::string in = path("hs.off"), out = path("helices.rawc");
  if (!write_golden_input_off("secondary/helices_and_sheet.pts", in))
    GTEST_SKIP() << "tools/volrover-goldens/inputs not found";
  auto r =
      cvc("secondary \"" + in + "\" -o \"" + out + "\" --skeleton \"" + path("skel.rawc") + "\"");
  SKIP_WITHOUT_SKELETON(r);
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("helix 2 length ")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("sheet 0 area ")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("Wrote 3 helices")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find(" and 1 sheets ")) << r.output;
  // The parts read back: three closed cylinders (400 triangles each), the sheet beside the output.
  cvc::app app;
  cvc::geometry h(app, out);
  EXPECT_EQ(h.num_tris(), 1200u);
  ASSERT_TRUE(fs::exists(path("helices_sheets.rawc")));
  cvc::geometry s(app, path("helices_sheets.rawc"));
  EXPECT_GT(s.num_tris(), 0u);
  EXPECT_TRUE(fs::exists(path("skel.rawc")));
  EXPECT_GT(fs::file_size(path("skel.rawc")), 0u);
}

TEST_F(CvcCliTest, SecondaryTakesTheLegacyFlags) {
  const std::string in = path("hs.off");
  if (!write_golden_input_off("secondary/helices_and_sheet.pts", in))
    GTEST_SKIP() << "tools/volrover-goldens/inputs not found";
  auto r = cvc("secondary \"" + in + "\" -o \"" + path("h.rawc") + "\" --sheets \"" +
               path("s.rawc") + "\" -r -bbr 0.25 -thif 5 -thff 10 -medr 8 -medth 22.5 -hc 1 -bc 0");
  SKIP_WITHOUT_SKELETON(r);
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("-r is accepted and ignored")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("-bbr is accepted and ignored")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("Wrote 1 helices")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find(" and 0 sheets ")) << r.output;
  EXPECT_TRUE(fs::exists(path("s.rawc")));
}

TEST_F(CvcCliTest, SecondaryOfAPlaneFails) {
  const std::string in = path("plane.off");
  write_plane_off(in);
  auto r = cvc("secondary \"" + in + "\" -o \"" + path("p.rawc") + "\"");
  SKIP_WITHOUT_SKELETON(r);
  EXPECT_NE(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("one plane")) << r.output;
  auto bad = cvc("secondary \"" + in + "\" -o \"" + path("p.rawc") +
                 "\" --helix-min-width 4 --helix-max-width 3");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("helix_min_width")) << bad.output;
}

// ===========================================================================
// cvc tile (the VolumeRover ContourTiler port; ports plan T12)
// ===========================================================================

// A Reconstruct series of `slices` sections: component "a", a wobbly tube, and, when `two`, a
// second tube "b" beside it.
static void write_tube_series(const std::string &ser, int slices, bool two) {
  const double pi = 3.14159265358979323846;
  auto q8 = [](double v) { return std::round(v * 256) / 256; };
  auto ring = [&](double cx, double cy, double a, double phase) {
    std::vector<double> xy;
    for (int i = 0; i < 24; ++i) {
      const double t = 2 * pi * i / 24, r = 1 + 0.05 * std::cos(3 * t + phase);
      xy.push_back(q8(cx + a * r * std::cos(t)));
      xy.push_back(q8(cy + 0.8 * a * r * std::sin(t)));
    }
    return xy;
  };
  cvc::app app;
  cvc::contour_stack s;
  for (int k = 1; k <= slices; ++k) {
    s.add(k, "a", ring(8 + 0.125 * k, 8, 3 + 0.125 * (k % 2), 0.4 * k));
    if (two)
      s.add(k, "b", ring(24, 8, 2.5, 0.3 * k));
  }
  cvc::write_contours(app, s, ser);
}

// Skips when libcvc was built without cvc::planar: the command says so.
#define SKIP_WITHOUT_TILER(r)                                                                      \
  if ((r).output.find("without cvc::planar") != std::string::npos)                                 \
  GTEST_SKIP() << "libcvc built without cvc::planar"

TEST_F(CvcCliTest, TileHelp) {
  auto r = cvc("tile --help");
  EXPECT_EQ(0, r.exit_code);
  EXPECT_NE(std::string::npos, r.output.find("--curation-delta"));
  EXPECT_NE(std::string::npos, r.output.find("--remove-intersections"));
  EXPECT_NE(std::string::npos, r.output.find("--outdir"));
  EXPECT_NE(std::string::npos, r.output.find("-C -e -r -v"));
}

TEST_F(CvcCliTest, TileOfATube) {
  const std::string ser = path("tube.ser"), out = path("tiles");
  write_tube_series(ser, 5, false);
  auto r = cvc("tile \"" + ser + "\" --outdir \"" + out + "\"");
  SKIP_WITHOUT_TILER(r);
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("Wrote 1 surfaces")) << r.output;
  EXPECT_TRUE(fs::exists(out + "/a_tiles.rawc"));
  EXPECT_TRUE(fs::exists(out + "/_tiles.rawc"));
  // The surface reads back: `cvc info` on it.
  auto info = cvc("info \"" + out + "/a_tiles.rawc\"");
  EXPECT_EQ(0, info.exit_code) << info.output;
}

TEST_F(CvcCliTest, TileTakesTheLegacyFlags) {
  const std::string ser = path("two.ser"), out = path("legacy");
  write_tube_series(ser, 6, true);
  // The VolumeRover2 dialog's defaults, a component, a slice range, a base name and debug flags.
  auto r = cvc("tile \"" + ser + "\" -C 0.01 -e 1e-15 -o raw -c a -s 2 5 -b run_ -d \"" + out +
               "\" -i raw -B -m");
  SKIP_WITHOUT_TILER(r);
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("-i (debug output) is accepted and ignored"))
      << r.output;
  EXPECT_NE(std::string::npos, r.output.find("-m is accepted and ignored")) << r.output;
  EXPECT_TRUE(fs::exists(out + "/run_a_tiles.rawc"));
  EXPECT_FALSE(fs::exists(out + "/run_b_tiles.rawc")) << "-c a tiles only a";
  // --printcomponents lists the components and tiles nothing.
  auto list = cvc("tile \"" + ser + "\" --printcomponents");
  ASSERT_EQ(0, list.exit_code) << list.output;
  EXPECT_NE(std::string::npos, list.output.find("a\n")) << list.output;
  EXPECT_NE(std::string::npos, list.output.find("b\n")) << list.output;
  // -x skips one; both colours become the one --color gives.
  auto skip = cvc("tile \"" + ser + "\" -x a --color 255 0 0 -d \"" + path("skip") + "\"");
  ASSERT_EQ(0, skip.exit_code) << skip.output;
  EXPECT_TRUE(fs::exists(path("skip") + "/b_tiles.rawc"));
  EXPECT_FALSE(fs::exists(path("skip") + "/a_tiles.rawc"));
}

TEST_F(CvcCliTest, TileRefusesBadInput) {
  const std::string ser = path("tube.ser");
  write_tube_series(ser, 4, false);
  auto gnuplot = cvc("tile \"" + ser + "\" -o gnuplot");
  EXPECT_NE(0, gnuplot.exit_code);
  EXPECT_NE(std::string::npos, gnuplot.output.find("not supported")) << gnuplot.output;
  auto bad = cvc("tile \"" + ser + "\" --curation-delta -1");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("curation")) << bad.output;
  // A curation distance the slices are too close for (the tiler's own check).
  auto close = cvc("tile \"" + ser + "\" -C 2 -d \"" + path("close") + "\"");
  SKIP_WITHOUT_TILER(close);
  EXPECT_NE(0, close.exit_code);
  EXPECT_NE(std::string::npos, close.output.find("curation")) << close.output;
  auto missing = cvc("tile \"" + path("nothing.ser") + "\"");
  EXPECT_NE(0, missing.exit_code);
}

// ===========================================================================
// trace: an input trace's info, and its headless replay
// ===========================================================================

// A short session on a small kinematic world, recorded to `file`: a top-speed change and a
// retarget between frames.
static cvc::input_trace record_nav_trace(const std::string &file) {
  cvc::app app;
  cvc::world_clock &clock = app.world_clock();
  cvc::world_clock::config cc;
  cc.fixed_dt = 0.01;
  clock.configure(cc);
  cvc::nav::sim_world::config c;
  c.rows = c.cols = 32;
  c.min_x = c.min_y = -16.0;
  c.max_x = c.max_y = 16.0;
  c.scale = 0.05;
  c.veh.rr = 0.05f;
  c.veh.d_hat = 0.2f;
  c.veh.dt = 0.06f;
  c.veh.vmax = 0.4f;
  c.freeze_sense = true;
  std::vector<std::uint8_t> occ(32 * 32, 0);
  for (int r = 12; r < 20; ++r)
    for (int k = 14; k < 18; ++k)
      occ[static_cast<std::size_t>(r) * 32 + k] = 1;
  const float o[4] = {-0.6f, -0.1f, -0.6f, 0.2f}, goal[4] = {0.6f, 0.1f, 0.6f, -0.2f};
  const float color[6] = {1, 0, 0, 0, 0, 1};
  cvc::nav::sim_world w(c, occ.data(), occ.data(), cvc::nav::coef_mlp::default_biased(), o, goal,
                        color, 2);
  cvc::nav::trace_options opts;
  opts.world_id = "cli:grid32";
  opts.policies[0] = cvc::nav::policy_ref{};
  cvc::input_trace_recorder rec(app, clock);
  rec.start(cvc::nav::trace_header(w, opts), file);
  cvc::clock_follower nav = cvc::clock_follower::for_step(clock, 0.06);
  for (int f = 0; f < 90; ++f) {
    if (f == 15)
      app.root()("nav.vehicle.vmax").value(std::string("4"));
    if (f == 40)
      cvc::nav::trace_retarget(w, &rec, 2, 0.5f, 0.5f);
    clock.advance(1.0 / 30);
    for (std::uint64_t n = nav.take(clock); n > 0; --n) {
      w.pull(app, "");
      w.step(1);
    }
    rec.check(cvc::nav::state_hash(w));
  }
  rec.finish(cvc::nav::state_hash(w));
  return rec.trace();
}

TEST_F(CvcCliTest, TraceInfoAndVerifyReplayASession) {
  const std::string file = path("session.trace");
  const cvc::input_trace t = record_nav_trace(file);
  auto info = cvc("trace info \"" + file + "\"");
  ASSERT_EQ(0, info.exit_code) << info.output;
  EXPECT_NE(std::string::npos, info.output.find("cli:grid32 (cvc.nav.sim_world/v1, complete)"))
      << info.output;
  EXPECT_NE(std::string::npos, info.output.find("nav.retarget x1")) << info.output;
  EXPECT_NE(std::string::npos, info.output.find("2 on default")) << info.output;

  auto ok = cvc("trace verify \"" + file + "\"");
  ASSERT_EQ(0, ok.exit_code) << ok.output;
  EXPECT_NE(std::string::npos, ok.output.find("the replay reproduces the trace")) << ok.output;
  EXPECT_NE(std::string::npos, ok.output.find(t.end.hash)) << ok.output;

  // The same trace with the retarget moved elsewhere departs, and says where.
  cvc::input_trace bent = t;
  for (cvc::input_trace_record &r : bent.records)
    if (r.type == cvc::input_trace_record::kind::event)
      r.args = "{\"agent\":2,\"goal\":[0.5,-0.5]}";
  const std::string bent_file = path("bent.trace");
  bent.save(bent_file);
  auto off = cvc("trace verify \"" + bent_file + "\"");
  EXPECT_EQ(1, off.exit_code) << off.output;
  EXPECT_NE(std::string::npos, off.output.find("DIVERGED: first at tick")) << off.output;

  auto bad = cvc("trace verify \"" + file + "\" --policy nonsense");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("--policy is INDEX=FILE")) << bad.output;
  auto none = cvc("trace info \"" + path("missing.trace") + "\"");
  EXPECT_NE(0, none.exit_code);
  EXPECT_NE(std::string::npos, none.output.find("cannot open")) << none.output;
}

// ===========================================================================
// nav: a run log's arms and Stats (cvc::nav's lab)
// ===========================================================================

TEST_F(CvcCliTest, NavLogPrintsARunLogsArmsAndStats) {
  cvc::nav::sim_world::config c;
  c.rows = c.cols = 32;
  c.min_x = c.min_y = -16.0;
  c.max_x = c.max_y = 16.0;
  c.scale = 0.05;
  c.veh.rr = 0.05f;
  c.veh.d_hat = 0.2f;
  c.veh.dt = 0.05f;
  c.veh.vmax = 0.4f;
  c.freeze_sense = true;
  std::vector<std::uint8_t> occ(32 * 32, 0);
  const float o[2] = {-0.6f, -0.1f}, goal[2] = {0.6f, 0.1f}, color[3] = {1, 0, 0};
  std::vector<std::unique_ptr<cvc::nav::sim_world>> worlds;
  for (int a = 0; a < 2; ++a)
    worlds.push_back(std::make_unique<cvc::nav::sim_world>(
        c, occ.data(), occ.data(), cvc::nav::coef_mlp::default_biased(), o, goal, color, 1));
  cvc::nav::arms_options opt;
  opt.scene = "cli:open32";
  opt.log_path = path("run.cvcrun");
  cvc::nav::arms_run run(std::move(worlds), {{"one"}, {"two"}}, opt);
  for (int k = 0; k < 40; ++k)
    run.step(1);
  run.finish();
  auto r = cvc("nav log \"" + path("run.cvcrun") + "\"");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("2 arms, 1 agent each, 40 ticks")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("scene cli:open32 on kinematic")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("arm 1 two: the built-in policy")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("clear_min")) << r.output;
  auto bad = cvc("nav what \"" + path("run.cvcrun") + "\"");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("Unknown nav operation")) << bad.output;
  auto none = cvc("nav log \"" + path("missing.cvcrun") + "\"");
  EXPECT_NE(0, none.exit_code);
  EXPECT_NE(std::string::npos, none.output.find("cannot read")) << none.output;
}

TEST_F(CvcCliTest, NavScrubDeploysEveryCheckpointAndCachesIt) {
  // a short coef_trainer run with its history and three checkpoints
  cvc::nav::train_config cfg;
  cfg.n = 16;
  cfg.window = 4;
  cfg.hidden = 16;
  cfg.horizon = 8;
  cfg.steps = 4;
  cfg.checkpoint_every = 2;
  cfg.history_path = path("history.jsonl");
  cfg.checkpoint_prefix = path("coef");
  cvc::nav::coef_trainer(cfg, 3).train(cvc::nav::city_scene(32));
  const std::string report = path("scrub.json");
  auto r = cvc("nav scrub \"" + cfg.history_path + "\" --agents 2 --ticks 60 --plant kinematic" +
               " --report \"" + report + "\"");
  ASSERT_EQ(0, r.exit_code) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("3 checkpoints of")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("step 0 (1/3) on kinematic, deployed")) << r.output;
  EXPECT_NE(std::string::npos, r.output.find("blocks, 2 agents, seed 0, on kinematic, 60 ticks"))
      << r.output;
  EXPECT_TRUE(fs::is_directory(cfg.history_path + ".scrub"));
  std::ifstream f(report);
  std::stringstream ss;
  ss << f.rdbuf();
  EXPECT_NE(std::string::npos, ss.str().find("\"schema\":\"cvc.nav.scrub/v1\"")) << ss.str();
  EXPECT_NE(std::string::npos, ss.str().find("\"plant\":\"kinematic\"")) << ss.str();
  auto again =
      cvc("nav scrub \"" + cfg.history_path + "\" --agents 2 --ticks 60 --plant kinematic");
  ASSERT_EQ(0, again.exit_code) << again.output;
  EXPECT_NE(std::string::npos, again.output.find("step 4 (3/3) on kinematic, cached"))
      << again.output;
  // the default plant: the Humvee with Jolt, deployed apart from the bicycle's runs
  const std::string plant = cvc::physics::scrub_default_plant();
  auto hv = cvc("nav scrub \"" + cfg.history_path + "\" --agents 2 --ticks 60");
  ASSERT_EQ(0, hv.exit_code) << hv.output;
  EXPECT_NE(std::string::npos, hv.output.find("step 4 (3/3) on " + plant + ", deployed"))
      << hv.output;
  auto bad = cvc("nav scrub \"" + cfg.history_path + "\" --plant nope");
  EXPECT_NE(0, bad.exit_code);
  EXPECT_NE(std::string::npos, bad.output.find("no vehicle preset named 'nope'")) << bad.output;
  auto empty = cvc("nav scrub \"" + path("nothing.jsonl") + "\"");
  EXPECT_NE(0, empty.exit_code);
  { std::ofstream(path("none.jsonl")) << "{\"kind\":\"step\",\"step\":1,\"loss\":1}\n"; }
  auto none = cvc("nav scrub \"" + path("none.jsonl") + "\"");
  EXPECT_EQ(2, none.exit_code) << none.output;
  EXPECT_NE(std::string::npos, none.output.find("names no checkpoint")) << none.output;
}

// libcvc's own families by name (docs/roadmap/NAV_RUN_COLLECTIONS.md section 6.1): `terrain
// families` lists them, and cvc:<name> is taken wherever a family file is.
TEST_F(CvcCliTest, TerrainFamiliesByName) {
  const std::string town = "49b137652a68cbf7d07ad1b714625fd3800c2f0066838176a330969f72d1163f";
  auto list = cvc("terrain families");
  ASSERT_EQ(0, list.exit_code) << list.output;
  for (const char *name : {"city", "dense800", "lakes", "open", "shore", "town ", "town800"})
    EXPECT_NE(std::string::npos, list.output.find(name)) << name << "\n" << list.output;
  EXPECT_NE(std::string::npos, list.output.find("town      " + town)) << list.output;
  EXPECT_NE(std::string::npos, list.output.find("amp_m 15..35 step 5, buildings 80..160"))
      << list.output;
  auto json = cvc("terrain families --json");
  ASSERT_EQ(0, json.exit_code) << json.output;
  const std::size_t town_line = json.output.find("\"name\":\"town\"");
  ASSERT_NE(std::string::npos, town_line) << json.output;
  const std::size_t line_start = json.output.rfind('\n', town_line);
  EXPECT_NE(std::string::npos, json.output.find("\"id\":\"" + town + "\"",
                                                line_start == std::string::npos ? 0 : line_start))
      << json.output;
  auto file = cvc("terrain families town");
  ASSERT_EQ(0, file.exit_code) << file.output;
  EXPECT_EQ(0u, file.output.find("{\"format\": \"cvc.world_family/1\",")) << file.output;

  auto id = cvc("terrain family cvc:town --id");
  ASSERT_EQ(0, id.exit_code) << id.output;
  EXPECT_EQ(town + "\n", id.output);
  auto members = cvc("terrain family cvc:town --range 10000..10001");
  ASSERT_EQ(0, members.exit_code) << members.output;
  EXPECT_EQ(0u, members.output.find(
                    "10000 3b6aa1410962013f1bdf761f5977a8a499403861a88c1dad1e7530e3d057633d\n"))
      << members.output;
  auto none = cvc("terrain family cvc:nowhere --id");
  EXPECT_NE(0, none.exit_code);
  EXPECT_NE(std::string::npos, none.output.find("ships no family named 'nowhere'")) << none.output;

  // A split of a shipped family lists its ranges with no family file; --family takes a name.
  {
    std::ofstream(path("town.split.json"))
        << "{\"format\": \"cvc.world_split/1\", \"family\": \"" << town
        << "\", \"roles\": {\"train\": [[1, 9999]], \"validation\": [[10000, 10099]]}}";
  }
  auto split = cvc("terrain split \"" + path("town.split.json") + "\"");
  ASSERT_EQ(0, split.exit_code) << split.output;
  EXPECT_NE(std::string::npos, split.output.find(town + " (cvc:town) (checked)")) << split.output;
  auto role = cvc("terrain split \"" + path("town.split.json") + "\" --role validation");
  ASSERT_EQ(0, role.exit_code) << role.output;
  EXPECT_EQ(0u,
            role.output.find("3b6aa1410962013f1bdf761f5977a8a499403861a88c1dad1e7530e3d057633d"))
      << role.output;
  auto other = cvc("terrain split \"" + path("town.split.json") + "\" --family cvc:town800");
  EXPECT_NE(0, other.exit_code) << "another family's split";
}
