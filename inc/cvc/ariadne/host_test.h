// `ari test` and `arigl test` (docs/ARIADNE.md §13): one document's test run, from its load to its
// end (DocumentTest), and the run over each document on the command line, reported a line each or
// as TAP (run_test_documents). The host makes the app and its runtime as its own run would, ari's
// laid out by FTXUI each frame and arigl's drawn offscreen with its scene, and hands DocumentTest
// its load and one frame. What a test is, when a document fails and what the report says are the
// same for every host.
#pragma once

#include <chrono>
#include <cstddef>
#include <cvc/ariadne/input_script.h> // a tests: case's scripted input
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

class AppRuntime;
struct HostOptions;

// --timeout when the command line does not say.
inline constexpr double kDefaultTestTimeoutSeconds = 30.0;

// How one document's test run went.
struct TestOutcome {
  std::vector<std::string> failures; // each: what failed, and in which program
  // What the report says beside them, and that fails nothing: each optional requires: entry the
  // host lacks (is_optional_requirement_warning), which the document said it copes without.
  std::vector<std::string> notes;
  std::size_t tests = 0; // tests: cases that ran to an end
  double seconds = 0;
  bool passed() const { return failures.empty(); }
};

// What a host gives DocumentTest::run.
struct TestHost {
  // Load the document at the path: the runtime's own load, then whatever the host's run does
  // after one. Returns the load's warnings; throws when the load fails.
  std::function<std::vector<std::string>(const std::string &)> load;
  // One frame: the drain, and what runs the widgets' bound expressions (a layout, or a draw).
  std::function<void()> frame;
  // One step of the wait, after --frames N, for the document's requests and pictures
  // (AppRuntime::settle). Empty: `frame`.
  std::function<void()> settle_step;
  // Scripted input (docs/ARIADNE.md §13, input_script.h), for a tests: case written as a list of
  // steps: how an event reaches the document as the host's own loop delivers it, where a widget
  // or a text is in the frame drawn last, and that frame as text for a failed step's report.
  // Without `deliver` this host takes no input, and such a case fails.
  std::function<void(const TermEvent &)> deliver;
  std::function<bool(const InputTarget &, int &x, int &y)> locate;
  std::function<std::string()> screen;
};

// A failed step's report: `why`, then the frame drawn last, a row a line after "| " (rows a
// frame leaves blank at its end are left out).
std::string input_failure(const std::string &why, const std::string &frame);

// One document under test. Make it before the app, so --timeout counts from before the host
// builds its runtime and loads the document.
class DocumentTest {
public:
  DocumentTest(const HostOptions &o, std::string path);
  ~DocumentTest(); // --mounted: the shell made for the run goes
  DocumentTest(const DocumentTest &) = delete;
  DocumentTest &operator=(const DocumentTest &) = delete;

  const std::string &path() const { return path_; }
  double timeout() const { return timeout_; }
  // A failure before the run: the host's setup (--image, the network flags, a relay).
  void fail(std::string why);
  // On the host's fresh app: a test checks what a document does, not how fast. A program's time
  // backstop (ariadne.limits.action_max_time, 0.1 s in a running app) becomes --action-time, else
  // the run's timeout, so a Debug build or a slow CI runner does not kill one that is merely slow.
  // The step cap (ariadne.limits.action_max_steps, 5000) still stops a runaway; --max-steps N
  // sets it for the run, and a tests: case's own max_steps: for that case.
  void limit_actions(cvc::app &app) const;
  // Load the document (with --mounted, as the one application of a shell document made for the
  // run), then run frames until it quits, its tests: have all ended, --frames N frames have run,
  // or the timeout. Its tests start after the first frame, one at a time, in document order. The
  // outcome includes any failure fail() recorded, in which case nothing loads.
  TestOutcome run(AppRuntime &rt, const TestHost &host);
  // The outcome so far: for a host that stops before run(), after fail() said why.
  TestOutcome finish();

private:
  // A warning the document's load (or, --mounted, its mount) gave: a note when it says only that
  // an optional requires: entry is absent, else a failure.
  void load_warning(const std::string &w);

  const HostOptions &o_;
  std::string path_;
  double timeout_;
  std::chrono::steady_clock::time_point start_, deadline_;
  std::filesystem::path shell_dir_; // --mounted: the shell document's directory
  TestOutcome out_;
};

// `<runtime> test`: `run_one` for each document on the command line (o.doc, then o.doc_args), in
// turn, a line each (or TAP, with --tap), then a summary. Returns 0 when every document passed, 1
// when any failed, and 2 when a flag comes after a document.
int run_test_documents(const HostOptions &o, const std::string &runtime,
                       const std::function<TestOutcome(const std::string &)> &run_one);

} // namespace ariadne
} // namespace cvc
