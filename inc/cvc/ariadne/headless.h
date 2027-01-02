/**
 * @file headless.h
 * @brief `ari run --headless`: a document run as a program, with no UI (IO-3,
 *        docs/roadmap/ARIADNE_STDIO.md 5.4; docs/ARIADNE.md 9.9).
 *
 * The document runs as it does under `ari run`, a frame at a time at the frame rate, but nothing
 * is drawn: its stdin, stdout and stderr are the process's. Between frames the loop sleeps until
 * there is work, so an idle document uses no CPU, and a busy one is not held to the frame rate.
 */
#ifndef CVC_ARIADNE_HEADLESS_H
#define CVC_ARIADNE_HEADLESS_H

#include <functional>
#include <string>

namespace cvc {
namespace state_exec {
class stdio_edge;
} // namespace state_exec

namespace ariadne {

class AppRuntime;

struct HeadlessOptions {
  /// Frames a second (--fps): the rate on_tick: runs at.
  int fps = 20;
  /// The edge the document's stdio is on (edge_stdio); it wakes the loop. Outlives the run.
  cvc::state_exec::stdio_edge *edge = nullptr;
  /// Lay a frame out, after each drain: a mounted module opens, and its programs start, as it is
  /// walked.
  std::function<void()> frame;
  /// The next signal the OS sent ("SIGINT"), "" for none: host_signals::take_trapped.
  std::function<std::string()> take_signal;
  /// Never end for want of work: something outside the document may change it (a relay it joined).
  bool stays = false;
  /// Once the loop has ended, before what is left is written: what writes beside the document's
  /// programs gives the last of its own (a scripting engine's half line).
  std::function<void()> ending;
  /// How long the exit may take to write what is left (IO-Q5); before that, as long again for the
  /// handlers a signal reached in applications of their own processes.
  double finish_seconds = 2.0;
};

struct HeadlessExit {
  /// The process's exit status: 128 + n for a signal the document didn't handle; 141 when
  /// stdout's reader left (128 + SIGPIPE, on Windows too) or a write to it failed; else the
  /// document's (quit code), and without one 1 when its init: failed. A write that failed only as
  /// the exit wrote the last of the output makes 141 of a 0, and leaves another code as it is.
  int status = 0;
  /// The signal that ended the run, "" for none ("SIGPIPE" with the 141 above).
  std::string signal;
  /// Whether all of the output was written, or its reader had left.
  bool written = true;
};

/// Run a loaded document until one of these, then write what is left of its output:
///
/// - it calls (quit), or its window would close;
/// - a signal comes that no on_signal: program takes;
/// - stdout's reader leaves, unless an on_signal: program takes the "SIGPIPE" that says so;
/// - nothing is left that could run: no program that can go on (Runtime::programs_live), no
///   on_tick:, no call in flight. A document that only reads stdin ends when its reading program
///   does, at the input's end or before it.
///
/// A program that failed doesn't change the status: its warning says so.
HeadlessExit run_headless(AppRuntime &rt, const HeadlessOptions &options);

/// What the host says on stderr when not all of stdout was written, a line each, "" when it was or
/// its reader had left: why a write failed, and how many bytes were lost. `runtime` is the host's
/// name ("ari"), `written` HeadlessExit's.
std::string unwritten_output(const std::string &runtime, const cvc::state_exec::stdio_edge &edge,
                             bool written);

/// The end of a program that ran no loop (a Python program with no document), by the rules of
/// run_headless's: `ending`, then 2 s for what is left. Says what was lost, and the warnings
/// nobody took, and takes the stdio back. The exit status: `status`, or 141 for a 0 whose output's
/// reader had left or could not be written.
int end_headless(AppRuntime &rt, cvc::state_exec::stdio_edge &edge, const std::string &runtime,
                 const std::function<void()> &ending, int status);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_HEADLESS_H
