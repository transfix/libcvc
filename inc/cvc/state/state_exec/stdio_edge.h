/**
 * @file stdio_edge.h
 * @brief The OS half of a host's stdio edge (IO-2b, docs/roadmap/ARIADNE_STDIO.md 5.4, 6.4, 6.5,
 *        S3, S9): a reader thread on stdin, one writer thread for stdout and stderr, and the loop
 *        that runs a scheduler with them, `cvc exec`'s.
 *
 * stdio_pump (stdio_pump.h) is the half on the scheduler's thread. This half touches no scheduler
 * state: its threads only read and write file descriptors, and wake the scheduler's thread through
 * a callback when there is something for the pump. run_with_stdio() joins the two.
 *
 * - **stdin.** The reader starts only when a program first uses stdin (stdio_pump::stdin_used),
 *   so a script that never reads takes no typeahead from a terminal and no bytes from a pipe a
 *   later command needs. It reads ahead at most `room` bytes (64 KiB), split into messages by a
 *   stdio_splitter, and waits while they are not taken.
 * - **stdout and stderr.** Each has a queue of at most `room` bytes (64 KiB) beyond one message,
 *   so a slow consumer leaves the queue full, the pump stops draining, the channel fills, and the
 *   printing program parks (back-pressure, R3). The writer writes all that is queued in one call,
 *   as soon as it is queued. Toward a terminal it escapes C0 and C1 controls (S3) a chunk at a
 *   time (terminal_escaper), unless `raw` (`--stdio-raw`); toward a pipe or a file the bytes pass
 *   unchanged (R1), binary on Windows (IO-Q4 (a): LF stays LF).
 * - **A consumer that left.** A write that fails (EPIPE, or ERROR_NO_DATA / ERROR_BROKEN_PIPE on
 *   Windows) marks that output gone: its queue is dropped and counted, and the pump closes the
 *   channel `gone`, so the next print raises (IO-Q2 (a)). SIGPIPE is held in the writer thread's
 *   mask and taken back, so a host that doesn't ignore it doesn't die of it. On macOS and NetBSD,
 *   where a pipe write's SIGPIPE can go to another thread, stdout and stderr get F_SETNOSIGPIPE
 *   instead (kept after the edge stops).
 * - **Shutdown** with the reader blocked in a read: a wake pipe ends its poll on POSIX, and
 *   CancelSynchronousIo its ReadFile on Windows; a reader that still doesn't return is detached,
 *   holding only its own shared state.
 *
 * WASI and Emscripten builds have no threads here: the reader gives an empty input, and writes go
 * straight to the descriptor (as IO-9a's process.cpp stubs what can't run there).
 */
#ifndef CVC_STATE_EXEC_STDIO_EDGE_H
#define CVC_STATE_EXEC_STDIO_EDGE_H

#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/stdio_binding.h>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cvc::state_exec {

class scheduler;
class stdio_pump;

/// Splits what a reader reads into stdin messages. It faces untrusted input (S9, fuzz_stdio_edge).
///
/// - Lines (the default): each message ends at a '\n', which it keeps, so the messages rejoin to
///   exactly the input. A line that reaches `max` bytes without one is cut there.
/// - Bytes: what was read, in pieces of at most `max` bytes.
/// - On a console (Windows), a CRLF (or any run of CRs before the LF) becomes LF, and a line
///   that is exactly ^Z (Ctrl-Z) ends the input. On a pipe or a file 0x1A is data (R1).
class stdio_splitter {
public:
  explicit stdio_splitter(bool bytes = false, std::size_t max = kStdioCapacityBytes,
                          bool console = false);

  /// Append the messages `data` completes to `out`. False once a ^Z line has ended the input;
  /// what follows it is ignored.
  bool feed(std::string_view data, std::vector<std::string> &out);

  /// At the input's end: the last line, which has no '\n', if there is one.
  std::optional<std::string> finish();

  bool ended() const noexcept { return ended_; }
  /// The bytes of a line not yet ended (always fewer than the maximum).
  std::size_t held() const noexcept { return partial_.size(); }

private:
  bool bytes_;
  std::size_t max_;
  bool console_;
  bool ended_ = false;
  std::string partial_;
};

/// Escapes text toward a terminal (escape_controls, S3) a chunk at a time. A trailing CR, and an
/// incomplete UTF-8 sequence at a chunk's end, wait for the next chunk, so the output is what
/// escaping all the chunks joined would give: a CR before an LF stays, and a character split
/// across two messages prints whole.
class terminal_escaper {
public:
  std::string feed(std::string_view chunk);
  /// What is still held (a lone CR, a cut sequence), escaped.
  std::string finish();
  bool holding() const noexcept { return !carry_.empty(); }

private:
  std::string carry_;
};

struct stdio_edge_options {
  int in_fd = 0;
  int out_fd = 1;
  int err_fd = 2;
  /// `--stdio-raw`: controls reach a terminal unescaped (S3, IO-Q11).
  bool raw = false;
  /// `--stdin bytes`: chunks of at most `chunk` bytes (application/octet-stream) instead of lines.
  bool stdin_bytes = false;
  /// The longest line, and the largest chunk (6.4: 64 KiB).
  std::size_t chunk = kStdioCapacityBytes;
  /// What the reader holds read ahead, and what each output's queue holds beyond one message.
  std::size_t room = kStdioCapacityBytes;
  /// Tests: whether stdout and stderr are terminals, and stdin a console, instead of asking.
  std::optional<bool> out_terminal, err_terminal, in_console;
};

class stdio_edge {
public:
  explicit stdio_edge(stdio_edge_options options = {});
  /// shutdown().
  ~stdio_edge();
  stdio_edge(const stdio_edge &) = delete;
  stdio_edge &operator=(const stdio_edge &) = delete;

  const stdio_edge_options &options() const noexcept;

  /// Called from the edge's threads when there is something for the pump: input or its end, room
  /// in an output's queue, an output gone. Calls are serialised with set_wake: once it returns,
  /// the old callback is never called again, so clear it (nullptr) before what it touches dies.
  void set_wake(std::function<void()> wake);

  // --- stdin ---

  /// Start the reader. Once; later calls do nothing, as do calls after stop_reader.
  void start_reader();
  bool reader_started() const;
  /// Stop the reader (a program closed stdin): it reads no more, even when it is blocked in a
  /// read, and what it read and wasn't taken is dropped. Once; shutdown() does it too. A reader
  /// that doesn't return within about a second is left to finish on its own (reader_detached).
  /// in_fd stays open (the edge doesn't own it): a pipe's writer gets EPIPE only once the owner
  /// closes it or the process exits.
  void stop_reader();
  /// Whether a stop left the reader running, its wake (the wake pipe, CancelSynchronousIo)
  /// having failed to end its read (tests).
  bool reader_detached() const;
  /// Move the messages read so far to the back of `out`; the reader then reads ahead again.
  /// The number moved.
  std::size_t take_input(std::deque<std::string> &out);
  /// The input has ended (EOF, a read error, ^Z on a console) and every message was taken.
  bool input_ended() const;
  /// Bytes the reader has read ahead (tests).
  std::size_t input_held() const;

  // --- stdout and stderr ---

  /// Bytes `n`'s queue takes now: 0 when it is full or the output gone. stdin: 0.
  std::size_t room(stdio_name n) const;
  /// Queue `bytes` for stdout or stderr. False when that output has gone (dropped and counted).
  bool write(stdio_name n, std::string_view bytes);
  /// The output's consumer has left (EPIPE or its Windows errors).
  bool gone(stdio_name n) const;
  /// Bytes queued for `n` and not yet written.
  std::size_t queued(stdio_name n) const;
  /// Wait until both queues are written or gone, however long that takes (IO-Q5 (a)).
  void flush();
  /// Whether `n` goes to a terminal (escaped unless raw).
  bool terminal(stdio_name n) const;
  /// Bytes dropped: what was queued, or written, after an output had gone.
  std::uint64_t lost_bytes() const;

  /// Flush, then stop both threads (the reader even when it is blocked in a read). Once.
  void shutdown();

  struct shared;

private:
  std::shared_ptr<shared> s_;
};

/// What run_with_stdio did (tests and a host's diagnostics).
struct stdio_run_stats {
  /// Process steps taken.
  std::uint64_t steps = 0;
  /// Times nothing moved and the loop waited in the scheduler.
  std::uint64_t idle_waits = 0;
  /// Waits that ran their whole 50 ms bound with no wake, after which the pump found work
  /// waiting: input read, or room in an output's queue, that nothing told the loop of. The edge
  /// wakes the loop for each line read and each write done, so these stay near zero however slow
  /// the consumer or producer is.
  std::uint64_t stalls = 0;
};

/// Run `sched` until nothing is left to run, with `pump`'s keys on `edge`, then drain stdout and
/// stderr into it and wait until they are written (no time bound, IO-Q5 (a)). The processes'
/// binding is the caller's to set (pump.binding(), on the execute_options it starts them with).
///
/// The loop pumps after every bounded slice: the reader starts once a program uses stdin, its
/// messages are fed while stdin has room, and stdout and stderr are drained while the writer's
/// queue has room; an output that went gone closes its channel `gone`, and the input's end
/// closes stdin `done`. When neither the slice nor the pump moved anything, it waits in the
/// scheduler until a post (the edge's wake posts one, as other threads' commands do), the next
/// sleeper's deadline, or 50 ms. A program that closes stdin stops the reader. The process steps
/// taken; `stats`, when given, gets what the loop did.
///
/// `may_end`, when given, is asked each time the loop would wait with no deadline to wait for:
/// the pump's pass and the slice moved nothing, no wake is posted, and no sleeper or timed wait
/// is left (next_deadline()). So only processes waiting with no time limit are left, on messages
/// or locks, and only the edge or another thread's post can wake one. True ends the run there,
/// with those processes still waiting: stdout and stderr are drained and written as at any end.
/// A host passes it to end a run once nothing can wake what is left (cvc exec's rule:
/// stdio_pump::waits_on_edge says which waits the edge still ends). Empty, nothing changes: the
/// run lasts until every process has ended, and `stats` count as without it.
std::uint64_t run_with_stdio(scheduler &sched, stdio_pump &pump, stdio_edge &edge,
                             stdio_run_stats *stats = nullptr,
                             const std::function<bool()> &may_end = nullptr);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_STDIO_EDGE_H
