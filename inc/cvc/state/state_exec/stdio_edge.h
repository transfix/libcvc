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
 * - **A bounded end.** shutdown() waits for the consumer however long it takes; finish(limit) at
 *   most that long (a document's host: 2 s), then counts what is left as lost. A writer still
 *   blocked in its write is cancelled (Windows) or detached: it writes nothing more, calls
 *   nothing, and holds only its own shared state, so it may outlive the edge and the host.
 * - **Whose text it is** (IO-3a: S3, S10). A host that runs more than one document's programs
 *   lets the outermost one's bytes pass and labels the rest: each message split at its newlines,
 *   each line escaped, capped and labelled (label_stdio_lines), so no program can write a line
 *   that carries another's label or none. `raw` never covers them (write_escaped). stdio_scope
 *   says who sent a message, and stdio_edge_sink applies the rule.
 *
 * WASI and Emscripten builds have no threads here: the reader gives an empty input, and writes go
 * straight to the descriptor (as IO-9a's process.cpp stubs what can't run there).
 */
#ifndef CVC_STATE_EXEC_STDIO_EDGE_H
#define CVC_STATE_EXEC_STDIO_EDGE_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/stdio_binding.h>
#include <cvc/state/state_exec/types.h>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cvc::state_exec {

class scheduler;
class scheduler_base;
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

/// The longest line label_stdio_lines writes, its label and newline aside (S5).
inline constexpr std::size_t kStdioLineBytes = 4096;

/// The lines a host that labels a program's output writes for one message of it (S10): `text`
/// split at each '\n' (a CR before one goes with it), and `line` called with each, which holds
/// no newline. The message's last line comes whether or not it ends in a newline, so nothing a
/// later message brings can join it; an empty text has no line. Each is escaped as a terminal's
/// (escape_controls), with every CR and every character a log reader may take for a line's end
/// or a change of direction (U+2028, U+2029, the bidi controls) escaped too, and is cut at `max`
/// bytes, between characters, the rest following as the next line.
void each_stdio_line(std::string_view text, const std::function<void(std::string_view line)> &line,
                     std::size_t max = kStdioLineBytes);

/// each_stdio_line's lines, each as "[<label>] <line>\n". `label` is stdio_label's.
std::string label_stdio_lines(std::string_view label, std::string_view text,
                              std::size_t max = kStdioLineBytes);

/// A label from text a document may have chosen (a mount's name): escaped as a line is, its ']'
/// too, and cut at `max` bytes with "..." after.
std::string stdio_label(std::string_view text, std::size_t max = 64);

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
  /// The input has ended (EOF, a read error, ^Z on a console, stop_reader) and every message was
  /// taken.
  bool input_ended() const;
  /// Bytes the reader has read ahead (tests).
  std::size_t input_held() const;

  // --- stdout and stderr ---

  /// Bytes `n`'s queue takes now: 0 when it is full or the output gone. stdin: 0.
  std::size_t room(stdio_name n) const;
  /// Queue `bytes` for stdout or stderr. False when that output has gone (dropped and counted).
  bool write(stdio_name n, std::string_view bytes);
  /// write, for text that isn't the outermost document's: toward a terminal it is escaped even
  /// with `raw` (S3).
  bool write_escaped(stdio_name n, std::string_view bytes);
  /// The output's consumer has left (EPIPE or its Windows errors), or a write to it failed.
  bool gone(stdio_name n) const;
  /// Why a write to `n` failed, for one that failed otherwise than by its reader leaving (a full
  /// disk, a descriptor that isn't open); "" for the rest.
  std::string write_error(stdio_name n) const;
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
  /// shutdown() that waits for the consumer at most `limit`, then stops both threads whatever
  /// they are doing. True when all of the output was written, or its consumer had left; else what
  /// was still queued, or in the write that was given up, is counted in lost_bytes (the end of
  /// that write may still arrive). Once: a later finish or shutdown does nothing. set_wake's
  /// callback is never called again once this returns.
  bool finish(std::chrono::milliseconds limit);
  /// Whether finish left the writer in a write it couldn't end, and which hasn't ended since.
  bool writer_detached() const;
  /// Whether finish gave up while a write to `n` waited for a reader that had stopped reading, or
  /// to the other output where the two are one pipe or file (2>&1).
  bool stuck(stdio_name n) const;
  /// After finish: point each stuck() output's descriptor at the null device, for the rest of the
  /// process. Nothing written there later, by the host or a library in it, then waits for good for
  /// that reader. For a host whose descriptors are the process's own. Nothing when none is stuck,
  /// nor to one whose close would itself wait for the write still in it: on Windows one finish
  /// could not cancel, on macOS one to a named pipe or a terminal.
  void drop_stuck();

  struct shared;

private:
  bool queue(stdio_name n, std::string_view bytes, bool escape);
  bool end(std::optional<std::chrono::milliseconds> limit);
  void give_up();
  bool writer_ends(std::chrono::steady_clock::time_point until);

  std::shared_ptr<shared> s_;
};

/// Where a stdio_driver's stdout and stderr go: an edge (stdio_edge_sink), or a host's log. Called
/// on the scheduler's thread.
struct stdio_sink {
  /// The bytes `n` takes now. 0 leaves what is queued on its channel, whose policy then parks its
  /// senders or drops. Unset: any amount.
  std::function<std::size_t(stdio_name)> room;
  /// Whether `n`'s consumer has left: the driver then closes the channel `gone`. Unset: never.
  std::function<bool(stdio_name)> gone;
  /// Take one message (stdio_payload, stdio_scope).
  std::function<void(stdio_name, const value_t &)> write;
};

/// How stdio_edge_sink tells the outermost document's output from the rest.
struct stdio_edge_sink_options {
  /// The outermost document's scope. A message its programs sent (stdio_scope is exactly this)
  /// goes to the edge as it is; any other, and one with no scope, as label_stdio_lines writes it,
  /// escaped toward a pipe or a file too. Unset: every message is the one program's own (cvc
  /// exec).
  std::optional<std::string> own_scope;
  /// The keys are a mounted document's: none of its messages is the outermost document's,
  /// whatever scope one says it is from.
  bool mounted = false;
  /// The label of a message from `scope` ("" for one with none), before stdio_label. Unset: the
  /// scope, or "?" for none.
  std::function<std::string(const std::string &scope)> label;
  /// For a host that goes on without its output's consumer: once one has left, what the programs
  /// write there is taken and dropped, with no error, rather than its channel closed `gone`.
  bool drop_when_gone = false;
};

/// A sink that writes to `edge`, which outlives it.
stdio_sink stdio_edge_sink(stdio_edge &edge, stdio_edge_sink_options options = {});

/// The scheduler-thread half of a host's loop: moves what waits between a pump's keys and a host's
/// ends, on either scheduler. run_with_stdio is a loop around one; a host with a frame loop of
/// its own (Ariadne) calls pass() from it.
class stdio_driver {
public:
  /// `in` is the edge stdin is read from: null for a pump with no stdin (stdio_pump's empty
  /// `in` key). All of them outlive the driver.
  stdio_driver(scheduler_base &sched, stdio_pump &pump, stdio_sink out, stdio_edge *in = nullptr);

  /// Move what can move now, both ways; true when anything did. The reader starts at a program's
  /// first use of stdin, and stops when a program closes it.
  bool pass();
  /// pass()'s part for stdout or stderr alone.
  bool drain(stdio_name n);
  /// Whether stdout or stderr still holds something its sink could take: its consumer hasn't left.
  bool output_waits() const;
  /// Whether stdin has ended: its input was all fed and it is closed, or a program closed it, or
  /// there is none.
  bool stdin_closed() const noexcept { return in_closed_; }
  /// Take back the stdin no program has read: what waits on its channel, then what was held for
  /// it. Nothing once a program closed it. For a host about to release the channel, or to give
  /// stdin another one (put_unread on the next driver over the same edge).
  std::deque<value_t> take_unread();
  /// Feed these before anything the edge reads. Before the first pass().
  void put_unread(std::deque<value_t> messages);

private:
  bool close_gone(stdio_name n, int i);
  bool see_close(); // whether a program closed stdin; the reader stops at the first look

  scheduler_base &sched_;
  stdio_pump &pump_;
  stdio_sink out_;
  stdio_edge *in_;
  std::deque<value_t> held_; // read, not yet fed
  bool in_closed_ = false;
  bool in_refused_ = false; // ... by a program
  bool out_closed_[2] = {false, false};
};

/// Run `sched` as scheduler::run does, with `io` passed between slices, so that what its programs
/// print goes out as they run, however much: until nothing can run, or `max_steps` steps, or
/// `max_seconds` of the run's own time (a time_budget). As in run(), a sleep is the run's time and,
/// at 100 ns a step, its steps, and a run left with no more than waits that have no time limit ends
/// at once: nothing here would end one. While a sink is full it waits here, which is not the
/// programs' time. The steps taken.
std::uint64_t run_bounded_with_stdio(scheduler &sched, stdio_driver &io, std::uint64_t max_steps,
                                     double max_seconds);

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
