/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_SPEECH_NATIVE_ENGINE_H__
#define __CVC_ARIADNE_SPEECH_NATIVE_ENGINE_H__

// The pieces the native speech provider (native_provider.cpp, ARIADNE_SPEECH.md §3, SP1) runs its
// engines with: a child process that dies with the host, a free loopback port, plain HTTP calls to
// the engine on loopback, and a worker thread that runs one engine's requests in order. Private to
// libcvc's speech code.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Engines run as child processes on this device: not in a browser (Emscripten) or a WASI build,
// which build the stubs instead.
#if !defined(__EMSCRIPTEN__) && !defined(__wasi__)
#define CVC_SPEECH_NATIVE_ENGINES 1
#endif

namespace cvc {
namespace ariadne {
namespace speech {
namespace native {

// A program run as a child: no console window, its output to a log file, killed when this object
// goes and, on Windows (a job object) and Linux (PR_SET_PDEATHSIG), when the host dies. Not
// thread-safe: one owner (the engine's worker thread) uses it.
class child_process {
public:
  child_process() = default;
  ~child_process();
  child_process(const child_process &) = delete;
  child_process &operator=(const child_process &) = delete;

  // Start EXE with ARGS (argv[1..]). DLL_DIRS go first on PATH (Windows; the loader finds a
  // program's libraries there) or LD_LIBRARY_PATH / DYLD_LIBRARY_PATH (elsewhere). The program's
  // stdout and stderr go to LOG (truncated). False, with why, when it could not be started.
  bool start(const std::filesystem::path &exe, const std::vector<std::string> &args,
             const std::vector<std::filesystem::path> &dll_dirs, const std::filesystem::path &log,
             std::string &why);
  // Whether it is still running (false before start and once it has ended or been killed).
  bool alive();
  // Its exit code once it has ended (-1 while running or when unknown).
  int exit_code() const { return _exit_code; }
  long long pid() const { return _pid; }
  // Kill it (and anything it started) and reap it. Safe when not running.
  void kill();

private:
#ifdef _WIN32
  void *_process = nullptr, *_job = nullptr;
#endif
  long long _pid = -1;
  int _exit_code = -1;
  bool _running = false;
};

// A TCP port on 127.0.0.1 that was free a moment ago (bound, read and let go), or 0.
int free_loopback_port();

// The last BYTES of a file (a child's log), "" when there is none.
std::string file_tail(const std::filesystem::path &file, std::size_t bytes = 800);

// ---- HTTP to an engine on loopback ----

struct http_reply {
  long status = 0;          // the HTTP status; 0 when no reply came
  std::string body;         // the reply's body
  std::string content_type; // its Content-Type
  std::string error;        // why no reply came (connect refused, timed out, cancelled)
  bool cancelled = false;   // CANCEL was set
  bool ok() const { return error.empty() && status >= 200 && status < 300; }
};

struct http_options {
  long connect_ms = 1000; // to connect (loopback: refused at once, or not)
  long timeout_ms = 0;    // the whole call; 0 = none (a long transcription)
  // Asked during the call (about once a second while the engine works): true abandons it.
  std::function<bool()> cancelled;
};

// One part of a multipart/form-data body: a field, or a file (FILENAME set) with its TYPE.
struct form_part {
  std::string name, value, filename, type;
};

// Whether this build can make HTTP calls (libcurl). The native provider needs it.
bool http_available();
http_reply http_get(const std::string &url, const http_options &o);
http_reply http_post(const std::string &url, const std::string &body,
                     const std::string &content_type, const http_options &o);
http_reply http_post_form(const std::string &url, const std::vector<form_part> &parts,
                          const http_options &o);

// ---- a worker ----

// A thread that runs tasks one at a time, in the order they were posted, and calls IDLE (if set)
// about once a second while it has none. The destructor lets the task running finish, drops those
// not started, and joins.
class worker {
public:
  explicit worker(std::function<void()> idle = {});
  ~worker();
  worker(const worker &) = delete;
  worker &operator=(const worker &) = delete;
  void post(std::function<void()> task);
  // Tasks posted and not yet finished.
  std::size_t pending() const;

private:
  void run();
  mutable std::mutex _mu;
  std::condition_variable _cv;
  std::deque<std::function<void()>> _tasks;
  std::function<void()> _idle;
  std::size_t _running = 0;
  bool _stop = false;
  std::thread _thread;
};

} // namespace native
} // namespace speech
} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_SPEECH_NATIVE_ENGINE_H__
