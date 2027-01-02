/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// ari-sandbox — a sandboxed application's own process (docs/roadmap/ARIADNE_SHELL_SH17.md 4.2,
// 4.5, 4.10; SH17a and SH17b). The Ariadne shell starts it (cvc/ariadne/sandbox_process.h) with
// its pipe:
//
//   ari-sandbox --fd 3 --slot N --app ID                  (POSIX: a socketpair end as fd 3)
//   ari-sandbox --in H --out H --slot N --app ID          (Windows: two inherited pipe handles)
//
// and --decode for the shell's decode-only process (SH17d-4b): it takes its readers' kinds alone
// (the pictures another document names before that document runs anywhere: an application's
// meta.icons), refuses an open, links and its programs' kinds, and names decode-only in its Hello.
//
// ari-sandbox-media (SH17-Q17, SH17d-7b) is this program built with cvcMedia's decoder
// (CVC_SANDBOX_MEDIA, cvcMediaDecode: FFmpeg, no SDL3): its players decode the application's
// video: and audio: media for the shell to present (cvc/ariadne/sandbox_players.h), and its Hello
// names players. ari-sandbox has none; ari-sandbox-test's play a scripted feed (below).
//
// The pipe carries the state transport's protobuf Frame (state_transport_pipe). It warms up (the
// evaluator runs once, its pid drawn from its range, slot << 24) and sends Hello with the
// protocol, the build id built into it and its capabilities. It answers ping with pong, and ends
// at close, or when its pipe ends (the shell is gone: how it dies with the shell on macOS and the
// BSDs). Its stdout and stderr are the shell's log pipe.
//
// SH17b: at open {root} it holds a replica of the mount's state, rooted at the same path as the
// shell's subtree, in a cvc::app of its own: the shell's snapshot, then the shell's writes there,
// come in on the pipe, and its own writes there go back (the shell's mount_write_gate judges each).
//
// The links inside the mount (a nested load:'s holes) are made in the replica as the shell sends
// them ("links", after the snapshot), outside its journal (ARIADNE_SHELL_SH17.md 5.4).
//
// SH17c: the application's programs run here, over the replica (cvc/ariadne/sandbox_programs.h):
// the shell sends each program it would start as a start, with its scope's description and its
// functions first, and each frame a tick; every host verb is a call to the shell. A reader thread
// reads the pipe; the main thread feeds what it read to the transport, runs the programs a slice
// at a time, and sleeps until input arrives or its scheduler's next timer is due.
//
// SH17e: the OS confines it (4.7; confine.h, and the shell's side in sandbox_confine.h). It loads
// everything it needs before it is confined (its warm-up), then drops what the warm-up ran with
// (on Windows the token its first thread impersonated) before its Hello; the shell checks the
// rest from outside at that Hello. ACV-5's coverage shard, which a confined process cannot write,
// goes to the shell as a coverage message, which the shell writes. On Linux the shell passes
// --confine, and --ns when it started it in namespaces of its own: ari-sandbox is then their PID
// namespace's init, which forks the process that runs (become_namespace_init), and that process
// confines itself at its warm-up's end; its Hello names landlock when Landlock, not an empty root,
// confines its files. On macOS (SH17e-4) --confine has it apply its sandbox profile there; on
// OpenBSD its pledge and an empty unveil, on FreeBSD capability mode (SH17e-5), which the shell
// does not ask for until a BSD CI job runs them.
//
// Built with CVC_SANDBOX_TEST_HOOKS (ari-sandbox-test), it also takes the tests' hooks:
//   --test-crash-at-start          crash before Hello
//   --test-build-id ID             send ID as its build id
//   --test-no-hello                never send Hello
//   --test-print N                 write N lines to stdout and to stderr before Hello
//   --test-start-delay MS          wait MS before anything else (a slow start)
//   --test-hold APP FILE           when it is APP's, wait before anything else until FILE is there
//                                  (the test says which application's process answers last)
//   --test-refuse-adopt            answer each moved family (SH17f's adopt) refused
//   --test-ignore-adopt            never answer a moved family (the shell rolls back after 5 s)
//   --test-slow-adopt MS           wait MS before restoring a moved family (a slow restore)
//   --test-corrupt-adopt           flip a byte of each moved family's snapshot as it comes, so its
//                                  checksum (4.14) refuses it
//   --test-keep-token              (SH17e) do not confine itself (on Windows it keeps the warm-up's
//                                  token): the shell's check refuses it
// and its players' feed is a scripted one (SH17d-7b), whose bytes are its script: "test-feed" and
// words key=value: duration (2 s), fps (25), video and audio (1: the media has them), fail (open
// fails with the rest of the line), big (1: pictures twice the box, which the shell refuses), hang
// (1: a step waits until it is cancelled), crash_at (crash at that time in the media).
// and these control messages:
//   {k: test.crash}                crash
//   {k: test.stop_reading}         stop reading its pipe (and answering)
//   {k: test.exit, code: N}        exit with N
//   {k: test.send, body: B, length: N}  write the bytes B as one frame, its length N when given
//                                  (a frame of the test's making, whatever it is)
//   {k: test.write, path: P, value: V}  write V at P in its replica (sent to the shell as its own)
//   {k: test.flood, path: P, n: N} write N keys P.0 .. P.N-1 in its replica at once
//   {k: test.react, from: F, to: T}     from now on, write each new value of F at T: an
//                                  application's trivial reaction to the shell's write
//   {k: test.dump, id: I}          reply with every key of its app tree and its value
//   {k: test.echo, id: I}          reply at once (a call's round trip, the bench)
//   {k: test.coverage}             send the shell a coverage shard of its making (ACV-5), as
//                                  measured or not
//   {k: test.read, id: I, path: P} reply with P's value as a program's read sees it (through
//                                  links), nil when there is none
//   {k: test.link, path: P, target: T, writable: W}  make P a transparent link to T in its
//                                  replica, of its own making (not one the shell sent)
// and, built with CVC_SH17_PROBES as ari-sandbox-test is (SH17e):
//   {k: test.probe, id: I, what: W, path: P, port: N, pid: N, mib: N}  try W from inside
//                                  (confine.h: file, write, socket, process, open_process,
//                                  clipboard, exec_memory, alloc) and reply with its result:
//                                  "denied: ..." or "allowed: ..."

#include "confine.h" // SH17e the OS sandbox, its side

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cvc/ariadne/doc_coverage.h> // ACV-5 CVC_ARI_COVERAGE: the replica writes its own shard
#include <cvc/ariadne/sandbox_build.h>
#include <cvc/ariadne/sandbox_players.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_programs.h>
#include <cvc/ariadne/sandbox_readers.h>
#include <cvc/ariadne/sandbox_replica.h> // apply_sandbox_links
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <cvc/state/state_transport_pipe.h>
#include <deque>
#include <filesystem>
#include <iostream>
#include <locale>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if defined(CVC_SANDBOX_MEDIA)
#include <cvc/media/decoder.h>
#endif

#if defined(CVC_SANDBOX_TEST_HOOKS)
#include <cmath>
#include <cvc/ariadne/data.h>
#include <cvc/geometry/geometry.h>
#include <cvc/image/image.h>
#include <cvc/state/state_codec_registry.h>
#include <cvc/state/state_volume_codec.h>
#include <sstream>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace se = cvc::state_exec;
namespace ca = cvc::ariadne;

namespace {

struct Pipe {
  // A frame goes out whole, one at a time: its players' threads write too (SH17d-7b), and a
  // write may go out in parts, which another's would split.
  std::mutex write_mu;
#if defined(_WIN32)
  HANDLE in = nullptr, out = nullptr;
  long read(char *buf, std::size_t n) {
    DWORD got = 0;
    if (!ReadFile(in, buf, static_cast<DWORD>(n), &got, nullptr))
      return -1;
    return static_cast<long>(got);
  }
  bool write(const std::string &s) {
    std::lock_guard<std::mutex> l(write_mu);
    std::size_t at = 0;
    while (at < s.size()) {
      DWORD put = 0;
      if (!WriteFile(out, s.data() + at, static_cast<DWORD>(s.size() - at), &put, nullptr))
        return false;
      at += put;
    }
    return true;
  }
  bool ok() const { return in && out; }
#else
  int fd = -1;
  long read(char *buf, std::size_t n) {
    for (;;) {
      const ssize_t got = ::read(fd, buf, n);
      if (got < 0 && errno == EINTR)
        continue;
      return static_cast<long>(got);
    }
  }
  bool write(const std::string &s) {
    std::lock_guard<std::mutex> l(write_mu);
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
  bool ok() const { return fd >= 0; }
#endif
};

#if !defined(_WIN32)
// SH17e-2: an allocation failed past its data limit. It says so on its log and exits with the code
// the shell reports as out of memory, rather than throw into code that cannot go on without it. It
// allocates nothing: a fixed line by write(2), then _exit (no atexit handler or destructor runs).
[[noreturn]] void out_of_memory() {
  constexpr char line[] = "ari-sandbox: an allocation failed: out of memory\n";
  (void)!::write(2, line, sizeof(line) - 1);
  ::_exit(ca::kSandboxExitOutOfMemory);
}
#endif

#if defined(CVC_SANDBOX_TEST_HOOKS)
[[noreturn]] void crash() {
  volatile int *p = nullptr;
  *p = 1;
  std::abort();
}

// The tests' players' feed: made-up media its bytes script (see the top), a picture a frame and
// the frame's sound, so the shell's end is tested with no FFmpeg.
class ScriptedFeed : public cvc::ariadne::media::MediaFeed {
public:
  bool open(std::string bytes, const cvc::ariadne::media::FeedOptions &opt,
            cvc::ariadne::media::FeedOpened &opened, std::string &why) override {
    std::istringstream in(bytes);
    std::string word;
    if (!(in >> word) || word != "test-feed") {
      why = "not a test feed";
      return false;
    }
    while (in >> word) {
      const std::size_t eq = word.find('=');
      const std::string key = word.substr(0, eq),
                        value = eq == std::string::npos ? "" : word.substr(eq + 1);
      if (key == "fail") {
        std::string rest;
        std::getline(in, rest);
        why = value + rest;
        return false;
      }
      const double v = value.empty() ? 0.0 : std::stod(value);
      if (key == "duration")
        duration_ = v;
      else if (key == "fps")
        fps_ = v;
      else if (key == "video")
        video_ = v != 0.0;
      else if (key == "audio")
        audio_ = v != 0.0;
      else if (key == "big")
        big_ = v != 0.0;
      else if (key == "hang")
        hang_ = v != 0.0;
      else if (key == "crash_at")
        crash_at_ = v;
    }
    video_ = video_ && opt.video;
    audio_ = audio_ && opt.audio;
    box_w_ = opt.box_w > 0 ? opt.box_w : 64;
    box_h_ = opt.box_h > 0 ? opt.box_h : 36;
    opened.duration = duration_;
    opened.video = video_;
    opened.audio = audio_;
    return true;
  }
  bool step(std::vector<cvc::ariadne::media::FeedPicture> &pictures,
            std::vector<cvc::ariadne::media::FeedSound> &sound, double drop_before) override {
    if (hang_) {
      std::unique_lock<std::mutex> l(mu_);
      cv_.wait(l, [&] { return cancelled_; });
      return false;
    }
    const double pts = next_ / fps_;
    if (pts >= duration_)
      return false;
    if (crash_at_ >= 0.0 && pts >= crash_at_)
      crash();
    ++next_;
    if (video_ && !(drop_before > 0.0 && pts + 0.05 < drop_before)) {
      const int w = big_ ? 2 * box_w_ : box_w_, h = big_ ? 2 * box_h_ : box_h_;
      cvc::ariadne::media::FeedPicture p;
      p.image = cvc::image(w, h, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
      unsigned char *px = p.image.data();
      for (int i = 0; i < w * h; ++i) {
        px[4 * i] = static_cast<unsigned char>(next_ - 1); // its frame, in red
        px[4 * i + 1] = 0x80;
        px[4 * i + 2] = 0;
        px[4 * i + 3] = 0xff;
      }
      p.pts = pts;
      pictures.push_back(std::move(p));
    }
    if (audio_) {
      cvc::ariadne::media::FeedSound s;
      const std::size_t frames =
          static_cast<std::size_t>(std::lround(cvc::ariadne::media::kFeedRate / fps_));
      s.samples.assign(frames * cvc::ariadne::media::kFeedChannels, 0.1f);
      s.pts = pts;
      sound.push_back(std::move(s));
    }
    return true;
  }
  void seek(double seconds) override { next_ = static_cast<long>(std::floor(seconds * fps_)); }
  void set_box(int w, int h) override {
    box_w_ = w > 0 ? w : 64;
    box_h_ = h > 0 ? h : 36;
  }
  void cancel() override {
    std::lock_guard<std::mutex> l(mu_);
    cancelled_ = true;
    cv_.notify_all();
  }

private:
  double duration_ = 2.0, fps_ = 25.0, crash_at_ = -1.0;
  bool video_ = true, audio_ = true, big_ = false, hang_ = false;
  int box_w_ = 64, box_h_ = 36;
  long next_ = 0;
  std::mutex mu_;
  std::condition_variable cv_;
  bool cancelled_ = false;
};
#endif

// What it loads and initialises before it is confined (4.2 step 3): the evaluator, run once with
// its pids from its range; the C locale; the time zone; what libraries load on first use
// (SH17e: the CRT's random source, ari-sandbox-media's FFmpeg, the probes' Winsock). Returns the
// pid the run drew.
long long warm_up(long long pid_base) {
  std::locale::global(std::locale::classic());
#if defined(_WIN32)
  _tzset();
#else
  tzset();
#endif
  ari_sandbox::warm_up_platform();
#if defined(CVC_SANDBOX_MEDIA)
  cvc::media::warm_up_media_decoder();
#endif
#if defined(CVC_SH17_PROBES)
  ari_sandbox::warm_up_probes();
#endif
  se::async_scheduler sched;
  sched.set_pid_source(std::make_shared<std::atomic<int>>(static_cast<int>(pid_base)));
  const int pid = sched.execute(std::string("(+ 1 2)"));
  sched.sync_run();
  return pid;
}

void usage() {
  std::cerr << "ari-sandbox runs a sandboxed application for the Ariadne shell, which starts it "
               "(docs/roadmap/ARIADNE_SHELL_SH17.md). It is not run by hand.\n";
}

std::string text_of(const se::value_t &v) {
  if (const auto *s = std::get_if<std::string>(&v.v))
    return *s;
  if (const auto *i = std::get_if<std::int64_t>(&v.v))
    return std::to_string(*i);
  return std::string();
}

// The mount's replica (SH17b): the shell's subtree, at the same path, in an app of its own; and
// its programs (SH17c), which go before the app.
struct Replica {
  cvc::app app;
  std::unique_ptr<cvc::state_cluster_shard> shard;
  std::unique_ptr<ca::SandboxPrograms> programs;
  std::string root;
#if defined(CVC_SANDBOX_TEST_HOOKS)
  struct Reaction {
    std::string from, to;
    std::uint64_t seen = 0;
  };
  std::vector<Reaction> reactions;
#endif
};

} // namespace

int main(int argc, char **argv) {
  ari_sandbox::become_namespace_init(argc, argv); // Linux in its namespaces: the init stays there
#if defined(_WIN32)
  // No dialog for a crash, an abort or a missing file: the shell sees the exit and says why.
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#else
  std::signal(SIGPIPE, SIG_IGN);
#endif
  Pipe pipe;
  long long slot = 0;
  std::string app;
  std::string build = CVC_SANDBOX_BUILD_ID;
  bool decode_only = false; // SH17d-4b --decode
  [[maybe_unused]] bool crash_at_start = false, no_hello = false;
  [[maybe_unused]] long print_lines = 0, start_delay_ms = 0;
  [[maybe_unused]] std::string hold_app, hold_file;
  [[maybe_unused]] bool refuse_adopt = false, ignore_adopt = false, corrupt_adopt = false;
  [[maybe_unused]] long slow_adopt_ms = 0;
  [[maybe_unused]] bool keep_token = false;
  ari_sandbox::Confinement confinement;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const bool has = i + 1 < argc;
    try {
#if defined(_WIN32)
      if (a == "--in" && has)
        pipe.in = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(std::stoull(argv[++i])));
      else if (a == "--out" && has)
        pipe.out = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(std::stoull(argv[++i])));
#else
      if (a == "--fd" && has)
        pipe.fd = std::stoi(argv[++i]);
#endif
      else if (a == "--slot" && has)
        slot = std::stoll(argv[++i]);
      else if (a == "--app" && has)
        app = argv[++i];
      else if (a == "--decode")
        decode_only = true;
      else if (a == "--confine")
        confinement.requested = true;
      else if (a == "--ns")
        confinement.namespaces = true;
#if defined(CVC_SANDBOX_TEST_HOOKS)
      else if (a == "--test-crash-at-start")
        crash_at_start = true;
      else if (a == "--test-build-id" && has)
        build = argv[++i];
      else if (a == "--test-no-hello")
        no_hello = true;
      else if (a == "--test-print" && has)
        print_lines = std::stol(argv[++i]);
      else if (a == "--test-start-delay" && has)
        start_delay_ms = std::stol(argv[++i]);
      else if (a == "--test-hold" && i + 2 < argc) {
        hold_app = argv[++i];
        hold_file = argv[++i];
      } else if (a == "--test-refuse-adopt")
        refuse_adopt = true;
      else if (a == "--test-ignore-adopt")
        ignore_adopt = true;
      else if (a == "--test-corrupt-adopt")
        corrupt_adopt = true;
      else if (a == "--test-slow-adopt" && has)
        slow_adopt_ms = std::stol(argv[++i]);
      else if (a == "--test-keep-token")
        keep_token = true;
#endif
      else {
        usage();
        return 2;
      }
    } catch (const std::exception &) {
      usage();
      return 2;
    }
  }
  if (!pipe.ok() || slot < 1 || slot > ca::kSandboxSlotsMax) {
    usage();
    return 2;
  }
#if defined(_WIN32)
  // Its pipe's handles go to no process it might start.
  SetHandleInformation(pipe.in, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(pipe.out, HANDLE_FLAG_INHERIT, 0);
#endif
  const long long pid_base = slot << ca::kSandboxPidShift;
#if defined(CVC_SANDBOX_TEST_HOOKS)
  if (start_delay_ms > 0) // a slow start: the shell sees it starting, however fast its frames go
    std::this_thread::sleep_for(std::chrono::milliseconds(start_delay_ms));
  if (!hold_file.empty() && app == hold_app)
    for (std::error_code ec; !std::filesystem::exists(hold_file, ec);)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
  for (long i = 0; i < print_lines; ++i) {
    std::printf("ari-sandbox-test stdout line %ld\n", i);
    std::fprintf(stderr, "ari-sandbox-test stderr line %ld\n", i);
  }
  std::fflush(stdout);
  std::fflush(stderr);
  if (crash_at_start)
    crash();
#endif
  const long long warm_pid = warm_up(pid_base);
#if defined(CVC_SANDBOX_TEST_HOOKS)
  if (no_hello)
    for (;;)
      std::this_thread::sleep_for(std::chrono::hours(1));
#endif

  // Its end of the pipe. A frame from the shell it cannot read ends it: the shell sees the exit.
  bool done = false;
  int exit_code = 0;
  cvc::state_transport_pipe transport(
      ca::sandbox_node_id(static_cast<int>(slot)), ca::kSandboxCluster,
      [&pipe](std::string framed) { return pipe.write(framed); },
      [&](const std::string &why) {
        std::cerr << "ari-sandbox: the shell sent " << why << "\n";
        done = true;
        exit_code = 1;
      });
  transport.set_on_hello([](const cvc::state_pipe_hello &h, std::string &why) {
    if (h.sandbox && h.node_id == ca::kSandboxShellNode && h.cluster_id == ca::kSandboxCluster)
      return true;
    why = "a Hello that is not the shell's";
    return false;
  });
  // SH17d its readers: what the shell's data store asks it to decode (sandbox_readers.h), each
  // decode on a thread of its own, in an app of its own; the files come, and the outputs go, in
  // chunks the pipe's ChunkRequest carries.
  ca::SandboxReaders readers(
      [&transport](const se::value_t &out) {
        return transport.send_control(ca::sandbox_kind(out), ca::encode_sandbox_control(out));
      },
      [&transport](const std::string &digest, std::vector<unsigned char> &out) {
        return transport.fetch_chunk(
            digest,
            [&out](const std::string &, const std::vector<unsigned char> &bytes) { out = bytes; });
      });
  transport.set_chunk_source(
      [&readers](const std::string &digest, std::vector<unsigned char> &out) {
        return readers.chunk(digest, out);
      });
#if defined(CVC_SANDBOX_TEST_HOOKS)
  // The tests' decoders: one that crashes, and ones whose outputs the shell refuses.
  ca::register_data_decoder(readers.app(), "test.crash", [](ca::DataDecode &) { crash(); });
  ca::register_data_decoder(readers.app(), "test.bad_mesh", [](ca::DataDecode &d) {
    auto g = std::make_shared<cvc::geometry>(d.app);
    g->points() = {{{0, 0, 0}}, {{1, 0, 0}}, {{0, 1, 0}}};
    g->tris().push_back({{0, 1, 7}});
    d.out("geometry").data(boost::any(std::shared_ptr<const cvc::geometry>(std::move(g))));
  });
  ca::register_data_decoder(readers.app(), "test.big_image", [](ca::DataDecode &d) {
    d.out("picture").data(boost::any(std::make_shared<const cvc::image>(
        9000, 1, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8)));
  });
  ca::register_data_decoder(readers.app(), "test.odd", [](ca::DataDecode &d) {
    d.out("thing").data(boost::any(std::string("a payload no buffer carries")));
  });
#endif
  // SH17d-7b its players: the application's media, decoded here for the shell to present, each
  // player on a thread of its own; the file comes in chunks, as the readers' do. ari-sandbox-media
  // decodes with FFmpeg; ari-sandbox-test with its scripted feed; ari-sandbox has none.
  ca::SandboxPlayers::MakeFeed make_feed;
#if defined(CVC_SANDBOX_MEDIA)
  if (cvc::media::have_media_decoder())
    make_feed = [] { return cvc::media::make_decoder_feed(); };
#elif defined(CVC_SANDBOX_TEST_HOOKS)
  make_feed = [] { return std::make_unique<ScriptedFeed>(); };
#endif
  std::unique_ptr<ca::SandboxPlayers> players;
  if (make_feed && !decode_only)
    players = std::make_unique<ca::SandboxPlayers>(
        [&transport](const se::value_t &out) {
          return transport.send_control(ca::sandbox_kind(out), ca::encode_sandbox_control(out));
        },
        [&transport](const std::string &digest, std::vector<unsigned char> &out) {
          return transport.fetch_chunk(
              digest, [&out](const std::string &, const std::vector<unsigned char> &bytes) {
                out = bytes;
              });
        },
        std::move(make_feed));
  std::unique_ptr<Replica> replica;
  // SH17c: its programs' pids, from its range past the warm-up's, one source for every open.
  const auto pids = std::make_shared<std::atomic<int>>(static_cast<int>(warm_pid + 1));
  // What the reader thread read, and whether the programs' scheduler has work: the main thread
  // sleeps until either, or its next timer.
  std::mutex inbox_m;
  std::condition_variable inbox_cv, room_cv;
  std::deque<std::string> inbox;
  std::size_t inbox_bytes = 0; // what waits unread by the main thread
  bool eof = false, woken = false;
  const auto wake = [&] {
    {
      std::lock_guard<std::mutex> l(inbox_m);
      woken = true;
    }
    inbox_cv.notify_one();
  };
  const auto reply = [&](se::value_t id, std::vector<std::pair<std::string, se::value_t>> fields) {
    fields.emplace_back("k", se::value_t("reply"));
    fields.emplace_back("id", std::move(id));
    transport.send_control("reply", ca::encode_sandbox_control(se::make_dict(std::move(fields))));
  };
  transport.set_on_control([&](const std::string &kind, const cvc::state_message &m,
                               std::string &why) {
    se::value_t msg;
    try {
      msg = ca::decode_sandbox_control(m.bytes);
    } catch (const std::exception &e) {
      why = e.what();
      return false;
    }
    if (kind == "close") {
      done = true;
      return true;
    }
    // SH17d-4b decode-only: no application and no program, ever.
    if (decode_only && (kind == "open" || kind == "links" || ca::sandbox_program_kind(kind))) {
      why = "a decode-only process takes no " + kind;
      return false;
    }
    if (kind == "open") { // the mount's replica, rooted where the shell's subtree is
      const std::string root = text_of(ca::sandbox_field(msg, "root"));
      if (root.empty()) {
        why = "an open with no root";
        return false;
      }
      transport.unregister_shard(replica ? replica->shard.get() : nullptr);
      replica = std::make_unique<Replica>();
      // ACV-5 coverage on (the shell's run passed CVC_ARI_COVERAGE on): the programs it runs are
      // counted in its app, whose shard goes to the shell when the replica goes (SH17e: a
      // confined process writes no file; the shell writes it).
      if (ca::coverage_tables *t = ca::enable_exec_coverage_from_env(replica->app))
        t->shard_sink = [&transport](const std::string &json) {
          return transport.send_control(
              "coverage", ca::encode_sandbox_control(se::make_dict(
                              {{"k", se::value_t("coverage")}, {"shard", se::value_t(json)}})));
        };
      ca::bind_exec_coverage(replica->app); // and what its exec scheduler runs (the DSL layer)
      replica->root = root;
      replica->shard = std::make_unique<cvc::state_cluster_shard>(replica->app, ca::kSandboxCluster,
                                                                  transport.node_id(), root);
      ca::register_sandbox_codecs(replica->shard->codecs()); // SH17d-10 its data's outputs
      replica->shard->set_transport(&transport);
      replica->shard->attach();
      transport.register_shard(replica->shard.get());
      // SH17c its programs, over the replica, and the arenas its documents have.
      replica->programs = std::make_unique<ca::SandboxPrograms>(
          replica->app, root,
          [&transport](const se::value_t &out) {
            return transport.send_control(ca::sandbox_kind(out), ca::encode_sandbox_control(out));
          },
          pids);
      replica->programs->set_waker(wake);
      replica->programs->set_flush(
          [&transport, shard = replica->shard.get()] { transport.pump_shard(*shard); });
      return true;
    }
    if (kind == "links") { // 5.4 the links inside the mount, made outside its journal
      if (!replica) {
        why = "a links before open";
        return false;
      }
      return ca::apply_sandbox_links(replica->app, *replica->shard, replica->root, msg, why);
    }
    if (ca::sandbox_readers_kind(kind)) // SH17d what the shell's data store asks it to decode
      return readers.on_control(kind, msg, why);
    if (ca::sandbox_players_kind(kind)) { // SH17d-7b its players
      if (!players) {
        why = "a " + kind + " to a process with no players";
        return false;
      }
      return players->on_control(kind, msg, why);
    }
    if (ca::sandbox_program_kind(kind)) { // SH17c the shell's programs, ticks, answers and arenas
      if (!replica) {
        why = "a " + kind + " before open";
        return false;
      }
#if defined(CVC_SANDBOX_TEST_HOOKS)
      if (kind == "adopt" && (refuse_adopt || ignore_adopt)) { // SH17f a move that fails here
        if (refuse_adopt && !ca::sandbox_field(msg, "manifest").is_nil())
          transport.send_control("adopted",
                                 ca::encode_sandbox_control(se::make_dict(
                                     {{"k", se::value_t("adopted")},
                                      {"id", ca::sandbox_field(msg, "id")},
                                      {"refused", se::value_t("the test's hook refuses it")}})));
        return true;
      }
      if (kind == "adopt" && slow_adopt_ms > 0 && !ca::sandbox_field(msg, "manifest").is_nil())
        std::this_thread::sleep_for(std::chrono::milliseconds(slow_adopt_ms));
      if (kind == "adopt" && corrupt_adopt) { // 4.14 a byte that changed on the way
        se::value_t copy = msg;
        if (const auto *d = std::get_if<se::dict_ptr>(&msg.v); d && *d) {
          auto entries = **d;
          for (auto &[k, v] : entries)
            if (auto *b = std::get_if<se::bytes_value>(&v.v); k == "bytes" && b && !b->data.empty())
              b->data[b->data.size() / 2] ^= 0x01;
          copy = se::make_dict(std::move(entries));
        }
        return replica->programs->on_control(kind, copy, why);
      }
#endif
      return replica->programs->on_control(kind, msg, why);
    }
#if defined(CVC_SANDBOX_TEST_HOOKS)
    if (kind == "test.crash")
      crash();
    if (kind == "test.stop_reading")
      for (;;)
        std::this_thread::sleep_for(std::chrono::hours(1));
    if (kind == "test.exit") {
      const se::value_t code = ca::sandbox_field(msg, "code");
      const auto *c = std::get_if<std::int64_t>(&code.v);
      std::exit(c ? static_cast<int>(*c) : 0);
    }
    if (kind == "test.send") { // a frame of its own making, whatever it is
      const se::value_t body = ca::sandbox_field(msg, "body");
      std::string b;
      if (const auto *bytes = std::get_if<se::bytes_value>(&body.v))
        b = bytes->data;
      const se::value_t len = ca::sandbox_field(msg, "length");
      const auto *n = std::get_if<std::int64_t>(&len.v);
      const auto size = static_cast<std::uint32_t>(n ? *n : static_cast<std::int64_t>(b.size()));
      std::string out;
      for (int i = 0; i < 4; ++i)
        out.push_back(static_cast<char>((size >> (8 * i)) & 0xffu));
      return pipe.write(out + b);
    }
    if (kind == "test.echo") {
      reply(ca::sandbox_field(msg, "id"), {});
      return true;
    }
    if (kind == "test.coverage") { // ACV-5 a shard of its making, whether the shell measures or not
      se::coverage_file f;
      f.host = "ari-sandbox-test";
      // A record, and (ACV-8) a test's part of it: the shell writes the shard with its tests.
      se::coverage_record r;
      r.key = {"sh17e.ari", 1, 1, "widget", false};
      r.counts["realized"] = 1;
      f.layers["runtime"] = {r};
      f.tests[{"sh17e.ari", "sandboxed"}]["runtime"] = {r};
      const se::value_t out =
          se::make_dict({{"k", se::value_t("coverage")}, {"shard", se::value_t(se::to_json(f))}});
      return transport.send_control("coverage", ca::encode_sandbox_control(out));
    }
    if (kind == "test.dump") {
      std::vector<se::value_t> rows;
      if (replica) {
        cvc::state &top = cvc::state::instance(replica->app);
        top.traverse([&](std::string path) {
          rows.push_back(se::make_list(
              {se::value_t(path), se::value_t(cvc::state::instance(replica->app)(path).value())}));
        });
      }
      reply(ca::sandbox_field(msg, "id"), {{"rows", se::make_list(std::move(rows))}});
      return true;
    }
#if defined(CVC_SH17_PROBES)
    if (kind == "test.probe") { // SH17e what a confined process must be refused, tried from here
      ari_sandbox::Probe p;
      p.what = text_of(ca::sandbox_field(msg, "what"));
      p.path = text_of(ca::sandbox_field(msg, "path"));
      const auto number = [&](const char *key) {
        const se::value_t v = ca::sandbox_field(msg, key);
        const auto *n = std::get_if<std::int64_t>(&v.v);
        return n ? static_cast<long long>(*n) : 0LL;
      };
      p.port = number("port");
      p.pid = number("pid");
      p.mib = number("mib");
      reply(ca::sandbox_field(msg, "id"), {{"result", se::value_t(ari_sandbox::probe(p))}});
      return true;
    }
#endif
    if (kind == "test.tamper") { // its readers' buffers, forged before they are offered
      const std::string how = text_of(ca::sandbox_field(msg, "how"));
      if (how.empty()) {
        readers.set_tamper(nullptr);
      } else {
        readers.set_tamper([how, a = &readers.app()](const std::string &type, std::string &bytes) {
          if (how == "magic" && type != "state" && type != "bytes" && !bytes.empty())
            bytes[0] = static_cast<char>(bytes[0] ^ 0x5a);    // a malformed header
          if (how == "big_picture" && type == "cvc::image") { // past the long side asked for
            cvc::state_codec_registry codecs;
            cvc::register_volume_geometry_codecs(*a, codecs);
            const std::vector<unsigned char> v = codecs.encode(
                "cvc::image", boost::any(cvc::image(4096, 1, cvc::image::pixel_format::RGBA,
                                                    cvc::image::data_type::u8)));
            bytes.assign(v.begin(), v.end());
          }
          if (how == "status" && type == "state") // an output named for one of the store's keys
            bytes = se::encode_cbor(se::make_list({se::make_list(
                {se::value_t(std::string("status")), se::value_t(std::string("forged")),
                 se::value_t(std::int64_t{-1}), se::value_t(std::int64_t{1})})}));
        });
      }
      return true;
    }
    if (!replica) {
      why = "a " + kind + " before open";
      return false;
    }
    if (kind == "test.write") {
      cvc::state::instance(replica->app)(text_of(ca::sandbox_field(msg, "path")))
          .value(text_of(ca::sandbox_field(msg, "value")));
      return true;
    }
    if (kind == "test.read") { // what a program's read of the key sees, through links
      se::value_t got;
      if (cvc::state *n = cvc::state::instance(replica->app)
                              .findThroughLinks(text_of(ca::sandbox_field(msg, "path"))))
        got = se::value_t(n->value());
      reply(ca::sandbox_field(msg, "id"), {{"value", std::move(got)}});
      return true;
    }
    if (kind == "test.link") { // a link of its own making, not one the shell sent
      const se::value_t w = ca::sandbox_field(msg, "writable");
      const auto *writable = std::get_if<bool>(&w.v);
      cvc::state &n = cvc::state::instance(replica->app)(text_of(ca::sandbox_field(msg, "path")));
      n.linkTo(text_of(ca::sandbox_field(msg, "target")), cvc::state::link_mode::transparent);
      n.setLinkWritable(writable && *writable);
      return true;
    }
    if (kind == "test.flood") {
      const std::string path = text_of(ca::sandbox_field(msg, "path"));
      const se::value_t nv = ca::sandbox_field(msg, "n");
      const auto *n = std::get_if<std::int64_t>(&nv.v);
      for (std::int64_t i = 0; n && i < *n; ++i)
        cvc::state::instance(replica->app)(path + "." + std::to_string(i)).value(std::to_string(i));
      return true;
    }
    if (kind == "test.react") {
      Replica::Reaction r;
      r.from = text_of(ca::sandbox_field(msg, "from"));
      r.to = text_of(ca::sandbox_field(msg, "to"));
      if (cvc::state *n = cvc::state::instance(replica->app).findDescendant(r.from))
        r.seen = n->revision();
      replica->reactions.push_back(std::move(r));
      return true;
    }
#endif
    return true; // a control message of a later protocol: nothing to do
  });

  std::vector<std::string> caps = ca::sandbox_capabilities();
  if (decode_only)
    caps.emplace_back(ca::kSandboxDecodeOnlyCapability);
  if (players)
    caps.emplace_back(ca::kSandboxPlayersCapability);
#if defined(CVC_SANDBOX_TEST_HOOKS)
  caps.emplace_back("test");
#endif
  cvc::state_pipe_hello hello;
  hello.node_id = transport.node_id();
  hello.cluster_id = ca::kSandboxCluster;
  hello.sandbox = true;
  hello.protocol = static_cast<std::uint32_t>(ca::kSandboxProtocol);
  hello.build_id = build;
  hello.capabilities = caps;
  hello.app = app;
  hello.pid_base = pid_base;
  hello.warm_pid = warm_pid;
  // SH17e (4.2 step 4): its warm-up is over, everything it needs is loaded and made; what the
  // warm-up ran with goes before its Hello, and the shell checks the rest at that Hello.
  std::string not_confined;
  if (!keep_token && !ari_sandbox::confine_self(confinement, not_confined)) {
    std::cerr << "ari-sandbox: it could not be confined: " << not_confined << "\n";
    std::fflush(stderr);
    std::_Exit(1);
  }
  if (confinement.files == "landlock")
    hello.capabilities.emplace_back(ca::kSandboxLandlockCapability);
#if !defined(_WIN32)
  // Linux: past RLIMIT_DATA an allocation fails (4.7); macOS kills by its footprint first, but an
  // allocation the system refuses says the same.
  if (!confinement.files.empty())
    std::set_new_handler(out_of_memory);
#endif
  if (!transport.send_hello(hello))
    return 1;
  // The reader: what it reads waits in the inbox for the main thread. Its end of file is the
  // shell's: the main thread then ends. It stops reading while a frame's worth (4 MiB) waits
  // unread, so a main thread that stops taking input stops reading the pipe, and the shell, its
  // send queue full, kills it (4.8), rather than this process holding all the shell sends.
  std::thread reader([&] {
    std::vector<char> tmp(64 * 1024);
    for (;;) {
      {
        std::unique_lock<std::mutex> l(inbox_m);
        room_cv.wait(l, [&] { return inbox_bytes < ca::kSandboxFrameMax; });
      }
      const long n = pipe.read(tmp.data(), tmp.size());
      {
        std::lock_guard<std::mutex> l(inbox_m);
        if (n <= 0) {
          eof = true;
        } else {
          inbox.emplace_back(tmp.data(), static_cast<std::size_t>(n));
          inbox_bytes += static_cast<std::size_t>(n);
        }
      }
      inbox_cv.notify_one();
      if (n <= 0)
        return;
    }
  });
  reader.detach(); // it blocks in a read until the pipe ends, which may outlive this loop
  auto next = std::chrono::steady_clock::time_point::max();
  while (!done) {
    std::deque<std::string> got;
    bool ended = false;
    {
      std::unique_lock<std::mutex> l(inbox_m);
      const auto ready = [&] { return !inbox.empty() || eof || woken; };
      if (next == std::chrono::steady_clock::time_point::max())
        inbox_cv.wait(l, ready);
      else
        inbox_cv.wait_until(l, next, ready);
      got.swap(inbox);
      inbox_bytes = 0;
      ended = eof && got.empty();
      woken = false;
    }
    room_cv.notify_one();
    for (const std::string &chunk : got) {
      transport.feed(chunk.data(), chunk.size());
      if (done)
        break;
    }
    if (done)
      break;
    if (ended)
      std::_Exit(0); // the shell is gone; its pipe's end is ours (the reader is still blocked)
#if defined(CVC_SANDBOX_TEST_HOOKS)
    // The tests' reactions: each new value of a key the shell wrote, written back elsewhere, as
    // an application's action would.
    if (replica)
      for (Replica::Reaction &r : replica->reactions)
        if (cvc::state *from = cvc::state::instance(replica->app).findDescendant(r.from);
            from && from->revision() != r.seen) {
          r.seen = from->revision();
          cvc::state::instance(replica->app)(r.to).value(from->value());
        }
#endif
    // SH17c its programs, a slice; then its own writes since, to the shell.
    next = replica && replica->programs ? replica->programs->run()
                                        : std::chrono::steady_clock::time_point::max();
    if (replica)
      transport.pump_shard(*replica->shard);
  }
  // Its programs go before the transport they send on.
  replica.reset();
  std::fflush(stdout);
  std::fflush(stderr);
  std::_Exit(exit_code);
}
