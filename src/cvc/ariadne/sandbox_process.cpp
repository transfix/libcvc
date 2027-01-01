/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Sandbox processes and their launcher (docs/roadmap/ARIADNE_SHELL_SH17.md 4.2, 4.8, 4.10; SH17a):
// see sandbox_process.h.
//
// Threads. The launcher's own thread starts every process (Linux's PR_SET_PDEATHSIG names the
// thread that forked) and watches them all: their exits, Hello's deadline, pings, close's grace
// and the kills asked for. Each process has three threads of its own, each blocking on one pipe:
// a reader (frames from it), a writer (its send queue) and a logger (its stdout and stderr). They
// end when it dies, and the launcher's thread joins them as it reaps it.
//
// Locks: the launcher's mutex, then a process's, never the other way round. A process asks the
// launcher's thread to act (wake) only after releasing its own.
//
// The wire (SH17b): each process holds the shell's end of its pipe, a state_transport_pipe. Its
// reader feeds it what the pipe brings; it writes through the process's send queue. Its hooks are
// the process's Hello, pongs and control messages; the mount's state on it is SandboxReplica's.
// A build without protobuf has no such transport, and starts no process (SH17-Q9).
//
// SH17e: the OS confines each process where the platform can (sandbox_confine.h): it is started
// confined, and at its Hello the shell seals and checks it (os_seal) before it is running. On
// Windows the launcher reads its job's port for the memory limit's message (drain_port).

#include "sandbox_confine.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/sandbox_build.h>
#include <cvc/ariadne/sandbox_players.h> // SH17d-7b: the kinds its players send
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_programs.h> // SH17c: the kinds its programs send
#include <cvc/core/process.h>
#include <cvc/state/state_exec/coverage_file.h> // ACV-5: a confined process's shard, written here
#include <cvc/state/state_exec/value_cbor.h>
#include <deque>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <stdexcept>
#include <thread>

// A host that cannot start processes: the browser (Emscripten), and a WASI command (wasip1 has
// no fork, exec, signals or socketpair).
#if defined(__EMSCRIPTEN__) || defined(__wasi__)
#define CVC_SANDBOX_NO_PROCESSES 1
#endif

// A build that starts sandbox processes: it has the pipe (protobuf) and can start processes.
#if defined(CVC_SANDBOX_PROCESSES) && !defined(CVC_SANDBOX_NO_PROCESSES)
#define CVC_SANDBOX_SPAWNS 1
#include <cvc/state/state_transport_pipe.h>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// clang-format off: psapi.h needs windows.h before it
#include <windows.h>
#include <psapi.h>
// clang-format on
#elif !defined(CVC_SANDBOX_NO_PROCESSES)
#include <cerrno>
#include <csignal>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/resource.h>
#endif
#endif

namespace cvc::ariadne {

namespace se = cvc::state_exec;
using sclock = std::chrono::steady_clock;

// ---- the wire ------------------------------------------------------------------------------

std::string sandbox_build_id() { return CVC_SANDBOX_BUILD_ID; }

std::vector<std::string> sandbox_capabilities() {
  // SH17a's process runs the evaluator for its warm-up and answers the shell; SH17c adds the
  // program host and SH17d the readers and their pictures, each with a capability of its own.
  return {"state_exec", "readers", "pictures"};
}

bool sandbox_processes_available() {
#if defined(CVC_SANDBOX_SPAWNS)
  return true;
#else
  return false;
#endif
}

bool sandbox_processes_confined() {
  return sandbox_processes_available() && sandbox_confine::platform_confines();
}

std::string sandbox_node_id(int slot) { return "sandbox_" + std::to_string(slot); }

namespace {
[[maybe_unused]] std::string sandbox_unavailable_reason() {
#if defined(CVC_SANDBOX_NO_PROCESSES)
  return "this host cannot start processes";
#else
  return "this build runs no sandbox processes (built without protobuf)";
#endif
}
} // namespace

// The framing, whatever the bodies are.

std::string frame_sandbox_body(std::string_view body) {
  if (body.size() > kSandboxFrameMax)
    throw std::length_error("a sandbox frame of " + std::to_string(body.size()) +
                            " bytes is larger than 4 MiB");
  const auto n = static_cast<std::uint32_t>(body.size());
  std::string out;
  out.reserve(4 + body.size());
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<char>((n >> (8 * i)) & 0xffu));
  out += body;
  return out;
}

void take_sandbox_bodies(std::string &buf, std::vector<std::string> &out) {
  std::size_t at = 0;
  while (buf.size() - at >= 4) {
    std::uint32_t n = 0;
    for (int i = 0; i < 4; ++i)
      n |= static_cast<std::uint32_t>(static_cast<unsigned char>(buf[at + i])) << (8 * i);
    if (n > kSandboxFrameMax)
      throw std::runtime_error("a frame larger than 4 MiB (" + std::to_string(n) + " bytes)");
    if (buf.size() - at - 4 < n)
      break;
    out.emplace_back(buf, at + 4, n);
    at += 4 + n;
  }
  buf.erase(0, at);
}

// A control message's payload: one CBOR map, decoded strictly, whose "k" names it.
std::vector<unsigned char> encode_sandbox_control(const se::value_t &msg) {
  const std::string b = se::encode_cbor(msg);
  return std::vector<unsigned char>(b.begin(), b.end());
}

se::value_t decode_sandbox_control(const std::vector<unsigned char> &bytes) {
  se::value_t v;
  try {
    // strict: one item, no trailing bytes, at most kMaxCborDepth deep
    v = se::decode_cbor(
        std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size()));
  } catch (const std::exception &e) {
    throw std::runtime_error(std::string("a control message that is not CBOR (") + e.what() + ")");
  }
  const auto *d = std::get_if<se::dict_ptr>(&v.v);
  if (!d || !*d)
    throw std::runtime_error("a control message that is not a map");
  if (sandbox_kind(v).empty())
    throw std::runtime_error("a control message with no kind");
  return v;
}

bool sandbox_control_taken(const std::string &kind) {
  return kind == "close" || kind == "reply" || kind == "coverage" ||
         sandbox_shell_takes_program_kind(kind) || sandbox_shell_takes_player_kind(kind);
}

se::value_t sandbox_field(const se::value_t &msg, const std::string &key) {
  if (const auto *d = std::get_if<se::dict_ptr>(&msg.v); d && *d)
    for (const auto &[k, v] : **d)
      if (k == key)
        return v;
  return se::value_t();
}

std::string sandbox_kind(const se::value_t &msg) {
  const se::value_t k = sandbox_field(msg, "k");
  const auto *s = std::get_if<std::string>(&k.v);
  return s ? *s : std::string();
}

namespace {
long long int_field(const se::value_t &msg, const std::string &key) {
  const se::value_t v = sandbox_field(msg, key);
  if (const auto *i = std::get_if<std::int64_t>(&v.v))
    return *i;
  return 0;
}

std::string text_field(const se::value_t &msg, const std::string &key) {
  const se::value_t v = sandbox_field(msg, key);
  const auto *s = std::get_if<std::string>(&v.v);
  return s ? *s : std::string();
}

std::string seconds_text(double s) {
  std::ostringstream o;
  if (s < 1.0)
    o << static_cast<long long>(s * 1000.0 + 0.5) << " ms";
  else
    o << s << " s";
  return o.str();
}
} // namespace

const char *sandbox_state_name(SandboxState s) {
  switch (s) {
  case SandboxState::starting:
    return "starting";
  case SandboxState::running:
    return "running";
  case SandboxState::stopped:
    return "stopped";
  }
  return "stopped";
}

// ---- where the binary is -------------------------------------------------------------------

std::filesystem::path sandbox_binary(std::string_view variant) {
#if defined(CVC_SANDBOX_NO_PROCESSES)
  (void)variant;
  return {};
#else
  std::filesystem::path lib;
#if defined(_WIN32)
  const std::string name = std::string(variant) + ".exe";
  HMODULE h = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&sandbox_binary), &h)) {
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(h, buf.data(), static_cast<DWORD>(buf.size()));
    if (n > 0 && n < buf.size())
      lib = std::filesystem::path(buf.substr(0, n));
  }
#else
  const std::string name(variant);
  Dl_info info{};
  if (dladdr(reinterpret_cast<void *>(&sandbox_binary), &info) && info.dli_fname) {
    std::error_code ec;
    lib = std::filesystem::absolute(info.dli_fname, ec);
    if (ec || !std::filesystem::exists(lib, ec))
      lib.clear();
  }
#endif
  const std::filesystem::path self = cvc::process::self_path();
  if (lib.empty())
    lib = self; // libcvc linked into the program
  if (lib.empty())
    return {};
  const std::filesystem::path dir = lib.parent_path();
  // Then beside the program, where its package installed it: macOS's dyld names each library by
  // its real path, so a libcvc reached through a link (a prefix whose lib/ is one) names a
  // directory the variant need not be beside (SH17d-7b; Linux and the BSDs name it as found).
  std::vector<std::filesystem::path> where = {dir / name, dir.parent_path() / "bin" / name};
  if (!self.empty())
    where.push_back(self.parent_path() / name);
  for (const std::filesystem::path &c : where) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(c, ec))
      return std::filesystem::weakly_canonical(c, ec);
  }
  return {};
#endif
}

// ---- a process ---------------------------------------------------------------------------

namespace {
// What wakes the launcher's thread, kept by each process so that one outliving its launcher
// wakes nothing.
struct Waker {
  std::mutex m;
  std::function<void()> fn;
  void wake() {
    std::lock_guard<std::mutex> l(m);
    if (fn)
      fn();
  }
};
} // namespace

struct SandboxProcess::Impl {
  std::string app;
  int slot = 0;
  SandboxOptions opt;
  std::shared_ptr<Waker> waker;

  mutable std::mutex mu;
  mutable std::condition_variable cv; // its state, its pongs
  SandboxState state = SandboxState::starting;
  std::string reason;      // once stopped
  std::string stop_reason; // a kill decided, kept as the reason
  bool by_shell = false;
  bool responding = true;
  bool from_fallback = false; // SH17d started from its launcher's fallback
  SandboxHello hello;
  long long os_pid = 0;
  bool spawned = false;
  sclock::time_point started = sclock::now();
  // pings
  std::uint64_t ping_seq = 0, pong_seq = 0;
  sclock::time_point next_ping{};
  bool awaiting = false; // a ping sent since the last pong
  sclock::time_point awaiting_since{};
  // close and kill
  bool closing = false;
  sclock::time_point close_deadline{};
  bool kill_asked = false; // stop_reason holds why
  bool killed = false;     // the OS kill was made
  // its pipe's end
  bool eof = false;
  sclock::time_point eof_at{};
  // the send queue
  std::deque<std::string> queue;
  std::size_t queued = 0;
  bool writer_stop = false;
  std::condition_variable wcv;
  // its log
  std::deque<std::string> log;
  std::uint64_t dropped = 0;
  sclock::time_point log_second{};
  int log_count = 0;
  // the OS's
#if defined(_WIN32)
  HANDLE process = nullptr, job = nullptr, to_child = nullptr, from_child = nullptr,
         log_pipe = nullptr;
#elif !defined(CVC_SANDBOX_NO_PROCESSES)
  pid_t pid = -1;
  int sock = -1, log_fd = -1;
  bool waited = false;
  int wait_status = 0;
  // Linux (SH17e-2): started in namespaces of its own. `pid` is then its PID namespace's init, and
  // os_pid the process that runs, from its Hello.
  bool ns = false;
#endif
  std::thread reader, writer, logger;
  std::atomic<bool> reader_done{false}, writer_done{false}, logger_done{false};
  std::atomic<bool> logger_stop{false};
  bool reaped = false;
  // request(): the next id, and the replies come for the ids waited on
  std::int64_t next_request = 0;
  std::map<std::int64_t, se::value_t> replies;
  // SH17c what its programs sent (call, ended, ack, ps, warn), until the shell's thread takes it.
  std::deque<se::value_t> messages;
  // SH17d-7b where its players' messages go, as they come.
  SandboxProcess::PlayerSink player_sink;
  // SH17e its confinement (4.7): started confined (opt.confine, where the platform can), and
  // whether the shell's check at its Hello found it so.
  bool confining = false, confined = false;
  // SH17e its memory limit (4.8): the cap asked for, its base (its private memory at its Hello),
  // and what the OS holds it to now (cap plus base; 0 for none).
  std::uint64_t mem_cap = 0, mem_base = 0, mem_limit = 0;
  // Its Hello taken (on_hello); running once its pipe has recorded it too (reader_loop).
  bool hello_seen = false;
  // SH17e-3 Linux: its cgroup's directory under its launcher's delegated scope, which holds its
  // memory limit in place of RLIMIT_DATA (empty for none), and why it has none.
  std::string cgroup, cgroup_why;
  // SH17e-4 macOS: when the launcher next reads its footprint, which holds its memory limit.
  sclock::time_point next_footprint{};
  // ACV-5 where its coverage shards are written (CVC_ARI_COVERAGE as it started; empty: dropped),
  // and how many it sent.
  std::string coverage_dir;
  int coverage_shards = 0;
#if defined(CVC_SANDBOX_SPAWNS)
  // The shell's end of its pipe (SH17b), made with it, before it starts.
  std::shared_ptr<cvc::state_transport_pipe> transport;
#endif

  void wake() {
    if (waker)
      waker->wake();
  }
  // Under mu: the launcher's thread kills it, `why` kept as its reason (the first one given).
  void ask_kill(const std::string &why) {
    if (stop_reason.empty())
      stop_reason = why;
    kill_asked = true;
  }
  void add_log_line(std::string line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
      line.pop_back();
    std::lock_guard<std::mutex> l(mu);
    const sclock::time_point now = sclock::now();
    if (now - log_second >= std::chrono::seconds(1)) {
      log_second = now;
      log_count = 0;
    }
    if (++log_count > opt.log_rate) {
      ++dropped;
      return;
    }
    log.push_back(std::move(line));
    while (log.size() > opt.log_lines)
      log.pop_front();
  }
  bool enqueue(std::string frame) {
    bool over = false;
    {
      std::lock_guard<std::mutex> l(mu);
      if (state == SandboxState::stopped || writer_stop || kill_asked)
        return false;
      queued += frame.size();
      if (queued > opt.send_queue_max) {
        queued -= frame.size();
        ask_kill("killed: it stopped reading its pipe (more than " +
                 std::to_string(opt.send_queue_max >> 20) + " MiB waiting)");
        over = true;
      } else {
        queue.push_back(std::move(frame));
      }
    }
    if (over) {
      wake();
      return false;
    }
    wcv.notify_one();
    return true;
  }
  // Its control message `kind` (sandbox_kind(msg)), queued; false once it is stopping.
  bool send_control(const se::value_t &msg);
  bool send_ping(std::uint64_t seq);
  // Its pipe's hooks (the transport's thread: its reader).
  bool on_hello(const SandboxHello &h, std::string &why);
  void on_pong(std::uint64_t seq);
  bool on_control(const std::string &kind, const se::value_t &msg, std::string &why);
  bool take_coverage(const se::value_t &msg, std::string &why);
};

namespace {
using Proc = SandboxProcess::Impl;
// The platforms' (below). Its private memory now, under its mutex; 0 when it cannot be read.
std::uint64_t memory_locked(const Proc &p);
// SH17e at its Hello: seals its confinement (Windows: lowers it to untrusted integrity) and
// checks it from outside; false, naming what does not hold.
bool os_seal(Proc &p, std::string &why);
// SH17e under its mutex: its memory limit, cap plus base, once its Hello has set its base.
void apply_memory_limit(Proc &p);
// SH17e at its Hello, under its mutex: the base its limit adds to its cap, as the OS's limit counts
// it (Linux's RLIMIT_DATA counts VmData; elsewhere its private memory).
std::uint64_t limit_base(const Proc &p);
// 4.8 a process past its memory limit, in the same words on every platform (SH17e): Windows's job
// says so and the shell kills it; on Linux an allocation fails and the process says so.
std::string past_memory_limit(std::uint64_t limit) {
  const std::uint64_t mib = (limit + (std::uint64_t{1} << 20) - 1) >> 20; // rounded up
  return "out of memory (past its " + std::to_string(mib) + " MiB)";
}
} // namespace

bool SandboxProcess::Impl::on_hello(const SandboxHello &h, std::string &why) {
  bool ours = false, check = false;
  {
    std::lock_guard<std::mutex> l(mu);
    hello = h;
    if (h.protocol != kSandboxProtocol || h.build_id != sandbox_build_id())
      ask_kill(kSandboxAnotherBuild);
    else if (h.app != app)
      ask_kill("killed: its Hello names another application");
    else
      ours = true;
    check = ours && confining;
  }
  // SH17e (4.2 step 4, 4.7): before the shell sends it anything of the application's, its
  // confinement is sealed and checked from outside. One that does not hold stops it.
  std::string not_confined;
  const bool sealed = check && os_seal(*this, not_confined);
  bool ok = false;
  {
    std::lock_guard<std::mutex> l(mu);
    if (check && !sealed) {
      ask_kill("ari-sandbox could not be confined (" + not_confined + ")");
    } else if (ours) {
      confined = sealed;
      hello_seen = true; // running once its pipe has recorded the Hello (reader_loop)
      mem_base = limit_base(*this);
      apply_memory_limit(*this); // a cap set before its Hello holds from here
      ok = true;
    }
  }
  cv.notify_all();
  wake();
  why = "a Hello the shell refuses";
  return ok;
}

void SandboxProcess::Impl::on_pong(std::uint64_t seq) {
  {
    std::lock_guard<std::mutex> l(mu);
    if (state != SandboxState::running)
      return;
    pong_seq = std::max(pong_seq, seq);
    awaiting = false;
    responding = true;
  }
  cv.notify_all();
}

bool SandboxProcess::Impl::on_control(const std::string &kind, const se::value_t &msg,
                                      std::string &why) {
  if (kind == "close")
    return true; // it is ending on its own: its exit, which follows, says why
  if (kind == "coverage")
    return take_coverage(msg, why);
  if (kind == "reply") {
    const se::value_t id = sandbox_field(msg, "id");
    const auto *n = std::get_if<std::int64_t>(&id.v);
    {
      std::lock_guard<std::mutex> l(mu);
      if (n && replies.count(*n)) // asked for: one it was not asked for is dropped
        replies[*n] = msg;
    }
    cv.notify_all();
    return true;
  }
  if (sandbox_shell_takes_player_kind(kind)) { // SH17d-7b: to its players' route, as they come
    SandboxProcess::PlayerSink sink;
    {
      std::lock_guard<std::mutex> l(mu);
      sink = player_sink;
    }
    return !sink || sink(kind, msg, why);
  }
  if (sandbox_shell_takes_program_kind(kind)) { // SH17c: for the shell's thread (take_messages)
    {
      std::lock_guard<std::mutex> l(mu);
      if (messages.size() >= kSandboxMessagesMax) {
        why = "more than " + std::to_string(kSandboxMessagesMax) +
              " messages the shell had not taken yet";
        return false;
      }
      messages.push_back(msg);
    }
    return true;
  }
  why = "a control message the shell does not take (" + kind + ")";
  return false;
}

namespace {
// ACV-5: the host a shard names, as ari-sandbox names itself (ari-sandbox, ari-sandbox-test, ...).
bool sandbox_host_name(const std::string &host) {
  if (host.rfind("ari-sandbox", 0) != 0 || host.size() > 64)
    return false;
  return std::all_of(host.begin(), host.end(),
                     [](unsigned char c) { return std::isalnum(c) != 0 || c == '-' || c == '_'; });
}
constexpr int kSandboxCoverageShardsMax = 64;
} // namespace

// ACV-5 its coverage shard, which a confined process cannot write itself (it may open no file):
// the shell checks it is a shard, names it (its host, its pid as the shell knows it) and writes it
// where CVC_ARI_COVERAGE said as the process started. Not measured: dropped.
bool SandboxProcess::Impl::take_coverage(const se::value_t &msg, std::string &why) {
  std::string dir;
  long long pid = 0;
  {
    std::lock_guard<std::mutex> l(mu);
    if (++coverage_shards > kSandboxCoverageShardsMax) {
      why = "more than " + std::to_string(kSandboxCoverageShardsMax) + " coverage shards";
      return false;
    }
    dir = coverage_dir;
    pid = os_pid;
  }
  if (dir.empty())
    return true;
  const se::value_t text = sandbox_field(msg, "shard");
  const auto *json = std::get_if<std::string>(&text.v);
  se::coverage_file f;
  std::string error;
  if (!json || !se::from_json(*json, f, &error)) {
    why = "a coverage shard that is not one" + (error.empty() ? std::string() : ": " + error);
    return false;
  }
  if (!sandbox_host_name(f.host))
    f.host = "ari-sandbox";
  f.pid = pid;
  f.seq = 0;
  if (se::write_shard(dir, f, &error).empty())
    add_log_line("ari-sandbox: its coverage shard was not written: " + error);
  return true;
}

#if defined(CVC_SANDBOX_SPAWNS)
bool SandboxProcess::Impl::send_control(const se::value_t &msg) {
  return transport && transport->send_control(sandbox_kind(msg), encode_sandbox_control(msg));
}

bool SandboxProcess::Impl::send_ping(std::uint64_t seq) {
  return transport && transport->send_ping(seq);
}
#else
bool SandboxProcess::Impl::send_control(const se::value_t &) { return false; }
bool SandboxProcess::Impl::send_ping(std::uint64_t) { return false; }
#endif

SandboxProcess::SandboxProcess(std::shared_ptr<Impl> impl) : m_(std::move(impl)) {}
SandboxProcess::~SandboxProcess() = default;

const std::string &SandboxProcess::app() const { return m_->app; }
int SandboxProcess::slot() const { return m_->slot; }
std::int64_t SandboxProcess::pid_base() const {
  return static_cast<std::int64_t>(m_->slot) << kSandboxPidShift;
}
SandboxState SandboxProcess::state() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->state;
}
std::string SandboxProcess::reason() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->reason;
}
bool SandboxProcess::stopped_by_shell() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->by_shell;
}
bool SandboxProcess::responding() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->responding;
}
SandboxHello SandboxProcess::hello() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->hello;
}
long long SandboxProcess::os_pid() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->os_pid;
}
std::filesystem::path SandboxProcess::binary() const { // fixed at its start
  return m_->opt.binary.empty() ? sandbox_binary() : m_->opt.binary;
}
bool SandboxProcess::confined() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->confined;
}
std::string SandboxProcess::node_id() const { return sandbox_node_id(m_->slot); }

std::string SandboxProcess::cgroup(std::string *why) const {
  std::lock_guard<std::mutex> l(m_->mu);
  if (why) {
    why->clear();
    if (m_->cgroup.empty())
      *why = !m_->cgroup_why.empty() ? m_->cgroup_why
             : m_->spawned           ? std::string("this platform has none")
                                     : std::string("it has not started");
  }
  return m_->cgroup;
}
bool SandboxProcess::send(const se::value_t &msg) {
  return !sandbox_kind(msg).empty() && m_->send_control(msg);
}

std::optional<se::value_t> SandboxProcess::request(const se::value_t &msg, double seconds) {
  std::int64_t id = 0;
  {
    std::lock_guard<std::mutex> l(m_->mu);
    if (m_->state != SandboxState::running)
      return std::nullopt;
    id = ++m_->next_request;
    m_->replies[id] = se::value_t();
  }
  std::vector<std::pair<std::string, se::value_t>> fields;
  if (const auto *d = std::get_if<se::dict_ptr>(&msg.v); d && *d)
    for (const auto &[k, v] : **d)
      if (k != "id")
        fields.emplace_back(k, v);
  fields.emplace_back("id", se::value_t(id));
  const se::value_t with = se::make_dict(std::move(fields));
  std::optional<se::value_t> out;
  if (send(with)) {
    std::unique_lock<std::mutex> l(m_->mu);
    m_->cv.wait_for(l, std::chrono::duration<double>(seconds), [&] {
      return !std::holds_alternative<std::monostate>(m_->replies[id].v) ||
             m_->state == SandboxState::stopped;
    });
    if (!std::holds_alternative<std::monostate>(m_->replies[id].v))
      out = m_->replies[id];
  }
  std::lock_guard<std::mutex> l(m_->mu);
  m_->replies.erase(id);
  return out;
}

std::shared_ptr<cvc::state_transport_pipe> SandboxProcess::transport() const {
#if defined(CVC_SANDBOX_SPAWNS)
  return m_->transport;
#else
  return nullptr;
#endif
}
std::size_t SandboxProcess::queued_bytes() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->queued;
}

namespace {
// close: the message, then a kill once close_grace has passed (the launcher's thread makes it).
void begin_close(Proc &p) {
  {
    std::lock_guard<std::mutex> l(p.mu);
    if (p.state == SandboxState::stopped || p.closing)
      return;
    p.by_shell = true;
    p.closing = true;
    p.close_deadline = sclock::now() + std::chrono::duration_cast<sclock::duration>(
                                           std::chrono::duration<double>(p.opt.close_grace));
  }
  p.send_control(se::make_dict({{"k", se::value_t("close")}}));
  p.wake();
}
} // namespace

void SandboxProcess::close() { begin_close(*m_); }

void SandboxProcess::kill(const std::string &why) {
  {
    std::lock_guard<std::mutex> l(m_->mu);
    if (m_->state == SandboxState::stopped)
      return;
    m_->by_shell = true;
    m_->ask_kill(why.empty() ? std::string("killed") : why);
  }
  m_->wake();
}

bool SandboxProcess::wait(SandboxState s, double seconds) const {
  std::unique_lock<std::mutex> l(m_->mu);
  m_->cv.wait_for(l, std::chrono::duration<double>(seconds),
                  [&] { return m_->state == s || m_->state == SandboxState::stopped; });
  return m_->state == s;
}

bool SandboxProcess::ping(double seconds) {
  std::uint64_t seq = 0;
  {
    std::lock_guard<std::mutex> l(m_->mu);
    if (m_->state != SandboxState::running)
      return false;
    seq = ++m_->ping_seq;
  }
  if (!m_->send_ping(seq))
    return false;
  std::unique_lock<std::mutex> l(m_->mu);
  m_->cv.wait_for(l, std::chrono::duration<double>(seconds),
                  [&] { return m_->pong_seq >= seq || m_->state == SandboxState::stopped; });
  return m_->pong_seq >= seq;
}

std::vector<std::string> SandboxProcess::log() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return {m_->log.begin(), m_->log.end()};
}
void SandboxProcess::set_player_sink(PlayerSink sink) {
  std::lock_guard<std::mutex> l(m_->mu);
  m_->player_sink = std::move(sink);
}

std::vector<se::value_t> SandboxProcess::take_messages() {
  std::lock_guard<std::mutex> l(m_->mu);
  std::vector<se::value_t> out(std::make_move_iterator(m_->messages.begin()),
                               std::make_move_iterator(m_->messages.end()));
  m_->messages.clear();
  return out;
}

std::uint64_t SandboxProcess::log_dropped() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->dropped;
}

std::uint64_t SandboxProcess::memory() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return memory_locked(*m_);
}

void SandboxProcess::set_memory_limit(std::uint64_t cap) {
  std::lock_guard<std::mutex> l(m_->mu);
  m_->mem_cap = cap;
  apply_memory_limit(*m_);
}

std::uint64_t SandboxProcess::memory_limit() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return m_->mem_limit;
}

namespace {
std::uint64_t memory_locked(const Proc &p) {
  if (p.reaped || !p.spawned)
    return 0;
#if defined(_WIN32)
  PROCESS_MEMORY_COUNTERS_EX pmc{};
  pmc.cb = sizeof(pmc);
  if (p.process && K32GetProcessMemoryInfo(
                       p.process, reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pmc), sizeof(pmc)))
    return pmc.PrivateUsage;
  return 0;
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
  const auto sum_kb = [](const std::string &file, std::initializer_list<const char *> keys) {
    std::ifstream in(file);
    std::string line;
    std::uint64_t kb = 0;
    bool any = false;
    while (std::getline(in, line))
      for (const char *k : keys) {
        const std::size_t n = std::strlen(k);
        if (line.compare(0, n, k) == 0) {
          kb += std::strtoull(line.c_str() + n, nullptr, 10);
          any = true;
        }
      }
    return any ? kb * 1024 : std::uint64_t{0};
  };
  const std::string at = "/proc/" + std::to_string(p.os_pid) + "/";
  // In its namespaces (SH17e-2) its init forked it once the loader had run, and shares with it
  // every page it has not written since (copy-on-write): none of those is private, though only
  // the two map them. Its anonymous memory, those pages included, is read there instead.
  if (!p.ns) {
    if (const std::uint64_t b = sum_kb(at + "smaps_rollup", {"Private_Clean:", "Private_Dirty:"}))
      return b;
  }
  return sum_kb(at + "status", {"RssAnon:"});
#elif defined(__APPLE__)
  rusage_info_v2 ri{};
  if (proc_pid_rusage(p.pid, RUSAGE_INFO_V2, reinterpret_cast<rusage_info_t *>(&ri)) == 0)
    return ri.ri_phys_footprint;
  return 0;
#else
  return 0;
#endif
}

std::uint64_t limit_base(const Proc &p) {
#if defined(CVC_SANDBOX_CONFINE_LINUX) && defined(CVC_SANDBOX_SPAWNS)
  // SH17e-3: what its cgroup was charged, which memory.max counts; else its VmData, which
  // RLIMIT_DATA counts.
  if (p.confining && !p.reaped && p.spawned)
    return !p.cgroup.empty() ? sandbox_confine::cgroup_memory(p.cgroup)
                             : sandbox_confine::data_bytes(static_cast<pid_t>(p.os_pid));
#endif
  return memory_locked(p);
}

void apply_memory_limit(Proc &p) {
  if (!p.hello_seen || !p.confining || p.reaped)
    return; // at its Hello; and only a confined process's job holds a limit (4.7)
  const std::uint64_t want = p.mem_cap ? p.mem_cap + p.mem_base : 0;
  if (want == p.mem_limit)
    return;
  std::string why;
  bool set = false;
#if defined(_WIN32) && defined(CVC_SANDBOX_SPAWNS)
  set = p.job && sandbox_confine::set_job_memory(p.job, want, why);
#elif defined(CVC_SANDBOX_CONFINE_LINUX) && defined(CVC_SANDBOX_SPAWNS)
  set = !p.cgroup.empty()
            ? sandbox_confine::set_cgroup_memory(p.cgroup, want, why)
            : sandbox_confine::set_data_limit(static_cast<pid_t>(p.os_pid), want, why);
#elif defined(CVC_SANDBOX_CONFINE_MACOS) && defined(CVC_SANDBOX_SPAWNS)
  set = true; // SH17e-4: the launcher's footprint watch holds it (SandboxLauncher::Impl::step)
#else
  why = "this platform sets none";
#endif
  if (set) {
    p.mem_limit = want;
  } else {
    p.log.push_back("ari-sandbox: its memory limit was not set: " + why);
    while (p.log.size() > p.opt.log_lines)
      p.log.pop_front();
  }
}
} // namespace

std::vector<std::string> SandboxProcess::modules() const {
  std::vector<std::string> out;
#if defined(_WIN32)
  std::lock_guard<std::mutex> l(m_->mu);
  if (m_->reaped || !m_->process)
    return out;
  std::vector<HMODULE> mods(1024);
  DWORD needed = 0;
  if (!K32EnumProcessModulesEx(m_->process, mods.data(),
                               static_cast<DWORD>(mods.size() * sizeof(HMODULE)), &needed,
                               LIST_MODULES_ALL))
    return out;
  mods.resize(std::min<std::size_t>(mods.size(), needed / sizeof(HMODULE)));
  for (HMODULE h : mods) {
    wchar_t name[MAX_PATH];
    const DWORD n = K32GetModuleBaseNameW(m_->process, h, name, MAX_PATH);
    std::string s;
    for (DWORD i = 0; i < n; ++i)
      s.push_back(name[i] < 128 ? static_cast<char>(std::tolower(static_cast<int>(name[i]))) : '?');
    out.push_back(std::move(s));
  }
#endif
  return out;
}

// ---- the platforms -----------------------------------------------------------------------

namespace {

#if defined(CVC_SANDBOX_SPAWNS) && defined(_WIN32)
std::string win_error(DWORD e) {
  char *msg = nullptr;
  const DWORD n = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                     FORMAT_MESSAGE_IGNORE_INSERTS,
                                 nullptr, e, 0, reinterpret_cast<char *>(&msg), 0, nullptr);
  std::string s = n && msg ? std::string(msg, n) : "error " + std::to_string(e);
  if (msg)
    LocalFree(msg);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == '.'))
    s.pop_back();
  return s;
}

std::wstring widen(const std::string &s) {
  if (s.empty())
    return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

// One argument as CommandLineToArgvW reads it back.
std::wstring quote_arg(const std::wstring &a) {
  if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos)
    return a;
  std::wstring out = L"\"";
  for (std::size_t i = 0;; ++i) {
    std::size_t slashes = 0;
    while (i < a.size() && a[i] == L'\\') {
      ++i;
      ++slashes;
    }
    if (i == a.size()) {
      out.append(slashes * 2, L'\\');
      break;
    }
    if (a[i] == L'"') {
      out.append(slashes * 2 + 1, L'\\');
      out.push_back(L'"');
    } else {
      out.append(slashes, L'\\');
      out.push_back(a[i]);
    }
  }
  out.push_back(L'"');
  return out;
}

std::wstring env_var(const wchar_t *name) {
  const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
  if (n == 0)
    return {};
  std::wstring v(n, L'\0');
  const DWORD got = GetEnvironmentVariableW(name, v.data(), n);
  v.resize(got);
  return v;
}

void close_handle(HANDLE &h) {
  if (h && h != INVALID_HANDLE_VALUE)
    CloseHandle(h);
  h = nullptr;
}

// `port`: the launcher's, where a confined process's job sends its messages (drain_port).
bool spawn(Proc &p, const std::filesystem::path &binary, const std::filesystem::path &cwd,
           HANDLE port, std::string &err) {
  // SH17e confined (4.7): its tokens and mitigations, planned before anything is made.
  const bool confining = p.opt.confine && sandbox_confine::platform_confines();
  sandbox_confine::WinPlan plan;
  if (confining) {
    std::string why;
    if (!sandbox_confine::plan(plan, why)) {
      err = "ari-sandbox could not be confined (" + why + ")";
      return false;
    }
  }
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, FALSE};
  HANDLE child_in = nullptr, shell_out = nullptr, shell_in = nullptr, child_out = nullptr,
         shell_log = nullptr, child_log = nullptr, nul = nullptr, job = nullptr;
  const auto cleanup = [&] {
    for (HANDLE *h :
         {&child_in, &shell_out, &shell_in, &child_out, &shell_log, &child_log, &nul, &job})
      close_handle(*h);
  };
  if (!CreatePipe(&child_in, &shell_out, &sa, 0) || !CreatePipe(&shell_in, &child_out, &sa, 0) ||
      !CreatePipe(&shell_log, &child_log, &sa, 0)) {
    err = "ari-sandbox could not be started: its pipes: " + win_error(GetLastError());
    cleanup();
    return false;
  }
  nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0,
                    nullptr);
  if (nul == INVALID_HANDLE_VALUE) {
    nul = nullptr;
    err = "ari-sandbox could not be started: NUL: " + win_error(GetLastError());
    cleanup();
    return false;
  }
  // The job: it dies when the shell's handle closes (the shell exits, whatever way), and an
  // unhandled exception ends it at once, with no error report to wait on.
  job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
  li.BasicLimitInformation.LimitFlags =
      JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
  if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li))) {
    err = "ari-sandbox could not be started: its job object: " + win_error(GetLastError());
    cleanup();
    return false;
  }
  // SH17e confined, the job also holds it to one process (no grandchildren), takes the USER
  // objects of other processes, the clipboard and the desktop from it, and tells the launcher when
  // it reaches its memory limit (set at its Hello, apply_memory_limit).
  if (confining) {
    std::string why;
    if (!sandbox_confine::limit_job(job, port, static_cast<ULONG_PTR>(p.slot), why)) {
      err = "ari-sandbox could not be confined (" + why + ")";
      cleanup();
      return false;
    }
  }
  // Only its own ends are inheritable, and only these are handed to it.
  HANDLE handles[] = {child_in, child_out, child_log, nul};
  for (HANDLE h : handles)
    SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
  const DWORD attr_count = confining ? 3 : 1;
  SIZE_T attr_size = 0;
  InitializeProcThreadAttributeList(nullptr, attr_count, 0, &attr_size);
  std::vector<unsigned char> attr_buf(attr_size);
  auto *attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
  if (!InitializeProcThreadAttributeList(attrs, attr_count, 0, &attr_size) ||
      !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles,
                                 sizeof(handles), nullptr, nullptr)) {
    err = "ari-sandbox could not be started: " + win_error(GetLastError());
    cleanup();
    return false;
  }
  if (std::string why; confining && !sandbox_confine::set_attributes(attrs, plan, why)) {
    err = "ari-sandbox could not be confined (" + why + ")";
    DeleteProcThreadAttributeList(attrs);
    cleanup();
    return false;
  }
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(si);
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput = nul;
  si.StartupInfo.hStdOutput = child_log;
  si.StartupInfo.hStdError = child_log;
  si.lpAttributeList = attrs;
  const auto handle_arg = [](HANDLE h) {
    return std::to_wstring(static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(h)));
  };
  std::wstring cmd = quote_arg(binary.wstring()) + L" --in " + handle_arg(child_in) + L" --out " +
                     handle_arg(child_out) + L" --slot " + std::to_wstring(p.slot) + L" --app " +
                     quote_arg(widen(p.app));
  for (const std::string &a : p.opt.extra_args)
    cmd += L" " + quote_arg(widen(a));
  // An empty environment but for what its loader needs: SystemRoot, and PATH, where libcvc's own
  // DLLs are found when they are not beside it (a build tree, a deps prefix); and CVC_ARI_COVERAGE,
  // where it writes its coverage shard when the shell's run is measured (ACV-5). Sorted, as
  // Windows keeps a block.
  std::wstring env;
  for (const wchar_t *name : {L"CVC_ARI_COVERAGE", L"PATH", L"SystemRoot"}) {
    const std::wstring v = env_var(name);
    if (!v.empty())
      env += std::wstring(name) + L"=" + v + L'\0';
  }
  env += L'\0';
  PROCESS_INFORMATION pi{};
  // No console at all (DETACHED_PROCESS, SH17e), rather than a hidden one: a console process gets
  // a conhost.exe started for it, which its one-process job and its low integrity refuse, and its
  // DLLs then fail to initialise (0xC0000142).
  const DWORD flags = CREATE_SUSPENDED | CREATE_NEW_PROCESS_GROUP | DETACHED_PROCESS |
                      EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT;
  const std::wstring dir = cwd.wstring();
  // Confined, its primary token is the lockdown token (a restricted copy of the shell's, so no
  // privilege is needed to assign it).
  const BOOL ok =
      confining
          ? CreateProcessAsUserW(plan.lockdown, binary.wstring().c_str(), cmd.data(), nullptr,
                                 nullptr, TRUE, flags, env.data(),
                                 dir.empty() ? nullptr : dir.c_str(), &si.StartupInfo, &pi)
          : CreateProcessW(binary.wstring().c_str(), cmd.data(), nullptr, nullptr, TRUE, flags,
                           env.data(), dir.empty() ? nullptr : dir.c_str(), &si.StartupInfo, &pi);
  const DWORD create_error = ok ? 0 : GetLastError();
  DeleteProcThreadAttributeList(attrs);
  for (HANDLE *h : {&child_in, &child_out, &child_log, &nul})
    close_handle(*h);
  if (!ok) {
    err = "ari-sandbox could not be started: " + win_error(create_error);
    cleanup();
    return false;
  }
  // Its first thread, the one its loader and warm-up run on, impersonates the warm-up's token
  // until it reverts, before its Hello (src/ari-sandbox/confine.cpp).
  const bool held = AssignProcessToJobObject(job, pi.hProcess) &&
                    (!confining || SetThreadToken(&pi.hThread, plan.impersonation));
  if (!held) {
    err = confining
              ? "ari-sandbox could not be confined (its job or its warm-up's token: " +
                    win_error(GetLastError()) + ")"
              : "ari-sandbox could not be started: its job object: " + win_error(GetLastError());
    TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    cleanup();
    return false;
  }
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  std::lock_guard<std::mutex> l(p.mu);
  p.confining = confining;
  p.process = pi.hProcess;
  p.job = job;
  p.to_child = shell_out;
  p.from_child = shell_in;
  p.log_pipe = shell_log;
  p.os_pid = static_cast<long long>(pi.dwProcessId);
  p.spawned = true;
  job = shell_out = shell_in = shell_log = nullptr; // now the process's
  return true;
}

long read_some(HANDLE h, char *buf, std::size_t n) {
  DWORD got = 0;
  if (!ReadFile(h, buf, static_cast<DWORD>(n), &got, nullptr))
    return -1;
  return static_cast<long>(got);
}

bool write_all(HANDLE h, const std::string &s) {
  std::size_t at = 0;
  while (at < s.size()) {
    DWORD put = 0;
    const DWORD want = static_cast<DWORD>(std::min<std::size_t>(s.size() - at, 1u << 20));
    if (!WriteFile(h, s.data() + at, want, &put, nullptr))
      return false;
    at += put;
  }
  return true;
}

void os_kill(Proc &p) {
  if (p.job)
    TerminateJobObject(p.job, 1);
  if (p.process)
    TerminateProcess(p.process, 1);
}

// The reason, once it has exited; "" while it runs.
bool os_exited(Proc &p, std::string &why) {
  if (!p.process || WaitForSingleObject(p.process, 0) != WAIT_OBJECT_0)
    return false;
  DWORD code = 0;
  GetExitCodeProcess(p.process, &code);
  if ((code & 0xF0000000u) == 0xC0000000u) {
    const char *name = code == 0xC0000005u   ? ", access violation"
                       : code == 0xC0000409u ? ", fail fast"
                       : code == 0xC00000FDu ? ", stack overflow"
                       : code == 0xC0000135u ? ", a DLL was not found"
                       : code == 0xC0000142u ? ", a DLL failed to initialise"
                       : code == 0xC000001Du ? ", illegal instruction"
                       : code == 0xC0000094u ? ", integer division by zero"
                       : code == 0xC0000017u ? ", out of memory"
                                             : "";
    char hex[16];
    std::snprintf(hex, sizeof(hex), "0x%08lX", static_cast<unsigned long>(code));
    why = std::string("it crashed (") + hex + name + ")";
  } else {
    why = "it exited (code " + std::to_string(code) + ")";
  }
  return true;
}

void unblock_threads(Proc &p) {
  const std::pair<std::thread *, std::atomic<bool> *> threads[] = {
      {&p.reader, &p.reader_done}, {&p.writer, &p.writer_done}, {&p.logger, &p.logger_done}};
  for (int tries = 0; tries < 200; ++tries) {
    bool all = true;
    for (const auto &[t, done] : threads)
      if (t->joinable() && !done->load()) {
        all = false;
        if (tries >= 10)
          CancelSynchronousIo(static_cast<HANDLE>(t->native_handle()));
      }
    if (all)
      return;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

void os_close(Proc &p) {
  for (HANDLE *h : {&p.to_child, &p.from_child, &p.log_pipe, &p.process, &p.job})
    close_handle(*h);
}

bool os_seal(Proc &p, std::string &why) {
  HANDLE process = nullptr, job = nullptr;
  DWORD pid = 0;
  {
    std::lock_guard<std::mutex> l(p.mu);
    process = p.process;
    job = p.job;
    pid = static_cast<DWORD>(p.os_pid);
  }
  return sandbox_confine::seal_and_check(process, pid, job, why);
}

#elif defined(CVC_SANDBOX_SPAWNS)

// An fd at 10 or above, close-on-exec (the old one closed), so the child's dup2 onto 0-3 always
// moves it and clears that flag.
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

#if defined(CVC_SANDBOX_CONFINE_LINUX)
using CgroupScope = sandbox_confine::CgroupScope;

// SH17e-3 cpu.max's default: all of the machine's CPUs but one, at least one.
double default_cpus() {
  const unsigned n = std::thread::hardware_concurrency();
  return n > 1 ? static_cast<double>(n - 1) : 1.0;
}
#else
struct CgroupScope {}; // SH17e-3's delegated cgroup is Linux's
#endif

const char *signal_name(int s) {
  switch (s) {
  case SIGSEGV:
    return "SIGSEGV";
  case SIGABRT:
    return "SIGABRT";
  case SIGBUS:
    return "SIGBUS";
  case SIGILL:
    return "SIGILL";
  case SIGFPE:
    return "SIGFPE";
  case SIGKILL:
    return "SIGKILL";
  case SIGTERM:
    return "SIGTERM";
  case SIGTRAP:
    return "SIGTRAP";
#ifdef SIGSYS
  case SIGSYS:
    return "SIGSYS";
#endif
  default:
    return "";
  }
}

bool spawn(Proc &p, const std::filesystem::path &binary, const std::filesystem::path &cwd,
           [[maybe_unused]] CgroupScope &cgroups, std::string &err) {
  if (access(binary.c_str(), X_OK) != 0) {
    err = "ari-sandbox could not be started: " + binary.string() + ": " + std::strerror(errno);
    return false;
  }
  int sv[2] = {-1, -1}, lp[2] = {-1, -1};
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
    err = std::string("ari-sandbox could not be started: its pipe: ") + std::strerror(errno);
    return false;
  }
  if (pipe(lp) != 0) {
    err = std::string("ari-sandbox could not be started: its log pipe: ") + std::strerror(errno);
    ::close(sv[0]);
    ::close(sv[1]);
    return false;
  }
  int nul = open("/dev/null", O_RDWR);
  set_cloexec(sv[0]);
  set_cloexec(lp[0]);
  const int child_sock = high_fd(sv[1]), child_log = high_fd(lp[1]);
  nul = high_fd(nul);
#if defined(__APPLE__)
  int one = 1;
  setsockopt(sv[0], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
  // SH17e: confined where the platform confines its processes (Linux, SH17e-2; macOS, SH17e-4):
  // told so, and on Linux started in namespaces of its own where the kernel makes them. SH17e-5:
  // not on OpenBSD and FreeBSD, whose ari-sandbox can confine itself, until a BSD CI job runs it.
  const bool confining = p.opt.confine && sandbox_confine::platform_confines();
  // SH17e-3: a cgroup of its own under the launcher's scope, which it enters before its execve: it
  // waits on `hold` until the shell has moved it there, so its namespace's init forks its child
  // there too.
  std::string cgroup, cgroup_why;
  int hold[2] = {-1, -1};
#if defined(CVC_SANDBOX_CONFINE_LINUX)
  if (!confining) {
    cgroup_why = "it is not confined";
  } else if (!p.opt.cgroup) {
    cgroup_why = "SandboxOptions::cgroup is off";
  } else if (cgroups.open(cgroup_why)) {
    sandbox_confine::CgroupLimits limits;
    limits.tasks = p.opt.tasks;
    limits.cpus = p.opt.cpus > 0 ? p.opt.cpus : p.opt.cpus < 0 ? 0.0 : default_cpus();
    cgroup = cgroups.make("p" + std::to_string(p.slot), limits, cgroup_why);
  }
  if (!cgroup.empty()) {
    if (pipe2(hold, O_CLOEXEC) == 0)
      hold[0] = high_fd(hold[0]); // past 0-4, which the child fills
    if (hold[0] < 0) {
      cgroup_why = std::string("its cgroup's pipe: ") + std::strerror(errno);
      if (hold[1] >= 0)
        ::close(hold[1]);
      hold[1] = -1;
      sandbox_confine::remove_cgroup(cgroup);
      cgroup.clear();
    }
  }
#else
  cgroup_why = "this platform has none";
#endif
  // Everything the child needs, made before the fork: after it, only async-signal-safe calls.
  std::vector<std::string> args = {binary.string(),        "--fd",  "3",  "--slot",
                                   std::to_string(p.slot), "--app", p.app};
  if (confining)
    args.emplace_back("--confine");
  std::vector<std::string> ns_args = args; // the namespaces' child is told it has them
  ns_args.emplace_back("--ns");
  for (std::vector<std::string> *v : {&args, &ns_args})
    v->insert(v->end(), p.opt.extra_args.begin(), p.opt.extra_args.end());
  const auto pointers = [](std::vector<std::string> &from) {
    std::vector<char *> out;
    for (std::string &a : from)
      out.push_back(a.data());
    out.push_back(nullptr);
    return out;
  };
  std::vector<char *> argv = pointers(args), ns_argv = pointers(ns_args);
  // An empty environment, but for where the loader finds libcvc's libraries when it is told, and
  // where it writes its coverage shard when the shell's run is measured (ACV-5).
  std::vector<std::string> envs;
  for (const char *name : {"CVC_ARI_COVERAGE", "LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH"})
    if (const char *v = std::getenv(name); v && *v)
      envs.push_back(std::string(name) + "=" + v);
  std::vector<char *> envp;
  for (std::string &e : envs)
    envp.push_back(e.data());
  envp.push_back(nullptr);
  const std::string dir = cwd.string();
  long max_fd = sysconf(_SC_OPEN_MAX);
  if (max_fd < 0 || max_fd > 65536)
    max_fd = 65536;
  const pid_t parent = getpid();
  const auto child = [&](char *const *av, [[maybe_unused]] bool in_namespaces) {
#if defined(__linux__)
    // It dies with the thread that forked it, the launcher's own, which lives as long as the shell.
    // In its namespaces it sees no parent: the shell is in another PID namespace.
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (!in_namespaces && getppid() != parent)
      _exit(127);
#else
    (void)parent;
#endif
    setsid(); // a session of its own: a Ctrl-C at the terminal reaches the shell alone
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);
    dup2(nul, 0);
    dup2(child_log, 1);
    dup2(child_log, 2);
    dup2(child_sock, 3);
    const bool waits = hold[0] >= 0;
    if (waits)
      dup2(hold[0], 4);
    // Every other descriptor goes before the wait below. A launcher that forks at the same moment
    // leaves this child the write end of its own child's `hold`: two children that each waited
    // with the other's still open would both wait until they were killed.
    const int first = waits ? 5 : 4;
    bool closed = false;
#if defined(__linux__) && defined(SYS_close_range)
    closed = syscall(SYS_close_range, static_cast<unsigned>(first), ~0u, 0u) == 0;
#endif
    if (!closed)
      for (long fd = first; fd < max_fd; ++fd)
        ::close(static_cast<int>(fd));
    if (waits) { // SH17e-3: until the shell has moved it into its cgroup (EOF)
      char c = 0;
      while (::read(4, &c, 1) < 0 && errno == EINTR) {
      }
      ::close(4);
    }
    if (!dir.empty() && chdir(dir.c_str()) != 0)
      _exit(127);
    execve(av[0], av, envp.data());
    _exit(127);
  };
  pid_t pid = -1;
  bool in_namespaces = false;
#if defined(CVC_SANDBOX_CONFINE_LINUX)
  sandbox_confine::LinuxPlan maps;
  sandbox_confine::plan(maps);
  if (confining && p.opt.namespaces) {
    const long r =
        syscall(SYS_clone, static_cast<unsigned long>(sandbox_confine::namespace_flags()) | SIGCHLD,
                nullptr, nullptr, nullptr, nullptr);
    if (r == 0) {
      sandbox_confine::write_maps(maps.uid_map.c_str(), maps.gid_map.c_str());
      child(ns_argv.data(), true);
    }
    // Below 0 the kernel or its policy makes no such namespaces for this user: a plain fork, which
    // Landlock and seccomp confine (4.7).
    if (r > 0) {
      pid = static_cast<pid_t>(r);
      in_namespaces = true;
    }
  }
#endif
  if (!in_namespaces) {
    pid = fork();
    if (pid == 0)
      child(argv.data(), false);
  }
  const int fork_errno = errno;
#if defined(CVC_SANDBOX_CONFINE_LINUX)
  // SH17e-3 into its cgroup while it waits; where it cannot be moved, the rlimits hold it.
  if (!cgroup.empty() && (pid <= 0 || !cgroups.enter(cgroup, pid, cgroup_why))) {
    sandbox_confine::remove_cgroup(cgroup);
    cgroup.clear();
  }
#endif
  for (int fd : hold) // the child goes on to its execve
    if (fd >= 0)
      ::close(fd);
  ::close(child_sock);
  ::close(child_log);
  if (nul >= 0)
    ::close(nul);
  if (pid < 0) {
    err = std::string("ari-sandbox could not be started: ") + std::strerror(fork_errno);
    ::close(sv[0]);
    ::close(lp[0]);
    return false;
  }
  std::lock_guard<std::mutex> l(p.mu);
  p.pid = pid;
  p.sock = sv[0];
  p.log_fd = lp[0];
  p.os_pid = pid;
  p.spawned = true;
  p.confining = confining;
  p.ns = in_namespaces;
  p.cgroup = cgroup;
  p.cgroup_why = cgroup.empty() ? cgroup_why : std::string();
  return true;
}

long read_some(int fd, char *buf, std::size_t n) {
  for (;;) {
    const ssize_t got = ::read(fd, buf, n);
    if (got < 0 && errno == EINTR)
      continue;
    return static_cast<long>(got);
  }
}

bool write_all(int fd, const std::string &s) {
  std::size_t at = 0;
  while (at < s.size()) {
#if defined(MSG_NOSIGNAL)
    const ssize_t put = ::send(fd, s.data() + at, s.size() - at, MSG_NOSIGNAL);
#else
    const ssize_t put = ::send(fd, s.data() + at, s.size() - at, 0);
#endif
    if (put < 0) {
      if (errno == EINTR)
        continue;
      return false;
    }
    at += static_cast<std::size_t>(put);
  }
  return true;
}

void os_kill(Proc &p) {
  if (p.pid > 0) {
    ::kill(-p.pid, SIGKILL); // its process group (setsid made it the leader)...
    ::kill(p.pid, SIGKILL);  // ... and itself, should it not have got that far
  }
}

bool os_exited(Proc &p, std::string &why) {
  if (p.pid <= 0)
    return false;
  if (!p.waited) {
    int st = 0;
    const pid_t r = waitpid(p.pid, &st, WNOHANG);
    if (r != p.pid)
      return false;
    p.waited = true;
    p.wait_status = st;
  }
#if defined(CVC_SANDBOX_CONFINE_LINUX)
  // SH17e-3: past its cgroup's memory.max the kernel killed it, whatever allocated the memory, C
  // library or C++, and memory.events says so (and whether the machine itself ran out instead).
  bool at_its_limit = false;
  if (!p.cgroup.empty() && sandbox_confine::cgroup_oom_killed(p.cgroup, &at_its_limit)) {
    why = "killed: " + (p.mem_limit && at_its_limit ? past_memory_limit(p.mem_limit)
                                                    : std::string("out of memory"));
    return true;
  }
#endif
  const int st = p.wait_status;
  // In its namespaces its init exits as the process did, 128 plus the signal that ended it: an init
  // cannot die of the signal its own process raised (SH17e-2).
  const int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  const bool by_signal = WIFSIGNALED(st) || (p.ns && code > 128 && code <= 128 + 64);
  if (WIFEXITED(st) && !by_signal && p.confining && code == kSandboxExitOutOfMemory) {
    // SH17e-2: an allocation failed past its data limit, and it said so (4.7, 4.8).
    why = (p.mem_limit ? past_memory_limit(p.mem_limit) : std::string("out of memory")) +
          ": an allocation failed";
  } else if (WIFEXITED(st) && !by_signal) {
    why = "it exited (code " + std::to_string(code) + ")";
  } else if (by_signal) {
    const int s = WIFSIGNALED(st) ? WTERMSIG(st) : code - 128;
    const std::string name = signal_name(s);
    const bool killed = s == SIGKILL || s == SIGTERM;
    why = std::string(killed ? "it was killed (signal " : "it crashed (signal ") +
          std::to_string(s) + (name.empty() ? "" : ", " + name) + ")";
  } else {
    why = "it stopped";
  }
  return true;
}

void unblock_threads(Proc &p) {
  if (p.sock >= 0)
    shutdown(p.sock, SHUT_RDWR);
  p.logger_stop = true;
}

void os_close(Proc &p) {
  for (int *fd : {&p.sock, &p.log_fd})
    if (*fd >= 0) {
      ::close(*fd);
      *fd = -1;
    }
}

// SH17e-2, SH17e-4: on Linux and macOS the running process's confinement is checked from outside
// (sandbox_confine::check); elsewhere on POSIX a process is never confining yet.
bool os_seal(Proc &p, std::string &why) {
#if defined(CVC_SANDBOX_CONFINE_MACOS)
  pid_t pid = -1;
  {
    std::lock_guard<std::mutex> l(p.mu);
    pid = p.pid;
  }
  return sandbox_confine::check(pid, why);
#elif defined(CVC_SANDBOX_CONFINE_LINUX)
  pid_t init = -1;
  bool ns = false, landlock = false;
  {
    std::lock_guard<std::mutex> l(p.mu);
    init = p.pid;
    ns = p.ns;
    const std::vector<std::string> &caps = p.hello.capabilities;
    landlock = std::find(caps.begin(), caps.end(), kSandboxLandlockCapability) != caps.end();
  }
  // In its namespaces the process that runs is its init's child: from here on os_pid() names it,
  // and its memory and its limit are that process's.
  const pid_t pid = ns ? sandbox_confine::namespace_child(init) : init;
  if (pid <= 0) {
    why = "its process in its namespaces was not found";
    return false;
  }
  if (!sandbox_confine::check(pid, ns, landlock, why))
    return false;
  std::lock_guard<std::mutex> l(p.mu);
  // SH17e-3: in its cgroup, where its limit is set.
  if (!p.cgroup.empty() && !sandbox_confine::in_cgroup(pid, p.cgroup)) {
    why = "it is not in its cgroup (" + p.cgroup + ")";
    return false;
  }
  p.os_pid = pid;
  return true;
#else
  (void)p;
  why = "this platform does not confine it yet";
  return false;
#endif
}
#endif

#if !defined(CVC_SANDBOX_SPAWNS)
bool os_seal(Proc &, std::string &why) {
  why = "this build starts no process";
  return false;
}
#endif

#if defined(CVC_SANDBOX_SPAWNS)
void reader_loop(std::shared_ptr<Proc> p) {
  std::vector<char> tmp(64 * 1024);
  for (;;) {
#if defined(_WIN32)
    const long n = read_some(p->from_child, tmp.data(), tmp.size());
#else
    const long n = read_some(p->sock, tmp.data(), tmp.size());
#endif
    if (n <= 0)
      break;
    // Its frames, through its pipe's transport: one that closes the pipe asks for the kill.
    if (!p->transport->feed(tmp.data(), static_cast<std::size_t>(n)))
      break;
    // Running once its Hello is taken and its pipe has recorded it, not at on_hello: the pipe
    // sends no tree state before it holds the peer's Hello and read scope, so a replica the shell
    // opened in between would start from an empty snapshot, and a value the shell never sets again
    // would never reach the process (its tick reading nil).
    bool now_running = false;
    {
      std::lock_guard<std::mutex> l(p->mu);
      if (p->hello_seen && p->state == SandboxState::starting) {
        p->state = SandboxState::running;
        p->next_ping = sclock::now() + std::chrono::duration_cast<sclock::duration>(
                                           std::chrono::duration<double>(p->opt.ping_interval));
        now_running = true;
      }
    }
    if (now_running) {
      p->cv.notify_all();
      p->wake();
    }
  }
  {
    std::lock_guard<std::mutex> l(p->mu);
    if (!p->eof) {
      p->eof = true;
      p->eof_at = sclock::now();
    }
  }
  p->reader_done = true;
  p->wake();
}

void writer_loop(std::shared_ptr<Proc> p) {
  for (;;) {
    std::string frame;
    {
      std::unique_lock<std::mutex> l(p->mu);
      p->wcv.wait(l, [&] { return p->writer_stop || !p->queue.empty(); });
      if (p->writer_stop)
        break;
      frame = std::move(p->queue.front());
      p->queue.pop_front();
    }
#if defined(_WIN32)
    const bool ok = write_all(p->to_child, frame);
#else
    const bool ok = write_all(p->sock, frame);
#endif
    {
      std::lock_guard<std::mutex> l(p->mu);
      p->queued -= std::min(p->queued, frame.size());
    }
    if (!ok)
      break; // its pipe is gone; its exit says why
  }
  p->writer_done = true;
}

void logger_loop(std::shared_ptr<Proc> p) {
  std::string partial;
  std::vector<char> tmp(4096);
  constexpr std::size_t kLineMax = 4096;
  for (;;) {
#if defined(_WIN32)
    const long n = read_some(p->log_pipe, tmp.data(), tmp.size());
#else
    pollfd pf{p->log_fd, POLLIN, 0};
    const int r = poll(&pf, 1, 100);
    if (r == 0) {
      if (p->logger_stop)
        break;
      continue;
    }
    if (r < 0 && errno == EINTR)
      continue;
    const long n = r < 0 ? -1 : read_some(p->log_fd, tmp.data(), tmp.size());
#endif
    if (n <= 0)
      break;
    partial.append(tmp.data(), static_cast<std::size_t>(n));
    std::size_t at = 0;
    for (std::size_t nl; (nl = partial.find('\n', at)) != std::string::npos; at = nl + 1)
      p->add_log_line(partial.substr(at, std::min(nl - at, kLineMax)));
    partial.erase(0, at);
    if (partial.size() > kLineMax) {
      p->add_log_line(partial.substr(0, kLineMax));
      partial.clear();
    }
  }
  if (!partial.empty())
    p->add_log_line(partial);
  p->logger_done = true;
}
#endif
} // namespace

// ---- the launcher ------------------------------------------------------------------------

struct SandboxLauncher::Impl {
  SandboxOptions opt;
  std::atomic<int> max{kSandboxMaxDefault};
  std::shared_ptr<Waker> waker = std::make_shared<Waker>();

  mutable std::mutex mu;
  std::condition_variable cv;
  bool woken = false;
  bool quit = false;
  // SH17d its starts are its fallback's (fall_back).
  bool fell_back = false;
  std::vector<std::shared_ptr<Proc>> live;     // started, not reaped
  std::vector<std::shared_ptr<Proc>> to_spawn; // for the thread
  std::vector<bool> slots = std::vector<bool>(kSandboxSlotsMax + 1, false);
  std::filesystem::path cwd; // an empty directory of its own, made at the first start
#if defined(CVC_SANDBOX_SPAWNS) && !defined(_WIN32)
  // SH17e-3 Linux: its delegated scope, made at its first confined start, on its thread (the
  // process that holds the scope dies with it).
  CgroupScope cgroups;
#endif
#if defined(CVC_SANDBOX_SPAWNS) && defined(CVC_SANDBOX_CONFINE_MACOS)
  // SH17e-4 macOS (4.2, 5.1): its children's pids and start times, in a file the next launcher
  // reads should this shell go without closing them; made at its first start, on its thread.
  sandbox_confine::ChildRecord record;
#endif
  std::thread thread;
#if defined(_WIN32)
  HANDLE event = nullptr;
  // SH17e the port its confined processes' jobs send their messages to, keyed by slot: the
  // launcher's thread reads it (drain_port).
  HANDLE port = nullptr;
#endif

  void wake() {
#if defined(_WIN32)
    if (event)
      SetEvent(event);
#else
    {
      std::lock_guard<std::mutex> l(mu);
      woken = true;
    }
    cv.notify_all();
#endif
  }
  void run();
  void start_one(const std::shared_ptr<Proc> &p);
  void reap(const std::shared_ptr<Proc> &p, const std::string &exit_why);
  // One process's checks; the time of its next deadline lowers `next`.
  void step(const std::shared_ptr<Proc> &p, sclock::time_point now, sclock::time_point &next);
  void make_cwd();
  // SH17e Windows: a process its job says reached its memory limit is killed, "out of memory".
  // On the launcher's thread, which wakes at least once a second, and before it reads an exit, so
  // an exit the limit caused says so.
  void drain_port();
};

void SandboxLauncher::Impl::drain_port() {
#if defined(_WIN32) && defined(CVC_SANDBOX_SPAWNS)
  DWORD message = 0;
  ULONG_PTR key = 0;
  LPOVERLAPPED ov = nullptr;
  while (port && GetQueuedCompletionStatus(port, &message, &key, &ov, 0)) {
    if (message != JOB_OBJECT_MSG_PROCESS_MEMORY_LIMIT)
      continue;
    const auto pid = static_cast<long long>(reinterpret_cast<ULONG_PTR>(ov));
    std::lock_guard<std::mutex> l(mu);
    for (const std::shared_ptr<Proc> &p : live) {
      std::lock_guard<std::mutex> pl(p->mu);
      if (static_cast<ULONG_PTR>(p->slot) == key && p->os_pid == pid)
        p->ask_kill("killed: " + past_memory_limit(p->mem_limit));
    }
  }
#endif
}

void SandboxLauncher::Impl::make_cwd() {
  if (!cwd.empty())
    return;
  std::error_code ec;
  const std::filesystem::path tmp = std::filesystem::temp_directory_path(ec);
  if (ec)
    return;
  std::random_device rd;
  for (int i = 0; i < 8; ++i) {
    std::ostringstream name;
    name << "cvc-sandbox-" << std::hex << rd() << rd();
    const std::filesystem::path d = tmp / name.str();
    if (std::filesystem::create_directory(d, ec) && !ec) {
      cwd = d;
      return;
    }
  }
}

void SandboxLauncher::Impl::start_one(const std::shared_ptr<Proc> &p) {
  std::string err;
  bool ok = false;
#if !defined(CVC_SANDBOX_SPAWNS)
  err = sandbox_unavailable_reason();
#else
  const std::filesystem::path binary = p->opt.binary.empty() ? sandbox_binary() : p->opt.binary;
  std::error_code ec;
  if (binary.empty() || !std::filesystem::is_regular_file(binary, ec)) {
    err = binary.empty() ? "ari-sandbox was not found next to the libcvc library"
                         : "ari-sandbox was not found (" + binary.string() + ")";
  } else {
    make_cwd();
#if defined(CVC_SANDBOX_CONFINE_MACOS)
    // SH17e-4: what a shell that is gone left running is killed first; where it can keep no record
    // the process starts all the same, and its log says why.
    std::string unrecorded;
    if (!record.open(opt.records.empty() ? sandbox_confine::default_record_dir() : opt.records,
                     unrecorded))
      p->add_log_line("ari-sandbox: its pid is not recorded: " + unrecorded);
#endif
#if defined(_WIN32)
    ok = spawn(*p, binary, cwd, port, err);
#else
    ok = spawn(*p, binary, cwd, cgroups, err);
#endif
#if defined(CVC_SANDBOX_CONFINE_MACOS)
    if (ok)
      record.add(p->pid);
#endif
  }
  if (ok) {
    p->reader = std::thread(reader_loop, p);
    p->writer = std::thread(writer_loop, p);
    p->logger = std::thread(logger_loop, p);
  }
#endif
  if (!ok) {
    {
      std::lock_guard<std::mutex> l(p->mu);
      p->state = SandboxState::stopped;
      p->reason = err;
      p->reaped = true;
    }
    p->cv.notify_all();
  }
}

void SandboxLauncher::Impl::reap(const std::shared_ptr<Proc> &p, const std::string &exit_why) {
  {
    std::lock_guard<std::mutex> l(p->mu);
    p->state = SandboxState::stopped;
    if (!p->stop_reason.empty())
      p->reason = p->stop_reason;
    else if (p->closing)
      p->reason = "closed";
    else
      p->reason = exit_why;
    p->writer_stop = true;
    p->responding = false;
  }
  p->wcv.notify_all();
  p->cv.notify_all();
#if defined(CVC_SANDBOX_SPAWNS)
  unblock_threads(*p);
  for (std::thread *t : {&p->reader, &p->writer, &p->logger})
    if (t->joinable())
      t->join();
  std::lock_guard<std::mutex> l(p->mu);
  os_close(*p);
#if defined(CVC_SANDBOX_CONFINE_LINUX)
  sandbox_confine::remove_cgroup(p->cgroup); // SH17e-3: its processes are gone
#elif defined(CVC_SANDBOX_CONFINE_MACOS)
  record.remove(p->pid); // SH17e-4: reaped, so no longer the next launcher's to kill
#endif
  p->queue.clear();
  p->queued = 0;
  p->reaped = true;
#endif
}

void SandboxLauncher::Impl::step(const std::shared_ptr<Proc> &p, sclock::time_point now,
                                 sclock::time_point &next) {
#if !defined(CVC_SANDBOX_SPAWNS)
  (void)p;
  (void)now;
  (void)next;
#else
  const auto later = [&](sclock::time_point t) { next = std::min(next, t); };
  const auto secs = [](double s) {
    return std::chrono::duration_cast<sclock::duration>(std::chrono::duration<double>(s));
  };
  std::string exit_why;
  bool exited = false, kill_now = false, ping_now = false;
  std::uint64_t seq = 0;
  {
    std::lock_guard<std::mutex> l(p->mu);
    if (p->reaped || !p->spawned)
      return;
    exited = os_exited(*p, exit_why);
    if (!exited) {
      if (!p->killed) {
        if (p->closing && now >= p->close_deadline) {
          p->ask_kill("closed (killed after " + seconds_text(p->opt.close_grace) + ")");
        } else if (p->state == SandboxState::starting &&
                   now - p->started >= secs(p->opt.hello_timeout)) {
          p->ask_kill("killed: it did not start (no Hello in " +
                      seconds_text(p->opt.hello_timeout) + ")");
        } else if (p->eof && now - p->eof_at >= std::chrono::seconds(1)) {
          p->ask_kill("killed: it closed its pipe");
        }
#if defined(CVC_SANDBOX_CONFINE_MACOS)
        // SH17e-4 the footprint watch (4.7): macOS holds no data limit, so its footprint is read
        // four times a second, and past its limit it is killed.
        else if (p->mem_limit && p->state == SandboxState::running && now >= p->next_footprint) {
          p->next_footprint = now + std::chrono::milliseconds(250);
          if (memory_locked(*p) > p->mem_limit)
            p->ask_kill("killed: " + past_memory_limit(p->mem_limit));
        }
#endif
        if (p->kill_asked) {
          p->killed = true;
          kill_now = true;
        }
      }
      if (p->closing)
        later(p->close_deadline);
      if (p->state == SandboxState::starting)
        later(p->started + secs(p->opt.hello_timeout));
      if (p->eof || p->killed)
        later(now + std::chrono::milliseconds(10)); // its exit comes next
#if defined(CVC_SANDBOX_CONFINE_MACOS)
      if (p->mem_limit && p->state == SandboxState::running && !p->killed)
        later(p->next_footprint);
#endif
      if (p->state == SandboxState::running && !p->closing && !p->killed) {
        if (now >= p->next_ping) {
          seq = ++p->ping_seq;
          ping_now = true;
          if (!p->awaiting) {
            p->awaiting = true;
            p->awaiting_since = now;
          }
          p->next_ping = now + secs(p->opt.ping_interval);
        }
        later(p->next_ping);
        if (p->awaiting) {
          if (now - p->awaiting_since >= secs(p->opt.hang_after))
            p->responding = false;
          else
            later(p->awaiting_since + secs(p->opt.hang_after));
        }
      }
    }
  }
  if (exited) {
    reap(p, exit_why);
    return;
  }
  if (kill_now)
    os_kill(*p);
  if (ping_now)
    p->send_ping(seq);
#endif
}

void SandboxLauncher::Impl::run() {
  bool closing_all = false;
  for (;;) {
    std::vector<std::shared_ptr<Proc>> spawn_now, all;
    bool quitting = false;
    {
      std::lock_guard<std::mutex> l(mu);
      spawn_now.swap(to_spawn);
      quitting = quit;
      woken = false;
    }
    for (const std::shared_ptr<Proc> &p : spawn_now)
      start_one(p);
    {
      std::lock_guard<std::mutex> l(mu);
      all = live;
    }
    if (quitting && !closing_all) { // the shell goes: each is closed, then killed
      closing_all = true;
      for (const std::shared_ptr<Proc> &p : all)
        begin_close(*p);
    }
    drain_port(); // SH17e before their exits are read: a limit that caused one says so
    const sclock::time_point now = sclock::now();
    sclock::time_point next = now + std::chrono::seconds(1);
    for (const std::shared_ptr<Proc> &p : all)
      step(p, now, next);
    {
      std::lock_guard<std::mutex> l(mu);
      for (auto it = live.begin(); it != live.end();) {
        bool done = false;
        {
          std::lock_guard<std::mutex> pl((*it)->mu);
          done = (*it)->reaped;
        }
        if (done) {
          slots[static_cast<std::size_t>((*it)->slot)] = false;
          it = live.erase(it);
        } else {
          ++it;
        }
      }
      if (quit && live.empty() && to_spawn.empty())
        break;
    }
    const auto wait = std::max(sclock::duration::zero(), next - sclock::now());
#if defined(_WIN32)
    std::vector<HANDLE> hs = {event};
    {
      std::lock_guard<std::mutex> l(mu);
      for (const std::shared_ptr<Proc> &p : live) {
        std::lock_guard<std::mutex> pl(p->mu);
        if (p->process && !p->reaped && hs.size() < MAXIMUM_WAIT_OBJECTS)
          hs.push_back(p->process);
      }
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(wait).count();
    WaitForMultipleObjects(static_cast<DWORD>(hs.size()), hs.data(), FALSE,
                           static_cast<DWORD>(std::min<long long>(ms + 1, 1000)));
#else
    std::unique_lock<std::mutex> l(mu);
    cv.wait_for(l, wait, [&] { return woken; });
#endif
  }
}

SandboxLauncher::SandboxLauncher(SandboxOptions options) : m_(std::make_unique<Impl>()) {
  m_->opt = std::move(options);
  m_->max = std::clamp(m_->opt.max_processes, 0, kSandboxSlotsMax);
#if defined(_WIN32)
  m_->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  m_->port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
#endif
  Impl *impl = m_.get();
  {
    std::lock_guard<std::mutex> l(m_->waker->m);
    m_->waker->fn = [impl] { impl->wake(); };
  }
#if defined(CVC_SANDBOX_SPAWNS)
  m_->thread = std::thread([impl] { impl->run(); });
#endif
}

SandboxLauncher::~SandboxLauncher() {
  {
    std::lock_guard<std::mutex> l(m_->mu);
    m_->quit = true;
  }
  m_->wake();
  if (m_->thread.joinable())
    m_->thread.join();
  {
    std::lock_guard<std::mutex> l(m_->waker->m);
    m_->waker->fn = nullptr;
  }
  for (const std::shared_ptr<Proc> &p : m_->to_spawn) { // never started
    std::lock_guard<std::mutex> l(p->mu);
    p->state = SandboxState::stopped;
    p->reason = "the shell closed";
    p->reaped = true;
  }
#if defined(_WIN32)
  if (m_->event)
    CloseHandle(m_->event);
  if (m_->port)
    CloseHandle(m_->port);
#endif
  if (!m_->cwd.empty()) {
    std::error_code ec;
    std::filesystem::remove_all(m_->cwd, ec);
  }
}

#if defined(CVC_SANDBOX_SPAWNS)
namespace {
// The shell's end of a process's pipe: it writes through the process's send queue, and a frame it
// refuses kills the process, named. The process owns it; it holds the process weakly.
void make_transport(const std::shared_ptr<Proc> &p) {
  const std::weak_ptr<Proc> weak = p;
  p->transport = std::make_shared<cvc::state_transport_pipe>(
      kSandboxShellNode, kSandboxCluster,
      [weak](std::string framed) {
        const std::shared_ptr<Proc> q = weak.lock();
        return q && q->enqueue(std::move(framed));
      },
      [weak](const std::string &why) {
        const std::shared_ptr<Proc> q = weak.lock();
        if (!q)
          return;
        {
          std::lock_guard<std::mutex> l(q->mu);
          q->ask_kill("killed: it sent " + why);
        }
        q->wake();
      });
  const std::string node = sandbox_node_id(p->slot);
  p->transport->set_on_hello([weak, node](const cvc::state_pipe_hello &h, std::string &why) {
    const std::shared_ptr<Proc> q = weak.lock();
    if (!q)
      return false;
    if (!h.sandbox || h.node_id != node || h.cluster_id != kSandboxCluster) {
      {
        std::lock_guard<std::mutex> l(q->mu);
        q->ask_kill("killed: its Hello is not a sandbox process's (node '" + h.node_id + "')");
      }
      q->wake();
      why = "a Hello the shell refuses";
      return false;
    }
    SandboxHello sh;
    sh.protocol = h.protocol;
    sh.build_id = h.build_id;
    sh.capabilities = h.capabilities;
    sh.app = h.app;
    sh.pid_base = h.pid_base;
    sh.warm_pid = h.warm_pid;
    return q->on_hello(sh, why);
  });
  p->transport->set_on_pong([weak](std::uint64_t seq, std::int64_t) {
    if (const std::shared_ptr<Proc> q = weak.lock())
      q->on_pong(seq);
  });
  p->transport->set_on_control(
      [weak](const std::string &kind, const cvc::state_message &m, std::string &why) {
        const std::shared_ptr<Proc> q = weak.lock();
        if (!q)
          return false;
        if (!sandbox_control_taken(kind)) {
          why = "a control message the shell does not take (" + kind + ")";
          return false;
        }
        se::value_t msg;
        try {
          msg = decode_sandbox_control(m.bytes);
        } catch (const std::exception &e) {
          why = e.what();
          return false;
        }
        return q->on_control(kind, msg, why);
      });
  // The shell speaks first: its Hello is the first frame the child reads.
  cvc::state_pipe_hello h;
  h.node_id = kSandboxShellNode;
  h.cluster_id = kSandboxCluster;
  h.sandbox = true;
  h.protocol = static_cast<std::uint32_t>(kSandboxProtocol);
  h.build_id = sandbox_build_id();
  h.capabilities = sandbox_capabilities();
  h.app = p->app;
  h.pid_base = static_cast<std::int64_t>(p->slot) << kSandboxPidShift;
  p->transport->send_hello(h);
}
} // namespace
#endif

std::shared_ptr<SandboxProcess> SandboxLauncher::start(const std::string &app, std::string *why) {
#if !defined(CVC_SANDBOX_SPAWNS)
  if (why)
    *why = sandbox_unavailable_reason();
  return nullptr;
#else
  if (!m_->opt.available) {
    if (why)
      *why = "this shell runs no sandbox processes";
    return nullptr;
  }
  auto p = std::make_shared<Proc>();
  p->app = app;
  p->opt = m_->opt;
  p->waker = m_->waker;
  // ACV-5 where its coverage shard goes, as the shell's run is measured now (take_coverage).
  if (const char *dir = std::getenv(se::kCoverageEnv); dir && *dir)
    p->coverage_dir = dir;
  {
    std::lock_guard<std::mutex> l(m_->mu);
    const int max = m_->max.load();
    int slot = 0;
    if (static_cast<int>(m_->live.size()) < max)
      for (int s = 1; s <= kSandboxSlotsMax && slot == 0; ++s)
        if (!m_->slots[static_cast<std::size_t>(s)])
          slot = s;
    if (slot == 0 || m_->quit) {
      if (why)
        *why = m_->quit ? std::string("the shell is closing")
                        : "the shell already runs " + std::to_string(max) + " sandbox process" +
                              (max == 1 ? "" : "es") + ", its limit (Settings)";
      return nullptr;
    }
    m_->slots[static_cast<std::size_t>(slot)] = true;
    p->slot = slot;
    if (m_->fell_back) { // SH17d its binary proved to be from another build
      p->opt.binary = m_->opt.fallback;
      p->opt.extra_args = m_->opt.fallback_args;
      p->from_fallback = true;
    }
    p->started = sclock::now();
    make_transport(p); // before its threads start: they feed it and write its frames
    m_->live.push_back(p);
    m_->to_spawn.push_back(p);
  }
  m_->wake();
  return std::shared_ptr<SandboxProcess>(new SandboxProcess(p));
#endif
}

int SandboxLauncher::live() const {
  std::lock_guard<std::mutex> l(m_->mu);
  return static_cast<int>(m_->live.size());
}

int SandboxLauncher::max_processes() const { return m_->max.load(); }

void SandboxLauncher::set_max_processes(int n) { m_->max = std::clamp(n, 0, kSandboxSlotsMax); }

const SandboxOptions &SandboxLauncher::options() const { return m_->opt; }

bool SandboxLauncher::fall_back(const SandboxProcess &p) {
  {
    std::lock_guard<std::mutex> l(p.m_->mu);
    if (p.m_->from_fallback || p.m_->state != SandboxState::stopped ||
        p.m_->reason != kSandboxAnotherBuild)
      return false;
  }
  std::lock_guard<std::mutex> l(m_->mu);
  if (m_->opt.fallback.empty())
    return false;
  m_->fell_back = true;
  return true;
}

} // namespace cvc::ariadne
