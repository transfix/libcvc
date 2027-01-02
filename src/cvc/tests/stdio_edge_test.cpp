// IO-2b (docs/roadmap/ARIADNE_STDIO.md 5.4, 6.4, 6.5, S3, S9; stdio_edge.h): the OS half of a
// host's stdio edge over plain pipes, with the terminal checks injected. The stdin splitter, the
// terminal escaper, the reader and writer threads, a consumer that left, shutdown with the reader
// blocked, and run_with_stdio, cvc exec's loop, on the sync scheduler. IO-3a: labelled output, the
// outermost document's told from the rest, an end that doesn't wait for the consumer for ever,
// and a real console on Windows.

#include "cpu_time.h"
#include "os_pipe.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stdio_edge.h>
#include <cvc/state/state_exec/stdio_pump.h>
#include <deque>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#if defined(_WIN32)
#include "own_console.h"

#include <fcntl.h>
#include <io.h>
#else
#include <csignal>
#include <fcntl.h> // F_SETNOSIGPIPE (macOS, NetBSD)
#include <poll.h>
#include <pthread.h>
#include <sys/stat.h> // mkfifo
#include <unistd.h>
#endif

namespace {

using namespace cvc::state_exec;
using namespace cvc_test; // os_pipe.h
using namespace std::chrono_literals;

// The sanitizer jobs set CVC_LOCKS_SANITIZER=1; their builds run several times slower.
bool under_sanitizer() {
  const char *v = std::getenv("CVC_LOCKS_SANITIZER");
  return v && *v && std::string(v) != "0";
}

// Write `s` in `chunk`-byte pieces with `pause` after each: a slow producer.
bool put_slowly(int fd, const std::string &s, std::size_t chunk, std::chrono::milliseconds pause) {
  for (std::size_t at = 0; at < s.size(); at += chunk) {
    if (!put(fd, s.substr(at, chunk)))
      return false;
    std::this_thread::sleep_for(pause);
  }
  return true;
}

std::vector<std::string> read_all_input(stdio_edge &edge) {
  std::vector<std::string> got;
  EXPECT_TRUE(eventually([&] {
    std::deque<std::string> d;
    edge.take_input(d);
    got.insert(got.end(), d.begin(), d.end());
    return edge.input_ended();
  }));
  return got;
}

std::string joined(const std::vector<std::string> &v) {
  std::string s;
  for (const std::string &m : v)
    s += m;
  return s;
}

// --- the splitter ---

TEST(StdioSplitter, KeepsEachLinesNewline) {
  stdio_splitter split;
  std::vector<std::string> out;
  EXPECT_TRUE(split.feed("one\ntw", out));
  EXPECT_TRUE(split.feed("o\n\nthree", out));
  EXPECT_EQ(out, (std::vector<std::string>{"one\n", "two\n", "\n"}));
  EXPECT_EQ(split.finish(), std::optional<std::string>("three"));
  EXPECT_EQ(split.finish(), std::nullopt);
}

TEST(StdioSplitter, ALongLineIsCutAt64KiB) {
  stdio_splitter split;
  std::vector<std::string> out;
  const std::string line(200000, 'x');
  EXPECT_TRUE(split.feed(line, out));
  EXPECT_TRUE(split.feed("\n", out));
  ASSERT_EQ(out.size(), 4u);
  EXPECT_EQ(out[0].size(), 65536u);
  EXPECT_EQ(out[1].size(), 65536u);
  EXPECT_EQ(out[2].size(), 65536u);
  EXPECT_EQ(out[3], std::string(200000 - 3 * 65536, 'x') + "\n");
}

TEST(StdioSplitter, BytesModeGivesChunksOfAtMostItsMaximum) {
  stdio_splitter split(true, 10);
  std::vector<std::string> out;
  EXPECT_TRUE(split.feed("0123456789abcde\nf", out));
  EXPECT_EQ(out, (std::vector<std::string>{"0123456789", "abcde\nf"}));
  EXPECT_EQ(split.finish(), std::nullopt) << "bytes mode holds nothing back";
}

TEST(StdioSplitter, AConsoleTurnsCrLfIntoLfAndEndsAtCtrlZ) {
  stdio_splitter split(false, 65536, true);
  std::vector<std::string> out;
  EXPECT_TRUE(split.feed("one\r\ntwo\r\r\n", out)); // no CRLF is left in a console line
  EXPECT_FALSE(split.feed("\x1a\r\nnever\r\n", out));
  EXPECT_TRUE(split.ended());
  EXPECT_EQ(out, (std::vector<std::string>{"one\n", "two\n"}));
  EXPECT_EQ(split.finish(), std::nullopt);
}

TEST(StdioSplitter, ACtrlZByteOnAPipeIsData) {
  stdio_splitter split;
  std::vector<std::string> out;
  EXPECT_TRUE(split.feed("\x1a\nA\r\n", out));
  EXPECT_EQ(out, (std::vector<std::string>{"\x1a\n", "A\r\n"})) << "R1: bytes pass unchanged";
}

// --- the escaper ---

TEST(TerminalEscaper, EscapesControlsButNewlinesTabsAndACrBeforeAnLf) {
  terminal_escaper esc;
  EXPECT_EQ(esc.feed("\x1b[31mred\x07\tok\r\n"), "\\x1b[31mred\\x07\tok\r\n");
  EXPECT_EQ(esc.finish(), "");
}

TEST(TerminalEscaper, KeepsACrBeforeAnLfInTheNextMessage) {
  terminal_escaper esc;
  std::string out = esc.feed("line\r");
  EXPECT_TRUE(esc.holding());
  out += esc.feed("\nlone\r");
  out += esc.feed("x");
  out += esc.finish();
  EXPECT_EQ(out, "line\r\nlone\\x0dx");
}

TEST(TerminalEscaper, KeepsAUtf8SequenceSplitAcrossMessagesWhole) {
  terminal_escaper esc;
  std::string out = esc.feed("price \xe2\x82");
  out += esc.feed("\xac and \xf0\x9f");
  out += esc.feed("\x98\x80!");
  out += esc.finish();
  EXPECT_EQ(out, "price \xe2\x82\xac and \xf0\x9f\x98\x80!");
}

TEST(TerminalEscaper, ASequenceCutAtTheEndIsEscapedAtFinish) {
  terminal_escaper esc;
  std::string out = esc.feed("cut \xe2\x82");
  out += esc.finish();
  EXPECT_EQ(out, "cut \\xe2\\x82");
}

// --- the reader ---

// --- labelled output (S5, S10) ---

TEST(StdioLabels, ANewlineInAMessageCantForgeALabel) {
  EXPECT_EQ(label_stdio_lines("kid", "x\n[arisrv] proc:1 start /bin/sh (0 args)\n"),
            "[kid] x\n[kid] [arisrv] proc:1 start /bin/sh (0 args)\n");
  // The last line is whole without its newline: the next message starts a line of its own.
  EXPECT_EQ(label_stdio_lines("kid", "no newline"), "[kid] no newline\n");
  EXPECT_EQ(label_stdio_lines("kid", "\n\n"), "[kid] \n[kid] \n");
  EXPECT_EQ(label_stdio_lines("kid", ""), "");
}

TEST(StdioLabels, WhatALogReaderMayTakeForALinesEndIsEscaped) {
  // A CR alone would write over the label; one before the LF is the line's end.
  EXPECT_EQ(label_stdio_lines("k", "a\r\nb\rc\r\r\n"), "[k] a\n[k] b\\x0dc\\x0d\n");
  EXPECT_EQ(label_stdio_lines("k", "a\xe2\x80\xa8"
                                   "b\xe2\x80\xa9"
                                   "c\xc2\x85"
                                   "d\v\f"),
            "[k] a\\xe2\\x80\\xa8"
            "b\\xe2\\x80\\xa9"
            "c\\xc2\\x85"
            "d\\x0b\\x0c\n");
  // The bidi controls, which turn the label's text around.
  EXPECT_EQ(label_stdio_lines("k", "\xe2\x80\xae"
                                   "x\xe2\x81\xa6"),
            "[k] \\xe2\\x80\\xae"
            "x\\xe2\\x81\\xa6\n");
  EXPECT_EQ(label_stdio_lines("k", "\x1b]2;t\x07 caf\xc3\xa9\t\xff\n"),
            "[k] \\x1b]2;t\\x07 caf\xc3\xa9\t\\xff\n");
}

TEST(StdioLabels, ALongLineIsCutBetweenCharactersAndLosesNothing) {
  std::string text, back;
  for (int i = 0; i < 6000; ++i)
    text += i % 7 == 0 ? "\x1b" : i % 3 == 0 ? "\xe2\x82\xac" : "x";
  std::size_t lines = 0;
  each_stdio_line(text, [&](std::string_view line) {
    EXPECT_LE(line.size(), kStdioLineBytes);
    EXPECT_EQ(line.find('\n'), std::string_view::npos);
    back += line;
    ++lines;
  });
  EXPECT_GE(lines, 3u);
  EXPECT_EQ(back, escape_controls(text));
}

TEST(StdioLabels, ALabelCantCloseItself) {
  EXPECT_EQ(stdio_label("panel"), "panel");
  EXPECT_EQ(stdio_label("a] [arisrv\n"), "a\\x5d [arisrv\\x0a");
  EXPECT_EQ(stdio_label(std::string(80, 'n'), 10), std::string(10, 'n') + "...");
}

// --- the edge's threads ---

TEST(StdioEdge, ReadsLinesKeepingTheirNewlines) {
  os_pipe in, out;
  ASSERT_TRUE(put(in.w, "a\nb\n"));
  in.close_w();
  stdio_edge edge(pipes(in.r, out.w, out.w));
  edge.start_reader();
  EXPECT_EQ(read_all_input(edge), (std::vector<std::string>{"a\n", "b\n"}));
}

TEST(StdioEdge, ALastLineWithoutANewlineArrivesThenDone) {
  os_pipe in, out;
  ASSERT_TRUE(put(in.w, "a\nb"));
  in.close_w();
  stdio_edge edge(pipes(in.r, out.w, out.w));
  edge.start_reader();
  EXPECT_EQ(read_all_input(edge), (std::vector<std::string>{"a\n", "b"}));
  EXPECT_TRUE(edge.input_ended());
}

TEST(StdioEdge, BytesModeGivesChunksOfAtMost64KiB) {
  os_pipe in, out;
  std::string data;
  for (int i = 0; i < 200000; ++i)
    data += static_cast<char>(i * 7);
  pipe_feeder writer(in, data);
  stdio_edge_options o = pipes(in.r, out.w, out.w);
  o.stdin_bytes = true;
  stdio_edge edge(o);
  edge.start_reader();
  const std::vector<std::string> got = read_all_input(edge);
  for (const std::string &c : got)
    EXPECT_LE(c.size(), 65536u);
  EXPECT_EQ(joined(got), data);
}

TEST(StdioEdge, TheReaderWaitsWhileStdinIsFull) {
  os_pipe in, out;
  std::string data;
  for (int i = 0; i < 30000; ++i)
    data += "line " + std::to_string(i) + "\n"; // about 300 KiB
  pipe_feeder writer(in, data);
  stdio_edge edge(pipes(in.r, out.w, out.w));
  edge.start_reader();
  EXPECT_TRUE(eventually([&] { return edge.input_held() >= 60000; }));
  std::this_thread::sleep_for(50ms); // what it would read more, given the chance
  EXPECT_LE(edge.input_held(), 65536u) << "it reads ahead at most stdin's 64 KiB";
  EXPECT_FALSE(writer.wrote) << "so the writer still waits on the pipe";
  EXPECT_EQ(joined(read_all_input(edge)), data);
}

TEST(StdioEdge, ShutdownWithTheReaderBlockedOnStdinReturns) {
  os_pipe in, out;
  auto edge = std::make_unique<stdio_edge>(pipes(in.r, out.w, out.w));
  edge->start_reader();
  std::this_thread::sleep_for(20ms); // in its read
  const auto t0 = std::chrono::steady_clock::now();
  edge->shutdown();
  const auto took = std::chrono::steady_clock::now() - t0;
  // The wake pipe (POSIX) or CancelSynchronousIo (Windows) ended the read: the reader was joined,
  // not left behind after the second shutdown gives it.
  EXPECT_FALSE(edge->reader_detached()) << "the reader's read was never woken";
  EXPECT_LT(took, 900ms);
  // A reader left in its read would hold the pipe: on Windows closing its read end then waits
  // for that read. Its writer's end goes first, so the read ends and the test fails, not hangs.
  in.close_w();
  edge.reset();
}

TEST(StdioEdge, StopReaderEndsABlockedReadAndReadsNoMore) {
  os_pipe in, out;
  stdio_edge edge(pipes(in.r, out.w, out.w));
  edge.start_reader();
  std::this_thread::sleep_for(20ms); // in its read
  edge.stop_reader();
  const bool detached = edge.reader_detached();
  EXPECT_FALSE(detached);
  if (detached)
    in.close_w(); // its read ends, rather than the pipe's close waiting for it
  ASSERT_TRUE(put(in.w, "after the stop\n"));
  std::this_thread::sleep_for(20ms);
  EXPECT_EQ(edge.input_held(), 0u) << "a stopped reader reads nothing more";
  in.close_w();
  EXPECT_EQ(slurp(in.r), "after the stop\n");
}

// --- the writer ---

TEST(StdioEdge, WritesBytesUnchangedToAPipe) {
  os_pipe in, out;
  const std::string bytes = std::string("nul\0 lone\r crlf\r\n bad\xff\xfe \x1b[0m end\n", 33);
  {
    stdio_edge edge(pipes(in.r, out.w, out.w));
    EXPECT_TRUE(edge.write(stdio_name::out, bytes));
    edge.flush();
  }
  out.close_w();
  EXPECT_EQ(slurp(out.r), bytes);
}

TEST(StdioEdge, EscapesControlsTowardATerminal) {
  os_pipe in, out;
  {
    stdio_edge_options o = pipes(in.r, out.w, out.w);
    o.out_terminal = true;
    stdio_edge edge(o);
    EXPECT_TRUE(edge.terminal(stdio_name::out));
    edge.write(stdio_name::out, "\x1b]2;title\x07red\r\n");
    edge.write(stdio_name::out, "split \xe2\x82");
    edge.write(stdio_name::out, "\xac\n");
  }
  out.close_w();
  EXPECT_EQ(slurp(out.r), "\\x1b]2;title\\x07red\r\nsplit \xe2\x82\xac\n");
}

TEST(StdioEdge, RawWritesControlsToATerminal) {
  os_pipe in, out;
  {
    stdio_edge_options o = pipes(in.r, out.w, out.w);
    o.out_terminal = true;
    o.raw = true;
    stdio_edge edge(o);
    edge.write(stdio_name::out, "\x1b[1mbold\n");
  }
  out.close_w();
  EXPECT_EQ(slurp(out.r), "\x1b[1mbold\n");
}

TEST(StdioEdge, RawNeverCoversAnotherDocumentsText) {
  os_pipe in, out;
  {
    stdio_edge_options o = pipes(in.r, out.w, out.w);
    o.out_terminal = true;
    o.raw = true;
    stdio_edge edge(o);
    edge.write(stdio_name::out, "\x1b[1mown\n");
    edge.write_escaped(stdio_name::out, "\x1b[2mkid\n");
    edge.write(stdio_name::out, "\x1b[3mown\n");
  }
  out.close_w();
  EXPECT_EQ(slurp(out.r), "\x1b[1mown\n\\x1b[2mkid\n\x1b[3mown\n");
}

TEST(StdioEdge, ASlowConsumerFillsTheQueueThenDrains) {
  os_pipe in, out;
  std::string data;
  for (int i = 0; i < 20000; ++i)
    data += "output line " + std::to_string(i) + "\n";
  stdio_edge edge(pipes(in.r, out.w, out.w));
  std::size_t at = 0;
  // Nobody reads: the pipe fills, then the writer's queue, and room() reaches 0.
  EXPECT_TRUE(eventually([&] {
    while (at < data.size() && edge.room(stdio_name::out) > 0) {
      const std::size_t n = std::min<std::size_t>(4096, data.size() - at);
      edge.write(stdio_name::out, std::string_view(data).substr(at, n));
      at += n;
    }
    return edge.room(stdio_name::out) == 0;
  }));
  EXPECT_LT(at, data.size()) << "back-pressure: the edge stopped taking";
  std::string got;
  std::thread reader([&] { got = slurp(out.r); });
  while (at < data.size()) {
    if (!eventually([&] { return edge.room(stdio_name::out) > 0; })) {
      ADD_FAILURE() << "the queue never drained";
      break;
    }
    const std::size_t n = std::min<std::size_t>(edge.room(stdio_name::out), data.size() - at);
    edge.write(stdio_name::out, std::string_view(data).substr(at, n));
    at += n;
  }
  edge.shutdown();
  out.close_w();
  reader.join();
  EXPECT_EQ(got, data);
}

// Reads a pipe nobody else reads once `after` has passed, so a finish that ignored its limit
// ends late rather than never.
struct late_reader {
  std::atomic<bool> cancelled{false};
  std::atomic<bool> read{false};
  std::thread t;
  late_reader(int fd, std::chrono::milliseconds after)
      : t([this, fd, after] {
          if (!eventually([&] { return cancelled.load(); }, after)) {
            read = true;
            slurp(fd);
          }
        }) {}
  ~late_reader() {
    cancelled = true;
    if (t.joinable())
      t.join();
  }
};

// Whether `fd`, a pipe's read end, holds anything.
bool readable(int fd) {
#if defined(_WIN32)
  DWORD held = 0;
  return PeekNamedPipe(reinterpret_cast<HANDLE>(_get_osfhandle(fd)), nullptr, 0, nullptr, &held,
                       nullptr) &&
         held > 0;
#else
  pollfd p{fd, POLLIN, 0};
  return ::poll(&p, 1, 0) == 1;
#endif
}

TEST(StdioEdge, FinishGivesUpAtItsLimitAndCountsWhatIsLeft) {
  os_pipe in, out;
  const std::string first(1 << 20, 'a'), second = "SECOND\n";
  std::atomic<bool> owner_gone{false}, called_late{false};
  std::string got;
  {
    late_reader late(out.r, 20s);
    auto edge = std::make_unique<stdio_edge>(pipes(in.r, out.w, out.w));
    edge->set_wake([&] {
      if (owner_gone)
        called_late = true; // the host's state has gone: this would be a use after free
    });
    edge->start_reader();
    ASSERT_TRUE(edge->write(stdio_name::out, first));         // more than the pipe holds: it blocks
    ASSERT_TRUE(eventually([&] { return readable(out.r); })); // the writer is in its write
    ASSERT_TRUE(edge->write(stdio_name::out, second));
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_FALSE(edge->finish(100ms));
    const auto took = std::chrono::steady_clock::now() - t0;
    EXPECT_GE(took, 100ms);
    EXPECT_LT(took, 15s);
    EXPECT_GE(edge->lost_bytes(), second.size());
    const bool detached = edge->writer_detached();
    owner_gone = true;
    edge.reset(); // the writer, if it is still in its write, outlives the edge
    late.cancelled = true;
    if (took >= 15s) { // failed above: the late reader is reading, to the pipe's end
      out.close_w();
      late.t.join();
      return;
    }
    late.t.join();
    // Unblock it. Its one write may end; nothing it had queued follows.
    if (detached) {
      std::vector<char> buf(65536);
      while (got.size() < first.size()) {
#if defined(_WIN32)
        const int n = _read(out.r, buf.data(), static_cast<unsigned>(buf.size()));
#else
        const auto n = ::read(out.r, buf.data(), buf.size());
#endif
        ASSERT_GT(n, 0);
        got.append(buf.data(), static_cast<std::size_t>(n));
      }
    }
    out.close_w();
    got += slurp(out.r);
  }
  EXPECT_LE(got.size(), first.size());
  EXPECT_EQ(got.find('S'), std::string::npos) << "written after the edge gave up";
  EXPECT_FALSE(called_late);
}

// What finish gave up on, a later write by the host or a library in it would wait for as long:
// drop_stuck() puts the null device there, and at the other output where the two are one pipe.
TEST(StdioEdge, AStuckOutputIsDroppedForTheRestOfTheProcess) {
  for (const bool one_pipe : {false, true}) {
    os_pipe in, out, err;
#if defined(_WIN32)
    int second = _dup(one_pipe ? out.w : err.w);
#else
    int second = ::dup(one_pipe ? out.w : err.w);
#endif
    late_reader late(out.r, 20s); // a write that still waits there fails this, not the whole run
    stdio_edge edge(pipes(in.r, out.w, second));
    ASSERT_TRUE(edge.write(stdio_name::out, std::string(1 << 20, 'a')));
    ASSERT_TRUE(eventually([&] { return readable(out.r); })); // the writer is in its write
    EXPECT_FALSE(edge.stuck(stdio_name::out));
    EXPECT_FALSE(edge.finish(100ms));
    EXPECT_TRUE(edge.stuck(stdio_name::out));
    EXPECT_EQ(edge.stuck(stdio_name::err), one_pipe);
    edge.drop_stuck();
#if defined(_WIN32)
    const bool dropped = !edge.writer_detached();
#else
    const bool dropped = true;
#endif
    if (dropped) {
      const auto t0 = std::chrono::steady_clock::now();
      EXPECT_TRUE(put(out.w, std::string(1 << 20, 'b')));
      EXPECT_TRUE(put(second, one_pipe ? std::string(1 << 20, 'c') : "still read\n"));
      EXPECT_LT(std::chrono::steady_clock::now() - t0, 15s);
    }
    late.cancelled = true;
    os_pipe::close_fd(second);
    out.close_w(); // the pipe's end, should it be reading
    late.t.join();
    err.close_w();
    EXPECT_EQ(slurp(err.r), one_pipe || !dropped ? "" : "still read\n");
  }
}

#if !defined(_WIN32)
// A named pipe, as a terminal: where its close would wait for the write still in it (macOS), it is
// left as it is, and the exit goes on.
TEST(StdioEdge, AStuckNamedPipeDoesNotHoldTheExit) {
  const std::string path =
      testing::TempDir() + "stdio_edge_fifo_" + std::to_string(static_cast<long>(::getpid()));
  ::unlink(path.c_str());
  ASSERT_EQ(::mkfifo(path.c_str(), 0600), 0);
  int r = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  int w = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
  ::unlink(path.c_str());
  ASSERT_GE(r, 0);
  ASSERT_GE(w, 0);
  ASSERT_EQ(::fcntl(r, F_SETFL, 0), 0); // its reads wait again
  {
    os_pipe in, err;
    late_reader late(r, 20s); // an exit that waits for a reader fails this, not the whole run
    stdio_edge edge(pipes(in.r, w, err.w));
    ASSERT_TRUE(edge.write(stdio_name::out, std::string(1 << 20, 'a')));
    ASSERT_TRUE(eventually([&] { return readable(r); })); // the writer is in its write
    EXPECT_FALSE(edge.finish(100ms));
    EXPECT_TRUE(edge.stuck(stdio_name::out));
    const auto from = std::chrono::steady_clock::now();
    edge.drop_stuck();
    EXPECT_LT(std::chrono::steady_clock::now() - from, 10s);
#if !defined(__APPLE__)
    EXPECT_TRUE(put(w, std::string(1 << 20, 'b'))) << "it goes to the null device";
#endif
  }
  os_pipe::close_fd(r); // ends the write the edge left behind
  os_pipe::close_fd(w);
}
#endif

// A write that fails with its reader still there says why (a full disk, a descriptor not open for
// it); a reader that left is the ordinary end of a pipeline, and says nothing.
TEST(StdioEdge, AWriteThatFailedSaysWhy) {
  os_pipe in, out, err;
  err.close_r();
  stdio_edge edge(pipes(in.r, out.r, err.w)); // the read end: no write to it succeeds
  edge.write(stdio_name::out, "lost\n");
  edge.write(stdio_name::err, "nobody\n");
  EXPECT_TRUE(edge.finish(60s));
  EXPECT_TRUE(edge.gone(stdio_name::out));
  EXPECT_NE(edge.write_error(stdio_name::out), "");
  EXPECT_TRUE(edge.gone(stdio_name::err));
  EXPECT_EQ(edge.write_error(stdio_name::err), "");
  EXPECT_EQ(edge.lost_bytes(), 12u);
}

TEST(StdioEdge, FinishReturnsAsSoonAsAllIsWritten) {
  os_pipe in, out;
  stdio_edge edge(pipes(in.r, out.w, out.w));
  edge.write(stdio_name::out, "all of it\n");
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_TRUE(edge.finish(60s));
  EXPECT_LT(std::chrono::steady_clock::now() - t0, 30s);
  EXPECT_EQ(edge.lost_bytes(), 0u);
  EXPECT_FALSE(edge.writer_detached());
  EXPECT_FALSE(edge.write(stdio_name::out, "too late\n"));
  out.close_w();
  EXPECT_EQ(slurp(out.r), "all of it\n");
}

TEST(StdioEdge, FinishWaitsForNoConsumerThatHasLeft) {
  os_pipe in, out;
  out.close_r();
  stdio_edge edge(pipes(in.r, out.w, out.w));
  edge.write(stdio_name::out, "nobody\n");
  EXPECT_TRUE(edge.finish(60s)) << "a consumer that left isn't waited for";
  EXPECT_GE(edge.lost_bytes(), 7u);
}

#if defined(_WIN32)
// A console's own two ends, as fds.
struct console_ends {
  HANDLE in = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  HANDLE out = CreateFileA("CONOUT$", GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  int in_fd = _open_osfhandle(reinterpret_cast<intptr_t>(in), _O_RDONLY);
  int out_fd = _open_osfhandle(reinterpret_cast<intptr_t>(out), 0);
  ~console_ends() {
    _close(in_fd);
    _close(out_fd);
  }
  // Type `text` (UTF-16), as key events.
  void type(const std::wstring &text) const {
    std::vector<INPUT_RECORD> keys;
    for (const wchar_t c : text)
      for (const BOOL down : {TRUE, FALSE}) {
        INPUT_RECORD r{};
        r.EventType = KEY_EVENT;
        r.Event.KeyEvent.bKeyDown = down;
        r.Event.KeyEvent.wRepeatCount = 1;
        r.Event.KeyEvent.uChar.UnicodeChar = c;
        if (c == L'\r')
          r.Event.KeyEvent.wVirtualKeyCode = VK_RETURN;
        keys.push_back(r);
      }
    DWORD wrote = 0;
    EXPECT_TRUE(WriteConsoleInputW(in, keys.data(), static_cast<DWORD>(keys.size()), &wrote));
  }
  // The first `n` cells of the screen's row `y`.
  std::wstring row(SHORT y, DWORD n) const {
    std::wstring s(n, L'\0');
    DWORD got = 0;
    ReadConsoleOutputCharacterW(out, s.data(), n, COORD{0, y}, &got);
    s.resize(got);
    return s;
  }
};

TEST(StdioConsole, TextReachesAConsoleAsUnicodeWhateverItsCodePage) {
  RUN_IN_OWN_CONSOLE();
  SetConsoleOutputCP(437);
  console_ends con;
  CONSOLE_SCREEN_BUFFER_INFO at{};
  ASSERT_TRUE(GetConsoleScreenBufferInfo(con.out, &at));
  {
    stdio_edge_options o;
    o.in_fd = con.in_fd;
    o.out_fd = o.err_fd = con.out_fd;
    stdio_edge edge(o);
    EXPECT_TRUE(edge.terminal(stdio_name::out));
    edge.write(stdio_name::out, "caf\xc3\xa9 \xd0"); // a character cut across two messages
    edge.flush();
    edge.write(stdio_name::out, "\x96\x1b[2J.\n");
  }
  EXPECT_EQ(con.row(at.dwCursorPosition.Y, 14), L"caf\u00e9 \u0416\\x1b[2J.");
}

TEST(StdioConsole, ATypedLineArrivesInUtf8AndCtrlZEndsTheInput) {
  RUN_IN_OWN_CONSOLE();
  SetConsoleCP(437);
  console_ends con;
  stdio_edge_options o;
  o.in_fd = con.in_fd;
  o.out_fd = o.err_fd = con.out_fd;
  stdio_edge edge(o);
  edge.start_reader();
  con.type(L"\u0416 caf\u00e9\r");
  con.type(L"\x1a\r");
  EXPECT_EQ(read_all_input(edge), (std::vector<std::string>{"\xd0\x96 caf\xc3\xa9\n"}));
}

TEST(StdioConsole, ACtrlCTheHostTakesDoesNotEndTheInput) {
  RUN_IN_OWN_CONSOLE();
  static std::atomic<int> taken{0};
  SetConsoleCtrlHandler(nullptr, FALSE); // a parent may have had Ctrl-C ignored
  SetConsoleCtrlHandler(
      [](DWORD) -> BOOL {
        ++taken;
        return TRUE;
      },
      TRUE);
  console_ends con;
  stdio_edge_options o;
  o.in_fd = con.in_fd;
  o.out_fd = o.err_fd = con.out_fd;
  stdio_edge edge(o);
  edge.start_reader();
  std::this_thread::sleep_for(50ms); // into its read
  ASSERT_TRUE(GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0));
  ASSERT_TRUE(eventually([&] { return taken.load() > 0; }));
  std::this_thread::sleep_for(50ms);
  EXPECT_FALSE(edge.input_ended());
  con.type(L"after\r\x1a\r");
  EXPECT_EQ(read_all_input(edge), (std::vector<std::string>{"after\n"}));
}
#endif

TEST(StdioEdge, AReaderThatLeftMakesStdoutGoneWithoutSigpipe) {
  os_pipe in, out;
  out.close_r();
  stdio_edge edge(pipes(in.r, out.w, out.w));
  edge.write(stdio_name::out, "nobody reads this\n");
  ASSERT_TRUE(eventually([&] { return edge.gone(stdio_name::out); }));
  EXPECT_EQ(edge.room(stdio_name::out), 0u);
  EXPECT_FALSE(edge.write(stdio_name::out, "dropped\n"));
  EXPECT_GE(edge.lost_bytes(), 8u);
  // Still alive: the SIGPIPE was held in the writer's mask and taken back.
}

TEST(StdioEdge, StdoutAndStderrRaiseNoSigpipeWhereTheMaskCantHoldIt) {
#if defined(F_GETNOSIGPIPE)
  // macOS, NetBSD: a pipe write's SIGPIPE can go to another thread than the writer, past its
  // mask, so the edge turns SIGPIPE off on both outputs instead.
  os_pipe in, out, err;
  stdio_edge edge(pipes(in.r, out.w, err.w));
  EXPECT_EQ(::fcntl(out.w, F_GETNOSIGPIPE), 1);
  EXPECT_EQ(::fcntl(err.w, F_GETNOSIGPIPE), 1);
#else
  GTEST_SKIP() << "no F_GETNOSIGPIPE: the writer's mask holds SIGPIPE here";
#endif
}

TEST(StdioEdge, StderrIsItsOwnQueue) {
  os_pipe in, out, err;
  {
    stdio_edge edge(pipes(in.r, out.w, err.w));
    edge.write(stdio_name::out, "to out\n");
    edge.write(stdio_name::err, "to err\n");
  }
  out.close_w();
  err.close_w();
  EXPECT_EQ(slurp(out.r), "to out\n");
  EXPECT_EQ(slurp(err.r), "to err\n");
}

// --- run_with_stdio: cvc exec's loop on the sync scheduler ---

class RunWithStdio : public ::testing::Test {
protected:
  cvc::app app;
  scheduler sched;
  memory_tracker tracker;
  intrinsics_context ictx;
  environment_ptr env;
  os_pipe in, out, err;
  // A slow consumer of stdout and a slow producer of stdin: 0 is as fast as the pipe goes.
  std::chrono::milliseconds out_pause{0}, in_pause{0};
  std::size_t in_chunk = 4096;
  stdio_run_stats stats;
  bool fed_all = false; // the feeder wrote all of its input before the pipe's reader left
  // How long stdin stays open and empty before the feeder writes the input and its end; a run
  // that ends first gets neither.
  std::chrono::milliseconds in_delay{0};
  // run_with_stdio's may_end: cvc exec's rule (end once no process left waits on the edge,
  // stdio_pump::waits_on_edge), or `may_end` when it is set. may_end_asked counts the asks.
  bool end_when_stuck = false;
  std::function<bool()> may_end;
  int may_end_asked = 0;
  // A run that should end and doesn't: after this long (0: never) the processes still waiting
  // are killed, so the test fails, and says so (watchdog_fired), instead of hanging.
  std::chrono::milliseconds watchdog{0};
  bool watchdog_fired = false;

  void SetUp() override {
    sched.set_watch_root(&cvc::state::instance(app));
    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app);
    ictx.tracker = &tracker;
    ictx.proc = make_process();
    ictx.spawn_context = make_spawn_context();
    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
  }

  struct result {
    int pid = 0;
    std::string out, err;
    std::optional<process_info> info;
    std::optional<value_t> value;
  };

  // Run `script` with the edge on this fixture's pipes; `input` is written to stdin (then its
  // end) by a thread unless `keep_stdin_open`, and stdout and stderr are read by threads.
  result run(const std::string &script, const std::string &input,
             stdio_edge_options o = stdio_edge_options(), bool read_out = true) {
    o.in_fd = in.r;
    o.out_fd = out.w;
    o.err_fd = err.w;
    if (!o.out_terminal)
      o.out_terminal = false;
    if (!o.err_terminal)
      o.err_terminal = false;
    o.in_console = false;
    result r;
    std::mutex m;
    std::condition_variable cv;
    bool run_over = false;
    std::thread feeder([&] {
      if (in_delay.count() > 0) {
        std::unique_lock<std::mutex> lk(m);
        if (cv.wait_for(lk, in_delay, [&] { return run_over; })) {
          in.close_w();
          return;
        }
      }
      fed_all =
          in_pause.count() > 0 ? put_slowly(in.w, input, in_chunk, in_pause) : put(in.w, input);
      in.close_w();
    });
    std::thread dog;
    if (watchdog.count() > 0)
      dog = std::thread([&] {
        std::unique_lock<std::mutex> lk(m);
        if (cv.wait_for(lk, watchdog, [&] { return run_over; }))
          return;
        watchdog_fired = true;
        control_cmd c;
        c.what = control_cmd::kind::query;
        c.query = [](scheduler_base &s) {
          for (const process_info &p : s.list_processes())
            if (p.status == process_status::waiting)
              s.kill(p.pid);
        };
        sched.post_control(0, std::move(c));
      });
    std::thread out_reader, err_reader;
    if (read_out)
      out_reader = std::thread([&] {
        r.out = out_pause.count() > 0 ? slurp_slowly(out.r, 65536, out_pause) : slurp(out.r);
      });
    err_reader = std::thread([&] { r.err = slurp(err.r); });
    {
      stdio_edge edge(o);
      stdio_pump pump(sched, {"stdin", "stdout", "stderr"});
      execute_options opts;
      opts.env = env;
      opts.stdio = pump.binding();
      const int pid = sched.execute(script, opts);
      std::function<bool()> end_rule;
      if (end_when_stuck)
        end_rule = [&] {
          ++may_end_asked;
          for (const process_info &p : sched.list_processes())
            if (pump.waits_on_edge(p))
              return false;
          return true;
        };
      else if (may_end)
        end_rule = [&] {
          ++may_end_asked;
          return may_end();
        };
      run_with_stdio(sched, pump, edge, &stats, end_rule);
      {
        std::lock_guard<std::mutex> lk(m);
        run_over = true;
      }
      cv.notify_all();
      r.pid = pid;
      r.info = sched.get_process_info(pid);
      r.value = sched.get_result(pid);
    }
    if (dog.joinable())
      dog.join();
    out.close_w();
    err.close_w();
    in.close_r(); // input the run never read: its writer ends
    if (out_reader.joinable())
      out_reader.join();
    err_reader.join();
    feeder.join();
    return r;
  }
};

TEST_F(RunWithStdio, CatPassesLinesThroughWithBackPressure) {
  // read-line gives each line without its '\n' (ARIADNE_STDIO.md 5.2), so the echo puts it back.
  std::string input;
  for (int i = 0; i < 20000; ++i)
    input += "a line of input number " + std::to_string(i) + "\n"; // about 600 KiB
  const result r = run(R"S((begin
    (set l (read-line))
    (while l (begin (msg-send "stdout" (str-concat l "\n")) (set l (read-line))))
    "done"))S",
                       input);
  ASSERT_TRUE(r.value) << (r.info && r.info->exit_error ? *r.info->exit_error : "");
  EXPECT_EQ(to_string(*r.value), "\"done\"") << "the input's end ends read-line";
  EXPECT_EQ(r.out, input);
}

TEST_F(RunWithStdio, PrintAndEprintGoToTheirOwnPipes) {
  const result r = run(R"S((begin (print "to out") (eprint "to err") (print 42) 0))S", "");
  EXPECT_EQ(r.out, "\"to out\"\n42\n") << "print shows a string as to_string does, quoted";
  EXPECT_EQ(r.err, "\"to err\"\n");
}

TEST_F(RunWithStdio, TheReaderStartsOnlyWhenStdinIsFirstUsed) {
  ASSERT_TRUE(put(in.w, "keep me\n"));
  in.close_w();
  stdio_edge_options o;
  o.in_fd = in.r;
  o.out_fd = out.w;
  o.err_fd = err.w;
  o.out_terminal = o.err_terminal = false;
  std::string got;
  std::thread reader([&] { got = slurp(out.r); });
  {
    stdio_edge edge(o);
    stdio_pump pump(sched, {"stdin", "stdout", "stderr"});
    execute_options opts;
    opts.env = env;
    opts.stdio = pump.binding();
    sched.execute(std::string(R"S((print "never reads"))S"), opts);
    run_with_stdio(sched, pump, edge);
    EXPECT_FALSE(edge.reader_started());
  }
  out.close_w();
  reader.join();
  EXPECT_EQ(got, "\"never reads\"\n");
  EXPECT_EQ(slurp(in.r), "keep me\n") << "a script that never reads consumes no input";
}

TEST_F(RunWithStdio, ABufferAtATimeToASlowConsumerNeverStalls) {
  // About 13 buffers of stdout to a consumer that takes 64 KiB every 10 ms: the script parks on
  // the full channel each time, and the writer's room wakes the loop. Without that wake each
  // buffer would wait out the loop's 50 ms bound (a stall), with the same output.
  out_pause = 10ms;
  const result r = run(R"S((begin
    (set line "x")
    (set k 0)
    (while (< k 12) (begin (set line (str-concat line line)) (set k (+ k 1))))
    (set line (str-concat line "\n"))
    (set i 0)
    (while (< i 200) (begin (msg-send "stdout" line) (set i (+ i 1))))
    "done"))S",
                       "");
  ASSERT_TRUE(r.value) << (r.info && r.info->exit_error ? *r.info->exit_error : "");
  EXPECT_EQ(r.out.size(), 200u * 4097u);
  EXPECT_GT(stats.idle_waits, 0u) << "the consumer is slow enough that the loop waits";
  EXPECT_LE(stats.stalls, 1u) << "of " << stats.idle_waits << " waits";
}

TEST_F(RunWithStdio, ALineAtATimeFromASlowProducerNeverStalls) {
  // Input that comes 4 KiB every 10 ms: read-line parks for each piece, and the reader's line
  // wakes the loop. Without that wake each piece would wait out the 50 ms bound.
  std::string input;
  for (int i = 0; i < 2000; ++i)
    input += "a line of input number " + std::to_string(i) + "\n"; // about 56 KiB
  in_pause = 10ms;
  const result r = run(R"S((begin
    (set l (read-line))
    (while l (begin (msg-send "stdout" (str-concat l "\n")) (set l (read-line))))
    "done"))S",
                       input);
  ASSERT_TRUE(r.value) << (r.info && r.info->exit_error ? *r.info->exit_error : "");
  EXPECT_EQ(r.out, input);
  EXPECT_GT(stats.idle_waits, 0u) << "the producer is slow enough that the loop waits";
  EXPECT_LE(stats.stalls, 1u) << "of " << stats.idle_waits << " waits";
}

TEST_F(RunWithStdio, AWakeLeftQueuedDoesNotStopALaterRun) {
  // The writer's wakes during the exit drain post queries no pass of the loop takes; one applied
  // in a later run of the scheduler must not stop that run.
  out_pause = 5ms;
  const result r = run(R"S((begin
    (set line "y")
    (set k 0)
    (while (< k 12) (begin (set line (str-concat line line)) (set k (+ k 1))))
    (set line (str-concat line "\n"))
    (set i 0)
    (while (< i 100) (begin (msg-send "stdout" line) (set i (+ i 1))))
    0))S",
                       "");
  ASSERT_TRUE(r.value);
  execute_options opts;
  opts.env = env;
  const int pid =
      sched.execute(std::string("(begin (set n 0) (while (< n 200) (set n (+ n 1))) n)"), opts);
  sched.run(std::nullopt, 5.0);
  const std::optional<value_t> v = sched.get_result(pid);
  ASSERT_TRUE(v) << "the later run stopped before its process ended";
  EXPECT_EQ(to_string(*v), "200");
}

TEST_F(RunWithStdio, AProgramThatClosesStdinStopsTheReader) {
  // A program that reads a line and closes stdin: the edge reads no more (the pipe's writer is
  // left waiting, then gets EPIPE when the run ends), and the loop doesn't spin on input it
  // throws away.
  std::string input;
  for (int i = 0; i < 40000; ++i)
    input += "more input that nobody will read " + std::to_string(i) + "\n"; // about 1.5 MiB
  const result r = run(R"S((begin (set l (read-line)) (msg-close "stdin") (sleep 0.3) l))S", input);
  ASSERT_TRUE(r.value) << (r.info && r.info->exit_error ? *r.info->exit_error : "");
  EXPECT_EQ(to_string(*r.value), "\"more input that nobody will read 0\"") << "without its '\\n'";
  EXPECT_FALSE(fed_all) << "the edge read the whole input after the program closed stdin";
}

TEST_F(RunWithStdio, ManyPrintsReachASlowConsumerWhole) {
  // More than a few buffers of stdout: the script parks on the full channel, and the writer's
  // room wakes the loop.
  out_pause = 2ms;
  const result r = run(R"S((begin
    (set i 0)
    (while (< i 50000) (begin (print i) (set i (+ i 1))))
    "done"))S",
                       "");
  ASSERT_TRUE(r.value);
  std::string expect;
  for (int i = 0; i < 50000; ++i)
    expect += std::to_string(i) + "\n";
  EXPECT_EQ(r.out, expect);
}

TEST_F(RunWithStdio, AGoneStdoutRaisesInPrintAndTheRunEnds) {
  out.close_r();
  const result r = run(R"S((begin (set i 0) (while #t (begin (print i) (set i (+ i 1))))))S", "",
                       stdio_edge_options(), /*read_out=*/false);
  ASSERT_TRUE(r.info);
  EXPECT_EQ(r.info->status, process_status::failed);
  ASSERT_TRUE(r.info->exit_error);
  EXPECT_NE(r.info->exit_error->find("gone"), std::string::npos) << *r.info->exit_error;
}

TEST_F(RunWithStdio, AScriptThatCatchesTheGoneErrorEndsWithItsValue) {
  out.close_r();
  const result r = run(R"S((try (begin (set i 0) (while #t (begin (print i) (set i (+ i 1)))))
    (catch (RuntimeError e) "caught")))S",
                       "", stdio_edge_options(), /*read_out=*/false);
  ASSERT_TRUE(r.value);
  EXPECT_EQ(to_string(*r.value), "\"caught\"");
}

TEST_F(RunWithStdio, StdinBytesGivesBytesChunks) {
  std::string input;
  for (int i = 0; i < 150000; ++i)
    input += static_cast<char>(i % 251); // NULs, CRs, LFs and bytes no UTF-8 allows
  stdio_edge_options o;
  o.stdin_bytes = true;
  const result r = run(R"S((begin
    (set c (read-line))
    (set ty (type-of c))
    (while c (begin (msg-send "stdout" c) (set c (read-line))))
    ty))S",
                       input, o);
  ASSERT_TRUE(r.value) << (r.info && r.info->exit_error ? *r.info->exit_error : "");
  EXPECT_NE(to_string(*r.value).find("bytes"), std::string::npos) << to_string(*r.value);
  EXPECT_EQ(r.out, input) << "bytes in, the same bytes out (R1)";
}

// --- whose text it is: stdio_driver and stdio_edge_sink, on both schedulers (S3, S10) ---

template <class S> class StdioDriver : public ::testing::Test {
protected:
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  S sched;
  memory_tracker tracker;
  os_pipe in, out;

  // A document's programs at `root`: a context of its own, as a host gives each scope.
  struct scope {
    intrinsics_context ictx;
    environment_ptr env;
    std::unique_ptr<stdio_pump> pump;
  };
  std::unique_ptr<scope> at(const std::string &root) {
    auto s = std::make_unique<scope>();
    s->ictx.sched = &sched;
    s->ictx.tracker = &tracker;
    s->ictx.proc = make_process();
    apply_chroot(s->ictx, tree, root);
    s->ictx.spawn_context = make_spawn_context();
    s->env = builtins::make_default_environment();
    register_intrinsics(s->env, &s->ictx);
    s->pump = std::make_unique<stdio_pump>(
        sched, stdio_pump::keys_t{root + ".#in", root + ".#out", root + ".#err"});
    return s;
  }

  void SetUp() override { sched.set_watch_root(&tree); }

  void run(scope &s, const std::string &script) {
    execute_options opts;
    opts.env = s.env;
    opts.root_path = s.ictx.root_path;
    opts.stdio = s.pump->binding();
    last = sched.execute(script, opts);
    turn();
    EXPECT_EQ(sched.get_exit_error(last).value_or(""), "");
  }
  int last = -1; // run()'s process
  void turn() {
    if constexpr (std::is_same_v<S, scheduler>)
      sched.run(1000000, 5.0);
    else
      sched.sync_run(1000000, 5.0);
  }
  bool ended() {
    const std::optional<process_info> i = sched.get_process_info(last);
    return !i || is_finished(i->status);
  }

  stdio_edge_options raw_terminal() const {
    stdio_edge_options o = pipes(in.r, out.w, out.w);
    o.out_terminal = true;
    o.raw = true;
    return o;
  }
};
using DriverSchedulers = ::testing::Types<scheduler, async_scheduler>;
TYPED_TEST_SUITE(StdioDriver, DriverSchedulers);

TYPED_TEST(StdioDriver, OnlyTheOutermostDocumentsTextReachesATerminalRaw) {
  const auto doc = this->at("doc"), kid = this->at("doc.apps.kid");
  {
    stdio_edge edge(this->raw_terminal());
    stdio_edge_sink_options o;
    o.own_scope = "doc";
    o.label = [](const std::string &s) { return s.substr(s.rfind('.') + 1); };
    stdio_driver own(this->sched, *doc->pump, stdio_edge_sink(edge, o));
    stdio_driver mounted(this->sched, *kid->pump, stdio_edge_sink(edge, o));
    this->run(*doc, R"S((msg-send "stdout" "\x1b[1mdoc\n"))S");
    EXPECT_TRUE(own.pass());
    // Its own words can't pass for the document's: not a scope it puts in its data, nor a line
    // that starts as another's.
    this->run(*kid, R"S((begin
      (msg-send "stdout" "\x1b]52;c;eA==\x07\ndoc: forged\n")
      (msg-send "stdout" (dict "scope" "doc" "payload" "p"))))S");
    EXPECT_TRUE(mounted.pass());
    EXPECT_FALSE(mounted.output_waits());
  }
  this->out.close_w();
  const std::string got = slurp(this->out.r);
  const std::string own_line = "\x1b[1mdoc\n";
  ASSERT_EQ(got.substr(0, own_line.size()), own_line) << got;
  const std::string rest = got.substr(own_line.size());
  EXPECT_EQ(rest.find('\x1b'), std::string::npos) << rest;
  EXPECT_EQ(rest.find("[kid] \\x1b]52;c;eA==\\x07\n[kid] doc: forged\n[kid] "), 0u) << rest;
}

TYPED_TEST(StdioDriver, AMessageWithNoScopeIsNotTheOutermostDocuments) {
  const auto doc = this->at("doc");
  this->run(*doc, R"S((msg-send "stdout" "own\n"))S"); // declares the channel
  this->sched.deliver_to_receivers(
      doc->pump->key(stdio_name::out),
      stdin_envelope(doc->pump->key(stdio_name::out), value_t(std::string("\x1b[1mposted\n"))));
  {
    stdio_edge edge(this->raw_terminal());
    stdio_edge_sink_options o;
    o.own_scope = "doc";
    stdio_driver own(this->sched, *doc->pump, stdio_edge_sink(edge, o));
    while (own.pass()) {
    }
  }
  this->out.close_w();
  EXPECT_EQ(slurp(this->out.r), "own\n[?] \\x1b[1mposted\n");
}

// A value a host posts to a mount's stdout for it (a work function's result) may hold any fields:
// the outermost document's scope among them makes it no less the mount's.
TYPED_TEST(StdioDriver, AMountsKeysNeverCarryTheOutermostDocumentsText) {
  const auto kid = this->at("doc.apps.kid");
  this->run(*kid, R"S((print 1))S"); // declares the channel
  this->sched.deliver_to_receivers(kid->pump->key(stdio_name::out),
                                   make_dict({{"scope", value_t(std::string("doc"))},
                                              {"payload", value_t(std::string("\x1b[1mx\n"))}}));
  {
    stdio_edge edge(this->raw_terminal());
    stdio_edge_sink_options o;
    o.own_scope = "doc";
    o.mounted = true;
    o.label = [](const std::string &) { return std::string("kid"); };
    stdio_driver mounted(this->sched, *kid->pump, stdio_edge_sink(edge, o));
    while (mounted.pass()) {
    }
  }
  this->out.close_w();
  EXPECT_EQ(slurp(this->out.r), "[kid] 1\n[kid] \\x1b[1mx\n");
}

TYPED_TEST(StdioDriver, AHostThatRunsOneProgramLabelsNothing) {
  const auto doc = this->at("doc");
  this->run(*doc, "(begin (print 1) (eprint 2))");
  os_pipe err;
  {
    stdio_edge edge(pipes(this->in.r, this->out.w, err.w));
    stdio_driver own(this->sched, *doc->pump, stdio_edge_sink(edge));
    while (own.pass()) {
    }
  }
  this->out.close_w();
  err.close_w();
  EXPECT_EQ(slurp(this->out.r), "1\n");
  EXPECT_EQ(slurp(err.r), "2\n");
}

// A sink with no room leaves the channel full, so the program parks: nothing is lost, and one
// whose consumer has left ends it.
TYPED_TEST(StdioDriver, ASinkWithNoRoomParksTheProgramAndAGoneOneEndsIt) {
  const auto doc = this->at("doc");
  std::string got;
  std::size_t room = 0;
  bool left = false;
  stdio_sink sink;
  sink.room = [&](stdio_name) { return room; };
  sink.gone = [&](stdio_name) { return left; };
  sink.write = [&](stdio_name, const value_t &m) { got += stdio_payload(m); };
  stdio_driver own(this->sched, *doc->pump, sink);
  execute_options opts;
  opts.env = doc->env;
  opts.root_path = "doc";
  opts.stdio = doc->pump->binding();
  const int pid = this->sched.execute(
      std::string(R"S((begin (set i 0) (while #t (begin (print i) (set i (+ i 1))))))S"), opts);
  const auto turn = [&] {
    if constexpr (std::is_same_v<TypeParam, scheduler>)
      this->sched.run(200000, 5.0);
    else
      this->sched.sync_run(200000, 5.0);
  };
  const auto status = [&] {
    const std::optional<process_info> i = this->sched.get_process_info(pid);
    return i ? i->status : process_status::terminated;
  };
  for (int i = 0; i < 50 && status() != process_status::waiting; ++i) {
    turn();
    EXPECT_FALSE(own.pass());
  }
  ASSERT_EQ(status(), process_status::waiting) << "64 KiB of lines, and no room";
  EXPECT_TRUE(own.output_waits());
  EXPECT_EQ(got, "");
  room = 100000;
  EXPECT_TRUE(own.pass());
  turn();
  std::string expect;
  for (int i = 0; expect.size() < got.size(); ++i)
    expect += std::to_string(i) + "\n";
  EXPECT_GT(got.size(), 60000u);
  EXPECT_EQ(got, expect) << "in order, none lost";
  left = true;
  EXPECT_TRUE(own.pass());
  for (int i = 0; i < 50 && !is_finished(status()); ++i)
    turn();
  EXPECT_TRUE(is_finished(status()));
  EXPECT_NE(this->sched.get_exit_error(pid).value_or("").find("gone"), std::string::npos);
  EXPECT_FALSE(own.output_waits());
}

// IO-3: a host that gives its programs another driver over the same edge (a document loaded
// again) takes back the input no program has read, and the next one feeds it first, in order.
TYPED_TEST(StdioDriver, UnreadInputGoesToTheNextDriver) {
  const auto doc = this->at("doc");
  put(this->in.w, "one\ntwo\nthree\n");
  this->in.close_w();
  stdio_edge edge(pipes(this->in.r, this->out.w, this->out.w));
  std::deque<value_t> unread;
  {
    stdio_driver first(this->sched, *doc->pump, stdio_edge_sink(edge), &edge);
    this->run(*doc, "(print (read-line))");
    ASSERT_TRUE(eventually([&] {
      first.pass();
      this->turn();
      return this->ended();
    }));
    ASSERT_TRUE(eventually([&] {
      first.pass();
      return this->sched.pending_message_count(doc->pump->key(stdio_name::in)) >= 2;
    }));
    unread = first.take_unread();
    EXPECT_EQ(this->sched.pending_message_count(doc->pump->key(stdio_name::in)), 0u);
  }
  std::string left;
  for (const value_t &m : unread)
    left += stdio_payload(m);
  EXPECT_EQ(left, "two\nthree\n");
  const auto next = this->at("next");
  stdio_driver second(this->sched, *next->pump, stdio_edge_sink(edge), &edge);
  second.put_unread(std::move(unread));
  this->run(*next, "(begin (print (read-line)) (print (read-line)))");
  ASSERT_TRUE(eventually([&] {
    second.pass();
    this->turn();
    return this->ended();
  }));
  while (second.pass()) {
  }
  EXPECT_TRUE(edge.finish(10s));
  this->out.close_w();
  EXPECT_EQ(slurp(this->out.r), "\"one\"\n\"two\"\n\"three\"\n");
}

// IO-3: init:'s run. Its output goes out as it runs, however much, inside its step and time
// bounds; the time a full sink makes it wait is not counted; and the bounds still hold.
using InitRun = StdioDriver<scheduler>;
TEST_F(InitRun, OutputGoesOutAsItRunsAndTheBoundsHold) {
  const auto doc = at("doc");
  stdio_pump pump(sched, stdio_pump::keys_t{std::string(), "doc.#out", "doc.#err"});
  std::string got;
  int full = 0;
  stdio_sink sink;
  sink.room = [&](stdio_name n) { // stdout takes something one time in three
    return n == stdio_name::err || ++full % 3 == 0 ? std::size_t{8192} : std::size_t{0};
  };
  sink.write = [&](stdio_name, const value_t &m) { got += stdio_payload(m); };
  stdio_driver io(sched, pump, sink);
  execute_options opts;
  opts.env = doc->env;
  opts.root_path = doc->ictx.root_path;
  opts.stdio = pump.binding();
  const int pid = sched.execute(
      std::string("(begin (set i 0) (while (< i 20000) (begin (print i) (set i (+ i 1)))) "
                  "(read-line))"),
      opts);
  run_bounded_with_stdio(sched, io, 10'000'000, 60.0);
  std::string expect;
  for (int i = 0; i < 20000; ++i)
    expect += std::to_string(i) + "\n";
  EXPECT_TRUE(got == expect) << got.size() << " bytes";
  const std::optional<process_info> info = sched.get_process_info(pid);
  EXPECT_TRUE(info && info->status == process_status::terminated) << "read-line waited in init:";

  sched.execute(std::string("(while #t (print 1))"), opts);
  const std::uint64_t steps = run_bounded_with_stdio(sched, io, 50'000, 60.0);
  EXPECT_GE(steps, 50'000u);
  EXPECT_LT(steps, 100'000u);
  sched.execute(std::string("(sleep 30)"), opts);
  const auto from = std::chrono::steady_clock::now();
  run_bounded_with_stdio(sched, io, 10'000'000, 0.3);
  EXPECT_LT(std::chrono::steady_clock::now() - from, 20s);
}

#if !defined(_WIN32)
// A process started with stdin closed: the edge's own pipe doesn't take its place, where the reader
// would wait on it for good, or take the edge's own wake for input.
TEST(StdioEdge, AClosedStdinIsAtItsEndAndStaysClosed) {
  const int kept = ::fcntl(0, F_DUPFD_CLOEXEC, 3); // -1: it is closed already
  ::close(0);
  {
    os_pipe out, err;
    // The test's own pipes may have taken 0: they are moved, and it is closed again.
    for (int *fd : {&out.r, &out.w, &err.r, &err.w})
      if (*fd == 0) {
        *fd = ::fcntl(0, F_DUPFD_CLOEXEC, 3);
        ::close(0);
      }
    stdio_edge_options o;
    o.in_fd = 0;
    o.out_fd = out.w;
    o.err_fd = err.w;
    stdio_edge edge(o);
    EXPECT_EQ(::fcntl(0, F_GETFD), -1) << "the edge took 0 for itself";
    edge.start_reader();
    EXPECT_TRUE(eventually([&] { return edge.input_ended(); }, std::chrono::seconds(10)));
    EXPECT_TRUE(edge.write(stdio_name::out, "out\n"));
    EXPECT_TRUE(edge.finish(std::chrono::seconds(10)));
    out.close_w();
    EXPECT_EQ(slurp(out.r), "out\n");
  }
  if (kept >= 0) {
    ::dup2(kept, 0);
    ::close(kept);
  }
}
#endif

// ... and as scheduler::run's do for one that waits, a script alone in its scheduler: a sleep is
// the run's own time, and a message nothing here sends isn't waited for, by spinning least of all.
struct InitRunThatWaits : InitRun {
  struct ran {
    double seconds = 0, cpu = 0;
    std::uint64_t steps = 0;
    std::string how; // the script's process: "waiting", "terminated", ...
    std::string out;
  };
  // `script` in a scheduler of its own, by run_bounded_with_stdio or, `plain`, scheduler::run.
  static ran bounded(const std::string &script, double max_seconds, bool plain,
                     std::uint64_t max_steps = 10'000'000) {
    ran r;
    cvc::app app;
    cvc::state &tree = cvc::state::instance(app);
    scheduler sched;
    sched.set_watch_root(&tree);
    memory_tracker tracker;
    intrinsics_context ictx;
    ictx.sched = &sched;
    ictx.tracker = &tracker;
    ictx.proc = make_process();
    apply_chroot(ictx, tree, "doc");
    ictx.spawn_context = make_spawn_context();
    const environment_ptr env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
    stdio_pump pump(sched, stdio_pump::keys_t{std::string(), "doc.#out", "doc.#err"});
    stdio_sink sink;
    sink.write = [&](stdio_name, const value_t &m) { r.out += stdio_payload(m); };
    stdio_driver io(sched, pump, sink);
    execute_options opts;
    opts.env = env;
    opts.root_path = ictx.root_path;
    if (!plain)
      opts.stdio = pump.binding();
    const int pid = sched.execute(script, opts);
    const auto from = std::chrono::steady_clock::now();
    const double cpu = cpu_seconds();
    if (plain)
      sched.run(max_steps, max_seconds);
    else
      r.steps = run_bounded_with_stdio(sched, io, max_steps, max_seconds);
    r.cpu = cpu_seconds() - cpu;
    r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
    const std::optional<process_info> i = sched.get_process_info(pid);
    r.how = !i                                        ? "gone"
            : i->status == process_status::waiting    ? "waiting"
            : i->status == process_status::terminated ? "terminated"
            : i->status == process_status::ready      ? "ready"
                                                      : "other";
    return r;
  }
};

TEST_F(InitRunThatWaits, ASleepIsTheRunsOwnTime) {
  const char *const scripts[] = {
      "(begin (sleep 6) 1)",
      "(begin (set i 0) (while (< i 600) (begin (sleep 0.01) (set i (+ i 1)))))",
      "(begin (spawn \"(begin (sleep 6) 1)\") (set m (msg-recv \"nobody\")) 1)",
  };
  for (const char *script : scripts)
    for (const bool plain : {true, false}) {
      SCOPED_TRACE(std::string(script) + (plain ? ", scheduler::run" : ", with stdio"));
      const ran r = bounded(script, 0.3, plain);
      EXPECT_LT(r.seconds, 3.0);
      EXPECT_LT(r.cpu, 1.5);
      EXPECT_NE(r.how, "terminated");
    }
}

// Sleeps and timed waits too short for a slice to end at are its steps all the same: 100 ns a step,
// so that a million of them end a run that only polls after a tenth of a second.
TEST_F(InitRunThatWaits, AShortSleepCountsAsALongOne) {
  for (const char *script : {"(while #t (sleep 0.001))", "(while #t (msg-recv \"nobody\" 0.001))",
                             "(while (not (state-exists \"x\")) (sleep 0.0005))"})
    for (const bool plain : {true, false}) {
      SCOPED_TRACE(std::string(script) + (plain ? ", scheduler::run" : ", with stdio"));
      const ran r = bounded(script, 8.0, plain, 1'000'000);
      EXPECT_LT(r.seconds, 3.0);
      EXPECT_NE(r.how, "terminated");
    }
}

TEST_F(InitRunThatWaits, AMessageNobodySendsIsNotWaitedFor) {
  const std::pair<const char *, const char *> scripts[] = {
      {"(begin (set m (msg-recv \"nobody\")) 1)", "waiting"},
      {"(begin (spawn \"(begin (set m (msg-recv \\\"jobs\\\")) 1)\") 1)", "terminated"},
      {"(begin (spawn \"(while #t (msg-recv \\\"jobs\\\"))\") (msg-send \"jobs\" 1))",
       "terminated"},
  };
  for (const auto &[script, how] : scripts)
    for (const bool plain : {true, false}) {
      SCOPED_TRACE(std::string(script) + (plain ? ", scheduler::run" : ", with stdio"));
      const ran r = bounded(script, 3.0, plain);
      EXPECT_LT(r.seconds, 2.0);
      EXPECT_LT(r.cpu, 1.5);
      EXPECT_EQ(r.how, how);
    }
}

// A sleep that fits is waited for, at no cost in CPU, and what follows it runs and goes out. One
// the step bound's idle allowance (100 ns a step) doesn't cover isn't, as in scheduler::run.
TEST_F(InitRunThatWaits, ASleepThatFitsIsWaitedFor) {
  const ran r = bounded("(begin (print 1) (sleep 0.4) (print 2))", 5.0, false);
  EXPECT_EQ(r.how, "terminated");
  EXPECT_EQ(r.out, "1\n2\n");
  EXPECT_GE(r.seconds, 0.4);
  EXPECT_LT(r.cpu, 0.3);
  EXPECT_LT(r.steps, 1000u) << "the wait isn't steps its program took";
  for (const bool plain : {true, false}) {
    SCOPED_TRACE(plain ? "scheduler::run" : "with stdio");
    const ran few = bounded("(begin (sleep 1) 1)", 5.0, plain, 100'000); // 10 ms' worth
    EXPECT_LT(few.seconds, 0.7);
    EXPECT_EQ(few.how, "waiting");
  }
}

TEST_F(RunWithStdio, ASleepingScriptStillRunsOnTime) {
  const auto t0 = std::chrono::steady_clock::now();
  const result r = run(R"S((begin (sleep 0.2) (print "woke") 1))S", "");
  const auto took = std::chrono::steady_clock::now() - t0;
  EXPECT_EQ(r.out, "\"woke\"\n") << "print shows a string as to_string does, quoted";
  EXPECT_GE(took, 200ms);
  // The loop's waits end at the sleeper's deadline, not 50 ms past it.
  EXPECT_LT(took, under_sanitizer() ? 1000ms : 245ms);
  EXPECT_EQ(stats.stalls, 0u);
}

// --- may_end: a host's rule for ending a run once nothing can wake what is left (cvc exec) ---

// A process_info waiting on `on`, as list_processes gives one.
process_info waiting_info(const std::string &on) {
  process_info p{};
  p.status = process_status::waiting;
  p.waiting_on = on;
  return p;
}

std::chrono::milliseconds watchdog_bound() { return under_sanitizer() ? 30000ms : 5000ms; }

TEST_F(RunWithStdio, WaitsOnEdgeIsAStdinReaderOrASenderParkedOnStdoutOrStderr) {
  stdio_pump pump(sched, {"stdin", "stdout", "stderr"});
  EXPECT_TRUE(pump.waits_on_edge(waiting_info("msg stdin")));
  EXPECT_TRUE(pump.waits_on_edge(waiting_info("send stdout")));
  EXPECT_TRUE(pump.waits_on_edge(waiting_info("send stderr")));
  EXPECT_FALSE(pump.waits_on_edge(waiting_info("send stdin"))) << "only a program fills stdin";
  EXPECT_FALSE(pump.waits_on_edge(waiting_info("msg stdout"))) << "nothing sends to it for one";
  EXPECT_FALSE(pump.waits_on_edge(waiting_info("msg stdinx")));
  EXPECT_FALSE(pump.waits_on_edge(waiting_info("msg nobody")));
  EXPECT_FALSE(pump.waits_on_edge(waiting_info("sleep")));
  EXPECT_FALSE(pump.waits_on_edge(waiting_info("lock /a")));
  process_info done = waiting_info("msg stdin");
  done.status = process_status::terminated;
  EXPECT_FALSE(pump.waits_on_edge(done)) << "a process that isn't waiting waits on nothing";

  // What the scheduler says of real waits: a read-line, a print parked on a full stdout, and a
  // receive on a channel of its own.
  execute_options opts;
  opts.env = env;
  opts.stdio = pump.binding();
  const int reader = sched.execute(std::string("(set l (read-line))"), opts);
  const int printer = sched.execute(std::string(R"S((begin
    (set line "p")
    (set k 0)
    (while (< k 12) (begin (set line (str-concat line line)) (set k (+ k 1))))
    (while #t (msg-send "stdout" line))))S"),
                                    opts);
  const int other = sched.execute(std::string(R"S((set m (msg-recv "nobody")))S"), opts);
  sched.run_steps(200000, std::nullopt);
  const auto on = [&](int pid) {
    const std::optional<process_info> i = sched.get_process_info(pid);
    return i && i->waiting_on ? *i->waiting_on : std::string("(not waiting)");
  };
  const auto waits = [&](int pid) {
    const std::optional<process_info> i = sched.get_process_info(pid);
    return i && pump.waits_on_edge(*i);
  };
  EXPECT_TRUE(waits(reader)) << on(reader);
  EXPECT_TRUE(waits(printer)) << on(printer);
  EXPECT_FALSE(waits(other)) << on(other);
}

TEST_F(RunWithStdio, MayEndEndsTheRunAndWhatWasPrintedIsWritten) {
  // About 200 KiB of stdout to a slow consumer, then a wait nothing ends: the run ends when
  // may_end says so, the waiter still waiting, and every byte printed before is written.
  out_pause = 5ms;
  watchdog = watchdog_bound();
  may_end = [this] {
    for (const process_info &p : sched.list_processes())
      if (p.status == process_status::waiting && p.waiting_on != "msg nobody")
        return false;
    return true;
  };
  const result r = run(R"S((begin
    (set line "z")
    (set k 0)
    (while (< k 12) (begin (set line (str-concat line line)) (set k (+ k 1))))
    (set line (str-concat line "\n"))
    (set i 0)
    (while (< i 50) (begin (msg-send "stdout" line) (set i (+ i 1))))
    (msg-recv "nobody")))S",
                       "");
  EXPECT_FALSE(watchdog_fired) << "may_end's true did not end the run";
  ASSERT_TRUE(r.info);
  EXPECT_EQ(r.info->status, process_status::waiting);
  EXPECT_EQ(r.info->waiting_on.value_or(""), "msg nobody");
  EXPECT_EQ(r.out.size(), 50u * 4097u) << "what was printed before the end was not all written";
  EXPECT_GT(may_end_asked, 0);
}

TEST_F(RunWithStdio, MayEndIsNotAskedWhileASleeperIsLeft) {
  // A child that sleeps, then sends, and a script waiting for it with no time limit: a may_end
  // that always says yes doesn't end the run before the sleeper wakes (cvc exec's
  // ExecWaitsForASleepingSender, on the edge).
  watchdog = watchdog_bound();
  may_end = [] { return true; };
  const result r = run(R"S((begin
    (spawn "(begin (sleep 0.2) (msg-send \"r\" \"late\"))")
    (get-attr (msg-recv "r") "payload")))S",
                       "");
  EXPECT_FALSE(watchdog_fired);
  ASSERT_TRUE(r.value) << (r.info && r.info->waiting_on ? *r.info->waiting_on : "");
  EXPECT_EQ(to_string(*r.value), "\"late\"");
}

TEST_F(RunWithStdio, WithoutMayEndAWaiterNothingWakesKeepsTheRun) {
  // Empty, the loop is as it was: the run lasts until the waiter ends (here the watchdog's kill).
  watchdog = 300ms;
  const auto t0 = std::chrono::steady_clock::now();
  const result r = run(R"S((set m (msg-recv "nobody")))S", "");
  EXPECT_GE(std::chrono::steady_clock::now() - t0, 300ms);
  EXPECT_TRUE(watchdog_fired);
  ASSERT_TRUE(r.info);
  EXPECT_EQ(r.info->status, process_status::killed) << r.info->exit_error.value_or("");
  EXPECT_EQ(may_end_asked, 0);
}

TEST_F(RunWithStdio, ARawMsgRecvOnStdinStartsTheReaderAndWaitsForItsInput) {
  // No read-line: a msg-recv on "stdin" uses stdin too, so the reader starts, and its wait is the
  // edge's, so cvc exec's rule doesn't end the run before the input comes.
  end_when_stuck = true;
  watchdog = watchdog_bound();
  in_delay = 200ms;
  const result r = run(R"S((get-attr (msg-recv "stdin") "payload"))S", "hello\n");
  EXPECT_FALSE(watchdog_fired);
  ASSERT_TRUE(r.value) << (r.info && r.info->waiting_on ? *r.info->waiting_on : "");
  EXPECT_EQ(to_string(*r.value), "\"hello\n\"");
  EXPECT_GT(may_end_asked, 0) << "the run never waited with only the stdin reader left";
}

TEST_F(RunWithStdio, AStdinReaderKeepsTheRunUntilTheInputEndsThenAStuckChildEndsIt) {
  // A child waits on a channel nothing sends to, and the script reads stdin to its end: the run
  // goes on while input can still come, and ends once it has ended, the child still waiting.
  end_when_stuck = true;
  watchdog = watchdog_bound();
  in_delay = 300ms;
  const auto t0 = std::chrono::steady_clock::now();
  const result r = run(R"S((begin
    (spawn "(set m (msg-recv \"nobody\"))")
    (set n 0)
    (while (read-line) (set n (+ n 1)))
    n))S",
                       "a\nb\n");
  const auto took = std::chrono::steady_clock::now() - t0;
  EXPECT_FALSE(watchdog_fired) << "the run went on with only the stuck child left";
  ASSERT_TRUE(r.value) << (r.info && r.info->waiting_on ? *r.info->waiting_on : "");
  EXPECT_EQ(to_string(*r.value), "2");
  EXPECT_GE(took, 300ms) << "the run ended before the input did";
  int stuck = 0;
  for (const process_info &p : sched.list_processes())
    if (p.pid != r.pid && p.status == process_status::waiting &&
        p.waiting_on.value_or("") == "msg nobody")
      ++stuck;
  EXPECT_EQ(stuck, 1);
}

TEST_F(RunWithStdio, AStdinReboundToAChannelNobodySendsToIsStuck) {
  // A child whose stdin is a channel of its own waits on that, not on the edge: the run ends with
  // it waiting, while the edge's stdin is still open.
  end_when_stuck = true;
  watchdog = watchdog_bound();
  in_delay = watchdog_bound() + 1000ms;
  const result r =
      run(R"S((spawn-opts (dict "stdio" (dict "stdin" "own")) "(set l (read-line))"))S",
          "never read\n");
  EXPECT_FALSE(watchdog_fired) << "the child's wait on its own stdin kept the run";
  ASSERT_TRUE(r.value) << (r.info && r.info->exit_error ? *r.info->exit_error : "");
  const std::optional<process_info> kid =
      sched.get_process_info(static_cast<int>(std::get<int64_t>(r.value->v)));
  ASSERT_TRUE(kid);
  EXPECT_EQ(kid->status, process_status::waiting);
  const std::string on = kid->waiting_on.value_or("");
  EXPECT_EQ(on.rfind("msg ", 0), 0u) << on;
  EXPECT_NE(on, "msg stdin");
}

TEST_F(RunWithStdio, ASenderParkedOnAFullStdoutIsNeverStuck) {
  // A slow consumer: the script parks on the full stdout again and again, with nothing else to
  // wake it. cvc exec's rule waits for the writer's room each time.
  out_pause = 10ms;
  end_when_stuck = true;
  watchdog = under_sanitizer() ? 60000ms : 20000ms;
  const result r = run(R"S((begin
    (set line "w")
    (set k 0)
    (while (< k 12) (begin (set line (str-concat line line)) (set k (+ k 1))))
    (set line (str-concat line "\n"))
    (set i 0)
    (while (< i 100) (begin (msg-send "stdout" line) (set i (+ i 1))))
    "done"))S",
                       "");
  EXPECT_FALSE(watchdog_fired);
  ASSERT_TRUE(r.value) << (r.info && r.info->waiting_on ? *r.info->waiting_on : "");
  EXPECT_EQ(to_string(*r.value), "\"done\"");
  EXPECT_EQ(r.out.size(), 100u * 4097u);
  EXPECT_GT(may_end_asked, 0) << "the run never waited with only the parked sender left";
}

} // namespace
