/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// sandbox_process.h — a sandboxed application's own OS process (its sandbox process) and the
// launcher that starts and watches it (docs/roadmap/ARIADNE_SHELL_SH17.md 4.2, 4.8, 4.10; SH17a).
//
// The shell starts `ari-sandbox` (src/ari-sandbox) for an application whose principal is file:
// or remote:, when its slot's processes: setting says so. What SH17a builds:
//   - the binary, found next to the libcvc library the shell loaded (or in ../bin beside it, or
//     next to the program: sandbox_binary), never on PATH;
//   - a session of its own: setsid on POSIX; CREATE_NEW_PROCESS_GROUP and DETACHED_PROCESS (no
//     console at all, SH17e) on Windows. A Ctrl-C at the terminal reaches the shell alone;
//   - only its pipe inherited: a socketpair as fd 3 on POSIX, two anonymous pipes through
//     PROC_THREAD_ATTRIBUTE_HANDLE_LIST on Windows. Its stdout and stderr are a log pipe that the
//     launcher reads, rate-limited, into the process's own log (log()), never the terminal. Its
//     environment is empty except what its loader needs (SystemRoot and PATH on Windows, a
//     LD_LIBRARY_PATH or DYLD_LIBRARY_PATH the shell has elsewhere), and its working directory is
//     an empty one of the launcher's;
//   - its warm-up (the evaluator run once, its pid drawn from its range), then Hello: the protocol,
//     the build id and its capabilities. Another build is refused ("ari-sandbox is from another
//     build");
//   - ping and pong; close, then a kill 500 ms later; kill;
//   - exit and hang detection: an exit or a closed pipe stops it with the reason; no pong for 5 s
//     marks it not responding; more than 4 MiB waiting to be sent (it stopped reading) kills it;
//   - its death with the shell: a job object that kills on close (Windows), PR_SET_PDEATHSIG set
//     from the launcher's own long-lived thread (Linux), its pipe's end of file (macOS, the BSDs);
//     on macOS (SH17e-4) each launcher also records its children's pids and start times, and the
//     next launcher to start kills those a shell that is gone left running;
//   - its pid range: its slot times 2^24, slots numbered from 1 and freed when it is reaped;
//   - at most max_processes at once (16, SH17-Q19); the next is refused, naming the limit.
// SH17b gives it a replica of its mount's state (sandbox_replica.h), and SH17c runs the
// application's programs there (sandbox_programs.h).
//
// SH17e: the OS confines it (4.7), where the platform can (sandbox_confine.h). On Windows it is
// started with a lockdown token, in a job that holds it to one process, no USER objects and its
// memory limit, with win32k system calls, child processes and dynamic code disabled; its warm-up
// runs impersonating a token with the shell's access, which it drops before its Hello. At its
// Hello the shell lowers it to untrusted integrity and checks each part from outside before it
// sends anything of the application's: one that does not hold stops it, "ari-sandbox could not be
// confined (<what>)". confined() is then true, and the shell badges the application "not
// isolated" only where it is false: every platform but Windows, Linux and macOS until their own
// SH17e parts. ari-sandbox-media is confined as ari-sandbox is, win32k lockdown included on
// Windows: its FFmpeg (cvcpkg's ffmpeg-lgpl 7.1.2+cvc.4) imports neither user32, gdi32 nor ole32.
//
// On Linux (SH17e-2) it is started in user, mount, PID, network, IPC and UTS namespaces of its own
// where the kernel makes them; ari-sandbox is then its PID namespace's init, and forks the process
// that runs (os_pid() names it from its Hello on). After its warm-up that process pivots into an
// empty tmpfs root, or, where it cannot, restricts itself with a Landlock ruleset that grants no
// file access; then no_new_privs, its rlimits and a seccomp filter of the system calls it may make.
// The shell checks them at its Hello and sets its data limit (RLIMIT_DATA) at its cap plus its
// base.
//
// On macOS (SH17e-4) the process applies a deny-default sandbox profile after its warm-up: no
// file, network, process or Mach service. At its Hello the shell asks its sandbox whether it
// refuses each (sandbox_check). macOS holds no data limit, so the launcher reads its footprint four
// times a second and kills it past its cap plus its base.
//
// On OpenBSD and FreeBSD (SH17e-5) ari-sandbox can confine itself after its warm-up:
// pledge("stdio") with an empty unveil; Capsicum's capability mode. The launcher does not ask it
// to until a BSD CI job runs the probes, so there it runs unconfined and confined() is false.
//
// The wire (4.10, SH17b), in two layers. The framing: each frame is a 4-byte little-endian length,
// then its body, at most 4 MiB; a longer one stops the process. The body is the state transport's
// protobuf Frame (Joe, 2026-12-01: "Keep Frame, need protobuf"), read and written by a
// state_transport_pipe (cvc/state/state_transport_pipe.h) that each process holds:
//   - Hello: the shell's first, then the child's, with SandboxHello's fields (the protocol, the
//     build id, the capabilities, the application, its pid range); another build is refused;
//   - Ping and Pong, both ways;
//   - control messages, on the pipe's "@sandbox." paths, each with one CBOR map (value_cbor.h)
//   whose
//     "k" names it: the shell sends close and, to ari-sandbox-test, the tests' hooks; it takes
//     close (the child leaving) and reply (an answer to request()) from the child, and (SH17c)
//     what its programs send (sandbox_programs.h: call, ended, ack, ps, warn: take_messages());
//   - the mount's state (SandboxReplica, sandbox_replica.h): Mutation, Message, Snapshot*, Chunk*.
// Any other Frame kind, a control kind the shell does not take, or a body that is not a Frame stops
// the process, named ("killed: it sent a frame the pipe does not take (heartbeat)").
//
// A build without protobuf has no pipe, so no sandbox process: sandbox_processes_available() is
// false, the launcher starts none, and the shell runs sandboxed documents in its own process,
// badged "not isolated" (SH17-Q9).
//
// No state is static: a launcher is an object its owner keeps (Runtime::Impl, one per shell).
#ifndef CVC_ARIADNE_SANDBOX_PROCESS_H
#define CVC_ARIADNE_SANDBOX_PROCESS_H

#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/types.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cvc {
class state_transport_pipe;
}

namespace cvc::ariadne {

constexpr std::size_t kSandboxFrameMax = std::size_t{4} << 20;     // 4.10
constexpr std::size_t kSandboxSendQueueMax = std::size_t{4} << 20; // 4.8 it stopped reading
constexpr int kSandboxProtocol = 1;
constexpr int kSandboxPidShift = 24;   // 4.4 a slot's pids: slot << 24 and up
constexpr int kSandboxMaxDefault = 16; // SH17-Q19
// SH17c the most messages from its programs (calls, ends, acks, rows) that may wait for the shell's
// thread; one more closes the pipe.
constexpr std::size_t kSandboxMessagesMax = 4096;
// The highest slot whose range fits a pid (an int): 127 << 24 is the last below 2^31.
constexpr int kSandboxSlotsMax = 127;

// This build's id (version, commit, compiler and configuration). ari-sandbox sends its own, built
// into it; one that differs is refused.
std::string sandbox_build_id();
// What this build of libcvc gives a sandbox process (its Hello's capabilities, with the binary's
// own added).
std::vector<std::string> sandbox_capabilities();
// Whether this build can run sandbox processes: it has the pipe (protobuf) and can start processes
// (not a browser).
bool sandbox_processes_available();
// SH17e: whether the processes this build starts are confined by the OS (4.7) unless
// SandboxOptions::confine is off: Windows 10 and later (SH17e-1); Linux on x86-64 and aarch64 with
// seccomp filters and Landlock or usable user namespaces (SH17e-2); macOS, unless the shell is
// itself in a sandbox (SH17e-4); false where processes are not available.
bool sandbox_processes_confined();
// SH17e-2: in a Hello, a Linux process that confined its files with Landlock, not namespaces, says
// so; the shell cannot see a Landlock domain from outside. It is sent before the process has read
// anything of the application's, so it is ari-sandbox's own word.
inline constexpr const char *kSandboxLandlockCapability = "landlock";
// SH17e-2: what a confined Linux process exits with when an allocation fails past its data limit
// (RLIMIT_DATA; its new_handler), which the shell reports as out of memory, in Windows's words. No
// other exit of ari-sandbox's means it, on any platform (3 would be Windows's abort()), and it is
// below 129, which a process in namespaces of its own reports a signal with.
constexpr int kSandboxExitOutOfMemory = 113;

// The pipe's cluster, the shell's node id on it, and a child's (sandbox_<slot>).
constexpr const char *kSandboxCluster = "sandbox";
constexpr const char *kSandboxShellNode = "shell";
std::string sandbox_node_id(int slot);

// The framing: a body with its length before it (std::length_error past kSandboxFrameMax), and
// every whole frame's body taken off the front of `buf` (std::runtime_error, naming it, for a
// length past kSandboxFrameMax, read before the rest of the frame arrives).
std::string frame_sandbox_body(std::string_view body);
void take_sandbox_bodies(std::string &buf, std::vector<std::string> &out);
// A control message's payload: one CBOR map with a string "k", and the map such a payload holds
// (std::runtime_error, naming it, for one that is not CBOR, by decode_cbor's strict checks, not a
// map, or a map with no string "k").
std::vector<unsigned char> encode_sandbox_control(const cvc::state_exec::value_t &msg);
cvc::state_exec::value_t decode_sandbox_control(const std::vector<unsigned char> &bytes);
// The control kinds the shell takes from a sandbox process: close and reply, and (SH17c) its
// programs' (sandbox_programs.h).
bool sandbox_control_taken(const std::string &kind);
// A message's field (nil when absent or `msg` is not a dict), and its kind ("" for none).
cvc::state_exec::value_t sandbox_field(const cvc::state_exec::value_t &msg, const std::string &key);
std::string sandbox_kind(const cvc::state_exec::value_t &msg);

// ari-sandbox where the shell looks for it: next to the libcvc library that holds this code (or the
// program, when libcvc is linked in), else in ../bin beside it, else next to the program. Empty
// when none exists. The last is for macOS, whose dyld names a library by its real path: through a
// prefix whose lib/ is a link, libcvc names a directory the variant need not be beside. `name`:
// one of its variants (SH17-Q17), such as ari-sandbox-media, the one with players; ".exe" is added
// on Windows.
std::filesystem::path sandbox_binary(std::string_view name = "ari-sandbox");

enum class SandboxState { starting, running, stopped };
const char *sandbox_state_name(SandboxState s);
// The reason a process whose Hello names another build (or protocol) stops with.
inline constexpr const char *kSandboxAnotherBuild = "ari-sandbox is from another build";

struct SandboxHello {
  long long protocol = 0;
  std::string build_id;
  std::vector<std::string> capabilities;
  std::string app;
  long long pid_base = 0;
  long long warm_pid = 0; // the pid its warm-up drew, in its range
};

struct SandboxOptions {
  std::filesystem::path binary;        // empty: sandbox_binary()
  std::vector<std::string> extra_args; // after its own (a test build's hooks)
  // SH17d a binary to start in `binary`'s place, with `fallback_args` in place of `extra_args`,
  // once one of its processes started from `binary` stopped as from another build and the shell
  // asked it to fall back (SandboxLauncher::fall_back): from then on every start is this one's.
  // Empty: none, and such a process only stops.
  std::filesystem::path fallback;
  std::vector<std::string> fallback_args;
  double hello_timeout = 15.0;         // seconds from its start to its Hello
  double ping_interval = 1.0;
  double hang_after = 5.0; // no pong for this long while pings were sent: not responding
  double close_grace = 0.5;
  std::size_t send_queue_max = kSandboxSendQueueMax;
  std::size_t log_lines = 200; // its log keeps the last lines
  int log_rate = 100;          // lines a second it keeps; the rest are counted (log_dropped)
  int max_processes = kSandboxMaxDefault;
  // SH17e: start each process confined where the platform can (4.7), and check it at its Hello.
  // False starts it as SH17a did, unconfined (confined() false): the tests of the "not isolated"
  // badge use it.
  bool confine = true;
  // Linux: a confined process gets namespaces of its own where the kernel makes them. False starts
  // it without, so that Landlock and seccomp alone confine it (a kernel or AppArmor policy that
  // refuses unprivileged user namespaces; the tests use it to run that path anywhere).
  bool namespaces = true;
  // SH17e-3 Linux: a confined process runs in a cgroup of its own, under a scope the user's
  // systemd delegates to its launcher, where it makes one (SandboxProcess::cgroup): its memory
  // limit is then memory.max, and it has no swap, pids.max and cpu.max. False, or no such scope,
  // leaves the rlimits alone to hold it (SH17e-2).
  bool cgroup = true;
  // Its cpu.max there, in CPUs: 0 for all of the machine's but one (at least one); below 0, none.
  double cpus = 0.0;
  // Its pids.max there: its threads (its filter lets it start no process); 0 for none.
  std::uint64_t tasks = 1024;
  // SH17e-4 macOS (4.2, 5.1): where its launcher records its children's pids and start times, and
  // at its first start kills those a shell that is gone left running. Empty: the user's temporary
  // directory's cvc-sandbox-pids. Unused elsewhere.
  std::filesystem::path records;
  // false: this shell starts no sandbox process, and runs sandboxed documents in its own process,
  // "not isolated" (SH17-Q9). A build without protobuf has it false; a test sets it to see that.
  bool available = sandbox_processes_available();
  // SH17e-6: whether the platform confines the processes this shell starts
  // (sandbox_processes_confined()). Where it does, a slot's processes.own is on by default, and a
  // document refused when it would run not isolated may start a process, to be checked at its
  // Hello. A test sets it to stand for the platform it is not on; only a build with the tests
  // (CVC_BUILD_TESTS: CVC_SANDBOX_TEST_HOOKS) reads it, and any other takes the platform's answer.
  bool platform_confines = sandbox_processes_confined();
};

class SandboxLauncher;

// One sandbox process. Its launcher starts, watches and reaps it; every member may be called from
// any thread.
class SandboxProcess {
public:
  ~SandboxProcess();
  SandboxProcess(const SandboxProcess &) = delete;
  SandboxProcess &operator=(const SandboxProcess &) = delete;

  const std::string &app() const;
  int slot() const;
  std::int64_t pid_base() const; // slot << kSandboxPidShift
  SandboxState state() const;
  // Why it stopped ("" while it runs): "it exited (code 3)", "it crashed (signal 11, SIGSEGV)",
  // "ari-sandbox is from another build", "killed: it stopped reading its pipe", "closed", ...
  std::string reason() const;
  // Whether it stopped because the shell asked it to (close() or kill()), not on its own.
  bool stopped_by_shell() const;
  // False once no pong came for hang_after while pings were sent; true again at the next pong.
  bool responding() const;
  SandboxHello hello() const; // once running
  long long os_pid() const;   // 0 until it is started
  // SH17d the binary it was started from: its launcher's, or its fallback's.
  std::filesystem::path binary() const;
  // Whether the OS confines it (4.7: SH17e's token, job and mitigations, seccomp with namespaces or
  // Landlock, the profile, pledge or Capsicum), checked by the shell at its Hello, so final once it
  // is running. True on Windows (SH17e-1), ari-sandbox-media's included, on Linux (SH17e-2) and on
  // macOS (SH17e-4); false elsewhere until SH17e confines it there, and with
  // SandboxOptions::confine off. The shell badges an application whose process is not confined "not
  // isolated".
  bool confined() const;
  // Its node id on the pipe (sandbox_<slot>), which its Hello must name.
  std::string node_id() const;
  // Queues the control message `msg` (a map whose "k" names it) for it; false once it is stopping.
  // Past send_queue_max waiting, it is killed.
  bool send(const cvc::state_exec::value_t &msg);
  // Sends `msg` with an "id" of its own and waits up to `seconds` for its reply (a reply control
  // message with that id), which it returns; none when none came, or it stopped.
  std::optional<cvc::state_exec::value_t> request(const cvc::state_exec::value_t &msg,
                                                  double seconds);
  // SH17c what its programs sent since the last take (call, ended, ack, ps, warn), in order: the
  // shell's thread takes them each frame (sandbox_programs.h).
  std::vector<cvc::state_exec::value_t> take_messages();
  // SH17d-7b where its players' messages go (sandbox_players.h: player.opened, .picture, .sound,
  // .end), on the pipe's reader thread as they come, not each frame: a sink's false, with why,
  // stops it. With none they are dropped.
  using PlayerSink = std::function<bool(const std::string &kind,
                                        const cvc::state_exec::value_t &msg, std::string &why)>;
  void set_player_sink(PlayerSink sink);
  // The shell's end of its pipe (null in a build without sandbox processes): the mount's state
  // crosses on it (SandboxReplica, sandbox_replica.h).
  std::shared_ptr<cvc::state_transport_pipe> transport() const;
  std::size_t queued_bytes() const;
  // close, then kill after close_grace; kill at once. Neither waits.
  void close();
  void kill(const std::string &why);
  // Waits up to `seconds` for it to reach `s` (stopped also ends a wait for running); true when it
  // is in `s`.
  bool wait(SandboxState s, double seconds) const;
  // Sends a ping and waits up to `seconds` for its pong.
  bool ping(double seconds);
  // Its private memory now in bytes: Windows' private usage, Linux's private resident pages
  // (smaps_rollup), macOS's physical footprint; 0 when the platform cannot say or it is gone.
  std::uint64_t memory() const;
  // SH17e (4.8) the OS's limit on its memory: `cap` (its application's memory cap) plus its base,
  // its private memory at its Hello; 0 for none. Set before its Hello it applies there, before the
  // shell sends anything of the application's; set after, at once. Windows: the job's process
  // memory limit, past which an allocation fails and the launcher kills it, "killed: out of memory
  // (past its N MiB)". Linux: its cgroup's memory.max (SH17e-3), past which the kernel kills it
  // and the shell reads why, its base what its cgroup was charged at its Hello; without a cgroup,
  // its soft RLIMIT_DATA (SH17e-2), past which an allocation fails. macOS (SH17e-4): the launcher
  // reads its footprint four times a second and kills it past the limit, "killed: out of memory
  // (past its N MiB)", its base its footprint at its Hello; between two readings it can overshoot
  // by what it allocates in a quarter of a second. Elsewhere it does nothing yet.
  // memory_limit() is what holds it now.
  void set_memory_limit(std::uint64_t cap);
  std::uint64_t memory_limit() const;
  // SH17e-3 Linux: its cgroup's directory under its launcher's delegated scope; empty for none,
  // and then `why` (when given) says why not: this host makes no scope (no cgroup v2, no user
  // systemd), SandboxOptions::cgroup is off, or it is not confined.
  std::string cgroup(std::string *why = nullptr) const;
  // The lines it wrote to stdout and stderr (the last log_lines), and how many past log_rate.
  std::vector<std::string> log() const;
  std::uint64_t log_dropped() const;
  // Windows: the file names of the modules loaded in it now (lower case). Elsewhere empty.
  std::vector<std::string> modules() const;

  struct Impl;

private:
  friend class SandboxLauncher;
  explicit SandboxProcess(std::shared_ptr<Impl> impl);
  std::shared_ptr<Impl> m_;
};

// Starts sandbox processes and watches them, from a thread of its own (the one that starts them:
// Linux's PR_SET_PDEATHSIG fires when the thread that started a child ends). Destroying it closes
// every process it started (close, close_grace, kill) and waits for them.
class SandboxLauncher {
public:
  explicit SandboxLauncher(SandboxOptions options = {});
  ~SandboxLauncher();
  SandboxLauncher(const SandboxLauncher &) = delete;
  SandboxLauncher &operator=(const SandboxLauncher &) = delete;

  // Starts one for application `app` (an id the child is told). Null, with `why` set, when the
  // launcher already runs max_processes or this host cannot start processes. A process that fails
  // to start is returned anyway, and stops with the reason.
  std::shared_ptr<SandboxProcess> start(const std::string &app, std::string *why = nullptr);
  // How many it runs now: started and not yet reaped.
  int live() const;
  int max_processes() const;
  // 0 to kSandboxSlotsMax; a lower limit stops none of those running.
  void set_max_processes(int n);
  const SandboxOptions &options() const;
  // SH17d `p`, one of its processes, stopped as from another build (kSandboxAnotherBuild) and was
  // started from its binary, not its fallback: from now on it starts its fallback
  // (SandboxOptions::fallback), when it has one. True when it has one: what it starts next is not
  // what `p` was started from, so `p`'s start is worth trying once more. Any thread.
  bool fall_back(const SandboxProcess &p);

  struct Impl;

private:
  std::unique_ptr<Impl> m_;
};

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_SANDBOX_PROCESS_H
