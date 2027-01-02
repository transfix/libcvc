/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// docs/roadmap/ARIADNE_SHELL_SH17.md SH17a: a sandboxed application's own process. The launcher
// and ari-sandbox: it starts and answers; on Windows it imports no user32 or gdi32; another
// build is refused; it dies with the shell, and lives on after the thread that started it ends; a
// crash, a crash at start-up, an exit, no Hello and a pipe it stops reading each stop it with the
// reason; the 17th is refused; its pid range; its log; the idle process's memory; a variant found
// from an install's prefix whose lib/ is a link.
//
// Most tests start ari-sandbox-test, the same program with test hooks (src/ari-sandbox), from
// beside this test. The import check and the memory reading use ari-sandbox itself.
//
// Run with --sh17-helper, this program is the tests' stand-in shell: it starts a sandbox process
// from a thread that then ends, pings it, prints its own pid and the child's, and waits to be
// killed. Run with --sh17-where NAME, it prints where the shell finds the variant NAME.

#include "temp_path.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/doc_coverage.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_readers.h>
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/scene_adapter.h>
#include <cvc/ariadne/scene_geometry.h>
#include <cvc/ariadne/tvision_backend.h>
#include <cvc/core/app.h>
#include <cvc/core/exec_pool.h>
#include <cvc/core/notify.h>
#include <cvc/core/process.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/height_field.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/coverage_file.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <cvc/state/state_transport_pipe.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <unistd.h>
extern char **environ;
#endif

namespace ca = cvc::ariadne;
namespace se = cvc::state_exec;
using namespace std::chrono_literals;

namespace {

std::filesystem::path beside_me(const char *name) {
  std::filesystem::path p = cvc::process::self_path().parent_path() / name;
#if defined(_WIN32)
  p += ".exe";
#endif
  return p;
}

std::filesystem::path test_binary() { return beside_me("ari-sandbox-test"); }

ca::SandboxOptions test_options() {
  ca::SandboxOptions o;
  o.binary = test_binary();
  return o;
}

bool contains(const std::string &s, const std::string &part) {
  return s.find(part) != std::string::npos;
}

long long my_pid() {
#if defined(_WIN32)
  return static_cast<long long>(GetCurrentProcessId());
#else
  return static_cast<long long>(getpid());
#endif
}

// Whether OS process `pid` still runs (a zombie does not).
bool os_alive(long long pid) {
#if defined(_WIN32)
  HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
  if (!h)
    return false;
  const bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
  CloseHandle(h);
  return alive;
#else
  if (::kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH)
    return false;
#if defined(__linux__)
  std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
  std::string line;
  if (std::getline(stat, line)) {
    const std::size_t close = line.rfind(')');
    if (close != std::string::npos && close + 2 < line.size() &&
        (line[close + 2] == 'Z' || line[close + 2] == 'X'))
      return false;
  }
#endif
  return true;
#endif
}

void os_kill_now(long long pid) {
#if defined(_WIN32)
  if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid))) {
    TerminateProcess(h, 9);
    CloseHandle(h);
  }
#else
  ::kill(static_cast<pid_t>(pid), SIGKILL);
#endif
}

bool wait_dead(long long pid, std::chrono::milliseconds within) {
  const auto end = std::chrono::steady_clock::now() + within;
  while (std::chrono::steady_clock::now() < end) {
    if (!os_alive(pid))
      return true;
    std::this_thread::sleep_for(20ms);
  }
  return !os_alive(pid);
}

se::value_t msg(const char *kind) { return se::make_dict({{"k", se::value_t(kind)}}); }

// A close ended it: it left on its own within close_grace ("closed"), or, on a loaded machine
// whose child took longer to exit, the kill after it did. Either way the shell ended it.
bool ended_at_close(const std::string &reason) {
  return reason == "closed" || reason == "closed (killed after 500 ms)";
}

// The stand-in shell (--sh17-helper): see the file's comment.
int run_helper() {
  ca::SandboxLauncher launcher(test_options());
  std::shared_ptr<ca::SandboxProcess> p;
  std::thread([&] { p = launcher.start("helper"); }).join(); // the thread that started it ends
  if (!p || !p->wait(ca::SandboxState::running, 60.0)) {
    std::printf("failed %s\n", p ? p->reason().c_str() : "refused");
    std::fflush(stdout);
    return 1;
  }
  std::this_thread::sleep_for(300ms);
  const bool pong = p->ping(10.0);
  std::printf("helper %lld child %lld pong %d\n", my_pid(), p->os_pid(), pong ? 1 : 0);
  std::fflush(stdout);
  for (;;)
    std::this_thread::sleep_for(1h);
}

// --sh17-where NAME: where the shell would find the sandbox variant NAME (sandbox_binary), from
// wherever this copy of the program runs ("" for nowhere).
int run_where(const char *name) {
  std::printf("%s\n", cvc::process::path_utf8(ca::sandbox_binary(name)).c_str());
  std::fflush(stdout);
  return 0;
}

#if defined(_WIN32)
// A PE file's imported DLLs, those its loader resolves at start (normal) and the delay-loaded.
struct PeImports {
  std::vector<std::string> normal, delay;
};

std::optional<PeImports> read_pe_imports(const std::filesystem::path &path) {
  std::ifstream f(path, std::ios::binary);
  const std::string d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  const auto u16 = [&](std::size_t o) -> std::uint32_t {
    return o + 2 <= d.size()
               ? static_cast<unsigned char>(d[o]) | (static_cast<unsigned char>(d[o + 1]) << 8)
               : 0;
  };
  const auto u32 = [&](std::size_t o) -> std::uint32_t { return u16(o) | (u16(o + 2) << 16); };
  if (d.size() < 0x40 || d[0] != 'M' || d[1] != 'Z')
    return std::nullopt;
  const std::size_t pe = u32(0x3C);
  if (d.compare(pe, 4, std::string("PE\0\0", 4)) != 0)
    return std::nullopt;
  const std::size_t coff = pe + 4, nsec = u16(coff + 2), optsz = u16(coff + 16), opt = coff + 20;
  const std::size_t dirs = opt + (u16(opt) == 0x20B ? 112 : 96);
  struct Section {
    std::uint32_t va, size, raw;
  };
  std::vector<Section> secs;
  for (std::size_t i = 0; i < nsec; ++i) {
    const std::size_t s = opt + optsz + 40 * i;
    secs.push_back({u32(s + 12), std::max(u32(s + 8), u32(s + 16)), u32(s + 20)});
  }
  const auto off = [&](std::uint32_t rva) -> std::size_t {
    for (const Section &s : secs)
      if (rva >= s.va && rva < s.va + s.size)
        return rva - s.va + s.raw;
    return std::string::npos;
  };
  const auto cstr = [&](std::uint32_t rva) {
    const std::size_t o = off(rva);
    if (o == std::string::npos || o >= d.size())
      return std::string();
    return std::string(d.c_str() + o);
  };
  PeImports out;
  if (std::size_t o = off(u32(dirs + 8)); u32(dirs + 8) && o != std::string::npos)
    for (; o + 20 <= d.size() && u32(o + 12); o += 20)
      out.normal.push_back(cstr(u32(o + 12)));
  if (std::size_t o = off(u32(dirs + 13 * 8)); u32(dirs + 13 * 8) && o != std::string::npos)
    for (; o + 32 <= d.size() && u32(o + 4); o += 32)
      out.delay.push_back(cstr(u32(o + 4)));
  return out;
}

std::string lower(std::string s) {
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool win32k_dll(const std::string &name) {
  const std::string n = lower(name);
  return n == "user32.dll" || n == "gdi32.dll" || n == "win32u.dll" || n == "gdi32full.dll" ||
         n.rfind("ext-ms-win-ntuser", 0) == 0 || n.rfind("ext-ms-win-gdi", 0) == 0 ||
         n.rfind("ext-ms-win-rtcore-ntuser", 0) == 0;
}

// The DLLs the loader loads with `exe` at its start: its imports, theirs, and so on (delay-loaded
// ones left out), each resolved as the loader finds it: beside the program, then on PATH, then in
// System32. Each with the chain that reaches it.
std::map<std::string, std::string> static_closure(const std::filesystem::path &exe,
                                                  std::vector<std::string> &missing) {
  std::vector<std::filesystem::path> dirs = {exe.parent_path()};
  {
    std::string path(32767, '\0');
    path.resize(GetEnvironmentVariableA("PATH", path.data(), static_cast<DWORD>(path.size())));
    std::stringstream ss(path);
    for (std::string dir; std::getline(ss, dir, ';');)
      if (!dir.empty())
        dirs.emplace_back(dir);
    char sys[MAX_PATH];
    if (const UINT n = GetSystemDirectoryA(sys, MAX_PATH); n > 0 && n < MAX_PATH)
      dirs.emplace_back(std::string(sys, n));
  }
  const auto find = [&](const std::string &name) -> std::filesystem::path {
    for (const std::filesystem::path &d : dirs) {
      std::error_code ec;
      if (std::filesystem::is_regular_file(d / name, ec))
        return d / name;
    }
    return {};
  };
  std::map<std::string, std::string> chain; // dll -> how it is reached
  std::vector<std::pair<std::string, std::filesystem::path>> todo = {
      {lower(exe.filename().string()), exe}};
  chain[todo[0].first] = todo[0].first;
  while (!todo.empty()) {
    const auto [name, path] = todo.back();
    todo.pop_back();
    const std::optional<PeImports> imp = read_pe_imports(path);
    if (!imp)
      continue;
    for (const std::string &dep : imp->normal) {
      const std::string n = lower(dep);
      if (chain.count(n))
        continue;
      chain[n] = chain[name] + " -> " + n;
      if (n.rfind("api-ms-win-", 0) == 0 || n.rfind("ext-ms-win-", 0) == 0)
        continue; // an API set: resolved by the loader to system DLLs, flagged by name
      const std::filesystem::path found = find(dep);
      if (found.empty())
        missing.push_back(n);
      else
        todo.emplace_back(n, found);
    }
  }
  return chain;
}
#endif

} // namespace

// ---- the wire ----------------------------------------------------------------------------

TEST(AriSandboxWire, FramesCrossWholeAndInPieces) {
  cvc::state_pipe_frame hello;
  hello.kind = 1;
  hello.hello.node_id = "sandbox_1";
  hello.hello.sandbox = true;
  hello.hello.protocol = 1;
  hello.hello.app = "x";
  cvc::state_pipe_frame ping;
  ping.kind = 10;
  ping.seq = 7;
  const std::string one = ca::frame_sandbox_body(cvc::encode_state_pipe_frame(hello));
  const std::string two = ca::frame_sandbox_body(cvc::encode_state_pipe_frame(ping));
  ASSERT_GE(one.size(), 4u);
  std::string buf;
  std::vector<std::string> out;
  const std::string both = one + two;
  for (char c : both) { // a byte at a time: nothing until a frame is whole
    buf.push_back(c);
    ca::take_sandbox_bodies(buf, out);
  }
  ASSERT_EQ(out.size(), 2u);
  EXPECT_TRUE(buf.empty());
  cvc::state_pipe_frame a, b;
  ASSERT_TRUE(cvc::decode_state_pipe_frame(out[0], a, nullptr));
  ASSERT_TRUE(cvc::decode_state_pipe_frame(out[1], b, nullptr));
  EXPECT_EQ(a.kind, 1);
  EXPECT_TRUE(a.hello.sandbox);
  EXPECT_EQ(a.hello.app, "x");
  EXPECT_EQ(a.hello.node_id, "sandbox_1");
  EXPECT_EQ(b.kind, 10);
  EXPECT_EQ(b.seq, 7u);
}

TEST(AriSandboxWire, AFrameLargerThan4MiBOrAControlMessageWithNoKindIsRefused) {
  std::string big = {'\x01', '\x00', '\x40', '\x00'}; // 4 MiB + 1, refused from its length alone
  std::vector<std::string> out;
  EXPECT_THROW(ca::take_sandbox_bodies(big, out), std::runtime_error);
  EXPECT_THROW(ca::decode_sandbox_control(
                   ca::encode_sandbox_control(se::make_dict({{"x", se::value_t("y")}}))),
               std::runtime_error);
  EXPECT_THROW(ca::decode_sandbox_control(ca::encode_sandbox_control(se::value_t("hello"))),
               std::runtime_error);
  EXPECT_THROW(ca::frame_sandbox_body(std::string((4u << 20) + 1, 'p')), std::length_error);
}

// 4.10's framing is apart from the Frame inside it; a control message's CBOR decodes strictly,
// naming what it refuses.
TEST(AriSandboxWire, TheFramingIsApartFromTheBodyCodec) {
  const std::string framed = ca::frame_sandbox_body("abc");
  ASSERT_EQ(framed.size(), 7u);
  EXPECT_EQ(framed.substr(0, 4), std::string("\x03\x00\x00\x00", 4));
  std::string buf = framed + ca::frame_sandbox_body(std::string("\x00\xff", 2));
  std::vector<std::string> bodies;
  ca::take_sandbox_bodies(buf, bodies);
  ASSERT_EQ(bodies.size(), 2u);
  EXPECT_EQ(bodies[0], "abc");
  EXPECT_EQ(bodies[1], std::string("\x00\xff", 2));
  EXPECT_TRUE(buf.empty());
  EXPECT_EQ(ca::sandbox_kind(ca::decode_sandbox_control(ca::encode_sandbox_control(msg("close")))),
            "close");
  const auto refusal = [](const std::vector<unsigned char> &body) {
    try {
      ca::decode_sandbox_control(body);
    } catch (const std::runtime_error &e) {
      return std::string(e.what());
    }
    return std::string();
  };
  const auto bytes = [](const std::string &s) {
    return std::vector<unsigned char>(s.begin(), s.end());
  };
  EXPECT_EQ(refusal(ca::encode_sandbox_control(se::value_t("hello"))),
            "a control message that is not a map");
  EXPECT_EQ(refusal(ca::encode_sandbox_control(se::make_list({msg("hello")}))),
            "a control message that is not a map");
  EXPECT_EQ(refusal(ca::encode_sandbox_control(se::make_dict({{"x", se::value_t("y")}}))),
            "a control message with no kind");
  EXPECT_TRUE(contains(refusal(bytes("abc")), "a control message that is not CBOR"))
      << "trailing bytes";
  std::string deep(se::kMaxCborDepth + 6, '\x81'); // arrays of one, nested past the limit
  deep += '\xf6';
  EXPECT_TRUE(contains(refusal(bytes(deep)), "a control message that is not CBOR"))
      << refusal(bytes(deep));
  for (const char *k : {"close", "reply"})
    EXPECT_TRUE(ca::sandbox_control_taken(k)) << k;
  for (const char *k : {"hello", "ping", "teleport", "test.crash", "open"})
    EXPECT_FALSE(ca::sandbox_control_taken(k)) << k;
  // A body that is not a Frame is named.
  cvc::state_pipe_frame f;
  std::string why;
  EXPECT_FALSE(cvc::decode_state_pipe_frame(std::string("\xff\xff\xff", 3), f, &why));
  EXPECT_EQ(why, "a frame that is not a Frame");
}

// ---- the process -------------------------------------------------------------------------

namespace {
// Has the child send `f` as a frame of its own making (its length `length` when given).
bool child_sends(ca::SandboxProcess &p, const cvc::state_pipe_frame &f, long long length = -1) {
  std::vector<std::pair<std::string, se::value_t>> fields = {
      {"k", se::value_t("test.send")}, {"body", se::make_bytes(cvc::encode_state_pipe_frame(f))}};
  if (length >= 0)
    fields.emplace_back("length", se::value_t(static_cast<std::int64_t>(length)));
  return p.send(se::make_dict(std::move(fields)));
}
bool child_sends_bytes(ca::SandboxProcess &p, const std::string &body) {
  return p.send(se::make_dict({{"k", se::value_t("test.send")}, {"body", se::make_bytes(body)}}));
}
cvc::state_pipe_frame frame_of(int kind) {
  cvc::state_pipe_frame f;
  f.kind = kind;
  return f;
}
cvc::state_pipe_frame control_frame(const std::string &kind, const se::value_t &payload) {
  cvc::state_pipe_frame f;
  f.kind = 3;
  f.message.path = std::string(cvc::state_transport_pipe::kControlPrefix) + kind;
  const std::vector<unsigned char> b = ca::encode_sandbox_control(payload);
  f.message.bytes = b;
  return f;
}
} // namespace

// 4.10: the shell takes Hello, Ping, Pong, Mutation, Message, the snapshots and the chunks, and of
// the control messages close and reply; it answers the child's ping. Every other Frame kind, a
// control kind it does not take, or a body that is not a Frame closes the pipe: the child is
// killed, the frame named.
TEST(AriSandbox, EveryUnlistedFrameKindClosesThePipe) {
  ca::SandboxLauncher launcher(test_options());
  {
    const auto p = launcher.start("listed");
    ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
    cvc::state_pipe_frame ping = frame_of(10);
    ping.seq = 7;
    ASSERT_TRUE(child_sends(*p, ping));
    ASSERT_TRUE(child_sends(*p, frame_of(11)));
    ASSERT_TRUE(child_sends(*p, control_frame("close", msg("close"))));
    std::this_thread::sleep_for(300ms);
    EXPECT_TRUE(p->ping(10.0)) << "its ping, its pong and its close are taken";
    EXPECT_EQ(p->state(), ca::SandboxState::running) << p->reason();
  }
  struct Case {
    std::string app;
    std::string body;
    std::string reason;
  };
  std::vector<Case> cases;
  for (const auto &[kind, name] : std::vector<std::pair<int, std::string>>{
           {8, "heartbeat"},
           {9, "media"},
           {12, "device proof"},
           {13, "pose snapshot"},
           {0, "none"},
           {20, "none"}}) // a kind this build does not know reads as none
    cases.push_back({"kind" + std::to_string(kind), cvc::encode_state_pipe_frame(frame_of(kind)),
                     "killed: it sent a frame the pipe does not take (" + name + ")"});
  cases.push_back({"garbage", std::string("\xff\xff\xff\xff", 4),
                   "killed: it sent a frame that is not a Frame"});
  cases.push_back({"teleport",
                   cvc::encode_state_pipe_frame(control_frame("teleport", msg("teleport"))),
                   "killed: it sent a control message the shell does not take (teleport)"});
  cases.push_back({"notamap",
                   cvc::encode_state_pipe_frame(control_frame("close", se::value_t("x"))),
                   "killed: it sent a control message that is not a map"});
  cases.push_back({"hello2", cvc::encode_state_pipe_frame([] {
                     cvc::state_pipe_frame f = frame_of(1);
                     f.hello.sandbox = true;
                     return f;
                   }()),
                   "killed: it sent a second Hello"});
  for (const Case &c : cases) {
    const auto p = launcher.start(c.app);
    ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << c.app << ": " << p->reason();
    ASSERT_TRUE(child_sends_bytes(*p, c.body)) << c.app;
    ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 30.0)) << c.app;
    EXPECT_EQ(p->reason(), c.reason) << c.app;
    EXPECT_FALSE(p->stopped_by_shell()) << c.app;
  }
  // A frame longer than 4 MiB: refused from its length alone.
  const auto p = launcher.start("long");
  ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  ASSERT_TRUE(child_sends(*p, frame_of(10), (4 << 20) + 1));
  ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_EQ(p->reason(), "killed: it sent a frame larger than 4 MiB (4194305 bytes)");
}

// It starts and answers, and at close it leaves on its own: the graceful path, strictly. Its close
// grace is 5 s here (the shell's is 500 ms), so a loaded machine still sees it exit by itself; a
// child that ignored close would end in the kill and fail this test.
TEST(AriSandbox, ItStartsAndAnswers) {
  ASSERT_TRUE(std::filesystem::exists(test_binary())) << test_binary();
  ca::SandboxOptions o = test_options();
  o.close_grace = 5.0;
  ca::SandboxLauncher launcher(o);
  std::string why;
  const auto p = launcher.start("counter", &why);
  ASSERT_TRUE(p) << why;
  ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  const ca::SandboxHello h = p->hello();
  EXPECT_EQ(h.protocol, ca::kSandboxProtocol);
  EXPECT_EQ(h.build_id, ca::sandbox_build_id());
  EXPECT_EQ(h.app, "counter");
  EXPECT_NE(std::find(h.capabilities.begin(), h.capabilities.end(), "state_exec"),
            h.capabilities.end());
  EXPECT_NE(std::find(h.capabilities.begin(), h.capabilities.end(), "test"), h.capabilities.end());
  EXPECT_GT(p->os_pid(), 0);
  EXPECT_TRUE(os_alive(p->os_pid()));
  for (int i = 0; i < 3; ++i)
    EXPECT_TRUE(p->ping(10.0)) << "ping " << i;
  EXPECT_TRUE(p->responding());
  const long long pid = p->os_pid();
  p->close();
  ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_EQ(p->reason(), "closed") << "it left on its own at close, within its 5 s";
  EXPECT_TRUE(p->stopped_by_shell());
  EXPECT_TRUE(wait_dead(pid, 10s));
}

// It is running only once its pipe holds its Hello. The pipe sends no tree state before then, so a
// replica the shell opened at "running" in that gap started from an empty snapshot: a restarted
// mount's tick read nil until it was given up. Watched from the moment it changes, a few times.
TEST(AriSandbox, ItRunsOnlyOnceItsPipeHoldsItsHello) {
  ca::SandboxLauncher launcher(test_options());
  for (int i = 0; i < 4; ++i) {
    std::string why;
    const auto p = launcher.start("counter", &why);
    ASSERT_TRUE(p) << why;
    const auto end = std::chrono::steady_clock::now() + 60s;
    ca::SandboxState s = p->state();
    while (s == ca::SandboxState::starting && std::chrono::steady_clock::now() < end) {
      std::this_thread::yield();
      s = p->state();
    }
    ASSERT_EQ(s, ca::SandboxState::running) << p->reason();
    EXPECT_TRUE(p->transport()->have_peer_hello()) << "start " << i;
    p->close();
    ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 30.0)) << "start " << i;
  }
}

// 4.2: one that ignores close (it reads its pipe no more) is killed once its grace has passed, and
// the reason says so, apart from "closed".
TEST(AriSandbox, OneThatIgnoresCloseIsKilledAfterItsGrace) {
  ca::SandboxLauncher launcher(test_options());
  const auto p = launcher.start("deaf");
  ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  ASSERT_TRUE(p->ping(10.0));
  ASSERT_TRUE(p->send(msg("test.stop_reading")));
  std::this_thread::sleep_for(200ms);
  p->close();
  ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_EQ(p->reason(), "closed (killed after 500 ms)");
  EXPECT_TRUE(p->stopped_by_shell());
}

// ari-sandbox itself, from where the shell looks for it: next to the libcvc library.
TEST(AriSandbox, TheShellFindsItNextToLibcvcAndItAnswers) {
  const std::filesystem::path bin = ca::sandbox_binary();
  ASSERT_FALSE(bin.empty()) << "ari-sandbox next to the libcvc library";
  ca::SandboxLauncher launcher;
  const auto p = launcher.start("plain");
  ASSERT_TRUE(p);
  ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  EXPECT_EQ(p->hello().build_id, ca::sandbox_build_id());
  const std::vector<std::string> caps = p->hello().capabilities;
  EXPECT_EQ(std::find(caps.begin(), caps.end(), "test"), caps.end()) << "no test hooks in it";
  EXPECT_TRUE(p->ping(10.0));
}

// SH17d-7b a variant installed with its host is found from an install's prefix whose lib/ is a
// link to the libcvc the host runs with, as publish-cvcpkg.yml's ari-media check lays one out:
// bin/ with the program and the variant, libcvc's directory linked in as lib/, first on the
// loader's path. A copy of this program, run there with --sh17-where, finds the variant beside
// itself. macOS's dyld names libcvc by its real path, past the link, so looking beside libcvc
// alone found nothing there, and the shell started ari-sandbox, with no players (ari-media 4.0.21
// to 4.0.24 published no macOS package). The variant's name is made up: the build tree may hold
// ari-sandbox-media beside libcvc itself.
TEST(AriSandbox, AVariantInstalledBesideTheProgramIsFoundThroughALinkedLib) {
#if defined(_WIN32)
  GTEST_SKIP() << "a Windows install has cvc.dll in bin/, beside the program";
#else
  namespace fs = std::filesystem;
  const fs::path libdir = fs::canonical(CVC_TEST_LIBCVC_DIR); // libcvc's, from the build
  const fs::path self = cvc::process::self_path();
  ASSERT_FALSE(self.empty());
  const fs::path prefix = cvc_test::own_temp_path("sh17_prefix");
  fs::create_directories(prefix / "bin");
  fs::create_directory_symlink(libdir, prefix / "lib");
  const fs::path program = prefix / "bin" / self.filename();
  fs::copy_file(self, program);
  fs::permissions(program, fs::perms::owner_all, fs::perm_options::add);
  const char *name = "ari-sandbox-prefix-probe";
  std::ofstream(prefix / "bin" / name) << "a stand-in: only found, never run\n";
  const std::string want = cvc::process::path_utf8(fs::canonical(prefix / "bin" / name));

  cvc::process::RunRequest req;
  req.program = program;
  req.args = {"--sh17-where", name};
  req.timeout = 120;
  const std::string lib = cvc::process::path_utf8(prefix / "lib");
  const std::vector<std::string> loader = {"LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH"};
  for (char **e = environ; e && *e; ++e) {
    const std::string kv = *e;
    const std::string::size_type eq = kv.find('=');
    if (eq == std::string::npos || eq == 0)
      continue;
    const std::string key = kv.substr(0, eq);
    if (std::find(loader.begin(), loader.end(), key) == loader.end())
      req.env.emplace_back(key, kv.substr(eq + 1));
  }
  for (const std::string &key : loader) {
    const char *was = std::getenv(key.c_str());
    req.env.emplace_back(key, was && *was ? lib + ":" + was : lib);
  }
  const cvc::process::RunResult r = cvc::process::run(req);
  std::error_code ec;
  fs::remove_all(prefix, ec);
  ASSERT_TRUE(r.started) << r.error;
  ASSERT_EQ(r.code, 0) << r.signal << " " << r.err;
  std::string got = r.out;
  while (!got.empty() && (got.back() == '\n' || got.back() == '\r'))
    got.pop_back();
  EXPECT_EQ(got, want) << "libcvc is at " << libdir << "; the program at " << program;
#endif
}

// 4.2, 4.7: win32k lockdown (SH17e) needs a process that loads neither user32 nor gdi32. Its
// import closure has neither (each DLL that would load them delay-loaded by libcvc), and once it
// has warmed up and answered, neither is loaded in it.
TEST(AriSandbox, OnWindowsItImportsNoUser32OrGdi32) {
#if !defined(_WIN32)
  GTEST_SKIP() << "win32k is Windows'";
#else
  const std::filesystem::path bin = ca::sandbox_binary();
  ASSERT_FALSE(bin.empty());
  std::vector<std::string> missing;
  const std::map<std::string, std::string> closure = static_closure(bin, missing);
  EXPECT_GT(closure.size(), 3u);
  EXPECT_TRUE(closure.count("cvc.dll")) << "it links libcvc";
  for (const auto &[dll, how] : closure)
    EXPECT_FALSE(win32k_dll(dll)) << how;
  EXPECT_TRUE(missing.empty()) << "not found: " << missing.front();
  ca::SandboxLauncher launcher;
  const auto p = launcher.start("plain");
  ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  ASSERT_TRUE(p->ping(10.0));
  const std::vector<std::string> mods = p->modules();
  EXPECT_NE(std::find(mods.begin(), mods.end(), "cvc.dll"), mods.end());
  for (const std::string &m : mods)
    EXPECT_FALSE(win32k_dll(m)) << m << " is loaded in it";
#endif
}

TEST(AriSandbox, AnAriSandboxFromAnotherBuildIsRefused) {
  ca::SandboxOptions o = test_options();
  o.extra_args = {"--test-build-id", "4.0.0+0123456789ab.Other-1.0"};
  ca::SandboxLauncher launcher(o);
  const auto p = launcher.start("other");
  ASSERT_TRUE(p);
  EXPECT_FALSE(p->wait(ca::SandboxState::running, 60.0));
  EXPECT_EQ(p->state(), ca::SandboxState::stopped);
  EXPECT_EQ(p->reason(), "ari-sandbox is from another build");
  EXPECT_EQ(p->hello().build_id, "4.0.0+0123456789ab.Other-1.0");
  EXPECT_FALSE(launcher.fall_back(*p)) << "with no fallback, there is nothing to try again";
}

// SH17d a launcher with a fallback: its binary's processes from another build are refused as
// before, each worth trying again once the shell asks it to fall back, and from then on it starts
// its fallback, with its own arguments; one that runs, or stopped for another reason, is not.
TEST(AriSandbox, AFallbackReplacesABinaryFromAnotherBuildForGood) {
  ca::SandboxOptions o = test_options();
  o.fallback = o.binary;
  o.extra_args = {"--test-build-id", "4.0.0+0123456789ab.Other-1.0"};
  ca::SandboxLauncher launcher(o);
  const auto first = launcher.start("first");
  const auto second = launcher.start("second"); // started before the shell fell back
  ASSERT_TRUE(first && second);
  EXPECT_FALSE(first->wait(ca::SandboxState::running, 60.0));
  EXPECT_FALSE(second->wait(ca::SandboxState::running, 60.0));
  EXPECT_EQ(first->reason(), ca::kSandboxAnotherBuild);
  EXPECT_TRUE(launcher.fall_back(*first));
  EXPECT_TRUE(launcher.fall_back(*second)) << "refused so too, from its binary";
  const auto again = launcher.start("again");
  ASSERT_TRUE(again);
  ASSERT_TRUE(again->wait(ca::SandboxState::running, 60.0)) << again->reason();
  EXPECT_EQ(again->hello().build_id, ca::sandbox_build_id());
  EXPECT_EQ(again->confined(), ca::sandbox_processes_confined()) << "as its fallback's plan says";
  EXPECT_FALSE(launcher.fall_back(*again)) << "it runs";
  again->kill("killed: the test");
  ASSERT_TRUE(again->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_FALSE(launcher.fall_back(*again)) << "stopped for another reason, from the fallback";
}

// 4.2: it dies with the shell, whatever way the shell ends (the stand-in is killed outright), and
// it lived on after the thread that started it ended (the stand-in pinged it after).
TEST(AriSandbox, ItIsKilledWhenTheShellExitsAndOutlivesTheThreadThatStartedIt) {
  const std::filesystem::path self = cvc::process::self_path();
  ASSERT_FALSE(self.empty());
#if defined(_WIN32)
  const std::string cmd = "\"\"" + self.string() + "\" --sh17-helper\"";
  FILE *out = _popen(cmd.c_str(), "r");
#else
  const std::string cmd = "'" + self.string() + "' --sh17-helper";
  FILE *out = popen(cmd.c_str(), "r");
#endif
  ASSERT_NE(out, nullptr);
  char line[512] = {0};
  const bool got = std::fgets(line, sizeof(line), out) != nullptr;
  long long helper = 0, child = 0;
  int pong = 0;
  const bool parsed =
      got && std::sscanf(line, "helper %lld child %lld pong %d", &helper, &child, &pong) == 3;
  if (parsed) {
    EXPECT_TRUE(os_alive(child));
    EXPECT_EQ(pong, 1) << "it answered after the thread that started it had ended";
    os_kill_now(helper);
  }
#if defined(_WIN32)
  _pclose(out);
#else
  pclose(out);
#endif
  ASSERT_TRUE(parsed) << "the stand-in said: " << line;
  EXPECT_TRUE(wait_dead(child, 15s)) << "the sandbox process outlived its shell";
}

TEST(AriSandbox, ItLivesOnAfterTheThreadThatStartedItEnds) {
  ca::SandboxLauncher launcher(test_options());
  std::shared_ptr<ca::SandboxProcess> p;
  std::thread([&] { p = launcher.start("threaded"); }).join();
  ASSERT_TRUE(p);
  ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  std::this_thread::sleep_for(300ms);
  EXPECT_TRUE(p->ping(10.0));
  EXPECT_EQ(p->state(), ca::SandboxState::running);
}

TEST(AriSandbox, ACrashStopsItWithItsReasonAndTheLauncherRunsOn) {
  ca::SandboxLauncher launcher(test_options());
  const auto p = launcher.start("crashy");
  ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  ASSERT_TRUE(p->send(msg("test.crash")));
  ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_TRUE(contains(p->reason(), "it crashed")) << p->reason();
  EXPECT_FALSE(p->stopped_by_shell());
  EXPECT_FALSE(p->send(msg("ping"))) << "nothing is sent to a stopped one";
  const auto next = launcher.start("next");
  ASSERT_TRUE(next->wait(ca::SandboxState::running, 60.0)) << next->reason();
  EXPECT_TRUE(next->ping(10.0));
}

TEST(AriSandbox, ACrashAtStartUpStopsItBeforeHello) {
  ca::SandboxOptions o = test_options();
  o.extra_args = {"--test-crash-at-start"};
  ca::SandboxLauncher launcher(o);
  const auto p = launcher.start("early");
  EXPECT_FALSE(p->wait(ca::SandboxState::running, 60.0));
  EXPECT_EQ(p->state(), ca::SandboxState::stopped);
  EXPECT_TRUE(contains(p->reason(), "it crashed")) << p->reason();
  EXPECT_EQ(p->hello().protocol, 0) << "no Hello";
}

TEST(AriSandbox, AnExitIsSeenWithItsCode) {
  ca::SandboxLauncher launcher(test_options());
  const auto p = launcher.start("exits");
  ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  p->send(se::make_dict({{"k", se::value_t("test.exit")}, {"code", se::value_t(std::int64_t{7})}}));
  ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_EQ(p->reason(), "it exited (code 7)");
}

// ACV-5, SH17e: the shell writes a shard its process sends only where the shell itself is measured,
// as CVC_ARI_COVERAGE said when it started the process. Unmeasured, it drops the shard and writes
// nothing (not where the variable says once the process has started either), and the process runs
// on. The measured half shows the hook's shard is one the shell would write.
TEST(AriSandbox, AShellNotMeasuredDropsTheShardsItsProcessSends) {
  const char *was = std::getenv(se::kCoverageEnv);
  const std::string saved = was ? was : "";
  cvc_test::TempPath on{"sh17e_shards_on"}, later{"sh17e_shards_later"};
  const auto shards_in = [](const std::filesystem::path &d) {
    return std::filesystem::exists(d) ? se::read_shards(d.string()).size() : std::size_t{0};
  };
  {
    ca::set_coverage_env(on.string());
    ca::SandboxLauncher launcher(test_options());
    const auto p = launcher.start("measured");
    ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
    ASSERT_TRUE(p->send(msg("test.coverage")));
    EXPECT_TRUE(p->ping(10.0)) << p->reason();
    EXPECT_GE(shards_in(on), 1u) << "a measured shell writes it";
    // ACV-8: with the part of its counts each test made, as its process sent them.
    bool kept = false;
    for (const se::coverage_file &f : se::read_shards(on.string()))
      if (f.host == "ari-sandbox-test") {
        const auto t = f.tests.find({"sh17e.ari", "sandboxed"});
        const auto l = t == f.tests.end() ? se::coverage_layers{} : t->second;
        kept = l.count("runtime") == 1 && l.at("runtime").size() == 1 &&
               l.at("runtime")[0].counts == std::map<std::string, std::uint64_t>{{"realized", 1}};
      }
    EXPECT_TRUE(kept) << "the shard's tests are written";
  }
  ca::set_coverage_env(std::string());
  ca::SandboxLauncher launcher(test_options());
  const auto p = launcher.start("unmeasured");
  ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  ca::set_coverage_env(later.string()); // after it started: the shell went by the start
  ASSERT_TRUE(p->send(msg("test.coverage")));
  EXPECT_TRUE(p->ping(10.0)) << "it runs on: " << p->reason();
  EXPECT_EQ(p->state(), ca::SandboxState::running);
  EXPECT_EQ(shards_in(later), 0u) << "nothing written";
  ca::set_coverage_env(saved);
}

TEST(AriSandbox, NoHelloStopsItAtItsDeadline) {
  ca::SandboxOptions o = test_options();
  o.extra_args = {"--test-no-hello"};
  o.hello_timeout = 1.5;
  ca::SandboxLauncher launcher(o);
  const auto p = launcher.start("silent");
  ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_TRUE(contains(p->reason(), "no Hello in 1.5 s")) << p->reason();
}

// 4.8: one that stops reading is marked not responding, and once more than 4 MiB waits for it, is
// killed.
TEST(AriSandbox, OneThatStopsReadingIsKilled) {
  ca::SandboxOptions o = test_options();
  o.ping_interval = 0.1;
  o.hang_after = 0.5;
  ca::SandboxLauncher launcher(o);
  const auto p = launcher.start("stuck");
  ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  ASSERT_TRUE(p->ping(10.0));
  ASSERT_TRUE(p->send(msg("test.stop_reading")));
  for (int i = 0; i < 100 && p->responding(); ++i)
    std::this_thread::sleep_for(50ms);
  EXPECT_FALSE(p->responding()) << "no pong for 0.5 s";
  EXPECT_EQ(p->state(), ca::SandboxState::running) << "not responding is not stopped";
  const se::value_t pad = se::make_dict(
      {{"k", se::value_t("pad")}, {"bytes", se::make_bytes(std::string(256 * 1024, 'p'))}});
  int sent = 0;
  while (sent < 64 && p->send(pad))
    ++sent;
  EXPECT_LT(sent, 64) << "the queue refused past 4 MiB";
  ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_EQ(p->reason(), "killed: it stopped reading its pipe (more than 4 MiB waiting)");
}

// SH17-Q19: at most 16 at once; the 17th is refused, naming the limit, and one more starts once one
// has stopped.
TEST(AriSandbox, The17thIsRefusedNamingTheLimit) {
  ca::SandboxLauncher launcher(test_options());
  ASSERT_EQ(launcher.max_processes(), 16);
  std::vector<std::shared_ptr<ca::SandboxProcess>> ps;
  std::set<int> slots;
  for (int i = 0; i < 16; ++i) {
    std::string why;
    auto p = launcher.start("app" + std::to_string(i), &why);
    ASSERT_TRUE(p) << i << ": " << why;
    slots.insert(p->slot());
    ps.push_back(std::move(p));
  }
  EXPECT_EQ(slots.size(), 16u);
  std::string why;
  EXPECT_FALSE(launcher.start("app16", &why));
  EXPECT_EQ(why, "the shell already runs 16 sandbox processes, its limit (Settings)");
  for (const auto &p : ps)
    ASSERT_TRUE(p->wait(ca::SandboxState::running, 120.0)) << p->app() << ": " << p->reason();
  EXPECT_EQ(launcher.live(), 16);
  ps.front()->close();
  ASSERT_TRUE(ps.front()->wait(ca::SandboxState::stopped, 30.0));
  for (int i = 0; i < 200 && launcher.live() > 15; ++i)
    std::this_thread::sleep_for(20ms);
  const auto again = launcher.start("again", &why);
  ASSERT_TRUE(again) << why;
  EXPECT_EQ(again->slot(), ps.front()->slot()) << "the freed slot";
  launcher.set_max_processes(2);
  EXPECT_FALSE(launcher.start("over", &why)) << "a lower limit refuses, stopping none";
  EXPECT_EQ(why, "the shell already runs 2 sandbox processes, its limit (Settings)");
  EXPECT_EQ(ps.back()->state(), ca::SandboxState::running);
}

// 4.4: each draws its pids from a range of its own, slot << 24, above every pid the shell's own
// scheduler draws; two launchers (two shells in one process) keep their own slots.
TEST(AriSandbox, EachDrawsItsPidsFromARangeOfItsOwn) {
  ca::SandboxLauncher launcher(test_options()), other(test_options());
  const auto a = launcher.start("a"), b = launcher.start("b"), c = other.start("c");
  for (const auto &p : {a, b, c})
    ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  EXPECT_EQ(a->slot(), 1);
  EXPECT_EQ(b->slot(), 2);
  EXPECT_EQ(c->slot(), 1) << "another launcher's own slots";
  for (const auto &p : {a, b, c}) {
    const ca::SandboxHello h = p->hello();
    EXPECT_EQ(h.pid_base, p->pid_base());
    EXPECT_EQ(h.pid_base, std::int64_t{p->slot()} << 24);
    EXPECT_GE(h.warm_pid, h.pid_base);
    EXPECT_LT(h.warm_pid, h.pid_base + (std::int64_t{1} << 24));
  }
}

// SH17e-3: launchers of one shell program that fork at the same moment. A child in a cgroup of its
// own waits until the shell has moved it there; one that waited while it held another's pipe open
// kept that one waiting too, so neither said Hello. Each launcher's scope is open first, so the
// starts that follow fork together.
TEST(AriSandbox, LaunchersThatForkAtOnceAllStart) {
  constexpr int kLaunchers = 4, kRounds = 4;
  std::vector<std::unique_ptr<ca::SandboxLauncher>> launchers;
  std::vector<std::shared_ptr<ca::SandboxProcess>> ps;
  for (int i = 0; i < kLaunchers; ++i) {
    launchers.push_back(std::make_unique<ca::SandboxLauncher>(test_options()));
    ps.push_back(launchers.back()->start("first"));
  }
  for (const auto &p : ps)
    ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  for (int round = 0; round < kRounds; ++round) {
    ps.clear();
    for (const auto &l : launchers)
      ps.push_back(l->start("together"));
    for (const auto &p : ps)
      ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0))
          << "round " << round << ": " << p->reason();
  }
}

TEST(AriSandbox, ItsOutputGoesToItsLogRateLimited) {
  ca::SandboxOptions o = test_options();
  o.extra_args = {"--test-print", "3"};
  {
    ca::SandboxLauncher launcher(o);
    const auto p = launcher.start("chatty");
    ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
    std::vector<std::string> log;
    for (int i = 0; i < 200 && log.size() < 6; ++i) {
      std::this_thread::sleep_for(10ms);
      log = p->log();
    }
    for (const char *line : {"ari-sandbox-test stdout line 0", "ari-sandbox-test stderr line 2"})
      EXPECT_NE(std::find(log.begin(), log.end(), line), log.end()) << line;
  }
  o.extra_args = {"--test-print", "2000"};
  o.log_rate = 50;
  o.log_lines = 40;
  ca::SandboxLauncher launcher(o);
  const auto p = launcher.start("flood");
  ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  for (int i = 0; i < 300 && p->log_dropped() < 3000; ++i)
    std::this_thread::sleep_for(10ms);
  EXPECT_LE(p->log().size(), 40u);
  EXPECT_GE(p->log_dropped(), 3000u) << "past 50 lines a second, counted, not kept";
}

// 4.8 (SH17a measures the base): the idle process's private memory, recorded with the test's
// properties (and in ARIADNE_SHELL_SH17.md's notes on SH17a).
TEST(AriSandbox, TheIdleProcesssMemoryIsMeasured) {
  ca::SandboxLauncher launcher;
  const auto p = launcher.start("idle");
  ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  ASSERT_TRUE(p->ping(10.0));
  std::this_thread::sleep_for(500ms);
  const std::uint64_t bytes = p->memory();
#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
  EXPECT_GT(bytes, std::uint64_t{1} << 20);
#endif
  EXPECT_LT(bytes, std::uint64_t{1} << 30);
  RecordProperty("idle_private_bytes", std::to_string(bytes));
  std::printf("SH17a idle sandbox process: %.1f MiB private\n",
              static_cast<double>(bytes) / (1024.0 * 1024.0));
}

// ---- the shell ---------------------------------------------------------------------------
// A mounts: slot whose processes: setting is on: a document from a file opens once its process
// answers, never in the shell's process when its process cannot start, and stops alone when its
// process crashes.

namespace {

namespace fs = std::filesystem;

// Draws nothing, but opens every menu, so Quit <app> can be picked and Windows > Applications
// ticked.
struct ShellBackend : ca::Backend {
  std::string pick, toggle;
  std::map<std::string, bool> toggles; // label -> the tick it was drawn with
  std::set<std::string> titles;        // every window title drawn
  // Each window told to open behind others (next_window_behind), by its id: which, each time.
  std::map<std::string, std::vector<std::vector<std::string>>> behind;
  std::vector<std::string> behind_next;
  ca::Capabilities capabilities() const override {
    ca::Capabilities c;
    c.windows = true;
    c.menubar = true;
    return c;
  }
  bool begin_main_menu_bar() override { return true; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return true; }
  void end_menu() override {}
  bool begin_window(const char *title, const char *id, const ca::Size &, float, bool *) override {
    titles.insert(title);
    if (!behind_next.empty())
      behind[id].push_back(std::move(behind_next));
    behind_next.clear();
    return false;
  }
  void next_window_behind(const std::vector<std::string> &ids) override { behind_next = ids; }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const ca::Layout &, const char *) override { return false; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *) override {}
  void text_value(const char *, const std::string &) override {}
  void separator() override {}
  bool button(const char *) override { return false; }
  bool menu_item_action(const char *label) override { return pick == label; }
  ca::BoolEdit menu_item_toggle(const char *label, bool current) override {
    toggles[label] = current;
    if (toggle == label)
      return {true, true, !current};
    return {false, false, current};
  }
  ca::BoolEdit checkbox(const char *, bool current) override { return {false, false, current}; }
  ca::IntEdit slider_int(const char *, const char *, int current, int, int) override {
    return {false, false, current};
  }
  ca::DoubleEdit slider_double(const char *, const char *, double current, double, double,
                               const char *) override {
    return {false, false, current};
  }
  ca::IndexEdit combo(const char *, int current, const std::vector<std::string> &) override {
    return {false, false, current};
  }
  ca::StringEdit input_text(const char *, const char *, const std::string &current, bool) override {
    ca::StringEdit e;
    e.value = current;
    return e;
  }
};

const char *const kOwnShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
menubar:
  - menu: File
    items:
      - menu_item: Nothing
        on: (+ 1 1)
root:
  - mounts: apps
    processes: { bind: settings.processes }
)";

std::string boxed_doc(const std::string &name) {
  return "meta: { name: " + name + R"(, min_libcvc: "0.0.0" }
state: { ticks: 0 }
init: |
  (state-set "ran" 1)
on_tick: |
  (state-set "ticks" (+ (int (state-get "ticks")) 1))
root:
  - window: )" +
         name +
         R"(
    id: main
    children:
      - text: hello from its own process
)";
}

fs::path write_doc(const fs::path &dir, const std::string &name, const std::string &text) {
  fs::create_directories((dir / name).parent_path());
  std::ofstream(dir / name, std::ios::binary) << text;
  return dir / name;
}

std::string val(cvc::app &app, const std::string &path) {
  cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? n->value() : std::string();
}

bool posted(cvc::app &app, const std::string &part) {
  for (const cvc::notification_entry &e : cvc::notifications(app))
    if (contains(e.text, part))
      return true;
  return false;
}

// SH17d-6 a scene adapter that draws mounts by reading the mesh each node's source: names, as
// cvcGL's does (read_scene_node_geometry): for a mount whose application runs in a process of its
// own, there. It records each mount's nodes' ids and processes, and its first mesh's points.
struct SourceReadingScene : ca::SceneAdapter {
  cvc::app &app;
  explicit SourceReadingScene(cvc::app &a) : app(a) {}
  std::map<std::string, std::vector<std::string>> processes; // by mount: each node's
  std::map<std::string, std::vector<std::string>> ids;       // by mount: each node's
  std::map<std::string, std::size_t> points;                 // by mount: its first node's
  std::vector<std::string> warns;
  void realize(const ca::Scene &, const std::string &, std::vector<std::string> *) override {}
  bool draws_mounts() const override { return true; }
  bool realize_mount(const std::string &id, const ca::Scene &scene, const std::vector<ca::Scene> &,
                     const std::string &, std::vector<std::string> *) override {
    for (const ca::SceneNode &n : scene.nodes) {
      processes[id].push_back(n.process);
      ids[id].push_back(n.id);
      if (n.source_file.empty())
        continue; // a procedural node: nothing to read
      cvc::geometry g;
      std::shared_ptr<const cvc::height_field> field;
      if (ca::read_scene_node_geometry(app, n, g, field, &warns) && !points.count(id))
        points[id] = g.const_points().size();
    }
    return true;
  }
  void sync_visibility(cvc::app &) override {}
  void tick() override {}
};

const char *const kLitDoc = R"(meta: { name: Lit, min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: tri
      source: { file: tri.off }
    - node: forest
      type: forest_trees
      count: 100000
root:
  - window: Lit
    id: main
    children:
      - text: lit
)";

struct OwnProcessShell : ::testing::Test {
  fs::path dir;
  cvc::app app;
  ShellBackend be;
  std::unique_ptr<ca::SceneAdapter> scene; // the shell's, when a case gives it one before start()
  std::unique_ptr<ca::AppRuntime> art;
  void SetUp() override {
    dir = cvc_test::own_temp_path(
        "ari_sandbox_shell_" +
        std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    fs::remove_all(dir);
    fs::create_directories(dir);
  }
  void TearDown() override {
    art.reset();
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  // The shell, with its processes: setting `own` (and `max`, when not 0).
  void start(bool own = true, ca::SandboxOptions o = test_options(), int max = 0) {
    start_leaf(own ? "1" : "0", o, max);
  }
  // The same, with `own` as the leaf holds it: 1, 0, confined, or nullptr for none (its default).
  void start_leaf(const char *own, ca::SandboxOptions o = test_options(), int max = 0) {
    const fs::path shell = write_doc(dir, "shell.ari", kOwnShell);
    art = std::make_unique<ca::AppRuntime>(app, "ui.shell", scene.get());
    art->set_backend(be);
    art->runtime().set_sandbox_options(o);
    cvc::state &tree = cvc::state::instance(app);
    if (own)
      tree("ui.shell.settings.processes.own").value(own);
    if (max > 0)
      tree("ui.shell.settings.processes.max").value(std::to_string(max));
    art->load(shell.string());
  }
  void set(const std::string &leaf, const std::string &v) {
    cvc::state::instance(app)("ui.shell.settings.processes." + leaf).value(v);
  }
  ca::Runtime &rt() { return art->runtime(); }
  template <class Pred> bool pump_until(Pred pred, int ms = 60000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
      rt().render();
      art->drain();
      if (pred())
        return true;
      std::this_thread::sleep_for(2ms);
    }
    return pred();
  }
  void pump_for(std::chrono::milliseconds d) {
    const auto end = std::chrono::steady_clock::now() + d;
    while (std::chrono::steady_clock::now() < end) {
      rt().render();
      art->drain();
      std::this_thread::sleep_for(2ms);
    }
  }
  // Open document `doc` (in the test's directory: a file: principal) as entry `as`; its first
  // status once the shell has looked at it.
  std::string open(const std::string &as, const fs::path &doc) {
    cvc::state::instance(app)("ui.shell.apps." + as + ".uri").value(doc.generic_string());
    pump_until([&] { return !status(as).empty(); });
    return status(as);
  }
  std::string status(const std::string &as) { return val(app, "ui.shell.apps." + as + ".status"); }
  std::string error(const std::string &as) { return val(app, "ui.shell.apps." + as + ".error"); }
  std::string key(const std::string &as, const std::string &k) {
    return val(app, "ui.shell.includes." + as + "." + k);
  }
  std::shared_ptr<ca::SandboxProcess> process(const std::string &as) {
    return rt().sandbox_process("ui.shell.includes." + as);
  }
  void click_menu(const std::string &label) {
    be.pick = label;
    rt().render();
    art->drain();
    be.pick.clear();
  }
  void tick(const std::string &label) {
    be.toggle = label;
    rt().render();
    art->drain();
    be.toggle.clear();
  }
};

} // namespace

TEST(AriSandboxLoader, ASlotsProcessesIsReadAndABadOneWarns) {
  cvc::app app;
  const ca::LoadResult r = ca::load_string(app, R"(meta: { name: S, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    processes: { bind: s.processes, own: true, max: 4 }
  - mounts: more
    processes: { own: maybe, refuse_unconfined: often, max: lots, colour: blue }
  - mounts: none
  - mounts: confined
    processes: { own: confined, refuse_unconfined: true }
  - mounts: never
    processes: { own: false }
)");
  ASSERT_TRUE(r.ok) << r.error;
  std::map<std::string, const ca::Widget *> slots;
  std::vector<const ca::Widget *> todo{&r.root};
  while (!todo.empty()) {
    const ca::Widget *w = todo.back();
    todo.pop_back();
    if (w->kind == ca::Kind::Mounts)
      slots[w->bind] = w;
    for (const ca::Widget &c : w->children)
      todo.push_back(&c);
  }
  ASSERT_EQ(slots.size(), 5u);
  using Own = ca::ProcessesSpec::Own;
  const ca::ProcessesSpec *a = slots["apps"]->mounts->processes.get();
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->bind, "s.processes");
  EXPECT_EQ(a->own, Own::on);
  EXPECT_FALSE(a->refuse_unconfined) << "off by default";
  EXPECT_EQ(a->max, 4);
  const ca::ProcessesSpec *b = slots["more"]->mounts->processes.get();
  ASSERT_NE(b, nullptr) << "a bad block keeps the defaults";
  EXPECT_EQ(b->own, Own::confined) << "SH17e-6: on by default where the platform confines it";
  EXPECT_FALSE(b->refuse_unconfined);
  EXPECT_EQ(b->max, 16);
  EXPECT_EQ(slots["none"]->mounts->processes, nullptr) << "no block: every document in process";
  const ca::ProcessesSpec *c = slots["confined"]->mounts->processes.get();
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(c->own, Own::confined);
  EXPECT_TRUE(c->refuse_unconfined);
  ASSERT_NE(slots["never"]->mounts->processes, nullptr);
  EXPECT_EQ(slots["never"]->mounts->processes->own, Own::off);
  std::string warnings;
  for (const std::string &w : r.warnings)
    warnings += w + "\n";
  EXPECT_TRUE(contains(warnings, "processes: own: is true, false or confined")) << warnings;
  EXPECT_TRUE(contains(warnings, "processes: refuse_unconfined: is true or false")) << warnings;
  EXPECT_TRUE(contains(warnings, "processes: max: is a whole number")) << warnings;
  EXPECT_TRUE(
      contains(warnings, "processes: 'colour' is not one of bind, own, refuse_unconfined, max"))
      << warnings;
}

// The schema (ari.v1.schema.json, with #1663's rules) takes the block as the loader does, and
// points at each bad key.
TEST(AriSandboxLoader, TheSchemaTakesASlotsProcessesAndFindsItsMistakes) {
  if (!ca::have_yaml() || !ca::have_jsonschema())
    GTEST_SKIP() << "libcvc built without yaml-cpp or json-schema-validator";
  cvc::app app;
  const ca::ValidationResult good =
      ca::validate_string(app, R"(meta: { name: S, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    processes: { bind: s.processes, own: true, max: 4 }
  - mounts: more
    processes: { own: false }
  - mounts: most
    processes: { own: confined, refuse_unconfined: true }
)");
  std::string issues;
  for (const ca::SchemaIssue &i : good.issues)
    issues += "\n  " + i.text();
  EXPECT_TRUE(good.ok()) << good.error << issues;
  const ca::ValidationResult bad =
      ca::validate_string(app, R"(meta: { name: S, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    processes: { own: maybe, refuse_unconfined: often, max: 200, colour: blue }
)");
  ASSERT_TRUE(bad.checked) << bad.error;
  std::set<std::string> pointers;
  for (const ca::SchemaIssue &i : bad.issues)
    pointers.insert(i.pointer);
  for (const char *p :
       {"/root/0/processes/own", "/root/0/processes/refuse_unconfined", "/root/0/processes/max"})
    EXPECT_TRUE(pointers.count(p)) << p << " in" << [&] {
      std::string s;
      for (const std::string &q : pointers)
        s += " " + q;
      return s;
    }();
  EXPECT_FALSE(bad.ok());
}

TEST_F(OwnProcessShell, OffItRunsInThisProcess) {
  start(false);
  const fs::path doc = write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"));
  EXPECT_EQ(open("boxed", doc), "open") << "in this process, at once";
  EXPECT_EQ(key("boxed", "ran"), "1");
  EXPECT_EQ(process("boxed"), nullptr);
}

// SH17e-6 (SH17-Q10): own is on by default where the platform confines the processes the shell
// starts. SandboxOptions::platform_confines stands for that platform where this one is not; its
// processes are still this platform's (confine off: unconfined, so badged on every platform).
TEST_F(OwnProcessShell, ItsOwnIsOnByDefaultWhereThePlatformConfinesItsProcesses) {
  ca::SandboxOptions o = test_options();
  o.platform_confines = true;
  o.confine = false;
  start_leaf(nullptr, o);
  const fs::path doc = write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"));
  EXPECT_EQ(open("boxed", doc), "starting") << "no own leaf: its own process";
  ASSERT_TRUE(pump_until([&] { return status("boxed") == "open"; })) << error("boxed");
  ASSERT_TRUE(process("boxed"));
  EXPECT_EQ(val(app, "ui.shell.apps.boxed.badge"), "not isolated") << "its process is unconfined";
  // `confined`, the leaf's third value, is the default written down; 0 and 1 are kept as chosen.
  set("own", "confined");
  EXPECT_EQ(open("again", write_doc(dir, "apps/again.ari", boxed_doc("Again"))), "starting");
  ASSERT_TRUE(pump_until([&] { return status("again") == "open"; })) << error("again");
  EXPECT_TRUE(process("again"));
  set("own", "0");
  EXPECT_EQ(open("here", write_doc(dir, "apps/here.ari", boxed_doc("Here"))), "open");
  EXPECT_EQ(process("here"), nullptr) << "0 keeps it in this process";
  EXPECT_EQ(val(app, "ui.shell.apps.here.badge"), "");
}

// SH17e-6: where the platform confines none, own is off by default: such a document runs in this
// process, unbadged as before SH17e, and a document runs in a process of its own (badged not
// isolated) only where own says 1. A shell that starts no process at all is the same.
TEST_F(OwnProcessShell, ItsOwnIsOffByDefaultWhereThePlatformConfinesNone) {
  ca::SandboxOptions o = test_options();
  o.platform_confines = false;
  o.confine = false;
  start_leaf(nullptr, o);
  EXPECT_EQ(open("boxed", write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"))), "open")
      << "no own leaf: in this process, at once";
  EXPECT_EQ(key("boxed", "ran"), "1");
  EXPECT_EQ(process("boxed"), nullptr);
  EXPECT_EQ(val(app, "ui.shell.apps.boxed.badge"), "");
  set("own", "confined");
  EXPECT_EQ(open("same", write_doc(dir, "apps/same.ari", boxed_doc("Same"))), "open");
  EXPECT_EQ(process("same"), nullptr);
  set("own", "1");
  EXPECT_EQ(open("own", write_doc(dir, "apps/own.ari", boxed_doc("Own"))), "starting");
  ASSERT_TRUE(pump_until([&] { return status("own") == "open"; })) << error("own");
  EXPECT_TRUE(process("own"));
  EXPECT_EQ(val(app, "ui.shell.apps.own.badge"), "not isolated");
}

// SH17e-6 (SH17-Q9): with refuse_unconfined, a document that would run not isolated is refused
// instead, saying why and which setting refused it, before any of it runs. Here the platform
// confines none (as the stand-in above), and the shell, in the second half, starts no process.
// With own 0 nothing is badged, so nothing is refused; with the setting off it opens badged.
TEST_F(OwnProcessShell, ADocumentThatWouldRunNotIsolatedIsRefusedWhereTheSettingSaysSo) {
  ca::SandboxOptions o = test_options();
  o.platform_confines = false;
  o.confine = false;
  start_leaf("1", o);
  set("refuse_unconfined", "1");
  EXPECT_EQ(open("boxed", write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"))), "refused");
  EXPECT_NE(error("boxed").find("this platform does not confine the processes the shell starts, "
                                "and the shell refuses documents that would run not isolated "
                                "(its Refuse documents that would run not isolated setting)"),
            std::string::npos)
      << error("boxed");
  EXPECT_EQ(process("boxed"), nullptr) << "no process was started for it";
  EXPECT_TRUE(key("boxed", "ran").empty()) << "nothing of it ran";
  EXPECT_TRUE(posted(app, "Not opened: "));
  set("own", "0");
  EXPECT_EQ(open("here", write_doc(dir, "apps/here.ari", boxed_doc("Here"))), "open")
      << "own off: in this process, as chosen";
  set("own", "1");
  set("refuse_unconfined", "0");
  EXPECT_EQ(open("badged", write_doc(dir, "apps/badged.ari", boxed_doc("Badged"))), "starting");
  ASSERT_TRUE(pump_until([&] { return status("badged") == "open"; })) << error("badged");
  EXPECT_EQ(val(app, "ui.shell.apps.badged.badge"), "not isolated");
}

TEST_F(OwnProcessShell, ADocumentIsRefusedWhenTheShellStartsNoProcessForIt) {
  ca::SandboxOptions o = test_options();
  o.available = false; // as a build without protobuf is
  start_leaf(nullptr, o);
  EXPECT_EQ(open("plain", write_doc(dir, "apps/plain.ari", boxed_doc("Plain"))), "open");
  EXPECT_EQ(val(app, "ui.shell.apps.plain.badge"), "") << "own off by default: unbadged";
  set("own", "1");
  EXPECT_EQ(open("badged", write_doc(dir, "apps/badged.ari", boxed_doc("Badged"))), "open");
  EXPECT_EQ(val(app, "ui.shell.apps.badged.badge"), "not isolated") << "in this process";
  set("refuse_unconfined", "1");
  EXPECT_EQ(open("boxed", write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"))), "refused");
  EXPECT_NE(error("boxed").find("this shell starts no process of its own for it, and the shell "
                                "refuses documents that would run not isolated"),
            std::string::npos)
      << error("boxed");
  EXPECT_TRUE(key("boxed", "ran").empty());
}

// SH17e-6: the platform confines its processes, so the document's process is started, but the one
// that answers is not confined (here confine is off): in a slot that refuses such documents it is
// closed at its Hello and the document refused, naming its binary, before any of it runs. The
// shell applies none of its process's state, and shows none of its windows, before the refusal
// (coordinator 2026-12-19): nothing of it reached the tree.
TEST_F(OwnProcessShell, AProcessThatAnswersUnconfinedIsClosedAndItsDocumentRefused) {
  ca::SandboxOptions o = test_options();
  o.platform_confines = true;
  o.confine = false;
  start_leaf(nullptr, o);
  set("refuse_unconfined", "1");
  EXPECT_EQ(open("boxed", write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"))), "starting")
      << "its process starts: the platform confines them";
  ASSERT_TRUE(pump_until([&] { return status("boxed") == "refused"; })) << status("boxed");
  const std::string stem = test_options().binary.stem().string();
  EXPECT_NE(error("boxed").find("its process is not confined (" + stem +
                                "), and the shell refuses documents that would run not isolated"),
            std::string::npos)
      << error("boxed");
  EXPECT_EQ(process("boxed"), nullptr) << "its process was closed";
  EXPECT_TRUE(key("boxed", "ran").empty()) << "nothing of it ran";
  pump_for(300ms); // and nothing of it comes after the refusal
  cvc::state *under = cvc::state::instance(app).findDescendant("ui.shell.includes.boxed");
  EXPECT_TRUE(!under || under->numChildren() == 0)
      << "nothing of its process's state reached the tree: "
      << ::testing::PrintToString(under ? under->children() : std::vector<std::string>{});
  for (const std::string &t : be.titles)
    EXPECT_EQ(t.find("Boxed"), std::string::npos) << "a window of it was shown: " << t;
  EXPECT_EQ(status("boxed"), "refused");
}

// SH17e-6 on a platform that confines its processes: the default starts its own process, which
// the OS confines, so it is not badged, and the setting that refuses documents that would run not
// isolated lets it open.
TEST_F(OwnProcessShell, WhereThePlatformConfinesItsProcessesTheDefaultOpensItConfined) {
  if (!ca::sandbox_processes_confined())
    GTEST_SKIP() << "this platform does not confine its processes yet (SH17e): the stand-ins above "
                    "cover it";
  start_leaf(nullptr);
  set("refuse_unconfined", "1");
  EXPECT_EQ(open("boxed", write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"))), "starting");
  ASSERT_TRUE(pump_until([&] { return status("boxed") == "open"; })) << error("boxed");
  ASSERT_TRUE(process("boxed"));
  EXPECT_TRUE(process("boxed")->confined());
  EXPECT_EQ(val(app, "ui.shell.apps.boxed.badge"), "");
}

TEST_F(OwnProcessShell, ItOpensOnceItsProcessAnswers) {
  // A slow start (1.5 s before its Hello), so the shell is seen holding it however fast or slow
  // its frames go: a frame's reconcile passes can outlast a fast child's start on a slow runner.
  ca::SandboxOptions o = test_options();
  o.extra_args = {"--test-start-delay", "1500"};
  start(true, o);
  const fs::path doc = write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"));
  EXPECT_EQ(open("boxed", doc), "starting");
  EXPECT_TRUE(key("boxed", "ran").empty()) << "nothing of it runs before its process answers";
  pump_for(300ms);
  EXPECT_EQ(status("boxed"), "starting") << "held while its process starts";
  EXPECT_TRUE(key("boxed", "ran").empty());
  ASSERT_TRUE(process("boxed"));
  ASSERT_TRUE(pump_until([&] { return status("boxed") == "open"; })) << error("boxed");
  // Its init: ran in its process, which sends a program's writes before its end, and the shell
  // applies them before it takes the end that opens it: what init: wrote is here when it opens.
  EXPECT_EQ(key("boxed", "ran"), "1");
  const auto p = process("boxed");
  ASSERT_TRUE(p);
  EXPECT_EQ(p->state(), ca::SandboxState::running);
  EXPECT_EQ(p->hello().app, "boxed");
  EXPECT_TRUE(os_alive(p->os_pid()));
  EXPECT_TRUE(p->ping(10.0));
  // A catalog's document runs as local: in this process, setting or not.
  const fs::path local = write_doc(dir, "cat/local.ari", boxed_doc("Local"));
  cvc::state::instance(app)("ui.shell.apps.local.catalog").value("1");
  EXPECT_EQ(open("local", local), "open");
  EXPECT_EQ(process("local"), nullptr);
}

// 4.2: the applications' windows stack in the order they were asked for, whichever process answers
// first. The first one's process is held until the second is open: its window then opens behind the
// second's, told so once. A window it opens later is told nothing, nor is an application asked for
// after both, nor the first when it is opened again after Quit, which asks for it anew.
TEST_F(OwnProcessShell, TheOneThatAnswersLastOpensBehindThoseAskedForAfterIt) {
  ca::SandboxOptions o = test_options();
  o.extra_args = {"--test-hold", "first", (dir / "go").string()};
  o.confine = false;
  o.hello_timeout = 120.0;
  start(true, o);
  const std::string more = R"(  - window: Details
    id: details
    children:
      - text: details
)";
  for (const char *as : {"first", "second", "third"}) {
    write_doc(dir, std::string("apps/") + as + ".ari", boxed_doc(as) + more);
    cvc::state::instance(app)(std::string("ui.shell.includes.") + as + ".tree.details.open")
        .value("0");
  }
  EXPECT_EQ(open("first", dir / "apps/first.ari"), "starting");
  open("second", dir / "apps/second.ari");
  ASSERT_TRUE(pump_until([&] { return status("second") == "open"; })) << error("second");
  pump_for(50ms);
  EXPECT_EQ(status("first"), "starting") << "held";
  EXPECT_TRUE(be.behind.empty()) << "nothing asked for after the second is open";

  std::ofstream(dir / "go").put('1');
  ASSERT_TRUE(pump_until([&] { return status("first") == "open"; })) << error("first");
  pump_for(50ms);
  const std::string first = "main@ui.shell.includes.first",
                    second = "main@ui.shell.includes.second";
  ASSERT_EQ(be.behind.size(), 1u);
  ASSERT_EQ(be.behind.count(first), 1u);
  ASSERT_EQ(be.behind[first].size(), 1u) << "once, as it opens";
  for (const std::string &id : be.behind[first][0])
    EXPECT_EQ(id, second);
  EXPECT_FALSE(be.behind[first][0].empty());

  be.behind.clear();
  cvc::state::instance(app)("ui.shell.includes.first.tree.details.open").value("1");
  pump_for(50ms);
  open("third", dir / "apps/third.ari");
  ASSERT_TRUE(pump_until([&] { return status("third") == "open"; })) << error("third");
  pump_for(50ms);
  EXPECT_TRUE(be.behind.empty());

  const auto quit = process("first");
  click_menu("Quit first");
  ASSERT_TRUE(quit->wait(ca::SandboxState::stopped, 30.0));
  pump_for(50ms);
  tick("first");
  ASSERT_TRUE(pump_until([&] { return process("first") && process("first") != quit; }));
  ASSERT_TRUE(pump_until([&] { return status("first") == "open" && be.toggles["first"]; }))
      << status("first");
  pump_for(50ms);
  EXPECT_TRUE(be.behind.empty()) << "asked for again, after the others";
}

// ... and the terminals draw them so: FTXUI by its own stack, tvision by where the host is told to
// put the new window (HostedWindow::behind).
TEST_F(OwnProcessShell, TheTerminalHostsStackThemInTheOrderTheyWereAskedFor) {
  if (!ca::FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const auto doc = [](const std::string &name) {
    return "meta: { name: " + name + R"(, min_libcvc: "0.0.0" }
root:
  - window: Same
    id: main
    pos: [80, 80]
    size: [320, 160]
    children:
      - text: body of )" +
           name + "\n";
  };
  for (const bool tvision : {false, true}) {
    if (tvision && !ca::TvisionBackend::available())
      continue;
    SCOPED_TRACE(tvision ? "tvision" : "FTXUI");
    const fs::path at = dir / (tvision ? "tvision" : "ftxui");
    const fs::path shell = write_doc(at, "shell.ari", kOwnShell);
    cvc::app term_app;
    std::unique_ptr<ca::FtxuiBackend> be;
    if (tvision)
      be = std::make_unique<ca::TvisionBackend>();
    else
      be = std::make_unique<ca::FtxuiBackend>();
    ca::SandboxOptions o = test_options();
    o.extra_args = {"--test-hold", "first", (at / "go").string()};
    o.confine = false;
    o.hello_timeout = 120.0;
    auto term = std::make_unique<ca::AppRuntime>(term_app, "ui.shell");
    term->set_backend(*be);
    term->runtime().set_sandbox_options(o);
    cvc::state &tree = cvc::state::instance(term_app);
    tree("ui.shell.settings.processes.own").value("1");
    term->load(shell.string());
    std::string screen;
    std::vector<std::string> behind; // what the host is told of the first one's window
    const auto draw = [&] {
      screen = be->render_to_string(term->runtime(), 100, 30);
      for (const ca::FtxuiBackend::HostedWindow &w : be->hosted_windows())
        if (w.id == "main@ui.shell.includes.first" && !w.behind.empty())
          behind = w.behind;
      term->drain();
    };
    const auto opened = [&](const std::string &as) {
      const auto end = std::chrono::steady_clock::now() + 60s;
      while (std::chrono::steady_clock::now() < end &&
             val(term_app, "ui.shell.apps." + as + ".status") != "open") {
        draw();
        std::this_thread::sleep_for(5ms);
      }
      for (int i = 0; i < 3; ++i)
        draw();
      return val(term_app, "ui.shell.apps." + as + ".status") == "open";
    };
    for (const char *as : {"first", "second"})
      tree(std::string("ui.shell.apps.") + as + ".uri")
          .value(write_doc(at, std::string(as) + ".ari", doc(as)).generic_string());
    ASSERT_TRUE(opened("second"));
    EXPECT_EQ(val(term_app, "ui.shell.apps.first.status"), "starting") << "held";
    std::ofstream(at / "go").put('1');
    ASSERT_TRUE(opened("first"));
    if (tvision) {
      ASSERT_FALSE(behind.empty());
      for (const std::string &id : behind)
        EXPECT_EQ(id, "main@ui.shell.includes.second");
    } else {
      EXPECT_TRUE(contains(screen, "body of second")) << screen;
      EXPECT_FALSE(contains(screen, "body of first")) << "the second's window covers it\n"
                                                      << screen;
    }
    term.reset();
  }
}

// 4.7: an application whose process the OS does not confine (a platform SH17e has not reached, or,
// as here, SandboxOptions::confine off) is badged "not isolated", in its entry's badge and after
// its window's title: from its first process and from the one it gets when opened again after
// Quit. A catalog's document runs in this process, with no badge.
TEST_F(OwnProcessShell, ItsBadgeSaysNotIsolatedWhileTheOSDoesNotConfineItsProcess) {
  ca::SandboxOptions o = test_options();
  o.confine = false;
  start(true, o);
  const fs::path doc = write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"));
  open("boxed", doc);
  ASSERT_TRUE(pump_until([&] { return status("boxed") == "open"; })) << error("boxed");
  const auto first = process("boxed");
  ASSERT_TRUE(first);
  EXPECT_FALSE(first->confined()) << "started unconfined";
  EXPECT_EQ(val(app, "ui.shell.apps.boxed.badge"), "not isolated");
  EXPECT_TRUE(pump_until([&] { return be.titles.count("Boxed [not isolated]") != 0; }))
      << "after its window's title";
  click_menu("Quit Boxed");
  ASSERT_TRUE(first->wait(ca::SandboxState::stopped, 30.0));
  tick("Boxed");
  ASSERT_TRUE(pump_until([&] {
    return process("boxed") && process("boxed") != first && status("boxed") == "open" &&
           be.toggles["Boxed"];
  })) << status("boxed");
  EXPECT_FALSE(process("boxed")->confined());
  EXPECT_EQ(val(app, "ui.shell.apps.boxed.badge"), "not isolated") << "opened again";
  const fs::path local = write_doc(dir, "cat/local.ari", boxed_doc("Local"));
  cvc::state::instance(app)("ui.shell.apps.local.catalog").value("1");
  EXPECT_EQ(open("local", local), "open");
  EXPECT_EQ(process("local"), nullptr);
  EXPECT_EQ(val(app, "ui.shell.apps.local.badge"), "");
}

// 4.7, SH17e: where the OS confines its process, an application has no "not isolated" badge, in
// its entry or after its window's title, from its first process and from the one it gets when
// opened again after Quit.
TEST_F(OwnProcessShell, ItsBadgeGoesWhereTheOSConfinesItsProcess) {
  if (!ca::sandbox_processes_confined())
    GTEST_SKIP() << "this platform does not confine its processes yet (SH17e)";
  start();
  const fs::path doc = write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"));
  open("boxed", doc);
  ASSERT_TRUE(pump_until([&] { return status("boxed") == "open"; })) << error("boxed");
  const auto first = process("boxed");
  ASSERT_TRUE(first);
  EXPECT_TRUE(first->confined());
  EXPECT_EQ(val(app, "ui.shell.apps.boxed.badge"), "");
  EXPECT_TRUE(pump_until([&] { return be.titles.count("Boxed") != 0; })) << "its title alone";
  EXPECT_EQ(be.titles.count("Boxed [not isolated]"), 0u);
  click_menu("Quit Boxed");
  ASSERT_TRUE(first->wait(ca::SandboxState::stopped, 30.0));
  tick("Boxed");
  ASSERT_TRUE(pump_until([&] {
    return process("boxed") && process("boxed") != first && status("boxed") == "open" &&
           be.toggles["Boxed"];
  })) << status("boxed");
  EXPECT_TRUE(process("boxed")->confined());
  EXPECT_EQ(val(app, "ui.shell.apps.boxed.badge"), "") << "opened again";
}

// 4.1, SH17-Q9: a process that cannot start stops the application; it never opens in the shell's
// process instead.
TEST_F(OwnProcessShell, AStartUpCrashStopsItAndNeverOpensItInThisProcess) {
  ca::SandboxOptions o = test_options();
  o.extra_args = {"--test-start-delay", "1500", "--test-crash-at-start"}; // seen starting first
  start(true, o);
  const fs::path doc = write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"));
  EXPECT_EQ(open("boxed", doc), "starting");
  ASSERT_TRUE(pump_until([&] { return status("boxed") == "stopped"; })) << status("boxed");
  EXPECT_TRUE(contains(error("boxed"), "it crashed")) << error("boxed");
  EXPECT_TRUE(posted(app, "Not opened: " + doc.generic_string() + ": it crashed"));
  pump_for(500ms);
  EXPECT_EQ(status("boxed"), "stopped") << "nothing restarts it";
  EXPECT_TRUE(key("boxed", "ran").empty()) << "its init: never ran here";
  EXPECT_EQ(process("boxed"), nullptr);
  for (const ca::Runtime::MountState &m : rt().mounts())
    EXPECT_FALSE(m.mounted) << m.scope;
}

// 4.8: a crash stops that application alone, with its reason, and the feed says so; the shell and
// its other applications run on, and opening it again starts another process.
TEST_F(OwnProcessShell, ACrashStopsItWithItsReasonAndTheShellRunsOn) {
  start();
  const fs::path a = write_doc(dir, "apps/a.ari", boxed_doc("Alpha"));
  const fs::path b = write_doc(dir, "apps/b.ari", boxed_doc("Beta"));
  open("alpha", a);
  open("beta", b);
  ASSERT_TRUE(pump_until([&] { return status("alpha") == "open" && status("beta") == "open"; }))
      << error("alpha") << error("beta");
  ASSERT_TRUE(
      pump_until([&] { return !key("alpha", "ticks").empty() && key("alpha", "ticks") != "0"; }));
  const auto first = process("alpha");
  ASSERT_TRUE(first->send(msg("test.crash")));
  ASSERT_TRUE(pump_until([&] { return status("alpha") == "stopped"; })) << status("alpha");
  EXPECT_TRUE(contains(error("alpha"), "it crashed")) << error("alpha");
  EXPECT_TRUE(posted(app, "Alpha stopped: it crashed")) << "the feed says so";
  EXPECT_EQ(process("alpha"), nullptr);
  const std::string ticks = key("alpha", "ticks");
  pump_for(300ms);
  EXPECT_EQ(key("alpha", "ticks"), ticks) << "its programs stopped with it";
  EXPECT_EQ(status("beta"), "open");
  ASSERT_TRUE(process("beta"));
  EXPECT_EQ(process("beta")->state(), ca::SandboxState::running);
  const std::string beta = key("beta", "ticks");
  pump_for(300ms);
  EXPECT_NE(key("beta", "ticks"), beta) << "the other application runs on";
  // Windows > Applications > Alpha: another process, then it runs again, its state kept.
  tick("Alpha");
  ASSERT_TRUE(pump_until([&] { return status("alpha") == "open" && process("alpha"); }))
      << status("alpha") << " " << error("alpha");
  EXPECT_NE(process("alpha")->os_pid(), first->os_pid());
  pump_for(300ms);
  EXPECT_NE(key("alpha", "ticks"), ticks) << "it runs again";
}

// 4.2: Quit ends the OS process; opening it again starts another, and it runs once that answers.
TEST_F(OwnProcessShell, QuitEndsItsProcessAndOpeningItAgainStartsAnother) {
  start();
  const fs::path doc = write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"));
  open("boxed", doc);
  ASSERT_TRUE(pump_until([&] { return status("boxed") == "open"; })) << error("boxed");
  const auto first = process("boxed");
  click_menu("Quit Boxed");
  ASSERT_TRUE(first->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_TRUE(ended_at_close(first->reason())) << first->reason();
  EXPECT_TRUE(first->stopped_by_shell());
  pump_for(200ms);
  EXPECT_EQ(status("boxed"), "open") << "quit, as in process: its entry stays";
  EXPECT_FALSE(be.toggles["Boxed"]) << "unticked: quit";
  tick("Boxed");
  ASSERT_TRUE(pump_until([&] { return process("boxed") && process("boxed") != first; }));
  ASSERT_TRUE(pump_until([&] { return status("boxed") == "open" && be.toggles["Boxed"]; }))
      << status("boxed");
  EXPECT_EQ(process("boxed")->state(), ca::SandboxState::running);
}

// The same under threaded Stage 3's parallel actions (S3d): the shell an isolated document on the
// pool, with action groups (ariadne.exec.parallel_actions 2) whose kills Quit and the teardown make
// group by group. A crash still stops its application alone and its programs with it, Quit still
// ends its process, opening it again starts another, and the shell's teardown ends them all.
TEST_F(OwnProcessShell, UnderParallelActionsACrashQuitAndTheTeardownStillEndItsProcess) {
  cvc::state &root = cvc::state::instance(app);
  root("state_exec.locks.threading").value(std::string("shared"));
  cvc::pool_options po;
  po.threads = 2;
  app.exec_pool(po);
  root("ariadne.exec.isolate_documents").value(std::string("true"));
  root("ariadne.exec.parallel_actions").value(std::string("2"));
  root("ariadne.limits.action_max_time").value(std::string("30"));
  start();
  const fs::path a = write_doc(dir, "apps/a.ari", boxed_doc("Alpha"));
  const fs::path b = write_doc(dir, "apps/b.ari", boxed_doc("Beta"));
  open("alpha", a);
  open("beta", b);
  ASSERT_TRUE(pump_until([&] { return status("alpha") == "open" && status("beta") == "open"; }))
      << error("alpha") << error("beta");
  ASSERT_TRUE(
      pump_until([&] { return !key("alpha", "ticks").empty() && key("alpha", "ticks") != "0"; }));
  // A crash: Alpha stops alone, its programs with it; Beta runs on.
  const auto alpha = process("alpha");
  ASSERT_TRUE(alpha->send(msg("test.crash")));
  ASSERT_TRUE(pump_until([&] { return status("alpha") == "stopped"; })) << status("alpha");
  EXPECT_TRUE(contains(error("alpha"), "it crashed")) << error("alpha");
  const std::string ticks = key("alpha", "ticks");
  pump_for(300ms);
  EXPECT_EQ(key("alpha", "ticks"), ticks) << "its programs stopped with it";
  // Its on_tick: runs in its process (SH17c), whose writes reach the shell's copy when they come:
  // waited for, not a fixed time.
  const std::string beta_ticks = key("beta", "ticks");
  EXPECT_TRUE(pump_until([&] { return key("beta", "ticks") != beta_ticks; }, 10000))
      << "the other application runs on";
  // Quit ends Beta's process; opening it again starts another, and it runs once that answers.
  const auto beta = process("beta");
  click_menu("Quit Beta");
  ASSERT_TRUE(beta->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_TRUE(ended_at_close(beta->reason())) << beta->reason();
  tick("Beta");
  ASSERT_TRUE(pump_until([&] {
    return status("beta") == "open" && process("beta") && process("beta") != beta &&
           process("beta")->state() == ca::SandboxState::running && be.toggles["Beta"];
  })) << status("beta");
  // A new process starts its on_tick: after its init:, and its first ticks can take longer than a
  // frame or two on a busy machine (0.3-0.7 s seen here under the parallel actions).
  const std::string again = key("beta", "ticks");
  EXPECT_TRUE(pump_until([&] { return key("beta", "ticks") != again; }, 10000)) << "it runs again";
  // The teardown, with the action groups' kills: its processes closed and gone.
  const auto last = process("beta");
  const long long pid = last->os_pid();
  art.reset();
  EXPECT_EQ(last->state(), ca::SandboxState::stopped);
  EXPECT_TRUE(wait_dead(pid, 10s));
}

// SH17-Q19: at most 16 at once; the 17th is refused, naming the limit.
TEST_F(OwnProcessShell, The17thSandboxedApplicationIsRefused) {
  start();
  const fs::path doc = write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"));
  // Each of the 16 starts (starting, or already open: with a dozen open, one frame's reconcile
  // passes can outlast a child's start on a slow runner); the 17th is refused.
  for (int i = 0; i < 16; ++i) {
    const std::string s = open("app" + std::to_string(i), doc);
    EXPECT_TRUE(s == "starting" || s == "open")
        << i << ": " << s << " " << error("app" + std::to_string(i));
  }
  EXPECT_EQ(open("app16", doc), "refused");
  EXPECT_EQ(error("app16"), "the shell already runs 16 sandbox processes, its limit (Settings)");
  EXPECT_TRUE(posted(app, "Not opened: " + doc.generic_string() + ": the shell already runs 16"));
  ASSERT_TRUE(pump_until(
      [&] {
        for (int i = 0; i < 16; ++i)
          if (status("app" + std::to_string(i)) != "open")
            return false;
        return true;
      },
      120000));
}

TEST_F(OwnProcessShell, TheSettingChangesTheLimit) {
  start(true, test_options(), 1);
  const fs::path doc = write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"));
  const std::string one = open("one", doc);
  EXPECT_TRUE(one == "starting" || one == "open") << one << " " << error("one");
  EXPECT_EQ(open("two", doc), "refused");
  EXPECT_EQ(error("two"), "the shell already runs 1 sandbox process, its limit (Settings)");
}

// 4.2, 4.8: closing the entry ends its process; the shell going ends them all.
TEST_F(OwnProcessShell, ClosingItOrTheShellEndsItsProcess) {
  start();
  const fs::path doc = write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"));
  open("one", doc);
  open("two", doc);
  ASSERT_TRUE(pump_until([&] { return status("one") == "open" && status("two") == "open"; }));
  const auto one = process("one"), two = process("two");
  cvc::state::instance(app)("ui.shell.apps").removeChild("one");
  pump_until([&] { return one->state() == ca::SandboxState::stopped; }, 30000);
  EXPECT_TRUE(ended_at_close(one->reason())) << one->reason();
  const long long pid = two->os_pid();
  art.reset();
  EXPECT_EQ(two->state(), ca::SandboxState::stopped) << "the shell's teardown waited for it";
  EXPECT_TRUE(wait_dead(pid, 10s));
}

// SH17d-6 (4.6) a mounted scene's sources: an application in a process of its own has the files
// its scene's nodes name parsed there, and the shell draws what came back; one in this process has
// them read here.
namespace {
void expect_scene_sources(OwnProcessShell &t, bool own) {
  t.scene = std::make_unique<SourceReadingScene>(t.app);
  auto &reading = static_cast<SourceReadingScene &>(*t.scene);
  t.start(own);
  write_doc(t.dir, "apps/tri.off", "OFF\n3 1 0\n0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n");
  const fs::path doc = write_doc(t.dir, "apps/lit.ari", kLitDoc);
  const std::string scope = "ui.shell.includes.lit";
  t.open("lit", doc);
  const bool drawn =
      t.pump_until([&] { return t.status("lit") == "open" && reading.points.count(scope); });
  ASSERT_TRUE(drawn) << t.status("lit") << " " << t.error("lit") << " "
                     << ::testing::PrintToString(reading.warns);
  // SH17d-6b its forest asks for 100000 trees: past the cap for an application in a process of
  // its own, it is refused by name and never reaches the adapter; in this process it is built.
  const std::string refused = "ari: scene node 'forest' (forest_trees): its count 100000 is past "
                              "its cap of 500 trees for an application in a process of its own; "
                              "it is not built";
  const std::vector<std::string> ids =
      own ? std::vector<std::string>{"tri"} : std::vector<std::string>{"tri", "forest"};
  const std::vector<std::string> processes =
      own ? std::vector<std::string>{scope} : std::vector<std::string>{"", ""};
  EXPECT_EQ(reading.ids[scope], ids);
  EXPECT_EQ(reading.processes[scope], processes);
  EXPECT_EQ(posted(t.app, refused), own);
  EXPECT_EQ(reading.points[scope], 3u);
  EXPECT_TRUE(reading.warns.empty()) << ::testing::PrintToString(reading.warns);
  const std::shared_ptr<ca::SandboxDecodeRoute> route = t.rt().sandbox_decodes(scope);
  ASSERT_EQ(route != nullptr, own);
  if (own) {
    EXPECT_EQ(route->stats().decoded, 1u) << "its mesh, decoded there";
    EXPECT_GT(route->held_bytes(), 0u) << "and counted for it";
  }
}
} // namespace

TEST_F(OwnProcessShell, ItsScenesSourcesAreParsedInItsProcess) {
  expect_scene_sources(*this, true);
}

TEST_F(OwnProcessShell, InThisProcessItsScenesSourcesAreReadHere) {
  expect_scene_sources(*this, false);
}

// Section 1 rule 4, 4.12: the terminal hosts get it as arigl does. ari's own backends, FTXUI and
// tvision, draw the application once its process answers, and what the process writes to its
// stderr goes to its log, never over the screen.
TEST_F(OwnProcessShell, TheTerminalHostsRunItWithItsOwnProcess) {
  if (!ca::FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  for (const bool tvision : {false, true}) {
    if (tvision && !ca::TvisionBackend::available())
      continue;
    SCOPED_TRACE(tvision ? "tvision" : "FTXUI");
    cvc::app term_app;
    std::unique_ptr<ca::FtxuiBackend> be;
    if (tvision)
      be = std::make_unique<ca::TvisionBackend>();
    else
      be = std::make_unique<ca::FtxuiBackend>();
    ca::SandboxOptions o = test_options();
    o.extra_args = {"--test-print", "3"};
    const fs::path shell = write_doc(dir, "shell.ari", kOwnShell);
    const fs::path doc = write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"));
    auto term = std::make_unique<ca::AppRuntime>(term_app, "ui.shell");
    term->set_backend(*be);
    term->runtime().set_sandbox_options(o);
    cvc::state &tree = cvc::state::instance(term_app);
    tree("ui.shell.settings.processes.own").value("1");
    term->load(shell.string());
    tree("ui.shell.apps.boxed.uri").value(doc.generic_string());
    // What the user sees: FTXUI's frame; on tvision, which draws the frames itself (hosted), each
    // window's body as the backend lays it out.
    const auto draw = [&] {
      std::string s = be->render_to_string(term->runtime(), 100, 30);
      if (tvision)
        for (const ca::FtxuiBackend::HostedWindow &w : be->hosted_windows()) {
          for (const auto &row : be->render_window(w.id, 60, 10)) {
            for (const ca::TermCell &cell : row)
              s += cell.ch;
            s += '\n';
          }
        }
      return s;
    };
    std::string screen;
    const auto end = std::chrono::steady_clock::now() + 60s;
    while (std::chrono::steady_clock::now() < end &&
           (!contains(screen, "hello from its own process") ||
            val(term_app, "ui.shell.apps.boxed.status") != "open")) {
      screen = draw();
      term->drain();
      std::this_thread::sleep_for(5ms);
    }
    EXPECT_EQ(val(term_app, "ui.shell.apps.boxed.status"), "open");
    EXPECT_TRUE(contains(screen, "hello from its own process")) << screen;
    const auto p = term->runtime().sandbox_process("ui.shell.includes.boxed");
    ASSERT_TRUE(p);
    EXPECT_EQ(p->state(), ca::SandboxState::running);
    std::vector<std::string> log;
    for (int i = 0; i < 200 && log.size() < 6; ++i) {
      std::this_thread::sleep_for(10ms);
      log = p->log();
    }
    EXPECT_NE(std::find(log.begin(), log.end(), "ari-sandbox-test stderr line 0"), log.end());
    screen = draw();
    EXPECT_FALSE(contains(screen, "ari-sandbox-test")) << "its output is never on the screen";
    term.reset();
    EXPECT_EQ(p->state(), ca::SandboxState::stopped);
  }
}

int main(int argc, char **argv) {
  if (argc >= 2 && std::string(argv[1]) == "--sh17-helper")
    return run_helper();
  if (argc >= 3 && std::string(argv[1]) == "--sh17-where")
    return run_where(argv[2]);
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

// ARIADNE_SHELL_SH20.md F8 (section 6): a sandboxed application's program reads its own
// ariadne.focused in its process: the shell's write crosses into the child's copy.
TEST_F(OwnProcessShell, FocusedIsReadInTheChild) {
  start();
  const fs::path doc = write_doc(dir, "apps/seer.ari", R"(meta: { name: Seer, min_libcvc: "0.0.0" }
state: { seen: "" }
on_tick: |
  (state-set "seen" (if (is-null (state-get "ariadne.focused")) "" (state-get "ariadne.focused")))
root:
  - window: Seer
    id: main
    children:
      - text: seeing
)");
  open("seer", doc);
  ASSERT_TRUE(pump_until([&] { return status("seer") == "open"; })) << error("seer");
  ASSERT_TRUE(process("seer")) << "in its own process";
  const auto focus = [&](const std::string &as) {
    bool ended = false;
    art->run_program("(app-focus \"" + as + "\")", [&](const std::string &) { ended = true; });
    return pump_until([&] { return ended; });
  };
  ASSERT_TRUE(focus("seer"));
  EXPECT_TRUE(pump_until([&] { return key("seer", "seen") == "1"; }, 20000)) << key("seer", "seen");
  ASSERT_TRUE(focus(""));
  EXPECT_TRUE(pump_until([&] { return key("seer", "seen") == "0"; }, 20000)) << key("seer", "seen");
}
