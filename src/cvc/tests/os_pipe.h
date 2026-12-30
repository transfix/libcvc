// An OS pipe as two C library descriptors, and what a stdio test does with one: write to it, read
// it to its end, and feed it from a thread. For the tests of what a host's stdio edge does with
// real descriptors (stdio_edge_test, ariadne_stdio_test).
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cvc/state/state_exec/stdio_edge.h>
#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <utility>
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

namespace cvc_test {

// An OS pipe, closed at the end.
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
inline bool put(int fd, const std::string &s) {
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

// One read of at most `max` bytes: "" at EOF.
inline std::string read_some(int fd, std::size_t max = 4096) {
  std::string buf(max, '\0');
#if defined(_WIN32)
  const int n = _read(fd, buf.data(), static_cast<unsigned>(buf.size()));
#else
  const auto n = ::read(fd, buf.data(), buf.size());
#endif
  buf.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
  return buf;
}

// Everything until EOF, read `chunk` bytes at a time with `pause` after each: a slow consumer.
inline std::string slurp_slowly(int fd, std::size_t chunk, std::chrono::milliseconds pause) {
  std::string out;
  for (std::string got = read_some(fd, chunk); !got.empty(); got = read_some(fd, chunk)) {
    out += got;
    std::this_thread::sleep_for(pause);
  }
  return out;
}

// Everything until EOF.
inline std::string slurp(int fd) {
  std::string out;
  for (std::string got = read_some(fd); !got.empty(); got = read_some(fd))
    out += got;
  return out;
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

// Wait for `done`, up to `limit` (a generous bound for slow CI lanes, never a fixed sleep).
template <class F>
bool eventually(F done, std::chrono::milliseconds limit = std::chrono::milliseconds(30000)) {
  const auto until = std::chrono::steady_clock::now() + limit;
  while (!done()) {
    if (std::chrono::steady_clock::now() > until)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}

// An edge over plain pipes, whatever the test's own descriptors are.
inline cvc::state_exec::stdio_edge_options pipes(int in, int out, int err) {
  cvc::state_exec::stdio_edge_options o;
  o.in_fd = in;
  o.out_fd = out;
  o.err_fd = err;
  o.out_terminal = false;
  o.err_terminal = false;
  o.in_console = false;
  return o;
}

} // namespace cvc_test
