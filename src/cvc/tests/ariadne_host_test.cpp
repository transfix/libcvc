// What a runtime host (ari, arigl, arisrv) relies on: the shared command line (host_cli.h), a
// document's own arguments (doc_args.h: the argv list, the args: block, their read-only state and
// the mount grant), and AppRuntime's host verbs and init: diagnostics.

#include "temp_path.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h> // clear_action_intrinsics
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/doc_args.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/host_cli.h>
#include <cvc/ariadne/host_warnings.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/script_args.h>     // a script's command line: argv and parse-args
#include <cvc/ariadne/tvision_backend.h> // §5.20 the desktop has rich text too
#include <cvc/core/app.h>
#include <cvc/core/exec_pool.h> // pool_options: the app's pool (S2b.6)
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_call.h>      // async_kernel, async_call
#include <cvc/state/state_exec/async_scheduler.h> // policy (--exec-policy)
#include <cvc/state/state_exec/exceptions.h>      // dsl_error
#include <cvc/state/state_exec/intrinsics.h>      // resolve_channel_key (S2b.6)
#include <cvc/state/state_exec/scheduler.h>       // the sync scheduler cvc exec runs a script on
#include <cvc/state/state_exec/stdlib.h>          // the volume module
#include <cvc/state/state_exec/types.h>
#include <cvc/volume/point_classes.h> // data-save's point_classes
#include <cvc/volume/volume.h>        // data-put's volume
#include <cvc/volume/volume_file_io.h>
#include <cvc/volume/volume_filter.h>            // the volume_filters component's job
#include <cvc/volume/volume_filter_intrinsics.h> // volume.filter for the document's lanes
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace cvc::ariadne;
namespace se = cvc::state_exec;
namespace fs = std::filesystem;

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

#define REQUIRE_YAML()                                                                             \
  do {                                                                                             \
    if (!AppRuntime::have_yaml())                                                                  \
      GTEST_SKIP() << "libcvc built without yaml-cpp";                                             \
  } while (0)

// For a test that presses a widget or mounts a module through the backend: without FTXUI the
// backend is an inert stub that draws and feeds nothing, so the test would wait out drain_until.
#define REQUIRE_FTXUI()                                                                            \
  do {                                                                                             \
    if (!FtxuiBackend::available())                                                                \
      GTEST_SKIP() << "libcvc built without FTXUI";                                                \
  } while (0)

std::string val(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

// The DSL value parked on a node's data channel (what state-data-set / publish_document_args put).
se::value_t data_of(cvc::app &app, const std::string &path) {
  boost::any d = cvc::state::instance(app)(path).data();
  if (const se::value_t *v = boost::any_cast<se::value_t>(&d))
    return *v;
  return se::value_t();
}

// A fresh directory per test, holding the documents it writes.
fs::path test_dir(const std::string &name) {
  const fs::path dir = cvc_test::process_temp_path("ariadne_host_test_" + name);
  fs::remove_all(dir);
  fs::create_directories(dir);
  return dir;
}

fs::path write(const fs::path &dir, const std::string &file, const std::string &text) {
  const fs::path p = dir / file;
  std::ofstream(p) << text;
  return p;
}

const char *kConfDoc = "meta:\n"
                       "  name: conf\n"
                       "  description: Join a call.\n"
                       "  min_libcvc: 3.4.0\n"
                       "args:\n"
                       "  room:   {type: string, default: lobby, help: Room to join}\n"
                       "  camera: {type: bool, help: Use the real camera}\n"
                       "  peers:  {type: int, default: 8}\n"
                       "  scale:  float\n"
                       "  file:   {type: string, positional: true}\n"
                       "init: |\n"
                       "  (state-set \"got.room\" (state-get \"args.room\"))\n"
                       "  (state-set \"got.argc\" (str (length (state-data-get \"argv\"))))\n"
                       "root:\n"
                       "  - text: hello\n";

std::vector<ArgSpec> conf_spec() {
  LoadResult lr = fresh_load(kConfDoc);
  EXPECT_TRUE(lr.ok) << lr.error;
  return lr.args;
}

std::string value_of(const DocumentArgs &a, const std::string &name) {
  for (const auto &kv : a.values)
    if (kv.first == name)
      return kv.second;
  return "<absent>";
}

} // namespace

// ── the shared command line ─────────────────────────────────────────────────────────────────────

TEST(AriadneHostCli, RuntimeFlagsComeBeforeTheDocumentAndTheRestIsItsOwn) {
  const char *argv[] = {"ari", "run",     "--fps", "30", "--component-path",
                        "/c",  "doc.ari", "--fps", "5",  "x"};
  const HostOptions o = parse_host_args(10, argv);
  EXPECT_TRUE(o.error.empty()) << o.error;
  EXPECT_EQ(o.command, "run");
  EXPECT_EQ(o.fps, 30); // the one before the document
  ASSERT_EQ(o.component_paths.size(), 1u);
  EXPECT_EQ(o.doc, "doc.ari");
  EXPECT_EQ(o.doc_args, (std::vector<std::string>{"--fps", "5", "x"}));
  EXPECT_NE(misplaced_flag_note("ari", o.doc_args).find("'--fps'"), std::string::npos);
}

// §13 --input FILE (or - for stdin): snapshot's scripted input. The host checks the command.
TEST(AriadneHostCli, InputNamesAScript) {
  const char *ok[] = {"ari", "snapshot", "--input", "steps.yaml", "d.ari"};
  const HostOptions o = parse_host_args(5, ok);
  EXPECT_TRUE(o.error.empty()) << o.error;
  EXPECT_EQ(o.input, "steps.yaml");
  EXPECT_EQ(o.doc, "d.ari");
  const char *stdin_[] = {"ari", "snapshot", "--input", "-", "d.ari"};
  EXPECT_EQ(parse_host_args(5, stdin_).input, "-");
  const char *missing[] = {"ari", "snapshot", "--input"};
  EXPECT_NE(parse_host_args(3, missing).error.find("--input needs a value"), std::string::npos);
}

TEST(AriadneHostCli, SettleIsSecondsAboveZero) {
  const char *ok[] = {"ari", "snapshot", "--settle", "2.5", "d.ari"};
  const HostOptions o = parse_host_args(5, ok);
  EXPECT_TRUE(o.error.empty()) << o.error;
  EXPECT_DOUBLE_EQ(o.settle, 2.5);
  const char *none[] = {"ari", "snapshot", "d.ari"};
  EXPECT_DOUBLE_EQ(parse_host_args(3, none).settle, 0.0); // the default: kDefaultSettleSeconds
  for (const char *bad : {"0", "-1", "soon", "2s"}) {
    const char *argv[] = {"ari", "snapshot", "--settle", bad, "d.ari"};
    EXPECT_NE(parse_host_args(5, argv).error.find("--settle needs a number of seconds"),
              std::string::npos)
        << bad;
  }
}

TEST(AriadneHostCli, Mp4AndSecondsRecordASnapshot) {
  const char *ok[] = {"arigl", "snapshot", "--mp4", "out.mp4",  "--seconds", "1.5",
                      "--fps", "24",       "--png", "last.png", "d.ari"};
  const HostOptions o = parse_host_args(11, ok);
  EXPECT_TRUE(o.error.empty()) << o.error;
  EXPECT_EQ(o.mp4, "out.mp4");
  EXPECT_DOUBLE_EQ(o.seconds, 1.5);
  EXPECT_EQ(o.fps, 24);
  EXPECT_EQ(o.png, "last.png"); // the last frame, beside the video
  EXPECT_EQ(o.doc, "d.ari");
  const char *eq[] = {"arigl", "snapshot", "--mp4=a b.mp4", "--seconds=2", "d.ari"};
  const HostOptions e = parse_host_args(5, eq);
  EXPECT_TRUE(e.error.empty()) << e.error;
  EXPECT_EQ(e.mp4, "a b.mp4");
  EXPECT_DOUBLE_EQ(e.seconds, 2.0);
  const char *none[] = {"arigl", "snapshot", "d.ari"};
  EXPECT_TRUE(parse_host_args(3, none).mp4.empty());
  EXPECT_DOUBLE_EQ(parse_host_args(3, none).seconds, 0.0); // not given: a plain snapshot
  for (const char *bad : {"0", "-1", "soon", "2s", "inf", "nan"}) {
    const char *argv[] = {"arigl", "snapshot", "--seconds", bad, "d.ari"};
    EXPECT_NE(parse_host_args(5, argv).error.find("--seconds needs a number of seconds"),
              std::string::npos)
        << bad;
  }
  const char *missing[] = {"arigl", "snapshot", "--mp4"};
  EXPECT_NE(parse_host_args(3, missing).error.find("--mp4 needs a value"), std::string::npos)
      << parse_host_args(3, missing).error;
  // After the document they are the document's own.
  const char *after[] = {"arigl", "snapshot", "d.ari", "--mp4", "x.mp4"};
  const HostOptions a = parse_host_args(5, after);
  EXPECT_TRUE(a.mp4.empty());
  EXPECT_NE(misplaced_flag_note("arigl", a.doc_args).find("'--mp4'"), std::string::npos);
  EXPECT_NE(host_flags_help().find("--mp4 FILE"), std::string::npos);
  EXPECT_NE(host_flags_help().find("--seconds S"), std::string::npos);
}

TEST(AriadneHostCli, TimeoutIsSecondsAboveZero) {
  const char *ok[] = {"ari", "test", "--timeout", "2.5", "a.ari", "b.ari"};
  HostOptions o = parse_host_args(6, ok, {"--tap"});
  EXPECT_TRUE(o.error.empty()) << o.error;
  EXPECT_DOUBLE_EQ(o.timeout, 2.5);
  EXPECT_EQ(o.doc, "a.ari");
  EXPECT_EQ(o.doc_args, (std::vector<std::string>{"b.ari"})); // ari test reads them as documents
  for (const char *bad : {"0", "-1", "soon", "2s"}) {
    const char *argv[] = {"ari", "test", "--timeout", bad, "a.ari"};
    EXPECT_NE(parse_host_args(5, argv).error.find("--timeout needs a number of seconds"),
              std::string::npos)
        << bad;
  }
}

// ari test's --action-time: a program's time backstop in seconds, 0 for none; unset (below 0)
// means the run's timeout.
TEST(AriadneHostCli, ActionTimeIsSecondsFromZero) {
  const char *none[] = {"ari", "test", "a.ari"};
  EXPECT_LT(parse_host_args(3, none).action_time, 0.0); // the run's timeout
  for (const auto &[text, seconds] : {std::pair<const char *, double>{"0.1", 0.1}, {"0", 0.0}}) {
    const char *argv[] = {"ari", "test", "--action-time", text, "a.ari"};
    const HostOptions o = parse_host_args(5, argv);
    EXPECT_TRUE(o.error.empty()) << o.error;
    EXPECT_DOUBLE_EQ(o.action_time, seconds) << text;
    EXPECT_EQ(o.doc, "a.ari");
  }
  for (const char *bad : {"-1", "soon", "2s", "inf"}) {
    const char *argv[] = {"ari", "test", "--action-time", bad, "a.ari"};
    EXPECT_NE(parse_host_args(5, argv).error.find("--action-time needs a number of seconds"),
              std::string::npos)
        << bad;
  }
}

// ari test's --max-steps: a program's step cap, 0 for none; unset (below 0) means the app's
// default (ariadne.limits.action_max_steps, 5000).
TEST(AriadneHostCli, MaxStepsIsAWholeNumberFromZero) {
  const char *none[] = {"ari", "test", "a.ari"};
  EXPECT_LT(parse_host_args(3, none).max_steps, 0); // the app's default
  for (const auto &[text, steps] : {std::pair<const char *, std::int64_t>{"50000", 50000},
                                    {"0", 0},
                                    {"5000000000", 5000000000LL}}) {
    const char *argv[] = {"ari", "test", "--max-steps", text, "a.ari"};
    const HostOptions o = parse_host_args(5, argv);
    EXPECT_TRUE(o.error.empty()) << o.error;
    EXPECT_EQ(o.max_steps, steps) << text;
    EXPECT_EQ(o.doc, "a.ari");
  }
  const char *joined[] = {"ari", "test", "--max-steps=7", "a.ari"};
  EXPECT_EQ(parse_host_args(4, joined).max_steps, 7);
  for (const char *bad : {"-1", "lots", "1e5", "2.5"}) {
    const char *argv[] = {"ari", "test", "--max-steps", bad, "a.ari"};
    EXPECT_NE(
        parse_host_args(5, argv).error.find("--max-steps needs a whole number of steps, 0 or more"),
        std::string::npos)
        << bad;
  }
  const char *empty[] = {"ari", "test", "--max-steps", "", "a.ari"};
  EXPECT_FALSE(parse_host_args(5, empty).error.empty()); // the option parser's own refusal
}

TEST(AriadneHostCli, InfoTakesNoDocument) {
  const char *info[] = {"ari", "info", "--json"};
  const HostOptions o = parse_host_args(3, info, {"--json"});
  EXPECT_TRUE(o.error.empty()) << o.error;
  EXPECT_EQ(o.command, "info");
  EXPECT_TRUE(o.doc.empty());
  const char *run[] = {"ari", "run"};
  EXPECT_EQ(parse_host_args(2, run).error, "no document given"); // the others still need one
}

TEST(AriadneHostCli, ExtraFlagsEqualsFormsAndErrors) {
  const char *a1[] = {"arigl", "snapshot", "--terminal", "--width=80", "--ansi", "d.ari"};
  HostOptions o = parse_host_args(6, a1, {"--terminal"});
  EXPECT_TRUE(o.error.empty()) << o.error;
  EXPECT_EQ(o.extra_flags, (std::vector<std::string>{"--terminal"}));
  EXPECT_EQ(o.width, 80);
  EXPECT_TRUE(o.ansi);

  const char *a2[] = {"ari", "run", "--room", "x", "d.ari"};
  o = parse_host_args(5, a2);
  EXPECT_NE(o.error.find("unknown option '--room'"), std::string::npos) << o.error;

  const char *a3[] = {"ari", "run", "--fps", "fast", "d.ari"};
  EXPECT_FALSE(parse_host_args(5, a3).error.empty());

  const char *a4[] = {"ari", "run"};
  EXPECT_FALSE(parse_host_args(2, a4).error.empty()); // no document

  const char *a5[] = {"ari", "run", "--", "-odd.ari", "--x"};
  o = parse_host_args(5, a5);
  EXPECT_EQ(o.doc, "-odd.ari");
  EXPECT_EQ(o.doc_args, (std::vector<std::string>{"--x"}));

  const char *a6[] = {"ari", "--help"};
  EXPECT_TRUE(parse_host_args(2, a6).help);
}

TEST(AriadneHostCli, NetworkFlagsTurnItOnAndCheckTheirOrigins) {
  const char *none[] = {"ari", "run", "d.ari"};
  EXPECT_FALSE(parse_host_args(3, none).net.enabled) << "off by default";

  const char *flags[] = {"ari",
                         "run",
                         "--net-allow",
                         "https://tx.wtf",
                         "--net-allow=http://127.0.0.1:8080",
                         "--net-policy",
                         "nicotina.policy",
                         "--credential-store",
                         "nicotina",
                         "main.ari",
                         "--net-allow",
                         "https://evil.example"};
  HostOptions o = parse_host_args(12, flags);
  ASSERT_TRUE(o.error.empty()) << o.error;
  EXPECT_TRUE(o.net.enabled);
  EXPECT_EQ(o.net.allow, (std::vector<std::string>{"https://tx.wtf", "http://127.0.0.1:8080"}));
  EXPECT_EQ(o.net.policy_files, (std::vector<std::string>{"nicotina.policy"}));
  EXPECT_EQ(o.net.credential_store, "nicotina");
  EXPECT_EQ(o.doc, "main.ari");
  EXPECT_EQ(o.doc_args, (std::vector<std::string>{"--net-allow", "https://evil.example"}))
      << "after the document they are the document's";
  EXPECT_NE(misplaced_flag_note("ari", o.doc_args).find("'--net-allow'"), std::string::npos);

  const char *bare[] = {"arigl", "run", "--net", "d.ari"};
  o = parse_host_args(4, bare);
  EXPECT_TRUE(o.net.enabled);
  EXPECT_TRUE(o.net.allow.empty());
  const char *store_only[] = {"ari", "run", "--credential-store", "/tmp/c", "d.ari"};
  EXPECT_TRUE(parse_host_args(5, store_only).net.enabled) << "a credential store implies --net";

  const char *url[] = {"ari", "run", "--net-allow", "https://tx.wtf/api", "d.ari"};
  EXPECT_NE(parse_host_args(5, url).error.find("--net-allow: 'https://tx.wtf/api' is a URL"),
            std::string::npos);
  const char *creds[] = {"ari", "run", "--net-allow", "https://me:pw@tx.wtf", "d.ari"};
  EXPECT_NE(parse_host_args(5, creds).error.find("user info"), std::string::npos);
  const char *missing[] = {"ari", "run", "--net-allow"};
  EXPECT_NE(parse_host_args(3, missing).error.find("--net-allow needs a value"), std::string::npos)
      << parse_host_args(3, missing).error;
  const char *valued[] = {"ari", "run", "--net=yes", "d.ari"};
  EXPECT_NE(parse_host_args(4, valued).error.find("--net takes no value"), std::string::npos)
      << parse_host_args(4, valued).error;
  const char *guess[] = {"ari", "run", "--net-al", "https://tx.wtf", "d.ari"};
  EXPECT_NE(parse_host_args(5, guess).error.find("unknown option '--net-al'"), std::string::npos)
      << "no guessing at an abbreviated flag: " << parse_host_args(5, guess).error;
  EXPECT_NE(host_flags_help().find("--net-allow ORIGIN"), std::string::npos);

  const char *env[] = {
      "ari",    "run",  "--credential-env", "cvcpkg=CVCPKG_TOKEN", "--credential-env",
      "ci=X_1", "d.ari"};
  o = parse_host_args(7, env);
  ASSERT_TRUE(o.error.empty()) << o.error;
  EXPECT_TRUE(o.net.enabled) << "--credential-env implies --net";
  ASSERT_EQ(o.net.credential_env.size(), 2u);
  EXPECT_EQ(o.net.credential_env[0],
            (std::pair<std::string, std::string>{"cvcpkg", "CVCPKG_TOKEN"}));
  EXPECT_EQ(o.net.credential_env[1].second, "X_1");
  for (const char *bad :
       {"CVCPKG_TOKEN", "cvcpkg=", "=CVCPKG_TOKEN", "bad name=V", "c=1X", "c=X-Y"}) {
    const char *argv[] = {"ari", "run", "--credential-env", bad, "d.ari"};
    EXPECT_NE(parse_host_args(5, argv).error.find("--credential-env is NAME=VAR"),
              std::string::npos)
        << bad;
  }
}

TEST(AriadneHostCli, SignInFlags) {
  const char *a[] = {"ari",
                     "run",
                     "--oidc-issuer",
                     "https://id.example/realms/demo",
                     "--oidc-client",
                     "https://accounts.example=123=abc.apps",
                     "--oidc-redirect-uri=https://app.example/ari.html",
                     "--no-browser",
                     "d.ari",
                     "--no-browser"};
  HostOptions o = parse_host_args(10, a);
  ASSERT_TRUE(o.error.empty()) << o.error;
  EXPECT_TRUE(o.net.enabled) << "naming an issuer implies --net";
  ASSERT_EQ(o.net.oidc.issuers.size(), 1u);
  EXPECT_EQ(o.net.oidc.issuers[0], "https://id.example/realms/demo");
  ASSERT_EQ(o.net.oidc.clients.size(), 1u);
  EXPECT_EQ(o.net.oidc.clients[0].first, "https://accounts.example");
  EXPECT_EQ(o.net.oidc.clients[0].second, "123=abc.apps") << "the issuer ends at the first '='";
  EXPECT_EQ(o.net.oidc.redirect_uri, "https://app.example/ari.html");
  EXPECT_TRUE(o.net.oidc.no_browser);
  ASSERT_EQ(o.doc_args.size(), 1u) << "after the document, --no-browser is the document's";
  EXPECT_NE(host_flags_help().find("--oidc-issuer ISSUER"), std::string::npos);
  for (const char *bad : {"http://id.example", "https://id.example/?q=1", "id.example"}) {
    const char *argv[] = {"ari", "run", "--oidc-issuer", bad, "d.ari"};
    EXPECT_NE(parse_host_args(5, argv).error.find("--oidc-issuer"), std::string::npos) << bad;
  }
  for (const char *bad : {"https://id.example", "https://id.example=", "=client", "http://x=y"}) {
    const char *argv[] = {"ari", "run", "--oidc-client", bad, "d.ari"};
    EXPECT_NE(parse_host_args(5, argv).error.find("--oidc-client is ISSUER=CLIENT_ID"),
              std::string::npos)
        << bad;
  }
}

// ── parsing a document's arguments ──────────────────────────────────────────────────────────────

TEST(AriadneHostCli, GraphicsImageAndCellSizeFlags) {
  const char *a1[] = {"ari",           "snapshot",           "--graphics",  "kitty", "--image",
                      "photo=a=b.png", "--image=logo=l.png", "--cell-size", "9x17",  "doc.ari"};
  HostOptions o = parse_host_args(10, a1);
  ASSERT_TRUE(o.error.empty()) << o.error;
  EXPECT_EQ(o.graphics, "kitty");
  ASSERT_EQ(o.images.size(), 2u);
  EXPECT_EQ(o.images[0].first, "photo");
  EXPECT_EQ(o.images[0].second, "a=b.png") << "the name ends at the first '='";
  EXPECT_EQ(o.images[1].first, "logo");
  EXPECT_EQ(o.cell_w, 9);
  EXPECT_EQ(o.cell_h, 17);
  EXPECT_EQ(o.doc, "doc.ari");

  const char *iterm[] = {"ari", "run", "--graphics", "iterm", "d.ari"};
  EXPECT_EQ(parse_host_args(5, iterm).graphics, "iterm");
  const char *bad_mode[] = {"ari", "run", "--graphics", "blocks", "d.ari"};
  EXPECT_NE(parse_host_args(5, bad_mode).error.find("--graphics"), std::string::npos);
  const char *bad_image[] = {"ari", "run", "--image", "photo.png", "d.ari"};
  EXPECT_NE(parse_host_args(5, bad_image).error.find("NAME=FILE"), std::string::npos);
  const char *bad_cell[] = {"ari", "snapshot", "--cell-size", "9", "d.ari"};
  EXPECT_NE(parse_host_args(5, bad_cell).error.find("WxH"), std::string::npos);
  const char *zero_cell[] = {"ari", "snapshot", "--cell-size", "0x16", "d.ari"};
  EXPECT_FALSE(parse_host_args(5, zero_cell).error.empty());
  // After the document they are the document's, and ari says so.
  const char *after[] = {"ari", "run", "d.ari", "--graphics", "sixel"};
  o = parse_host_args(5, after);
  EXPECT_TRUE(o.graphics.empty());
  EXPECT_NE(misplaced_flag_note("ari", o.doc_args).find("'--graphics'"), std::string::npos);
}

// --set KEY=VALUE collects in order (the value keeps any '=' of its own), and the runtime writes
// each under the document's state root before the document loads, so its nodes seed from it.
TEST(AriadneHostCli, SetWritesStateKeysBeforeTheDocument) {
  const char *a[] = {"arigl", "snapshot", "--set",  "world.preset=2", "--set=/abs.key=a=b",
                     "--set", "empty=",   "doc.ari"};
  HostOptions o = parse_host_args(8, a);
  ASSERT_TRUE(o.error.empty()) << o.error;
  ASSERT_EQ(o.sets.size(), 3u);
  EXPECT_EQ(o.sets[0], std::make_pair(std::string("world.preset"), std::string("2")));
  EXPECT_EQ(o.sets[1], std::make_pair(std::string("/abs.key"), std::string("a=b")));
  EXPECT_EQ(o.sets[2], std::make_pair(std::string("empty"), std::string()));
  EXPECT_EQ(o.doc, "doc.ari");
  const char *bad[] = {"ari", "run", "--set", "novalue", "d.ari"};
  EXPECT_NE(parse_host_args(5, bad).error.find("--set is KEY=VALUE"), std::string::npos);
  const char *nokey[] = {"ari", "run", "--set", "=1", "d.ari"};
  EXPECT_FALSE(parse_host_args(5, nokey).error.empty());

  cvc::app app;
  apply_state_sets(app, "ui.docs.t", o.sets);
  auto &st = cvc::state::instance(app);
  EXPECT_EQ(st("ui.docs.t.world.preset").value(), "2");
  EXPECT_EQ(st("abs.key").value(), "a=b") << "a leading '/' is from the app's root";
  EXPECT_DOUBLE_EQ(st("ui.docs.t.world.preset").value<double>(), 2.0);
}

// The views' --set keys (under viewers., relative or absolute) are the ones a scene host writes
// again after the load, over the first framing of the camera; the rest are not, so nothing the
// document changed while it loaded is undone.
TEST(AriadneHostCli, ViewSetsAreTheOnesUnderViewers) {
  const std::vector<std::pair<std::string, std::string>> sets = {
      {"world.preset", "2"},
      {"viewers.main.camera.orbit.center.x", "22"},
      {"/ui.docs.ari.viewers.main.camera.mode", "0"},
      {"/viewers.side.camera.orbit.distance", "40"},
      {"myviewers.x", "1"},
      {"/abs.key", "a"},
      {"viewers.main.camera.orbit.distance", "30"}};
  const auto views = view_state_sets(sets);
  ASSERT_EQ(views.size(), 4u);
  EXPECT_EQ(views[0].first, "viewers.main.camera.orbit.center.x");
  EXPECT_EQ(views[1].first, "/ui.docs.ari.viewers.main.camera.mode");
  EXPECT_EQ(views[2].first, "/viewers.side.camera.orbit.distance");
  EXPECT_EQ(views[3].first, "viewers.main.camera.orbit.distance") << "in --set's order";

  // Written again after something overwrote them (the framing), they hold --set's values.
  cvc::app app;
  apply_state_sets(app, "ui.docs.t", sets);
  auto &st = cvc::state::instance(app);
  st("ui.docs.t.viewers.main.camera.orbit.center.x").value(std::string("150"));
  st("ui.docs.t.world.preset").value(std::string("3")); // the document's own change
  apply_state_sets(app, "ui.docs.t", views);
  EXPECT_EQ(st("ui.docs.t.viewers.main.camera.orbit.center.x").value(), "22");
  EXPECT_EQ(st("ui.docs.t.world.preset").value(), "3") << "a key outside viewers. is left alone";
}

// --exec-policy names the app scheduler's policy, which apply_exec_policy puts where the app reads
// it when it builds the scheduler; without it the scheduler keeps round_robin.
TEST(AriadneHostCli, ExecPolicyIsTheSchedulersPolicy) {
  const char *a[] = {"ari", "run", "--exec-policy", "priority", "doc.ari"};
  HostOptions o = parse_host_args(5, a);
  ASSERT_TRUE(o.error.empty()) << o.error;
  EXPECT_EQ(o.exec_policy, "priority");
  cvc::app app;
  apply_exec_policy(app, o);
  EXPECT_EQ(app.exec_scheduler().policy(), se::scheduling_policy::priority);

  const char *rr[] = {"arigl", "snapshot", "--exec-policy=priority_rr", "doc.ari"};
  cvc::app app_rr;
  apply_exec_policy(app_rr, parse_host_args(4, rr));
  EXPECT_EQ(app_rr.exec_scheduler().policy(), se::scheduling_policy::priority_rr);

  const char *none[] = {"ari", "run", "doc.ari"};
  cvc::app plain;
  apply_exec_policy(plain, parse_host_args(3, none));
  EXPECT_EQ(plain.exec_scheduler().policy(), se::scheduling_policy::round_robin);

  const char *bad[] = {"ari", "run", "--exec-policy", "fifo", "d.ari"};
  EXPECT_NE(parse_host_args(5, bad).error.find("--exec-policy is round_robin, priority or "
                                               "priority_rr"),
            std::string::npos);
}

TEST(AriadneDocArgs, ParsesOptionsBoolsAndPositionals) {
  const DocumentArgs a = parse_document_args(
      conf_spec(), {"--room", "standup", "--camera", "--peers=3", "--scale", "0.5", "notes.txt"});
  EXPECT_TRUE(a.errors.empty()) << a.errors.front();
  EXPECT_FALSE(a.help);
  EXPECT_EQ(value_of(a, "room"), "standup");
  EXPECT_EQ(value_of(a, "camera"), "true");
  EXPECT_EQ(value_of(a, "peers"), "3");
  EXPECT_EQ(value_of(a, "scale"), "0.5");
  EXPECT_EQ(value_of(a, "file"), "notes.txt");
}

TEST(AriadneDocArgs, DefaultsNegationRepeatsAndDoubleDash) {
  const std::vector<ArgSpec> spec = conf_spec();
  DocumentArgs a = parse_document_args(spec, {});
  EXPECT_TRUE(a.errors.empty());
  EXPECT_EQ(value_of(a, "room"), "lobby"); // defaults fill in
  EXPECT_EQ(value_of(a, "peers"), "8");
  EXPECT_EQ(value_of(a, "camera"), "<absent>"); // no default, not given: absent
  a = parse_document_args(spec, {"--camera", "--no-camera", "--room", "a", "--room", "b"});
  EXPECT_EQ(value_of(a, "camera"), "false");
  EXPECT_EQ(value_of(a, "room"), "b"); // the last one wins
  a = parse_document_args(spec, {"--", "--not-an-option"});
  EXPECT_TRUE(a.errors.empty());
  EXPECT_EQ(value_of(a, "file"), "--not-an-option");
  a = parse_document_args(spec, {"--peers", "-3"}); // a negative number is a value
  EXPECT_EQ(value_of(a, "peers"), "-3");
  a = parse_document_args(spec, {"-h"});
  EXPECT_TRUE(a.help);
}

TEST(AriadneDocArgs, ReportsEveryProblem) {
  const DocumentArgs a =
      parse_document_args(conf_spec(), {"--bogus", "--peers", "many", "--camera=maybe", "one.txt",
                                        "two.txt", "--room"});
  ASSERT_EQ(a.errors.size(), 5u);
  EXPECT_NE(a.errors[0].find("unknown option '--bogus'"), std::string::npos);
  EXPECT_NE(a.errors[1].find("'many' is not an int"), std::string::npos);
  EXPECT_NE(a.errors[2].find("'maybe' is not a bool"), std::string::npos);
  EXPECT_NE(a.errors[3].find("unexpected argument 'two.txt'"), std::string::npos);
  EXPECT_NE(a.errors[4].find("--room needs a string value"), std::string::npos);

  ArgSpec need;
  need.name = "token";
  need.required = true;
  EXPECT_EQ(parse_document_args({need}, {}).errors,
            (std::vector<std::string>{"missing required --token"}));
}

TEST(AriadneDocArgs, UsageListsEveryArgument) {
  const std::string u = format_document_usage("ari run conf.ari", "Join a call.", conf_spec());
  EXPECT_NE(u.find("usage: ari run conf.ari [options] [file]"), std::string::npos) << u;
  EXPECT_NE(u.find("Join a call."), std::string::npos) << u;
  EXPECT_NE(u.find("--room <string>"), std::string::npos) << u;
  EXPECT_NE(u.find("Room to join (default: lobby)"), std::string::npos) << u;
  EXPECT_NE(u.find("--camera "), std::string::npos) << u; // a bool takes no value
  EXPECT_NE(u.find("-h, --help"), std::string::npos) << u;
}

TEST(AriadneDocArgs, LoaderRejectsAMalformedSpec) {
  REQUIRE_YAML();
  const auto fails = [](const std::string &args, const std::string &want) {
    LoadResult lr = fresh_load("meta: {min_libcvc: 3.4.0}\nargs:\n" + args + "root: []\n");
    EXPECT_FALSE(lr.ok) << args;
    EXPECT_NE(lr.error.find(want), std::string::npos) << lr.error;
  };
  fails("  n: {type: number}\n", "unknown type 'number'");
  fails("  n: {type: int, default: lots}\n", "default 'lots' is not an int");
  fails("  help: bool\n", "not a valid argument name");
  fails("  9lives: bool\n", "not a valid argument name");
  fails("  f: {type: bool, positional: true}\n", "cannot be a bool");
  fails("  a: {positional: true}\n  b: {positional: true, required: true}\n",
        "a required positional cannot follow an optional one");
  LoadResult ok = fresh_load("meta: {min_libcvc: 3.4.0}\nargs:\n  v: bool\nroot: []\n");
  ASSERT_TRUE(ok.ok) << ok.error;
  EXPECT_TRUE(ok.has_args_block);
  ASSERT_EQ(ok.args.size(), 1u);
  EXPECT_EQ(ok.args[0].type, ArgSpec::Type::Boolean);
}

// ── the arguments on the tree ───────────────────────────────────────────────────────────────────

TEST(AriadneDocArgs, AppRuntimePublishesThemBeforeInitRuns) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("publish"), "conf.ari", kConfDoc);
  cvc::app app;
  FtxuiBackend be; // an inert stub without FTXUI; this test never draws
  AppRuntime art(app, "ui.docs.conf");
  art.set_backend(be);
  art.set_document_args({"--room", "standup", "--peers", "3", "--camera"});
  const std::vector<std::string> warns = art.load(doc.string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  EXPECT_TRUE(art.has_args_block());
  // init: ran after the arguments were on the tree.
  EXPECT_EQ(val(app, "ui.docs.conf.got.room"), "standup");
  EXPECT_EQ(val(app, "ui.docs.conf.got.argc"), "5");
  // argv: the strings as given, as a DSL list.
  const se::value_t argv = data_of(app, "ui.docs.conf.argv");
  const auto *list = std::get_if<se::list_ptr>(&argv.v);
  ASSERT_TRUE(list && *list);
  ASSERT_EQ((*list)->size(), 5u);
  EXPECT_EQ(std::get<std::string>((*list)->at(1).v), "standup");
  EXPECT_EQ(val(app, "ui.docs.conf.argv"), "--room standup --peers 3 --camera");
  // args.<name>: canonical text plus the typed value.
  EXPECT_EQ(val(app, "ui.docs.conf.args.peers"), "3");
  EXPECT_EQ(std::get<int64_t>(data_of(app, "ui.docs.conf.args.peers").v), 3);
  EXPECT_TRUE(std::get<bool>(data_of(app, "ui.docs.conf.args.camera").v));
  EXPECT_EQ(cvc::state::instance(app).findDescendant("ui.docs.conf.args.scale"), nullptr);
  // args: the whole set as one dict.
  const se::value_t all = data_of(app, "ui.docs.conf.args");
  const auto *dict = std::get_if<se::dict_ptr>(&all.v);
  ASSERT_TRUE(dict && *dict);
  EXPECT_EQ((*dict)->size(), 3u); // room, camera, peers (scale and file were not given)
}

TEST(AriadneDocArgs, ADocumentCannotRewriteItsArguments) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("readonly"), "ro.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "args:\n  room: {default: lobby}\n"
                             "init: |\n"
                             "  (state-set \"args.room\" \"hijacked\")\n"
                             "root:\n  - text: hi\n"
                             "on_tick: |\n"
                             "  (state-set \"argv\" \"rewritten\")\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.ro");
  art.set_backend(be);
  art.set_document_args({"--room", "standup"});
  const std::vector<std::string> warns = art.load(doc.string());
  for (int i = 0; i < 3; ++i)
    art.drain();
  EXPECT_EQ(val(app, "ui.docs.ro.args.room"), "standup");
  EXPECT_EQ(val(app, "ui.docs.ro.argv"), "--room standup");
  // The refused write in init: is reported, not silent.
  bool reported = false;
  for (const std::string &w : warns)
    reported = reported || w.find("init:") != std::string::npos;
  EXPECT_TRUE(reported);
}

TEST(AriadneDocArgs, HelpAndBadArgumentsStopTheLoadWithUsage) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("usage"), "conf.ari", kConfDoc);
  cvc::app app;
  FtxuiBackend be;
  {
    AppRuntime art(app, "ui.docs.a");
    art.set_backend(be);
    art.set_document_args({"--help"}, "ari run conf.ari");
    try {
      art.load(doc.string());
      FAIL() << "--help must stop the load";
    } catch (const document_args_error &e) {
      EXPECT_TRUE(e.help);
      EXPECT_NE(e.usage.find("usage: ari run conf.ari"), std::string::npos) << e.usage;
    }
    EXPECT_EQ(cvc::state::instance(app).findDescendant("ui.docs.a.got"), nullptr); // no init:
  }
  {
    AppRuntime art(app, "ui.docs.b");
    art.set_backend(be);
    art.set_document_args({"--bogus"});
    try {
      art.load(doc.string());
      FAIL() << "an unknown option must stop the load";
    } catch (const document_args_error &e) {
      EXPECT_FALSE(e.help);
      EXPECT_NE(std::string(e.what()).find("unknown option '--bogus'"), std::string::npos);
    }
  }
  {
    AppRuntime art(app, "ui.docs.c"); // a check: arguments are not validated, defaults apply
    art.set_backend(be);
    art.set_document_args({"--bogus"}, "", /*validate=*/false);
    EXPECT_NO_THROW(art.load(doc.string()));
    EXPECT_EQ(val(app, "ui.docs.c.args.room"), "lobby");
  }
}

TEST(AriadneDocArgs, WithoutAnArgsBlockTheDocumentGetsRawArgv) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("raw"), "raw.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "init: |\n"
                             "  (state-set \"first\" (car (state-data-get \"argv\")))\n"
                             "root:\n  - text: hi\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.raw");
  art.set_backend(be);
  art.set_document_args({"--anything", "goes"});
  EXPECT_NO_THROW(art.load(doc.string()));
  EXPECT_FALSE(art.has_args_block());
  EXPECT_EQ(val(app, "ui.docs.raw.first"), "--anything");
  EXPECT_EQ(cvc::state::instance(app).findDescendant("ui.docs.raw.args"), nullptr);
}

// ── a script's command line (script_args.h): cvc exec's argv and parse-args ───────────────────

namespace {

// A script run as cvc exec runs one: a scheduler of its own over `app`'s tree, the state
// intrinsics, the script's argv on the tree and parse-args bound. Everything is the run's own;
// nothing is kept anywhere else.
struct ScriptRun {
  cvc::app &app;
  se::scheduler sched;
  se::memory_tracker tracker;
  se::intrinsics_context ictx;
  ScriptArgs args;
  se::environment_ptr env;

  ScriptRun(cvc::app &a, std::vector<std::string> argv) : app(a) {
    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app);
    ictx.tracker = &tracker;
    ictx.proc = se::make_process();
    ictx.proc->status = se::process_status::ready;
    ictx.spawn_context = se::make_spawn_context();
    sched.set_watch_root(&cvc::state::instance(app));
    env = se::builtins::make_default_environment();
    se::register_intrinsics(env, &ictx);
    args.invocation = "cvc exec -f s.sx";
    args.argv = std::move(argv);
    publish_script_argv(app, args);
    bind_parse_args(app, env, sched, args);
  }

  int run(const std::string &script) {
    se::execute_options opts;
    opts.env = env;
    const int pid = sched.execute(script, opts);
    sched.run_steps(1000000);
    return pid;
  }

  se::process_status status(int pid) const {
    const std::optional<se::process_info> info = sched.get_process_info(pid);
    return info ? info->status : se::process_status::terminated;
  }

  std::string result(int pid) const {
    const std::optional<se::value_t> r = sched.get_result(pid);
    return r ? se::to_string(*r) : "<none: " + sched.get_exit_error(pid).value_or("") + ">";
  }
};

const char *const kGreetArgs = "\"Say hello to someone.\"\n"
                               "  '(name string positional #t required #t help \"who to greet\")\n"
                               "  '(times int default 1 help \"how many times\")";

se::value_t word(const char *w) { return se::value_t(se::symbol{w}); }

// The message the dsl_error script_arg_specs throws for `entries`, or "" when it throws none.
std::string spec_refusal(std::vector<se::value_t> entries) {
  try {
    script_arg_specs(entries);
  } catch (const se::dsl_error &e) {
    return e.class_name() + ": " + e.what();
  }
  return {};
}

} // namespace

// The entries of parse-args are an args: block's: the same specs, so the same usage.
TEST(AriadneScriptArgs, TheEntriesAreAnArgsBlocksSpecs) {
  REQUIRE_YAML();
  const std::vector<ArgSpec> spec = script_arg_specs(std::vector<se::value_t>{
      se::make_list({word("room"), word("string"), word("default"),
                     se::value_t(std::string("lobby")), word("help"),
                     se::value_t(std::string("Room to join"))}),
      se::make_list({se::value_t(std::string("camera")), se::value_t(std::string("bool")),
                     se::value_t(std::string("help")),
                     se::value_t(std::string("Use the real camera"))}),
      se::make_list({word("peers"), word("int"), word("default"), se::value_t(int64_t{8})}),
      se::make_list({word("scale"), word("float")}),
      se::make_list({word("file"), word("positional"), se::value_t(true)}), // a string by default
  });
  const std::vector<ArgSpec> want = conf_spec();
  ASSERT_EQ(spec.size(), want.size());
  for (std::size_t i = 0; i < want.size(); ++i) {
    EXPECT_EQ(spec[i].name, want[i].name);
    EXPECT_EQ(spec[i].type, want[i].type) << want[i].name;
    EXPECT_EQ(spec[i].help, want[i].help) << want[i].name;
    EXPECT_EQ(spec[i].has_default, want[i].has_default) << want[i].name;
    EXPECT_EQ(spec[i].default_value, want[i].default_value) << want[i].name;
    EXPECT_EQ(spec[i].positional, want[i].positional) << want[i].name;
    EXPECT_EQ(spec[i].required, want[i].required) << want[i].name;
  }
  EXPECT_EQ(format_document_usage("x", "Join a call.", spec),
            format_document_usage("x", "Join a call.", want));
  // A default is made canonical as an args: block's is: a bool #t is "true", 2.50 is as written.
  const std::vector<ArgSpec> d = script_arg_specs(std::vector<se::value_t>{
      se::make_list({word("v"), word("bool"), word("default"), se::value_t(true)}),
      se::make_list({word("k"), word("float"), word("default"), se::value_t(2.5)})});
  EXPECT_EQ(d[0].default_value, "true");
  EXPECT_EQ(d[1].default_value, "2.5");
}

// A bad entry is the script's mistake: a TypeError or a ValueError, with the args: block's words.
TEST(AriadneScriptArgs, ABadEntryRaises) {
  const se::value_t s = se::value_t(std::string("s"));
  EXPECT_EQ(spec_refusal({s}),
            "TypeError: parse-args: an argument is a list, its name first, not \"s\"");
  EXPECT_EQ(spec_refusal({se::make_list({se::value_t(int64_t{1})})}),
            "TypeError: parse-args: an argument's name is a symbol or a string, not 1");
  EXPECT_NE(spec_refusal({se::make_list({word("help")})}).find("not a valid argument name"),
            std::string::npos);
  EXPECT_NE(spec_refusal({se::make_list({word("a")}), se::make_list({word("a")})})
                .find("'a' is declared more than once"),
            std::string::npos);
  EXPECT_EQ(spec_refusal({se::make_list({word("n"), word("integer")})}),
            "ValueError: parse-args: args.n: unknown type 'integer' (string, bool, int or float)");
  EXPECT_EQ(spec_refusal({se::make_list({word("n"), word("int"), word("default")})}),
            "ValueError: parse-args: args.n: default has no value");
  EXPECT_EQ(spec_refusal({se::make_list({word("n"), word("int"), word("default"), s})}),
            "ValueError: parse-args: args.n: default 's' is not an int");
  EXPECT_EQ(
      spec_refusal({se::make_list({word("n"), word("int"), word("default"), se::make_list()})}),
      "TypeError: parse-args: args.n: default is a string, an int, a float or a bool, not ()");
  EXPECT_EQ(spec_refusal({se::make_list({word("n"), word("int"), word("help"), word("x")})}),
            "TypeError: parse-args: args.n: help is a string, not x");
  EXPECT_EQ(spec_refusal({se::make_list({word("n"), word("int"), word("positional"), s})}),
            "TypeError: parse-args: args.n: positional is #t or #f, not \"s\"");
  EXPECT_EQ(spec_refusal({se::make_list({word("n"), word("int"), word("short"), s})}),
            "ValueError: parse-args: args.n: unknown key 'short' (default, help, required or "
            "positional)");
  EXPECT_EQ(spec_refusal(
                {se::make_list({word("f"), word("bool"), word("positional"), se::value_t(true)})}),
            "ValueError: parse-args: args.f: a positional argument cannot be a bool");
  EXPECT_EQ(spec_refusal({se::make_list({word("a"), word("positional"), se::value_t(true)}),
                          se::make_list({word("b"), word("positional"), se::value_t(true),
                                         word("required"), se::value_t(true)})}),
            "ValueError: parse-args: args.b: a required positional cannot follow an optional one");
}

// parse-args gives the script a dict of its typed arguments and publishes them next to argv, as
// a document's are published: argv a list, args.<name> canonical text with the typed value as its
// data, args the dict.
TEST(AriadneScriptArgs, ParseArgsGivesAndPublishesTheTypedArguments) {
  cvc::app app;
  ScriptRun s(app, {"Ada", "--times", "2"});
  const int pid = s.run(std::string("(begin (set a (parse-args ") + kGreetArgs +
                        "))\n (list (get-attr a \"name\") (get-attr a \"times\")"
                        " (state-get \"args.times\") @argv))");
  EXPECT_EQ(s.result(pid), "(\"Ada\" 2 \"2\" \"Ada --times 2\")");
  EXPECT_FALSE(s.args.exit);
  const se::value_t argv = data_of(app, "argv");
  const auto *list = std::get_if<se::list_ptr>(&argv.v);
  ASSERT_TRUE(list && *list);
  EXPECT_EQ((*list)->size(), 3u);
  EXPECT_EQ(std::get<int64_t>(data_of(app, "args.times").v), 2);
  EXPECT_EQ(val(app, "args.name"), "Ada");
  // The dict the script got is its own: changing it leaves the published one alone.
  const int again = s.run(std::string("(begin (set a (parse-args ") + kGreetArgs +
                          "))\n (set-attr a \"times\" 9) (get-attr (state-data-get \"args\") "
                          "\"times\"))");
  EXPECT_EQ(s.result(again), "2");
}

// --help, or arguments that don't match, end the run: the script's process and the others are
// killed, nothing after parse-args runs, and ScriptArgs::exit says what the host prints.
TEST(AriadneScriptArgs, HelpOrABadArgumentEndsTheRun) {
  const std::string script =
      std::string("(begin (set kid (spawn \"(begin (sleep 30) (state-set \\\"kid\\\" 1))\"))\n"
                  " (sleep 0.01) (parse-args ") +
      kGreetArgs + ")\n (state-set \"after\" \"ran\") kid)";
  {
    cvc::app app;
    ScriptRun s(app, {"--help"});
    const int pid = s.run(script);
    ASSERT_TRUE(s.args.exit);
    EXPECT_TRUE(s.args.exit->help);
    EXPECT_EQ(s.args.exit->usage.rfind("usage: cvc exec -f s.sx [options] <name>\n\nSay hello to "
                                       "someone.\n",
                                       0),
              0u)
        << s.args.exit->usage;
    EXPECT_EQ(s.status(pid), se::process_status::killed);
    EXPECT_EQ(cvc::state::instance(app).findDescendant("after"), nullptr) << "nothing after it ran";
    for (const se::process_info &p : s.sched.list_processes())
      EXPECT_TRUE(se::is_finished(p.status)) << "pid " << p.pid << " outlived the run";
    EXPECT_EQ(cvc::state::instance(app).findDescendant("args"), nullptr) << "nothing published";
  }
  {
    cvc::app app;
    ScriptRun s(app, {"Ada", "--times", "many", "extra"});
    const int pid = s.run(script);
    ASSERT_TRUE(s.args.exit);
    EXPECT_FALSE(s.args.exit->help);
    EXPECT_EQ(s.args.exit->what, "--times: 'many' is not an int; unexpected argument 'extra'");
    EXPECT_EQ(s.status(pid), se::process_status::killed);
    EXPECT_EQ(cvc::state::instance(app).findDescendant("after"), nullptr);
  }
  {
    // --help wins over an error, as it does for a document.
    cvc::app app;
    ScriptRun s(app, {"--bogus", "-h"});
    s.run(script);
    ASSERT_TRUE(s.args.exit);
    EXPECT_TRUE(s.args.exit->help);
  }
}

// No singletons: each app's tree has its own command line, and each run its own parse-args, so two
// scripts in one process never see each other's arguments or exit.
TEST(AriadneScriptArgs, TwoAppsEachHaveTheirOwnCommandLine) {
  cvc::app app1;
  cvc::app app2;
  ScriptRun one(app1, {"Ada", "--times", "2"});
  ScriptRun two(app2, {"--help"});
  // Both are published before either runs.
  EXPECT_EQ(val(app1, "argv"), "Ada --times 2");
  EXPECT_EQ(val(app2, "argv"), "--help");
  const std::string script = std::string("(begin (set a (parse-args ") + kGreetArgs +
                             "))\n (list (get-attr a \"name\") (get-attr a \"times\")))";
  const int p2 = two.run(script);
  const int p1 = one.run(script);
  EXPECT_EQ(one.result(p1), "(\"Ada\" 2)");
  EXPECT_FALSE(one.args.exit);
  ASSERT_TRUE(two.args.exit);
  EXPECT_TRUE(two.args.exit->help);
  EXPECT_EQ(two.status(p2), se::process_status::killed);
  EXPECT_EQ(val(app1, "args.name"), "Ada");
  EXPECT_EQ(cvc::state::instance(app2).findDescendant("args"), nullptr);
  // A third app with no arguments: an empty argv, and the required name is missing.
  cvc::app app3;
  ScriptRun three(app3, {});
  const se::value_t argv = data_of(app3, "argv");
  const auto *list = std::get_if<se::list_ptr>(&argv.v);
  ASSERT_TRUE(list && *list);
  EXPECT_TRUE((*list)->empty());
  three.run(script);
  ASSERT_TRUE(three.args.exit);
  EXPECT_EQ(three.args.exit->what, "missing <name>");
  EXPECT_EQ(val(app1, "argv"), "Ada --times 2");
}

TEST(AriadneDocArgs, AModuleSeesThemOnlyThroughAReadOnlyGrant) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("mount");
  const fs::path frag =
      write(dir, "peek.ari",
            "init: |\n"
            "  (state-set \"seen\" (if (state-exists \"args\")\n"
            "                        (get-attr (state-data-get \"args\") \"room\") \"none\"))\n"
            "  (state-set \"seen_argv\" (if (state-exists \"argv\") \"yes\" \"no\"))\n"
            "root:\n  - text: peek\n");
  const fs::path doc = write(dir, "parent.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "args:\n  room: {default: lobby}\n"
                             "root:\n"
                             "  - load: " +
                                 frag.string() +
                                 "\n"
                                 "    as: granted\n"
                                 "    link:\n"
                                 "      args: {to: args, mode: ro}\n"
                                 "  - load: " +
                                 frag.string() +
                                 "\n"
                                 "    as: denied\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.p");
  art.set_backend(be);
  art.set_document_args({"--room", "standup"});
  art.load(doc.string());
  art.runtime().render(); // the reconcile mounts both modules, wires the hole, runs their init:
  EXPECT_EQ(val(app, "ui.docs.p.includes.granted.seen"), "standup");
  EXPECT_EQ(val(app, "ui.docs.p.includes.denied.seen"), "none");
  EXPECT_EQ(val(app, "ui.docs.p.includes.granted.seen_argv"), "no"); // granted args, not argv
  EXPECT_EQ(val(app, "ui.docs.p.includes.denied.seen_argv"), "no");
}

// A hole on an interior node grants the subtree under it: a module's programs read the parent's
// parsed reply through it, write it only through a read-write grant, and reach nothing else.
TEST(AriadneLinkHoles, ASubtreeGrantReachesItsDescendantsOnly) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("subtree");
  const fs::path frag = write(
      dir, "view.ari",
      "init: |\n"
      "  (state-set \"first\" (state-get \"tree.packages.0.name\"))\n"
      "  (state-set \"count\" (length (state-children \"tree.packages\")))\n"
      "  (state-set \"meta\" (if (state-exists \"tree.meta\")\n"
      "                        (get-attr (state-data-get \"tree.meta\") \"total\") \"none\"))\n"
      "  (state-set \"peek\" (if (state-exists \"search.secret\") \"leak\" \"none\"))\n"
      "  (state-set \"tree.packages.0.seen\" \"yes\")\n"
      "root:\n  - text: view\n");
  const fs::path doc = write(dir, "parent.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "init: |\n"
                             "  (state-set \"search.res.packages.0.name\" \"zstd\")\n"
                             "  (state-set \"search.res.packages.1.name\" \"lz4\")\n"
                             "  (state-data-set \"search.res.meta\" (dict \"total\" 2))\n"
                             "  (state-set \"search.secret\" \"s3cret\")\n"
                             "root:\n"
                             "  - load: " +
                                 frag.string() +
                                 "\n"
                                 "    as: ro\n"
                                 "    link:\n"
                                 "      tree: {to: search.res, mode: ro}\n"
                                 "  - load: " +
                                 frag.string() +
                                 "\n"
                                 "    as: rw\n"
                                 "    link:\n"
                                 "      tree: search.res\n"
                                 "  - load: " +
                                 frag.string() +
                                 "\n"
                                 "    as: denied\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.p");
  art.set_backend(be);
  art.load(doc.string());
  art.runtime().render(); // the reconcile mounts the modules, wires the holes, runs their init:
  for (const char *as : {"ro", "rw"}) {
    const std::string at = std::string("ui.docs.p.includes.") + as + ".";
    EXPECT_EQ(val(app, at + "first"), "zstd") << as;
    EXPECT_EQ(val(app, at + "count"), "4") << as; // packages.0, .0.name, .1, .1.name
    EXPECT_EQ(val(app, at + "meta"), "2") << as;
    EXPECT_EQ(val(app, at + "peek"), "none") << as; // the parent outside the target stays out
  }
  // Only the read-write grant wrote the parent; the read-only one's write stayed in the module.
  EXPECT_EQ(val(app, "ui.docs.p.search.res.packages.0.seen"), "yes");
  EXPECT_EQ(val(app, "ui.docs.p.includes.ro.tree.packages.0.seen"), "yes");
  EXPECT_EQ(val(app, "ui.docs.p.includes.rw.tree.packages.0.seen"), "");
  EXPECT_EQ(val(app, "ui.docs.p.includes.denied.first"), "");
  EXPECT_EQ(val(app, "ui.docs.p.includes.denied.count"), "0");
}

// ── host verbs and init: diagnostics ────────────────────────────────────────────────────────────

// A load:ed module's init: has (has? ...) for the same host, as the document's init: and every
// action do, so it can guard an optional host function the documented way.
TEST(AriadneHostVerbs, AModulesInitAsksHas) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("mount_has");
  write(dir, "mod.ari",
        "init: |\n"
        "  (state-set \"verb\" (if (has? \"module-probe-verb\") \"yes\" \"no\"))\n"
        "  (state-set \"absent\" (if (has? \"no-such-verb\") \"yes\" \"no\"))\n"
        "root: [ { text: m } ]\n");
  const fs::path doc = write(dir, "p.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "root:\n  - load: mod.ari\n    as: m\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.mh");
  art.set_backend(be);
  art.register_verb("module-probe-verb", [] {});
  art.load(doc.string());
  art.runtime().render(); // mounts the module and runs its init:
  EXPECT_EQ(val(app, "ui.docs.mh.includes.m.verb"), "yes");
  EXPECT_EQ(val(app, "ui.docs.mh.includes.m.absent"), "no");
  const std::vector<std::string> warnings = art.take_warnings();
  EXPECT_TRUE(warnings.empty()) << warnings.front();
}

// ── state: (§5.3) ───────────────────────────────────────────────────────────────────────────────

// The document's state: is on the tree under its prefix before init: runs: init: reads a seed and
// overrides another, an app-root key lands at the root, and a widget's def: does not replace a
// seed.
TEST(AriadneState, AppRuntimeWritesItBeforeInit) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("state_doc"), "s.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "state:\n"
                             "  run: {crop: 600, paused: 0}\n"
                             "  view.camera: follow\n"
                             "  /state_test_theme: dark\n"
                             "  pos: [1, 2, 3]\n"
                             "  empty:\n"
                             "init: |\n"
                             "  (begin (state-set \"got.crop\" (state-get \"run.crop\"))\n"
                             "         (state-set \"run.paused\" \"1\"))\n"
                             "windows:\n"
                             "  - window: W\n"
                             "    children:\n"
                             "      - slider_int: Crop\n"
                             "        bind: run.crop\n"
                             "        def: 5\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.s");
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(doc.string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  EXPECT_EQ(val(app, "ui.docs.s.got.crop"), "600"); // init: read the seed
  EXPECT_EQ(val(app, "ui.docs.s.run.paused"), "1"); // and overrode this one
  EXPECT_EQ(val(app, "ui.docs.s.view.camera"), "follow");
  EXPECT_EQ(val(app, "state_test_theme"), "dark");
  EXPECT_EQ(cvc::state::instance(app).findDescendant("ui.docs.s.state_test_theme"), nullptr);
  EXPECT_EQ(val(app, "ui.docs.s.pos"), "1,2,3");
  ASSERT_NE(cvc::state::instance(app).findDescendant("ui.docs.s.empty"), nullptr);
  EXPECT_EQ(val(app, "ui.docs.s.empty"), "");
  art.runtime().render();
  EXPECT_EQ(val(app, "ui.docs.s.run.crop"), "600"); // the slider's def: did not replace it
}

// Like init:, it is written on every load: a reload puts back a seed the user changed.
TEST(AriadneState, AReloadWritesItAgain) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("state_reload"), "r.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "state: {run: {cars: 6}}\n"
                             "root: [ { text: hi } ]\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.r");
  art.set_backend(be);
  art.load(doc.string());
  EXPECT_EQ(val(app, "ui.docs.r.run.cars"), "6");
  cvc::state::instance(app)("ui.docs.r.run.cars").value("9");
  art.load(doc.string());
  EXPECT_EQ(val(app, "ui.docs.r.run.cars"), "6");
}

// A load:ed module's state: is written at its mount's sub-prefix just before its init: (which
// reads it), and a module with a state: and no init: is seeded too; neither touches the parent's
// keys of the same name.
TEST(AriadneState, AModulesStateIsWrittenAtItsMountBeforeItsInit) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("state_mount");
  write(dir, "mod.ari",
        "state:\n  run: {crop: 600}\n"
        "init: (state-set \"got\" (state-get \"run.crop\"))\n"
        "root: [ { text: m } ]\n");
  write(dir, "bare.ari", "state: {view.camera: follow}\nroot: [ { text: b } ]\n");
  const fs::path doc =
      write(dir, "p.ari",
            "meta: {min_libcvc: 3.4.0}\n"
            "state: {run: {crop: 1}}\n"
            "root:\n  - load: mod.ari\n    as: m\n  - load: bare.ari\n    as: b\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.sm");
  art.set_backend(be);
  art.load(doc.string());
  art.runtime().render(); // mounts the modules: their state: and init: run
  EXPECT_EQ(val(app, "ui.docs.sm.includes.m.run.crop"), "600");
  EXPECT_EQ(val(app, "ui.docs.sm.includes.m.got"), "600");
  EXPECT_EQ(val(app, "ui.docs.sm.includes.b.view.camera"), "follow");
  EXPECT_EQ(val(app, "ui.docs.sm.run.crop"), "1"); // the parent's own
  // Once: a second frame does not seed again.
  cvc::state::instance(app)("ui.docs.sm.includes.m.run.crop").value("7");
  art.runtime().render();
  EXPECT_EQ(val(app, "ui.docs.sm.includes.m.run.crop"), "7");
  const std::vector<std::string> warnings = art.take_warnings();
  EXPECT_TRUE(warnings.empty()) << warnings.front();
}

TEST(AriadneHostVerbs, EveryRegisteredVerbIsBound) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("verbs"), "v.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "root:\n  - text: hi\n"
                             "on_tick: |\n"
                             "  (first-verb)\n"
                             "  (second-verb)\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.v");
  art.set_backend(be);
  int first = 0, second = 0;
  art.register_verb("first-verb", [&] { ++first; });
  art.register_verb("second-verb", [&] { ++second; }); // registered after the first one
  art.load(doc.string());
  for (int i = 0; i < 4; ++i)
    art.drain();
  EXPECT_GT(first, 0);
  EXPECT_GT(second, 0);
}

TEST(AriadneHostVerbs, AGoneRuntimesVerbsAreNotBound) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("gone"), "g.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "root:\n  - text: hi\n"
                             "on_tick: |\n"
                             "  (stale-verb)\n");
  cvc::app app;
  FtxuiBackend be;
  int stale = 0;
  {
    AppRuntime old(app, "ui.docs.old");
    old.register_verb("stale-verb", [&] { ++stale; });
  } // its provider stays in the process-wide registry, but must bind nothing now
  AppRuntime art(app, "ui.docs.g");
  art.set_backend(be);
  art.load(doc.string());
  for (int i = 0; i < 4; ++i)
    art.drain();
  EXPECT_EQ(stale, 0);
}

// Drain `art` until `pred` holds, or about 5 s pass.
template <class Pred> bool drain_until(AppRuntime &art, Pred pred) {
  for (int i = 0; i < 2500 && !pred(); ++i) {
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return pred();
}

// (data-save PATH FILE [AS]): a program saves what a key's data channel holds, through the app's
// encoder, beside the document (PATH and FILE relative to the document); nothing there raises,
// saying so. A document reads and writes no file but through the app.
TEST(AriadneHostVerbs, DataSaveWritesAKeysDataBesideTheDocument) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("data_save");
  const fs::path doc = write(dir, "s.ari", "meta: {min_libcvc: 3.4.0}\nroot:\n  - text: hi\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.ds");
  art.set_backend(be);
  art.load(doc.string());
  cvc::point_classes pc;
  pc.add("seeds", 1, 2, 3);
  pc.add("seeds", 4, 5, 6);
  cvc::state::instance(app)("ui.docs.ds.work.points")
      .data(boost::any(std::make_shared<const cvc::point_classes>(pc)));
  std::string how = "running";
  art.run_program(R"((state-set "ok" (if (data-save "work.points" "seeds.vgr") "1" "0")))",
                  [&](const std::string &h) { how = h; });
  EXPECT_TRUE(drain_until(art, [&] { return how != "running"; }));
  EXPECT_EQ(how, "");
  EXPECT_EQ(val(app, "ui.docs.ds.ok"), "1");
  ASSERT_TRUE(fs::exists(dir / "seeds.vgr"));
  EXPECT_EQ(cvc::read_point_classes(app, (dir / "seeds.vgr").string()), pc);
  how = "running";
  art.run_program(R"((data-save "work.nothing" "x.vgr"))", [&](const std::string &h) { how = h; });
  EXPECT_TRUE(drain_until(art, [&] { return how != "running"; }));
  EXPECT_NE(how.find("holds no data"), std::string::npos) << how;
  EXPECT_FALSE(fs::exists(dir / "x.vgr"));
}

// (data-put NAME ITEM VALUE): a program puts a data object (a volume.filter's result) as an output
// of the document's dataset: it lands in the store node, not under the document's link, and the
// rev goes up, so every node viewing the dataset follows it. A store key, or a name that is no
// dataset, raises, saying so.
TEST(AriadneHostVerbs, DataPutPutsADataObjectAsADatasetsOutput) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("data_put");
  cvc::app app;
  cvc::volume ones(app, cvc::dimension(3, 3, 3), cvc::Float);
  ones.fill(1.0);
  cvc::writeVolumeFile(app, ones, (dir / "v.rawiv").string());
  const fs::path doc = write(
      dir, "p.ari", "meta: {min_libcvc: 3.4.0}\ndata:\n  vol: v.rawiv\nroot:\n  - text: hi\n");
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.dp");
  art.set_backend(be);
  art.load(doc.string());
  const std::shared_ptr<cvc::ariadne::DataStore> store = cvc::ariadne::DataStore::of(app);
  ASSERT_TRUE(store->wait("ui.docs.dp.data.vol", 30.0))
      << cvc::ariadne::data_status(app, "ui.docs.dp.data.vol");
  const std::string node = store->resolve("ui.docs.dp.data.vol");
  ASSERT_FALSE(node.empty());
  const int rev = std::stoi(val(app, node + ".rev"));
  cvc::volume filtered_v(app, cvc::dimension(3, 3, 3), cvc::Float);
  filtered_v.fill(2.0);
  const auto filtered = std::make_shared<const cvc::volume>(filtered_v);
  cvc::state::instance(app)("ui.docs.dp.work.result").data(boost::any(filtered));
  std::string how = "running";
  art.run_program(R"((state-set "where" (data-put "vol" "volume" (state-data-get "work.result"))))",
                  [&](const std::string &h) { how = h; });
  EXPECT_TRUE(drain_until(art, [&] { return how != "running"; }));
  EXPECT_EQ(how, "");
  EXPECT_EQ(val(app, "ui.docs.dp.where"), node);
  const boost::any put = cvc::state::instance(app)(node + ".volume").data();
  const auto *got = boost::any_cast<std::shared_ptr<const cvc::volume>>(&put);
  ASSERT_NE(got, nullptr) << "the store node's volume holds the payload, as a decoder's output";
  EXPECT_EQ(got->get(), filtered.get());
  EXPECT_EQ(val(app, node + ".rev"), std::to_string(rev + 1));
  for (const char *bad : {R"((data-put "vol" "rev" (state-data-get "work.result")))",
                          R"((data-put "nope" "volume" (state-data-get "work.result")))",
                          R"((data-put "vol" "volume" "text"))"}) {
    how = "running";
    art.run_program(bad, [&](const std::string &h) { how = h; });
    EXPECT_TRUE(drain_until(art, [&] { return how != "running"; }));
    EXPECT_NE(how, "") << bad;
  }
  EXPECT_EQ(val(app, node + ".rev"), std::to_string(rev + 1));
}

// A document named by its cvc:// URI (`arigl run cvc://components/nicotina/feed.ari`, a package's
// documents in the same prefix): the file the component search list finds loads as itself, its
// relative imports and data beside it; one the list does not have fails the load, naming it.
TEST(AriadneHostVerbs, ADocumentLoadsByItsCvcUri) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("cvc_uri_doc");
  fs::create_directories(dir / "components" / "demo");
  write(dir / "components" / "demo", "part.ari", "units:\n  hello: { text: Hello }\n");
  write(dir / "components" / "demo", "main.ari",
        "meta: {min_libcvc: 3.4.0}\nimport: part.ari\ninit: (state-set \"ran\" \"1\")\n"
        "root:\n  - include: hello\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.cu");
  art.set_backend(be);
  art.add_component_path(dir.string());
  for (const std::string &w : art.load("cvc://components/demo/main.ari"))
    ADD_FAILURE() << w;
  EXPECT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.cu.ran") == "1"; }));
  EXPECT_THROW(art.load("cvc://components/none/main.ari"), std::runtime_error);
}

// (data-new NAME): data.NAME becomes a new, empty dataset held in memory, ready with rev 1 and no
// source. data-put fills it, a reload does nothing, a second (data-new NAME) makes another and
// leaves the first as it was, and a bad name raises. Two apps each keep their own.
TEST(AriadneHostVerbs, DataNewMakesAnEmptyDatasetInMemory) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("data_new");
  const fs::path doc = write(dir, "n.ari", "meta: {min_libcvc: 3.4.0}\nroot:\n  - text: hi\n");
  cvc::app app, other;
  FtxuiBackend be, other_be;
  AppRuntime art(app, "ui.docs.dn");
  art.set_backend(be);
  art.load(doc.string());
  AppRuntime other_art(other, "ui.docs.dn");
  other_art.set_backend(other_be);
  other_art.load(doc.string());
  const auto run = [](AppRuntime &rt, const std::string &prog) {
    std::string how = "running";
    rt.run_program(prog, [&](const std::string &h) { how = h; });
    EXPECT_TRUE(drain_until(rt, [&] { return how != "running"; }));
    return how;
  };
  EXPECT_EQ(run(art, R"((state-set "where" (data-new "result")))"), "");
  const std::string first = val(app, "ui.docs.dn.where");
  const std::shared_ptr<cvc::ariadne::DataStore> store = cvc::ariadne::DataStore::of(app);
  EXPECT_EQ(first.rfind("data.new-result-", 0), 0u) << first;
  EXPECT_EQ(store->resolve("ui.docs.dn.data.result"), first);
  EXPECT_EQ(val(app, first + ".status"), "ready");
  EXPECT_EQ(val(app, first + ".rev"), "1");
  EXPECT_EQ(cvc::ariadne::data_status(app, "ui.docs.dn.data.result"), "ready");

  // data-put fills it: the payload itself, no copy, its rev up.
  cvc::volume v(app, cvc::dimension(2, 2, 2), cvc::Float);
  v.fill(3.0);
  const auto payload = std::make_shared<const cvc::volume>(v);
  cvc::state::instance(app)("ui.docs.dn.work.result").data(boost::any(payload));
  EXPECT_EQ(run(art, R"((data-put "result" "volume" (state-data-get "work.result")))"), "");
  const boost::any put = cvc::state::instance(app)(first + ".volume").data();
  const auto *got = boost::any_cast<std::shared_ptr<const cvc::volume>>(&put);
  ASSERT_NE(got, nullptr);
  EXPECT_EQ(got->get(), payload.get());
  EXPECT_EQ(val(app, first + ".rev"), "2");

  // It has no source, so a reload makes nothing.
  EXPECT_EQ(run(art, R"((state-set "again" (data-reload "result")))"), "");
  EXPECT_EQ(val(app, "ui.docs.dn.again"), "");
  EXPECT_EQ(val(app, first + ".rev"), "2");

  // Another under the same name: a node of its own; the first keeps its volume.
  EXPECT_EQ(run(art, R"((state-set "where" (data-new "result")))"), "");
  const std::string second = val(app, "ui.docs.dn.where");
  EXPECT_NE(second, first);
  EXPECT_EQ(store->resolve("ui.docs.dn.data.result"), second);
  EXPECT_FALSE(cvc::state::instance(app)(first + ".volume").data().empty());
  EXPECT_TRUE(cvc::state::instance(app)(second + ".volume").data().empty());

  // The other app's store saw none of it.
  EXPECT_EQ(cvc::ariadne::DataStore::of(other)->resolve("ui.docs.dn.data.result"), "");
  EXPECT_EQ(run(other_art, R"((state-set "where" (data-new "result")))"), "");
  EXPECT_EQ(cvc::ariadne::DataStore::of(other)->resolve("ui.docs.dn.data.result"),
            val(other, "ui.docs.dn.where"));
  EXPECT_EQ(store->resolve("ui.docs.dn.data.result"), second);

  for (const char *bad :
       {R"((data-new "a.b"))", R"((data-new ""))", R"((data-new))", R"((data-new "x" "y"))"})
    EXPECT_NE(run(art, bad), "") << bad;
}

// The (data-*) verbs act on data.<name> in the calling program's scope (§7.3, §11.7): a mounted
// document's are its mount's, so it sees none of the document's datasets, a dataset it loads is
// bound at its mount, and its (data-save) names no key outside its mount with a leading '/'. The
// document's own programs keep their datasets and their leading '/'.
TEST(AriadneHostVerbs, AMountsDataVerbsStayInItsScope) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("data_mount");
  cvc::app app;
  cvc::volume ones(app, cvc::dimension(3, 3, 3), cvc::Float);
  ones.fill(1.0);
  cvc::writeVolumeFile(app, ones, (dir / "v.rawiv").string());
  write(dir, "mod.ari",
        "init: |\n"
        "  (state-set \"saw\" (data-status \"vol\"))\n"
        "  (state-set \"files\" (str (length (data-files \"vol\"))))\n"
        "  (data-load \"own\" \"v.rawiv\")\n"
        "  (state-set \"save\" (try (begin (data-save \"/ui.docs.dm.work.points\" \"m.vgr\")"
        " \"saved\") (catch (PermissionError e) \"refused\")))\n"
        "root: [ { text: m } ]\n");
  const fs::path doc = write(dir, "p.ari",
                             "meta: {min_libcvc: 3.4.0}\ndata:\n  vol: v.rawiv\n"
                             "root:\n  - load: mod.ari\n    as: m\n");
  cvc::point_classes pc;
  pc.add("seeds", 1, 2, 3);
  cvc::state::instance(app)("ui.docs.dm.work.points")
      .data(boost::any(std::make_shared<const cvc::point_classes>(pc)));
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.dm");
  art.set_backend(be);
  art.load(doc.string());
  const std::shared_ptr<cvc::ariadne::DataStore> store = cvc::ariadne::DataStore::of(app);
  ASSERT_TRUE(store->wait("ui.docs.dm.data.vol", 30.0))
      << cvc::ariadne::data_status(app, "ui.docs.dm.data.vol");
  art.runtime().render(); // mounts the module: its init: runs, in its scope
  EXPECT_EQ(val(app, "ui.docs.dm.includes.m.saw"), ""); // the document's vol is not its
  EXPECT_EQ(val(app, "ui.docs.dm.includes.m.files"), "0");
  EXPECT_FALSE(store->resolve("ui.docs.dm.includes.m.data.own").empty());
  EXPECT_TRUE(store->resolve("ui.docs.dm.data.own").empty());
  EXPECT_EQ(val(app, "ui.docs.dm.includes.m.save"), "refused");
  EXPECT_FALSE(fs::exists(dir / "m.vgr"));
  // The document's own programs: its dataset, and a key from the root.
  std::string how = "running";
  art.run_program(R"((begin (state-set "saw" (data-status "vol"))
                            (data-save "/ui.docs.dm.work.points" "d.vgr")))",
                  [&](const std::string &h) { how = h; });
  EXPECT_TRUE(drain_until(art, [&] { return how != "running"; }));
  EXPECT_EQ(how, "");
  EXPECT_EQ(val(app, "ui.docs.dm.saw"), cvc::ariadne::data_status(app, "ui.docs.dm.data.vol"));
  EXPECT_NE(val(app, "ui.docs.dm.saw"), "");
  EXPECT_TRUE(fs::exists(dir / "d.vgr"));
}

// A mounted document's data-load, data-generate and data-save resolve a relative path against its
// own directory, as its data: block does (ARIADNE_SPEC.md 4.4), not the outer document's: a file
// only beside the module loads and one only beside the document does not, and what it saves lands
// beside it. The document's own programs keep the document's directory.
TEST(AriadneHostVerbs, AMountsDataVerbsResolveAgainstItsOwnDirectory) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("data_mount_dir");
  const fs::path mod = dir / "mod";
  fs::create_directories(mod);
  cvc::app app;
  cvc::volume ones(app, cvc::dimension(3, 3, 3), cvc::Float);
  ones.fill(1.0);
  cvc::writeVolumeFile(app, ones, (mod / "inner.rawiv").string()); // beside the module only
  cvc::writeVolumeFile(app, ones, (dir / "outer.rawiv").string()); // beside the document only
  // A generator that keeps the directory each request names, by who asked (its params).
  struct Seen {
    std::mutex m;
    std::vector<std::pair<std::string, std::string>> asked; // params, base
  };
  const auto seen = std::make_shared<Seen>();
  register_data_generator(app, "where", [seen](DataDecode &d) {
    std::lock_guard<std::mutex> lock(seen->m);
    seen->asked.emplace_back(d.spec.params, d.spec.base);
    return std::vector<cvc::archive::file>{}; // no files, no as: it wrote what it makes
  });
  const auto base_for = [&](const std::string &who) {
    std::lock_guard<std::mutex> lock(seen->m);
    for (const auto &[params, base] : seen->asked)
      if (params.find("\"" + who + "\"") != std::string::npos)
        return base;
    return std::string();
  };
  const auto same_dir = [](const std::string &got, const fs::path &want) {
    std::error_code ec;
    return !got.empty() && fs::equivalent(fs::path(got), want, ec);
  };
  write(mod, "mod.ari",
        "init: |\n"
        "  (data-load \"inner\" \"inner.rawiv\")\n"
        "  (data-load \"outer\" \"outer.rawiv\")\n"
        "  (data-generate \"made\" \"where\" \"{\\\"by\\\": \\\"m\\\"}\")\n"
        "  (data-save \"pts\" \"saved.vgr\")\n"
        "root: [ { text: m } ]\n");
  const fs::path doc = write(dir, "p.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "root:\n  - load: mod/mod.ari\n    as: m\n");
  cvc::point_classes pc;
  pc.add("seeds", 1, 2, 3);
  cvc::state::instance(app)("ui.docs.dd.includes.m.pts")
      .data(boost::any(std::make_shared<const cvc::point_classes>(pc)));
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.dd");
  art.set_backend(be);
  art.load(doc.string());
  art.runtime().render(); // mounts the module: its init: runs, in its scope
  const std::shared_ptr<DataStore> store = DataStore::of(app);
  EXPECT_TRUE(store->wait("ui.docs.dd.includes.m.data.inner", 30.0))
      << data_status(app, "ui.docs.dd.includes.m.data.inner");
  EXPECT_FALSE(store->wait("ui.docs.dd.includes.m.data.outer", 30.0));
  EXPECT_EQ(data_status(app, "ui.docs.dd.includes.m.data.outer"), "error");
  EXPECT_TRUE(store->wait("ui.docs.dd.includes.m.data.made", 30.0))
      << data_status(app, "ui.docs.dd.includes.m.data.made");
  EXPECT_TRUE(same_dir(base_for("m"), mod)) << base_for("m");
  EXPECT_TRUE(fs::exists(mod / "saved.vgr")) << "beside the module";
  EXPECT_FALSE(fs::exists(dir / "saved.vgr"));
  // The document's own programs: its directory.
  std::string how = "running";
  art.run_program(R"((begin (data-load "outer" "outer.rawiv") (data-load "inner" "inner.rawiv")
                            (data-generate "made" "where" "{\"by\": \"d\"}")))",
                  [&](const std::string &h) { how = h; });
  EXPECT_TRUE(drain_until(art, [&] { return how != "running"; }));
  EXPECT_EQ(how, "");
  EXPECT_TRUE(store->wait("ui.docs.dd.data.outer", 30.0))
      << data_status(app, "ui.docs.dd.data.outer");
  EXPECT_FALSE(store->wait("ui.docs.dd.data.inner", 30.0));
  EXPECT_TRUE(store->wait("ui.docs.dd.data.made", 30.0));
  EXPECT_TRUE(same_dir(base_for("d"), dir)) << base_for("d");
}

// A document's data: entry and its own program's (data-generate) with the same generator and
// params ask from one directory, so they share one dataset, made once, however the document's path
// was spelled when it was opened: through a `..`, in another letter case where names ignore it, or
// through a directory link. (The loader and the host each work out the document's directory, and
// a made dataset's store key holds it.)
TEST(AriadneHostVerbs, ADocumentsGeneratedDatasetIsOneHoweverItsPathIsSpelled) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("generated_spelling");
  const fs::path real = dir / "Docs";
  fs::create_directories(real);
  write(real, "g.ari",
        "meta: {min_libcvc: 3.4.0}\n"
        "data:\n"
        "  made: { generate: where, params: { by: x } }\n"
        "root: [ { text: g } ]\n");
  std::vector<std::pair<std::string, fs::path>> spellings{
      {"as made", real / "g.ari"}, {"through ..", real / ".." / "Docs" / "g.ari"}};
#if defined(_WIN32)
  spellings.emplace_back("in another case", dir / "docs" / "g.ari");
#endif
  std::error_code ec;
  fs::create_directory_symlink(real, dir / "link", ec); // not everywhere (Windows: a privilege)
  if (!ec)
    spellings.emplace_back("through a link", dir / "link" / "g.ari");
  for (const auto &[how, path] : spellings) {
    SCOPED_TRACE(how + ": " + path.string());
    cvc::app app;
    const auto runs = std::make_shared<std::atomic<int>>(0);
    register_data_generator(app, "where", [runs](DataDecode &) {
      ++*runs;
      return std::vector<cvc::archive::file>{}; // no files, no as: it wrote what it makes
    });
    FtxuiBackend be;
    AppRuntime art(app, "ui.docs.g");
    art.set_backend(be);
    art.load(path.string());
    std::string ran = "running";
    art.run_program(R"((data-generate "again" "where" "{\"by\":\"x\"}"))",
                    [&](const std::string &h) { ran = h; });
    EXPECT_TRUE(drain_until(art, [&] { return ran != "running"; }));
    EXPECT_EQ(ran, "");
    const std::shared_ptr<DataStore> store = DataStore::of(app);
    EXPECT_TRUE(store->wait("ui.docs.g.data.made", 30.0));
    EXPECT_TRUE(store->wait("ui.docs.g.data.again", 30.0));
    EXPECT_EQ(store->resolve("ui.docs.g.data.again"), store->resolve("ui.docs.g.data.made"));
    EXPECT_EQ(runs->load(), 1);
  }
}

// The volume_filters component (components/volume/volume_filters.ari,
// VOLROVER-TEXMOL-APPS-ROADMAP.md V0) on a document's dataset, with no GL: its Run starts
// volume.filter-start on the dataset's volume with the window's keys, the job's result lands at
// <keys>.job.result while the dataset is untouched, and its step puts the result back as the
// dataset's volume (data-put), once; a key no widget has seeded is left to the table's default; a
// stopped job puts nothing back.
TEST(AriadneHostVerbs, VolumeFiltersComponentRunsAJobAndPutsTheResultBack) {
  REQUIRE_YAML();
  const fs::path components = fs::path(__FILE__).parent_path().parent_path() / "ariadne";
  if (!fs::exists(components / "components" / "volume" / "volume_filters.ari"))
    GTEST_SKIP() << "component sources not found";
  const fs::path dir = test_dir("volume_filters");
  cvc::app app;
  cvc::volume ct(app, cvc::dimension(12, 10, 8), cvc::UChar);
  for (int k = 0; k < 8; ++k)
    for (int j = 0; j < 10; ++j)
      for (int i = 0; i < 12; ++i)
        ct(i, j, k, (i < 6 ? 40.0 : 160.0) + ((i * 7 + j * 13 + k * 5) % 17));
  cvc::writeVolumeFile(app, ct, (dir / "ct.rawiv").string());
  const fs::path doc =
      write(dir, "f.ari",
            "meta: {min_libcvc: 4.0.0}\n"
            "import: cvc://components/volume/volume_filters.ari\n"
            "data:\n  ct: ct.rawiv\n"
            "windows:\n  - include: volume_filters\n    args: { data: ct, keys: vf }\n");
  cvc::install_volume_filter_intrinsics(app);
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } g{app};
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.vf");
  art.set_backend(be);
  art.add_component_path(components.string());
  const std::vector<std::string> warnings = art.load(doc.string());
  for (const std::string &w : warnings)
    ADD_FAILURE() << w;
  const std::shared_ptr<cvc::ariadne::DataStore> store = cvc::ariadne::DataStore::of(app);
  ASSERT_TRUE(store->wait("ui.docs.vf.data.ct", 30.0))
      << cvc::ariadne::data_status(app, "ui.docs.vf.data.ct");
  const std::string node = store->resolve("ui.docs.vf.data.ct");
  ASSERT_FALSE(node.empty());
  const int rev = std::stoi(val(app, node + ".rev"));
  const boost::any before = cvc::state::instance(app)(node + ".volume").data();
  const auto *loaded = boost::any_cast<std::shared_ptr<const cvc::volume>>(&before);
  ASSERT_NE(loaded, nullptr);
  const std::shared_ptr<const cvc::volume> original = *loaded;

  // GDTV over 26 neighbours, 2 passes; gdtv.exponent and gdtv.lambda are left unseeded.
  cvc::state &keys = cvc::state::instance(app)("ui.docs.vf.vf");
  keys("filter").value(std::string("gdtv"));
  keys("gdtv.iterations").value(std::string("2"));
  keys("gdtv.neighbours").value(std::string("twenty_six"));
  keys("apply").value(std::string("1"));
  cvc::volume_filter_params p;
  p.filter = cvc::volume_filter_kind::gdtv;
  p.gdtv_iterations = 2;
  p.gdtv_neighbours = cvc::volume_gdtv_neighbours::twenty_six;
  const cvc::volume want = cvc::filter_volume(*original, p);

  std::string how = "running";
  art.run_program(R"((state-set "ran" (volume-filters-run "vf" "ct")))",
                  [&](const std::string &h) { how = h; });
  ASSERT_TRUE(drain_until(art, [&] { return how != "running"; }));
  ASSERT_EQ(how, "");
  EXPECT_FALSE(val(app, "ui.docs.vf.ran").empty()) << "Run returns the job's pid";
  ASSERT_TRUE(drain_until(art, [&] {
    return val(app, "ui.docs.vf.vf.job.busy") == "0" &&
           !cvc::state::instance(app)("ui.docs.vf.vf.job.result").data().empty();
  })) << val(app, "ui.docs.vf.vf.job.status");
  EXPECT_EQ(val(app, node + ".rev"), std::to_string(rev)) << "the dataset is untouched until Apply";

  how = "running";
  art.run_program(R"((state-set "stepped" (if (volume-filters-step "vf" "ct") "1" "0")))",
                  [&](const std::string &h) { how = h; });
  ASSERT_TRUE(drain_until(art, [&] { return how != "running"; }));
  ASSERT_EQ(how, "");
  EXPECT_EQ(val(app, "ui.docs.vf.stepped"), "1");
  EXPECT_EQ(val(app, node + ".rev"), std::to_string(rev + 1));
  const boost::any after = cvc::state::instance(app)(node + ".volume").data();
  const auto *put = boost::any_cast<std::shared_ptr<const cvc::volume>>(&after);
  ASSERT_NE(put, nullptr);
  ASSERT_NE(put->get(), original.get());
  EXPECT_EQ((*put)->voxelType(), want.voxelType());
  EXPECT_EQ(0, std::memcmp((*put)->data_ptr(), want.data_ptr(),
                           want.XDim() * want.YDim() * want.ZDim() * want.voxelSize()))
      << "the dataset now holds the GDTV-filtered volume";
  // Once: a second step puts nothing more.
  how = "running";
  art.run_program(R"((state-set "again" (if (volume-filters-step "vf" "ct") "1" "0")))",
                  [&](const std::string &h) { how = h; });
  ASSERT_TRUE(drain_until(art, [&] { return how != "running"; }));
  EXPECT_EQ(val(app, "ui.docs.vf.again"), "0");
  EXPECT_EQ(val(app, node + ".rev"), std::to_string(rev + 1));

  // A long diffusion stopped part-way: no result, and the step puts nothing back.
  keys("filter").value(std::string("anisotropic"));
  keys("anisotropic.iterations").value(std::string("1000"));
  how = "running";
  art.run_program(R"((begin (volume-filters-run "vf" "ct")
                            (job.cancel (int (state-get "vf.job.pid")))))",
                  [&](const std::string &h) { how = h; });
  ASSERT_TRUE(drain_until(art, [&] { return how != "running"; }));
  ASSERT_EQ(how, "");
  ASSERT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.vf.vf.job.busy") == "0"; }));
  EXPECT_EQ(val(app, "ui.docs.vf.vf.job.status"), "cancelled");
  how = "running";
  art.run_program(R"((volume-filters-step "vf" "ct"))", [&](const std::string &h) { how = h; });
  ASSERT_TRUE(drain_until(art, [&] { return how != "running"; }));
  EXPECT_EQ(val(app, node + ".rev"), std::to_string(rev + 1)) << "a stopped job puts nothing";
}

// ── (quit [code]), run_program and tests: (ari test) ───────────────────────────────────────────

// Mount a lone button with `on` as its on:, and press it.
void press_button(AppRuntime &art, FtxuiBackend &be, const std::string &on) {
  art.set_root(group({button("Go", on)}));
  be.render_to_string(art.runtime(), 80, 24);
  be.feed(art.runtime(), TermEvent::key_event("Tab"));
  be.render_to_string(art.runtime(), 80, 24);
  be.feed(art.runtime(), TermEvent::key_event("Return"));
}

// A document that runs `tick` on its first tick only.
std::string once_on_tick(const std::string &tick) {
  return "meta: {min_libcvc: 3.4.0}\n"
         "root:\n  - text: hi\n"
         "init: (state-set \"t.done\" \"\")\n"
         "on_tick: |\n"
         "  (if (= (state-get \"t.done\") \"\") (begin (state-set \"t.done\" \"1\") " +
         tick + "))\n";
}

TEST(AriadneQuit, QuitSetsTheExitCodeAndTheFirstOneStands) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("quit_code"), "q.ari", once_on_tick("(quit 3) (quit 4)"));
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.q");
  art.set_backend(be);
  art.register_quit();
  EXPECT_TRUE(art.runtime().has_function("quit"));
  art.load(doc.string());
  EXPECT_EQ(art.exit_code(), 0);
  ASSERT_TRUE(drain_until(art, [&] { return art.should_close(); }));
  EXPECT_EQ(art.exit_code(), 3);
  EXPECT_TRUE(art.take_warnings().empty());
}

TEST(AriadneQuit, QuitFromInitAndWithNoCode) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("quit_init");
  {
    cvc::app app;
    FtxuiBackend be;
    AppRuntime art(app, "ui.docs.qi");
    art.set_backend(be);
    art.register_quit();
    art.load(write(dir, "i.ari",
                   "meta: {min_libcvc: 3.4.0}\nroot:\n  - text: hi\n"
                   "init: (quit 7)\n")
                 .string());
    EXPECT_TRUE(art.should_close()); // init: runs in load()
    EXPECT_EQ(art.exit_code(), 7);
  }
  {
    cvc::app app;
    FtxuiBackend be;
    AppRuntime art(app, "ui.docs.qn");
    art.set_backend(be);
    art.register_quit();
    art.load(write(dir, "n.ari", once_on_tick("(quit)")).string());
    ASSERT_TRUE(drain_until(art, [&] { return art.should_close(); }));
    EXPECT_EQ(art.exit_code(), 0);
  }
}

TEST(AriadneQuit, ABadCodeRaisesAndNothingCloses) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("quit_bad");
  const std::pair<const char *, const char *> cases[] = {
      {"(quit 256)", "ValueError: quit: the exit code is 0..255, not 256"},
      {"(quit -1)", "ValueError: quit: the exit code is 0..255, not -1"},
      {"(quit \"x\")", "TypeError: quit: the exit code is an integer"},
      {"(quit 1 2)", "TypeError: quit: expected an optional exit code"},
  };
  for (const auto &[call, want] : cases) {
    SCOPED_TRACE(call);
    cvc::app app;
    FtxuiBackend be;
    AppRuntime art(app, "ui.docs.qb");
    art.set_backend(be);
    art.register_quit();
    art.load(write(dir, "b.ari", once_on_tick(call)).string());
    std::vector<std::string> warnings;
    ASSERT_TRUE(drain_until(art, [&] {
      for (std::string &w : art.take_warnings())
        warnings.push_back(std::move(w));
      return !warnings.empty();
    }));
    EXPECT_NE(warnings.front().find(want), std::string::npos) << warnings.front();
    EXPECT_FALSE(art.should_close());
  }
}

// `on: quit` (a menu item's event) still closes, with code 0.
TEST(AriadneQuit, TheQuitEventCloses) {
  REQUIRE_YAML();
  REQUIRE_FTXUI();
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.qe");
  art.set_backend(be);
  art.register_quit();
  press_button(art, be, "quit"); // a menu item's on: quit is the same event
  art.drain();
  EXPECT_TRUE(art.should_close());
  EXPECT_EQ(art.exit_code(), 0);
}

// run_program reports how the program ended to its callback, and never as a warning.
TEST(AriadneRunProgram, DoneSaysHowItEnded) {
  REQUIRE_YAML();
  const fs::path doc =
      write(test_dir("run_program"), "r.ari", "meta: {min_libcvc: 3.4.0}\nroot:\n  - text: hi\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.rp");
  art.set_backend(be);
  art.load(doc.string());
  art.drain();
  std::vector<std::string> how;
  const auto run = [&](const std::string &script) {
    const std::size_t before = how.size();
    art.runtime().run_program(script, [&](const std::string &h) { how.push_back(h); });
    EXPECT_TRUE(drain_until(art, [&] { return how.size() > before; })) << script;
  };
  run("(state-set \"x\" 5)");
  run("(assert (= (state-get \"x\") 6) \"x is six\")");
  run("(sleep 0.01) (error \"late\")"); // parks first: it ends on a later drain
  run("(this is not closed");
  ASSERT_EQ(how.size(), 4u);
  EXPECT_EQ(how[0], "");
  EXPECT_EQ(val(app, "ui.docs.rp.x"), "5"); // chrooted to the document, as an on: is
  EXPECT_NE(how[1].find("failed: AssertionError: assertion failed: x is six (at (assert"),
            std::string::npos)
      << how[1];
  EXPECT_NE(how[2].find("failed: RuntimeError: late"), std::string::npos) << how[2];
  EXPECT_FALSE(how[3].empty());
  EXPECT_TRUE(art.take_warnings().empty());
}

// An on: action's failure names the program it came from.
TEST(AriadneRunProgram, AnActionsFailureNamesItsProgram) {
  REQUIRE_YAML();
  REQUIRE_FTXUI();
  const fs::path doc = write(test_dir("action_names"), "a.ari", once_on_tick("(set y 1)"));
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.an");
  art.set_backend(be);
  art.load(doc.string());
  press_button(art, be, "(assert (= 1 2)\n  \"one is two\")");
  std::vector<std::string> warnings;
  ASSERT_TRUE(drain_until(art, [&] {
    for (std::string &w : art.take_warnings())
      warnings.push_back(std::move(w));
    return !warnings.empty();
  }));
  EXPECT_NE(warnings.front().find("action program failed: AssertionError: assertion failed: one "
                                  "is two"),
            std::string::npos)
      << warnings.front();
  EXPECT_NE(warnings.front().find("[(assert (= 1 2) \"one is two\")]"), std::string::npos)
      << warnings.front();
}

TEST(AriadneTests, AppRuntimeKeepsTheTestsBlock) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("tests_block"), "t.ari",
                             "meta: {min_libcvc: 3.4.0}\nroot:\n  - text: hi\n"
                             "tests:\n  one: (assert true)\n  two: (nope)\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.tb");
  art.set_backend(be);
  set_test_run(app, true); // §13 in a test run, the free-head preflight covers a test's program too
  const std::vector<std::string> warnings = art.load(doc.string());
  ASSERT_EQ(art.tests().size(), 2u);
  EXPECT_EQ(art.tests()[1].name, "two");
  bool named = false;
  for (const std::string &w : warnings)
    named = named || w.find("test 'two' calls (nope ...)") != std::string::npos;
  EXPECT_TRUE(named);
}

// register_async_verb makes an async function (docs/STATE_EXEC_EXCEPTIONS.md 3): (name) parks the
// program while the work runs on the app's background task pool, and returns its string.
TEST(AriadneHostVerbs, AnAsyncVerbParksAndReturnsItsValue) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("async"), "a.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "root:\n  - text: hi\n"
                             "on_tick: |\n"
                             "  (state-set \"got\" (slow-verb))\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.a");
  art.set_backend(be);
  art.register_async_verb("slow-verb", [] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return std::string("done");
  });
  art.load(doc.string());
  EXPECT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.a.got") == "done"; }))
      << val(app, "ui.docs.a.got");
}

// With a done channel the result is also posted there, so a document that waits with msg-recv
// (the old pattern) keeps working.
TEST(AriadneHostVerbs, AnAsyncVerbStillPostsToItsDoneChannel) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("asyncchan"), "c.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "root:\n  - text: hi\n"
                             "on_tick: |\n"
                             "  (begin (old-verb) (state-set \"chan\" (msg-recv \"old.done\")))\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.c");
  art.set_backend(be);
  art.register_async_verb("old-verb", "old.done", [] { return std::string("posted"); });
  art.load(doc.string());
  EXPECT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.c.chan") == "posted"; }))
      << val(app, "ui.docs.c.chan");
}

// Called from init:, an async verb runs inline on the init lane's own host (S1-Q2), which parks on
// no scheduler, so its done channel still goes to group 0 (S1.9), where a program waiting on it
// gets it.
TEST(AriadneHostVerbs, AnInitLanesAsyncVerbPostsItsDoneChannelToGroupZero) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("asyncinit"), "i.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "root:\n  - text: hi\n"
                             "init: (state-set \"ran\" (init-verb))\n"
                             "on_tick: |\n"
                             "  (state-set \"chan\" (msg-recv \"init.done\"))\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.ai");
  art.set_backend(be);
  art.register_async_verb("init-verb", "init.done", [] { return std::string("from init"); });
  art.load(doc.string());
  EXPECT_EQ(val(app, "ui.docs.ai.ran"), "from init"); // init: ran it in load(), inline
  EXPECT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.ai.chan") == "from init"; }))
      << val(app, "ui.docs.ai.chan");
}

// The work's exception raises at the call, where the program can catch it. It used to be lost, and
// the channel got "".
TEST(AriadneHostVerbs, AnAsyncVerbsErrorRaisesAtTheCall) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("asyncerr"), "e.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "root:\n  - text: hi\n"
                             "on_tick: |\n"
                             "  (state-set \"err\" (try (bad-verb) (catch (e) (list (get-attr e "
                             "\"origin\") (get-attr e \"message\")))))\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.e");
  art.set_backend(be);
  art.register_async_verb("bad-verb",
                          []() -> std::string { throw std::runtime_error("the verb failed"); });
  art.load(doc.string());
  EXPECT_TRUE(drain_until(art, [&] { return !val(app, "ui.docs.e.err").empty(); }));
  EXPECT_NE(val(app, "ui.docs.e.err").find("async"), std::string::npos)
      << val(app, "ui.docs.e.err");
  EXPECT_NE(val(app, "ui.docs.e.err").find("the verb failed"), std::string::npos)
      << val(app, "ui.docs.e.err");
}

// register_function: a host function with arguments and a value, inline on the drain thread; its
// exception raises at the call. A later registration of the name replaces it.
TEST(AriadneHostVerbs, AFunctionTakesArgumentsAndReturnsAValue) {
  REQUIRE_YAML();
  const fs::path doc =
      write(test_dir("fn"), "f.ari", "meta: {min_libcvc: 3.4.0}\nroot:\n  - text: hi\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.f");
  art.set_backend(be);
  namespace se = cvc::state_exec;
  art.register_function("mul", [](std::span<const se::value_t> args) -> se::value_t {
    return se::value_t(std::get<int64_t>(args[0].v) * 10);
  });
  art.register_function("mul", [](std::span<const se::value_t> args) -> se::value_t {
    return se::value_t(std::get<int64_t>(args[0].v) * std::get<int64_t>(args[1].v));
  });
  art.register_function("bad", [](std::span<const se::value_t>) -> se::value_t {
    throw se::dsl_error("ValueError", "the function failed");
  });
  art.load(doc.string());
  EXPECT_TRUE(art.runtime().has_function("mul"));
  std::vector<std::string> how;
  art.run_program("(state-set \"got\" (mul 6 7))", [&](const std::string &h) { how.push_back(h); });
  art.run_program("(state-set \"err\" (try (bad) (catch (ValueError e) (get-attr e \"message\"))))",
                  [&](const std::string &h) { how.push_back(h); });
  EXPECT_TRUE(drain_until(art, [&] { return how.size() == 2; }));
  EXPECT_EQ(val(app, "ui.docs.f.got"), "42"); // the second registration replaced the first
  EXPECT_NE(val(app, "ui.docs.f.err").find("the function failed"), std::string::npos)
      << val(app, "ui.docs.f.err");
  EXPECT_EQ(how, (std::vector<std::string>{"", ""}));
  art.run_program("(bad)", [&](const std::string &h) { how.push_back(h); });
  EXPECT_TRUE(drain_until(art, [&] { return how.size() == 3; }));
  EXPECT_EQ(how.back().rfind("failed", 0), 0u) << how.back(); // run_program's done says why
}

// register_async_function: an async function with arguments; its kernel runs off the drain thread
// while the program parks, and with a done channel its value is posted there too.
TEST(AriadneHostVerbs, AnAsyncFunctionTakesArgumentsAndPostsToItsChannel) {
  REQUIRE_YAML();
  const fs::path doc =
      write(test_dir("afn"), "f.ari", "meta: {min_libcvc: 3.4.0}\nroot:\n  - text: hi\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.af");
  art.set_backend(be);
  namespace se = cvc::state_exec;
  const std::thread::id drain = std::this_thread::get_id();
  std::atomic<bool> off_thread{false};
  art.register_async_function(
      "slow-add",
      [&](std::span<const se::value_t> args) -> se::async_kernel {
        const int64_t a = std::get<int64_t>(args[0].v), b = std::get<int64_t>(args[1].v);
        return [&, a, b](se::async_call &) -> se::value_t {
          off_thread = std::this_thread::get_id() != drain;
          std::this_thread::sleep_for(std::chrono::milliseconds(20));
          return se::value_t(a + b);
        };
      },
      "add.done");
  art.load(doc.string());
  // The call's wait is charged to the action (ariadne.limits.action_max_time, 0.1 s by default):
  // on a loaded runner (macOS CI) starting the kernel and its 20 ms took longer, and the program
  // was stopped (time_limit_exceeded) before it set anything. This tests the arguments and the
  // channel, not the budget, so it gets the room a host gives (pycvc.ari.Host: 30 s).
  cvc::state::instance(app)("ariadne.limits.action_max_time").value(30.0);
  std::string how = "running";
  art.run_program(
      "(begin (state-set \"got\" (slow-add 2 3)) (state-set \"chan\" (msg-recv \"add.done\")))",
      [&](const std::string &h) { how = h; });
  EXPECT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.af.chan") == "5"; }))
      << val(app, "ui.docs.af.chan") << " (the program: " << how << ")";
  EXPECT_EQ(val(app, "ui.docs.af.got"), "5");
  EXPECT_EQ(how, ""); // it finished
  EXPECT_TRUE(off_thread.load());
}

// A name two of AppRuntime's tables bind resolves as it did when one provider bound them all, in
// this order, the later one winning: the sync verbs, (quit), the async verbs, the (data-*) verbs,
// the functions, the async functions. Its providers, split by kind (S1.9), keep that order. One
// case per pair of tables that can share a name ((quit) and the data verbs cannot).
TEST(AriadneHostVerbs, ANameTwoTablesBindResolvesInTheirOrder) {
  REQUIRE_YAML();
  namespace se = cvc::state_exec;
  const fs::path doc =
      write(test_dir("collisions"), "c.ari", "meta: {min_libcvc: 3.4.0}\nroot:\n  - text: hi\n");
  enum class Table { sync, quit, async_verb, data, function, async_function };
  struct Outcome {
    std::string value; // what the call returned when a string, else "other"
    int sync_calls = 0;
    bool closed = false;
    int exit_code = 0;
    std::string how; // run_program's: "" when it finished
  };
  const auto run = [&](const std::string &name, std::vector<Table> tables,
                       const std::string &call) {
    cvc::app app;
    cvc::state::instance(app)("ariadne.limits.action_max_time").value(30.0); // async calls wait
    FtxuiBackend be;
    AppRuntime art(app, "ui.docs.col");
    art.set_backend(be);
    auto sync_calls = std::make_shared<std::atomic<int>>(0);
    for (const Table t : tables) {
      switch (t) {
      case Table::sync:
        art.register_verb(name, [sync_calls] { ++*sync_calls; });
        break;
      case Table::quit:
        art.register_quit();
        break;
      case Table::async_verb:
        art.register_async_verb(name, [] { return std::string("async verb"); });
        break;
      case Table::function:
        art.register_function(name, [](std::span<const se::value_t>) {
          return se::value_t(std::string("function"));
        });
        break;
      case Table::async_function:
        art.register_async_function(name, [](std::span<const se::value_t>) -> se::async_kernel {
          return [](se::async_call &) { return se::value_t(std::string("async function")); };
        });
        break;
      case Table::data: // every document's
        break;
      }
    }
    art.load(doc.string());
    Outcome o;
    o.how = "running";
    art.run_program("(let ((v " + call + ")) (state-set \"got\" (if (is-string v) v \"other\")))",
                    [&](const std::string &h) { o.how = h; });
    EXPECT_TRUE(drain_until(art, [&] { return o.how != "running"; })) << call;
    o.value = val(app, "ui.docs.col.got");
    o.sync_calls = sync_calls->load();
    o.closed = art.should_close();
    o.exit_code = art.exit_code();
    return o;
  };
  using T = Table;
  // The sync verbs lose to every later table.
  Outcome o = run("quit", {T::sync, T::quit}, "(quit 7)");
  EXPECT_TRUE(o.closed && o.exit_code == 7 && o.sync_calls == 0) << "sync verb / quit";
  o = run("c-sv-av", {T::sync, T::async_verb}, "(c-sv-av)");
  EXPECT_TRUE(o.value == "async verb" && o.sync_calls == 0) << "sync verb / async verb";
  o = run("data-files", {T::sync}, "(data-files \"none\")");
  EXPECT_TRUE(o.how.empty() && o.sync_calls == 0) << "sync verb / data verb: " << o.how;
  o = run("c-sv-fn", {T::sync, T::function}, "(c-sv-fn)");
  EXPECT_TRUE(o.value == "function" && o.sync_calls == 0) << "sync verb / function";
  o = run("c-sv-afn", {T::sync, T::async_function}, "(c-sv-afn)");
  EXPECT_TRUE(o.value == "async function" && o.sync_calls == 0) << "sync verb / async function";
  // (quit) loses to the async verbs, the functions and the async functions.
  o = run("quit", {T::quit, T::async_verb}, "(quit 7)");
  EXPECT_TRUE(o.value == "async verb" && !o.closed) << "quit / async verb: " << o.value;
  o = run("quit", {T::quit, T::function}, "(quit 7)");
  EXPECT_TRUE(o.value == "function" && !o.closed) << "quit / function: " << o.value;
  o = run("quit", {T::quit, T::async_function}, "(quit 7)");
  EXPECT_TRUE(o.value == "async function" && !o.closed) << "quit / async function: " << o.value;
  // The async verbs lose to the data verbs, the functions and the async functions.
  o = run("data-status", {T::async_verb}, "(data-status \"none\")");
  EXPECT_TRUE(o.how.empty() && o.value != "async verb") << "async verb / data verb: " << o.value;
  o = run("c-av-fn", {T::async_verb, T::function}, "(c-av-fn)");
  EXPECT_EQ(o.value, "function") << "async verb / function";
  o = run("c-av-afn", {T::async_verb, T::async_function}, "(c-av-afn)");
  EXPECT_EQ(o.value, "async function") << "async verb / async function";
  // The data verbs lose to the functions and the async functions.
  o = run("data-reload", {T::function}, "(data-reload \"none\")");
  EXPECT_EQ(o.value, "function") << "data verb / function";
  o = run("data-file", {T::async_function}, "(data-file \"none\" \"p\")");
  EXPECT_EQ(o.value, "async function") << "data verb / async function";
  // The functions lose to the async functions.
  o = run("c-fn-afn", {T::function, T::async_function}, "(c-fn-afn)");
  EXPECT_EQ(o.value, "async function") << "function / async function";
}

TEST(AriadneHostVerbs, AFailingInitIsAWarning) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("init"), "i.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "init: |\n"
                             "  (no-such-function 1)\n"
                             "root:\n  - text: hi\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.i");
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(doc.string());
  ASSERT_FALSE(warns.empty());
  EXPECT_NE(warns.front().find("init:"), std::string::npos) << warns.front();
}

// ── §6.6 functions: a document's, and the ones a mount grants its module ─────────────────────────

namespace {
// Press the only button on screen (Tab to it, Enter).
void press_only_button(AppRuntime &art, FtxuiBackend &be) {
  be.render_to_string(art.runtime(), 80, 24);
  be.feed(art.runtime(), TermEvent::key_event("Tab"));
  be.render_to_string(art.runtime(), 80, 24);
  be.feed(art.runtime(), TermEvent::key_event("Return"));
}
} // namespace

TEST(AriadneFunctions, EveryLaneOfTheDocumentCallsItsFunctions) {
  REQUIRE_YAML();
  REQUIRE_FTXUI();
  const fs::path doc = write(test_dir("fn_lanes"), "f.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "functions: |\n"
                             "  (defun tag (s) (str-concat \"<\" s \">\"))\n"
                             "  (defun mark (key s) (state-set key (tag s)))\n"
                             "init: (mark \"t.init\" \"init\")\n"
                             "on_tick: (mark \"t.tick\" \"tick\")\n"
                             "root:\n"
                             "  - button: Go\n"
                             "    on: (mark \"t.click\" \"click\")\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.fl");
  art.set_backend(be);
  const std::vector<std::string> warnings = art.load(doc.string());
  EXPECT_TRUE(warnings.empty()) << warnings.front(); // the preflight knows tag and mark
  EXPECT_EQ(val(app, "ui.docs.fl.t.init"), "<init>");
  ASSERT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.fl.t.tick") == "<tick>"; }));
  press_only_button(art, be);
  ASSERT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.fl.t.click") == "<click>"; }));
  std::string how = "pending";
  art.runtime().run_program("(assert (= (tag \"t\") \"<t>\"))",
                            [&](const std::string &h) { how = h; });
  ASSERT_TRUE(drain_until(art, [&] { return how != "pending"; }));
  EXPECT_EQ(how, "");
  EXPECT_TRUE(art.take_warnings().empty());
}

// A granted function runs in the module: its writes land in the module's own subtree (code is
// granted, not the parent's state), and a module granted nothing cannot call it.
TEST(AriadneFunctions, AModuleCallsWhatItsMountGrants) {
  REQUIRE_YAML();
  REQUIRE_FTXUI();
  const fs::path dir = test_dir("fn_grant");
  write(dir, "mod.ari",
        "init: (record \"init\")\n"
        "root:\n"
        "  - button: Go\n"
        "    on: (record \"click\")\n");
  const fs::path doc = write(dir, "p.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "functions: |\n"
                             "  (defun stamp (s) (str-concat s \"!\"))\n"
                             "  (defun record (s) (state-set \"out\" (stamp s)))\n"
                             "root:\n"
                             "  - load: mod.ari\n"
                             "    as: m\n"
                             "    functions: [record]\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.fg");
  art.set_backend(be);
  const std::vector<std::string> warnings = art.load(doc.string());
  EXPECT_TRUE(warnings.empty()) << warnings.front();
  be.render_to_string(art.runtime(), 80, 24); // mounts the module, runs its init:
  EXPECT_EQ(val(app, "ui.docs.fg.includes.m.out"), "init!");
  EXPECT_EQ(val(app, "ui.docs.fg.out"), ""); // not the parent's
  press_only_button(art, be);
  ASSERT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.fg.includes.m.out") == "click!"; }));
  EXPECT_TRUE(art.take_warnings().empty());
}

TEST(AriadneFunctions, AModuleGrantedNothingCannotCall) {
  REQUIRE_YAML();
  REQUIRE_FTXUI();
  const fs::path dir = test_dir("fn_deny");
  write(dir, "mod.ari", "root:\n  - button: Go\n    on: (record \"click\")\n");
  const fs::path doc = write(dir, "p.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "functions: |\n  (defun record (s) (state-set \"out\" s))\n"
                             "root:\n  - load: mod.ari\n    as: m\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.fd");
  art.set_backend(be);
  bool told = false; // the preflight names the program in the module
  for (const std::string &w : art.load(doc.string()))
    told = told || w.find("widget 'Go' calls (record ...)") != std::string::npos;
  EXPECT_TRUE(told);
  press_only_button(art, be);
  std::vector<std::string> warnings;
  ASSERT_TRUE(drain_until(art, [&] {
    for (std::string &w : art.take_warnings())
      warnings.push_back(std::move(w));
    return !warnings.empty();
  }));
  EXPECT_NE(warnings.front().find("NameError"), std::string::npos) << warnings.front();
  EXPECT_EQ(val(app, "ui.docs.fd.includes.m.out"), "");
}

// ── §12 a module's on_tick: ──────────────────────────────────────────────────────────────────────

namespace {
// A module counting its ticks in its own `n`, seeded by its init:, and stamping each with a
// function its mount grants.
const char *kTickModule = "init: (state-set \"n\" 0)\n"
                          "on_tick: |\n"
                          "  (state-set \"n\" (+ 1 (int (state-get \"n\"))))\n"
                          "  (record \"tick\")\n"
                          "root:\n  - text: counter\n";

int count_of(cvc::app &app, const std::string &path) {
  const std::string v = val(app, path);
  return v.empty() ? -1 : std::stoi(v);
}
} // namespace

// Its on_tick: runs every drain from its first frame, after its init:, chrooted to the mount with
// the functions the mount granted; the document's own runs beside it.
TEST(AriadneModuleTick, RunsAtTheMountWithItsFunctions) {
  REQUIRE_YAML();
  REQUIRE_FTXUI();
  const fs::path dir = test_dir("mod_tick");
  write(dir, "mod.ari", kTickModule);
  const fs::path doc = write(dir, "p.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "functions: |\n"
                             "  (defun record (s) (state-set \"out\" (str-concat s \"!\")))\n"
                             "on_tick: (state-set \"own\" \"parent\")\n"
                             "root:\n"
                             "  - load: mod.ari\n"
                             "    as: m\n"
                             "    functions: [record]\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.mt");
  art.set_backend(be);
  const std::vector<std::string> warnings = art.load(doc.string());
  EXPECT_TRUE(warnings.empty()) << warnings.front(); // the preflight knows record in the module
  be.render_to_string(art.runtime(), 80, 24);        // mounts the module: init:, then its tick
  ASSERT_TRUE(drain_until(art, [&] { return count_of(app, "ui.docs.mt.includes.m.n") >= 3; }));
  EXPECT_EQ(val(app, "ui.docs.mt.includes.m.out"), "tick!");
  EXPECT_EQ(val(app, "ui.docs.mt.n"), ""); // the parent's subtree is out of its reach
  EXPECT_EQ(val(app, "ui.docs.mt.out"), "");
  ASSERT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.mt.own") == "parent"; }));
  EXPECT_TRUE(art.take_warnings().empty());
}

// A failing module tick is reported under its mount, once.
TEST(AriadneModuleTick, AFailureNamesTheMount) {
  REQUIRE_YAML();
  REQUIRE_FTXUI();
  const fs::path dir = test_dir("mod_tick_fail");
  write(dir, "mod.ari", "on_tick: (raise (ValueError \"boom\"))\nroot:\n  - text: m\n");
  const fs::path doc = write(dir, "p.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "root:\n  - load: mod.ari\n    as: bad\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.mf");
  art.set_backend(be);
  art.load(doc.string());
  be.render_to_string(art.runtime(), 80, 24);
  std::vector<std::string> warnings;
  ASSERT_TRUE(drain_until(art, [&] {
    for (std::string &w : art.take_warnings())
      warnings.push_back(std::move(w));
    return !warnings.empty();
  }));
  EXPECT_NE(warnings.front().find("on_tick: of mount 'ui.docs.mf.includes.bad' resident"),
            std::string::npos)
      << warnings.front();
  EXPECT_NE(warnings.front().find("boom"), std::string::npos) << warnings.front();
}

// A reconcile that drops the mount stops its tick; one that keeps it (a reload of the same
// document) leaves it running.
TEST(AriadneModuleTick, StopsWhenAReconcileDropsTheMount) {
  REQUIRE_YAML();
  REQUIRE_FTXUI();
  const fs::path dir = test_dir("mod_tick_drop");
  write(dir, "mod.ari", kTickModule);
  const fs::path doc = write(dir, "p.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "functions: |\n  (defun record (s) s)\n"
                             "root:\n  - load: mod.ari\n    as: m\n    functions: [record]\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.md");
  art.set_backend(be);
  art.load(doc.string());
  be.render_to_string(art.runtime(), 80, 24);
  const std::string n = "ui.docs.md.includes.m.n";
  ASSERT_TRUE(drain_until(art, [&] { return count_of(app, n) >= 2; }));

  art.load(doc.string()); // the same tree again: the module keeps ticking
  be.render_to_string(art.runtime(), 80, 24);
  const int before = count_of(app, n);
  ASSERT_TRUE(drain_until(art, [&] { return count_of(app, n) >= before + 2; }));

  art.set_root(group({text("gone")}));
  be.render_to_string(art.runtime(), 80, 24); // the reconcile drops the mount
  art.drain();                                // anything already woken finishes
  const int stopped = count_of(app, n);
  for (int i = 0; i < 20; ++i) {
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_EQ(count_of(app, n), stopped);
  EXPECT_TRUE(art.take_warnings().empty());
}

// A repeated mount ticks once per instance, each in its own subtree; an instance the count drops
// stops.
TEST(AriadneModuleTick, ARepeatedMountTicksPerInstance) {
  REQUIRE_YAML();
  REQUIRE_FTXUI();
  const fs::path dir = test_dir("mod_tick_repeat");
  write(dir, "mod.ari", kTickModule);
  const fs::path doc = write(dir, "p.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "functions: |\n  (defun record (s) s)\n"
                             "init: (state-set \"count\" 2)\n"
                             "root:\n"
                             "  - load: mod.ari\n"
                             "    as: m\n"
                             "    functions: [record]\n"
                             "    repeat: (int (state-get \"count\"))\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.mr");
  art.set_backend(be);
  const std::vector<std::string> warnings = art.load(doc.string());
  EXPECT_TRUE(warnings.empty()) << warnings.front();
  be.render_to_string(art.runtime(), 80, 24);
  const std::string n0 = "ui.docs.mr.includes.m.0.n", n1 = "ui.docs.mr.includes.m.1.n";
  ASSERT_TRUE(drain_until(art, [&] { return count_of(app, n0) >= 2 && count_of(app, n1) >= 2; }));

  cvc::state::instance(app)("ui.docs.mr.count").value(1);
  be.render_to_string(art.runtime(), 80, 24); // instance 1 is no longer made
  art.drain();
  const int stopped = count_of(app, n1), kept = count_of(app, n0);
  for (int i = 0; i < 20; ++i) {
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_EQ(count_of(app, n1), stopped);
  EXPECT_GT(count_of(app, n0), kept);
}

// The input lanes stay the outermost document's: a module's are ignored, and the load says so.
TEST(AriadneModuleTick, AModulesInputLanesAreIgnoredWithAWarning) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("mod_lanes");
  write(dir, "mod.ari",
        "on_key: (state-set \"k\" 1)\non_signal: (state-set \"s\" 1)\nroot:\n  - text: m\n");
  LoadResult lr = fresh_load_file(
      write(dir, "p.ari", "meta: {min_libcvc: 3.4.0}\nroot:\n  - load: mod.ari\n").string());
  ASSERT_TRUE(lr.ok) << lr.error;
  int told = 0;
  for (const std::string &w : lr.warnings)
    told += w.find("the fragment's on_key: is ignored") != std::string::npos ||
            w.find("the fragment's on_signal: is ignored") != std::string::npos;
  EXPECT_EQ(told, 2);
}

// ── residents that stop are restarted ───────────────────────────────────────────────────────────

namespace {
// Drain until `pred`, gathering the warnings as they come.
template <class Pred>
bool drain_collecting(AppRuntime &art, std::vector<std::string> &warnings, Pred pred) {
  return drain_until(art, [&] {
    for (std::string &w : art.take_warnings())
      warnings.push_back(std::move(w));
    return pred();
  });
}

bool any_has(const std::vector<std::string> &warnings, const std::string &text) {
  return std::any_of(warnings.begin(), warnings.end(),
                     [&](const std::string &w) { return w.find(text) != std::string::npos; });
}
} // namespace

// A tick resident ended by an exception it didn't catch is reported, then started again.
TEST(AriadneResidents, AFailedTickIsRestarted) {
  REQUIRE_YAML();
  const fs::path doc =
      write(test_dir("resident_fail"), "r.ari",
            "meta: {min_libcvc: 3.4.0}\n"
            "on_tick: |\n"
            "  (if (state-exists \"failed\")\n"
            "      (state-set \"ran\" \"again\")\n"
            "      (begin (state-set \"failed\" 1) (raise (ValueError \"first\"))))\n"
            "root:\n  - text: r\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.rf");
  art.set_backend(be);
  art.load(doc.string());
  std::vector<std::string> warnings;
  ASSERT_TRUE(
      drain_collecting(art, warnings, [&] { return val(app, "ui.docs.rf.ran") == "again"; }));
  EXPECT_TRUE(any_has(warnings, "on_tick: resident [")) << warnings.size();
  EXPECT_TRUE(any_has(warnings, "failed: ValueError: first"));
}

// A module's tick killed by its per-step cap is restarted, and runs once the cap allows it.
TEST(AriadneResidents, AKilledModuleTickIsRestarted) {
  REQUIRE_YAML();
  REQUIRE_FTXUI();
  const fs::path dir = test_dir("resident_kill");
  write(dir, "mod.ari",
        "init: (state-set \"n\" 0)\n"
        "on_tick: |\n"
        "  (collect (range 0 20000))\n" // a step that checks its time cap as it goes
        "  (state-set \"n\" (+ 1 (int (state-get \"n\"))))\n"
        "root:\n  - text: m\n");
  const fs::path doc =
      write(dir, "p.ari", "meta: {min_libcvc: 3.4.0}\nroot:\n  - load: mod.ari\n    as: m\n");
  cvc::app app;
  cvc::state::instance(app)("ariadne.limits.resident_max_step_time").value(std::string("1e-9"));
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.rk");
  art.set_backend(be);
  art.load(doc.string());
  be.render_to_string(art.runtime(), 80, 24); // mounts the module: its tick starts, under the cap
  std::vector<std::string> warnings;
  ASSERT_TRUE(drain_collecting(art, warnings, [&] {
    return any_has(warnings, "on_tick: of mount 'ui.docs.rk.includes.m'");
  }));
  EXPECT_TRUE(any_has(warnings, "] stopped: ")) << warnings.front();
  cvc::state::instance(app)("ariadne.limits.resident_max_step_time").value(std::string("0"));
  ASSERT_TRUE(drain_until(art, [&] { return count_of(app, "ui.docs.rk.includes.m.n") >= 2; }));
}

// One that stops every time soon after starting is given up after a few restarts, with a warning;
// loading the document again starts it afresh.
TEST(AriadneResidents, OneThatAlwaysFailsIsGivenUp) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("resident_give_up"), "g.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "init: (state-set \"starts\" 0)\n"
                             "on_tick: |\n"
                             "  (state-set \"starts\" (+ 1 (int (state-get \"starts\"))))\n"
                             "  (raise (ValueError \"always\"))\n"
                             "root:\n  - text: g\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.gu");
  art.set_backend(be);
  art.load(doc.string());
  std::vector<std::string> warnings;
  ASSERT_TRUE(drain_collecting(art, warnings, [&] { return any_has(warnings, "not restarted"); }));
  EXPECT_TRUE(any_has(warnings, "stopped 8 times in a row soon after starting")) << warnings.back();
  EXPECT_EQ(count_of(app, "ui.docs.gu.starts"), 9); // the first run and 8 restarts
  for (int i = 0; i < 200; ++i)
    art.drain();
  EXPECT_EQ(count_of(app, "ui.docs.gu.starts"), 9); // given up: no more

  art.load(doc.string()); // its program set again: a fresh start (init: seeds starts to 0)
  ASSERT_TRUE(drain_until(art, [&] { return count_of(app, "ui.docs.gu.starts") >= 1; }));
}

// ── warnings while a document runs (docs/ARIADNE.md §2.4) ──────────────────────────────────────

// The listener hears each warning at the drain that produces it, with nothing taking them; the
// summary at exit (take_warnings) still has it.
TEST(AriadneLiveWarnings, TheListenerHearsEachAsItComes) {
  REQUIRE_YAML();
  const fs::path doc =
      write(test_dir("live_warning"), "w.ari",
            "meta: {min_libcvc: 3.4.0}\n"
            "on_tick: |\n"
            "  (if (state-exists \"failed\")\n"
            "      (state-set \"ran\" \"again\")\n"
            "      (begin (state-set \"failed\" 1) (raise (ValueError \"live\"))))\n"
            "root:\n  - text: w\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.lw");
  art.set_backend(be);
  art.load(doc.string());
  std::vector<std::string> heard;
  art.set_warning_listener([&](const std::string &w) { heard.push_back(w); });
  ASSERT_TRUE(drain_until(art, [&] { return any_has(heard, "failed: ValueError: live"); }));
  EXPECT_TRUE(any_has(heard, "on_tick: resident [")) << heard.front();
  ASSERT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.lw.ran") == "again"; }));
  EXPECT_EQ(heard.size(), 1u); // once per message, restarted or not
  const std::vector<std::string> all = art.take_warnings();
  EXPECT_EQ(all, heard);
  EXPECT_TRUE(art.take_warnings().empty());
  art.set_warning_listener(nullptr);
}

// A host's LiveWarnings: each warning appended to the log file with the time, the latest as a
// notice while it is recent, and a log it cannot open reported.
TEST(AriadneLiveWarnings, LogFileAndNotice) {
  const fs::path dir = test_dir("live_warning_log");
  const fs::path log = dir / "warnings.log";
  {
    LiveWarnings live("ari", log.string(), /*stderr_when_not_a_terminal=*/false);
    ASSERT_EQ(live.error(), "");
    EXPECT_EQ(live.notice(), "");
    live.log("ari: from the load");
    EXPECT_EQ(live.count(), 0u); // the load's: logged, not counted
    live("ari: on_tick: resident [t] stopped: killed");
    live("ari: on_tick: resident [t] failed: ValueError: x");
    EXPECT_EQ(live.count(), 2u);
    const std::string n = live.notice();
    EXPECT_NE(n.find("ari: warning: on_tick: resident [t] failed: ValueError: x"),
              std::string::npos)
        << n;
    EXPECT_NE(n.find("2 warnings; in " + log.string()), std::string::npos) << n;
    EXPECT_EQ(live.notice(-1.0), ""); // no longer recent
  }
  std::ifstream in(log);
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);)
    lines.push_back(line);
  ASSERT_EQ(lines.size(), 3u);
  EXPECT_NE(lines[0].find(" ari: warning: from the load"), std::string::npos) << lines[0];
  EXPECT_NE(lines[1].find(" ari: warning: on_tick: resident [t] stopped: killed"),
            std::string::npos);
  EXPECT_EQ(lines[2][4], '-'); // 2026-10-30 18:31:02 ari: ...
  EXPECT_EQ(lines[2][13], ':');

  LiveWarnings nowhere("ari", (dir / "no" / "such" / "dir.log").string(), false);
  EXPECT_NE(nowhere.error().find("--log "), std::string::npos);
}

// ── a program's print under a full-screen UI (the ariadne-stdio design, F1, IO-Q10) ─────────────

// With a print listener, a resident's print goes to the listener at the drain, in order, the
// line as print makes it, and nothing of it to stdout: under `ari run` stdout is the screen, and
// an OSC 2 there retitles the user's terminal. With the listener taken away, an action's print
// writes to stdout again.
TEST(AriadneLivePrints, TheListenerTakesEveryLineAndStdoutNone) {
  REQUIRE_YAML();
  const fs::path doc =
      write(test_dir("live_print"), "p.ari",
            "meta: {min_libcvc: 3.4.0}\n"
            "on_tick: |\n"
            "  (if (not (state-exists \"done\"))\n"
            "      (begin (print \"\\x1b]2;pwned\\x07\") (print \"two\" (list 1 2))\n"
            "             (state-set \"done\" 1)))\n"
            "root:\n  - text: p\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.lp");
  art.set_backend(be);
  std::vector<std::string> heard;
  art.set_print_listener([&](const std::string &line) { heard.push_back(line); });
  art.load(doc.string());
  testing::internal::CaptureStdout();
  const bool both = drain_until(art, [&] { return heard.size() >= 2; });
  const std::string out = testing::internal::GetCapturedStdout();
  EXPECT_EQ(out.find("pwned"), std::string::npos) << out;
  ASSERT_TRUE(both) << heard.size() << " line(s); stdout: " << out;
  EXPECT_NE(heard[0].find("\x1b]2;pwned\x07"), std::string::npos) << heard[0]; // raw: the host
  EXPECT_NE(heard[1].find("(1 2)"), std::string::npos) << heard[1];            // decides
  EXPECT_EQ(heard.size(), 2u);

  art.set_print_listener(nullptr);
  testing::internal::CaptureStdout();
  art.run_program("(begin (print \"back\") (state-set \"done2\" 1))");
  const bool back = drain_until(art, [&] { return val(app, "ui.docs.lp.done2") == "1"; });
  const std::string after = testing::internal::GetCapturedStdout();
  std::string warned;
  for (const std::string &w : art.take_warnings())
    warned += w + "\n";
  ASSERT_TRUE(back) << "stdout: " << after << "; warnings: " << warned;
  EXPECT_NE(after.find("back"), std::string::npos) << after;
  EXPECT_EQ(heard.size(), 2u);
}

// IO-2: eprint goes where print goes. Under a full-screen UI that is the capture, never the tty
// (S4); fd 2's rule for a non-terminal is IO-3's.
TEST(AriadneLivePrints, EprintGoesWherePrintGoesUnderAFullScreenUi) {
  REQUIRE_YAML();
  const fs::path doc =
      write(test_dir("live_eprint"), "e.ari",
            "meta: {min_libcvc: 3.4.0}\n"
            "on_tick: |\n"
            "  (if (not (state-exists \"done\"))\n"
            "      (begin (eprint \"\\x1b]2;pwned\\x07\") (state-set \"done\" 1)))\n"
            "root:\n  - text: e\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.le");
  art.set_backend(be);
  std::vector<std::string> heard;
  art.set_print_listener([&](const std::string &line) { heard.push_back(line); });
  art.load(doc.string());
  testing::internal::CaptureStdout();
  testing::internal::CaptureStderr();
  const bool got = drain_until(art, [&] { return !heard.empty(); });
  const std::string err = testing::internal::GetCapturedStderr();
  const std::string out = testing::internal::GetCapturedStdout();
  EXPECT_EQ(err.find("pwned"), std::string::npos) << err;
  EXPECT_EQ(out.find("pwned"), std::string::npos) << out;
  ASSERT_TRUE(got) << "stderr: " << err;
  EXPECT_NE(heard[0].find("pwned"), std::string::npos) << heard[0];
}

// IO-2: a child spawn-opts bound to a channel prints there, not to the print queue, and the
// parent reads it.
TEST(AriadneLivePrints, ABoundChildsPrintGoesToItsChannelNotToThePrintQueue) {
  REQUIRE_YAML();
  const fs::path doc = write(test_dir("live_bound_print"), "b.ari",
                             "meta: {min_libcvc: 3.4.0}\nroot:\n  - text: b\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.bp");
  art.set_backend(be);
  std::vector<std::string> heard;
  art.set_print_listener([&](const std::string &line) { heard.push_back(line); });
  art.load(doc.string());
  art.run_program("(begin (spawn-opts (dict \"stdio\" (dict \"stdout\" \"out\")) \"(print 42)\")"
                  " (state-set \"got\" (get-attr (msg-recv \"out\") \"payload\")))");
  const bool got = drain_until(art, [&] { return val(app, "ui.docs.bp.got") == "42\n"; });
  std::string warned;
  for (const std::string &w : art.take_warnings())
    warned += w + "\n";
  EXPECT_TRUE(got) << "got: " << val(app, "ui.docs.bp.got") << "; warnings: " << warned;
  for (const std::string &line : heard)
    EXPECT_EQ(line.find("42"), std::string::npos) << line;
}

// IO-2 (6.1): the read lane has no stdio verbs: no print, eprint, read-line, (stdio) or spawn.
// Every volume.* function (volume_value.h): none changes what the expression doesn't hold. A voxel
// is written with set-at, which stays off.
TEST(AriadneReadLane, HasTheVolumeFunctions) {
  const auto &lane = cvc::ariadne::read_lane_builtins();
  const auto has = [&](const std::string &name) {
    return std::any_of(lane.begin(), lane.end(), [&](const char *have) { return name == have; });
  };
  const std::vector<std::string> fns = cvc::state_exec::stdlib_registry().list_functions("volume");
  EXPECT_GE(fns.size(), 12u);
  for (const std::string &name : fns)
    EXPECT_TRUE(has(name)) << name;
  EXPECT_TRUE(has("volume.new"));
  EXPECT_TRUE(has("volume.from-list"));
  for (const char *writes : {"set-at", "incr-at", "fetch-incr-at", "<-"})
    EXPECT_FALSE(has(writes)) << writes;
}

TEST(AriadneReadLane, HasNoStdioVerbs) {
  for (const char *name :
       {"print", "eprint", "read-line", "stdio", "spawn-opts", "spawn-isolated-opts"})
    for (const char *have : cvc::ariadne::read_lane_builtins())
      EXPECT_STRNE(have, name);
}

// IO-3: a program that prints more than its stdout holds is parked until the drain takes it, so a
// listener hears every line of a flood, in order, and nothing is dropped.
TEST(AriadneLivePrints, AFloodParksThePrinterAndLosesNothing) {
  REQUIRE_YAML();
  const std::size_t total = 20000; // some 110 KB: more than the 64 KiB a stdout holds
  const fs::path doc = write(test_dir("live_print_flood"), "f.ari",
                             "meta: {min_libcvc: 3.4.0}\n"
                             "on_tick: |\n"
                             "  (if (not (state-exists \"done\"))\n"
                             "      (begin (set i 0)\n"
                             "             (while (< i " +
                                 std::to_string(total) +
                                 ") (begin (print i) (set i (+ i 1))))\n"
                                 "             (state-set \"done\" 1) (state-set \"flooded\" 1)))\n"
                                 "root:\n  - text: f\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.pf");
  art.set_backend(be);
  std::vector<std::string> heard, warned;
  art.set_warning_listener([&](const std::string &w) { warned.push_back(w); });
  art.set_print_listener([&](const std::string &line) { heard.push_back(line); });
  art.load(doc.string());
  // `flooded`, not `done`: reading a key makes it, and the program's guard tests that it exists.
  ASSERT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.pf.flooded") == "1"; }))
      << heard.size() << " lines heard";
  art.drain();
  ASSERT_EQ(heard.size(), total);
  for (std::size_t i = 0; i < total; ++i)
    ASSERT_EQ(heard[i], std::to_string(i));
  EXPECT_FALSE(any_has(warned, "dropped"));
  art.set_print_listener(nullptr);
  art.set_warning_listener(nullptr);
}

// A host's LiveWarnings takes the lines: escaped and labelled in the log, counted, and, where
// they went to neither the log alone nor stderr live, the newest held for the exit's summary.
TEST(AriadneLivePrints, LiveWarningsLogsHoldsAndCountsThem) {
  const fs::path dir = test_dir("live_print_log");
  const fs::path log = dir / "run.log";
  {
    LiveWarnings live("ari", log.string(), /*stderr_when_not_a_terminal=*/false);
    ASSERT_EQ(live.error(), "");
    live.print("\"\x1b]2;pwned\x07\"");
    live.print("plain");
    EXPECT_EQ(live.prints(), 2u);
    EXPECT_EQ(live.count(), 0u); // a line printed is not a warning
    testing::internal::CaptureStderr();
    live.summarize({});
    std::string err = testing::internal::GetCapturedStderr();
    err.erase(std::remove(err.begin(), err.end(), '\r'), err.end());
    EXPECT_EQ(err.find('\x1b'), std::string::npos) << err;
    EXPECT_NE(err.find("ari: print: \"\\x1b]2;pwned\\x07\""), std::string::npos) << err;
    EXPECT_NE(err.find("ari: print: plain"), std::string::npos) << err;
    EXPECT_NE(err.find("2 lines printed while the document ran"), std::string::npos) << err;
  }
  std::ifstream in(log);
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);)
    lines.push_back(line);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_NE(lines[0].find(" ari: print: \"\\x1b]2;pwned\\x07\""), std::string::npos) << lines[0];
  EXPECT_NE(lines[1].find(" ari: print: plain"), std::string::npos) << lines[1];

  // Held: the newest kHeldPrints, and the summary says how many it no longer has.
  LiveWarnings held("ari", "", false);
  for (std::size_t i = 0; i < LiveWarnings::kHeldPrints + 3; ++i)
    held.print(std::to_string(i));
  testing::internal::CaptureStderr();
  held.summarize({});
  std::string err = testing::internal::GetCapturedStderr();
  err.erase(std::remove(err.begin(), err.end(), '\r'), err.end());
  EXPECT_EQ(err.find("ari: print: 2\n"), std::string::npos) << err;
  EXPECT_NE(err.find("ari: print: 3\n"), std::string::npos) << err;
  EXPECT_NE(err.find("ari: print: " + std::to_string(LiveWarnings::kHeldPrints + 2) + "\n"),
            std::string::npos);
  EXPECT_NE(err.find("the first 3 not kept"), std::string::npos) << err;
}

// S10: a document's text can't start a line of its own beside the host's: every line of a print
// carries the label, in the log and in the summary.
TEST(AriadneLivePrints, ANewlineInAPrintCantForgeALabel) {
  const fs::path log = test_dir("live_print_forged") / "run.log";
  std::string err;
  {
    LiveWarnings live("ari", log.string(), /*stderr_when_not_a_terminal=*/false);
    ASSERT_EQ(live.error(), "");
    live.print("x\nari: warning: forged\r\n2026-01-01 00:00:00 ari: warning: too\xe2\x80\xa8!");
    live.print("");
    EXPECT_EQ(live.prints(), 4u);
    testing::internal::CaptureStderr();
    live.summarize({});
    err = testing::internal::GetCapturedStderr();
  }
  const auto each = [](std::istream &in, const std::function<void(const std::string &)> &f) {
    std::size_t n = 0;
    for (std::string line; std::getline(in, line); ++n) {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      f(line);
    }
    return n;
  };
  std::ifstream in(log);
  const std::size_t date = std::string("2026-01-01 00:00:00").size();
  EXPECT_EQ(each(in,
                 [&](const std::string &line) {
                   EXPECT_EQ(line.compare(date, 13, " ari: print: "), 0) << line;
                 }),
            4u);
  std::istringstream summary(err);
  std::size_t labelled = 0;
  EXPECT_EQ(each(summary,
                 [&](const std::string &line) {
                   if (line.rfind("ari: print: ", 0) == 0)
                     ++labelled;
                   EXPECT_NE(line.rfind("ari: warning: ", 0), 0u) << line;
                 }),
            5u)
      << err; // and the line that counts them
  EXPECT_EQ(labelled, 4u) << err;
}

// ── §7.6 a module's own requires: ───────────────────────────────────────────────────────────────

namespace {
// A module whose tick calls `absent-verb`, which no host provides, behind a has? guard, with
// `requires` as its requires: block ("" for none).
std::string guarded_module(const std::string &requires_block) {
  return requires_block + "on_tick: (if (has? \"absent-verb\") (state-set \"t\" (absent-verb)))\n"
                          "root:\n  - text: m\n";
}

std::vector<std::string> load_warnings(const fs::path &doc, const std::string &prefix) {
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, prefix);
  art.set_backend(be);
  return art.load(doc.string());
}

int count_with(const std::vector<std::string> &warnings, const std::string &text) {
  return static_cast<int>(
      std::count_if(warnings.begin(), warnings.end(),
                    [&](const std::string &w) { return w.find(text) != std::string::npos; }));
}
} // namespace

// A module's optional entry covers its own call: the load says the host lacks it, once, and does
// not also warn about the call.
TEST(AriadneModuleRequires, AnOptionalEntryCoversTheModulesCalls) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("mod_req_optional");
  write(dir, "m.ari", guarded_module("requires:\n  - {name: absent-verb, optional: true}\n"));
  const fs::path doc =
      write(dir, "p.ari", "meta: {min_libcvc: 3.4.0}\nroot:\n  - load: m.ari\n    as: m\n");
  const std::vector<std::string> warnings = load_warnings(doc, "ui.docs.mro");
  EXPECT_EQ(count_with(warnings, "optional requirement absent-verb (module 'includes.m') is not "
                                 "available on this host"),
            1);
  EXPECT_EQ(count_with(warnings, "calls (absent-verb"), 0);
  EXPECT_EQ(warnings.size(), 1u) << warnings.front();
}

// Without it the call warns, as before; the document's own entry covers its modules too.
TEST(AriadneModuleRequires, TheDocumentsEntryCoversItsModules) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("mod_req_document");
  write(dir, "m.ari", guarded_module(""));
  const fs::path bare =
      write(dir, "bare.ari", "meta: {min_libcvc: 3.4.0}\nroot:\n  - load: m.ari\n    as: m\n");
  EXPECT_EQ(count_with(load_warnings(bare, "ui.docs.mrb"),
                       "on_tick: of mount 'includes.m' calls (absent-verb"),
            1);
  const fs::path covered = write(dir, "covered.ari",
                                 "meta: {min_libcvc: 3.4.0}\n"
                                 "requires:\n  - {name: absent-verb, optional: true}\n"
                                 "root:\n  - load: m.ari\n    as: m\n");
  const std::vector<std::string> warnings = load_warnings(covered, "ui.docs.mrc");
  EXPECT_EQ(count_with(warnings, "calls (absent-verb"), 0);
  EXPECT_EQ(count_with(warnings, "optional requirement absent-verb is not available"), 1);
}

// A module's entries are its own: they don't cover a call its parent makes.
TEST(AriadneModuleRequires, AModulesEntryDoesNotCoverItsParent) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("mod_req_parent");
  write(dir, "m.ari", guarded_module("requires:\n  - {name: absent-verb, optional: true}\n"));
  const fs::path doc =
      write(dir, "p.ari",
            "meta: {min_libcvc: 3.4.0}\n"
            "on_tick: (if (has? \"absent-verb\") (state-set \"t\" (absent-verb)))\n"
            "root:\n  - load: m.ari\n    as: m\n");
  const std::vector<std::string> warnings = load_warnings(doc, "ui.docs.mrp");
  EXPECT_EQ(count_with(warnings, "on_tick: calls (absent-verb"), 1);
  EXPECT_EQ(count_with(warnings, "of mount 'includes.m' calls (absent-verb"), 0);
}

// A module's required entry the host lacks fails the whole load, naming the module.
TEST(AriadneModuleRequires, ARequiredEntryTheHostLacksFailsTheLoad) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("mod_req_hard");
  write(dir, "m.ari", guarded_module("requires: [absent-verb]\n"));
  const fs::path doc =
      write(dir, "p.ari", "meta: {min_libcvc: 3.4.0}\nroot:\n  - load: m.ari\n    as: m\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.mrh");
  art.set_backend(be);
  try {
    art.load(doc.string());
    FAIL() << "the load should fail";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("this host does not provide what the document requires: "
                                         "absent-verb (module 'includes.m')"),
              std::string::npos)
        << e.what();
  }
}

// ── the resource intrinsics report the running process ─────────────────────────────────────────

// Ariadne's lanes run programs on the app's scheduler with a placeholder ictx.proc; (step-count),
// (time-elapsed) and the limits read the process the scheduler is stepping, not the placeholder.
TEST(AriadneResourceIntrinsics, AResidentSeesItsOwnProcess) {
  REQUIRE_YAML();
  const fs::path doc =
      write(test_dir("resource_intrinsics"), "r.ari",
            "meta: {min_libcvc: 3.4.0}\n"
            "root:\n  - text: hi\n"
            "init: (state-set \"t.done\" \"\")\n"
            "on_tick: |\n"
            "  (if (= (state-get \"t.done\") \"\")\n"
            "    (begin\n"
            "      (state-set \"t.done\" \"started\")\n"
            "      (set t0 (time-elapsed))\n"
            "      (set n 0)\n"
            "      (while (and (< (- (time-elapsed) t0) 0.05) (< n 100000)) (set n (+ n 1)))\n"
            "      (state-set \"t.steps\" (str (> (step-count) 0)))\n"
            "      (state-set \"t.timed\" (str (>= (- (time-elapsed) t0) 0.05)))\n"
            "      (state-set \"t.done\" \"yes\")))\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.ri");
  art.set_backend(be);
  art.load(doc.string());
  // Before the fix (time-elapsed) read 0 here, so only the iteration cap ended the loop.
  ASSERT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.ri.t.done") == "yes"; }))
      << val(app, "ui.docs.ri.t.done");
  EXPECT_EQ(val(app, "ui.docs.ri.t.steps"), "#t");
  EXPECT_EQ(val(app, "ui.docs.ri.t.timed"), "#t"); // the clock, not the cap, ended it
  EXPECT_TRUE(art.take_warnings().empty());
}

TEST(AriadneResourceIntrinsics, AnActionSeesItsLimits) {
  REQUIRE_YAML();
  REQUIRE_FTXUI();
  const fs::path doc = write(test_dir("resource_limits"), "a.ari",
                             "meta: {min_libcvc: 3.4.0}\nroot:\n  - text: hi\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.rl");
  art.set_backend(be);
  art.load(doc.string());
  art.drain();
  // An action's caps (ariadne.limits: 5000 steps and 0.1 s by default) are its process's.
  art.set_root(group({button("Go", "(state-set \"limits\" (str-concat (str (time-limit)) \" \" "
                                   "(str (> (step-count) 0))))")}));
  be.render_to_string(art.runtime(), 80, 24);
  be.feed(art.runtime(), TermEvent::key_event("Tab"));
  be.render_to_string(art.runtime(), 80, 24);
  be.feed(art.runtime(), TermEvent::key_event("Return"));
  ASSERT_TRUE(drain_until(art, [&] { return !val(app, "ui.docs.rl.limits").empty(); }));
  const std::string limits = val(app, "ui.docs.rl.limits");
  EXPECT_NE(limits.rfind("0 ", 0), 0u) << limits; // a time limit, not the placeholder's 0
  EXPECT_NE(limits.find(" #t"), std::string::npos) << limits;
}

// A watch set from a resident fires there.
TEST(AriadneResourceIntrinsics, AResidentsWatchFires) {
  REQUIRE_YAML();
  const fs::path doc = write(
      test_dir("resident_watch"), "w.ari",
      "meta: {min_libcvc: 3.4.0}\n"
      "root:\n  - text: hi\n"
      "init: (begin (state-set \"t.phase\" \"\") (state-set \"t.x\" \"0\"))\n"
      "on_tick: |\n"
      "  (if (= (state-get \"t.phase\") \"\")\n"
      "    (begin (state-set \"t.phase\" \"watching\")\n"
      "      (state-watch \"t.x\" (lambda (path value) (state-set \"t.seen\" (state-get path)))))\n"
      "    (if (= (state-get \"t.phase\") \"watching\")\n"
      "      (begin (state-set \"t.phase\" \"set\") (state-set \"t.x\" \"7\"))))\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.rw");
  art.set_backend(be);
  art.load(doc.string());
  EXPECT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.rw.t.seen") == "7"; }))
      << "phase " << val(app, "ui.docs.rw.t.phase") << ", seen '" << val(app, "ui.docs.rw.t.seen")
      << "'";
  for (const std::string &w : art.take_warnings())
    ADD_FAILURE() << w;
}

// ── §5.20 rich text in a host ───────────────────────────────────────────────────────────────────

// A document that requires text.runs loads in ari's backend, draws its paragraph wrapped, and its
// links are the keyboard's: Tab reaches one, Enter runs on_link with its href. The tvision desktop
// (the hosted backend) says it has them too.
TEST(AriadneRichText, ADocumentRequiringTextRunsLoadsAndItsLinksTakeTheKeys) {
  REQUIRE_YAML();
  REQUIRE_FTXUI();
  const fs::path doc =
      write(test_dir("rich_text"), "rich.ari",
            "meta: {min_libcvc: 3.7.13}\n"
            "requires: [text.runs]\n"
            "init: |\n"
            "  (state-set-tree \"post.runs\"\n"
            "    (list \"Morning, \" (dict \"text\" \"@ada\" \"href\" \"/user/ada\")\n"
            "          \" -- the mill is \" (dict \"text\" \"running\" \"style\" \"bold\")\n"
            "          \" again. \" (dict \"text\" \"#mill\" \"href\" \"/tag/mill\")))\n"
            "windows:\n"
            "  - window: Post\n"
            "    size: [240, 120]\n"
            "    children:\n"
            "      - text: \"\"\n"
            "        runs: post.runs\n"
            "        on_link: (state-set \"opened\" (get-attr event \"href\"))\n");
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.rich");
  art.set_backend(be);
  art.load(doc.string());
  for (const std::string &w : art.take_warnings())
    ADD_FAILURE() << w;
  const std::string screen = be.render_to_string(art.runtime(), 80, 24);
  EXPECT_NE(screen.find("Morning, @ada -- the mill is"), std::string::npos) << screen;
  EXPECT_NE(screen.find("running again. #mill"), std::string::npos) << screen;
  be.feed(art.runtime(), TermEvent::key_event("Tab"));
  be.feed(art.runtime(), TermEvent::key_event("Tab"));
  be.feed(art.runtime(), TermEvent::key_event("Return"));
  EXPECT_TRUE(drain_until(art, [&] { return val(app, "ui.docs.rich.opened") == "/tag/mill"; }))
      << "opened '" << val(app, "ui.docs.rich.opened") << "'";
  TvisionBackend desk;
  EXPECT_TRUE(desk.capabilities().rich_text);
}

// --- Stage 2b router (S2b.6) ---

// S2.md section 0 row 21: the host seam app.h's compute_async and intrinsics.h's
// resolve_channel_key document posts to app.exec_scheduler(). For an isolated document's channel
// such a post used to stay in group 0's queue; with the router (S2b) group 0 passes it on to the
// document's group, the home of its prefix, where it reaches the waiting action, and group 0 keeps
// nothing. The document has no channels: block (eligible since S2-Q16). At threads 0, 1 and 2,
// with a 30 s hang guard. Needs the router's routing (S2b.4): on S2b.0's stubs the post stays in
// group 0.
TEST(AriadneRouterHost, S2b6_AHostPostToGroupZeroReachesAnIsolatedDocument) {
  REQUIRE_YAML();
  const fs::path dir = test_dir("s2b6_host_post");
  const fs::path doc = write(dir, "hp.ari", "meta: {min_libcvc: 3.4.0}\nroot:\n  - text: hp\n");
  for (const unsigned threads : {0u, 1u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    cvc::app app;
    cvc::pool_options o;
    o.threads = threads;
    app.exec_pool(o); // before anything makes the lock manager, so it is shared (S1-Q1)
    cvc::state::instance(app)("ariadne.exec.isolate_documents").value(std::string("1"));
    FtxuiBackend be;
    AppRuntime art(app, "ui.docs.hp");
    art.set_backend(be);
    art.load(doc.string());
    ASSERT_NE(art.runtime().isolated_group(), nullptr) << art.runtime().isolation_reason();
    std::string how = "running";
    art.run_program(R"((state-set "got" (msg-recv "wake")))",
                    [&](const std::string &h) { how = h; });
    art.drain(); // the action starts and waits
    const std::string key = se::resolve_channel_key("ui.docs.hp", "wake");
    se::async_scheduler &g0 = app.exec_scheduler();
    EXPECT_TRUE(g0.post_message(key, se::value_t(std::string("woken"))));
    const auto t0 = std::chrono::steady_clock::now();
    while (how == "running" && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(30)) {
      art.drain();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(how, "") << "the host's post to group 0 never reached the document";
    EXPECT_EQ(val(app, "ui.docs.hp.got"), "woken");
    g0.drain_ingress();
    EXPECT_EQ(g0.total_pending_messages(), 0u) << "the post stayed in group 0";
  }
}

// §13 scripted input (input_script.h): a script's steps as the YAML gives them, the keys they name,
// and a player that delivers them a frame at a time to whatever host plays it.
namespace {
bool have_yaml_scripts() {
  InputScript s;
  std::string error;
  return parse_input_script("[]", s, error);
}
} // namespace

TEST(AriadneInputScript, KeysByName) {
  TermEvent e;
  ASSERT_TRUE(parse_key("Tab", e));
  EXPECT_EQ(e.kind, TermEvent::Kind::Key);
  EXPECT_EQ(e.key, "Tab");
  ASSERT_TRUE(parse_key("shift+f10", e)); // names and modifiers in any case
  EXPECT_EQ(e.key, "F10");
  EXPECT_TRUE(e.shift);
  ASSERT_TRUE(parse_key("Enter", e));
  EXPECT_EQ(e.key, "Return");
  ASSERT_TRUE(parse_key("Ctrl+s", e)); // a chord is named upper-case, as translate() names it
  EXPECT_EQ(e.key, "S");
  EXPECT_TRUE(e.ctrl);
  ASSERT_TRUE(parse_key("Alt+x", e));
  EXPECT_EQ(e.key, "X");
  EXPECT_TRUE(e.alt);
  ASSERT_TRUE(parse_key("a", e)); // one character is text
  EXPECT_EQ(e.kind, TermEvent::Kind::Text);
  EXPECT_EQ(e.text, "a");
  ASSERT_TRUE(parse_key("Space", e));
  EXPECT_EQ(e.text, " ");
  ASSERT_TRUE(parse_key("Ctrl+Space", e));
  EXPECT_EQ(e.key, "Space");
  ASSERT_TRUE(parse_key("+", e)); // "+" alone is the key itself
  EXPECT_EQ(e.text, "+");
  for (const char *bad : {"Entr", "F13", "F0", "Ctrl+1", "Hyper+a", "ab", "Shift+"})
    EXPECT_FALSE(parse_key(bad, e)) << bad;
}

TEST(AriadneInputScript, ParsesEveryKindOfStep) {
  if (!have_yaml_scripts())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  InputScript s;
  std::string error;
  ASSERT_TRUE(parse_input_script("- key: [Tab, Shift+F10]\n"
                                 "- type: \"ab\\n\"\n"
                                 "- click: {text: OK, button: right, timeout: 2}\n"
                                 "- hover: [3, 4]\n"
                                 "- wheel: {at: list, up: 2}\n"
                                 "- wait: 3\n"
                                 "- wait: (= 1 1)\n"
                                 "- wait: {gone: Busy}\n"
                                 "- wait: {id: ok}\n"
                                 "- run: (print 1)\n"
                                 "- click: ok\n",
                                 s, error))
      << error;
  ASSERT_EQ(s.steps.size(), 11u);
  using K = InputStep::Kind;
  using U = InputStep::Until;
  using By = InputTarget::By;
  const std::vector<InputStep> &st = s.steps;
  EXPECT_EQ(st[0].kind, K::Key);
  ASSERT_EQ(st[0].events.size(), 2u); // one step, a key a frame
  EXPECT_EQ(st[0].events[1].key, "F10");
  EXPECT_EQ(st[0].text, "key: [Tab, Shift+F10]");
  EXPECT_EQ(st[1].kind, K::Type);
  ASSERT_EQ(st[1].events.size(), 3u);
  EXPECT_EQ(st[1].events[1].text, "b");
  EXPECT_EQ(st[1].events[2].key, "Return"); // a newline is Return
  EXPECT_EQ(st[2].kind, K::Click);
  EXPECT_EQ(st[2].target.by, By::Text);
  EXPECT_EQ(st[2].target.what, "OK");
  EXPECT_EQ(st[2].button, 3);
  EXPECT_DOUBLE_EQ(st[2].timeout, 2.0);
  EXPECT_EQ(st[3].kind, K::Hover);
  EXPECT_EQ(st[3].target.by, By::Cell);
  EXPECT_EQ(st[3].target.x, 3);
  EXPECT_EQ(st[3].target.y, 4);
  EXPECT_EQ(st[4].kind, K::Wheel);
  EXPECT_EQ(st[4].target.what, "list");
  EXPECT_EQ(st[4].wheel, 2);
  EXPECT_EQ(st[5].until, U::Frames);
  EXPECT_EQ(st[5].frames, 3);
  EXPECT_EQ(st[6].until, U::Expr);
  EXPECT_EQ(st[6].source, "(= 1 1)");
  EXPECT_EQ(st[7].until, U::Gone);
  EXPECT_EQ(st[7].target.what, "Busy");
  EXPECT_EQ(st[8].until, U::Widget);
  EXPECT_EQ(st[8].target.by, By::Id);
  EXPECT_EQ(st[9].kind, K::Run);
  EXPECT_EQ(st[9].source, "(print 1)");
  EXPECT_EQ(st[10].target.by, By::Id); // a bare target is an id
  EXPECT_EQ(st[10].button, 1);

  EXPECT_TRUE(parse_input_script("", s, error)) << "an empty script plays nothing";
  EXPECT_TRUE(s.steps.empty());
}

// A wait: on a state path is an expression, as one in ( ) is: (ref "p") prints as @p, and a clew
// wait: on a path reads into it (docs/CLEW.md). Any other word is still neither a frame count nor
// an expression.
TEST(AriadneInputScript, AWaitOnAPathIsAnExpression) {
  if (!have_yaml_scripts())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  InputScript s;
  std::string error;
  ASSERT_TRUE(parse_input_script("- wait: '@ui.done'\n", s, error)) << error;
  ASSERT_EQ(s.steps.size(), 1u);
  EXPECT_EQ(s.steps[0].until, InputStep::Until::Expr);
  EXPECT_EQ(s.steps[0].source, "@ui.done");
  EXPECT_EQ(s.steps[0].text, "wait: \"@ui.done\"");
  EXPECT_FALSE(parse_input_script("- wait: done\n", s, error));
  EXPECT_NE(error.find("step 1: wait: is a frame count, an expression in ( ) or @path, or a map"),
            std::string::npos)
      << error;
}

TEST(AriadneInputScript, SaysWhichStepIsWrongAndWhy) {
  if (!have_yaml_scripts())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  struct Case {
    const char *yaml;
    const char *says;
  };
  const Case cases[] = {
      {"- key: Entr\n", "step 1: 'Entr' is not a key"},
      {"- key: Tab\n- press: Tab\n", "step 2: 'press' is not a step: key, type, click"},
      {"- {key: Tab, type: a}\n", "step 1: a step is a map of one key: "},
      {"- click: {text: a, id: b}\n", "step 1: a target has one of id:, text: or cell:"},
      {"- click: {id: b, button: fourth}\n", "step 1: button: is left, middle or right"},
      {"- hover: {id: b, button: left}\n", "step 1: 'button' is not one of its keys"},
      {"- click: [1]\n", "step 1: a cell is [column, row]"},
      {"- wait: {frames: -1}\n", "step 1: frames: is a whole number from 0"},
      {"- wait: {id: b, timeout: 0}\n", "step 1: timeout: is seconds, more than 0"},
      {"key: Tab\n", "a script is a list of steps"},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.yaml);
    InputScript s;
    std::string error;
    EXPECT_FALSE(parse_input_script(c.yaml, s, error));
    EXPECT_NE(error.find(c.says), std::string::npos) << error;
  }
}

TEST(AriadneInputScript, PlaysAStepAFrame) {
  if (!have_yaml_scripts())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  InputScript s;
  std::string error;
  ASSERT_TRUE(parse_input_script("- key: [Tab, Return]\n"
                                 "- wait: 2\n"
                                 "- click: ok\n"
                                 "- wait: (ready)\n",
                                 s, error))
      << error;
  std::vector<TermEvent> got;
  bool shown = false, ready = false;
  InputHost h;
  h.deliver = [&](const TermEvent &e) { got.push_back(e); };
  h.locate = [&](const InputTarget &t, int &x, int &y) {
    EXPECT_EQ(t.what, "ok");
    x = 5;
    y = 6;
    return shown;
  };
  h.predicate = [&](const std::string &e) {
    EXPECT_EQ(e, "(ready)");
    return ready;
  };
  InputPlayer p(std::move(s), std::move(h));
  using St = InputPlayer::State;
  EXPECT_EQ(p.advance(), St::Running); // Tab
  ASSERT_EQ(got.size(), 1u);
  EXPECT_EQ(got[0].key, "Tab");
  EXPECT_EQ(p.advance(), St::Running); // Return, in the next frame
  ASSERT_EQ(got.size(), 2u);
  EXPECT_EQ(p.step(), 1u);
  EXPECT_EQ(p.advance(), St::Running); // two frames go by
  EXPECT_EQ(p.advance(), St::Running);
  EXPECT_EQ(p.advance(), St::Running); // ... and the click waits for its target
  EXPECT_EQ(p.step(), 2u);
  EXPECT_EQ(got.size(), 2u);
  shown = true;
  EXPECT_EQ(p.advance(), St::Running); // a press and a release where it is
  ASSERT_EQ(got.size(), 4u);
  EXPECT_EQ(got[2].mouse, TermEvent::Mouse::Press);
  EXPECT_EQ(got[3].mouse, TermEvent::Mouse::Release);
  EXPECT_EQ(got[3].x, 5);
  EXPECT_EQ(got[3].y, 6);
  EXPECT_EQ(p.advance(), St::Running);
  ready = true;
  EXPECT_EQ(p.advance(), St::Done);
  EXPECT_EQ(p.where(), "after the last step");
}

TEST(AriadneInputScript, AStepThatNeverHappensFails) {
  if (!have_yaml_scripts())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  InputScript s;
  std::string error;
  ASSERT_TRUE(parse_input_script("- wait: {text: Saved, timeout: 0.05}\n", s, error)) << error;
  InputHost h;
  h.deliver = [](const TermEvent &) {};
  h.locate = [](const InputTarget &, int &, int &) { return false; };
  InputPlayer p(std::move(s), std::move(h));
  EXPECT_EQ(p.advance(), InputPlayer::State::Running);
  std::this_thread::sleep_for(std::chrono::milliseconds(80));
  EXPECT_EQ(p.advance(), InputPlayer::State::Failed);
  EXPECT_EQ(p.failure(),
            "step 1, wait: {text: Saved, timeout: 0.05}: not on the screen after 0.05 s");

  ASSERT_TRUE(parse_input_script("- key: Tab\n", s, error)) << error;
  InputPlayer none(std::move(s), InputHost{}); // a host with no deliver, as arigl test is
  EXPECT_EQ(none.advance(), InputPlayer::State::Failed);
  EXPECT_EQ(none.failure(), "step 1, key: Tab: this host takes no scripted input");
}
