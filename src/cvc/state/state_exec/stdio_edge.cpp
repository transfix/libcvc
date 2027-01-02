// The OS half of a host's stdio edge (stdio_edge.h; docs/roadmap/ARIADNE_STDIO.md 5.4, 6.4,
// 6.5): the stdin splitter, the terminal escaper, the reader and writer threads, and
// run_with_stdio, the loop cvc exec runs its scheduler with.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cvc/state/state_exec/builtins.h> // escape_controls, fd_is_terminal
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stdio_edge.h>
#include <cvc/state/state_exec/stdio_pump.h>
#include <cvc/state/state_exec/utf8.h>
#include <iostream>
#include <limits>

#if defined(__EMSCRIPTEN__) || defined(__wasi__)
#define CVC_STDIO_EDGE_THREADS 0
#include <unistd.h>
#else
#define CVC_STDIO_EDGE_THREADS 1
#include <condition_variable>
#include <mutex>
#include <thread>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <cerrno>
#include <climits> // PATH_MAX
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <system_error>
#endif

namespace cvc::state_exec {

// ---------------------------------------------------------------------------
// The splitter and the escaper: no OS, and every build (fuzz_stdio_edge)
// ---------------------------------------------------------------------------

stdio_splitter::stdio_splitter(bool bytes, std::size_t max, bool console)
    : bytes_(bytes), max_(max == 0 ? 1 : max), console_(console) {}

namespace {
// A line as a console gives it: its CRLF becomes LF (and so does any run of CRs before its LF,
// which leaves no CRLF in a console's lines). False when it is the ^Z line that ends the input.
bool console_line(std::string &line) {
  if (!line.empty() && line.back() == '\n') {
    std::size_t crs = 0;
    while (crs + 1 < line.size() && line[line.size() - 2 - crs] == '\r')
      ++crs;
    line.erase(line.size() - 1 - crs, crs);
  }
  return !(line == "\x1a\n" || line == "\x1a");
}
} // namespace

bool stdio_splitter::feed(std::string_view data, std::vector<std::string> &out) {
  if (ended_)
    return false;
  if (bytes_) {
    while (!data.empty()) {
      const std::size_t n = std::min(max_, data.size());
      out.emplace_back(data.substr(0, n));
      data.remove_prefix(n);
    }
    return true;
  }
  while (!data.empty()) {
    // partial_ is always shorter than max_: it is cut as it reaches it.
    const std::size_t want = max_ - partial_.size();
    const std::size_t nl = data.find('\n');
    const bool whole = nl != std::string_view::npos && nl < want;
    const std::size_t n = whole ? nl + 1 : std::min(want, data.size());
    partial_.append(data.substr(0, n));
    data.remove_prefix(n);
    if (!whole && partial_.size() < max_)
      break; // all of data is in partial_, which waits for its newline
    std::string line = std::move(partial_);
    partial_.clear();
    if (console_ && !console_line(line)) {
      ended_ = true;
      return false;
    }
    out.push_back(std::move(line));
  }
  return true;
}

std::optional<std::string> stdio_splitter::finish() {
  if (ended_ || partial_.empty())
    return std::nullopt;
  std::string line = std::move(partial_);
  partial_.clear();
  if (console_ && !console_line(line)) {
    ended_ = true;
    return std::nullopt;
  }
  return line;
}

namespace {
// The bytes at the end of `s` that start a UTF-8 sequence the next chunk may complete: a lead
// byte (C2-F4) within the last three bytes, followed only by continuation bytes, with fewer bytes
// than its sequence needs. utf8::decode takes one byte at a time from anything malformed, so
// holding these is all it takes for a chunk's escaping to match the whole text's.
std::size_t incomplete_utf8_tail(std::string_view s) {
  const std::size_t n = s.size();
  for (std::size_t back = 1; back <= 3 && back <= n; ++back) {
    const auto c = static_cast<unsigned char>(s[n - back]);
    if ((c & 0xC0) == 0x80)
      continue; // a continuation byte: its lead is further back
    const std::size_t len = c >= 0xC2 && c <= 0xDF   ? 2
                            : c >= 0xE0 && c <= 0xEF ? 3
                            : c >= 0xF0 && c <= 0xF4 ? 4
                                                     : 0;
    return len > back ? back : 0;
  }
  return 0;
}
} // namespace

std::string terminal_escaper::feed(std::string_view chunk) {
  std::string text = std::move(carry_);
  carry_.clear();
  text.append(chunk);
  // A CR waits to see whether an LF follows it; a cut sequence waits for its last bytes.
  const std::size_t keep = !text.empty() && text.back() == '\r' ? 1 : incomplete_utf8_tail(text);
  carry_.assign(text, text.size() - keep, keep);
  text.resize(text.size() - keep);
  return escape_controls(text);
}

std::string terminal_escaper::finish() {
  std::string rest = std::move(carry_);
  carry_.clear();
  return escape_controls(rest);
}

namespace {
constexpr char kHex[] = "0123456789abcdef";
// The longest text one character becomes: four bytes as \xNN.
constexpr std::size_t kLongestEscape = 16;

void append_hex(std::string &out, std::string_view bytes) {
  for (const char ch : bytes) {
    const auto c = static_cast<unsigned char>(ch);
    out += "\\x";
    out += kHex[c >> 4];
    out += kHex[c & 0xf];
  }
}

// Whether a line of a log shows `cp` as \xNN: a control but a tab, and what a log's reader may
// take for a line's end or a change of direction (U+2028, U+2029, the bidi marks, embeddings,
// overrides and isolates), as log_line_text writes them (proc_host.h).
bool escaped_in_a_line(char32_t cp) {
  return (cp < 0x20 && cp != '\t') || (cp >= 0x7f && cp <= 0x9f) || cp == 0x061c || cp == 0x200e ||
         cp == 0x200f || (cp >= 0x2028 && cp <= 0x202e) || (cp >= 0x2066 && cp <= 0x2069);
}
} // namespace

void each_stdio_line(std::string_view text, const std::function<void(std::string_view line)> &line,
                     std::size_t max) {
  max = std::max(max, kLongestEscape);
  std::string out;
  while (!text.empty()) {
    const std::size_t nl = text.find('\n');
    std::string_view src = text.substr(0, nl);
    text.remove_prefix(nl == std::string_view::npos ? text.size() : nl + 1);
    if (nl != std::string_view::npos && !src.empty() && src.back() == '\r')
      src.remove_suffix(1); // a CRLF ends the line as an LF does
    out.clear();
    for (std::size_t at = 0; at < src.size();) {
      char32_t cp = 0;
      std::size_t len = 1;
      const bool escape = !utf8::decode(src, at, cp, len) || escaped_in_a_line(cp);
      if (out.size() + (escape ? 4 * len : len) > max) {
        line(out); // full: the rest of the source line follows as the next
        out.clear();
      }
      if (escape)
        append_hex(out, src.substr(at, len));
      else
        out.append(src.substr(at, len));
      at += len;
    }
    line(out);
  }
}

std::string label_stdio_lines(std::string_view label, std::string_view text, std::size_t max) {
  std::string out;
  out.reserve(text.size() + label.size() + 4);
  each_stdio_line(
      text,
      [&](std::string_view line) {
        out += '[';
        out += label;
        out += "] ";
        out += line;
        out += '\n';
      },
      max);
  return out;
}

std::string stdio_label(std::string_view text, std::size_t max) {
  std::string out;
  for (std::size_t at = 0; at < text.size();) {
    char32_t cp = 0;
    std::size_t len = 1;
    const bool escape =
        !utf8::decode(text, at, cp, len) || escaped_in_a_line(cp) || cp == ']' || cp == '\t';
    if (out.size() + (escape ? 4 * len : len) > max) {
      out += "...";
      break;
    }
    if (escape)
      append_hex(out, text.substr(at, len));
    else
      out.append(text.substr(at, len));
    at += len;
  }
  return out;
}

// ---------------------------------------------------------------------------
// The OS half
// ---------------------------------------------------------------------------

namespace {
constexpr int index_of(stdio_name n) { return n == stdio_name::err ? 1 : 0; }

#if CVC_STDIO_EDGE_THREADS && !defined(_WIN32)
// Write all of `data` to `fd`. False when the reader has gone (EPIPE), the write failed (errno says
// why), or the edge gave it up (`abandoned`, between two writes). A SIGPIPE the write raises is
// held in this thread's mask (the writer blocks it) and taken back here, unless one was pending
// before (IO-9a's pattern, process.cpp).
bool write_all(int fd, std::string_view data, const std::atomic<bool> &abandoned) {
  while (!data.empty()) {
    if (abandoned.load())
      return false;
    sigset_t pipe_set, pending;
    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    sigemptyset(&pending);
    sigpending(&pending);
    const bool was_pending = sigismember(&pending, SIGPIPE) == 1;
    const ssize_t n = ::write(fd, data.data(), data.size());
    if (n > 0) {
      data.remove_prefix(static_cast<std::size_t>(n));
      continue;
    }
    const int e = errno;
    if (n < 0 && e == EINTR)
      continue;
    if (n < 0 && (e == EAGAIN || e == EWOULDBLOCK)) {
      // An inherited non-blocking descriptor: wait until it takes more.
      pollfd p{fd, POLLOUT, 0};
      (void)::poll(&p, 1, 100);
      continue;
    }
    if (e == EPIPE) {
      sigemptyset(&pending);
      sigpending(&pending);
      if (!was_pending && sigismember(&pending, SIGPIPE) == 1) {
        int taken = 0;
        sigwait(&pipe_set, &taken); // ours, pending: this returns at once
      }
    }
    errno = e;
    return false;
  }
  return true;
}

int last_error() { return errno; }

// Whether a failed write's error says that its reader has left.
bool reader_left(int error) { return error == EPIPE || error == ECONNRESET; }

// Whether two descriptors are one open pipe, terminal or file, so that a reader that stopped
// reading one has stopped reading the other.
bool same_output(int a, int b) {
  struct stat x, y;
  return ::fstat(a, &x) == 0 && ::fstat(b, &y) == 0 && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}

// `fd` on the null device.
void to_null(int fd) {
  const int null = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
  if (null < 0)
    return;
  while (::dup2(null, fd) < 0 && errno == EINTR) {
  }
  ::close(null);
}

// Whether closing `fd` would wait for a write that is still in it. macOS ends the write first
// where it can, in a pipe or a socket; in a named pipe or a terminal it waits, as long as the
// reader likes. Only those two have a path there. Elsewhere the write keeps what it writes to.
bool close_waits(int fd) {
#if defined(__APPLE__)
  char path[PATH_MAX];
  return ::fcntl(fd, F_GETPATH, path) != -1 || errno != EBADF;
#else
  (void)fd;
  return false;
#endif
}
#elif CVC_STDIO_EDGE_THREADS && defined(_WIN32)
HANDLE os_handle(int fd) {
  const intptr_t h = _get_osfhandle(fd);
  return h == -1 || h == -2 ? INVALID_HANDLE_VALUE : reinterpret_cast<HANDLE>(h);
}

// Write all of `data` to `fd`'s handle, bypassing the C library's text mode (IO-Q4 (a)). False
// when the reader has gone (ERROR_NO_DATA, ERROR_BROKEN_PIPE), the write failed (GetLastError says
// why), or the edge gave it up (`abandoned`: the write in progress was cancelled).
bool write_all(int fd, std::string_view data, const std::atomic<bool> &abandoned) {
  const HANDLE h = os_handle(fd);
  if (h == INVALID_HANDLE_VALUE) {
    SetLastError(ERROR_INVALID_HANDLE);
    return false;
  }
  while (!data.empty()) {
    if (abandoned.load())
      return false;
    const DWORD want =
        static_cast<DWORD>(std::min<std::size_t>(data.size(), std::numeric_limits<DWORD>::max()));
    DWORD wrote = 0;
    if (!WriteFile(h, data.data(), want, &wrote, nullptr))
      return false;
    data.remove_prefix(wrote);
  }
  return true;
}

bool fd_is_console(int fd) {
  const HANDLE h = os_handle(fd);
  if (h == INVALID_HANDLE_VALUE || GetFileType(h) != FILE_TYPE_CHAR)
    return false;
  DWORD mode = 0;
  return GetConsoleMode(h, &mode) != 0;
}

int last_error() { return static_cast<int>(GetLastError()); }

bool reader_left(int error) {
  return error == ERROR_NO_DATA || error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED;
}

// Whether two descriptors are one open pipe, console or file, so that a reader that stopped
// reading one has stopped reading the other.
bool same_output(int a, int b) {
  const HANDLE x = os_handle(a), y = os_handle(b);
  if (x == INVALID_HANDLE_VALUE || y == INVALID_HANDLE_VALUE)
    return false;
  if (x == y || (fd_is_console(a) && fd_is_console(b)))
    return true;
  // Windows 10's, asked for by name: 2>&1 gives the child two handles to one object.
  using compare_fn = BOOL(WINAPI *)(HANDLE, HANDLE);
  const HMODULE base = GetModuleHandleW(L"kernelbase.dll");
  const auto compare = base ? reinterpret_cast<compare_fn>(reinterpret_cast<void *>(
                                  GetProcAddress(base, "CompareObjectHandles")))
                            : nullptr;
  return compare && compare(x, y);
}

// `fd` on the null device.
void to_null(int fd) {
  const int null = _open("NUL", _O_WRONLY | _O_BINARY | _O_NOINHERIT);
  if (null < 0)
    return;
  (void)_dup2(null, fd);
  _close(null);
}

// A console's text (design 6.5): UTF-16 through WriteConsoleW, so it shows as it is whatever the
// console's code page. A character cut across two writes waits in `carry` for its last bytes; a
// malformed one shows as U+FFFD. False as write_all's.
bool write_console(int fd, std::string &carry, std::string_view data,
                   const std::atomic<bool> &abandoned) {
  const HANDLE h = os_handle(fd);
  std::string text = std::move(carry);
  text.append(data);
  const std::size_t keep = incomplete_utf8_tail(text);
  carry.assign(text, text.size() - keep, keep);
  text.resize(text.size() - keep);
  constexpr std::size_t kPiece = 8192; // an older console takes 64 KiB a call at most
  std::wstring wide;
  for (std::string_view left = text; !left.empty();) {
    std::string_view piece = left.substr(0, kPiece);
    if (piece.size() < left.size())
      piece.remove_suffix(incomplete_utf8_tail(piece));
    left.remove_prefix(piece.size());
    const int units =
        MultiByteToWideChar(CP_UTF8, 0, piece.data(), static_cast<int>(piece.size()), nullptr, 0);
    wide.resize(static_cast<std::size_t>(std::max(units, 0)));
    MultiByteToWideChar(CP_UTF8, 0, piece.data(), static_cast<int>(piece.size()), wide.data(),
                        units);
    for (std::wstring_view w = wide; !w.empty();) {
      DWORD wrote = 0;
      if (abandoned.load() ||
          !WriteConsoleW(h, w.data(), static_cast<DWORD>(w.size()), &wrote, nullptr))
        return false;
      w.remove_prefix(wrote);
    }
  }
  return true;
}

// What a console's line editor gives, as UTF-8 at the end of `out` (design 6.5: ReadConsoleW, so
// a typed character is itself whatever the console's code page); about `want` bytes. False at an
// error, or a cancel. A Ctrl-C ends the read with nothing, and the input goes on: whether the
// program does is the host's control handler's to say.
bool read_console(HANDLE h, std::wstring &held, std::string &out, std::size_t want) {
  std::wstring wide(std::clamp<std::size_t>(want / 3, 1, 8192), L'\0');
  DWORD n = 0;
  SetLastError(ERROR_SUCCESS);
  if (!ReadConsoleW(h, wide.data(), static_cast<DWORD>(wide.size()), &n, nullptr))
    return false;
  if (n == 0)
    return GetLastError() == ERROR_OPERATION_ABORTED;
  wide.resize(n);
  wide.insert(0, held); // a surrogate pair cut by the last read
  held.clear();
  if (wide.back() >= 0xD800 && wide.back() <= 0xDBFF) {
    held.assign(1, wide.back());
    wide.pop_back();
  }
  if (wide.empty())
    return true;
  const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                        nullptr, 0, nullptr, nullptr);
  const std::size_t at = out.size();
  out.resize(at + static_cast<std::size_t>(std::max(bytes, 0)));
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data() + at,
                      bytes, nullptr, nullptr);
  return true;
}
#else
// No threads (WASI, Emscripten): straight to the descriptor.
bool write_all(int fd, std::string_view data) {
  while (!data.empty()) {
    const auto n = ::write(fd, data.data(), data.size());
    if (n <= 0)
      return false;
    data.remove_prefix(static_cast<std::size_t>(n));
  }
  return true;
}
#endif
} // namespace

struct stdio_edge::shared {
  stdio_edge_options o;
  bool term[2] = {false, false};
  bool in_console = false;

#if CVC_STDIO_EDGE_THREADS
  std::mutex wake_m; // serialises wake's calls with set_wake
  std::function<void()> wake;

  mutable std::mutex m;
  std::condition_variable cv; // the reader's room, the writer's work, flush's end, the reader's end
  // stdin
  bool reader_started = false;
  bool reader_done = false;     // the reader thread has returned
  bool reader_stopped = false;  // stop_reader (or shutdown) has run
  bool reader_detached = false; // it didn't return in time, and was left to finish on its own
  bool in_eof = false;
  bool stopping = false;
  std::deque<std::string> in_msgs;
  std::size_t in_bytes = 0;
  std::thread reader;
#if !defined(_WIN32)
  int wake_pipe[2] = {-1, -1};
#endif
  // stdout and stderr
  struct chunk {
    std::string bytes;
    bool escape = false; // write_escaped's: toward a terminal, escaped even with `raw`
  };
  struct output {
    std::deque<chunk> q;
    std::size_t bytes = 0; // queued, and being written
    bool gone = false;
    int error = 0;        // why, when it isn't that its reader left
    bool stuck = false;   // given up in a write
    terminal_escaper esc; // the writer's alone, as `carry`
#if defined(_WIN32)
    bool console = false; // a real one: WriteConsoleW
    std::string carry;    // a character cut across two writes to it
#endif
  } out[2];
#if defined(_WIN32)
  bool read_in_console = false; // a real one: ReadConsoleW
#endif
  int writing = -1; // the output the writer is in a write to
  std::uint64_t lost = 0;
  bool writer_stop = false;
  bool writer_done = false;     // the writer thread has returned
  bool writer_detached = false; // finish left it in a write it couldn't end
  bool all_written = true;      // what finish or shutdown returned
  // finish gave the output up: the writer writes nothing more.
  std::atomic<bool> abandoned{false};
  std::thread writer;
  bool shut = false;

  bool drained() const { // under m
    return std::all_of(std::begin(out), std::end(out),
                       [](const output &x) { return x.gone || x.bytes == 0; });
  }

  void notify_wake() {
    std::lock_guard<std::mutex> lock(wake_m);
    if (wake)
      wake();
  }

  int fd_of(int i) const { return i == 0 ? o.out_fd : o.err_fd; }

  ~shared() {
#if !defined(_WIN32)
    for (int &fd : wake_pipe)
      if (fd >= 0)
        ::close(fd);
#endif
  }
#else
  bool gone[2] = {false, false};
  std::uint64_t lost = 0;
  terminal_escaper esc[2];
#endif
};

#if CVC_STDIO_EDGE_THREADS
namespace {

#if !defined(_WIN32)
// Wait until `fd` has input (1) or the wake pipe was written (0). macOS can't poll a terminal,
// so it selects there; a descriptor select can't take is read without waiting (-1: just read).
int wait_readable(int fd, int wake_fd) {
#if defined(__APPLE__)
  if (fd >= FD_SETSIZE || wake_fd >= FD_SETSIZE)
    return -1;
  for (;;) {
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(fd, &rd);
    FD_SET(wake_fd, &rd);
    const int r = ::select(std::max(fd, wake_fd) + 1, &rd, nullptr, nullptr, nullptr);
    if (r < 0 && errno == EINTR)
      continue;
    if (r < 0)
      return -1;
    if (FD_ISSET(wake_fd, &rd))
      return 0;
    return 1;
  }
#else
  for (;;) {
    pollfd p[2] = {{fd, POLLIN, 0}, {wake_fd, POLLIN, 0}};
    const int r = ::poll(p, 2, -1);
    if (r < 0 && errno == EINTR)
      continue;
    if (r < 0)
      return -1;
    if (p[1].revents != 0)
      return 0;
    return 1; // POLLIN, POLLHUP or POLLERR: the read says which
  }
#endif
}
#endif

void reader_main(std::shared_ptr<stdio_edge::shared> s) {
  stdio_splitter split(s->o.stdin_bytes, s->o.chunk, s->in_console);
  std::string buf;
  std::vector<std::string> msgs;
#if defined(_WIN32)
  const HANDLE h = os_handle(s->o.in_fd);
  std::wstring held; // half of a surrogate pair a console's read cut
#endif
  for (;;) {
    std::size_t want = 0;
    {
      std::unique_lock<std::mutex> lock(s->m);
      // At most `room` bytes read ahead: what the pump hasn't taken, and the line not yet ended.
      // With nothing held for the program it always reads on, so a line longer than `room` (when
      // room is below the line maximum) still reaches its end or its cut.
      const std::size_t carried = split.held();
      s->cv.wait(lock, [&] {
        return s->stopping || s->in_bytes == 0 || s->in_bytes + carried < s->o.room;
      });
      if (s->stopping)
        break;
      const std::size_t ahead = s->in_bytes + carried;
      want = ahead < s->o.room ? s->o.room - ahead : 1;
    }
    buf.resize(want);
    std::size_t got = 0;
    bool end = false;
#if defined(_WIN32)
    if (s->read_in_console) {
      buf.clear();
      end = !read_console(h, held, buf, want); // Ctrl-Z is a line of its own (the splitter's)
      got = buf.size();
    } else {
      DWORD n = 0;
      if (h == INVALID_HANDLE_VALUE ||
          !ReadFile(h, buf.data(), static_cast<DWORD>(want), &n, nullptr))
        end = true; // EOF on a pipe (ERROR_BROKEN_PIPE), a cancel at shutdown, or an error
      else if (n == 0)
        end = true; // EOF on a file
      got = n;
    }
#else
    const int ready = wait_readable(s->o.in_fd, s->wake_pipe[0]);
    if (ready == 0)
      break; // shutdown
    const ssize_t n = ::read(s->o.in_fd, buf.data(), want);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
      if (errno != EINTR && ready < 0) {
        pollfd p{s->o.in_fd, POLLIN, 0};
        (void)::poll(&p, 1, 100); // a non-blocking descriptor select couldn't take
      }
      continue;
    }
    if (n <= 0)
      end = true; // EOF, or an error: the input has ended either way
    else
      got = static_cast<std::size_t>(n);
#endif
    msgs.clear();
    if (got > 0 && !split.feed(std::string_view(buf.data(), got), msgs))
      end = true; // a ^Z line on a console
    if (end)
      if (std::optional<std::string> last = split.finish())
        msgs.push_back(std::move(*last));
    {
      std::lock_guard<std::mutex> lock(s->m);
      if (s->stopping)
        break;
      for (std::string &m : msgs) {
        s->in_bytes += m.size();
        s->in_msgs.push_back(std::move(m));
      }
      if (end)
        s->in_eof = true;
    }
    if (!msgs.empty() || end)
      s->notify_wake();
    if (end)
      break;
  }
  {
    std::lock_guard<std::mutex> lock(s->m);
    s->reader_done = true;
  }
  s->cv.notify_all();
}

void writer_main(std::shared_ptr<stdio_edge::shared> s) {
#if !defined(_WIN32)
  // A write to a reader that left raises SIGPIPE at this thread: held here, taken back by
  // write_all, so a host that doesn't ignore it lives on (design 10, IO-9a's pattern).
  sigset_t pipe_set;
  sigemptyset(&pipe_set);
  sigaddset(&pipe_set, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &pipe_set, nullptr);
#endif
  // 0, or the error that ended the write (-1 where the system gave none).
  const auto put = [&s](int i, std::string_view data) {
    bool ok = false;
#if defined(_WIN32)
    if (s->out[i].console)
      ok = write_console(s->fd_of(i), s->out[i].carry, data, s->abandoned);
    else
#endif
      ok = write_all(s->fd_of(i), data, s->abandoned);
    const int error = ok ? 0 : last_error();
    return ok || error != 0 ? error : -1;
  };
  std::deque<stdio_edge::shared::chunk> chunks;
  for (;;) {
    int i = -1;
    std::string data;
    {
      std::unique_lock<std::mutex> lock(s->m);
      s->cv.wait(lock,
                 [&] { return s->writer_stop || !s->out[1].q.empty() || !s->out[0].q.empty(); });
      // stderr first: it is unbuffered (6.4), and a diagnostic shouldn't wait behind output.
      i = !s->out[1].q.empty() ? 1 : !s->out[0].q.empty() ? 0 : -1;
      if (i < 0)
        break; // stopping, and nothing is left
      // Everything queued, in one write (6.4's buffering: as soon as it is queued).
      chunks.swap(s->out[i].q);
      s->writing = i;
    }
    std::size_t taken = 0;
    stdio_edge::shared::output &o = s->out[i];
    for (stdio_edge::shared::chunk &c : chunks) {
      taken += c.bytes.size();
      if (!s->term[i]) {
        data += c.bytes;
      } else if (s->o.raw && !c.escape) {
        data += o.esc.finish(); // what an escaped message left held can't join a raw one
        data += c.bytes;
      } else {
        data += o.esc.feed(c.bytes);
      }
    }
    chunks.clear();
    const int error = put(i, data);
    {
      std::lock_guard<std::mutex> lock(s->m);
      if (s->abandoned.load())
        break; // finish has counted this as lost, and nothing waits for it
      s->writing = -1;
      o.bytes -= std::min(o.bytes, taken);
      if (error != 0 && !o.gone) {
        o.gone = true; // EPIPE: the consumer has left
        o.error = reader_left(error) ? 0 : error;
        s->lost += taken + o.bytes;
        o.q.clear();
        o.bytes = 0;
      }
    }
    s->cv.notify_all();
    s->notify_wake(); // room in the queue, or an output gone
  }
  // A CR or a cut sequence still held toward a terminal, escaped.
  for (int i = 0; i < 2; ++i) {
    bool gone = false;
    {
      std::lock_guard<std::mutex> lock(s->m);
      if (s->abandoned.load())
        break;
      gone = s->out[i].gone;
      s->writing = i;
    }
    if (!gone && s->out[i].esc.holding())
      (void)put(i, s->out[i].esc.finish());
  }
  {
    std::lock_guard<std::mutex> lock(s->m);
    s->writer_done = true;
  }
  s->cv.notify_all();
}

} // namespace
#endif

stdio_edge::stdio_edge(stdio_edge_options options) : s_(std::make_shared<shared>()) {
  s_->o = std::move(options);
  if (s_->o.chunk == 0)
    s_->o.chunk = kStdioCapacityBytes;
  if (s_->o.room == 0)
    s_->o.room = kStdioCapacityBytes;
  s_->term[0] = s_->o.out_terminal.value_or(fd_is_terminal(s_->o.out_fd));
  s_->term[1] = s_->o.err_terminal.value_or(fd_is_terminal(s_->o.err_fd));
#if CVC_STDIO_EDGE_THREADS
#if defined(_WIN32)
  s_->read_in_console = fd_is_console(s_->o.in_fd);
  s_->in_console = s_->o.in_console.value_or(s_->read_in_console);
  s_->out[0].console = fd_is_console(s_->o.out_fd);
  s_->out[1].console = fd_is_console(s_->o.err_fd);
  // What the C library still writes to a pipe or a file (a host's own lines) is binary too, so
  // LF stays LF there as in the edge's own writes (IO-Q4 (a)). A console keeps its mode.
  std::cout.flush();
  std::cerr.flush();
  std::fflush(stdout);
  std::fflush(stderr);
  for (const int fd : {s_->o.out_fd, s_->o.err_fd})
    if (!fd_is_console(fd) && os_handle(fd) != INVALID_HANDLE_VALUE)
      (void)_setmode(fd, _O_BINARY);
#else
  s_->in_console = s_->o.in_console.value_or(false);
  std::cout.flush();
  std::cerr.flush();
  std::fflush(stdout);
  std::fflush(stderr);
  if (::pipe(s_->wake_pipe) == 0) {
    // Above 0, 1 and 2, which pipe() gives out in a process started with one of them closed: the
    // reader would wait on its own wake pipe for stdin, or stdout's bytes go into it.
    for (int &fd : s_->wake_pipe) {
      const int high = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
      ::close(fd);
      fd = high;
    }
  }
  if (s_->wake_pipe[0] < 0 || s_->wake_pipe[1] < 0) {
    for (int &fd : s_->wake_pipe) {
      if (fd >= 0)
        ::close(fd);
      fd = -1;
    }
  }
#if defined(__NetBSD__) && !defined(F_SETNOSIGPIPE)
#error "NetBSD sends a pipe write's SIGPIPE to the whole process: the edge needs F_SETNOSIGPIPE"
#endif
#if defined(F_SETNOSIGPIPE)
  // macOS, NetBSD: a pipe write's SIGPIPE can go to another thread than the writer, past the
  // writer's mask, and kill the host. No SIGPIPE at all on stdout and stderr: a write to a
  // reader that left fails with EPIPE, as on Linux (IO-9a's process.cpp does the same). The flag
  // stays after the edge stops; FreeBSD and Linux have none, and the writer's mask holds it.
  for (const int fd : {s_->o.out_fd, s_->o.err_fd})
    if (fd >= 0)
      (void)::fcntl(fd, F_SETNOSIGPIPE, 1);
#endif
#endif
  s_->writer = std::thread(writer_main, s_);
#else
  s_->in_console = false;
#endif
}

stdio_edge::~stdio_edge() { shutdown(); }

const stdio_edge_options &stdio_edge::options() const noexcept { return s_->o; }

void stdio_edge::set_wake(std::function<void()> wake) {
#if CVC_STDIO_EDGE_THREADS
  std::lock_guard<std::mutex> lock(s_->wake_m);
  s_->wake = std::move(wake);
#else
  (void)wake;
#endif
}

void stdio_edge::start_reader() {
#if CVC_STDIO_EDGE_THREADS
  {
    std::lock_guard<std::mutex> lock(s_->m);
    if (s_->reader_started || s_->shut || s_->reader_stopped)
      return;
    s_->reader_started = true;
#if !defined(_WIN32)
    if (s_->wake_pipe[0] < 0) {
      // No wake pipe: the reader couldn't be stopped, so there is no input instead.
      s_->in_eof = true;
      s_->reader_done = true;
      return;
    }
#endif
  }
  s_->reader = std::thread(reader_main, s_);
#endif
}

bool stdio_edge::reader_started() const {
#if CVC_STDIO_EDGE_THREADS
  std::lock_guard<std::mutex> lock(s_->m);
  return s_->reader_started;
#else
  return true; // no input to read: it ends at once
#endif
}

std::size_t stdio_edge::take_input(std::deque<std::string> &out) {
#if CVC_STDIO_EDGE_THREADS
  std::size_t moved = 0;
  {
    std::lock_guard<std::mutex> lock(s_->m);
    moved = s_->in_msgs.size();
    for (std::string &m : s_->in_msgs)
      out.push_back(std::move(m));
    s_->in_msgs.clear();
    s_->in_bytes = 0;
  }
  if (moved > 0)
    s_->cv.notify_all(); // the reader reads ahead again
  return moved;
#else
  (void)out;
  return 0;
#endif
}

bool stdio_edge::input_ended() const {
#if CVC_STDIO_EDGE_THREADS
  std::lock_guard<std::mutex> lock(s_->m);
  return (s_->in_eof || s_->reader_stopped) && s_->in_msgs.empty();
#else
  return true;
#endif
}

std::size_t stdio_edge::input_held() const {
#if CVC_STDIO_EDGE_THREADS
  std::lock_guard<std::mutex> lock(s_->m);
  return s_->in_bytes;
#else
  return 0;
#endif
}

std::size_t stdio_edge::room(stdio_name n) const {
  if (n == stdio_name::in)
    return 0;
#if CVC_STDIO_EDGE_THREADS
  std::lock_guard<std::mutex> lock(s_->m);
  const shared::output &o = s_->out[index_of(n)];
  if (o.gone || o.bytes >= s_->o.room)
    return 0;
  return s_->o.room - o.bytes;
#else
  return s_->gone[index_of(n)] ? 0 : s_->o.room;
#endif
}

bool stdio_edge::write(stdio_name n, std::string_view bytes) { return queue(n, bytes, false); }

bool stdio_edge::write_escaped(stdio_name n, std::string_view bytes) {
  return queue(n, bytes, true);
}

bool stdio_edge::queue(stdio_name n, std::string_view bytes, bool escape) {
  if (n == stdio_name::in)
    return false;
  const int i = index_of(n);
#if CVC_STDIO_EDGE_THREADS
  {
    std::lock_guard<std::mutex> lock(s_->m);
    shared::output &o = s_->out[i];
    if (o.gone || s_->shut) {
      s_->lost += bytes.size();
      return false;
    }
    if (bytes.empty())
      return true;
    o.q.push_back({std::string(bytes), escape});
    o.bytes += bytes.size();
  }
  s_->cv.notify_all();
  return true;
#else
  if (s_->gone[i]) {
    s_->lost += bytes.size();
    return false;
  }
  const int fd = i == 0 ? s_->o.out_fd : s_->o.err_fd;
  const bool ok = s_->term[i] && (escape || !s_->o.raw)
                      ? write_all(fd, s_->esc[i].feed(bytes))
                      : write_all(fd, s_->esc[i].finish() + std::string(bytes));
  if (!ok) {
    s_->gone[i] = true;
    s_->lost += bytes.size();
  }
  return ok;
#endif
}

bool stdio_edge::writer_detached() const {
#if CVC_STDIO_EDGE_THREADS
  std::lock_guard<std::mutex> lock(s_->m);
  return s_->writer_detached && !s_->writer_done;
#else
  return false;
#endif
}

bool stdio_edge::gone(stdio_name n) const {
  if (n == stdio_name::in)
    return false;
#if CVC_STDIO_EDGE_THREADS
  std::lock_guard<std::mutex> lock(s_->m);
  return s_->out[index_of(n)].gone;
#else
  return s_->gone[index_of(n)];
#endif
}

std::string stdio_edge::write_error(stdio_name n) const {
#if CVC_STDIO_EDGE_THREADS
  if (n == stdio_name::in)
    return {};
  std::lock_guard<std::mutex> lock(s_->m);
  const int error = s_->out[index_of(n)].error;
  return error == 0 ? std::string() : std::error_code(error, std::system_category()).message();
#else
  (void)n;
  return {};
#endif
}

bool stdio_edge::stuck(stdio_name n) const {
#if CVC_STDIO_EDGE_THREADS
  if (n == stdio_name::in)
    return false;
  const int i = index_of(n);
  bool other = false;
  {
    std::lock_guard<std::mutex> lock(s_->m);
    if (s_->out[i].stuck)
      return true;
    other = s_->out[1 - i].stuck;
  }
  return other && same_output(s_->fd_of(0), s_->fd_of(1));
#else
  (void)n;
  return false;
#endif
}

void stdio_edge::drop_stuck() {
#if CVC_STDIO_EDGE_THREADS
  const bool drop[2] = {stuck(stdio_name::out), stuck(stdio_name::err)};
  const bool writing = writer_detached(); // it is still in its write
#if defined(_WIN32)
  if (writing)
    return; // to close the pipe would wait for that
#endif
  for (int i = 0; i < 2; ++i) {
    if (!drop[i])
      continue;
#if !defined(_WIN32)
    if (writing && close_waits(s_->fd_of(i)))
      continue;
#endif
    to_null(s_->fd_of(i));
    std::lock_guard<std::mutex> lock(s_->m);
    s_->out[i].stuck = false; // once
  }
#endif
}

std::size_t stdio_edge::queued(stdio_name n) const {
  if (n == stdio_name::in)
    return 0;
#if CVC_STDIO_EDGE_THREADS
  std::lock_guard<std::mutex> lock(s_->m);
  return s_->out[index_of(n)].bytes;
#else
  return 0;
#endif
}

bool stdio_edge::terminal(stdio_name n) const {
  return n != stdio_name::in && s_->term[index_of(n)];
}

std::uint64_t stdio_edge::lost_bytes() const {
#if CVC_STDIO_EDGE_THREADS
  std::lock_guard<std::mutex> lock(s_->m);
#endif
  return s_->lost;
}

void stdio_edge::flush() {
#if CVC_STDIO_EDGE_THREADS
  std::unique_lock<std::mutex> lock(s_->m);
  s_->cv.wait(lock, [&] { return s_->drained(); });
#endif
}

void stdio_edge::shutdown() { (void)end(std::nullopt); }

bool stdio_edge::finish(std::chrono::milliseconds limit) { return end(limit); }

bool stdio_edge::end(std::optional<std::chrono::milliseconds> limit) {
#if CVC_STDIO_EDGE_THREADS
  const auto until = std::chrono::steady_clock::now() + limit.value_or(std::chrono::hours(0));
  {
    std::unique_lock<std::mutex> lock(s_->m);
    if (s_->shut)
      return s_->all_written;
    if (!limit)
      s_->cv.wait(lock, [&] { return s_->drained(); });
    else
      s_->all_written = s_->cv.wait_until(lock, until, [&] { return s_->drained(); });
  }
  set_wake(nullptr); // from here no thread calls the host
  {
    std::lock_guard<std::mutex> lock(s_->m);
    s_->shut = true;
    s_->stopping = true;
    s_->writer_stop = true;
    if (!s_->all_written)
      give_up();
  }
  s_->cv.notify_all();
  if (s_->writer.joinable()) {
    if (limit && !writer_ends(until)) {
      s_->writer.detach(); // it holds only `shared`, and writes nothing more
      std::lock_guard<std::mutex> lock(s_->m);
      s_->writer_detached = true;
    } else {
      s_->writer.join();
    }
  }
  stop_reader();
  std::lock_guard<std::mutex> lock(s_->m);
  return s_->all_written;
#else
  (void)limit;
  // No writer thread: what the escaper holds toward a terminal (a CR, a cut sequence) goes now.
  for (int i = 0; i < 2; ++i)
    if (s_->term[i] && !s_->gone[i] && s_->esc[i].holding())
      (void)write_all(i == 0 ? s_->o.out_fd : s_->o.err_fd, s_->esc[i].finish());
  return true;
#endif
}

#if CVC_STDIO_EDGE_THREADS
// Under the lock: the output isn't waited for any more. What is queued, and what is in a write
// that hasn't ended, is lost.
void stdio_edge::give_up() {
  s_->all_written = false;
  s_->abandoned.store(true);
  if (s_->writing >= 0)
    s_->out[s_->writing].stuck = true;
  for (shared::output &o : s_->out) {
    if (!o.gone)
      s_->lost += o.bytes;
    o.q.clear();
    o.bytes = 0;
  }
}

// Whether the writer, told to stop, has returned: by `until` when nothing was given up (what an
// escaper held is still to write), else a moment after its write was cancelled, where it can be.
bool stdio_edge::writer_ends(std::chrono::steady_clock::time_point until) {
  using namespace std::chrono_literals;
  std::unique_lock<std::mutex> lock(s_->m);
  const auto done = [&] { return s_->writer_done; };
  if (!s_->abandoned.load()) {
    if (s_->cv.wait_until(lock, std::max(until, std::chrono::steady_clock::now() + 100ms), done))
      return true;
    give_up();
  }
#if defined(_WIN32)
  // A write in progress is cancelled; one about to start is caught by the next try.
  const HANDLE thread = static_cast<HANDLE>(s_->writer.native_handle());
  for (int tries = 0; tries < 50 && !s_->writer_done; ++tries) {
    lock.unlock();
    CancelSynchronousIo(thread);
    lock.lock();
    s_->cv.wait_for(lock, 10ms, done);
  }
  return s_->writer_done;
#else
  return s_->cv.wait_for(lock, 50ms, done); // nothing ends a blocked write but its reader
#endif
}
#endif

void stdio_edge::stop_reader() {
#if CVC_STDIO_EDGE_THREADS
  {
    std::lock_guard<std::mutex> lock(s_->m);
    if (s_->reader_stopped)
      return;
    s_->reader_stopped = true;
    s_->stopping = true;
    s_->in_msgs.clear(); // read and never taken: no program reads it now
    s_->in_bytes = 0;
  }
  s_->cv.notify_all();
  if (s_->reader.joinable()) {
#if defined(_WIN32)
    // A ReadFile in progress is cancelled; one about to start is caught by the next try. A read
    // that can't be cancelled is left to finish on its own, holding only `shared`.
    const HANDLE thread = static_cast<HANDLE>(s_->reader.native_handle());
    std::unique_lock<std::mutex> lock(s_->m);
    for (int tries = 0; tries < 100 && !s_->reader_done; ++tries) {
      lock.unlock();
      CancelSynchronousIo(thread);
      lock.lock();
      s_->cv.wait_for(lock, std::chrono::milliseconds(10), [&] { return s_->reader_done; });
    }
    const bool done = s_->reader_done;
    lock.unlock();
#else
    if (s_->wake_pipe[1] >= 0) {
      const char x = 'x';
      (void)!::write(s_->wake_pipe[1], &x, 1);
    }
    std::unique_lock<std::mutex> lock(s_->m);
    s_->cv.wait_for(lock, std::chrono::seconds(1), [&] { return s_->reader_done; });
    const bool done = s_->reader_done;
    lock.unlock();
#endif
    if (done) {
      s_->reader.join();
    } else {
      s_->reader.detach();
      std::lock_guard<std::mutex> relock(s_->m);
      s_->reader_detached = true;
    }
  }
#endif
}

bool stdio_edge::reader_detached() const {
#if CVC_STDIO_EDGE_THREADS
  std::lock_guard<std::mutex> lock(s_->m);
  return s_->reader_detached;
#else
  return false;
#endif
}

// ---------------------------------------------------------------------------
// stdio_driver and run_with_stdio: the scheduler's thread
// ---------------------------------------------------------------------------

stdio_sink stdio_edge_sink(stdio_edge &edge, stdio_edge_sink_options options) {
  stdio_sink sink;
  if (options.drop_when_gone) {
    // Any amount once it has gone, which write() drops: its senders never wait, nor hear of it.
    sink.room = [&edge](stdio_name n) {
      return edge.gone(n) ? std::numeric_limits<std::size_t>::max() : edge.room(n);
    };
  } else {
    sink.room = [&edge](stdio_name n) { return edge.room(n); };
    sink.gone = [&edge](stdio_name n) { return edge.gone(n); };
  }
  sink.write = [&edge, o = std::move(options)](stdio_name n, const value_t &msg) {
    if (o.own_scope || o.mounted) {
      const std::optional<std::string> from = stdio_scope(msg);
      if (o.mounted || !from || *from != *o.own_scope) {
        std::string label = o.label ? o.label(from.value_or(std::string())) : from.value_or("");
        if (label.empty())
          label = "?";
        edge.write_escaped(n, label_stdio_lines(stdio_label(label), stdio_payload(msg)));
        return;
      }
    }
    edge.write(n, stdio_payload(msg));
  };
  return sink;
}

stdio_driver::stdio_driver(scheduler_base &sched, stdio_pump &pump, stdio_sink out, stdio_edge *in)
    : sched_(sched), pump_(pump), out_(std::move(out)), in_(in),
      in_closed_(in == nullptr || pump.keys().in.empty()) {}

// An output whose consumer has left: its channel closes `gone`, so a print parked there and every
// later one raises (IO-Q2 (a)), and what it still queued is counted as lost.
bool stdio_driver::close_gone(stdio_name n, int i) {
  out_closed_[i] = true;
  pump_.close_out(n, "gone",
                  n == stdio_name::out ? "the reader of stdout has gone"
                                       : "the reader of stderr has gone");
  pump_.note_lost(pump_.drain(n, std::numeric_limits<std::size_t>::max()).size());
  return true;
}

bool stdio_driver::drain(stdio_name n) {
  if (n == stdio_name::in)
    return false;
  const int i = index_of(n);
  if (out_closed_[i]) {
    // Sent before the close took: nowhere to go.
    const std::size_t rest = pump_.drain(n, std::numeric_limits<std::size_t>::max()).size();
    pump_.note_lost(rest);
    return rest > 0;
  }
  if (out_.gone && out_.gone(n))
    return close_gone(n, i);
  bool moved = false;
  while (pump_.pending(n)) {
    const std::size_t room = out_.room ? out_.room(n) : std::numeric_limits<std::size_t>::max();
    if (room == 0)
      break; // the sink is full: the channel stays full, and its printers park
    for (const value_t &m : pump_.drain(n, room))
      out_.write(n, m);
    moved = true;
  }
  return moved;
}

bool stdio_driver::output_waits() const {
  for (const stdio_name n : {stdio_name::out, stdio_name::err})
    if (!out_closed_[index_of(n)] && pump_.pending(n) && !(out_.gone && out_.gone(n)))
      return true;
  return false;
}

bool stdio_driver::see_close() {
  // A program closed its stdin: nothing more is read, so the reader stops, and a terminal's lines
  // stay the shell's. The edge doesn't own in_fd, so it stays open: a pipe's writer waits once
  // the pipe is full and gets EPIPE only when the process exits, as with a program that stops
  // reading without close(0). A caller that owns fd 0 (cvc exec) can close it after stop_reader.
  if (in_ == nullptr || in_refused_ || pump_.keys().in.empty())
    return false;
  const channel_end *const end = sched_.channel_closed(pump_.key(stdio_name::in));
  if (!end || (in_closed_ && !end->again)) // open, or closed here, at the input's end
    return false;
  in_closed_ = in_refused_ = true;
  held_.clear();
  in_->stop_reader();
  return true;
}

bool stdio_driver::pass() {
  bool moved = see_close();
  // stdin: the reader starts at a program's first use, and what it read is fed while stdin takes
  // it, so nothing is posted into a full channel (IO-1 drops those).
  if (!in_closed_) {
    bool reads = in_->reader_started();
    if (!reads && pump_.stdin_used()) {
      in_->start_reader(); // nothing once it was stopped: the input has ended then
      reads = true;
    }
    if (reads) {
      if (held_.empty()) {
        std::deque<std::string> got;
        if (in_->take_input(got) > 0) {
          const bool bytes = in_->options().stdin_bytes;
          for (std::string &m : got)
            held_.push_back(bytes ? make_bytes(std::move(m)) : value_t(std::move(m)));
          moved = true;
        }
      }
      if (!held_.empty() && pump_.feed(held_) > 0)
        moved = true;
      if (held_.empty() && in_->input_ended()) {
        pump_.end_stdin();
        in_closed_ = true;
        moved = true;
      }
    }
  }
  moved = drain(stdio_name::out) || moved;
  moved = drain(stdio_name::err) || moved;
  return moved;
}

std::deque<value_t> stdio_driver::take_unread() {
  std::deque<value_t> all;
  (void)see_close();
  if (!pump_.keys().in.empty())
    while (std::optional<value_t> m = sched_.pop_pending_message(pump_.keys().in))
      all.push_back(std::move(*m));
  std::move(held_.begin(), held_.end(), std::back_inserter(all));
  held_.clear();
  if (in_refused_)
    all.clear(); // what it had been fed is its own
  return all;
}

void stdio_driver::put_unread(std::deque<value_t> messages) {
  std::move(held_.begin(), held_.end(), std::back_inserter(messages));
  held_ = std::move(messages);
}

std::uint64_t run_bounded_with_stdio(scheduler &sched, stdio_driver &io, std::uint64_t max_steps,
                                     double max_seconds) {
  using clock = std::chrono::steady_clock;
  constexpr std::uint64_t kSliceSteps = 20000;
  constexpr double kIdleStepSeconds = 100e-9; // as scheduler::idle_wait counts a wait in steps
  time_budget budget(max_seconds);
  std::uint64_t taken = 0, spent = 0; // steps, and those with what the waits came to
  std::uint64_t slice = kSliceSteps;
  for (;;) {
    io.pass();
    while (io.output_waits()) { // a full sink: its consumer's time, not the programs'
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      io.pass();
    }
    if (spent >= max_steps || budget.remaining() <= 0.0 || !sched.has_runnable())
      return taken;
    const std::uint64_t t = sched.run_slice(std::min(slice, max_steps - spent), spent, budget);
    taken += t;
    if (t > 0) {
      slice = kSliceSteps;
      continue;
    }
    // Everything waits, for longer than a slice. Only a deadline ends a wait here, a sleep's or a
    // timed wait's: nothing sends to this scheduler from outside. So the next slice covers it,
    // unless one of the run's bounds comes first: then that slice took no step either.
    const std::optional<clock::time_point> next = sched.next_deadline();
    if (!next || slice > kSliceSteps)
      return taken;
    const double wait = std::chrono::duration<double>(*next - clock::now()).count();
    slice += 1 + static_cast<std::uint64_t>(std::clamp(wait, 0.0, 1e9) / kIdleStepSeconds);
  }
}

std::uint64_t run_with_stdio(scheduler &sched, stdio_pump &pump, stdio_edge &edge,
                             stdio_run_stats *stats, const std::function<bool()> &may_end) {
  constexpr std::uint64_t kSliceSteps = 20000;
  constexpr double kIdleWait = 0.05;
  // The edge's threads wake this loop by posting a query that ends the run it is in (or the next
  // one, at its top). At most one waits at a time: the flag is cleared before each pump pass, so
  // anything after the pass looked posts again. A query applied once this call has returned does
  // nothing, so a later run of the scheduler is never stopped by one left queued.
  struct wake_state {
    std::atomic<bool> posted{false};
    std::atomic<bool> live{true};
  };
  auto ws = std::make_shared<wake_state>();
  edge.set_wake([&sched, ws] {
    if (ws->posted.exchange(true))
      return;
    control_cmd c;
    c.what = control_cmd::kind::query;
    c.query = [ws](scheduler_base &s) {
      if (ws->live.load())
        static_cast<scheduler &>(s).stop();
    };
    sched.post_control(0, std::move(c));
  });
  struct unwake {
    stdio_edge &e;
    wake_state &ws;
    ~unwake() {
      e.set_wake(nullptr);
      ws.live.store(false);
    }
  } unwake_on_exit{edge, *ws};
  stdio_run_stats counted;
  stdio_run_stats &st = stats ? *stats : counted;
  st = {};

  stdio_driver loop(sched, pump, stdio_edge_sink(edge), &edge);
  std::uint64_t taken = 0;
  bool waited_out = false; // the last wait ran its whole bound with no wake
  for (;;) {
    ws->posted.store(false);
    const bool moved = loop.pass();
    if (waited_out && moved)
      ++st.stalls; // work was waiting, and nothing woke the loop for it
    waited_out = false;
    if (!sched.has_runnable())
      break;
    // A bounded slice returns at once when nothing is ready, so the pump runs after it.
    const std::uint64_t t = sched.run_steps(kSliceSteps, std::nullopt);
    taken += t;
    // A wake since the pass looked (the slice may have taken its query) is work for the pump.
    if (t > 0 || moved || ws->posted.load())
      continue;
    // Nothing moved, and no sleeper or timed wait has a deadline to come: only processes waiting
    // with no time limit are left, which only the edge or another thread's post can wake. The
    // host may end the run here (may_end), and stdout and stderr are drained below as at any end.
    const auto next = sched.next_deadline();
    if (!next && may_end && may_end())
      break;
    // Wait in the scheduler for a post (the edge's wake, a kernel's, a lock grant's), the next
    // sleeper's deadline, or 50 ms, whichever is first. Only a process a post woke can run inside
    // the wait and fill stdout there; the 50 ms bound its stall.
    double wait = kIdleWait;
    if (next)
      wait = std::clamp(
          std::chrono::duration<double>(*next - std::chrono::steady_clock::now()).count(), 0.0,
          kIdleWait);
    if (wait > 0) {
      ++st.idle_waits;
      const auto t0 = std::chrono::steady_clock::now();
      const std::uint64_t in_wait = sched.run_steps(std::nullopt, wait);
      taken += in_wait;
      // Its whole bound, with no wake, no step and no deadline to end it: if the next pass finds
      // work, nothing woke the loop for it (a stall, which the edge's wakes are there to
      // prevent: a full buffer, or a line read, costs no 50 ms poll).
      waited_out =
          in_wait == 0 && wait >= kIdleWait && !ws->posted.load() &&
          std::chrono::steady_clock::now() - t0 >= std::chrono::duration<double>(kIdleWait);
    }
  }
  // Every process has ended: what stdout and stderr hold goes out, however long the consumer
  // takes (IO-Q5 (a)).
  for (;;) {
    loop.drain(stdio_name::out);
    loop.drain(stdio_name::err);
    if (!loop.output_waits())
      break;
    edge.flush();
  }
  edge.flush();
  st.steps = taken;
  return taken;
}

} // namespace cvc::state_exec
