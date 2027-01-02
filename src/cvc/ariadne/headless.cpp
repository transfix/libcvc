// `ari run --headless`'s loop: see inc/cvc/ariadne/headless.h.

#include <algorithm>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/headless.h>
#include <cvc/ariadne/host_signals.h>
#include <cvc/ariadne/host_warnings.h>
#include <cvc/state/state_exec/stdio_edge.h>

namespace cvc {
namespace ariadne {

namespace {
constexpr int kSigpipeStatus = 141; // 128 + SIGPIPE's 13, which Windows has no number for
// Frames with nothing left to run before the run ends: a module's own modules open as it is first
// drawn, one level a frame.
constexpr int kQuietFrames = 3;

// Once the loop has ended: what writes beside the programs gives its last, then all that is left
// has `seconds`, whatever came before took. True when it was all written, or its reader had left.
bool write_the_rest(Runtime &doc, cvc::state_exec::stdio_edge *edge,
                    const std::function<void()> &ending, double seconds) {
  using clock = std::chrono::steady_clock;
  doc.end_stdio_waits();
  if (ending)
    ending();
  const auto until = clock::now() + std::chrono::duration_cast<clock::duration>(
                                        std::chrono::duration<double>(std::max(0.0, seconds)));
  const auto left = [&] {
    return std::max(0.0, std::chrono::duration<double>(until - clock::now()).count());
  };
  const bool taken = doc.finish_stdio(left());
  if (!edge)
    return taken;
  edge->set_wake(nullptr);
  return edge->finish(std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::duration<double>(left()))) &&
         taken;
}
} // namespace

std::string unwritten_output(const std::string &runtime, const cvc::state_exec::stdio_edge &edge,
                             bool written) {
  std::string lines;
  const std::string why = edge.write_error(cvc::state_exec::stdio_name::out);
  if (!why.empty())
    lines = runtime + ": stdout: " + why + "\n";
  if (!written || !why.empty())
    lines += runtime + ": " + std::to_string(edge.lost_bytes()) + " bytes of output not written" +
             (why.empty() ? ": nothing read them\n" : "\n");
  return lines;
}

int end_headless(AppRuntime &rt, cvc::state_exec::stdio_edge &edge, const std::string &runtime,
                 const std::function<void()> &ending, int status) {
  const bool written =
      write_the_rest(rt.runtime(), &edge, ending, HeadlessOptions().finish_seconds);
  const bool gone = edge.gone(cvc::state_exec::stdio_name::out); // or a write to it failed
  edge.drop_stuck();
  rt.clear_stdio();
  std::string lines = unwritten_output(runtime, edge, written);
  for (const std::string &w : rt.take_warnings())
    lines += labelled_lines(runtime + ": warning", w);
  if (!lines.empty())
    LiveWarnings(runtime, std::string(), LiveWarnings::Live::always).say(lines);
  return status == 0 && gone ? kSigpipeStatus : status;
}

HeadlessExit run_headless(AppRuntime &rt, const HeadlessOptions &options) {
  using clock = std::chrono::steady_clock;
  HeadlessExit how;
  Runtime &doc = rt.runtime();
  // The edge's threads end the loop's wait: input came, or an output has room again.
  struct waker {
    cvc::state_exec::stdio_edge *edge;
    ~waker() {
      if (edge)
        edge->set_wake(nullptr);
    }
  } waker{options.edge};
  if (options.edge)
    options.edge->set_wake([&doc] { doc.wake(); });

  bool told_gone = false;
  const auto ended = [&] {
    if (!how.signal.empty() || rt.should_close())
      return true;
    if (!told_gone && doc.stdout_gone()) {
      told_gone = true;
      if (!rt.post_signal("SIGPIPE", "os")) {
        how.signal = "SIGPIPE";
        how.status = kSigpipeStatus;
        return true;
      }
    }
    return false;
  };

  const auto period = std::chrono::duration_cast<clock::duration>(
      std::chrono::duration<double>(1.0 / std::max(1, options.fps)));
  auto next = clock::now();
  bool from_os = false;
  for (int quiet = 0; !ended();) {
    // Signals first, so a handler runs in this frame.
    if (options.take_signal)
      for (std::string sig = options.take_signal(); !sig.empty() && how.signal.empty();
           sig = options.take_signal())
        if (!rt.post_signal(sig, "os")) {
          how.signal = sig;
          how.status = 128 + signal_number(sig);
          from_os = true;
        }
    if (ended())
      break;
    rt.drain();
    if (ended())
      break;
    if (options.frame)
      options.frame();
    // The next frame is a period after this one was due; a frame that ran late moves the rest.
    next = std::max(next + period, clock::now());
    // Until then: what is runnable runs, and the rest of the time is slept.
    bool live = true;
    while (!ended()) {
      live = options.stays || rt.live();
      if (!live || clock::now() >= next || !doc.wait_for_work(next))
        break;
      doc.pump_between_frames();
    }
    quiet = live ? 0 : quiet + 1;
    if (quiet >= kQuietFrames)
      break;
    if (!live)
      next = clock::now(); // nothing to pace
  }

  // A signal ends on_tick: with the run: the exit's own frames aren't paced.
  if (!how.signal.empty())
    doc.stop_ticks();
  // The applications in processes of their own run the handlers the signal reached there.
  if (from_os)
    doc.finish_signals(options.finish_seconds);
  how.written = write_the_rest(doc, options.edge, options.ending, options.finish_seconds);
  if (how.signal.empty()) {
    how.status = rt.exit_code();
    if (how.status == 0 && rt.init_failed())
      how.status = 1;
    // The reader may have left, or the disk filled up, with the last of it.
    if (how.status == 0 && !told_gone && doc.stdout_gone()) {
      how.signal = "SIGPIPE";
      how.status = kSigpipeStatus;
    }
  }
  return how;
}

} // namespace ariadne
} // namespace cvc
