/**
 * @file document_stdio.h
 * @brief A document's stdin, stdout and stderr, as its host gives them (IO-3,
 *        docs/roadmap/ARIADNE_STDIO.md 5.4; docs/ARIADNE.md 9.9).
 *
 * A host that gives its document stdio makes a DocumentStdio before the load and hands it to
 * AppRuntime::set_stdio (or Runtime::set_stdio). Every program of the document, its init: and its
 * mounted modules' then has its three names bound to channels of its own scope
 * (`<scope>.channels.stdout`), which the Runtime empties into the host's sink at each drain. A
 * host that gives none keeps today's path: print writes to stdout.
 *
 * Three kinds of host:
 *
 * - **edge_stdio**: the OS's descriptors (`ari run --headless`, arigl's window). The outermost
 *   document's own bytes go out unchanged; a mounted module's go labelled and escaped.
 * - **line_stdio**: lines, for a host whose output isn't the document's: a full-screen UI's log,
 *   a relay's. Each line is split off, escaped and capped before the host sees it, so no text can
 *   write a line without the host's label (S10).
 * - **console_stdio**: as print writes with no stdio at all.
 */
#ifndef CVC_ARIADNE_DOCUMENT_STDIO_H
#define CVC_ARIADNE_DOCUMENT_STDIO_H

#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/stdio_edge.h>
#include <functional>
#include <string>
#include <string_view>

namespace cvc {
namespace ariadne {

/// What a host does with a document's stdin, stdout and stderr.
struct DocumentStdio {
  /// Where one scope's stdout and stderr go. `mount` is `scope` under the document's prefix
  /// ("apps.notes") for a mounted module, "" for the document itself. Called on the host thread as
  /// the scope's init: runs, and as the first of its programs starts.
  std::function<cvc::state_exec::stdio_sink(const std::string &scope, const std::string &mount)>
      sink;
  /// Where a mounted module's stdout and stderr go while they are its own (`stdio: own`, which is
  /// the default; mount_stdio.h), called as `sink` is. Unset: where `sink` puts them.
  std::function<cvc::state_exec::stdio_sink(const std::string &scope, const std::string &mount)>
      log;
  /// The edge the outermost document's stdin is read from, which outlives the Runtime's use of
  /// it (Runtime::clear_stdio). Null: stdin is at its end, so read-line gives nil at once. A
  /// mounted module's is too, unless the document passes it its own (mount_stdio.h).
  cvc::state_exec::stdio_edge *in = nullptr;
  /// The sink is the process's own stdout and stderr (console_stdio): what else writes there
  /// (Runtime::stdio_writer) keeps doing it itself.
  bool own_streams = false;
  /// Whether the host was asked to stop: a stdio_writer that waits for room gives up then.
  std::function<bool()> interrupted;

  explicit operator bool() const noexcept { return static_cast<bool>(sink); }
};

/// The OS's descriptors, through `edge`. `read_stdin` false leaves fd 0 alone. What a module writes
/// to streams of its own is a log beside the document's output: both go to fd 2, a line at a time,
/// labelled and escaped, and fd 1 has what the document itself puts there. `drop_when_gone` is for
/// a host that goes on once the reader of stdout or stderr has left (a window): what the programs
/// write there is dropped from then on, where print would raise.
DocumentStdio edge_stdio(cvc::state_exec::stdio_edge &edge, bool read_stdin = true,
                         bool drop_when_gone = false);

/// Each line a program writes: `mount` the module that wrote it, as DocumentStdio::sink's (already
/// fit for a label; "" for the document), `line` as each_stdio_line gives it: no newline, escaped,
/// at most kStdioLineBytes long.
using StdioLineFn = std::function<void(cvc::state_exec::stdio_name name, const std::string &mount,
                                       std::string_view line)>;
/// Lines to `line`, on the host thread. A message is at least one line of its own unless it is
/// empty, whatever it ends in.
DocumentStdio line_stdio(StdioLineFn line);

/// The host process's own stdout and stderr, as print and eprint write there with no stdio bound:
/// escaped on a terminal, through the C++ streams.
DocumentStdio console_stdio();

/// A document's stdout and stderr in a server's log (arisrv --doc), where other lines stand beside
/// them and what a program prints may be a client's text. Each line comes as
/// "<label>: stdout: <line>", or "<label>: stdout [<mount>]: <line>", split, escaped and cut as
/// line_stdio's are, so no text starts a line of its own there. A step takes so many lines and no
/// more: a program that floods neither fills the disk at the relay's rate nor waits, as a room's
/// rules may not stall on their own log; the rest are dropped, counted and said.
class StdioLog {
public:
  struct Options {
    std::string label; ///< "[arisrv] server document"
    /// The log: `line` has its label and no newline. On the host thread.
    std::function<void(cvc::state_exec::stdio_name name, const std::string &line)> write;
    std::size_t step_lines = 100;
    std::size_t step_bytes = 64 * 1024;
  };
  explicit StdioLog(Options options);

  /// For set_stdio, before the load. The log outlives the document's use of it.
  DocumentStdio stdio();
  /// The next step begins: it may write as much again.
  void step() noexcept;
  /// Lines written, and lines dropped, since the start.
  std::uint64_t lines() const noexcept { return lines_; }
  std::uint64_t dropped() const noexcept { return dropped_; }

private:
  void line(cvc::state_exec::stdio_name name, const std::string &mount, std::string_view text);
  Options o_;
  std::size_t step_lines_ = 0, step_bytes_ = 0;
  std::uint64_t lines_ = 0, dropped_ = 0;
  std::uint64_t say_at_ = 1; ///< the count of dropped lines that is said next
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_DOCUMENT_STDIO_H
