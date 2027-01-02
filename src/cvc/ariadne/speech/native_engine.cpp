/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The native speech provider's engine plumbing (native_engine.h): child processes, a free port,
// HTTP to loopback, and a worker thread.

#include "native_engine.h"

#ifdef CVC_SPEECH_NATIVE_ENGINES

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX // before anything brings in <windows.h> (curl does)
#endif
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>

#ifdef CVC_NET_HAVE_CURL
#include <curl/curl.h>
namespace cvc {
namespace net {
namespace detail {
void curl_global_init_once(); // src/cvc/net/http_backends.h
} // namespace detail
} // namespace net
} // namespace cvc
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
extern char **environ;
#endif

namespace cvc {
namespace ariadne {
namespace speech {
namespace native {

namespace fs = std::filesystem;

// ---- the child ----

#ifdef _WIN32

namespace {

std::wstring widen(const std::string &s) {
  if (s.empty())
    return std::wstring();
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

std::string win_error(DWORD e) {
  char *msg = nullptr;
  FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                     FORMAT_MESSAGE_IGNORE_INSERTS,
                 nullptr, e, 0, reinterpret_cast<LPSTR>(&msg), 0, nullptr);
  std::string s = msg ? msg : ("error " + std::to_string(e));
  if (msg)
    LocalFree(msg);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '.'))
    s.pop_back();
  return s;
}

// An argument quoted for CommandLineToArgvW's rules.
std::wstring quote_arg(const std::wstring &a) {
  if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos)
    return a;
  std::wstring q = L"\"";
  for (auto it = a.begin();; ++it) {
    std::size_t slashes = 0;
    while (it != a.end() && *it == L'\\') {
      ++it;
      ++slashes;
    }
    if (it == a.end()) {
      q.append(slashes * 2, L'\\');
      break;
    }
    if (*it == L'"') {
      q.append(slashes * 2 + 1, L'\\');
      q.push_back(*it);
    } else {
      q.append(slashes, L'\\');
      q.push_back(*it);
    }
  }
  q.push_back(L'"');
  return q;
}

// This process's environment with DIRS in front of PATH, as a block for CreateProcessW.
std::wstring environment_with_path(const std::vector<fs::path> &dirs) {
  std::wstring front;
  for (const fs::path &d : dirs)
    front += d.wstring() + L";";
  std::vector<std::wstring> vars;
  bool had_path = false;
  if (wchar_t *block = GetEnvironmentStringsW()) {
    for (const wchar_t *p = block; *p; p += wcslen(p) + 1) {
      std::wstring v = p;
      if (v.size() >= 5 && _wcsnicmp(v.c_str(), L"PATH=", 5) == 0) {
        v = L"PATH=" + front + v.substr(5);
        had_path = true;
      }
      vars.push_back(std::move(v));
    }
    FreeEnvironmentStringsW(block);
  }
  if (!had_path)
    vars.push_back(L"PATH=" + front);
  std::wstring env;
  for (const std::wstring &v : vars)
    env += v + L'\0';
  env += L'\0';
  return env;
}

} // namespace

bool child_process::start(const fs::path &exe, const std::vector<std::string> &args,
                          const std::vector<fs::path> &dll_dirs, const fs::path &log,
                          std::string &why) {
  kill();
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE out = CreateFileW(log.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (out == INVALID_HANDLE_VALUE) {
    why = "its log " + log.string() + ": " + win_error(GetLastError());
    return false;
  }
  HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                           OPEN_EXISTING, 0, nullptr);
  if (nul == INVALID_HANDLE_VALUE) {
    why = "NUL: " + win_error(GetLastError());
    CloseHandle(out);
    return false;
  }
  // Only these two are handed to it (a host has other inheritable handles, on other threads).
  HANDLE handles[] = {out, nul};
  SIZE_T attr_size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
  std::vector<unsigned char> attr_buf(attr_size);
  auto *attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
  if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size) ||
      !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles,
                                 sizeof(handles), nullptr, nullptr)) {
    why = win_error(GetLastError());
    CloseHandle(out);
    CloseHandle(nul);
    return false;
  }
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(si);
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput = nul;
  si.StartupInfo.hStdOutput = out;
  si.StartupInfo.hStdError = out;
  si.lpAttributeList = attrs;
  std::wstring cmd = quote_arg(exe.wstring());
  for (const std::string &a : args)
    cmd += L" " + quote_arg(widen(a));
  std::wstring env = environment_with_path(dll_dirs);
  // A console of its own that is never shown (the engines are console programs), started held so
  // it joins the job before it runs.
  const DWORD flags = CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP |
                      CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
  const std::wstring dir = exe.parent_path().wstring();
  PROCESS_INFORMATION pi{};
  const BOOL ok = CreateProcessW(exe.wstring().c_str(), cmd.data(), nullptr, nullptr, TRUE, flags,
                                 env.data(), dir.c_str(), &si.StartupInfo, &pi);
  const DWORD err = ok ? 0 : GetLastError();
  DeleteProcThreadAttributeList(attrs);
  CloseHandle(out);
  CloseHandle(nul);
  if (!ok) {
    why = exe.filename().string() + ": " + win_error(err);
    return false;
  }
  // The job: it dies when the host's handle closes, however the host ends.
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li)) ||
        !AssignProcessToJobObject(job, pi.hProcess)) {
      CloseHandle(job); // it still runs, killed by kill() when its owner goes
      job = nullptr;
    }
  }
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  _process = pi.hProcess;
  _job = job;
  _pid = static_cast<long long>(pi.dwProcessId);
  _exit_code = -1;
  _running = true;
  return true;
}

bool child_process::alive() {
  if (!_running || !_process)
    return false;
  if (WaitForSingleObject(static_cast<HANDLE>(_process), 0) == WAIT_TIMEOUT)
    return true;
  DWORD code = 0;
  if (GetExitCodeProcess(static_cast<HANDLE>(_process), &code))
    _exit_code = static_cast<int>(code);
  _running = false;
  return false;
}

void child_process::kill() {
  if (_job)
    TerminateJobObject(static_cast<HANDLE>(_job), 1);
  if (_process) {
    if (_running)
      TerminateProcess(static_cast<HANDLE>(_process), 1);
    WaitForSingleObject(static_cast<HANDLE>(_process), 5000);
    DWORD code = 0;
    if (_running && GetExitCodeProcess(static_cast<HANDLE>(_process), &code))
      _exit_code = static_cast<int>(code);
    CloseHandle(static_cast<HANDLE>(_process));
  }
  if (_job)
    CloseHandle(static_cast<HANDLE>(_job));
  _process = _job = nullptr;
  _running = false;
}

#else // POSIX

bool child_process::start(const fs::path &exe, const std::vector<std::string> &args,
                          const std::vector<fs::path> &dll_dirs, const fs::path &log,
                          std::string &why) {
  kill();
  // Everything the child needs is made before the fork: after it, only async-signal-safe calls.
  std::vector<std::string> argv_s{exe.string()};
  argv_s.insert(argv_s.end(), args.begin(), args.end());
  std::vector<char *> argv;
  for (std::string &a : argv_s)
    argv.push_back(a.data());
  argv.push_back(nullptr);
#ifdef __APPLE__
  const char *lib_var = "DYLD_LIBRARY_PATH";
#else
  const char *lib_var = "LD_LIBRARY_PATH";
#endif
  std::string front;
  for (const fs::path &d : dll_dirs)
    front += d.string() + ":";
  std::vector<std::string> env_s;
  bool had = false;
  for (char **e = environ; e && *e; ++e) {
    std::string v = *e;
    const std::string key = std::string(lib_var) + "=";
    if (v.rfind(key, 0) == 0) {
      v = key + front + v.substr(key.size());
      had = true;
    }
    env_s.push_back(std::move(v));
  }
  if (!had && !front.empty())
    env_s.push_back(std::string(lib_var) + "=" + front.substr(0, front.size() - 1));
  std::vector<char *> envp;
  for (std::string &v : env_s)
    envp.push_back(v.data());
  envp.push_back(nullptr);
  const std::string log_s = log.string();
  const std::string dir_s = exe.parent_path().string();
  const pid_t parent = getpid();

  const pid_t pid = fork();
  if (pid < 0) {
    why = "fork failed";
    return false;
  }
  if (pid == 0) {
    setsid(); // a group of its own, so kill() reaches what it starts
#ifdef __linux__
    prctl(PR_SET_PDEATHSIG,
          SIGKILL); // dies with the thread that started it (a worker's, long-lived)
    if (getppid() != parent)
      _exit(127);
#else
    (void)parent;
#endif
    const int in = open("/dev/null", O_RDONLY);
    const int out = open(log_s.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (in >= 0)
      dup2(in, 0);
    if (out >= 0) {
      dup2(out, 1);
      dup2(out, 2);
    }
    if (chdir(dir_s.c_str()) != 0) {
      // keep the inherited directory
    }
    execve(argv[0], argv.data(), envp.data());
    _exit(127);
  }
  _pid = pid;
  _exit_code = -1;
  _running = true;
  return true;
}

bool child_process::alive() {
  if (!_running)
    return false;
  int st = 0;
  const pid_t r = waitpid(static_cast<pid_t>(_pid), &st, WNOHANG);
  if (r == 0)
    return true;
  if (r == static_cast<pid_t>(_pid))
    _exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
  _running = false;
  return false;
}

void child_process::kill() {
  if (!_running)
    return;
  ::kill(-static_cast<pid_t>(_pid), SIGKILL);
  ::kill(static_cast<pid_t>(_pid), SIGKILL);
  int st = 0;
  if (waitpid(static_cast<pid_t>(_pid), &st, 0) == static_cast<pid_t>(_pid))
    _exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
  _running = false;
}

#endif

child_process::~child_process() { kill(); }

// ---- a port, a log ----

int free_loopback_port() {
#ifdef _WIN32
  WSADATA wsa; // counted: started and cleaned up around this call
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    return 0;
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) {
    WSACleanup();
    return 0;
  }
#else
  const int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0)
    return 0;
#endif
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = 0;
  int port = 0;
  if (bind(s, reinterpret_cast<sockaddr *>(&a), sizeof(a)) == 0) {
    socklen_t len = sizeof(a);
    if (getsockname(s, reinterpret_cast<sockaddr *>(&a), &len) == 0)
      port = ntohs(a.sin_port);
  }
#ifdef _WIN32
  closesocket(s);
  WSACleanup();
#else
  close(s);
#endif
  return port;
}

std::string file_tail(const fs::path &file, std::size_t bytes) {
  std::ifstream in(file, std::ios::binary);
  if (!in)
    return std::string();
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  const std::streamoff from =
      size > static_cast<std::streamoff>(bytes) ? size - static_cast<std::streamoff>(bytes) : 0;
  in.seekg(from);
  std::string s(static_cast<std::size_t>(size - from), '\0');
  in.read(s.data(), static_cast<std::streamsize>(s.size()));
  // From a line's start, without the carriage returns a Windows program writes.
  if (from > 0) {
    const std::size_t nl = s.find('\n');
    if (nl != std::string::npos)
      s.erase(0, nl + 1);
  }
  s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
  while (!s.empty() && (s.back() == '\n' || s.back() == ' '))
    s.pop_back();
  return s;
}

// ---- HTTP ----

#ifdef CVC_NET_HAVE_CURL

namespace {

// libcvc's one curl global setup (http_client_curl.cpp), shared with the HTTP and WebSocket
// clients: no once flag of our own (tools/singleton_scan).
void curl_once() { cvc::net::detail::curl_global_init_once(); }

std::size_t on_body(char *p, std::size_t size, std::size_t n, void *ud) {
  static_cast<std::string *>(ud)->append(p, size * n);
  return size * n;
}

int on_progress(void *ud, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  const auto *cancelled = static_cast<const std::function<bool()> *>(ud);
  return (*cancelled)() ? 1 : 0;
}

// Run H (its method and body set), filling R.
void perform(CURL *h, const std::string &url, const http_options &o, http_reply &r) {
  curl_easy_setopt(h, CURLOPT_URL, url.c_str());
  curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(h, CURLOPT_NOPROXY, "*"); // loopback: never through a proxy
  curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, (std::max)(1L, o.connect_ms));
  if (o.timeout_ms > 0)
    curl_easy_setopt(h, CURLOPT_TIMEOUT_MS, o.timeout_ms);
  curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, on_body);
  curl_easy_setopt(h, CURLOPT_WRITEDATA, &r.body);
  if (o.cancelled) {
    curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(h, CURLOPT_XFERINFODATA, const_cast<std::function<bool()> *>(&o.cancelled));
  }
  const CURLcode rc = curl_easy_perform(h);
  if (rc != CURLE_OK) {
    r.cancelled = rc == CURLE_ABORTED_BY_CALLBACK;
    r.error = r.cancelled ? std::string("cancelled") : std::string(curl_easy_strerror(rc));
    return;
  }
  curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &r.status);
  char *ct = nullptr;
  if (curl_easy_getinfo(h, CURLINFO_CONTENT_TYPE, &ct) == CURLE_OK && ct)
    r.content_type = ct;
}

} // namespace

bool http_available() { return true; }

http_reply http_get(const std::string &url, const http_options &o) {
  curl_once();
  http_reply r;
  CURL *h = curl_easy_init();
  if (!h) {
    r.error = "no HTTP client";
    return r;
  }
  perform(h, url, o, r);
  curl_easy_cleanup(h);
  return r;
}

http_reply http_post(const std::string &url, const std::string &body,
                     const std::string &content_type, const http_options &o) {
  curl_once();
  http_reply r;
  CURL *h = curl_easy_init();
  if (!h) {
    r.error = "no HTTP client";
    return r;
  }
  curl_slist *hdr = curl_slist_append(nullptr, ("Content-Type: " + content_type).c_str());
  hdr = curl_slist_append(hdr, "Expect:");
  curl_easy_setopt(h, CURLOPT_HTTPHEADER, hdr);
  curl_easy_setopt(h, CURLOPT_POST, 1L);
  curl_easy_setopt(h, CURLOPT_POSTFIELDS, body.data());
  curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
  perform(h, url, o, r);
  curl_slist_free_all(hdr);
  curl_easy_cleanup(h);
  return r;
}

http_reply http_post_form(const std::string &url, const std::vector<form_part> &parts,
                          const http_options &o) {
  curl_once();
  http_reply r;
  CURL *h = curl_easy_init();
  if (!h) {
    r.error = "no HTTP client";
    return r;
  }
  curl_mime *mime = curl_mime_init(h);
  for (const form_part &p : parts) {
    curl_mimepart *part = curl_mime_addpart(mime);
    curl_mime_name(part, p.name.c_str());
    curl_mime_data(part, p.value.data(), p.value.size());
    if (!p.filename.empty())
      curl_mime_filename(part, p.filename.c_str());
    if (!p.type.empty())
      curl_mime_type(part, p.type.c_str());
  }
  curl_slist *hdr = curl_slist_append(nullptr, "Expect:");
  curl_easy_setopt(h, CURLOPT_HTTPHEADER, hdr);
  curl_easy_setopt(h, CURLOPT_MIMEPOST, mime);
  perform(h, url, o, r);
  curl_mime_free(mime);
  curl_slist_free_all(hdr);
  curl_easy_cleanup(h);
  return r;
}

#else

bool http_available() { return false; }
http_reply http_get(const std::string &, const http_options &) {
  http_reply r;
  r.error = "this build has no HTTP client";
  return r;
}
http_reply http_post(const std::string &, const std::string &, const std::string &,
                     const http_options &) {
  return http_get(std::string(), http_options());
}
http_reply http_post_form(const std::string &, const std::vector<form_part> &,
                          const http_options &) {
  return http_get(std::string(), http_options());
}

#endif

// ---- the worker ----

worker::worker(std::function<void()> idle) : _idle(std::move(idle)) {
  _thread = std::thread([this] { run(); });
}

worker::~worker() {
  {
    std::lock_guard<std::mutex> lk(_mu);
    _stop = true;
    _tasks.clear();
  }
  _cv.notify_all();
  if (_thread.joinable())
    _thread.join();
}

void worker::post(std::function<void()> task) {
  {
    std::lock_guard<std::mutex> lk(_mu);
    _tasks.push_back(std::move(task));
  }
  _cv.notify_all();
}

std::size_t worker::pending() const {
  std::lock_guard<std::mutex> lk(_mu);
  return _tasks.size() + _running;
}

void worker::run() {
  std::unique_lock<std::mutex> lk(_mu);
  for (;;) {
    if (_stop)
      return;
    if (_tasks.empty()) {
      if (!_cv.wait_for(lk, std::chrono::seconds(1), [this] { return _stop || !_tasks.empty(); })) {
        if (_idle) {
          lk.unlock();
          _idle();
          lk.lock();
        }
      }
      continue;
    }
    std::function<void()> task = std::move(_tasks.front());
    _tasks.pop_front();
    ++_running;
    lk.unlock();
    try {
      task();
    } catch (...) {
      // a task reports its own failure; one that throws is dropped
    }
    lk.lock();
    --_running;
  }
}

} // namespace native
} // namespace speech
} // namespace ariadne
} // namespace cvc

#endif // CVC_SPEECH_NATIVE_ENGINES
