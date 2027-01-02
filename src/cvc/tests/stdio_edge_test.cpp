// IO-2b (docs/roadmap/ARIADNE_STDIO.md 5.4, 6.4, 6.5, S3, S9; stdio_edge.h): the OS half of a
// host's stdio edge over plain pipes, with the terminal checks injected. The stdin splitter, the
// terminal escaper, the reader and writer threads, a consumer that left, shutdown with the reader
// blocked, and run_with_stdio, cvc exec's loop, on the sync scheduler.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stdio_edge.h>
#include <cvc/state/state_exec/stdio_pump.h>
#include <deque>
#include <functional>
#include <gtest/gtest.h>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <csignal>
#include <fcntl.h> // F_SETNOSIGPIPE (macOS, NetBSD)
#include <pthread.h>
#include <unistd.h>
#endif

namespace {

using namespace cvc::state_exec;
using namespace std::chrono_literals;

// An OS pipe as two C library descriptors, closed at the end.
struct os_pipe {
  int r = -1, w = -1;
  os_pipe() {
    int fds[2] = {-1, -1};
#if defined(_WIN32)
    EXPECT_EQ(_pipe(fds, 1 << 16, _O_BINARY | _O_NOINHERIT), 0);
#else
    EXPECT_EQ(::pipe(fds), 0);
#endif
    r = fds[0];
    w = fds[1];
  }
  ~os_pipe() {
    close_r();
    close_w();
  }
  static void close_fd(int &fd) {
    if (fd >= 0) {
#if defined(_WIN32)
      _close(fd);
#else
      ::close(fd);
#endif
    }
    fd = -1;
  }
  void close_r() { close_fd(r); }
  void close_w() { close_fd(w); }
};

// Write all of `s`; false when the pipe's reader went away first. SIGPIPE is held in this
// thread's mask, so a test whose reader leaves fails instead of dying; on macOS and NetBSD, whose
// pipe write's SIGPIPE can go to another thread, the pipe raises none (as the edge's own).
bool put(int fd, const std::string &s) {
#if defined(F_SETNOSIGPIPE)
  (void)::fcntl(fd, F_SETNOSIGPIPE, 1);
#endif
#if !defined(_WIN32)
  sigset_t pipe_set;
  sigemptyset(&pipe_set);
  sigaddset(&pipe_set, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &pipe_set, nullptr);
#endif
  std::size_t at = 0;
  while (at < s.size()) {
#if defined(_WIN32)
    const int n = _write(fd, s.data() + at, static_cast<unsigned>(s.size() - at));
#else
    const auto n = ::write(fd, s.data() + at, s.size() - at);
#endif
    if (n <= 0)
      return false;
    at += static_cast<std::size_t>(n);
  }
  return true;
}

// A thread writing `data` into a pipe, then closing its write end. At the end of its scope it
// closes the read end (a writer the test's reader never drained ends) and joins.
struct pipe_feeder {
  os_pipe &p;
  std::atomic<bool> wrote{false};
  std::thread t;
  pipe_feeder(os_pipe &pipe, std::string data)
      : p(pipe), t([this, d = std::move(data)] {
          put(p.w, d);
          wrote = true;
          p.close_w();
        }) {}
  ~pipe_feeder() {
    p.close_r();
    if (t.joinable())
      t.join();
  }
};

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

// Everything until EOF, read `chunk` bytes at a time with `pause` after each: a slow consumer.
std::string slurp_slowly(int fd, std::size_t chunk, std::chrono::milliseconds pause) {
  std::string out;
  std::vector<char> buf(chunk);
  for (;;) {
#if defined(_WIN32)
    const int n = _read(fd, buf.data(), static_cast<unsigned>(buf.size()));
#else
    const auto n = ::read(fd, buf.data(), buf.size());
#endif
    if (n <= 0)
      return out;
    out.append(buf.data(), static_cast<std::size_t>(n));
    std::this_thread::sleep_for(pause);
  }
}

// Everything until EOF.
std::string slurp(int fd) {
  std::string out;
  char buf[4096];
  for (;;) {
#if defined(_WIN32)
    const int n = _read(fd, buf, sizeof buf);
#else
    const auto n = ::read(fd, buf, sizeof buf);
#endif
    if (n <= 0)
      return out;
    out.append(buf, static_cast<std::size_t>(n));
  }
}

// Wait for `done`, up to `limit` (a generous bound for slow CI lanes, never a fixed sleep).
template <class F> bool eventually(F done, std::chrono::milliseconds limit = 30000ms) {
  const auto until = std::chrono::steady_clock::now() + limit;
  while (!done()) {
    if (std::chrono::steady_clock::now() > until)
      return false;
    std::this_thread::sleep_for(2ms);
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

stdio_edge_options pipes(int in, int out, int err) {
  stdio_edge_options o;
  o.in_fd = in;
  o.out_fd = out;
  o.err_fd = err;
  o.out_terminal = false;
  o.err_terminal = false;
  o.in_console = false;
  return o;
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
