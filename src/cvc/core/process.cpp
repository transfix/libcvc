// cvc::process — see inc/cvc/core/process.h.
//
// run() is SH17a's launcher (src/cvc/ariadne/sandbox_process.cpp, spawn()), copied rather than
// shared: that file is under several open changes (docs/roadmap/ARIADNE_STDIO.md 5.10). What it
// keeps of it: on Windows the three pipes inherited only through the handle list, a suspended start
// assigned to a job that kills on close, and the clean Unicode environment block; on POSIX the
// child ends moved above 2 and close-on-exec, fork, setsid, a cleared signal mask, dup2 onto 0-2,
// the report pipe at 3 and the rest closed from 4 (SH17a's order). Two of those are Linux's alone:
// PR_SET_PDEATHSIG (FreeBSD has procctl's PROC_PDEATHSIG_CTL; macOS, OpenBSD, NetBSD and Haiku
// have nothing) and close_range (the BSDs have closefrom; macOS and Haiku a loop). What it adds:
// the program's own path and arguments, its output read and capped, a timeout, and SIGTERM before
// SIGKILL. Which call each POSIX system takes: docs/roadmap/ARIADNE_STDIO.md 6.5.1.
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <cvc/core/process.h>
#include <stdexcept>

#if defined(__EMSCRIPTEN__) || defined(__wasi__)
// No processes to find or start (the browser; wasip1 has no process API).
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <initializer_list>
#include <thread>
#include <windows.h>
#else
#include <cerrno>
#include <climits>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(__FreeBSD__) || defined(__NetBSD__)
#include <sys/sysctl.h>
#if defined(__FreeBSD__)
#include <sys/procctl.h> // PROC_PDEATHSIG_CTL (11.2)
#endif
#elif defined(__OpenBSD__)
#include <cstdlib>
#include <sys/sysctl.h>
#elif defined(__HAIKU__)
#include <image.h>
#endif
extern char **environ;
#endif

namespace cvc {
namespace process {

namespace fs = std::filesystem;

fs::path self_path() {
#if defined(__EMSCRIPTEN__) || defined(__wasi__)
  return {};
#elif defined(_WIN32)
  std::wstring buf(32768, L'\0');
  const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
  if (n == 0 || n >= buf.size())
    return {};
  buf.resize(n);
  return fs::path(buf);
#elif defined(__APPLE__)
  char buf[PATH_MAX];
  uint32_t size = sizeof buf;
  if (_NSGetExecutablePath(buf, &size) != 0)
    return {};
  std::error_code ec;
  const fs::path p = fs::canonical(buf, ec);
  return ec ? fs::path(buf) : p;
#elif defined(__FreeBSD__)
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1};
  char buf[PATH_MAX];
  size_t size = sizeof buf;
  if (sysctl(mib, 4, buf, &size, nullptr, 0) != 0)
    return {};
  return fs::path(buf);
#elif defined(__NetBSD__)
  // kern.proc_args.<self>.pathname; procfs (/proc/curproc/exe) is not always mounted.
  int mib[4] = {CTL_KERN, KERN_PROC_ARGS, -1, KERN_PROC_PATHNAME};
  char buf[PATH_MAX];
  size_t size = sizeof buf;
  if (sysctl(mib, 4, buf, &size, nullptr, 0) == 0 && size > 1)
    return fs::path(buf);
  std::error_code ec;
  const fs::path p = fs::read_symlink("/proc/curproc/exe", ec);
  return ec ? fs::path() : p;
#elif defined(__OpenBSD__)
  // OpenBSD has no procfs and no sysctl for a process's file, only its argv: argv[0] as the
  // program was started, which is a path (absolute, or relative to the directory it started in)
  // or a name looked up on PATH. Resolved the way the shell did, as long as nothing moved since.
  int mib[4] = {CTL_KERN, KERN_PROC_ARGS, static_cast<int>(getpid()), KERN_PROC_ARGV};
  size_t size = 0;
  if (sysctl(mib, 4, nullptr, &size, nullptr, 0) != 0 || size == 0)
    return {};
  std::vector<char> buf(size);
  if (sysctl(mib, 4, buf.data(), &size, nullptr, 0) != 0)
    return {};
  char **argv = reinterpret_cast<char **>(buf.data());
  if (argv[0] == nullptr || argv[0][0] == '\0')
    return {};
  const std::string arg0 = argv[0];
  std::error_code ec;
  if (arg0.find('/') != std::string::npos) {
    const fs::path p = fs::canonical(arg0, ec);
    return ec ? fs::path() : p;
  }
  const char *path_env = std::getenv("PATH");
  std::string dirs = path_env != nullptr ? path_env : "/usr/bin:/bin:/usr/sbin:/sbin";
  size_t start = 0;
  while (start <= dirs.size()) {
    const size_t end = std::min(dirs.find(':', start), dirs.size());
    const std::string dir = dirs.substr(start, end - start);
    const fs::path candidate = fs::path(dir.empty() ? "." : dir) / arg0;
    if (access(candidate.c_str(), X_OK) == 0) {
      const fs::path p = fs::canonical(candidate, ec);
      if (!ec)
        return p;
    }
    start = end + 1;
  }
  return {};
#elif defined(__HAIKU__)
  image_info info;
  int32 cookie = 0;
  while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
    if (info.type == B_APP_IMAGE)
      return fs::path(info.name);
  }
  return {};
#else
  std::error_code ec;
  for (const char *link : {"/proc/self/exe", "/proc/curproc/exe"}) {
    const fs::path p = fs::read_symlink(link, ec);
    if (!ec)
      return p;
  }
  return {};
#endif
}

std::string path_utf8(const fs::path &path) {
  const std::u8string u8 = path.u8string();
  return std::string(u8.begin(), u8.end());
}

fs::path utf8_path(std::string_view utf8) {
  return fs::path(std::u8string(utf8.begin(), utf8.end()));
}

// ---- Windows command lines (every platform) --------------------------------------------------

std::string quote_windows_arg(std::string_view a) {
  if (!a.empty() && a.find_first_of(" \t\n\v\"") == std::string_view::npos)
    return std::string(a);
  std::string out = "\"";
  for (std::size_t i = 0;; ++i) {
    std::size_t slashes = 0;
    while (i < a.size() && a[i] == '\\') {
      ++i;
      ++slashes;
    }
    if (i == a.size()) {
      out.append(slashes * 2, '\\'); // before the closing quote: each one doubled
      break;
    }
    if (a[i] == '"') {
      out.append(slashes * 2 + 1, '\\');
      out.push_back('"');
    } else {
      out.append(slashes, '\\');
      out.push_back(a[i]);
    }
  }
  out.push_back('"');
  return out;
}

std::string windows_command_line(const std::string &program, const std::vector<std::string> &args) {
  if (program.find('\0') != std::string::npos || program.find('"') != std::string::npos)
    throw std::invalid_argument("a program's path may hold no NUL and no '\"'");
  std::string line = "\"" + program + "\"";
  for (const std::string &a : args) {
    if (a.find('\0') != std::string::npos)
      throw std::invalid_argument("an argument may hold no NUL");
    line += ' ';
    line += quote_windows_arg(a);
  }
  return line;
}

std::vector<std::string> split_windows_command_line(std::string_view s) {
  std::vector<std::string> out;
  std::size_t i = 0;
  const auto blank = [&s](std::size_t k) { return k < s.size() && (s[k] == ' ' || s[k] == '\t'); };
  // argv[0]: to the next '"' when it starts with one; else to the next space or control
  // character, which ends it and is dropped. No escapes.
  {
    std::string arg0;
    if (i < s.size() && s[i] == '"') {
      ++i;
      while (i < s.size() && s[i] != '"')
        arg0.push_back(s[i++]);
      if (i < s.size())
        ++i; // the closing quote; what follows it starts the next argument
    } else {
      while (i < s.size() && static_cast<unsigned char>(s[i]) > ' ')
        arg0.push_back(s[i++]);
      if (i < s.size())
        ++i;
    }
    out.push_back(std::move(arg0));
  }
  while (blank(i))
    ++i;
  if (i >= s.size())
    return out;
  std::string arg;
  int quotes = 0;          // 1 inside quotes; a run of '"' counts on from it
  std::size_t slashes = 0; // the backslashes just before
  while (i < s.size()) {
    const char c = s[i];
    if (quotes == 0 && blank(i)) {
      out.push_back(std::move(arg));
      arg.clear();
      slashes = 0;
      while (blank(i))
        ++i;
      if (i >= s.size())
        return out;
      continue;
    }
    if (c == '\\') {
      arg.push_back(c);
      ++slashes;
      ++i;
      continue;
    }
    if (c == '"') {
      if (slashes % 2 == 0) {
        arg.resize(arg.size() - slashes / 2); // 2n: n of them, and the '"' quotes
        ++quotes;
      } else {
        arg.resize(arg.size() - slashes / 2 - 1); // 2n+1: n of them and a literal '"'
        arg.push_back('"');
      }
      slashes = 0;
      ++i;
      // A run of '"': every third one, counting the quote that opened, is a literal '"'.
      while (i < s.size() && s[i] == '"') {
        if (++quotes == 3) {
          arg.push_back('"');
          quotes = 0;
        }
        ++i;
      }
      if (quotes == 2)
        quotes = 0;
      continue;
    }
    arg.push_back(c);
    slashes = 0;
    ++i;
  }
  out.push_back(std::move(arg));
  return out;
}

std::vector<std::string> split_crt_command_line(std::string_view s) {
  std::vector<std::string> out;
  std::size_t i = 0;
  const auto blank = [&s](std::size_t k) { return k < s.size() && (s[k] == ' ' || s[k] == '\t'); };
  // argv[0]: each '"' opens or closes quoting and is dropped; a space or tab outside quotes ends
  // it. No escapes.
  std::string arg;
  bool quoted = false;
  while (i < s.size() && (quoted || !blank(i))) {
    if (s[i] == '"')
      quoted = !quoted;
    else
      arg.push_back(s[i]);
    ++i;
  }
  out.push_back(arg);
  quoted = false;
  for (;;) {
    while (blank(i))
      ++i;
    if (i >= s.size())
      return out;
    arg.clear();
    for (;;) {
      bool copy = true;
      std::size_t slashes = 0;
      while (i < s.size() && s[i] == '\\') {
        ++slashes;
        ++i;
      }
      if (i < s.size() && s[i] == '"') {
        if (slashes % 2 == 0) { // 2n: n of them, and the '"' quotes (or, doubled inside, is one)
          if (quoted && i + 1 < s.size() && s[i + 1] == '"')
            ++i;
          else {
            copy = false;
            quoted = !quoted;
          }
        }
        slashes /= 2; // 2n+1: n of them and a literal '"'
      }
      arg.append(slashes, '\\');
      if (i >= s.size() || (!quoted && blank(i)))
        break;
      if (copy)
        arg.push_back(s[i]);
      ++i;
    }
    out.push_back(arg);
  }
}

bool is_windows_batch_file(const fs::path &path) {
  std::string name = path_utf8(path.filename());
  while (!name.empty() && (name.back() == '.' || name.back() == ' '))
    name.pop_back();
  const std::size_t dot = name.rfind('.');
  if (dot == std::string::npos)
    return false;
  std::string ext = name.substr(dot + 1);
  for (char &c : ext)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return ext == "bat" || ext == "cmd";
}

#if defined(_WIN32)
namespace {
// The code pages a narrow program may read in: this process's, and the system's, which a program
// without a UTF-8 manifest has whatever this process has. 0 for none.
std::array<UINT, 2> narrow_pages() {
  std::array<UINT, 2> pages = {GetACP(), 0};
  DWORD system = 0;
  if (GetLocaleInfoEx(LOCALE_NAME_SYSTEM_DEFAULT,
                      LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER,
                      reinterpret_cast<LPWSTR>(&system), sizeof system / sizeof(wchar_t)) > 0 &&
      system != pages[0])
    pages[1] = system;
  return pages;
}

std::wstring wide_from(UINT page, std::string_view s) {
  const int n = MultiByteToWideChar(page, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<std::size_t>(n > 0 ? n : 0), L'\0');
  if (n > 0)
    MultiByteToWideChar(page, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

std::string narrow_from(UINT page, std::wstring_view w) {
  const int n = WideCharToMultiByte(page, 0, w.data(), static_cast<int>(w.size()), nullptr, 0,
                                    nullptr, nullptr);
  std::string s(static_cast<std::size_t>(n > 0 ? n : 0), '\0');
  if (n > 0)
    WideCharToMultiByte(page, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr,
                        nullptr);
  return s;
}
} // namespace
#endif

std::vector<std::string> narrow_readings(std::string_view arg) {
  std::vector<std::string> out;
#if defined(_WIN32)
  const std::wstring w = wide_from(CP_UTF8, arg);
  for (const UINT page : narrow_pages())
    if (page != 0 && page != CP_UTF8)
      out.push_back(narrow_from(CP_UTF8, wide_from(page, narrow_from(page, w))));
#else
  (void)arg;
#endif
  return out;
}

char32_t best_fit_ascii(std::string_view arg) {
#if defined(_WIN32)
  if (arg.empty())
    return 0;
  const std::wstring w = wide_from(CP_UTF8, arg);
  if (w.empty())
    return 0;
  const std::array<UINT, 2> pages = narrow_pages();
  for (std::size_t i = 0; i < w.size();) {
    const bool pair = IS_HIGH_SURROGATE(w[i]) && i + 1 < w.size() && IS_LOW_SURROGATE(w[i + 1]);
    const int units = pair ? 2 : 1;
    const char32_t cp = pair ? 0x10000 + ((static_cast<char32_t>(w[i]) - 0xD800) << 10) +
                                   (static_cast<char32_t>(w[i + 1]) - 0xDC00)
                             : static_cast<char32_t>(w[i]);
    if (cp >= 0x80)
      for (const UINT page : pages) {
        if (page == 0 || page == CP_UTF8)
          continue;
        char out[8];
        const int bytes =
            WideCharToMultiByte(page, 0, w.data() + i, units, out, sizeof out, nullptr, nullptr);
        if (bytes != 1)
          continue; // two bytes (a DBCS code page) or none: not one ASCII character
        const unsigned char c = static_cast<unsigned char>(out[0]);
        const bool alnum = (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
        if (c < 0x80 && c != '?' && !alnum)
          return cp;
      }
    i += static_cast<std::size_t>(units);
  }
  return 0;
#else
  (void)arg;
  return 0;
#endif
}

// ---- finding a program -------------------------------------------------------------------------

fs::path find_program(const std::string &name, const std::string &path_list) {
  if (name.empty() || name.find('\0') != std::string::npos)
    return {};
  std::error_code ec;
  const fs::path given = utf8_path(name);
  const auto regular = [&ec](const fs::path &p) { return fs::is_regular_file(p, ec) && !ec; };
  if (given.is_absolute())
    return regular(given) ? given.lexically_normal() : fs::path();
  if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos)
    return {}; // relative with a folder: it would depend on the working folder
#if defined(_WIN32)
  const char sep = ';';
#else
  const char sep = ':';
#endif
  std::size_t start = 0;
  while (start <= path_list.size()) {
    const std::size_t end = std::min(path_list.find(sep, start), path_list.size());
    const std::string dir = path_list.substr(start, end - start);
    start = end + 1;
    if (dir.empty() || !utf8_path(dir).is_absolute())
      continue; // an empty or relative entry would be the working folder: never searched
#if defined(_WIN32)
    for (const char *ext : {"", ".exe", ".com"}) {
      const fs::path candidate = utf8_path(dir) / utf8_path(name + ext);
      if (regular(candidate))
        return candidate.lexically_normal();
    }
#elif defined(__EMSCRIPTEN__) || defined(__wasi__)
    (void)dir;
#else
    const fs::path candidate = utf8_path(dir) / utf8_path(name);
    if (regular(candidate) && access(candidate.c_str(), X_OK) == 0)
      return candidate.lexically_normal();
#endif
  }
  return {};
}

// ---- running a program -------------------------------------------------------------------------

namespace {

using steady = std::chrono::steady_clock;

double ms_since(steady::time_point t0) {
  return std::chrono::duration<double, std::milli>(steady::now() - t0).count();
}

// Keep up to `cap` bytes of what a stream brings; past it, count it as cut.
void keep(std::string &into, bool &truncated, const char *data, std::size_t n, std::size_t cap) {
  if (into.size() < cap) {
    const std::size_t room = cap - into.size();
    into.append(data, std::min(room, n));
    if (n > room)
      truncated = true;
  } else if (n > 0) {
    truncated = true;
  }
}

} // namespace

#if defined(__EMSCRIPTEN__) || defined(__wasi__)

bool can_run() { return false; }

RunResult run(const RunRequest &, const std::function<bool()> &,
              const std::function<void(long long)> &) {
  RunResult r;
  r.error = "this build cannot run programs";
  return r;
}

bool spawn_detached(const std::vector<std::string> &) { return false; }

#elif defined(_WIN32)

namespace {

std::wstring widen(const std::string &s) {
  if (s.empty())
    return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

// The system's message for `e`, in UTF-8 (FormatMessageW: the A form gives the ANSI code page).
std::string win_error(DWORD e) {
  wchar_t *msg = nullptr;
  const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                     FORMAT_MESSAGE_IGNORE_INSERTS,
                                 nullptr, e, 0, reinterpret_cast<wchar_t *>(&msg), 0, nullptr);
  std::string s;
  if (n && msg) {
    const int m =
        WideCharToMultiByte(CP_UTF8, 0, msg, static_cast<int>(n), nullptr, 0, nullptr, nullptr);
    s.resize(static_cast<std::size_t>(m > 0 ? m : 0));
    if (m > 0)
      WideCharToMultiByte(CP_UTF8, 0, msg, static_cast<int>(n), s.data(), m, nullptr, nullptr);
  }
  if (s.empty())
    s = "error " + std::to_string(e);
  if (msg)
    LocalFree(msg);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == '.'))
    s.pop_back();
  return s;
}

void close_handle(HANDLE &h) {
  if (h && h != INVALID_HANDLE_VALUE)
    CloseHandle(h);
  h = nullptr;
}

// The environment as Windows keeps a block: NAME=VALUE, each NUL-ended, sorted by name without
// regard to case, and one more NUL. A name holding '=' or NUL, or a value holding NUL, is dropped.
std::wstring env_block(const std::vector<std::pair<std::string, std::string>> &env) {
  std::vector<std::pair<std::wstring, std::wstring>> vars;
  for (const auto &[k, v] : env) {
    if (k.empty() || k.find('=') != std::string::npos || k.find('\0') != std::string::npos ||
        v.find('\0') != std::string::npos)
      continue;
    vars.emplace_back(widen(k), widen(v));
  }
  std::sort(vars.begin(), vars.end(), [](const auto &a, const auto &b) {
    return CompareStringOrdinal(a.first.c_str(), static_cast<int>(a.first.size()), b.first.c_str(),
                                static_cast<int>(b.first.size()), TRUE) == CSTR_LESS_THAN;
  });
  std::wstring block;
  for (const auto &[k, v] : vars)
    block += k + L"=" + v + L'\0';
  block += L'\0';
  if (vars.empty())
    block += L'\0'; // an empty block is two NULs
  return block;
}

// A thread that reads one pipe to its end into `into`, keeping `cap` bytes.
struct Reader {
  HANDLE pipe = nullptr;
  std::string *into = nullptr;
  bool *truncated = nullptr;
  std::size_t cap = 0;
  std::atomic<bool> done{false};
  std::thread thread;

  void start() {
    thread = std::thread([this] {
      char buf[65536];
      for (;;) {
        DWORD got = 0;
        if (!ReadFile(pipe, buf, sizeof buf, &got, nullptr) || got == 0)
          break; // its end, a broken pipe, or a cancelled read
        keep(*into, *truncated, buf, got, cap);
      }
      done = true;
    });
  }
};

// Wait for `threads` to end; after `patience_ms`, cancel the read or write each is blocked in
// (a pipe still held open by something outside the job, which should not happen).
void join_all(std::initializer_list<std::pair<std::thread *, std::atomic<bool> *>> threads,
              int patience_ms) {
  const steady::time_point t0 = steady::now();
  for (;;) {
    bool all = true;
    for (const auto &[t, done] : threads)
      if (t->joinable() && !done->load())
        all = false;
    if (all)
      break;
    if (ms_since(t0) > patience_ms)
      for (const auto &[t, done] : threads)
        if (t->joinable() && !done->load())
          CancelSynchronousIo(static_cast<HANDLE>(t->native_handle()));
    Sleep(5);
  }
  for (const auto &[t, done] : threads)
    if (t->joinable())
      t->join();
}

} // namespace

bool can_run() { return true; }

RunResult run(const RunRequest &req, const std::function<bool()> &stop,
              const std::function<void(long long)> &on_start) {
  RunResult r;
  if (!req.program.is_absolute()) {
    r.error = "the program must be an absolute path";
    return r;
  }
  if (is_windows_batch_file(req.program)) {
    r.error = path_utf8(req.program) +
              ": a batch file is run by cmd.exe, which parses its arguments again; refused";
    return r;
  }
  std::wstring cmd;
  try {
    // UTF-8 throughout, argv[0] too (path::string() would be the ANSI code page's).
    cmd = widen(windows_command_line(path_utf8(req.program), req.args));
  } catch (const std::invalid_argument &e) {
    r.error = e.what();
    return r;
  }
  if (cmd.size() >= 32767) {
    r.error = "its command line is longer than Windows takes (32,767 characters)";
    return r;
  }
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE child_in = nullptr, to_child = nullptr, from_out = nullptr, child_out = nullptr,
         from_err = nullptr, child_err = nullptr, job = nullptr;
  const auto cleanup = [&] {
    for (HANDLE *h : {&child_in, &to_child, &from_out, &child_out, &from_err, &child_err, &job})
      close_handle(*h);
  };
  if (!CreatePipe(&child_in, &to_child, &sa, 0) || !CreatePipe(&from_out, &child_out, &sa, 0) ||
      !CreatePipe(&from_err, &child_err, &sa, 0)) {
    r.error = "its pipes: " + win_error(GetLastError());
    cleanup();
    return r;
  }
  // Our ends are never inherited; the child's are, but only through the handle list below.
  for (HANDLE h : {to_child, from_out, from_err})
    SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);
  // The job: it ends the program and everything it started when its handle closes (this process
  // exits, whatever way), and an unhandled exception ends it at once, with no error report.
  job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
  li.BasicLimitInformation.LimitFlags =
      JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
  if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li))) {
    r.error = "its job object: " + win_error(GetLastError());
    cleanup();
    return r;
  }
  HANDLE handles[] = {child_in, child_out, child_err};
  SIZE_T attr_size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
  std::vector<unsigned char> attr_buf(attr_size);
  auto *attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
  if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size) ||
      !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles,
                                 sizeof(handles), nullptr, nullptr)) {
    r.error = win_error(GetLastError());
    cleanup();
    return r;
  }
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(si);
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput = child_in;
  si.StartupInfo.hStdOutput = child_out;
  si.StartupInfo.hStdError = child_err;
  si.lpAttributeList = attrs;
  std::wstring env = env_block(req.env);
  const std::wstring program = req.program.wstring();
  const std::wstring dir = req.cwd.wstring();
  // No window and no console of the caller's: a console program gets a hidden console of its own
  // (CREATE_NO_WINDOW), and a Ctrl-C at the caller's console does not reach it.
  const DWORD flags = CREATE_SUSPENDED | CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW |
                      EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT;
  PROCESS_INFORMATION pi{};
  const BOOL ok =
      CreateProcessW(program.c_str(), cmd.data(), nullptr, nullptr, TRUE, flags, env.data(),
                     dir.empty() ? nullptr : dir.c_str(), &si.StartupInfo, &pi);
  const DWORD create_error = ok ? 0 : GetLastError();
  DeleteProcThreadAttributeList(attrs);
  for (HANDLE *h : {&child_in, &child_out, &child_err})
    close_handle(*h);
  if (!ok) {
    r.error = win_error(create_error);
    cleanup();
    return r;
  }
  if (!AssignProcessToJobObject(job, pi.hProcess)) {
    r.error = "its job object: " + win_error(GetLastError());
    TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    cleanup();
    return r;
  }
  const steady::time_point t0 = steady::now();
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  r.started = true;
  r.pid = static_cast<long long>(pi.dwProcessId);
  if (on_start)
    on_start(r.pid);

  Reader out, err;
  out.pipe = from_out;
  out.into = &r.out;
  out.truncated = &r.out_truncated;
  out.cap = req.max_output;
  err.pipe = from_err;
  err.into = &r.err;
  err.truncated = &r.err_truncated;
  err.cap = req.max_output;
  out.start();
  err.start();
  std::atomic<bool> writer_done{false};
  std::thread writer([&] {
    std::size_t at = 0;
    while (at < req.input.size()) {
      DWORD put = 0;
      const DWORD want = static_cast<DWORD>(std::min<std::size_t>(req.input.size() - at, 1u << 16));
      if (!WriteFile(to_child, req.input.data() + at, want, &put, nullptr))
        break; // it closed its stdin, or ended
      at += put;
    }
    close_handle(to_child); // its EOF
    writer_done = true;
  });

  bool killed = false;
  for (;;) {
    if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0)
      break;
    const bool over = req.timeout > 0 && ms_since(t0) >= req.timeout * 1000;
    const bool asked = stop && stop();
    if (over || asked) {
      r.timed_out = over && !asked;
      r.stopped = asked;
      TerminateJobObject(job, 1);
      killed = true;
      WaitForSingleObject(pi.hProcess, INFINITE);
      break;
    }
  }
  r.ms = ms_since(t0);
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  // What it started and left running ends with it (S14), which also closes their copies of its
  // pipes, so the readers see the end.
  TerminateJobObject(job, 1);
  join_all({{&out.thread, &out.done}, {&err.thread, &err.done}, {&writer, &writer_done}}, 2000);
  if (killed) {
    r.code = -1;
    r.signal = "SIGKILL";
  } else {
    r.code = static_cast<long long>(code);
  }
  CloseHandle(pi.hProcess);
  cleanup();
  return r;
}

bool spawn_detached(const std::vector<std::string> &argv) {
  if (argv.empty())
    return false;
  // One command line, as CommandLineToArgvW reads it back (quote_windows_arg).
  std::wstring line;
  try {
    line = widen(windows_command_line(argv[0], {argv.begin() + 1, argv.end()}));
  } catch (const std::invalid_argument &) {
    return false;
  }
  STARTUPINFOW si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
    return false;
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

#else // POSIX

namespace {

#if defined(__linux__)
// In the child, between fork and exec: close every descriptor from 4 up that /proc/self/fd lists
// (CPython's _close_open_fds_safe), by open and getdents64 into a buffer on the stack, which are
// async-signal-safe, unlike opendir. Bounded by what is open, not by the descriptor limit, which
// can be 2^30. False when /proc can't be read.
bool close_listed_from_4() {
  const int dir = ::open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dir < 0)
    return false;
  struct entry { // struct linux_dirent64
    std::uint64_t ino;
    std::int64_t off;
    unsigned short reclen;
    unsigned char type;
    char name[1];
  };
  alignas(8) char buf[4096];
  for (;;) {
    const long n = syscall(SYS_getdents64, dir, buf, sizeof buf);
    if (n < 0) {
      ::close(dir);
      return false;
    }
    if (n == 0)
      break;
    for (long at = 0; at < n;) {
      const entry *e = reinterpret_cast<const entry *>(buf + at);
      at += e->reclen;
      int fd = 0;
      bool number = e->name[0] != '\0';
      for (const char *c = e->name; *c && number; ++c) {
        if (*c < '0' || *c > '9' || fd > (INT_MAX - 9) / 10)
          number = false;
        else
          fd = fd * 10 + (*c - '0');
      }
      if (number && fd >= 4 && fd != dir)
        ::close(fd);
    }
  }
  ::close(dir);
  return true;
}
#endif

// An fd at 10 or above, close-on-exec (the old one closed), so the child's dup2 onto 0-2 always
// moves it and clears that flag, whatever 0-2 hold in this process.
int high_fd(int fd) {
  if (fd < 0)
    return fd;
  const int moved = fcntl(fd, F_DUPFD_CLOEXEC, 10);
  ::close(fd);
  return moved;
}

void set_cloexec(int fd) {
  if (fd >= 0)
    fcntl(fd, F_SETFD, fcntl(fd, F_GETFD) | FD_CLOEXEC);
}

void set_nonblock(int fd) {
  if (fd >= 0)
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
}

void close_fd(int &fd) {
  if (fd >= 0)
    ::close(fd);
  fd = -1;
}

// A pipe whose two ends are close-on-exec: by pipe2 where the configure step found it (Linux, the
// BSDs, Haiku from R1/beta6: CVC_HAVE_PIPE2). Elsewhere (macOS, Haiku R1/beta5) by pipe, then
// FD_CLOEXEC, which is not atomic: a program another thread starts between the two calls (without
// closing what it inherits) keeps the ends for its life. run()'s own children close every fd but
// 0-3 (S12), so only another launcher's can.
bool make_pipe(int fds[2]) {
#if defined(CVC_HAVE_PIPE2)
  return pipe2(fds, O_CLOEXEC) == 0;
#else
  if (pipe(fds) != 0)
    return false;
  set_cloexec(fds[0]);
  set_cloexec(fds[1]);
  return true;
#endif
}

std::string signal_name(int s) {
  switch (s) {
  case SIGHUP:
    return "SIGHUP";
  case SIGINT:
    return "SIGINT";
  case SIGQUIT:
    return "SIGQUIT";
  case SIGILL:
    return "SIGILL";
  case SIGTRAP:
    return "SIGTRAP";
  case SIGABRT:
    return "SIGABRT";
  case SIGBUS:
    return "SIGBUS";
  case SIGFPE:
    return "SIGFPE";
  case SIGKILL:
    return "SIGKILL";
  case SIGUSR1:
    return "SIGUSR1";
  case SIGSEGV:
    return "SIGSEGV";
  case SIGUSR2:
    return "SIGUSR2";
  case SIGPIPE:
    return "SIGPIPE";
  case SIGALRM:
    return "SIGALRM";
  case SIGTERM:
    return "SIGTERM";
#ifdef SIGKILLTHR
  case SIGKILLTHR: // Haiku: a team ended by kill_team
    return "SIGKILLTHR";
#endif
#ifdef SIGSYS
  case SIGSYS:
    return "SIGSYS";
#endif
  default:
    return "signal " + std::to_string(s);
  }
}

// Whether `pid` has ended, without reaping it (so its pid, and its group's, stay its own until
// the group has been stopped).
bool exited_unreaped(pid_t pid) {
  siginfo_t info;
  std::memset(&info, 0, sizeof info);
  for (;;) {
    const int rc = waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT);
    if (rc == 0)
      return info.si_pid == pid;
    if (errno != EINTR)
      return true; // ECHILD: nothing to wait for
  }
}

// The signals a host commonly ignores: an ignored signal stays ignored across exec, so each is set
// back to its default in the child (SIGPIPE above all, which the hosts ignore).
constexpr int kResetSignals[] = {SIGPIPE, SIGINT,  SIGQUIT, SIGTERM, SIGHUP,  SIGCHLD,
                                 SIGUSR1, SIGUSR2, SIGALRM, SIGTSTP, SIGTTIN, SIGTTOU};

} // namespace

bool can_run() { return true; }

RunResult run(const RunRequest &req, const std::function<bool()> &stop,
              const std::function<void(long long)> &on_start) {
  RunResult r;
  if (!req.program.is_absolute()) {
    r.error = "the program must be an absolute path";
    return r;
  }
  // Everything the child needs, made before the fork: after it, only async-signal-safe calls.
  std::vector<std::string> args;
  args.push_back(req.program.string());
  for (const std::string &a : req.args) {
    if (a.find('\0') != std::string::npos) {
      r.error = "an argument may hold no NUL";
      return r;
    }
    args.push_back(a);
  }
  std::vector<char *> argv;
  for (std::string &a : args)
    argv.push_back(a.data());
  argv.push_back(nullptr);
  std::vector<std::string> envs;
  for (const auto &[k, v] : req.env)
    if (!k.empty() && k.find('=') == std::string::npos && k.find('\0') == std::string::npos &&
        v.find('\0') == std::string::npos)
      envs.push_back(k + "=" + v);
  std::vector<char *> envp;
  for (std::string &e : envs)
    envp.push_back(e.data());
  envp.push_back(nullptr);
  const std::string program = req.program.string();
  const std::string dir = req.cwd.string();
  // Where the child closes by a loop (no close_range or closefrom): to the descriptor limit. On
  // macOS that is often unbounded, so there the loop stops at 65536, and an fd of this process's
  // above it that is not close-on-exec would reach the program (ARIADNE_STDIO.md 6.5.1). On Linux
  // the loop is the last resort, after close_range and /proc/self/fd, and stops there too: the
  // limit can be 2^30, a billion calls while this thread waits for the exec. So where both fail
  // (a kernel before 5.9 or a seccomp filter, and no /proc), such an fd above 65536 reaches the
  // program there as well.
  long max_fd = sysconf(_SC_OPEN_MAX);
  if (max_fd < 0)
    max_fd = 65536;
#if defined(__APPLE__) || defined(__linux__)
  if (max_fd > 65536)
    max_fd = 65536;
#endif
#if defined(__linux__)
  const bool skip_close_range = req.close_by_listing;
#endif

  int in[2] = {-1, -1}, out[2] = {-1, -1}, err[2] = {-1, -1}, report[2] = {-1, -1};
  const auto close_all = [&] {
    for (int *p : {in, out, err, report}) {
      close_fd(p[0]);
      close_fd(p[1]);
    }
  };
  if (!make_pipe(in) || !make_pipe(out) || !make_pipe(err) || !make_pipe(report)) {
    r.error = std::string("its pipes: ") + std::strerror(errno);
    close_all();
    return r;
  }
  in[0] = high_fd(in[0]);
  out[1] = high_fd(out[1]);
  err[1] = high_fd(err[1]);
  report[1] = high_fd(report[1]); // stays close-on-exec: an exec that works closes it
  if (in[0] < 0 || out[1] < 0 || err[1] < 0 || report[1] < 0) {
    r.error = std::string("its pipes: ") + std::strerror(errno);
    close_all();
    return r;
  }
#if defined(__NetBSD__) && !defined(F_SETNOSIGPIPE)
#error "NetBSD sends a pipe write's SIGPIPE to the whole process: run() needs F_SETNOSIGPIPE"
#endif
#if defined(F_SETNOSIGPIPE)
  // macOS, NetBSD: no SIGPIPE when it stops reading. NetBSD sends a pipe write's SIGPIPE to the
  // whole process, not the writing thread, so the thread's mask below doesn't hold it there; this
  // does. (FreeBSD has no F_SETNOSIGPIPE; there, as on Linux, the mask holds it.)
  fcntl(in[1], F_SETNOSIGPIPE, 1);
#endif

  // SIGPIPE, from a write to a program that stopped reading, is held in this thread's mask while
  // it runs and taken back below: a host need not ignore it (docs/roadmap/ARIADNE_STDIO.md 10).
  sigset_t pipe_set, old_mask, pending;
  sigemptyset(&pipe_set);
  sigaddset(&pipe_set, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &pipe_set, &old_mask);
  sigemptyset(&pending);
  sigpending(&pending);
  const bool pipe_was_pending = sigismember(&pending, SIGPIPE) == 1;

  const pid_t parent = getpid();
  const pid_t pid = fork();
  if (pid == 0) {
#if defined(__linux__)
    // It dies with the thread that forked it, which waits for it below.
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (getppid() != parent)
      _exit(127);
#elif defined(__FreeBSD__) && defined(PROC_PDEATHSIG_CTL)
    // It dies with this process (FreeBSD 11.2; an exec of a set-uid program clears it).
    int death = SIGKILL;
    procctl(P_PID, 0, PROC_PDEATHSIG_CTL, &death);
    if (getppid() != parent)
      _exit(127);
#else
    (void)parent; // macOS, OpenBSD, NetBSD, Haiku: no such call
#endif
    setsid(); // its own session and group: a Ctrl-C at the terminal reaches the host alone
    struct sigaction dfl;
    std::memset(&dfl, 0, sizeof dfl);
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    for (int s : kResetSignals)
      sigaction(s, &dfl, nullptr);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);
    if (dup2(in[0], 0) < 0 || dup2(out[1], 1) < 0 || dup2(err[1], 2) < 0)
      _exit(127);
    // The report pipe's write end at 3, close-on-exec (an exec that works closes it), then every
    // descriptor from 4 up closes: close_range on Linux (else what /proc/self/fd lists), closefrom
    // on the BSDs (OpenBSD's says EBADF when none was open), else a loop to the limit (macOS,
    // Haiku).
    const int keep_fd = 3;
    if (dup2(report[1], keep_fd) < 0)
      _exit(127);
    fcntl(keep_fd, F_SETFD, FD_CLOEXEC);
    bool closed = false;
#if defined(__linux__)
#if defined(SYS_close_range)
    closed = !skip_close_range && syscall(SYS_close_range, 4u, ~0u, 0u) == 0;
#endif
    if (!closed)
      closed = close_listed_from_4();
    if (!closed && skip_close_range)
      _exit(127); // a test asked for the listing: the loop below would hide a walk that failed
#elif defined(CVC_HAVE_CLOSEFROM) && !defined(__linux__) // glibc's can abort without /proc
    (void)closefrom(4);
    closed = true;
#endif
    if (!closed)
      for (long fd = 4; fd < max_fd; ++fd)
        ::close(static_cast<int>(fd));
    int e = 0;
    char tag = 'x'; // the exec failed; 'd': its working folder
    if (!dir.empty() && chdir(dir.c_str()) != 0) {
      e = errno;
      tag = 'd';
    } else {
      execve(program.c_str(), argv.data(), envp.data());
      e = errno;
    }
    (void)!write(keep_fd, &tag, 1);
    (void)!write(keep_fd, &e, sizeof e);
    _exit(127);
  }
  const int fork_errno = errno;
  close_fd(in[0]);
  close_fd(out[1]);
  close_fd(err[1]);
  close_fd(report[1]);
  const auto restore_mask = [&] {
    sigemptyset(&pending);
    sigpending(&pending);
    if (!pipe_was_pending && sigismember(&pending, SIGPIPE) == 1) {
      int taken = 0;
      sigwait(&pipe_set, &taken); // ours: it is pending, so this returns at once
    }
    pthread_sigmask(SIG_SETMASK, &old_mask, nullptr);
  };
  if (pid < 0) {
    r.error = std::string("fork: ") + std::strerror(fork_errno);
    close_all();
    restore_mask();
    return r;
  }
  // The report pipe: closed by the exec (it worked), or the reason it did not.
  {
    char buf[1 + sizeof(int)];
    std::size_t got = 0;
    for (;;) {
      const ssize_t n = ::read(report[0], buf + got, sizeof buf - got);
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0)
        break;
      got += static_cast<std::size_t>(n);
      if (got == sizeof buf)
        break;
    }
    close_fd(report[0]);
    if (got == sizeof buf) {
      int e = 0;
      std::memcpy(&e, buf + 1, sizeof e);
      r.error =
          (buf[0] == 'd' ? "its working folder " + dir + ": " : program + ": ") + std::strerror(e);
      int st = 0;
      while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
      }
      close_all();
      restore_mask();
      return r;
    }
  }
  const steady::time_point t0 = steady::now();
  r.started = true;
  r.pid = pid;
  if (on_start)
    on_start(pid);
  set_nonblock(in[1]);
  set_nonblock(out[0]);
  set_nonblock(err[0]);
  std::size_t written = 0;
  if (req.input.empty())
    close_fd(in[1]);

  bool exited = false, termed = false, killed = false;
  steady::time_point term_at{}, exit_at{};
  char buf[65536];
  for (;;) {
    struct pollfd fds[3];
    nfds_t n = 0;
    int out_i = -1, err_i = -1, in_i = -1;
    if (out[0] >= 0) {
      fds[n] = {out[0], POLLIN, 0};
      out_i = static_cast<int>(n++);
    }
    if (err[0] >= 0) {
      fds[n] = {err[0], POLLIN, 0};
      err_i = static_cast<int>(n++);
    }
    if (in[1] >= 0) {
      fds[n] = {in[1], POLLOUT, 0};
      in_i = static_cast<int>(n++);
    }
    if (exited && out[0] < 0 && err[0] < 0)
      break;
    if (n > 0) {
      const int rc = poll(fds, n, 20);
      if (rc < 0 && errno != EINTR)
        break;
    } else {
      usleep(20000);
    }
    const auto drain = [&](int i, int &fd, std::string &into, bool &cut) {
      if (i < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR)))
        return;
      for (;;) {
        const ssize_t got = ::read(fd, buf, sizeof buf);
        if (got > 0) {
          keep(into, cut, buf, static_cast<std::size_t>(got), req.max_output);
          continue;
        }
        if (got < 0 && errno == EINTR)
          continue;
        if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
          return;
        close_fd(fd); // its end
        return;
      }
    };
    drain(out_i, out[0], r.out, r.out_truncated);
    drain(err_i, err[0], r.err, r.err_truncated);
    if (in_i >= 0 && (fds[in_i].revents & (POLLOUT | POLLERR | POLLHUP))) {
      while (in[1] >= 0 && written < req.input.size()) {
        const ssize_t put = ::write(in[1], req.input.data() + written,
                                    std::min<std::size_t>(req.input.size() - written, 65536));
        if (put > 0) {
          written += static_cast<std::size_t>(put);
          continue;
        }
        if (put < 0 && errno == EINTR)
          continue;
        if (put < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
          break;
        close_fd(in[1]); // EPIPE: it stopped reading
      }
      if (written >= req.input.size())
        close_fd(in[1]); // all of it: its EOF
    }
    if (!exited && exited_unreaped(pid)) {
      exited = true;
      exit_at = steady::now();
      r.ms = ms_since(t0);
      // What it started and left in its group ends with it (S14); that also closes their copies
      // of its pipes, so the reads above see the end.
      ::kill(-pid, SIGKILL);
      close_fd(in[1]);
    }
    if (exited) {
      // Something that left its group (a daemon's setsid) may still hold a pipe: give it a moment.
      if (std::chrono::duration<double>(steady::now() - exit_at).count() > 2) {
        close_fd(out[0]);
        close_fd(err[0]);
      }
      continue;
    }
    const bool over = req.timeout > 0 && ms_since(t0) >= req.timeout * 1000;
    const bool asked = !termed && stop && stop();
    if (!termed && (over || asked)) {
      r.timed_out = over && !asked;
      r.stopped = asked;
      termed = true;
      term_at = steady::now();
      ::kill(-pid, SIGTERM);
      ::kill(pid, SIGTERM);
    }
    if (termed && !killed &&
        std::chrono::duration<double>(steady::now() - term_at).count() >= req.kill_grace) {
      killed = true;
      ::kill(-pid, SIGKILL);
      ::kill(pid, SIGKILL);
    }
  }
  int st = 0;
  pid_t reaped = -1;
  do {
    reaped = waitpid(pid, &st, 0);
  } while (reaped < 0 && errno == EINTR);
  if (r.ms == 0)
    r.ms = ms_since(t0);
  if (reaped != pid) {
    // ECHILD: the kernel reaped it already (this process ignores SIGCHLD, or set SA_NOCLDWAIT) or
    // another thread did. Its exit status is gone; never report it as a clean exit.
    r.code = -1;
    r.error = "its exit status was lost: this process does not wait for its children (SIGCHLD "
              "ignored, or another thread reaped it)";
  } else if (WIFEXITED(st)) {
    r.code = WEXITSTATUS(st);
  } else if (WIFSIGNALED(st)) {
    r.code = -1;
    r.signal = signal_name(WTERMSIG(st));
  }
  close_all();
  restore_mask();
  return r;
}

bool spawn_detached(const std::vector<std::string> &argv) {
  if (argv.empty())
    return false;
  std::vector<char *> args;
  for (const std::string &arg : argv)
    args.push_back(const_cast<char *>(arg.c_str()));
  args.push_back(nullptr);
  pid_t pid;
  return posix_spawn(&pid, args[0], nullptr, nullptr, args.data(), environ) == 0;
}

#endif

// ---- a program with its streams open (not built yet) -------------------------------------------

struct Stream::Impl {};
Stream::Stream(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Stream::~Stream() = default;
std::unique_ptr<Stream> Stream::start(const StreamRequest &, StreamHandlers, std::string &error) {
  error = "not built yet";
  return nullptr;
}
long long Stream::pid() const { return 0; }
void Stream::grant(int, std::size_t) {}
void Stream::close_output(int) {}
Stream::Write Stream::write(std::string) { return Write::closed; }
void Stream::close_input() {}
void Stream::stop() {}
bool Stream::ended() const { return true; }

} // namespace process
} // namespace cvc
