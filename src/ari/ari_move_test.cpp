// docs/roadmap/ARIADNE_SHELL_SH17.md SH17h (4.15) end to end: two ari processes, each running a
// document under `ari test`, and a relay (arisrv, its WebSocket listener on loopback) between
// them. The target accepts moves as relay:target; the source moves its application there through
// the relay's streams, as a browser page does (a page reaches another ari through its relay only).
// The application's on_tick: resident ticks on in the target from where it was, its init: not run
// again, and both print the move's checksum. The in-process tests (two cvc::app in one process,
// over a TCP port) are src/cvc/tests/ariadne_ari_move_test.cpp.

#include "ari_run.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
// after winsock2.h: windows.h alone would bring in the older winsock.h
#include <windows.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <csignal>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace ari_test;
using namespace std::chrono_literals;

namespace {

bool has(const AriRun &r, const std::string &s) { return r.output.find(s) != std::string::npos; }

#if defined(_WIN32)
using socket_t = SOCKET;
void close_socket(socket_t s) { closesocket(s); }
struct WsaInit {
  WsaInit() {
    WSADATA d;
    WSAStartup(MAKEWORD(2, 2), &d);
  }
  ~WsaInit() { WSACleanup(); }
};
#else
using socket_t = int;
void close_socket(socket_t s) { ::close(s); }
struct WsaInit {};
#endif

// A loopback port nothing listens on just now.
int free_port() {
  socket_t s = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = 0;
  int port = 0;
  if (::bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0) {
    socklen_t n = sizeof a;
    if (::getsockname(s, reinterpret_cast<sockaddr *>(&a), &n) == 0)
      port = ntohs(a.sin_port);
  }
  close_socket(s);
  return port;
}

// Whether something listens on 127.0.0.1:port.
bool listening(int port) {
  socket_t s = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons(static_cast<unsigned short>(port));
  const bool ok = ::connect(s, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0;
  close_socket(s);
  return ok;
}

// A process of its own, its output to `log`, killed when this goes.
struct Child {
#if defined(_WIN32)
  PROCESS_INFORMATION pi{};
#else
  pid_t pid = -1;
#endif
  bool started = false;
  Child(const std::vector<std::string> &argv, const fs::path &log) {
#if defined(_WIN32)
    std::string line;
    for (const std::string &a : argv)
      line += (line.empty() ? "" : " ") + ("\"" + a + "\"");
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE out = CreateFileW(log.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOA si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = out;
    si.hStdError = out;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    std::vector<char> cmd(line.begin(), line.end());
    cmd.push_back('\0');
    started = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                             nullptr, &si, &pi) != 0;
    CloseHandle(out);
#else
    pid = ::fork();
    if (pid == 0) {
      const int fd = ::open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
      ::dup2(fd, 1);
      ::dup2(fd, 2);
      std::vector<char *> args;
      for (const std::string &a : argv)
        args.push_back(const_cast<char *>(a.c_str()));
      args.push_back(nullptr);
      ::execv(args[0], args.data());
      ::_exit(127);
    }
    started = pid > 0;
#endif
  }
  ~Child() {
#if defined(_WIN32)
    if (started) {
      TerminateProcess(pi.hProcess, 0);
      WaitForSingleObject(pi.hProcess, 10000);
      CloseHandle(pi.hThread);
      CloseHandle(pi.hProcess);
    }
#else
    if (started) {
      ::kill(pid, SIGTERM);
      int status = 0;
      ::waitpid(pid, &status, 0);
    }
#endif
  }
};

std::string text_of(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// The shell both run: a mounts: slot whose applications run in this process (a move takes an
// application from the shell's process, not from one of its own).
std::string shell(const std::string &name, const std::string &tests) {
  return "meta: { name: " + name +
         ", min_libcvc: \"0.0.0\" }\n"
         "root:\n"
         "  - mounts: apps\n"
         "    processes: { bind: settings.processes }\n"
         "tests:\n" +
         tests;
}

const char *const kTicking = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
state: { ticks: 0, inits: 0 }
init: |
  (state-set "inits" (+ (int (state-get "inits")) 1))
on_tick: |
  (state-set "ticks" (+ (int (state-get "ticks")) 1))
root:
  - window: Boxed
    id: main
    children:
      - text: "boxed"
)";

} // namespace

// The application moves from one ari to another through the relay, its resident ticking on
// there; each prints the checksum.
TEST(AriMoveRelay, AnApplicationMovesToAnotherAriThroughTheRelay) {
  const char *bin = std::getenv("ARI_BINARY");
  if (!bin || !*bin)
    GTEST_SKIP() << "ARI_BINARY is not set";
  fs::path srv = fs::path(bin).parent_path() / "arisrv";
#if defined(_WIN32)
  srv += ".exe";
#endif
  if (!fs::exists(srv))
    GTEST_SKIP() << "no arisrv beside ari in this build";
  WsaInit wsa;
  TempDir dir;
  const fs::path token = dir.write("move.token", "a token both ari read, never sent\n");
  // A token file must be the user's alone: ari refuses one that others may read.
  fs::permissions(token, fs::perms::owner_read | fs::perms::owner_write);
  const fs::path boxed = dir.write("boxed.ari", kTicking);
  const fs::path target = dir.write(
      "target.ari",
      shell("Target", "  takes_a_move: |\n"
                      "    (begin\n"
                      "      (while (is-null (state-get \"includes.boxed.inits\")) (sleep 0.05))\n"
                      "      (set t0 (int (state-get \"includes.boxed.ticks\")))\n"
                      "      (assert (>= t0 5) \"its count came with it\")\n"
                      "      (while (< (int (state-get \"includes.boxed.ticks\")) (+ t0 5))\n"
                      "        (sleep 0.05))\n"
                      "      (assert (= (state-get \"includes.boxed.inits\") \"1\")\n"
                      "        \"its init: ran once, in the source\"))\n"));
  const fs::path source = dir.write(
      "source.ari",
      shell("Source",
            "  moves_it: |\n"
            "    (begin\n"
            "      (while (< (int (or (state-get \"includes.boxed.ticks\") 0)) 5) (sleep 0.05))\n"
            "      (set n 0)\n"
            "      (while (and (not (is-null (state-get \"apps.boxed.uri\"))) (< n 60))\n"
            "        (app-move \"boxed\")\n"
            "        (sleep 1)\n"
            "        (set n (+ n 1)))\n"
            "      (assert (is-null (state-get \"apps.boxed.uri\")) \"it moved\"))\n"));

  const int ws = free_port(), state = free_port(), media = free_port();
  ASSERT_GT(ws, 0);
  const fs::path srv_log = dir.path / "arisrv.log";
  Child relay({srv.string(), "--ws-listen", "127.0.0.1:" + std::to_string(ws), "--state-listen",
               "127.0.0.1:" + std::to_string(state), "--media-listen",
               "127.0.0.1:" + std::to_string(media)},
              srv_log);
  ASSERT_TRUE(relay.started);
  const auto until = std::chrono::steady_clock::now() + 60s;
  while (!listening(ws) && std::chrono::steady_clock::now() < until)
    std::this_thread::sleep_for(100ms);
  ASSERT_TRUE(listening(ws)) << text_of(srv_log);

  const std::string url = "ws://127.0.0.1:" + std::to_string(ws) + "/";
  const std::string common = "test --timeout 120 --relay " + url + " --move-token " +
                             quoted(token) + " --set settings.processes.own=0 ";
  AriRun there;
  std::thread t([&] { there = ari(common + "--accept-moves relay:target " + quoted(target)); });
  const AriRun here = ari(common + "--move-to relay:target --set apps.boxed.uri=" + "\"" +
                          boxed.generic_string() + "\" " + quoted(source));
  t.join();
  EXPECT_EQ(here.status, 0) << here.output;
  EXPECT_EQ(there.status, 0) << there.output;
  EXPECT_TRUE(has(here, "Boxed moved to ari at relay:target (checksum sha256:")) << here.output;
  EXPECT_TRUE(has(there, "checksum sha256:")) << there.output;
  EXPECT_TRUE(has(there, " matches (")) << there.output;
  EXPECT_TRUE(has(there, "Boxed moved here from ")) << there.output;
  EXPECT_TRUE(has(there, "ari: accepting moves at relay:target")) << there.output;
}
