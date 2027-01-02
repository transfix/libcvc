// `ari test` and `arigl test` — see inc/cvc/ariadne/host_test.h.

#include <algorithm>
#include <cstdio>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/doc_coverage.h> // ACV-8: each test's coverage on its own
#include <cvc/ariadne/grants.h>       // --mounted: the tokens a document alone holds
#include <cvc/ariadne/host_cli.h>
#include <cvc/ariadne/host_test.h>
#include <cvc/ariadne/loader.h>   // set_test_run: what the tests call, test-only imports
#include <cvc/ariadne/requires.h> // is_optional_requirement_warning: a note, not a failure
#include <cvc/state/state.h>      // the run's action time backstop; --mounted's document
#include <exception>
#include <fstream>
#include <map>
#include <optional>
#include <thread>
#include <utility>

namespace cvc {
namespace ariadne {

namespace {

bool has_flag(const HostOptions &o, const char *flag) {
  return std::find(o.extra_flags.begin(), o.extra_flags.end(), flag) != o.extra_flags.end();
}

// Each line of `text` after `prefix` (a failure with the screen under it has several).
void print_lines(const char *prefix, const std::string &text) {
  for (std::size_t start = 0;;) {
    const std::size_t nl = text.find('\n', start);
    std::printf("%s%s\n", prefix, text.substr(start, nl - start).c_str());
    if (nl == std::string::npos)
      break;
    start = nl + 1;
  }
}

// A warning, without the "ari: " every runtime warning starts with.
std::string trim_ari(std::string w) {
  if (w.rfind("ari: ", 0) == 0)
    w.erase(0, 5);
  return w;
}

// A directory on the command line (§13): each test suite and each document with tests: in it and
// in its subdirectories, in path order, with each .ari YAML cannot read (which its run reports,
// rather than leave a broken suite out). A file or directory whose name starts with '.' is passed
// over (.git, an editor's).
std::vector<std::string> tested_files(const std::string &dir) {
  namespace fs = std::filesystem;
  std::vector<fs::path> found;
  std::error_code ec;
  fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
  for (const fs::recursive_directory_iterator end{}; !ec && it != end; it.increment(ec)) {
    const fs::path &p = it->path();
    const std::string leaf = p.filename().string();
    std::error_code kind;
    if (!leaf.empty() && leaf[0] == '.') {
      if (it->is_directory(kind))
        it.disable_recursion_pending();
      continue;
    }
    if (p.extension() == ".ari" && it->is_regular_file(kind) &&
        test_file_kind(p.string()) != TestFileKind::none)
      found.push_back(p);
  }
  std::sort(found.begin(), found.end());
  std::vector<std::string> out;
  for (const fs::path &p : found)
    out.push_back(p.generic_string());
  return out;
}

} // namespace

std::string input_failure(const std::string &why, const std::string &frame) {
  std::vector<std::string> rows;
  for (std::size_t start = 0; start < frame.size();) {
    std::size_t nl = frame.find('\n', start);
    if (nl == std::string::npos)
      nl = frame.size();
    rows.push_back(frame.substr(start, nl - start));
    start = nl + 1;
  }
  while (!rows.empty() && rows.back().empty())
    rows.pop_back();
  std::string out = why;
  if (rows.empty())
    return out;
  out += "\nthe screen:";
  for (const std::string &r : rows)
    out += "\n| " + r;
  return out;
}

DocumentTest::DocumentTest(const HostOptions &o, std::string path)
    : o_(o), path_(std::move(path)),
      timeout_(o.timeout > 0 ? o.timeout : kDefaultTestTimeoutSeconds),
      start_(std::chrono::steady_clock::now()),
      deadline_(start_ + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                             std::chrono::duration<double>(timeout_))) {}

DocumentTest::~DocumentTest() {
  if (!shell_dir_.empty()) {
    std::error_code ec;
    std::filesystem::remove_all(shell_dir_, ec);
  }
}

void DocumentTest::fail(std::string why) { out_.failures.push_back(std::move(why)); }

void DocumentTest::limit_actions(cvc::app &app) const {
  char action_time[32];
  std::snprintf(action_time, sizeof action_time, "%g",
                o_.action_time >= 0 ? o_.action_time : timeout_);
  cvc::state &root = cvc::state::instance(app);
  root("ariadne.limits.action_max_time").value(std::string(action_time));
  if (o_.max_steps >= 0) // else the app's default, 5000
    root("ariadne.limits.action_max_steps").value(std::to_string(o_.max_steps));
}

void DocumentTest::load_warning(const std::string &w) {
  if (is_optional_requirement_warning(w))
    out_.notes.push_back(trim_ari(w));
  else
    fail("load warning: " + trim_ari(w));
}

TestOutcome DocumentTest::finish() {
  out_.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_).count();
  return out_;
}

TestOutcome DocumentTest::run(AppRuntime &rt, const TestHost &host) {
  using clock = std::chrono::steady_clock;
  if (!out_.passed())
    return finish();
  // --mounted (docs/roadmap/ARIADNE_SHELL.md 4.2, 4.5): the document runs as the one application
  // of a shell document made for the run, whose mounts: slot grants it what it would hold alone,
  // and its tests: run in its scope. A document passes alone and mounted when it runs the same.
  const bool mounted = has_flag(o_, "--mounted");
  std::string load_path = path_;
  if (mounted) {
    std::error_code ec;
    const std::filesystem::path doc = std::filesystem::absolute(path_, ec);
    shell_dir_ = std::filesystem::temp_directory_path(ec) /
                 ("ari_test_mounted_" + std::to_string(clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(shell_dir_, ec);
    std::string grants;
    for (const GrantToken &t : grant_tokens())
      if (held_alone(t.name))
        grants += std::string(grants.empty() ? "" : ", ") + t.name;
    const std::filesystem::path shell = shell_dir_ / "shell.ari";
    std::ofstream(shell, std::ios::binary)
        << "meta: { name: ari test --mounted, min_libcvc: \"0.0.0\" }\n"
        << "root:\n  - mounts: ari_test.apps\n    grants: [" << grants << "]\n";
    load_path = shell.string();
    cvc::state::instance(rt.app())(rt.prefix() + ".ari_test.apps.doc.uri")
        .value((ec ? std::filesystem::path(path_) : doc).generic_string());
  }
  set_test_run(rt.app(), true); // §13 the load checks what its tests call; stubs.ari imports
  try {
    for (const std::string &w : host.load(load_path))
      load_warning(w);
  } catch (const std::exception &e) {
    fail("load failed: " + trim_ari(e.what()));
  }
  if (!out_.passed())
    return finish();

  // Mounted, its tests are the mount's, once it has opened.
  std::vector<TestSpec> tests = mounted ? decltype(tests){} : rt.tests();
  // ACV-8: with coverage on, what runs while a test runs (its program, the frames it spans) is
  // credited to that test too, by the file it is written in and the test's name: lcov's TN. A test
  // suite's load names each test's file (§13: the suite's, or its target's); else it is this one.
  coverage_tables *const cov = exec_coverage(rt.app());
  std::string cov_file;
  if (cov) {
    std::error_code ec;
    const std::filesystem::path c = std::filesystem::weakly_canonical(path_, ec);
    cov_file = doc_coverage::normal_file(ec || c.empty() ? path_ : c.string());
  }
  const auto in_test = [&](const TestSpec *t) {
    if (cov)
      cov->dsl.set_context(
          t ? cov->dsl.add_context(
                  t->source.empty() ? cov_file : doc_coverage::normal_file(t->source), t->name)
            : 0);
  };
  // The cases written as input steps (§13), and the one playing now.
  std::map<std::string, InputScript> inputs = mounted ? decltype(inputs){} : rt.test_inputs();
  std::optional<InputPlayer> player;
  if (!inputs.empty())
    rt.runtime().set_widget_ids(true); // a click: by id finds its widget
  const auto screen = [&] { return host.screen ? host.screen() : std::string(); };
  bool opened = !mounted;
  std::size_t next = 0; // the next tests: case to start
  bool running = false; // one is running
  bool ended = false;   // ... and has ended, with `how`
  std::string how;      // "" = it finished normally
  bool by_frames = false;
  for (int frame = 0; !rt.should_close(); ++frame) {
    if (o_.frames > 0 && frame >= o_.frames) {
      by_frames = true;
      break;
    }
    if (clock::now() >= deadline_) {
      char after[64];
      std::snprintf(after, sizeof after, "timed out after %g s", timeout_);
      std::string what = after;
      if (running)
        what += " in test '" + tests[next - 1].name + "'";
      if (player)
        what = input_failure(what + " at " + player->where(), screen());
      else if (tests.empty())
        what += " (a document with no tests: block ends with (quit code), or pass --frames N)";
      fail(what);
      break;
    }
    host.frame();
    bool warned = false; // a program nothing caught, a bad expression: the document stops
    for (const std::string &w : rt.take_warnings()) {
      fail(trim_ari(w));
      warned = true;
    }
    if (warned)
      break;
    if (!opened) { // --mounted: it opens as the slot's first frame reconciles, or is refused
      const std::vector<Runtime::MountState> ms = rt.runtime().mounts();
      const auto m = std::find_if(ms.begin(), ms.end(),
                                  [](const Runtime::MountState &s) { return s.as == "doc"; });
      if (m != ms.end() && m->mounted) {
        opened = true;
        tests = m->tests;
        inputs = m->test_inputs;
        if (!inputs.empty())
          rt.runtime().set_widget_ids(true);
        for (const std::string &w : m->warnings)
          load_warning(w);
        if (!out_.passed())
          break;
      } else if (m != ms.end() && !m->refused.empty()) {
        fail("not mounted: " + trim_ari(m->refused));
        break;
      } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        continue;
      }
    }
    if (player) { // the scripted case looks at the frame just drawn: its next step, or a wait
      const InputPlayer::State st = player->advance();
      if (st != InputPlayer::State::Running) {
        how = st == InputPlayer::State::Failed
                  ? input_failure("failed at " + player->failure(), screen())
                  : std::string();
        ended = true;
        player.reset();
      }
    }
    if (ended) {
      in_test(nullptr);
      if (!how.empty())
        fail("test '" + tests[next - 1].name + "' " + how);
      ++out_.tests;
      running = ended = false;
    }
    if (!running && next < tests.size()) { // after the first frame: init: has run, residents too
      running = true;
      const auto done = [&](const std::string &h) {
        how = h;
        ended = true;
      };
      const TestSpec &t = tests[next++];
      in_test(&t); // its coverage context, a script's steps included
      if (const auto in = inputs.find(t.name); in != inputs.end()) {
        // Its steps start on the next frame: events go in as this host's loop delivers them,
        // waits read the document (or, mounted, the application) on the read lane, and a run:
        // runs as a test's program does, under the run's step cap (a script has no max_steps:).
        InputHost ih;
        ih.deliver = host.deliver;
        ih.locate = host.locate;
        ih.predicate = [&rt, mounted](const std::string &e) {
          return rt.runtime().eval_predicate(e, mounted ? "doc" : "");
        };
        ih.run = [&rt, mounted](const std::string &p, std::function<void(const std::string &)> d) {
          if (mounted)
            rt.runtime().run_program_in_mount("doc", p, std::move(d));
          else
            rt.runtime().run_program(p, std::move(d));
        };
        player.emplace(in->second, std::move(ih));
      } else if (mounted) {
        rt.runtime().run_program_in_mount("doc", t.program, done, t.max_steps);
      } else {
        rt.runtime().run_program(t.program, done, t.max_steps);
      }
    } else if (!running && !tests.empty()) {
      break; // every test has run
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  in_test(nullptr); // a test cut short (a timeout, a warning) ends here
  // As snapshot: what the document asked for comes back first, and its pictures.
  if (by_frames && (o_.net.enabled || rt.runtime().media_stale())) {
    rt.settle(host.settle_step ? host.settle_step : host.frame,
              o_.settle > 0 ? o_.settle : kDefaultSettleSeconds);
    for (const std::string &w : rt.take_warnings())
      fail(trim_ari(w));
  }
  if (rt.should_close()) {
    if (rt.exit_code() != 0)
      fail("(quit " + std::to_string(rt.exit_code()) + ")");
    if (out_.tests < tests.size())
      fail("quit with " + std::to_string(tests.size() - out_.tests) + " of " +
           std::to_string(tests.size()) + " tests not finished");
  }
  return finish();
}

int run_test_documents(const HostOptions &o, const std::string &runtime,
                       const std::function<TestOutcome(const std::string &)> &run_one) {
  std::vector<std::string> args{o.doc};
  args.insert(args.end(), o.doc_args.begin(), o.doc_args.end());
  for (const std::string &d : args)
    if (!d.empty() && d[0] == '-') {
      std::fprintf(stderr, "%s: test: '%s' comes after a document; flags go before them\n",
                   runtime.c_str(), d.c_str());
      return 2;
    }
  // §13 a directory is what it holds that a test run runs.
  std::vector<std::string> docs;
  for (const std::string &a : args) {
    std::error_code ec;
    if (a.empty() || !std::filesystem::is_directory(a, ec)) {
      docs.push_back(a);
      continue;
    }
    const std::vector<std::string> in = tested_files(a);
    if (in.empty()) {
      std::fprintf(stderr, "%s: test: %s holds no test suite and no document with tests:\n",
                   runtime.c_str(), a.c_str());
      return 2;
    }
    docs.insert(docs.end(), in.begin(), in.end());
  }
  const bool tap = has_flag(o, "--tap");
  if (tap)
    std::printf("TAP version 13\n1..%zu\n", docs.size());
  std::size_t failed = 0;
  for (std::size_t i = 0; i < docs.size(); ++i) {
    const TestOutcome r = run_one(docs[i]);
    failed += r.passed() ? 0 : 1;
    char took[64];
    std::snprintf(took, sizeof took, "%.2f s", r.seconds);
    std::string detail = took;
    if (r.tests)
      detail = std::to_string(r.tests) + (r.tests == 1 ? " test, " : " tests, ") + detail;
    if (tap) {
      std::printf("%s %zu - %s # %s\n", r.passed() ? "ok" : "not ok", i + 1, docs[i].c_str(),
                  detail.c_str());
      for (const std::string &f : r.failures)
        print_lines("# ", f);
      for (const std::string &n : r.notes)
        std::printf("# note: %s\n", n.c_str());
    } else {
      std::printf("%s %s (%s)\n", r.passed() ? "ok  " : "FAIL", docs[i].c_str(), detail.c_str());
      for (const std::string &f : r.failures)
        print_lines("     ", f);
      for (const std::string &n : r.notes)
        std::printf("     note: %s\n", n.c_str());
    }
    std::fflush(stdout);
  }
  if (!tap)
    std::printf("%s test: %zu document%s, %zu failed\n", runtime.c_str(), docs.size(),
                docs.size() == 1 ? "" : "s", failed);
  return failed ? 1 : 0;
}

} // namespace ariadne
} // namespace cvc
