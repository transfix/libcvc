/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// arisrv — the headless Ariadne conference RELAY. Clients connect ONLY to this server, not
// to each other, so a conference works across home NAT. It relays:
//   - the ROOM-TREE control plane — state_transport_grpc::set_relay forwards room-tree updates
//     (roster + stream descriptors) between all clients, star-topology;
//   - the MEDIA plane — a stream_relay watches the room tree and fans out each published stream
//     (ingest the publisher's pushed frames, serve them to every subscriber).
// The room tree, and the camera/mic frames the state transports carry (the media_router's fan-out),
// go through the room's AREA OF INTEREST (room_aoi_relay): how much of each participant every
// other one receives, by their distance in the room. The stream_relay plane (--media-listen:
// room-publish / room-subscribe streams) is not gated by it.
// Core libcvc + gRPC only — NO cvcGL/VTK/GL — so it runs on a plain headless VM. With --doc it
// also runs a server document: room rules, bots and checks in the DSL, and the namespaces it
// publishes to every client (cvc/ariadne/server_document.h).
//
// Built with CVC_ARIADNE_PYTHON it is arisrvx, the relay with an embedded Python
// (src/ariadne_python, docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md §6.5): --python main.py runs the
// operator's program on a script thread of its own, with an asyncio loop that serves its ASGI apps
// (pycvc.ariadne). The relay never runs Python: the program's writes reach the room tree through a
// ServerLink, applied here on each room step.
//
//   arisrv --room standup --state-listen 0.0.0.0:7700 --media-listen 0.0.0.0:7701
//   arisrvx --python main.py --doc server.ari [relay flags]
//   arisrvx check main.py [relay flags]   |   arisrvx python [args]

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib> // std::getenv (CVC_ARISRV_ROOM_DEBUG, CVC_ARISRV_S7, CVC_ARISRV_AOI)
#include <cstring>
#include <cvc/ariadne/conference/call_rooms.h> // call rooms and their tokens (ARIADNE_CALLS.md)
#include <cvc/ariadne/conference/client_registry.h> // who connected: ids, usernames, the log
#include <cvc/ariadne/conference/room_aoi.h>        // aoi_params, the presets, write_aoi_params
#include <cvc/ariadne/conference/room_aoi_relay.h>  // room_aoi_relay, relay_room_step
#include <cvc/ariadne/conference/room_avatar.h>     // seed_avatar_catalog (what avatars may wear)
#include <cvc/ariadne/conference/room_calls.h> // room-call: clients' calls, run in arisrvx's Python
#include <cvc/ariadne/conference/room_chat.h>  // room chat and direct messages
#include <cvc/ariadne/conference/room_entities.h>   // room_entity_relay (the document's vehicles)
#include <cvc/ariadne/conference/room_intrinsics.h> // room_leave, room_departures
#include <cvc/ariadne/conference/room_lane.h>       // the pose lane + lane signaling
#include <cvc/ariadne/conference/room_media_intrinsics.h> // room_relay_tick
#include <cvc/ariadne/conference/room_net.h>        // per-participant + room link-quality stats
#include <cvc/ariadne/conference/room_people.h>     // room_people_relay (the document's people)
#include <cvc/ariadne/conference/room_pose_relay.h> // room_pose_relay (avatar pose snapshots)
#include <cvc/ariadne/conference/room_rules.h>      // the world's rules (write_room_rules)
#include <cvc/ariadne/conference/room_rungs.h>      // each viewer's video rung, adapted to its link
#include <cvc/ariadne/conference/room_scene.h>      // the room's world (write_room_world)
#include <cvc/ariadne/conference/room_streams.h>    // the stream hooks' tag and handle (X8c)
#include <cvc/ariadne/conference/room_wakes.h>      // room_wake_relay (its water's wakes, C6)
#include <cvc/ariadne/conference/room_write_gate.h> // bound writes: a client writes only itself
#include <cvc/ariadne/holon.h>                      // server-authoritative avatar holon (H1)
#include <cvc/ariadne/holon_sync.h>      // server_pump: intent -> holon -> authoritative pose
#include <cvc/ariadne/host_cli.h>        // --set KEY=VALUE, as ari and arigl take it
#include <cvc/ariadne/host_signals.h>    // SIGINT and SIGTERM stop this app's relay
#include <cvc/ariadne/loader.h>          // load_file: the stock world documents
#include <cvc/ariadne/net_host.h>        // --net-allow: the server document's network
#include <cvc/ariadne/proc_host.h>       // --proc-*: the programs the server document may run
#include <cvc/ariadne/scene_world.h>     // the server document's world (its vehicles)
#include <cvc/ariadne/server_document.h> // --doc: the server document and what it publishes
#include <cvc/ariadne/stream/stream_relay.h>
#include <cvc/ariadne/stream_intrinsics.h> // a server document's streams and rasters
#include <cvc/ariadne/uri.h>               // cvc://worlds/... (register_cvc_uri_handler)
#include <cvc/ariadne/world_people.h>      // WorldPeople: their count at the start
#include <cvc/ariadne/world_rules.h>       // the world: block (world_rules_from)
#include <cvc/ariadne/world_vehicles.h>    // ... and how many it runs
#include <cvc/core/app.h>
#include <cvc/core/sim_tick.h>      // --sim-hz: the world's rate
#include <cvc/media/media_router.h> // protocol-agnostic media hub (WS + gRPC + future protocols)
#include <cvc/net/fast_lane_rtc.h>  // the unreliable lane (WebRTC data channels)
#include <cvc/state/relay_streams.h> // byte streams between participants (RELAY_STREAMS.md)
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_device_key.h> // device-key pins (trust on first use)
#include <cvc/state/state_identity.h>   // valid_room_token
#include <cvc/state/state_stream_transport_grpc.h>
#include <cvc/state/state_tls_identity.h> // --tls-cert/--tls-key, reloaded while the planes serve
#include <cvc/state/state_transport_grpc.h>
#if CVC_ENABLE_WS
#include <cvc/state/state_transport_ws.h> // browser (wasm) clients join over WebSocket, bridged to gRPC
#endif
#ifdef CVC_ARIADNE_PYTHON
#include "python_engine.h" // arisrvx: the embedded Python (src/ariadne_python)
#include "server_link.h"   // its writes and the relay's events, between the two threads

#include <cvc/net/net_engine.h> // host.net: the program's connection engine
#endif
#ifdef CVC_ARIADNE_WASM
#include "wasm_engine.h" // arisrvx: clients' WebAssembly guests (src/ariadne_wasm)

#include <cvc/ariadne/script_engine.h>
#endif
#include <cvc/state/state_exec/exceptions.h> // set_field: a call's principal
#include <cvc/state/state_exec/types.h>
#include <cvc/world/generated_world.h> // server.regenerate's params
#include <filesystem>                  // --call-keys, --tls-cert: the files' times, for a reload
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__) && defined(__GLIBC__)
#include <execinfo.h> // backtrace -- a fatal signal logs the relay's stack
#include <unistd.h>   // write, STDERR_FILENO
#endif
#ifndef _WIN32
#include <netdb.h>    // getaddrinfo: how many sockets a --tls-cert relay's listen address binds
#include <pthread.h>  // SIGHUP reloads --call-keys and --tls-cert, taken by a sigwait thread
#include <sys/stat.h> // a reloaded file's identity and times
#endif

namespace {
// A file's identity, size and times, which any change to it moves on: a write, a file renamed over
// it, a chmod (its ctime). One that cannot be stat'ed has all zero. Windows has neither inode nor
// ctime here: its write time and size.
struct file_stamp {
  std::uintmax_t dev = 0, ino = 0, size = 0;
  std::int64_t mtime_ns = 0, ctime_ns = 0;
  bool operator==(const file_stamp &o) const {
    return dev == o.dev && ino == o.ino && size == o.size && mtime_ns == o.mtime_ns &&
           ctime_ns == o.ctime_ns;
  }
  bool operator!=(const file_stamp &o) const { return !(*this == o); }
};
file_stamp stamp_of(const std::string &path) {
  file_stamp s;
#ifndef _WIN32
  struct stat st {};
  if (path.empty() || ::stat(path.c_str(), &st) != 0)
    return s;
  s.dev = static_cast<std::uintmax_t>(st.st_dev);
  s.ino = static_cast<std::uintmax_t>(st.st_ino);
  s.size = static_cast<std::uintmax_t>(st.st_size);
#if defined(__APPLE__)
  s.mtime_ns = std::int64_t(st.st_mtimespec.tv_sec) * 1000000000 + st.st_mtimespec.tv_nsec;
  s.ctime_ns = std::int64_t(st.st_ctimespec.tv_sec) * 1000000000 + st.st_ctimespec.tv_nsec;
#else
  s.mtime_ns = std::int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
  s.ctime_ns = std::int64_t(st.st_ctim.tv_sec) * 1000000000 + st.st_ctim.tv_nsec;
#endif
#else
  std::error_code ec;
  const auto t = std::filesystem::last_write_time(path, ec);
  if (ec)
    return s;
  s.mtime_ns = static_cast<std::int64_t>(t.time_since_epoch().count());
  s.size = std::filesystem::file_size(path, ec);
  if (ec)
    return file_stamp{};
#endif
  return s;
}

#ifndef _WIN32
// The addresses a listen address (HOST:PORT) binds, each its own socket: 1 for a numeric address
// or a wildcard, else what HOST resolves to.
std::size_t listen_addresses(const std::string &addr) {
  std::string host = addr.substr(0, addr.find_last_of(':'));
  if (host.size() >= 2 && host.front() == '[' && host.back() == ']')
    host = host.substr(1, host.size() - 2);
  if (host.empty())
    return 1;
  addrinfo hints{};
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE | AI_NUMERICHOST;
  addrinfo *res = nullptr;
  if (getaddrinfo(host.c_str(), nullptr, &hints, &res) == 0) {
    freeaddrinfo(res);
    return 1;
  }
  hints.ai_flags = AI_PASSIVE;
  if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0)
    return 1;
  std::set<std::string> seen;
  for (const addrinfo *a = res; a; a = a->ai_next)
    seen.insert(std::string(reinterpret_cast<const char *>(a->ai_addr), a->ai_addrlen));
  freeaddrinfo(res);
  return seen.size();
}
#endif

#if defined(__linux__) && defined(__GLIBC__)
// A relay runs unattended, so a crash must explain itself in its log: on SIGSEGV / SIGABRT (glibc's
// "malloc(): ... corrupted" aborts) / SIGBUS / SIGFPE / SIGILL, write the stack to stderr, then
// re-raise with the default action so the process still dies (and exits non-zero). Only
// async-signal-safe calls: backtrace_symbols_fd writes straight to the fd without allocating, and
// install_crash_trace() calls backtrace() once up front so its lazy libgcc load never happens
// inside the handler on a corrupted heap.
void on_fatal(int sig) {
  static const char head[] = "\n[arisrv] FATAL signal; stack:\n";
  (void)!write(STDERR_FILENO, head, sizeof(head) - 1);
  void *frames[64];
  const int n = backtrace(frames, 64);
  backtrace_symbols_fd(frames, n, STDERR_FILENO);
  std::signal(sig, SIG_DFL);
  std::raise(sig);
}
void install_crash_trace() {
  void *warm[1];
  (void)backtrace(warm, 1);
  for (int sig : {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL})
    std::signal(sig, on_fatal);
}
#else
void install_crash_trace() {}
#endif

// Whether V is one of OK; otherwise a usage error for FLAG on stderr.
bool check_choice(const char *flag, const std::string &v, std::initializer_list<const char *> ok) {
  std::string all;
  for (const char *o : ok) {
    if (v == o)
      return true;
    if (!all.empty())
      all += '|';
    all += o;
  }
  std::fprintf(stderr, "[arisrv] %s expects %s, got '%s'\n", flag, all.c_str(), v.c_str());
  return false;
}

// A whole non-negative decimal integer, or a usage error naming FLAG.
bool check_count(const char *flag, const std::string &v, long &out) {
  char *end = nullptr;
  const long n = v.empty() ? -1 : std::strtol(v.c_str(), &end, 10);
  if (n < 0 || !end || *end != '\0') {
    std::fprintf(stderr, "[arisrv] %s expects a non-negative integer, got '%s'\n", flag, v.c_str());
    return false;
  }
  out = n;
  return true;
}

#ifdef CVC_ARIADNE_PYTHON
// A positive number of seconds, or a usage error naming FLAG.
bool check_seconds(const char *flag, const std::string &v, double &out) {
  char *end = nullptr;
  const double s = v.empty() ? -1.0 : std::strtod(v.c_str(), &end);
  if (!(s > 0.0) || !end || *end != '\0' || !std::isfinite(s)) {
    std::fprintf(stderr, "[arisrv] %s expects a positive number of seconds, got '%s'\n", flag,
                 v.c_str());
    return false;
  }
  out = s;
  return true;
}

#ifdef CVC_ARIADNE_PYTHON
// A rate: a number of times a second, 0 (none) or more, or a usage error naming FLAG.
bool check_rate(const char *flag, const std::string &v, double &out) {
  char *end = nullptr;
  const double r = v.empty() ? -1.0 : std::strtod(v.c_str(), &end);
  if (!(r >= 0.0) || !end || *end != '\0' || !std::isfinite(r)) {
    std::fprintf(stderr, "[arisrv] %s expects a number a second, 0 or more, got '%s'\n", flag,
                 v.c_str());
    return false;
  }
  out = r;
  return true;
}
#endif

// ADDR:PORT with a port 0..65535 (0: any free one), or a usage error naming FLAG.
bool check_address(const char *flag, const std::string &v) {
  const std::size_t colon = v.rfind(':');
  long port = -1;
  if (colon == std::string::npos || colon == 0 || !check_count(flag, v.substr(colon + 1), port) ||
      port > 65535) {
    std::fprintf(stderr, "[arisrv] %s expects ADDR:PORT, got '%s'\n", flag, v.c_str());
    return false;
  }
  return true;
}
#endif
} // namespace

int main(int argc, char **argv) {
  std::string room = "standup", nodeId = "server";
  std::string stateListen = "0.0.0.0:7700", mediaListen = "0.0.0.0:7701";
#if CVC_ENABLE_WS
  std::string wsListen = "0.0.0.0:7702"; // WebSocket control plane for browser (wasm) clients
#endif
  // Spatial interest (S7). Each mechanism has its own switch and is on here, though the library
  // leaves every one of them off by default; --s7 off (or CVC_ARISRV_S7=0) turns them all off at
  // once, which is exactly the relay as it was before them. The scene choice is not one of them.
  //   --aoi off|conference|hall  the area-of-interest preset (or CVC_ARISRV_AOI). Default
  //                              conference, under which the 20 m room is unchanged; hall with
  //                              --scene large
  //   --aoi-video-max K          cameras each receiver gets at full rate, nearest first; the
  //                              rest of its inner peers as thumbnails (default 0 = all)
  //   --relay-gate on|off        forward a client's frame only when the room-tree shard takes it
  //   --relay-journal trim|keep  trim: a joiner bootstraps from the admit snapshot instead of a
  //                              journal backfill, and the journal is erased as it is published
  //   --media-stall-ms N         gRPC: skip a receiver whose media write has been stuck N ms
  //                              (default 40; 0 = off)
  //   --media-delay-ms N         gRPC: skip a receiver whose stream has queued N ms past its base
  //                              round trip (video; poses at 2N, audio at 4N; default 100; 0 = off)
  //   --admission-hold-ms N      hold a joiner's bootstrap until the area of interest has its
  //                              filter, so its admit snapshot is filtered too; at most N ms, then
  //                              unfiltered (default 2000; 0 = off; only with an area of interest)
  //   --leave-grace-s N          remove a departed participant's subtree from the room tree once
  //                              it has been away N s without joining again (default: the --doc
  //                              document's server: leave_grace_s:, else 300; 0 = as its
  //                              connection ends). Until then it is only marked left. A
  //                              participant marked left that keeps its connection (a document's
  //                              (room-leave)) is removed after N s too
  //   --idle-timeout-s N         close a connection that has sent nothing for N s, as a dropped one
  //                              closes, so its participant departs (default 10; 0 = never). Every
  //                              link is probed each 2 s, so only a peer gone without closing (a
  //                              crash behind NAT, a suspended phone) is silent that long
  //   --idle-quiet-max-s N       the longest silence a WebSocket client may ask to be allowed
  //                              (Ping.quiet_ms) in place of --idle-timeout-s: a browser page
  //                              asks while it is hidden, as the browser may then hold it for
  //                              seconds at a time (default 120; 0 = no client's ask counts)
  //   --scene default|large      the world the room starts in: cvc://worlds/default.ari (the 20 m
  //                              room) or cvc://worlds/large.ari (a 100 m plane of LOD meshes).
  //                              A --doc whose document has a scene: is the world instead
  //   --sim-hz N                 the rate the room's world runs at (ARIADNE_WORLDS.md section
  //                              18.9), a whole number of ticks a second from 10 to 240: the
  //                              holon's clock, the server document's physics steps and its
  //                              vehicles' navigator tick (the whole quanta nearest 0.06 s).
  //                              Default: the world document's scene: clock: hz, else 120. The
  //                              relay publishes it (conf.rooms.<room>.clock) and every client
  //                              runs its holon at it. Poses still go out at 60, 30 or 20 Hz by
  //                              round trip and the room steps at 60 Hz: a lower rate saves the
  //                              relay's CPU more than bandwidth
  //   --entity-aoi-m M           each viewer's area of interest for the world's entities
  //                              (ARIADNE_WORLDS.md section 18.7): only the entities within M
  //                              metres of it (in plan) are on its pose stream, and one goes off it
  //                              once past M + max(10, M/10) for the area of interest's downgrade
  //                              dwell. The ones any participant drives or is are always on every
  //                              stream. 0 sends every entity to every viewer. Default: the server
  //                              document's server: entity_aoi_m:, else 250. Needs the area of
  //                              interest (--aoi off sends them all)
  // Debugging (repeatable, in order):
  //   --mujoco-menagerie DIR     humanoid@1's robot model (ARIADNE_WORLDS.md section 18.12): the
  //                              MuJoCo Menagerie (DIR/unitree_g1/scene.xml) the room's holon and
  //                              its documents' worlds run the G1 from. Default:
  //                              $CVC_MUJOCO_MENAGERIE, else share/mujoco-menagerie beside arisrv
  //                              (a cvcpkg install with mujoco-menagerie); without one, avatars
  //                              walk as boxes
  //   --set KEY=VALUE            write VALUE to the state key KEY (from the app's root, e.g.
  //                              conf.rooms.main.topic) once the room's world and policies are
  //                              written, so it overrides them, and before a server document's
  //                              init:; a conf.* key reaches every client
  // Bound writes (not an S7 switch, so --s7 off leaves it on):
  //   --bind-writes on|off       each client connection speaks only as the pid of its Hello, held
  //                              by one live connection at a time, and writes only its own
  //                              participant subtree minus the relay's keys (room_write_gate).
  //                              Default on; off takes any client's writes, as before
  // Room token (§5f; not an S7 switch):
  //   --room-token-file PATH     admit only clients that present the token in PATH (its first
  //                              line), or CVC_ARISRV_ROOM_TOKEN: gRPC as a bearer token, WebSocket
  //                              as a cvc-token.<token> subprotocol (state_identity.h has the
  //                              rules). A client without it is refused before it is sent
  //                              anything. Unset: an open room, as before
  // Guest password (docs/roadmap/ARISRV_IDENTITY.md, ID2; not an S7 switch):
  //   --guest-password-file PATH admit only clients that know the password in PATH (its first
  //                              line), or CVC_ARISRV_GUEST_PASSWORD: any text of 1 to 256 bytes
  //                              that a person can type. A client presents a hash of it,
  //                              guest_password_bearer (state_identity.h), where a room token goes:
  //                              from CVC_ARIADNE_GUEST_PASSWORD, a relay: block's password:, or a
  //                              page's #password=. One without it is refused before it is sent
  //                              anything. A relay takes a room token or a guest password, not both
  // rcon (ID3; not an S7 switch):
  //   --rcon-password-file PATH  the admin password, in PATH (its first line), or
  //                              CVC_ARISRV_RCON_PASSWORD. (room-call "server.rcon" P) makes the
  //                              caller's connection an admin until it closes, so each new one
  //                              sends it again. Three wrong passwords from an address or a client
  //                              lock it out for 30 s, twice as long after each further one. An
  //                              admin may call server.clients, server.client ID, server.kick ID,
  //                              server.ban / server.unban ID, server.rename ID NAME,
  //                              server.limits ID {...} and server.rules TEXT (a world: block
  //                              amending the room's rules, a controller's own policy among
  //                              them, from half a second on), and
  //                              has the role admin in arisrvx's ctx.principal. Unset: rcon is off
  //   --rcon-plaintext           take rcon over a connection without TLS from another host too
  //                              (default: only TLS, or the loopback)
  // Transport security for native clients (ARIADNE_SCRIPTING_HOSTS.md §6.5.7; not an S7 switch):
  //   --tls-cert PATH            serve the gRPC planes (state and media) over TLS, with the
  //   --tls-key PATH             certificate chain and private key in these PEM files (both or
  //                              neither): native clients dial grpcs://host:port. The WebSocket
  //                              listener stays plain: a reverse proxy terminates TLS for browsers.
  //                              Both are read again on SIGHUP and when either file changes
  //                              (checked each 10 s), so a renewed certificate needs no restart:
  //                              new handshakes take the new pair, and open connections keep
  //                              theirs. A pair that does not load (a file that cannot be read or
  //                              does not parse, a key that is not the certificate's, or a
  //                              certificate outside its dates) keeps the pair in use, with a line
  //                              saying why. A change is taken once two checks see the files the
  //                              same (one written meanwhile is not read half done). An expired
  //                              pair at start is served, with a warning. With a reload, name one
  //                              address or a wildcard in --state-listen and --media-listen, not a
  //                              host name with several (gRPC 1.68 can race a handshake with a
  //                              reload across a port's sockets: arisrv warns at start)
  // Call rooms (docs/roadmap/ARIADNE_CALLS.md §2, CR1; not an S7 switch). TX.WTF signs a call
  // token for each member of a call (an EdDSA JWT, cvc/net/call_token.h); a connection presenting
  // one (gRPC: authorization: Bearer cvc-call.<jwt>; WebSocket: the cvc-call.<jwt> subprotocol) is
  // admitted into the room call-<call> beside the main room, and into no other, once its device
  // proves the token's dk. Media, state and streams stay in it; it has no area of interest and no
  // rungs (its media is end-to-end encrypted). A refusal closes it with expired, full or refused.
  // Needs bound writes and device keys. Unset: no call rooms, and a call token is any bad bearer.
  //   --call-keys PATH           the JWK Set of TX.WTF's Ed25519 call keys (its GET /calls/keys),
  //                              read again on SIGHUP and when the file changes (checked each 10 s)
  //   --call-issuer URL          the one `iss` taken: the TX.WTF instance's base URL (required)
  //   --call-audience URL        the one `aud` taken: this relay's public URL (required)
  //   --call-max-members N       a call room's members, 2 to 8 (default 8); a token's max may be
  //                              lower
  //   --call-rooms-max N         the call rooms at once (default 64)
  //   --call-grace-s N           a room is dropped N s after its last member left, and a member's
  //                              subtree removed N s after it left, unless they come back (30)
  //   --call-kbps-max N          a member's media in, kbit/s (default 1500; 0 = no limit)
  // room-call (§6.5.5): a client calls a function the relay offers, on its own participant path
  // (room_calls.h), and only with bound writes on. arisrvx runs the functions in Python; stock
  // arisrv answers every call `unavailable`.
  //   --call-result-max BYTES    the largest value a call returns, as JSON (default 1048576, 1 MiB;
  //                              0 = no cap); a bigger one is answered too_large
  // Relay byte streams (docs/roadmap/RELAY_STREAMS.md, X8a; not an S7 switch). A participant may
  // open a stream of bytes to another participant of the room, through the relay, which forwards
  // only as much as the receiver granted, so a slow receiver slows its sender. Only with bound
  // writes, as a stream's ends are the connections holding its two pids; native (gRPC) and
  // browser (WebSocket) clients alike, and a stream may cross between them. The bytes are the
  // clients' own (X9 encrypts them end to end).
  //   --stream-max N             the streams one connection may have open as opener, and as
  //                              receiver (default 8 each; 0 = no streams)
  //   --stream-window-max BYTES  the credit a stream may have outstanding (default 4194304, 4 MiB)
  //   --stream-queue-max BYTES   the stream bytes queued for one connection: past it, every stream
  //                              of that connection closes `limit`, and the connection stays
  //                              (default 16777216, 16 MiB)
  //   --stream-opens-per-minute N  the streams one connection may open a minute (default 60)
  //   --stream-chunk-max BYTES   the most one frame of a stream carries (default 262144, 256 KiB;
  //                              at most 16 MiB)
  // Device keys (§5f; not an S7 switch). The relay always checks them: its Hello challenges each
  // client, a client answers with its per-relay device key (state_device_key.h), and the first
  // key a device id shows is pinned to it. A participant's device tag is written only for a
  // device that proved its pinned key.
  //   --device-pins PATH         keep the pins in PATH (one "<device id> <key>" line each, added
  //                              as devices first show), so they outlive a restart. Unset: pins
  //                              are kept in memory, for this run only
  // Clients (docs/roadmap/ARISRV_IDENTITY.md, ID1). The relay keeps a record of each client it
  // has seen, under a client id: a salted hash of its device id, or of its addresses when it sends
  // none. A record holds its username, its device tag and a log of its connections (addresses,
  // opened, closed, active). They are kept under arisrv.clients, which no client is sent. A
  // participant's profile.name is the relay's: a client asks for a name with (room-call
  // "server.set" (dict "username" N)), which room-join does, and (room-call "server.whoami")
  // answers its own record. Without the two files below, ids and names are this run's only.
  //   --clients-max N            the records kept (default 4096); past it, the client that left
  //                              longest ago is forgotten
  //   --client-log-max N         the connections kept in each record's log (default 32)
  //   --identity-salt-file PATH  the salt client ids are hashed with, made at first start (owner-
  //                              only), so a device keeps its client id across a restart
  //   --clients-file PATH        keep each client's id, username, first and last seen and ban in
  //                              PATH (owner-only), saved as they change and at exit, read at
  //                              start, so a returning client keeps its name across a restart.
  //                              Needs --identity-salt-file
  // Per-viewer video (§5j; not an S7 switch). The relay sends each viewer every camera at a rung --
  // full (as sent), half or quarter (re-encoded smaller here, media_rungs.h), thumb (quarter at
  // 2 fps) or off -- adapted to that viewer's link (room_rung_controller). Audio is always sent.
  //   --adapt on|off             adapt each viewer's rung to its link (default on); off: every
  //                              viewer at --video-max
  //   --video-max RUNG           the best rung any viewer gets (default full)
  //   --video-floor RUNG         the lowest adaptation goes (default thumb; off allows audio only)
  //   --viewer-kbps-max N        a viewer's budget, kbit/s: above it, it steps down (default 0 =
  //                              none)
  // The fast lanes (docs/roadmap/CONFERENCE_UNRELIABLE_TRANSPORT.md; needs CVC_ENABLE_RTC). A
  // client may open unreliable, unordered WebRTC data channels to the relay, offered over its
  // reliable connection: a pose lane, which carries its pose snapshots (room_pose_relay's stream,
  // acknowledged so a lost one is never waited for), and a media lane. A lost packet is superseded
  // by the next instead of holding anything up. Off unless --lane-listen.
  //   --lane-listen ADDR:PORT    the one UDP port every lane shares (e.g. 0.0.0.0:7703)
  //   --lane-advertise IP[,IP]   the address(es) clients reach that port at, put in each answer
  //                              (the public IP of a NAT that forwards the port); default: only
  //                              the host's own addresses
  //   --lane-media on|off        a media lane beside each pose lane (default off: media stays on
  //                              the reliable connections and poses alone ride the lanes, which
  //                              measured best under loss -- SCTP's congestion control holds
  //                              video longer than TCP's; the design doc's section 7)
  // Avatars (ARIADNE_CONFERENCE_ROADMAP.md §5k). The world sets the policy every avatar moves
  // under, the same for everyone (its world: block, ARIADNE_WORLDS.md WD2), and the relay publishes
  // it so clients predict under it too. These override the world's:
  //   --avatar-energy on|off     an energy budget for every avatar's movement; the stock worlds':
  //                              a push of at most 840 N, 1.2 kW at most, a 30 kJ reserve refilled
  //                              at 300 W, and carrying the body along costs 0.2 m g |v| (on)
  //   --avatar-empty rest|stop   when an avatar's reserve runs out: rest leaves resting power (it
  //                              slows to what that sustains); stop holds it until a quarter has
  //                              refilled (the stock worlds': rest)
  // The server document (docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md §6.1, §6.5.3; not an S7 switch):
  //   --doc PATH                 run the .ari document at PATH on the relay, headless: its init:
  //                              once the room is up, its on_tick: every room step (60 Hz), under
  //                              the DSL's step and time caps (ariadne.limits.*, which --set
  //                              reaches). It binds under ui.docs.arisrv, which no client is sent,
  //                              and reads the room through `room` (read-only). Its server: block's
  //                              publish: list names the namespaces every client is sent; only the
  //                              document writes them, so it needs --bind-writes on. (quit [code])
  //                              stops the relay with that exit status; requires: [relay] holds
  //                              only there. --set is applied before the seeds and the document
  //                              (WD0 in ARIADNE_WORLDS.md moves it last). Unset: no document
  //   --net-allow ORIGIN         let the server document reach ORIGIN, scheme://host[:port], as
  //                              ari's flag does (net_host.h): its data: sources (a cvcpkg://
  //                              package from https://cvcpkg.org) and its http verbs. Repeatable;
  //                              needs --doc. Off by default: a relay's document reaches no
  //                              network. Clients' programs and guests never get the network
  //   --net-policy FILE          ... with FILE's allow and credential lines (repeatable;
  //                              needs --doc)
  //   --proc-allow LINE, --proc-policy FILE, --proc-env NAME[=VALUE], --proc-allow-any, and the
  //   limits --proc-max-live, --proc-timeout, --proc-max-output, --proc-channel-capacity,
  //   --proc-kill-grace, --proc-rate
  //                              the OS programs the server document may run with proc-run, as
  //                              ari takes them (docs/ARIADNE.md 10.11; ARIADNE_STDIO.md 5.10).
  //                              Only with --doc; a client's own program never has proc-run.
  //                              --proc-allow-any and each `*` line are warnings on stderr before
  //                              the relay up line, which says programs=, and again at shutdown;
  //                              each start, exit and refusal is a line on stderr (an unbounded
  //                              start's with its arguments; at most 10 refusals a second)
  // Python (arisrvx only; docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md §6.5; stock arisrv refuses them):
  //   --python PATH              run the Python program at PATH beside the relay, on a script
  //                              thread of its own with an asyncio loop (pycvc.ariadne). It starts
  //                              before anything listens: the relay listens once its ASGI apps
  //                              have started, and a startup that fails stops arisrvx first. On
  //                              SIGTERM or SIGINT the program shuts down while the relay runs on,
  //                              so its last writes reach clients; then the relay stops. A program
  //                              that stops by itself stops the relay with its exit status
  //   --python-path DIR          put DIR on sys.path, ahead of PYTHONPATH (repeatable)
  //   --http-listen ADDR:PORT    serve the program's `app` (an ASGI app) there, for a program
  //                              that does not call serve_asgi itself
  //   --shutdown-timeout S       the ASGI servers' graceful stop, at most S seconds (default 10)
  //   --script-write-budget N    apply at most N bytes of the program's writes each room step;
  //                              the rest wait for the steps after, in order (default 65536; 0 =
  //                              no budget)
  //   --script-slow-ms MS        warn, naming it, when a sync function (a client's call, a server
  //                              document's export) runs longer than MS: it holds up every other
  //                              caller (default 50; 0 = never)
  //   --auth-timeout S           how long the relay waits for the program's authenticate hook
  //                              (host.authenticate) to judge a connection; one it does not judge
  //                              in time is refused (default 5)
  //   --call-concurrency N       the calls one principal may have in flight (default 8; 0 = no
  //                              limit); past it a call is answered rate_limited
  //   --call-rate N              the calls one principal may make a second (default 0 = no
  //                              limit); past it a call is answered rate_limited
  //   --net-threads N            the I/O threads of the host's connection engine, host.net
  //                              (docs/roadmap/ARIADNE_NET_ENGINE.md; default 2, at most the core
  //                              count). The engine starts when the program first asks for it
  // With an authenticate hook, the hook decides who joins instead of the room token: each
  // connection's bearer (gRPC's authorization header, WS's cvc-token.<t>) is handed to it, and its
  // principal keys the connection's bound writes, its calls' ctx.principal and their limits.
  // host.disconnect(principal) closes that principal's connections.
  // A server document's python: block runs on the script thread too (a --doc with one starts it
  // without --python), and the functions it and the program export are the document's, run there.
  // `arisrvx check [main.py] [flags]` runs the program and the document without serving and checks
  // the flags and the ports; `arisrvx python [args]` is the embedded interpreter.
  const char *s7_env = std::getenv("CVC_ARISRV_S7");
  const char *aoi_env = std::getenv("CVC_ARISRV_AOI");
  // CVC_ARISRV_S7: 0/off or 1/on (unset: on).
  std::string s7Arg = !s7_env || !*s7_env         ? "on"
                      : !std::strcmp(s7_env, "0") ? "off"
                      : !std::strcmp(s7_env, "1") ? "on"
                                                  : s7_env;
  std::string aoiMode = (aoi_env && *aoi_env) ? aoi_env : ""; // empty: the scene's default
  std::string relayGateArg = "on", relayJournal = "trim", scene = "default", bindWritesArg = "on";
  std::string roomTokenFile;
  bool roomTokenFlag = false; // --room-token-file was given (even with no path)
  std::string devicePinsFile;
  bool devicePinsFlag = false; // --device-pins was given (even with no path)
  std::string adaptArg = "on", videoMaxArg = "full", videoFloorArg = "thumb", viewerKbpsArg = "0";
  std::string aoiVideoMaxArg = "0", mediaStallArg = "40", mediaDelayArg = "100",
              admissionHoldArg = "2000", leaveGraceArg, idleTimeoutArg = "10",
              idleQuietMaxArg = "120";
  std::string laneListen, laneAdvertise, laneMediaArg = "off";
  std::string avatarEnergyArg, avatarEmptyArg; // "": the world's
  std::string simHzArg;                        // --sim-hz ("": the world's)
  std::string entityAoiArg;                    // --entity-aoi-m ("": the document's, else 250)
  std::string menagerieArg;                    // --mujoco-menagerie ("": find_mujoco_menagerie's)
  cvc::ariadne::NetHostConfig docNet;          // --net-allow, --net-policy: the --doc's network
  bool sceneFlag = false; // --scene was given (a --doc with a scene: is the world instead)
  bool leaveGraceFlag = false; // --leave-grace-s was given (it overrides the document's)
  std::string docPath;
  std::string docUri; // --doc as given (a cvc:// URI before it resolves to a file)
  cvc::ariadne::ProcHostConfig procConfig; // --proc-* (ARIADNE_STDIO.md 5.10)
  std::vector<std::string> procFlags;      // the --proc-* flags given, for a mistake's message
  bool docFlag = false;                                       // --doc was given (even with no path)
  std::vector<std::pair<std::string, std::string>> stateSets; // --set KEY=VALUE
  std::string pythonScript, httpListen, shutdownTimeoutArg = "10", writeBudgetArg = "65536";
  std::string slowMsArg = "50", authTimeoutArg = "5", callConcurrencyArg = "8", callRateArg = "0";
  std::string netThreadsArg = "2";
  std::string tlsCert, tlsKey, callResultMaxArg = "1048576";
  std::string streamMaxArg = "8", streamWindowMaxArg = "4194304", streamQueueMaxArg = "16777216",
              streamOpensArg = "60", streamChunkMaxArg = "262144";
  std::string clientsMaxArg = "4096", clientLogMaxArg = "32";
  std::string identitySaltFile, clientsFile;
  bool identitySaltFlag = false, clientsFileFlag = false; // given, even with no path
  std::string callKeysFile, callIssuer, callAudience,
      callMaxMembersArg = "8", callRoomsMaxArg = "64", callGraceArg = "30", callKbpsArg = "1500";
  bool callKeysFlag = false; // --call-keys was given (even with no path)
  std::string guestPasswordFile, rconPasswordFile;
  bool guestPasswordFlag = false, rconPasswordFlag = false, rconPlaintext = false;
  bool tlsCertFlag = false, tlsKeyFlag = false; // given (even with no path)
  std::vector<std::string> pythonPath;
  std::vector<std::string> pythonFlags; // the Python flags given, which stock arisrv refuses
  int firstFlag = 1;
#ifdef CVC_ARIADNE_PYTHON
  // arisrvx python [args]: the embedded interpreter as a plain python3.
  if (argc >= 2 && !std::strcmp(argv[1], "python"))
    return cvc::ariadne::python::Engine::python_main(
        {"arisrvx", {}, true}, std::vector<std::string>(argv + 2, argv + argc));
  // arisrvx check main.py [flags]: the program run without serving, and what it would need.
  const bool checkMode = argc >= 2 && !std::strcmp(argv[1], "check");
  if (checkMode) {
    firstFlag = 2;
    if (argc >= 3 && argv[2][0] != '-') {
      pythonScript = argv[2];
      firstFlag = 3;
    }
  }
#endif
  for (int i = firstFlag; i < argc; ++i) {
    const char *a = argv[i];
    auto next = [&](const char *d) { return (i + 1 < argc) ? argv[++i] : d; };
    if (!std::strcmp(a, "--room"))
      room = next("standup");
    else if (!std::strcmp(a, "--node-id"))
      nodeId = next("server");
    else if (!std::strcmp(a, "--state-listen"))
      stateListen = next(stateListen.c_str());
    else if (!std::strcmp(a, "--media-listen"))
      mediaListen = next(mediaListen.c_str());
#if CVC_ENABLE_WS
    else if (!std::strcmp(a, "--ws-listen"))
      wsListen = next(wsListen.c_str());
#endif
    else if (!std::strcmp(a, "--s7"))
      s7Arg = next("on");
    else if (!std::strcmp(a, "--aoi"))
      aoiMode = next("conference");
    else if (!std::strcmp(a, "--aoi-video-max"))
      aoiVideoMaxArg = next("");
    else if (!std::strcmp(a, "--relay-gate"))
      relayGateArg = next("on");
    else if (!std::strcmp(a, "--relay-journal"))
      relayJournal = next("trim");
    else if (!std::strcmp(a, "--media-stall-ms"))
      mediaStallArg = next("");
    else if (!std::strcmp(a, "--media-delay-ms"))
      mediaDelayArg = next("");
    else if (!std::strcmp(a, "--admission-hold-ms"))
      admissionHoldArg = next("");
    else if (!std::strcmp(a, "--leave-grace-s")) {
      leaveGraceArg = next("");
      leaveGraceFlag = true;
    } else if (!std::strcmp(a, "--idle-timeout-s"))
      idleTimeoutArg = next("");
    else if (!std::strcmp(a, "--idle-quiet-max-s"))
      idleQuietMaxArg = next("");
    else if (!std::strcmp(a, "--scene")) {
      scene = next("default");
      sceneFlag = true;
    } else if (!std::strcmp(a, "--bind-writes"))
      bindWritesArg = next("on");
    else if (!std::strcmp(a, "--room-token-file")) {
      roomTokenFlag = true;
      roomTokenFile = next("");
    } else if (!std::strcmp(a, "--guest-password-file")) {
      guestPasswordFlag = true;
      guestPasswordFile = next("");
    } else if (!std::strcmp(a, "--rcon-password-file")) {
      rconPasswordFlag = true;
      rconPasswordFile = next("");
    } else if (!std::strcmp(a, "--rcon-plaintext")) {
      rconPlaintext = true;
    } else if (!std::strcmp(a, "--device-pins")) {
      devicePinsFlag = true;
      devicePinsFile = next("");
    } else if (!std::strcmp(a, "--adapt"))
      adaptArg = next("on");
    else if (!std::strcmp(a, "--video-max"))
      videoMaxArg = next("");
    else if (!std::strcmp(a, "--video-floor"))
      videoFloorArg = next("");
    else if (!std::strcmp(a, "--viewer-kbps-max"))
      viewerKbpsArg = next("");
    else if (!std::strcmp(a, "--lane-listen"))
      laneListen = next("");
    else if (!std::strcmp(a, "--lane-advertise"))
      laneAdvertise = next("");
    else if (!std::strcmp(a, "--lane-media"))
      laneMediaArg = next("on");
    else if (!std::strcmp(a, "--avatar-energy"))
      avatarEnergyArg = next("on");
    else if (!std::strcmp(a, "--avatar-empty"))
      avatarEmptyArg = next("rest");
    else if (!std::strcmp(a, "--sim-hz"))
      simHzArg = next("");
    else if (!std::strcmp(a, "--entity-aoi-m"))
      entityAoiArg = next("");
    else if (!std::strcmp(a, "--mujoco-menagerie"))
      menagerieArg = next("");
    else if (!std::strcmp(a, "--doc")) {
      docFlag = true;
      docPath = next("");
    } else if (!std::strcmp(a, "--net-allow")) {
      docNet.allow.push_back(next(""));
      docNet.enabled = true;
    } else if (!std::strcmp(a, "--net-policy")) {
      docNet.policy_files.push_back(next(""));
      docNet.enabled = true;
    } else if (!std::strcmp(a, "--python")) {
      pythonFlags.push_back(a);
      pythonScript = next("");
    } else if (!std::strcmp(a, "--python-path")) {
      pythonFlags.push_back(a);
      pythonPath.push_back(next(""));
    } else if (!std::strcmp(a, "--http-listen")) {
      pythonFlags.push_back(a);
      httpListen = next("");
    } else if (!std::strcmp(a, "--shutdown-timeout")) {
      pythonFlags.push_back(a);
      shutdownTimeoutArg = next("");
    } else if (!std::strcmp(a, "--script-write-budget")) {
      pythonFlags.push_back(a);
      writeBudgetArg = next("");
    } else if (!std::strcmp(a, "--script-slow-ms")) {
      pythonFlags.push_back(a);
      slowMsArg = next("");
    } else if (!std::strcmp(a, "--auth-timeout")) {
      pythonFlags.push_back(a);
      authTimeoutArg = next("");
    } else if (!std::strcmp(a, "--call-concurrency")) {
      pythonFlags.push_back(a);
      callConcurrencyArg = next("");
    } else if (!std::strcmp(a, "--call-rate")) {
      pythonFlags.push_back(a);
      callRateArg = next("");
    } else if (!std::strcmp(a, "--net-threads")) {
      pythonFlags.push_back(a);
      netThreadsArg = next("");
    } else if (!std::strcmp(a, "--tls-cert")) {
      tlsCertFlag = true;
      tlsCert = next("");
    } else if (!std::strcmp(a, "--tls-key")) {
      tlsKeyFlag = true;
      tlsKey = next("");
    } else if (!std::strcmp(a, "--call-result-max")) {
      callResultMaxArg = next("");
    } else if (!std::strcmp(a, "--stream-max")) {
      streamMaxArg = next("");
    } else if (!std::strcmp(a, "--stream-window-max")) {
      streamWindowMaxArg = next("");
    } else if (!std::strcmp(a, "--stream-queue-max")) {
      streamQueueMaxArg = next("");
    } else if (!std::strcmp(a, "--stream-opens-per-minute")) {
      streamOpensArg = next("");
    } else if (!std::strcmp(a, "--stream-chunk-max")) {
      streamChunkMaxArg = next("");
    } else if (!std::strcmp(a, "--call-keys")) {
      callKeysFlag = true;
      callKeysFile = next("");
    } else if (!std::strcmp(a, "--call-issuer")) {
      callIssuer = next("");
    } else if (!std::strcmp(a, "--call-audience")) {
      callAudience = next("");
    } else if (!std::strcmp(a, "--call-max-members")) {
      callMaxMembersArg = next("");
    } else if (!std::strcmp(a, "--call-rooms-max")) {
      callRoomsMaxArg = next("");
    } else if (!std::strcmp(a, "--call-grace-s")) {
      callGraceArg = next("");
    } else if (!std::strcmp(a, "--call-kbps-max")) {
      callKbpsArg = next("");
    } else if (!std::strcmp(a, "--clients-max")) {
      clientsMaxArg = next("");
    } else if (!std::strcmp(a, "--client-log-max")) {
      clientLogMaxArg = next("");
    } else if (!std::strcmp(a, "--identity-salt-file")) {
      identitySaltFlag = true;
      identitySaltFile = next("");
    } else if (!std::strcmp(a, "--clients-file")) {
      clientsFileFlag = true;
      clientsFile = next("");
    } else if (!std::strcmp(a, cvc::ariadne::kProcAllowAnyFlag)) {
      procConfig.allow_any = true;
      procFlags.push_back(a);
    } else if (const char *const *pf = std::find_if(std::begin(cvc::ariadne::kProcValueFlags),
                                                    std::end(cvc::ariadne::kProcValueFlags),
                                                    [a](const char *f) {
                                                      const std::size_t n = std::strlen(f);
                                                      return !std::strncmp(a, f, n) &&
                                                             (a[n] == '\0' || a[n] == '=');
                                                    });
               pf != std::end(cvc::ariadne::kProcValueFlags)) {
      const std::size_t n = std::strlen(*pf);
      const std::string value = a[n] == '=' ? std::string(a + n + 1) : std::string(next(""));
      if (const std::string why = cvc::ariadne::apply_proc_flag(procConfig, *pf, value);
          !why.empty()) {
        std::fprintf(stderr, "arisrv: %s\n", why.c_str());
        return 2;
      }
      procFlags.push_back(*pf);
    } else if (!std::strcmp(a, "--set")) {
      std::pair<std::string, std::string> kv;
      const char *v = next("");
      if (!cvc::ariadne::parse_state_set(v, kv)) {
        std::fprintf(stderr, "[arisrv] --set expects KEY=VALUE, got '%s'\n", v);
        return 2;
      }
      stateSets.push_back(std::move(kv));
    }
  }
  // A program runs only from the server document: without one, a --proc-* flag is a mistake.
  if (!procFlags.empty() && !docFlag) {
    std::fprintf(stderr, "arisrv: %s: programs run only from a server document (--doc)\n",
                 procFlags.front().c_str());
    return 2;
  }
  if (aoiMode.empty())
    aoiMode = scene == "large" ? "hall" : "conference";
  if (!check_choice("--s7", s7Arg, {"on", "off"}) ||
      !check_choice("--aoi", aoiMode, {"off", "conference", "hall"}) ||
      !check_choice("--relay-gate", relayGateArg, {"on", "off"}) ||
      !check_choice("--relay-journal", relayJournal, {"trim", "keep"}) ||
      !check_choice("--scene", scene, {"default", "large"}) ||
      !check_choice("--bind-writes", bindWritesArg, {"on", "off"}) ||
      !check_choice("--adapt", adaptArg, {"on", "off"}) ||
      !check_choice("--video-max", videoMaxArg, {"full", "half", "quarter", "thumb", "off"}) ||
      !check_choice("--video-floor", videoFloorArg, {"full", "half", "quarter", "thumb", "off"}) ||
      !check_choice("--lane-media", laneMediaArg, {"on", "off"}) ||
      (!avatarEnergyArg.empty() &&
       !check_choice("--avatar-energy", avatarEnergyArg, {"on", "off"})) ||
      (!avatarEmptyArg.empty() &&
       !check_choice("--avatar-empty", avatarEmptyArg, {"rest", "stop"})))
    return 2;
  long aoiVideoMaxN = 0, mediaStallMs = 40, mediaDelayMs = 100, admissionHoldMs = 2000,
       leaveGraceS = -1, idleTimeoutS = 10, // leaveGraceS -1: the document's, else 300
      idleQuietMaxS = 120;
  if (!check_count("--aoi-video-max", aoiVideoMaxArg, aoiVideoMaxN) ||
      !check_count("--media-stall-ms", mediaStallArg, mediaStallMs) ||
      !check_count("--media-delay-ms", mediaDelayArg, mediaDelayMs) ||
      !check_count("--admission-hold-ms", admissionHoldArg, admissionHoldMs) ||
      (leaveGraceFlag && !check_count("--leave-grace-s", leaveGraceArg, leaveGraceS)) ||
      !check_count("--idle-timeout-s", idleTimeoutArg, idleTimeoutS) ||
      !check_count("--idle-quiet-max-s", idleQuietMaxArg, idleQuietMaxS))
    return 2;
  long viewerKbps = 0, callResultMax = 0, clientsMax = 0, clientLogMax = 0;
  if (!check_count("--viewer-kbps-max", viewerKbpsArg, viewerKbps) ||
      !check_count("--call-result-max", callResultMaxArg, callResultMax) ||
      !check_count("--clients-max", clientsMaxArg, clientsMax) ||
      !check_count("--client-log-max", clientLogMaxArg, clientLogMax))
    return 2;
  if ((identitySaltFlag && identitySaltFile.empty()) || (clientsFileFlag && clientsFile.empty())) {
    std::fprintf(stderr, "arisrv: --identity-salt-file and --clients-file need a path\n");
    return 2;
  }
  if (clientsFileFlag && !identitySaltFlag) {
    // Under a new salt every id is new: the saved records would never match a client.
    std::fprintf(stderr, "arisrv: --clients-file needs --identity-salt-file\n");
    return 2;
  }
  if (clientsMax < 1 || clientLogMax < 1) {
    std::fprintf(stderr, "arisrv: --clients-max and --client-log-max must be at least 1\n");
    return 2;
  }
  double entityAoiM = -1.0; // < 0: the document's, else the default
  if (!entityAoiArg.empty()) {
    char *end = nullptr;
    entityAoiM = std::strtod(entityAoiArg.c_str(), &end);
    if (end == entityAoiArg.c_str() || *end != '\0' || !(entityAoiM >= 0.0) ||
        !std::isfinite(entityAoiM)) {
      std::fprintf(stderr, "arisrv: --entity-aoi-m must be a number of metres, 0 or more\n");
      return 2;
    }
  }
  // Call rooms (ARIADNE_CALLS.md §2.2): the keys' file must be one arisrv can read and parse, with
  // the issuer and audience the tokens must name. Read again on SIGHUP (below).
  long callMaxMembers = 8, callRoomsMax = 64, callGraceS = 30, callKbps = 1500;
  if (!check_count("--call-max-members", callMaxMembersArg, callMaxMembers) ||
      !check_count("--call-rooms-max", callRoomsMaxArg, callRoomsMax) ||
      !check_count("--call-grace-s", callGraceArg, callGraceS) ||
      !check_count("--call-kbps-max", callKbpsArg, callKbps))
    return 2;
  cvc::net::call_key_set callKeys;
  file_stamp callKeysAtStart;
  if (callKeysFlag) {
    if (callMaxMembers < 2 || callMaxMembers > 8 || callRoomsMax < 1) {
      std::fprintf(stderr,
                   "arisrv: --call-max-members is 2 to 8, and --call-rooms-max at least 1\n");
      return 2;
    }
    if (callIssuer.empty() || callAudience.empty()) {
      std::fprintf(stderr, "arisrv: --call-keys needs --call-issuer (TX.WTF's base URL) and "
                           "--call-audience (this relay's public URL)\n");
      return 2;
    }
    if (bindWritesArg != "on") {
      std::fprintf(stderr, "arisrv: --call-keys needs bound writes (--bind-writes on): a call "
                           "member writes only its own participant in its room\n");
      return 2;
    }
    if (!cvc::device_keys_available()) {
      std::fprintf(stderr, "arisrv: --call-keys: this build has no device keys (OpenSSL), which a "
                           "call member's admission needs\n");
      return 2;
    }
    callKeysAtStart = stamp_of(callKeysFile); // before the read: a change meanwhile is seen
    std::ifstream in(callKeysFile, std::ios::binary);
    const std::string text = in ? std::string(std::istreambuf_iterator<char>(in), {}) : "";
    std::string why;
    std::optional<cvc::net::call_key_set> keys =
        callKeysFile.empty() || !in ? std::nullopt : cvc::net::parse_call_keys(text, &why);
    if (!keys) {
      if (why.empty())
        std::fprintf(stderr, "arisrv: --call-keys: cannot read '%s'\n", callKeysFile.c_str());
      else
        std::fprintf(stderr, "arisrv: --call-keys: '%s' is not a call key set: %s\n",
                     callKeysFile.c_str(), why.c_str());
      return 2;
    }
    callKeys = std::move(*keys);
  } else if (!callIssuer.empty() || !callAudience.empty()) {
    std::fprintf(stderr, "arisrv: --call-issuer and --call-audience go with --call-keys\n");
    return 2;
  }
  if (callKeysFlag && room.rfind("call-", 0) == 0) {
    std::fprintf(stderr, "arisrv: --room %s: with --call-keys, call-* names the call rooms\n",
                 room.c_str());
    return 2;
  }
#ifndef _WIN32
  // SIGHUP reads --call-keys and --tls-cert/--tls-key again. A relay with either blocks it now,
  // before any thread starts, so only its sigwait thread (below) takes it.
  if (callKeysFlag || tlsCertFlag || tlsKeyFlag) {
    sigset_t hup;
    sigemptyset(&hup);
    sigaddset(&hup, SIGHUP);
    pthread_sigmask(SIG_BLOCK, &hup, nullptr);
  }
#endif
  long streamMax = 0, streamWindowMax = 0, streamQueueMax = 0, streamOpens = 0, streamChunkMax = 0;
  if (!check_count("--stream-max", streamMaxArg, streamMax) ||
      !check_count("--stream-window-max", streamWindowMaxArg, streamWindowMax) ||
      !check_count("--stream-queue-max", streamQueueMaxArg, streamQueueMax) ||
      !check_count("--stream-opens-per-minute", streamOpensArg, streamOpens) ||
      !check_count("--stream-chunk-max", streamChunkMaxArg, streamChunkMax))
    return 2;
  if (streamWindowMax < 1 || streamQueueMax < 1 || streamOpens < 1 || streamChunkMax < 1 ||
      streamChunkMax > (16L << 20)) {
    std::fprintf(stderr, "arisrv: --stream-window-max, --stream-queue-max and "
                         "--stream-opens-per-minute must be at least 1, and --stream-chunk-max "
                         "from 1 to 16777216\n");
    return 2;
  }
  long simHzN = 0; // 0: the world's rate
  if (!simHzArg.empty() && (!check_count("--sim-hz", simHzArg, simHzN) ||
                            !cvc::sim_rate_valid(static_cast<double>(simHzN)))) {
    std::fprintf(stderr, "arisrv: --sim-hz must be a whole number from %.0f to %.0f\n",
                 cvc::kSimRateMin, cvc::kSimRateMax);
    return 2;
  }
#ifdef CVC_ARIADNE_PYTHON
  double shutdownTimeout = 10.0, authTimeout = 5.0, callRate = 0.0;
  long writeBudget = 65536, slowMs = 50, callConcurrency = 8, netThreads = 2;
  if (!check_seconds("--shutdown-timeout", shutdownTimeoutArg, shutdownTimeout) ||
      !check_count("--script-write-budget", writeBudgetArg, writeBudget) ||
      !check_count("--script-slow-ms", slowMsArg, slowMs) ||
      !check_seconds("--auth-timeout", authTimeoutArg, authTimeout) ||
      !check_count("--call-concurrency", callConcurrencyArg, callConcurrency) ||
      !check_rate("--call-rate", callRateArg, callRate) ||
      !check_count("--net-threads", netThreadsArg, netThreads) ||
      (!httpListen.empty() && !check_address("--http-listen", httpListen)))
    return 2;
  const bool pythonGiven =
      std::find(pythonFlags.begin(), pythonFlags.end(), "--python") != pythonFlags.end();
  if ((pythonGiven && pythonScript.empty()) ||
      std::find(pythonPath.begin(), pythonPath.end(), "") != pythonPath.end()) {
    std::fprintf(stderr, "arisrvx: --python and --python-path expect a path\n");
    return 2;
  }
  if (checkMode && pythonGiven) {
    std::fprintf(stderr, "arisrvx: check names its program first: arisrvx check main.py\n");
    return 2;
  }
  if (checkMode && pythonScript.empty() && !docFlag) {
    std::fprintf(stderr, "usage: arisrvx check [main.py] [relay flags]: a program, a --doc, or "
                         "both\n");
    return 2;
  }
  if (!httpListen.empty() && pythonScript.empty()) {
    std::fprintf(stderr, "arisrvx: --http-listen serves the --python program's app; give one\n");
    return 2;
  }
  // Before the app: the interpreter outlives every runtime and tree it is lent.
  cvc::ariadne::python::Engine python({"arisrvx", pythonPath, /*server=*/true});
  if (!python.ok()) {
    std::fprintf(stderr, "arisrvx: %s\n", python.error().c_str());
    return 1;
  }
#else
  if (!pythonFlags.empty()) {
    std::fprintf(stderr,
                 "arisrv: %s is for arisrvx, the relay with an embedded Python (cvcpkg install "
                 "arisrvx)\n",
                 pythonFlags.front().c_str());
    return 2;
  }
#endif
  cvc::ariadne::conference::rung_params rungs;
  rungs.adapt = adaptArg == "on";
  (void)cvc::parse_video_rung(videoMaxArg, rungs.max_rung);
  (void)cvc::parse_video_rung(videoFloorArg, rungs.floor_rung);
  rungs.viewer_kbps_max = static_cast<double>(viewerKbps);
  // Each viewer's rung (the controller, once a second) and the camera frames shaped to it (the
  // shaper, on the transports' reader threads). Declared before the transports, so they outlive
  // every fan that calls the shaper.
  cvc::ariadne::conference::room_rung_controller rung_ctl(rungs);
  cvc::fast_lane_server_config laneCfg;
  if (!laneListen.empty()) {
    // ADDR:PORT, an IPv6 address in brackets ("[::]:7703"); the bind address without them.
    std::string laneHost, lanePort;
    long port = 0;
    if (!cvc::split_target(laneListen, laneHost, lanePort) ||
        !check_count("--lane-listen (port)", lanePort, port) || port < 1 || port > 65535)
      return 2;
    if (!cvc::fast_lane_rtc_available()) {
      std::fprintf(stderr, "arisrv: --lane-listen: this build has no WebRTC (CVC_ENABLE_RTC)\n");
      return 2;
    }
    laneCfg.bind_address = laneHost;
    laneCfg.port = static_cast<std::uint16_t>(port);
    for (std::size_t at = 0; at < laneAdvertise.size();) {
      const std::size_t comma = laneAdvertise.find(',', at);
      const std::string ip =
          laneAdvertise.substr(at, comma == std::string::npos ? comma : comma - at);
      if (!ip.empty())
        laneCfg.advertise.push_back(ip);
      at = comma == std::string::npos ? laneAdvertise.size() : comma + 1;
    }
  }
  cvc::media_rung_shaper shaper;
  // Set once, before the loop, when the lane is on: a viewer whose lane is open gets its media
  // there, so the reliable endpoints send it none.
  std::atomic<cvc::fast_lane_server *> laneOf{nullptr};
  const auto shape = [&shaper, &laneOf](const cvc::media_frame &f, const std::string &viewer) {
    if (cvc::fast_lane_server *l = laneOf.load(); l && l->lane_open(viewer))
      return cvc::media_shape{true, nullptr};
    return shaper.shape(f, viewer);
  };
  const auto lane_shape = [&shaper](const cvc::media_frame &f, const std::string &viewer) {
    return shaper.shape(f, viewer);
  };
  const int aoiVideoMax = static_cast<int>((std::min)(aoiVideoMaxN, 1000000L));
  const bool s7 = s7Arg == "on";
  if (!s7)
    aoiMode = "off";
  const bool relayGate = s7 && relayGateArg == "on";
  const bool trimJournal = s7 && relayJournal == "trim";
  const long stallMs = s7 ? mediaStallMs : 0L;
  // The hold waits for a filter only the area of interest installs.
  const long holdMs = aoiMode != "off" ? (std::min)(admissionHoldMs, 600000L) : 0L;
  // The call rooms (ARIADNE_CALLS.md §2), one gate for both transports, as the write gate is.
  std::shared_ptr<cvc::ariadne::conference::call_rooms> callRooms;
  if (callKeysFlag) {
    cvc::ariadne::conference::call_rooms::options o;
    o.issuer = callIssuer;
    o.audience = callAudience;
    o.max_members = static_cast<std::size_t>(callMaxMembers);
    o.rooms_max = static_cast<std::size_t>(callRoomsMax);
    o.grace_s = static_cast<double>(callGraceS);
    o.kbps_max = static_cast<double>(callKbps);
    o.log = [](const std::string &line) {
      std::printf("[arisrv] %s\n", line.c_str());
      std::fflush(stdout);
    };
    callRooms = std::make_shared<cvc::ariadne::conference::call_rooms>(std::move(o));
    callRooms->set_keys(callKeys);
  }
  // One gate for both transports, so a pid held on one cannot be claimed on the other.
  std::shared_ptr<cvc::state_inbound_gate> bindGate;
  // A client's own profile.name write, which the gate refuses (the name is the relay's): queued
  // here on a transport thread, and granted as a rename on the room loop (ARISRV_IDENTITY.md ID1),
  // so a client that predates server.set keeps its name. At most 256 wait at once.
  std::mutex nameRequestsMu;
  std::vector<std::pair<std::string, std::string>> nameRequests;
  if (bindWritesArg == "on") {
    auto gate = std::make_shared<cvc::ariadne::conference::room_write_gate>(room);
    gate->set_name_requests([&](const std::string &pid, const std::string &name) {
      std::lock_guard<std::mutex> lk(nameRequestsMu);
      if (nameRequests.size() < 256)
        nameRequests.emplace_back(pid, name);
    });
    // A call member writes its own participant in its call's room, and nothing else.
    if (callRooms)
      gate->set_call_rooms(
          [calls = callRooms](const std::string &pid) { return calls->room_of(pid); });
    bindGate = gate;
  }
  // The room token: from the file (its first line, trimmed), else the environment. Not taken from
  // the command line, which other users of the host can read. A token asked for must be one: a
  // flag with no path, an unreadable or blank file, or a set but empty variable stops arisrv here
  // instead of opening the room.
  std::string roomToken;
  bool tokenAsked = false;
  if (roomTokenFlag) {
    tokenAsked = true;
    std::ifstream in(roomTokenFile);
    if (roomTokenFile.empty() || !in || !std::getline(in, roomToken)) {
      std::fprintf(stderr, "arisrv: --room-token-file: cannot read '%s'\n", roomTokenFile.c_str());
      return 2;
    }
    while (!roomToken.empty() && std::isspace(static_cast<unsigned char>(roomToken.back())))
      roomToken.pop_back();
  } else if (const char *t = std::getenv("CVC_ARISRV_ROOM_TOKEN")) {
    tokenAsked = true;
    roomToken = t;
  }
  if (tokenAsked && !cvc::valid_room_token(roomToken)) {
    std::fprintf(stderr, "arisrv: the room token must be 16 to 256 characters from "
                         "[A-Za-z0-9._~-]\n");
    return 2;
  }
  // The guest password (ID2) and the rcon password (ID3): each from its file (its first line, as
  // it is but its line ending), else the environment, never the command line. One asked for must be
  // one, as for the room token. Clients present the guest password's hash as the room token.
  const auto read_secret = [](const std::string &path, std::string &out) {
    std::ifstream in(path, std::ios::binary);
    if (path.empty() || !in || !std::getline(in, out))
      return false;
    while (!out.empty() && (out.back() == '\r' || out.back() == '\n'))
      out.pop_back();
    return true;
  };
  std::string guestPassword, rconPassword;
  bool guestAsked = false, rconAsked = false;
  if (guestPasswordFlag) {
    guestAsked = true;
    if (!read_secret(guestPasswordFile, guestPassword)) {
      std::fprintf(stderr, "arisrv: --guest-password-file: cannot read '%s'\n",
                   guestPasswordFile.c_str());
      return 2;
    }
  } else if (const char *g = std::getenv("CVC_ARISRV_GUEST_PASSWORD")) {
    guestAsked = true;
    guestPassword = g;
  }
  if (rconPasswordFlag) {
    rconAsked = true;
    if (!read_secret(rconPasswordFile, rconPassword)) {
      std::fprintf(stderr, "arisrv: --rcon-password-file: cannot read '%s'\n",
                   rconPasswordFile.c_str());
      return 2;
    }
  } else if (const char *p = std::getenv("CVC_ARISRV_RCON_PASSWORD")) {
    rconAsked = true;
    rconPassword = p;
  }
  if ((guestAsked && !cvc::valid_guest_password(guestPassword)) ||
      (rconAsked && !cvc::valid_guest_password(rconPassword))) {
    std::fprintf(stderr, "arisrv: a guest or rcon password is 1 to 256 bytes with no control "
                         "characters\n");
    return 2;
  }
  if (guestAsked && tokenAsked) {
    std::fprintf(stderr, "arisrv: a relay takes a room token or a guest password, not both\n");
    return 2;
  }
  if (guestAsked)
    roomToken = cvc::guest_password_bearer(guestPassword);
  // The gRPC planes' certificate chain and key (--tls-cert, --tls-key): both, readable, a pair
  // that loads, or arisrv stops here rather than serve in the clear. The planes serve the pair
  // tlsIdentity holds, which SIGHUP and a change to either file replace (below).
  const auto slurp = [](const std::string &path, std::string &out) {
    std::ifstream in(path, std::ios::binary);
    if (path.empty() || !in)
      return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
  };
  std::shared_ptr<cvc::state_tls_identity> tlsIdentity;
  std::pair<file_stamp, file_stamp> tlsAtStart;
  if (tlsCertFlag || tlsKeyFlag) {
    if (!tlsCertFlag || !tlsKeyFlag) {
      std::fprintf(stderr, "arisrv: --tls-cert and --tls-key go together\n");
      return 2;
    }
    tlsAtStart = {stamp_of(tlsCert), stamp_of(tlsKey)}; // before the read, as --call-keys'
    std::string certPem, keyPem;
    if (!slurp(tlsCert, certPem) || certPem.empty()) {
      std::fprintf(stderr, "arisrv: --tls-cert: cannot read '%s'\n", tlsCert.c_str());
      return 2;
    }
    if (!slurp(tlsKey, keyPem) || keyPem.empty()) {
      std::fprintf(stderr, "arisrv: --tls-key: cannot read '%s'\n", tlsKey.c_str());
      return 2;
    }
    // A pair outside its dates is served at start, with a warning: native clients refuse it, but
    // the rest of the relay runs until a renewal replaces it. A reload refuses one.
    tlsIdentity = std::make_shared<cvc::state_tls_identity>();
    using tls_outcome = cvc::state_tls_identity::outcome;
    std::string why, anyWhy;
    if (tlsIdentity->update(certPem, keyPem, &why) == tls_outcome::refused) {
      if (tlsIdentity->update(certPem, keyPem, &anyWhy, cvc::state_tls_identity::dates::any) ==
          tls_outcome::refused) {
        std::fprintf(stderr, "arisrv: --tls-cert '%s' and --tls-key '%s' do not load: %s\n",
                     tlsCert.c_str(), tlsKey.c_str(), anyWhy.c_str());
        return 2;
      }
      std::fprintf(stderr,
                   "arisrv: warning: --tls-cert '%s': %s, so native clients refuse it until a "
                   "reload replaces it\n",
                   tlsCert.c_str(), why.c_str());
    }
  }
  // The device-key pins, one store for both transports (a device id pinned on one is checked on
  // the other). A pin file asked for must be one arisrv can add to.
  if (devicePinsFlag) {
    std::ofstream probe(devicePinsFile, std::ios::app);
    if (devicePinsFile.empty() || !probe) {
      std::fprintf(stderr, "arisrv: --device-pins: cannot write '%s'\n", devicePinsFile.c_str());
      return 2;
    }
  }
  const auto devicePins = std::make_shared<cvc::state_device_pins>(devicePinsFile);

#ifdef CVC_ARIADNE_WASM
  // Clients' WebAssembly guests (client_guests:), on wasmtime: the engine before the app, so it
  // outlives the server document that runs them and the pool tasks that compile them. Null when
  // its runtime could not start; a document that asks for guests then stops arisrvx below.
  std::string wasmError;
  const std::shared_ptr<cvc::ariadne::ScriptEngine> wasmGuests =
      cvc::ariadne::wasm::make_engine(wasmError);
#endif

  cvc::app app;
  if (!menagerieArg.empty()) // the documents' worlds take it too (world_worker::options)
    app.properties(cvc::ariadne::kMujocoMenagerieProperty, menagerieArg);
  // The server document's network, before it is read: its data: sources and http verbs reach the
  // --net-allow origins only. It is this app's, which runs the document; clients' programs and
  // guests run default-deny, with no network verbs (ServerDocument::run_client_program).
  if (docNet.enabled) {
    if (!docFlag) {
      std::fprintf(stderr, "arisrv: --net-allow and --net-policy are the --doc's network: give "
                           "a --doc\n");
      return 2;
    }
    if (const std::string error = cvc::ariadne::enable_net(app, docNet); !error.empty()) {
      std::fprintf(stderr, "arisrv: %s\n", error.c_str());
      return 2;
    }
  }
  // What stops the relay: a SIGINT or SIGTERM once signals are routed here (route_signals, below),
  // a server document that fails or quits, or an arisrvx Python program that ends. The flag is
  // this app's (host_signals.h); the route is what lets a signal handler reach it.
  cvc::ariadne::host_signals &signals = cvc::ariadne::signals_of(app);
  std::optional<cvc::ariadne::signal_route> signalRoute; // goes before the app
  const auto route_signals = [&] {
    if (!signalRoute)
      signalRoute.emplace(app, cvc::ariadne::signal_route::mode::stop);
  };
#ifdef CVC_ARIADNE_PYTHON
  // Before the server document is read: its requires: python, and its python: block, are this
  // app's engine's to answer (use_script_engine is not called for a server document).
  python.register_on(app);
#endif

  // --proc-*: what the server document may run, its start warnings and its log (made before the
  // document, so the log outlives it).
  std::vector<std::string> procWarnings;
  std::shared_ptr<void> procLog;
  // The server document's server: block, read now, before anything listens: the shard below is
  // scoped by it, and a document that does not parse stops arisrv here. It runs once the room is
  // up (below the seeding).
  std::unique_ptr<cvc::ariadne::StdioLog> docOutput; // its stdout and stderr; it outlives it
  std::unique_ptr<cvc::ariadne::ServerDocument> serverDoc;
  // The server document's world held while this thread steps it (the holon's step, the document's
  // drain) and reads it (its entities, what it has on, its wakes), so arisrvx's Python reaches it
  // between them (host.entities, a WorldEntities that takes it: AppRuntime::set_world_hold).
  const std::shared_ptr<cvc::ariadne::world_worker::hold_state> docWorldHold =
      cvc::ariadne::world_worker::make_hold();
  if (docFlag) {
    if (docPath.empty()) {
      std::fprintf(stderr, "arisrv: --doc expects a path\n");
      return 2;
    }
    docUri = docPath;
    // A stock server world by its URI (cvc://worlds/traffic.ari): the file libcvc installs.
    if (docPath.rfind("cvc://", 0) == 0) {
      cvc::ariadne::register_cvc_uri_handler(app);
      const cvc::ariadne::UriResult found = cvc::ariadne::resolve(app, docPath);
      if (!found.ok || found.canonical.empty()) {
        std::fprintf(stderr, "arisrv: --doc: %s: %s\n", docPath.c_str(),
                     found.error.empty() ? "not found" : found.error.c_str());
        return 2;
      }
      docPath = found.canonical;
    }
    serverDoc = std::make_unique<cvc::ariadne::ServerDocument>(app, room);
    serverDoc->runtime().set_world_hold(docWorldHold);
    // What it and its modules print, from init:'s first line: each line of it labelled here
    // (docs/ARIADNE.md 9.7). arisrvx check prints its own lines so.
    {
      cvc::ariadne::StdioLog::Options log;
      log.label = "[arisrv] server document";
#ifdef CVC_ARIADNE_PYTHON
      if (checkMode)
        log.label = "arisrvx check: --doc";
#endif
      log.write = [](cvc::state_exec::stdio_name n, const std::string &line) {
        std::FILE *const to = n == cvc::state_exec::stdio_name::err ? stderr : stdout;
        std::fprintf(to, "%s\n", line.c_str());
        std::fflush(to);
      };
      docOutput = std::make_unique<cvc::ariadne::StdioLog>(std::move(log));
      serverDoc->runtime().set_stdio(docOutput->stdio());
    }
    std::vector<std::string> warnings;
    if (const std::string error = serverDoc->read(docPath, &warnings); !error.empty()) {
      std::fprintf(stderr, "arisrv: --doc: %s\n", error.c_str());
      return 2;
    }
    for (const std::string &w : warnings)
      std::fprintf(stderr, "arisrv: --doc: %s\n", w.c_str());
    // ARIADNE_STDIO.md 5.10 (IO-9a): the programs it may run, said before anything listens.
    if (const std::string why = cvc::ariadne::enable_proc(app, procConfig); !why.empty()) {
      std::fprintf(stderr, "arisrv: --proc-*: %s\n", why.c_str());
      return 2;
    }
    procWarnings = cvc::ariadne::proc_server_warnings(cvc::ariadne::proc_host_status(app), docPath);
    for (const std::string &w : procWarnings)
      std::fprintf(stderr, "[arisrv] %s\n", w.c_str());
    if (cvc::ariadne::proc_host_status(app).enabled)
      procLog = cvc::ariadne::log_proc_events(
          app, [](const std::string &line) { std::fprintf(stderr, "[arisrv] %s\n", line.c_str()); },
          /*with_args=*/true, /*refusals_per_second=*/10);
    // A published namespace is the server's alone because bound writes refuse every client write
    // outside its own participant. Without them a client could write it.
    if (!serverDoc->block().publish.empty() && bindWritesArg != "on") {
      std::fprintf(stderr,
                   "arisrv: --doc: %s publishes namespaces, which needs bound writes "
                   "(--bind-writes on): without them a client could write there too\n",
                   docPath.c_str());
      return 2;
    }
    // A client program is its sender's own: bound writes say who sent it.
    if (serverDoc->block().client_programs.on && bindWritesArg != "on") {
      std::fprintf(stderr,
                   "arisrv: --doc: %s runs client programs, which needs bound writes "
                   "(--bind-writes on): without them a connection could run one as another "
                   "participant\n",
                   docPath.c_str());
      return 2;
    }
    // So is a client's guest, and it needs the WebAssembly engine, which only arisrvx carries.
    if (serverDoc->block().client_guests.on) {
      if (bindWritesArg != "on") {
        std::fprintf(stderr,
                     "arisrv: --doc: %s runs clients' guests, which needs bound writes "
                     "(--bind-writes on): without them a connection could run one as another "
                     "participant\n",
                     docPath.c_str());
        return 2;
      }
#ifdef CVC_ARIADNE_WASM
      if (!wasmGuests) {
        std::fprintf(stderr,
                     "arisrvx: --doc: %s runs clients' guests, but WebAssembly did not start: %s\n",
                     docPath.c_str(), wasmError.c_str());
        return 2;
      }
      serverDoc->use_client_guests(wasmGuests);
#else
      std::fprintf(stderr,
                   "arisrv: --doc: %s runs clients' WebAssembly guests (client_guests:), which "
                   "arisrvx built with wasmtime runs (cvcpkg install arisrvx)\n",
                   docPath.c_str());
      return 2;
#endif
    }
  }

  // The room's world (ARIADNE_WORLDS.md WD1), chosen now so that a bad one stops the relay before
  // it listens; it is published below, where the room is set up. A --doc whose document's scene:
  // has nodes or lights is the world. Otherwise it is the stock world --scene names,
  // cvc://worlds/<name>.ari, or that world's C++ twin when the file can't be found or read.
  //
  // The world's rules (WD2): the avatars' archetypes, policy and controllers from its world: block,
  // gravity from its scene's physics:. A --doc that has a world: block sets them even when the
  // scene is a stock world's; otherwise they are the world document's (the C++ twin's are
  // default_world_rules()). --avatar-energy and --avatar-empty override its energy policy.
  cvc::ariadne::register_cvc_uri_handler(app);
  cvc::ariadne::register_world_block(app);
  // A server document's streams and rasters ((raster-open {... mirror: <published ns>})): a raster
  // mirrored into a published namespace reaches the clients that subscribe to it.
  cvc::ariadne::register_stream_intrinsics(app);
  namespace rconf = cvc::ariadne::conference;
  rconf::room_world world;
  std::string worldFrom;
  // The document the world came from, for a client that holds it to build the same world
  // (room_world_source, ARIADNE_WORLDS.md section 18.5, OW5c): none for a C++ twin.
  rconf::room_world_source worldSource;
  std::vector<std::string> worldWarnings;
  cvc::ariadne::world_rules rules = cvc::ariadne::default_world_rules();
  std::string rulesFrom;
  double stockHz = 0.0; // the stock world's scene: clock: hz (0: none)
  const bool docWorld =
      serverDoc && (!serverDoc->scene().nodes.empty() || !serverDoc->scene().lights.empty());
  if (serverDoc && (docWorld || serverDoc->world())) {
    if (const std::string e = cvc::ariadne::world_rules_from(serverDoc->scene(), serverDoc->world(),
                                                             rules, &worldWarnings);
        !e.empty()) {
      std::fprintf(stderr, "arisrv: --doc: %s: %s\n", docPath.c_str(), e.c_str());
      return 2;
    }
    rulesFrom = docPath;
  }
  if (docWorld) {
    if (sceneFlag) {
      std::fprintf(stderr,
                   "arisrv: --scene %s and --doc %s both name the room's world (the document has "
                   "a scene:); drop one\n",
                   scene.c_str(), docPath.c_str());
      return 2;
    }
    world = rconf::room_world_from_scene(serverDoc->scene(), &worldWarnings);
    worldFrom = docPath;
    worldSource = {docUri, rconf::file_sha256(docPath)};
  } else {
    worldFrom = "cvc://worlds/" + scene + ".ari";
    const cvc::ariadne::UriResult found = cvc::ariadne::resolve(app, worldFrom);
    cvc::ariadne::LoadResult lr;
    if (found.ok)
      lr = cvc::ariadne::load_file(app, found.canonical);
    if (found.ok && lr.ok) {
      stockHz = lr.scene.clock.hz;
      world = rconf::room_world_from_scene(lr.scene, &worldWarnings);
      worldSource = {worldFrom, rconf::file_sha256(found.canonical)};
      for (const std::string &w : lr.warnings)
        worldWarnings.push_back(w);
      if (rulesFrom.empty()) {
        // A stock world whose rules do not hold is a libcvc bug: say so and run its twin's.
        if (const std::string e = cvc::ariadne::world_rules_from(
                lr.scene, cvc::ariadne::find_world_block(lr), rules, &worldWarnings);
            !e.empty()) {
          worldWarnings.push_back(worldFrom + ": " + e + "; running the default rules instead");
          rules = cvc::ariadne::default_world_rules();
          rulesFrom = worldFrom + " (the default rules)";
        } else {
          rulesFrom = worldFrom;
        }
      }
    } else {
      worldWarnings.push_back(worldFrom + ": " + (found.ok ? lr.error : found.error) +
                              "; seeding its C++ twin instead");
      world = scene == "large" ? rconf::large_world() : rconf::default_world();
      worldFrom += " (its C++ twin)";
      if (rulesFrom.empty())
        rulesFrom = worldFrom; // default_world_rules(), as rules already holds
    }
  }
  if (!avatarEnergyArg.empty())
    rules.policy.energy.enabled = avatarEnergyArg == "on";
  if (!avatarEmptyArg.empty())
    rules.policy.energy.empty = avatarEmptyArg == "stop"
                                    ? cvc::ariadne::avatar_energy_policy::when_empty::stop
                                    : cvc::ariadne::avatar_energy_policy::when_empty::rest;
  // The world's rate (ARIADNE_WORLDS.md section 18.9): --sim-hz, else the world document's scene:
  // clock: hz, else 120 Hz. The holon runs at it, the server document's world is built on it (its
  // physics steps and its vehicles' navigator tick), and the room's clock section (written with
  // the rules below) has every client run its holon at it.
  double simHz = cvc::kSimRateDefault;
  std::string simHzFrom = "the default";
  if (simHzN > 0) {
    simHz = static_cast<double>(simHzN);
    simHzFrom = "--sim-hz";
  } else if (serverDoc && serverDoc->scene().clock.hz > 0.0) {
    simHz = serverDoc->scene().clock.hz;
    simHzFrom = docPath + "'s scene: clock: hz";
  } else if (stockHz > 0.0) {
    simHz = stockHz;
    simHzFrom = worldFrom + "'s scene: clock: hz";
  }

#ifdef CVC_ARIADNE_PYTHON
  // The operator's Python (arisrvx --python, a server document's python: block;
  // ARIADNE_SCRIPTING_HOSTS.md §6.2, §6.5). The relay lends it its app and the ServerLink, and the
  // server document's runtime, whose block runs on the script thread when the document loads.
  // The program runs on a script thread of its own: its writes are queued on the link and applied
  // by the room steps below, and the relay's events (a stop, a client's call, a call of one of the
  // document's Python functions) reach its loop through the link too, so this thread never takes
  // the GIL. It starts now, before anything listens.
  cvc::ariadne::python::ServerLink scriptLink;
  // host.guest_password_ok compares a credential's bearer with the guest password's here, so the
  // program never holds it (ARISRV_IDENTITY.md 2.4, ID4c).
  if (guestAsked)
    scriptLink.set_guest_password_bearer(roomToken);
  // The host's connection engine (host.net; ARIADNE_NET_ENGINE.md §2.7), made when the program
  // first asks for it. Declared before the loan, so it outlives what Python holds of it.
  std::mutex netMu;
  std::unique_ptr<cvc::net::net_engine> netEngine;
  cvc::ariadne::python::HostHandles scriptHandles;
  scriptHandles.net = [&]() {
    std::lock_guard<std::mutex> lock(netMu);
    if (!netEngine) {
      cvc::net::engine_options o;
      o.io_threads = static_cast<unsigned>(std::max(1L, netThreads));
      netEngine = std::make_unique<cvc::net::net_engine>(o);
      std::printf("[arisrvx] net: the connection engine runs %u I/O thread(s)\n",
                  netEngine->io_threads());
      std::fflush(stdout);
    }
    return netEngine.get();
  };
  scriptHandles.app = &app;
  scriptHandles.runtime = serverDoc ? &serverDoc->runtime() : nullptr;
  scriptHandles.mode = "server";
  scriptHandles.server = &scriptLink;
  scriptLink.set_room(room); // what the program's bridged users (host.room_presence ...) name
  const cvc::ariadne::python::Attachment scriptLent = python.attach(scriptHandles);
  cvc::ariadne::python::ServeOptions serveOpts;
  // The program's authenticate hook, as the planes call it (null without one), and the principals
  // it admitted, by id.
  cvc::state_authenticator relayAuthenticator;
  cvc::state_read_scope relayReadScope; // the program's read_scope hook, as the planes ask it
  std::mutex principalsMu;
  std::map<std::string, cvc::state_exec::value_t> principals;
  serveOpts.http_listen = httpListen;
  serveOpts.shutdown_timeout = shutdownTimeout;
  serveOpts.slow_ms = static_cast<double>(slowMs);
  serveOpts.call_concurrency = callConcurrency;
  serveOpts.call_rate = callRate;
  serveOpts.auth_timeout = authTimeout;
  // The script thread runs for a program, or for the server document's python: block alone.
  const bool docPython = serverDoc && serverDoc->has_block("python");
  const std::string scriptName =
      !pythonScript.empty() ? pythonScript : docPath + " (its python: block)";
  if (checkMode) {
    // arisrvx check: the program runs without serving, on an app nothing listens for, then the
    // document loads (its python: block on the script thread, its requires:, its init:); then
    // the program reports the ports.
    serveOpts.check = true;
    serveOpts.ports = {{"--state-listen", stateListen}, {"--media-listen", mediaListen}};
#if CVC_ENABLE_WS
    serveOpts.ports.emplace_back("--ws-listen", wsListen);
#endif
    if (!laneListen.empty())
      serveOpts.ports.emplace_back("--lane-listen", laneListen);
    std::thread checker;
    if (!pythonScript.empty() || docPython)
      checker = std::thread([&] { scriptLink.finish(python.serve(pythonScript, {}, serveOpts)); });
    if (checker.joinable())
      while (scriptLink.wait_start(std::chrono::milliseconds(100)) ==
             cvc::ariadne::python::ServerLink::Start::waiting) {
      }
    int status = 0;
    // What fails the check in a document that loads: an init: that failed. Served, that is a
    // warning and the relay serves the rest; checked, the document does not start as written
    // (ACV-9: 4.0.19 printed it and exited 0).
    std::string docProblem;
    if (serverDoc && (!checker.joinable() || !scriptLink.finished())) {
      try {
        for (const std::string &w : serverDoc->load(docPath))
          std::printf("arisrvx check: --doc: %s\n", w.c_str());
        if (serverDoc->runtime().init_failed())
          docProblem = "--doc " + docPath + ": its init: failed";
      } catch (const std::exception &e) {
        std::fprintf(stderr, "arisrvx check: --doc: %s\n", e.what());
        status = 1;
      }
    }
    if (!docProblem.empty())
      status = 1;
    std::fflush(stdout);
    int ran = 0;
    if (checker.joinable()) {
      // The program reports, then ends: the document's problem is one of its report's (a str, so
      // the program needs no pycvc to read it).
      cvc::ariadne::python::ServerLink::Event shutdown{"shutdown", 0, {}};
      if (!docProblem.empty())
        shutdown.value = cvc::state_exec::value_t(docProblem);
      scriptLink.post(std::move(shutdown));
      checker.join();
      ran = scriptLink.status();
    } else if (!docProblem.empty()) {
      std::fprintf(stderr, "arisrvx check: %s\n", docProblem.c_str());
    }
    std::fflush(stdout);
    return status ? status : ran;
  }
  // Signals now, so a stop during the program's startup is the program's to act on.
  route_signals();
  std::thread scriptThread;
  // Wait at most `seconds` for the program to end, then join it; false (it is left running, so
  // the interpreter may not be finalized) when it did not.
  const auto end_script = [&](double seconds) {
    if (!scriptLink.wait_finished(
            std::chrono::milliseconds(static_cast<long long>(seconds * 1000))))
      return false;
    scriptThread.join();
    return true;
  };
  if (!pythonScript.empty() || docPython) {
    std::printf("[arisrvx] python %s: %s on the script thread; the relay listens once it serves\n",
                python.version().c_str(), scriptName.c_str());
    std::fflush(stdout);
    scriptThread =
        std::thread([&] { scriptLink.finish(python.serve(pythonScript, {}, serveOpts)); });
    bool asked = false;
    const auto ask_stop = [&] {
      if (signals.stop_requested() && !asked) {
        scriptLink.post("shutdown");
        asked = true;
      }
    };
    while (scriptLink.wait_start(std::chrono::milliseconds(100)) ==
           cvc::ariadne::python::ServerLink::Start::waiting)
      ask_stop();
    ask_stop(); // a stop that came as it started serving: the relay never listens
    if (asked || scriptLink.start() != cvc::ariadne::python::ServerLink::Start::serving) {
      // It failed, ended or was stopped before it served: it shuts its servers down first.
      if (!end_script(shutdownTimeout + 5.0)) {
        std::fprintf(stderr, "arisrvx: python %s did not stop; exiting\n", scriptName.c_str());
        std::fflush(stdout);
        std::_Exit(1);
      }
      const int status = scriptLink.status();
      if (signals.stop_requested())
        return status;
      const std::string how = scriptLink.why().empty()
                                  ? "ended before it served (status " + std::to_string(status) + ")"
                                  : "did not start: " + scriptLink.why();
      std::fprintf(stderr, "arisrvx: python %s %s; the relay did not listen\n", scriptName.c_str(),
                   how.c_str());
      return status ? status : 1;
    }
    std::printf("[arisrvx] python: %s serves; the relay listens now\n", scriptName.c_str());
    std::fflush(stdout);
  }
  // Who joins (S5, ARIADNE_SCRIPTING_HOSTS.md §6.5.4): a program with an authenticate hook judges
  // each connection the relay accepts, on that connection's thread, within --auth-timeout; its
  // verdict (a principal: a dict with an id, or None) replaces the room token. The principals are
  // kept by id for the calls' ctx.principal.
  if (scriptThread.joinable() && scriptLink.authenticates()) {
    if (!roomToken.empty())
      std::printf("[arisrvx] python: the program's authenticate hook decides who joins; the room "
                  "token is not checked\n");
    else
      std::printf("[arisrvx] python: the program's authenticate hook decides who joins\n");
    std::fflush(stdout);
    relayAuthenticator = [&](const cvc::state_credential &c, std::string &why) -> std::string {
      namespace se = cvc::state_exec;
      if (scriptLink.finished()) {
        why = "unauthenticated: the relay's Python program has stopped";
        return std::string();
      }
      se::value_t verdict;
      std::string error;
      const bool ok = scriptLink.request(
          "authenticate",
          se::make_dict({{"bearer", se::value_t(c.bearer)},
                         {"transport", se::value_t(c.transport)},
                         {"peer", se::value_t(c.peer)}}),
          std::chrono::milliseconds(static_cast<long long>(authTimeout * 1000)), verdict, error);
      if (!ok) {
        std::printf("[arisrvx] authenticate (%s %s): %s\n", c.transport.c_str(), c.peer.c_str(),
                    error.c_str());
        std::fflush(stdout);
        why = "unauthenticated: the relay could not judge this connection";
        return std::string();
      }
      const se::value_t *id = se::field(verdict, "id");
      const std::string *text = id ? std::get_if<std::string>(&id->v) : nullptr;
      if (!text || text->empty()) {
        why = "unauthenticated: the relay refused this connection";
        return std::string();
      }
      // "call:" begins the principals the relay binds call members with (call_rooms.h), so a
      // program's can't share one and take a member's pid over.
      if (text->rfind("call:", 0) == 0) {
        std::printf("[arisrvx] authenticate (%s %s): the program's principal id '%s' begins "
                    "call:, which the relay keeps for call members; refused\n",
                    c.transport.c_str(), c.peer.c_str(), text->c_str());
        std::fflush(stdout);
        why = "unauthenticated: the relay refused this connection";
        return std::string();
      }
      std::lock_guard<std::mutex> lk(principalsMu);
      principals[*text] = verdict;
      return *text;
    };
    // What each principal reads (S6, §6.5.6): its connections are sent only the tree under the
    // prefixes its read_scope hook gave as it authenticated (or on host.refresh_scope), plus the
    // participant's own subtree. A principal the hook has not answered for reads nothing.
    if (scriptLink.read_scopes()) {
      std::printf("[arisrvx] python: the program's read_scope hook bounds what each principal "
                  "reads\n");
      std::fflush(stdout);
      relayReadScope = [&scriptLink, room](const std::string &principal, const std::string &node_id)
          -> std::shared_ptr<const cvc::state_delivery_filter> {
        std::vector<std::string> prefixes;
        if (!scriptLink.scope_of(principal, prefixes))
          return cvc::state_delivery_filter::nothing();
        return cvc::ariadne::conference::room_read_scope(std::move(prefixes), room, node_id);
      };
    }
  }
#endif

  // Presence: when a client's connection ends -- a native (gRPC) client exits, or a browser (WS)
  // tab closes -- mark it left so the roster and the avatar holon drop it at once, and remove its
  // subtree from the room tree once it has been away --leave-grace-s (room_departures), so the tree
  // does not keep a ghost of everyone who ever joined. A client back in time (a reconnect keeps its
  // pid) finds what it published still there. Both transports report the departed node id the same
  // way, on their own threads, so the id is only queued here; the main loop below applies it (where
  // every other room-tree write happens), and the writes ride the normal pump + relay forwarding.
  std::mutex departed_mu;
  std::vector<std::string> departed;
  // The grace: --leave-grace-s, else the document's server: leave_grace_s:, else 5 minutes.
  if (leaveGraceS < 0)
    leaveGraceS =
        serverDoc && serverDoc->block().leave_grace_s >= 0 ? serverDoc->block().leave_grace_s : 300;
  cvc::ariadne::conference::room_departures departures{std::chrono::seconds(leaveGraceS)};
  auto nextReap = std::chrono::steady_clock::now(); // departures.reap, about once a second
  const auto on_departed = [&](const std::string &node_id) {
    std::lock_guard<std::mutex> lk(departed_mu);
    departed.push_back(node_id);
  };

  // Relay byte streams (RELAY_STREAMS.md, X8a): one table for both transports, so a stream may
  // cross between them. Its admit hook lets two
  // participants of this room stream to each other: streamJoined is the room's roster as of the
  // loop's last pass (about 200 ms ago at most), so an open sent right after a join can be
  // refused, and a client retries it once. Only with bound writes. Declared before the
  // transports, whose readers ask it, so it outlives them.
  std::mutex streamJoinedMu;
  std::set<std::string> streamJoined;
  std::shared_ptr<cvc::relay_streams> streams;
  if (bindGate && streamMax > 0) {
    cvc::relay_stream_limits lim;
    lim.streams_out = lim.streams_in = static_cast<std::size_t>(streamMax);
    lim.window_max = static_cast<std::uint64_t>(streamWindowMax);
    lim.queue_max = static_cast<std::uint64_t>(streamQueueMax);
    lim.opens_per_minute = static_cast<std::uint32_t>((std::min)(streamOpens, 1000000L));
    lim.chunk_max = static_cast<std::uint32_t>(streamChunkMax);
    streams = std::make_shared<cvc::relay_streams>(lim);
    streams->set_admit([&room, &streamJoinedMu, &streamJoined,
                        calls = callRooms](const cvc::relay_stream_request &r, std::string &why) {
      // A call room's (ARIADNE_CALLS.md §2.4): both ends its present members.
      if (cvc::relay_stream_code code; calls && calls->admit_stream(r, room, code, why))
        return code;
      if (r.room != room) {
        why = "this relay's room is " + room;
        return cvc::relay_stream_code::refused;
      }
      std::lock_guard<std::mutex> lk(streamJoinedMu);
      if (!streamJoined.count(r.from_pid) || !streamJoined.count(r.to_pid)) {
        why = "both ends must be joined in the room";
        return cvc::relay_stream_code::refused;
      }
      return cvc::relay_stream_code::none;
    });
  }
#ifdef CVC_ARIADNE_PYTHON
  // The program's say on streams (RELAY_STREAMS.md §3, X8c). @stream_admit decides each open the
  // roster let through: the table asks it with its lock let go, and the open waits in the table
  // for the script thread's answer, which may cap the stream's rate. One unanswered a second past
  // --auth-timeout is refused. @stream_closed hears each stream's end. Without the hooks the
  // roster decides, as in stock arisrv. The answers hold the table weakly: one that comes after
  // the relay has gone is dropped.
  if (streams && scriptThread.joinable()) {
    namespace se = cvc::state_exec;
    cvc::relay_stream_limits lim = streams->limits();
    lim.admit_timeout =
        std::chrono::milliseconds(static_cast<long long>(authTimeout * 1000) + 1000);
    streams->set_limits(lim);
    const std::weak_ptr<cvc::relay_streams> table = streams;
    // The answers the script thread owes, by the table's ticket, so a ticket the table gives up on
    // (out of time, or its opener closed it or went) lets go of its wait.
    struct admit_waits {
      std::mutex mu;
      std::map<std::uint64_t, std::uint64_t> ids; // ticket -> the ServerLink wait's id
    };
    const auto waits = std::make_shared<admit_waits>();
    // A call room's streams are not the program's (ARIADNE_CALLS.md §2.3, CR1). The tokens and the
    // room decide them (admit_stream, above), as the relay decides a call token before
    // @host.authenticate, which never sees one; a program's say would be a later @host.call_admit.
    // So @stream_admit is not asked about them, and @stream_closed doesn't hear them: their pids,
    // kinds and bytes are the call's.
    const auto call_room = [calls = callRooms](const std::string &room) {
      return calls && cvc::state_is_call_room_path("conf.rooms." + room);
    };
    streams->set_host_admit(
        [&scriptLink, table, waits, call_room](std::uint64_t ticket,
                                               const cvc::relay_stream_request &r) {
          const std::shared_ptr<cvc::relay_streams> t = table.lock();
          if (!t)
            return;
          cvc::relay_stream_verdict v;
          if (!scriptLink.admits_streams() || call_room(r.room)) {
            t->answer_admit(ticket, v);
            return;
          }
          if (scriptLink.finished() || scriptLink.closed()) {
            v.code = cvc::relay_stream_code::refused;
            v.reason = "the relay's Python program has stopped";
            t->answer_admit(ticket, v);
            return;
          }
          std::string meta, tag;
          if (r.meta)
            cvc::ariadne::conference::parse_stream_meta(*r.meta, meta, tag);
          const std::uint64_t id = scriptLink.await_answer(
              [table, waits, ticket](bool ok, const se::value_t &value, const std::string &error) {
                {
                  std::lock_guard<std::mutex> lk(waits->mu);
                  waits->ids.erase(ticket);
                }
                const std::shared_ptr<cvc::relay_streams> t = table.lock();
                if (!t)
                  return;
                // [admit, rate, reason] (_arihost.stream_verdict), or the program's end.
                cvc::relay_stream_verdict v;
                const se::list_ptr *l = std::get_if<se::list_ptr>(&value.v);
                if (!ok || !l || !*l || (*l)->size() != 3) {
                  v.code = cvc::relay_stream_code::refused;
                  v.reason = ok ? "the relay's program could not judge it" : error;
                } else {
                  const bool *admit = std::get_if<bool>(&(**l)[0].v);
                  const std::int64_t *rate = std::get_if<std::int64_t>(&(**l)[1].v);
                  const std::string *why = std::get_if<std::string>(&(**l)[2].v);
                  if (!admit || !*admit) {
                    v.code = cvc::relay_stream_code::refused;
                    v.reason = why && !why->empty() ? *why : "the relay's program refused it";
                  } else if (rate && *rate > 0) {
                    v.rate = static_cast<std::uint64_t>(*rate);
                  }
                }
                t->answer_admit(ticket, v);
              });
          {
            std::lock_guard<std::mutex> lk(waits->mu);
            waits->ids[ticket] = id;
          }
          scriptLink.post(cvc::ariadne::python::ServerLink::Event{
              "stream_admit", id,
              se::make_list({se::value_t(r.from_principal), se::value_t(r.from_pid),
                             se::value_t(r.to_pid), se::value_t(std::move(tag))})});
          // The program may have ended since the check above: its close() answered the waits it
          // found, and this one, made after, would wait for nothing. (answer() is once: a wait
          // close() took answers nothing here.)
          if (scriptLink.closed()) {
            scriptLink.answer(id, false, se::value_t(), "the relay's Python program has stopped");
            std::lock_guard<std::mutex> lk(waits->mu);
            waits->ids.erase(ticket);
          }
        },
        [&scriptLink, waits](std::uint64_t ticket) {
          std::uint64_t id = 0;
          {
            std::lock_guard<std::mutex> lk(waits->mu);
            const auto it = waits->ids.find(ticket);
            if (it == waits->ids.end())
              return;
            id = it->second;
            waits->ids.erase(it);
          }
          scriptLink.forget(id); // its answer, when it comes, is dropped
        });
    streams->set_on_closed([&scriptLink, call_room](const cvc::relay_stream_closed &c) {
      if (call_room(c.room) || !scriptLink.hears_stream_closes() || scriptLink.finished())
        return;
      scriptLink.post(cvc::ariadne::python::ServerLink::Event{
          "stream_closed", 0,
          se::make_list({se::value_t(cvc::ariadne::conference::stream_handle(c.stream_id)),
                         se::value_t(c.from_pid), se::value_t(c.to_pid),
                         se::value_t(std::to_string(c.bytes)),
                         se::value_t(std::string(cvc::relay_stream_code_name(c.code)))})});
    });
  }
#endif

  // Room-tree (state) plane: serve + RELAY (forward frames between clients). The shard ingests the
  // room tree into app.root() so the media relay below can watch it.
  cvc::state_transport_grpc state_tp;
  state_tp.set_on_connection_closed(on_departed);
  // The S7 switches (each one's library default when off), set before the first client connects.
  // The gate withholds a forwarded frame the shard below would not take; every client enforces the
  // same "conf" interest, so none of them would have applied it. Without backfill a joiner takes
  // the relay's own writes from the admit snapshot, which holds every one of them, so the journal
  // can be trimmed as it is published (relay_room_step). The admission hold keeps that snapshot
  // until the area of interest has the joiner's filter, so it is filtered like the live stream.
  state_tp.set_relay_requires_interest(relayGate);
  state_tp.set_backfill_on_connect(!trimJournal);
  state_tp.set_media_stall_drop(std::chrono::milliseconds(stallMs));
  state_tp.set_media_delay_drop(std::chrono::milliseconds(mediaDelayMs));
  state_tp.set_admission_hold(std::chrono::milliseconds(holdMs));
  state_tp.set_inbound_gate(bindGate);
  state_tp.set_auth_config({roomToken, std::string()});
#ifdef CVC_ARIADNE_PYTHON
  if (relayAuthenticator)
    state_tp.set_authenticator(relayAuthenticator);
  if (relayReadScope)
    state_tp.set_read_scope(relayReadScope);
#endif
  state_tp.set_device_pins(devicePins);
  state_tp.set_call_gate(callRooms);
  state_tp.set_media_shaper(shape);
  state_tp.set_stream_relay(streams);
  if (tlsIdentity)
    state_tp.set_tls_config(
        {std::string(), std::string(), std::string(), false, false, tlsIdentity});
  state_tp.start(stateListen, nodeId, "conf");
  state_tp.set_relay(true);
  cvc::state_cluster_shard shard(app, "conf", nodeId);
  // The relay forwards ONLY the shared room tree (conf.rooms.*). A client also writes per-document
  // UI state (ui.docs.*, e.g. conf.self — its display name) on the same shard; without this filter
  // the relay would ingest and fan that to every other client, so they would all show the same name
  // (clients "collide on the name"). Dropping non-"conf" paths at ingest keeps each client's UI
  // local and keeps the late-joiner snapshot to just the room tree.
  shard.add_interest("conf");
  shard.set_enforce_interest(true);
  // And it SENDS only the room tree, plus the namespaces a server document publishes: the relay's
  // tree also holds that document's own state (ui.docs.arisrv), which no client is sent. Clients
  // took nothing else before either, since each one's interest takes only conf.
  if (serverDoc)
    serverDoc->scope(shard);
  else
    shard.add_publish_prefix("conf");
  shard.attach();
  shard.install_as_default();
  state_tp.register_shard(&shard);

#if CVC_ENABLE_WS
  // WebSocket control plane + the WS<->gRPC bridge, so BROWSER (wasm) clients join the SAME room as
  // native gRPC clients: each backend relays within itself, and the bridge carries a frame received
  // on one onto the other's connections (same shard, so both back-fill new peers). Live roster /
  // stream-descriptor mutations cross both ways now; request_snapshot over WS for a late joiner's
  // full bootstrap is Phase 2 (a browser joining a populated room sees peers that join AFTER it).
  cvc::state_transport_ws ws_tp;
  ws_tp.set_on_connection_closed(on_departed);  // a closed browser tab leaves like a native client
  ws_tp.set_relay_requires_interest(relayGate); // as on the gRPC side, both legs of the bridge
  ws_tp.set_backfill_on_connect(!trimJournal);
  ws_tp.set_admission_hold(std::chrono::milliseconds(holdMs));
  ws_tp.set_max_quiet(std::chrono::seconds(idleQuietMaxS)); // a hidden page's ask, up to this
  ws_tp.set_inbound_gate(bindGate);
  ws_tp.set_auth_config({roomToken, std::string()});
#ifdef CVC_ARIADNE_PYTHON
  if (relayAuthenticator)
    ws_tp.set_authenticator(relayAuthenticator);
  if (relayReadScope)
    ws_tp.set_read_scope(relayReadScope);
#endif
  ws_tp.set_device_pins(devicePins);
  ws_tp.set_call_gate(callRooms);
  ws_tp.set_media_shaper(shape);
  ws_tp.set_stream_relay(streams);
  ws_tp.start(wsListen, nodeId, "conf");
  ws_tp.set_relay(true);
  ws_tp.register_shard(&shard);
  state_tp.set_bridge(&ws_tp);
  ws_tp.set_bridge(&state_tp);
#endif

  // Media plane: a stream_relay. Constructed BEFORE media_tp.start() (it installs the frame
  // router).
  cvc::stream_transport_grpc media_tp;
  cvc::ariadne::stream::stream_relay relay(app, media_tp);
  if (tlsIdentity)
    media_tp.set_tls_config({std::string(), std::string(), std::string(), false, tlsIdentity});
  media_tp.start(mediaListen);

  // Media hub: a protocol-agnostic router fans each received media_frame between every transport
  // endpoint, so a browser (WS) and a native client (gRPC) in one room see/hear each other through
  // ONE canonical path — a new protocol is just another endpoint. (The WS<->gRPC control bridge
  // above carries the ROOM TREE between transports; media crosses HERE instead — media is never on
  // the control bridge.) Declared AFTER the transports so it destructs FIRST, clearing their media
  // sinks while they are still alive; the explicit stop()s below join readers before that.
  cvc::media_router mrouter;
  mrouter.add_endpoint(&state_tp); // native gRPC clients (state plane carries MediaFrame too)
#if CVC_ENABLE_WS
  mrouter.add_endpoint(&ws_tp); // browser (wasm) WebSocket clients
#endif

  // The room's area of interest: every room step it places the participants from the server holon
  // below and, per receiver, filters the room tree each transport sends (other participants'
  // intents, the poses of peers out of reach), pushes those poses at a reduced cadence instead,
  // and gates the media fan-out (thumbnails for a middle peer's camera, nothing from an outer
  // one). Declared after the transports and the router, so it is gone before they are; it is also
  // reset explicitly at shutdown, while they still run.
  cvc::ariadne::conference::aoi_params aoiParams;
  std::unique_ptr<cvc::ariadne::conference::room_aoi_relay> aoi_relay;
  if (aoiMode != "off") {
    aoiParams = aoiMode == "hall" ? cvc::ariadne::conference::hall_aoi_params()
                                  : cvc::ariadne::conference::conference_aoi_params();
    aoiParams.video_full_max = aoiVideoMax;
    aoi_relay =
        std::make_unique<cvc::ariadne::conference::room_aoi_relay>(app, shard, room, aoiParams);
    aoi_relay->add_transport(&state_tp);
    aoi_relay->add_media_endpoint(&state_tp);
#if CVC_ENABLE_WS
    aoi_relay->add_transport(&ws_tp);
    aoi_relay->add_media_endpoint(&ws_tp);
#endif
  }

  // Room chat and direct messages (room_chat.h): the relay keeps the history and pushes each client
  // what it may read. A DM is pushed only to the connections holding its two pids, which takes
  // bound writes: without them any connection could claim a pid and read its DMs, so they are off.
  cvc::ariadne::conference::chat_limits chatLimits;
  chatLimits.dms = bindGate != nullptr;
  auto chat =
      std::make_unique<cvc::ariadne::conference::room_chat_relay>(app, shard, room, chatLimits);
  chat->add_transport(&state_tp);
#if CVC_ENABLE_WS
  chat->add_transport(&ws_tp);
#endif
#ifdef CVC_ARIADNE_PYTHON
  // Bridged users (room_intrinsics.h, ARIADNE_CHAT.md): the program's presence and posts for the
  // users of another chat system, applied each room step ahead of the chat's, and what the room's
  // participants post handed to the program, as it listens (host.on_room_chat, on_room_dm).
  bool chatHearsRoom = false, chatHearsDms = false;
  const auto bridge_step = [&] {
    namespace rc = cvc::ariadne::conference;
    using Op = cvc::ariadne::python::ServerLink::BridgeOp;
    const bool room_on = scriptLink.hears_room(), dms_on = scriptLink.hears_dms();
    if (room_on != chatHearsRoom || dms_on != chatHearsDms) {
      chatHearsRoom = room_on;
      chatHearsDms = dms_on;
      rc::room_chat_relay::listener hear;
      if (room_on || dms_on)
        hear = [&](const rc::chat_event &e) {
          scriptLink.post(cvc::ariadne::python::ServerLink::Event{
              "room_chat", 0, cvc::state_exec::value_t(rc::encode_chat_event(room, e))});
        };
      chat->set_listener(std::move(hear), room_on, dms_on);
    }
    // At most 128 a step (a presence is ~65 us, so ~8 ms): a hub's login burst of thousands
    // drains over a second's steps instead of stalling one.
    for (const Op &op : scriptLink.take_bridge_ops(128)) {
      std::string why;
      bool ok = true;
      if (op.kind == Op::Kind::presence) {
        ok = rc::room_bridge_presence(app, room, op.via, op.uid, op.name, op.detail, why);
      } else if (op.kind == Op::Kind::absent) {
        if (rc::room_bridge_absent(app, room, op.via, op.uid))
          chat->participant_left(rc::bridged_pid(op.via, op.uid));
      } else {
        ok = chat->post_bridged(op.via, op.uid, op.name, op.text, op.to, why);
      }
      if (!ok) {
        std::printf("[arisrvx] bridge: %s of %s user '%s' refused: %s\n",
                    op.kind == Op::Kind::presence ? "presence" : "a post", op.via.c_str(),
                    op.uid.c_str(), why.c_str());
        std::fflush(stdout);
      }
    }
  };
#endif
  // room-call (room_calls.h): the calls clients make, taken each room step. The replies go only to
  // the connection holding the caller's pid, so like DMs they take bound writes.
  auto calls = std::make_unique<cvc::ariadne::conference::room_call_relay>(shard, room);
  calls->add_transport(&state_tp);
#ifdef CVC_ARIADNE_PYTHON
  // host.disconnect(principal): every plane's connections of it.
  const auto disconnect_principal = [&](const std::string &principal) {
    std::size_t n = state_tp.disconnect_principal(principal);
#if CVC_ENABLE_WS
    n += ws_tp.disconnect_principal(principal);
#endif
    std::printf("[arisrvx] disconnected principal '%s' (%zu connection(s))\n", principal.c_str(),
                n);
    std::fflush(stdout);
  };
  // host.refresh_scope(principal), or a principal's new scope at a later authentication: every
  // plane's connections of it get what they can newly read and a delete of what they no longer can.
  const auto refresh_scope = [&](const std::string &principal) {
    std::size_t n = state_tp.refresh_read_scope(principal);
#if CVC_ENABLE_WS
    n += ws_tp.refresh_read_scope(principal);
#endif
    std::printf("[arisrvx] re-scoped principal '%s' (%zu connection(s))\n", principal.c_str(), n);
    std::fflush(stdout);
  };
#endif
#if CVC_ENABLE_WS
  calls->add_transport(&ws_tp);
#endif
  calls->set_result_max(static_cast<std::size_t>(callResultMax));
  // A pair's expiry, for the log ("unknown" in a build that does not check a pair).
  const auto not_after = [](const std::shared_ptr<const cvc::state_tls_identity::pair> &p) {
    return p && !p->not_after.empty() ? p->not_after : std::string("unknown");
  };
  if (tlsIdentity) {
    std::printf("[arisrv] gRPC planes over TLS (--tls-cert %s, notAfter %s): native clients dial "
                "grpcs://\n",
                tlsCert.c_str(), not_after(tlsIdentity->current()).c_str());
#ifndef _WIN32
    // gRPC 1.68 can race a handshake with a reload across a port's sockets (grpc_server_tls.cpp).
    for (const auto &[flag, addr] :
         {std::pair<const char *, const std::string &>{"--state-listen", stateListen},
          {"--media-listen", mediaListen}})
      if (const std::size_t n = listen_addresses(addr); n > 1)
        std::printf("[arisrv] tls: warning: %s %s binds %zu addresses, each its own socket: a "
                    "--tls-cert reload can race a handshake across them (gRPC 1.68). Name one "
                    "address, or a wildcard\n",
                    flag, addr.c_str(), n);
#endif
  }

  install_crash_trace();
  route_signals();
  std::printf("[arisrv] relay up | room='%s' node='%s' | state=%s | media=%s | %s\n", room.c_str(),
              nodeId.c_str(), state_tp.listen_address().c_str(), media_tp.listen_address().c_str(),
              cvc::ariadne::proc_relay_field(cvc::ariadne::proc_host_status(app)).c_str());
#if CVC_ENABLE_WS
  std::printf("[arisrv] websocket (browser) clients: ws=%s (bridged to the gRPC room)\n",
              ws_tp.listen_address().c_str());
#endif
  std::printf("[arisrv] S7 %s | aoi %s (full-rate cameras: %d, 0 = all) | relay gate %s | journal "
              "%s | grpc media stall drop %ld ms, delay drop %ld ms | scene %s | bound writes %s | "
              "room token %s\n",
              s7 ? "on" : "off (the pre-S7 relay)", aoiMode.c_str(), aoiVideoMax,
              relayGate ? "on" : "off", trimJournal ? "trim (no backfill)" : "keep (backfill)",
              stallMs, mediaDelayMs, scene.c_str(),
              bindGate ? "on" : "off (any client's writes are taken)",
              roomToken.empty() ? "off (an open room)"
              : guestAsked      ? "on (a guest password)"
                                : "on");
  std::printf("[arisrv] rcon: %s\n", rconPassword.empty() ? "off"
                                     : rconPlaintext      ? "on, from any connection"
                                                          : "on, over TLS or from the loopback");
  std::printf("[arisrv] chat: room%s | history in memory: %zu room messages, %zu per "
              "conversation\n",
              chatLimits.dms ? " and direct messages" : " only (direct messages need bound writes)",
              chatLimits.room_keep, chatLimits.dm_keep);
  if (streams)
    std::printf("[arisrv] streams: on | %ld open each way | window %ld | queue %ld | %ld opens a "
                "minute | chunk %ld\n",
                streamMax, streamWindowMax, streamQueueMax, streamOpens, streamChunkMax);
  else
    std::printf("[arisrv] streams: off%s\n",
                bindGate ? " (--stream-max 0)" : " (streams need bound writes)");
  if (callRooms)
    std::printf("[arisrv] calls: on | %zu key(s) from %s | issuer %s | audience %s | %ld members | "
                "%ld rooms | grace %ld s | %ld kb/s a member\n",
                callRooms->key_count(), callKeysFile.c_str(), callIssuer.c_str(),
                callAudience.c_str(), callMaxMembers, callRoomsMax, callGraceS, callKbps);
  else
    std::printf("[arisrv] calls: off (--call-keys)\n");
  if (!cvc::device_keys_available())
    std::printf("[arisrv] device keys: unavailable (no OpenSSL in this build): no device tags\n");
  else if (devicePins->path().empty())
    std::printf("[arisrv] device keys: checked; pins in memory (this run only)\n");
  else
    std::printf("[arisrv] device keys: checked; %zu pin(s) in %s\n", devicePins->size(),
                devicePins->path().c_str());
  const auto kbps_text = [&] {
    return rungs.viewer_kbps_max > 0.0 ? std::to_string(viewerKbps) + " kb/s" : std::string("none");
  };
  std::printf("[arisrv] video per viewer: %s | best %s | floor %s | budget %s | transcode %s\n",
              rungs.adapt ? "adapted to each link" : "fixed", cvc::video_rung_name(rungs.max_rung),
              cvc::video_rung_name(rungs.floor_rung), kbps_text().c_str(),
              cvc::jpeg_transcode_available() ? "libjpeg-turbo"
                                              : "unavailable (smaller rungs send frames as is)");
  std::fflush(stdout);

  std::set<std::string> relayed;
  std::size_t last = 0;
  int ticks = 0;
  int mediaticks = 0;           // cadence for the media (router) heartbeat
  std::uint64_t lastRouted = 0; // last-logged media_router routed count
  int reapticks = 0; // cadence for reaping ghost (navigated-away) connections, gRPC's and WS's
  // The server-authoritative avatar holon for this room (H1): each room step it reads
  // every participant's proposed intent from the replicated tree and integrates it on
  // its own clock (a stamped intent at the tick the client applied it). The relay loop
  // paces ~5 Hz; the room steps kRoomSubsteps times per pass (60 Hz), so an intent waits
  // at most ~17 ms before the server integrates it. Each step the pose relay sends every
  // viewer that is due its snapshot of the poses it sees (room_pose_relay: 60, 30 or 20 Hz
  // by its round trip); the tree's copy of the poses is written every kTreePoseSteps steps
  // (1 Hz), for late joiners and the log -- and an avatar standing still is re-stamped there only
  // every kTreePoseHeartbeatS, since the stream's own heartbeat is what keeps clients' clocks.
  // The room holon's config at a rate: the room's, with the robots' MuJoCo Menagerie.
  const auto room_config_at = [&](double hz) {
    cvc::ariadne::holon_config cfg = cvc::ariadne::room_holon_config(hz);
    cfg.mujoco_menagerie = menagerieArg;
    return cfg;
  };
  // Behind a pointer: server.sim-hz builds it again at another rate (restart_rate, below).
  std::unique_ptr<cvc::ariadne::holon> server_holon = std::make_unique<cvc::ariadne::holon>(
      cvc::ariadne::holon_role::server, room_config_at(simHz));
  std::printf("[arisrv] avatar physics: %s\n",
              server_holon->physics() ? "Jolt rigid bodies" : "kinematic (no Jolt in this build)");
  constexpr int kRoomSubsteps = 12;
  constexpr auto kRoomStep = std::chrono::microseconds(16667); // x kRoomSubsteps = the 200 ms pass
  constexpr std::uint64_t kTreePoseSteps = 60;
  constexpr double kTreePoseHeartbeatS = 5.0;
  // The pose stream's cadences in the holon's ticks (again for a new rate: restart_rate).
  const auto pose_config_at = [&](double dt) {
    cvc::ariadne::conference::room_pose_relay::config pose_cfg;
    pose_cfg.heartbeat_ticks = static_cast<std::uint64_t>(std::llround(1.0 / dt));
    pose_cfg.push_interval_ticks =
        cvc::ariadne::conference::aoi_pose_push_interval_ticks(aoiParams, 1.0 / dt);
    pose_cfg.keyframe_ticks = 2 * pose_cfg.heartbeat_ticks;
    // A near entity at most 30 times a second, at any rate (4 ticks at 120 Hz, 2 at 60).
    pose_cfg.entity_interval_ticks =
        static_cast<std::uint64_t>(std::max(1LL, std::llround(1.0 / (30.0 * dt))));
    // The room's entities by distance, with the area of interest's radii (off: every one near).
    if (aoi_relay) {
      pose_cfg.entity_near_m = aoiParams.inner_enter_m;
      pose_cfg.entity_far_m = aoiParams.middle_enter_m;
      // Each viewer's area of interest for the entities (section 18.7): --entity-aoi-m, else the
      // document's server: entity_aoi_m:, else 250 m. Out past the radius plus a margin for the
      // area of interest's downgrade dwell, so one at the edge does not flicker.
      constexpr double kEntityAoiDefaultM = 250.0;
      const double r = entityAoiM >= 0.0 ? entityAoiM
                       : serverDoc && serverDoc->block().entity_aoi_m >= 0.0
                           ? serverDoc->block().entity_aoi_m
                           : kEntityAoiDefaultM;
      if (r > 0.0) {
        pose_cfg.entity_enter_m = r;
        pose_cfg.entity_exit_m = r + std::max(10.0, 0.1 * r);
        pose_cfg.entity_dwell_ticks = static_cast<std::uint64_t>(
            std::llround(std::max(0.0, aoiParams.downgrade_dwell_s) / dt));
        std::printf("[arisrv] entities: area of interest %.0f m (out past %.0f m)\n", r,
                    pose_cfg.entity_exit_m);
      } else {
        std::printf("[arisrv] entities: every one to every viewer (--entity-aoi-m 0)\n");
      }
    }
    return pose_cfg;
  };
  cvc::ariadne::conference::room_pose_relay pose_relay(
      pose_config_at(server_holon->clock().fixed_dt()));
  pose_relay.add_transport(&state_tp);
#if CVC_ENABLE_WS
  pose_relay.add_transport(&ws_tp);
#endif
  std::uint64_t room_steps = 0;
  const auto pump_room = [&] {
    // The holon steps the server document's world (attach_world): held while it does.
    const cvc::ariadne::world_worker::frame_lock held(docWorldHold);
    cvc::ariadne::server_pump(*server_holon, app, room, -1.0, room_steps % kTreePoseSteps == 0,
                              kTreePoseHeartbeatS);
  };
  // Fan the relay's OWN room-tree writes -- the room_leave retractions, room_relay_tick's
  // per-stream "ready" markers, the holon's poses -- out to EVERY client on BOTH transports.
  // The shard's publish cursor is shared by the two transports, so a plain state_tp.pump_all()
  // would drain it and the WebSocket side would send nothing (browser rosters would never drop a
  // closed tab). So relay_room_step drains the local journal ONCE and publishes each mutation to
  // every plane: publish() writes only to its own connections and never crosses the bridge, so
  // each client gets it exactly once with no echo. drain_local yields only our local writes, never
  // the clients' replicated mutations (those ride set_relay forwarding), so this cannot loop. (With
  // one plane that is state_tp.pump_all().) The AOI's pose pushes go out first, so on every
  // connection they precede the step's live writes; with --relay-journal trim the published
  // journal is erased after. With no AOI and no trim it is that drain and publish alone.
#if CVC_ENABLE_WS
  const std::vector<cvc::state_transport *> planes{&state_tp, &ws_tp};
#else
  const std::vector<cvc::state_transport *> planes{&state_tp};
#endif
  // The fast lanes, two per participant on the one UDP port: the pose lane (room_pose_relay's
  // snapshots, from an acked stream) and the media lane (an endpoint of the media hub like the
  // others: the area of interest's gate and the rung shaper apply to it too). Apart, so poses never
  // queue behind video in one SCTP congestion window.
  std::unique_ptr<cvc::fast_lane_server> lanes, mediaLanes;
  std::unique_ptr<cvc::ariadne::conference::room_lane_relay> laneRelay;
  if (!laneListen.empty()) {
    cvc::fast_lane_server_config poseCfg = laneCfg, mediaCfg = laneCfg;
    poseCfg.transport_name = "webrtc/pose";
    mediaCfg.transport_name = "webrtc/media";
    lanes = std::make_unique<cvc::fast_lane_server>(poseCfg);
    if (laneMediaArg == "on") {
      mediaLanes = std::make_unique<cvc::fast_lane_server>(mediaCfg);
      mediaLanes->set_media_shaper(lane_shape);
      mrouter.add_endpoint(mediaLanes.get());
      if (aoi_relay)
        aoi_relay->add_media_endpoint(mediaLanes.get());
      laneOf.store(mediaLanes.get());
    }
    laneRelay = std::make_unique<cvc::ariadne::conference::room_lane_relay>(
        shard, planes, room, *lanes, mediaLanes.get(), pose_relay);
    pose_relay.set_lane(laneRelay.get()); // a viewer with an open pose lane gets its stream there
    std::string adv;
    for (const std::string &a : laneCfg.advertise)
      adv += (adv.empty() ? "" : ",") + a;
    std::printf("[arisrv] fast lanes: udp %s:%u | advertised %s | poses %s | media %s\n",
                laneCfg.bind_address.c_str(), static_cast<unsigned>(laneCfg.port),
                adv.empty() ? "(host addresses)" : adv.c_str(),
                "on the pose lane (acked snapshots)",
                mediaLanes ? "on the lane" : "on the reliable connection (--lane-media off)");
    std::fflush(stdout);
  }
  // The server document's water's wakes (C6): the record each client mirrors the relay's wake
  // from (room_wakes.h), written when it changes.
  cvc::ariadne::conference::room_wake_relay wake_relay;
  const auto room_start = std::chrono::steady_clock::now();
  // The room's entities (WD3): the vehicles the server document's world runs. Their identities go
  // into the room tree when they change, before this step's drain publishes it, and their poses
  // ride the viewers' pose snapshots.
  cvc::ariadne::conference::room_entity_relay entity_relay;
  // And its people (OW3: world: avatars: start:), bodies in the server holon: who they are in the
  // room's people section, their poses beside the vehicles'.
  cvc::ariadne::conference::room_people_relay people_relay;
  const auto room_step = [&] {
    const double now_s =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - room_start).count();
    // The call rooms' joins and leaves into the tree, ahead of this step's drain, which sends them
    // to the room's members (and a newcomer's bootstrap, released in it, has them).
    if (callRooms)
      callRooms->step(app);
    // Chat first: its pushes go out now, and the room head it writes rides this step's drain, so
    // a client never sees the head before the message. In arisrvx the program's bridged users'
    // presence and posts go before it.
#ifdef CVC_ARIADNE_PYTHON
    if (scriptThread.joinable())
      bridge_step();
#endif
    chat->step(now_s);
    // The server document's world held while this step reads it (arisrvx's Python reaches it
    // between steps).
    cvc::ariadne::world_worker::frame_lock docHeld(docWorldHold);
    const cvc::ariadne::SceneWorld *docWorld =
        serverDoc ? serverDoc->runtime().scene_world() : nullptr;
    const std::vector<cvc::ariadne::pose_subject> &vehicles =
        entity_relay.step(app, room, docWorld ? docWorld->vehicles() : nullptr);
    const std::vector<cvc::ariadne::pose_subject> &people =
        people_relay.step(app, room, docWorld ? docWorld->people() : nullptr, *server_holon);
    std::vector<cvc::ariadne::pose_subject> both;
    if (!people.empty()) {
      both.reserve(vehicles.size() + people.size());
      both = vehicles;
      both.insert(both.end(), people.begin(), people.end());
    }
    const std::vector<cvc::ariadne::pose_subject> &entities = people.empty() ? vehicles : both;
    // What the document's world has on (its world, its generated worlds' params), for clients
    // that build the same document (ARIADNE_WORLDS.md section 18.5, OW5f).
    if (docWorld)
      cvc::ariadne::publish_world_on(app, room, *docWorld);
    wake_relay.step(app, room, docWorld, *server_holon);
    docHeld = {};
    cvc::ariadne::conference::relay_room_step(shard, planes, aoi_relay.get(), *server_holon, now_s,
                                              trimJournal);
    const std::shared_ptr<const cvc::ariadne::conference::aoi_snapshot> tiers =
        aoi_relay ? aoi_relay->snapshot() : nullptr;
    pose_relay.step(*server_holon, room_steps++, tiers.get(), &entities);
  };
  const char *room_debug_env = std::getenv("CVC_ARISRV_ROOM_DEBUG");
  const bool room_debug =
      room_debug_env && *room_debug_env && std::strcmp(room_debug_env, "0") != 0;
  int room_debug_ticks = 0;
  std::uint64_t lastRefused = 0; // client frames the bound-writes gate refused, at the last log
  std::uint64_t lastUnauthorized = 0;  // connections refused for the room token, at the last log
  std::uint64_t lastProofsRefused = 0; // device proofs refused (another key, a bad signature)
  // Link stats (~1 s): every connection on both planes reports its traffic and Ping/Pong round
  // trip (state_transport::link_reports). Every net_publish_period_s (room_net.h) the rate meter
  // turns the counters into rates over that window; the relay publishes its view of each
  // participant (net.relay.*) and its totals (server.net.*) into the room tree, and logs them:
  // every link each time with CVC_ARISRV_ROOM_DEBUG, a totals line each minute otherwise. Links
  // that are not participants (peer servers, delegation) are logged too.
  cvc::state_link_rate_meter link_meter;
  int net_ticks = 0;
  // The meters' window in 200 ms passes: a whole number of the ~1 s link-stat steps.
  const long netPublishSteps = std::lround(cvc::ariadne::conference::net_publish_period_s);
  const int netPublishTicks = 5 * static_cast<int>(std::max(1L, netPublishSteps));
  const auto net_start = std::chrono::steady_clock::now();
  // Who connected (docs/roadmap/ARISRV_IDENTITY.md, ID1): a record for each client id, updated from
  // both transports' links with the net step below, and by the server.* calls.
  using client_registry = cvc::ariadne::conference::client_registry;
  client_registry::options clientOpts;
  clientOpts.room = room;
  clientOpts.max_clients = static_cast<std::size_t>(clientsMax);
  clientOpts.max_connections = static_cast<std::size_t>(clientLogMax);
  if (identitySaltFlag) {
    std::string why;
    if (!client_registry::salt_file(identitySaltFile, clientOpts.salt, why)) {
      std::fprintf(stderr, "arisrv: --identity-salt-file: %s\n", why.c_str());
      return 2;
    }
  }
  client_registry clients(clientOpts);
  // The clients a previous run saved, then the file rewritten at once: a file arisrv cannot write
  // stops it here, not at the first client.
  std::uint64_t clientsSaved = 0;
  double clientsSavedAt = 0.0;
  bool clientsSaveFailed = false;
  if (clientsFileFlag) {
    std::error_code ec;
    if (std::filesystem::exists(std::filesystem::path(clientsFile), ec)) {
      std::ifstream in(std::filesystem::path(clientsFile), std::ios::binary);
      std::stringstream text;
      text << in.rdbuf();
      const std::size_t n = clients.restore(text.str());
      std::printf("[arisrv] clients: %zu restored from %s\n", n, clientsFile.c_str());
    }
    if (!client_registry::write_file(clientsFile, clients.saved())) {
      std::fprintf(stderr, "arisrv: --clients-file: cannot write '%s'\n", clientsFile.c_str());
      return 2;
    }
    clientsSaved = clients.saved_changes();
  }
  // Save the clients when they changed, at most every kClientsSaveS, and with FORCE (at exit).
  constexpr double kClientsSaveS = 5.0;
  const auto save_clients = [&](double now_s, bool force) {
    if (!clientsFileFlag || clients.saved_changes() == clientsSaved ||
        (!force && now_s - clientsSavedAt < kClientsSaveS))
      return;
    const std::uint64_t at = clients.saved_changes();
    if (client_registry::write_file(clientsFile, clients.saved())) {
      clientsSaved = at;
      clientsSaveFailed = false;
    } else if (!clientsSaveFailed) {
      std::fprintf(stderr, "[arisrv] clients: cannot write %s; will retry\n", clientsFile.c_str());
      clientsSaveFailed = true;
    }
    clientsSavedAt = now_s;
  };
  const auto client_links = [&] {
    std::vector<cvc::state_link_report> links = state_tp.link_reports();
#if CVC_ENABLE_WS
    for (cvc::state_link_report &r : ws_tp.link_reports())
      links.push_back(std::move(r));
#endif
    return links;
  };
  const auto clients_now = [&] {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - net_start).count();
  };
  const auto clients_wall = [] {
    return client_registry::utc_iso(std::chrono::system_clock::now());
  };
  const auto present_pids = [&] {
    std::set<std::string> present;
    for (const auto &p : cvc::ariadne::conference::room_roster(app, room))
      present.insert(p.pid);
    return present;
  };
  // Close one of a client's connections (server.kick, a banned client's), on its own transport.
  // A program's connection (an NMDC client the relay's Python program serves; ARISRV_IDENTITY.md
  // 2.8) goes to the program's closer as a "client_close" event, [key, reason, "kick" | "ban"], so
  // it can send its reason line first; false when the program has no closer.
  const auto kick_link = [&](const client_registry::link_ref &l, const std::string &reason = {},
                             const char *how = "kick") {
    if (l.key.empty() && l.transport == "grpc")
      return state_tp.disconnect_connection(l.connection);
#if CVC_ENABLE_WS
    if (l.key.empty() && l.transport == "ws")
      return ws_tp.disconnect_connection(l.connection);
#endif
#ifdef CVC_ARIADNE_PYTHON
    if (!l.key.empty() && scriptThread.joinable() && scriptLink.closes()) {
      namespace se = cvc::state_exec;
      scriptLink.post(cvc::ariadne::python::ServerLink::Event{
          "client_close", 0,
          se::make_list({se::value_t(l.key), se::value_t(reason), se::value_t(std::string(how))})});
      return true;
    }
#else
    (void)reason;
    (void)how;
#endif
    return false;
  };
  cvc::ariadne::conference::rcon_guard rconGuard; // wrong rcon passwords, by address and client
  // Each client's limits (ARISRV_IDENTITY.md ID4): what an admin set with server.limits, kept in
  // the client's record, over the document's caps for that client's programs and guests. A flag
  // set false refuses the client that kind (forbidden); true enables nothing the document doesn't.
  // A cap left 0 keeps the document's; one set replaces it, lower or higher (decision D2: up to
  // the action lane's, which the document holds it to). Asked at each start, on this thread
  // (call_step), so a change applies from the client's next program or guest.
  if (serverDoc) {
    using ServerDocument = cvc::ariadne::ServerDocument;
    serverDoc->set_client_limits([&clients](const std::string &pid, ServerDocument::ClientKind kind,
                                            const cvc::ariadne::ClientLimits &document) {
      cvc::ariadne::ClientLimits caps = document;
      const std::optional<client_registry::client_limits> own = clients.limits(pid);
      if (!own)
        return caps;
      const std::optional<bool> &allowed =
          kind == ServerDocument::ClientKind::program ? own->programs : own->guests;
      if (allowed && !*allowed)
        caps.on = false;
      if (own->steps != 0)
        caps.max_steps = own->steps;
      if (own->time > 0.0)
        caps.max_time = own->time;
      if (own->memory_mb != 0) {
        constexpr std::uint64_t kMaxMb = std::numeric_limits<std::uint64_t>::max() >> 20;
        caps.max_memory = own->memory_mb > kMaxMb ? std::numeric_limits<std::uint64_t>::max()
                                                  : own->memory_mb << 20;
      }
      return caps;
    });
  }
  // The shared 3D scene (H1 slice 5, roadmap §5g), from the world chosen above (WD1): the relay is
  // its sole writer, and every client builds the room from it, its rig and shadows included (the
  // look is the world's, Q1). One revision for the whole scene. The writes are local shard
  // mutations, so the first pass of the loop below fans them to the clients, and late joiners get
  // them in the snapshot.
  rconf::write_room_world(app, room, world);
  rconf::write_room_world_source(app, room, worldSource);
  {
    const std::size_t lights = world.env.lights.size();
    std::printf(
        "[arisrv] world: %s for room '%s': %zu objects, %zu light%s, shadows %s (rev %llu)\n",
        worldFrom.c_str(), room.c_str(), world.objects.size(), lights, lights == 1 ? "" : "s",
        world.env.shadows ? "on" : "off",
        static_cast<unsigned long long>(rconf::scene_revision(app, room)));
    for (const std::string &w : worldWarnings)
      std::printf("[arisrv] world: %s\n", w.c_str());
    std::fflush(stdout);
  }
  // What an avatar may wear (room_avatar.h): the relay supplies the catalog, each participant
  // picks from it, and every client draws the pick the same way, for itself as for everyone else.
  if (cvc::ariadne::conference::seed_avatar_catalog(app, room)) {
    const auto cat = cvc::ariadne::conference::read_avatar_catalog(app, room);
    std::printf("[arisrv] seeded the avatar catalog for room '%s' (%zu colours, %zu accessories)\n",
                room.c_str(), cat.colors.size(), cat.accessories.size());
    std::fflush(stdout);
  }
  // And the rules every avatar moves under (WD2, §5k): the world's physics, archetypes, policy
  // and controllers, four sections in force from the start (activation tick 0) and stamped with
  // this run's epoch, so a client that outlived an earlier relay takes them afresh. Every holon,
  // the relay's own and each client's, reads them from the tree (holon_sync).
  {
    rconf::write_room_rules(app, room, rules);
    // Where avatars start and come back (ARISRV_SCENES SC1): the document's world: spawns:, which
    // the relay alone uses (the room carries no spawns).
    server_holon->set_avatar_spawns(rules.spawns);
    rconf::write_room_clock(app, room, simHz);
    const double quantum = server_holon->clock().fixed_dt();
    std::printf("[arisrv] clock: %.0f Hz (%s): every holon in the room steps %.4f s, and a "
                "world's vehicles navigate every %d steps (%.4f s)\n",
                simHz, simHzFrom.c_str(), quantum, cvc::sim_tick_quanta(quantum),
                cvc::sim_tick(quantum));
    const cvc::ariadne::avatar_archetype &a = rules.avatar();
    const cvc::ariadne::avatar_energy_policy &e = rules.policy.energy;
    const cvc::physics::vec3 &g = rules.physics.gravity;
    std::printf("[arisrv] rules: %s: avatars are %s (%.0f kg, %.2f x %.2f x %.2f m) on %s, at most "
                "%.1f m/s, gravity %.2f m/s^2; energy %s\n",
                rulesFrom.c_str(), a.id.c_str(), a.body.mass, a.body.width, a.body.width,
                a.body.height, rules.controller().id.c_str(), rules.policy.max_speed,
                std::sqrt(g.x * g.x + g.y * g.y + g.z * g.z),
                !e.enabled ? "off (only the push limit)"
                : e.empty == cvc::ariadne::avatar_energy_policy::when_empty::stop
                    ? "on; an empty reserve stops"
                    : "on; an empty reserve rests");
    // The others a participant may pick (the Avatar window's Body picker): another person (a G1
    // beside the room's person, ARIADNE_WORLDS.md section 18.12) or a vehicle (section 18.6).
    for (const cvc::ariadne::avatar_archetype &o : rules.archetypes) {
      if (o.id == a.id)
        continue;
      if (!o.vehicle.empty())
        std::printf("[arisrv] rules: or picked: %s, vehicle %s\n", o.id.c_str(), o.vehicle.c_str());
      else
        std::printf("[arisrv] rules: or picked: %s (%.0f kg, %.2f x %.2f x %.2f m) on %s\n",
                    o.id.c_str(), o.body.mass, o.body.width, o.body.width, o.body.height,
                    rules.controller_of(o).id.c_str());
    }
    std::fflush(stdout);
  }
  // The AOI's parameters, once, under conf.rooms.<room>.aoi: clients derive their audio gain from
  // them. With --aoi off (and --s7 off) they are written disabled, so every peer plays at full
  // gain -- also on a client that lived through an earlier relay's AOI and kept its leaves.
  {
    cvc::ariadne::conference::aoi_params published = aoiParams;
    published.enabled = aoi_relay != nullptr;
    cvc::ariadne::conference::write_aoi_params(app, room, published);
  }
  // --set (WD0): after the world and the room's policies, so it overrides them, and before the
  // server document, so its ariadne.limits.* bound the document from init: on. Before WD0 it came
  // first, so a --set of scene.rev stopped the world from being seeded and an object's leaves
  // were overwritten by the seed. The first pass of the loop below fans it out with the rest.
  cvc::ariadne::apply_state_sets(app, "", stateSets);
  // The server document, now that the room is up: its init: runs here, after the world, the
  // room's policies and --set (so it can extend or override them), and its other programs on the
  // room steps below. A load that fails stops the relay before it serves a step.
  bool docFailed = false;
  if (serverDoc) {
    // Each warning one line: one can carry text a client sent (an uncaught proc-run refusal's
    // program name), which must not start a line of its own, such as a forged "[arisrv] proc:".
    serverDoc->runtime().set_warning_listener([](const std::string &w) {
      std::printf("[arisrv] server document: %s\n", cvc::ariadne::log_line_text(w).c_str());
      std::fflush(stdout);
    });
    // Its world on the room's clock (ARIADNE_WORLDS.md section 18.9): the load builds it at simHz
    // (SceneWorld::use_vehicle_clock), whatever its scene: clock: says, so the holon can run it.
    serverDoc->runtime().add_load_hook(
        [&simHz](cvc::ariadne::LoadResult &lr, const std::string &) { lr.scene.clock.hz = simHz; });
    try {
      for (const std::string &w : serverDoc->load(docPath))
        std::printf("[arisrv] server document: %s\n", cvc::ariadne::log_line_text(w).c_str());
      std::string published;
      for (const std::string &ns : serverDoc->block().publish)
        published += (published.empty() ? "" : ", ") + ns;
      std::printf("[arisrv] server document: %s | binds under %s, the room read-only at `room` | "
                  "publishes %s\n",
                  docPath.c_str(), serverDoc->prefix().c_str(),
                  published.empty() ? "nothing" : (published + " (to every client)").c_str());
      // Its world, run here: the vehicles it starts with go to every client as the room's
      // entities (room_entities.h). Held: arisrvx's program may reach it already.
      const cvc::ariadne::world_worker::frame_lock held(docWorldHold);
      if (const cvc::ariadne::SceneWorld *w = serverDoc->runtime().scene_world())
        if (const cvc::ariadne::WorldVehicles *v = w->vehicles())
          std::printf("[arisrv] server document's world: %zu vehicles of %zu archetypes running, "
                      "sent to every client as the room's entities\n",
                      v->size(), v->archetypes().size());
      if (const cvc::ariadne::SceneWorld *w = serverDoc->runtime().scene_world())
        if (const cvc::ariadne::WorldPeople *p = w->people())
          std::printf("[arisrv] server document's world: %zu people of its own walking (their "
                      "driver nav@1), sent to every client as the room's people\n",
                      p->size());
      // One world (ARIADNE_WORLDS.md section 18.2): the holon runs the document's world on its
      // clock, and the avatars are bodies in it beside the vehicles, so they meet.
      if (cvc::ariadne::SceneWorld *w = serverDoc->runtime().scene_world()) {
        std::string why;
        if (server_holon->attach_world(w, &why)) {
          serverDoc->runtime().set_world_external(true);
          std::printf("[arisrv] one world: the avatars are in the server document's physics "
                      "world beside its bodies and vehicles, on the holon's clock (%.0f Hz)\n",
                      1.0 / server_holon->clock().fixed_dt());
        } else {
          std::printf("[arisrv] server document's world: not the holon's (%s), so the avatars and "
                      "its bodies do not meet\n",
                      why.c_str());
        }
      }
    } catch (const std::exception &e) {
      std::fprintf(stderr, "arisrv: --doc: %s\n", e.what());
      docFailed = true;
      signals.request_stop();
    }
    std::fflush(stdout);
  }
  // The server document's programs, each room step and ahead of the holon, so what they write
  // rides that step's fan-out. They read the holon's world clock (sim.tick, sim.time). (quit
  // [code]) stops the loop. In arisrvx the Python program's queued writes go first, within the
  // step's budget, so the document reads them in the same step.
#ifdef CVC_ARIADNE_PYTHON
  std::size_t scriptWrites = 0;
  bool scriptStopping = false;
  std::chrono::steady_clock::time_point scriptDeadline;
#endif
  // The relay's own functions (docs/roadmap/ARISRV_IDENTITY.md): the reserved server.* names,
  // answered here before a call can reach Python, in stock arisrv as in arisrvx.
  //   server.whoami                 the caller's record: {client_id, username, verified, device,
  //                                 admin}
  //   server.set {username, unique} rename the caller; `unique` takes "ana-2" when another client
  //                                 has "ana", where it would be refused. Answers as whoami.
  //   server.rcon P                 make the caller's connection an admin (ID3); server.rcon-logout
  //                                 takes that back. An admin's: server.clients, server.client ID,
  //                                 server.kick ID, server.ban ID, server.unban ID,
  //                                 server.rename ID NAME, server.limits ID {key value ...}. ID is
  //                                 a client id, or the pid of one of its connections.
  //   server.sim-hz HZ              an admin's: the world's rate changed while the relay runs
  //                                 (ARIADNE_WORLDS.md section 18.9): at the next pass the world
  //                                 restarts at HZ (its bodies and vehicles where the document puts
  //                                 them), the holon is built again at it carrying every avatar on
  //                                 where it stands, and every client builds its holon again from
  //                                 the room's clock. Ticks carry on counting. Answers {hz, from,
  //                                 restarted} (restarted false at the rate it runs at).
  double pendingHz = 0.0; // server.sim-hz's, for the next pass (restart_rate)
  const auto server_call = [&](const cvc::ariadne::conference::room_call_request &r) {
    namespace se = cvc::state_exec;
    // The links as they are now, not as the last pass saw them: a call that came before a pass
    // saw its Hello has a record, and a pid taken over since is its new holder's, so nothing the
    // old holder's connection was (its rcon) carries over to it.
    clients.update(client_links(), clients_now(), clients_wall());
    for (const client_registry::link_ref &l : clients.take_banned_links())
      kick_link(l, "banned", "ban");
    // The call's positional argument I as a string ("" when it is not one).
    const auto arg_str = [&r](std::size_t i) -> std::string {
      const se::list_ptr *l = std::get_if<se::list_ptr>(&r.args.v);
      if (!l || !*l || (*l)->size() <= i)
        return std::string();
      const std::string *s = std::get_if<std::string>(&(**l)[i].v);
      return s ? *s : std::string();
    };
    // A client id, or the pid of one of its connections, as the client id.
    const auto client_of = [&](const std::string &id_or_pid) {
      return clients.find(id_or_pid) ? id_or_pid : clients.identity_key(id_or_pid);
    };
    if (r.fn == "server.whoami") {
      se::value_t who = clients.whoami(r.pid);
      if (std::holds_alternative<std::monostate>(who.v))
        calls->fail(r, "unavailable", "this connection has no client record yet");
      else
        calls->result(r.pid, r.id, who);
      return;
    }
    if (r.fn == "server.set") {
      // One dict of settings: the call's keyword arguments, or its one positional argument.
      const se::dict_ptr *d = std::get_if<se::dict_ptr>(&r.kwargs.v);
      if (!d || !*d || (*d)->empty()) {
        const se::list_ptr *l = std::get_if<se::list_ptr>(&r.args.v);
        d = l && *l && (*l)->size() == 1 ? std::get_if<se::dict_ptr>(&(**l)[0].v) : nullptr;
      }
      if (!d || !*d || (*d)->empty()) {
        calls->fail(r, "invalid", "server.set takes a dict of settings (username)");
        return;
      }
      std::string username;
      bool named = false, unique = false;
      for (const auto &[k, v] : **d) {
        if (k == "username") {
          const std::string *s = std::get_if<std::string>(&v.v);
          if (!s) {
            calls->fail(r, "invalid", "server.set: username is a string");
            return;
          }
          username = *s;
          named = true;
        } else if (k == "unique") {
          // The DSL's false is nil.
          const bool *b = std::get_if<bool>(&v.v);
          if (!b && !std::holds_alternative<std::monostate>(v.v)) {
            calls->fail(r, "invalid", "server.set: unique is true or false");
            return;
          }
          unique = b && *b;
        } else {
          calls->fail(r, "invalid", "server.set: " + k + " is not a setting (username)");
          return;
        }
      }
      if (!named) {
        calls->fail(r, "invalid", "server.set: nothing to set (username)");
        return;
      }
      client_registry::refusal why;
      if (!clients.set_username(r.pid, username, clients_now(), why, unique)) {
        calls->fail(r, why.code, why.message);
        return;
      }
      // At once, present or not: the call can come before the presence.joined room-join wrote
      // with it, and what the client sends next (a chat post) must carry the new name.
      clients.write_name(app, r.pid);
      calls->result(r.pid, r.id, clients.whoami(r.pid));
      return;
    }
    if (r.fn == "server.rcon") {
      // (room-call "server.rcon" P), or (dict "password" P).
      std::string pw = arg_str(0);
      if (pw.empty())
        if (const se::value_t *f = se::field(r.kwargs, "password"))
          if (const std::string *s = std::get_if<std::string>(&f->v))
            pw = *s;
      if (rconPassword.empty()) {
        calls->fail(r, "forbidden", "rcon is off on this relay (--rcon-password-file)");
        return;
      }
      client_registry::holder h;
      if (!clients.holder_of(r.pid, h)) {
        calls->fail(r, "unavailable", "this connection has no client record yet");
        return;
      }
      const bool loopback = h.public_address.rfind("127.", 0) == 0 || h.public_address == "::1" ||
                            h.public_address.rfind("::ffff:127.", 0) == 0;
      if (!h.secure && !loopback && !rconPlaintext) {
        calls->fail(r, "forbidden",
                    "rcon over a connection without TLS from " + h.public_address +
                        " is refused (serve with --tls-cert, or allow it with --rcon-plaintext)");
        return;
      }
      const std::string id = clients.identity_key(r.pid);
      const double now = clients_now();
      if (const double w = rconGuard.wait(h.public_address, id, now); w > 0.0) {
        calls->fail(r, "rate_limited",
                    "too many wrong rcon passwords; try again in " +
                        std::to_string(static_cast<long>(std::ceil(w))) + " s");
        return;
      }
      if (pw.empty() || !cvc::constant_time_equal(pw, rconPassword)) {
        rconGuard.failed(h.public_address, id, now);
        clients.note_rcon_failure(r.pid);
        std::printf("[arisrv] rcon: a wrong password from client %s (%s)\n", id.c_str(),
                    h.public_address.c_str());
        std::fflush(stdout);
        calls->fail(r, "forbidden", "wrong rcon password");
        return;
      }
      rconGuard.succeeded(h.public_address, id);
      clients.set_admin(r.pid, true);
      std::printf("[arisrv] rcon: client %s (%s) is an admin on this connection\n", id.c_str(),
                  h.public_address.c_str());
      std::fflush(stdout);
      calls->result(r.pid, r.id, clients.whoami(r.pid));
      return;
    }
    if (r.fn == "server.rcon-logout") {
      clients.set_admin(r.pid, false);
      calls->result(r.pid, r.id, clients.whoami(r.pid));
      return;
    }
    const bool admin_call =
        r.fn == "server.clients" || r.fn == "server.calls" || r.fn == "server.client" ||
        r.fn == "server.kick" || r.fn == "server.ban" || r.fn == "server.unban" ||
        r.fn == "server.rename" || r.fn == "server.limits" || r.fn == "server.regenerate" ||
        r.fn == "server.sim-hz" || r.fn == "server.rules";
    if (admin_call && !clients.is_admin(r.pid)) {
      calls->fail(r, "forbidden", r.fn + " is an admin's: log in with server.rcon first");
      return;
    }
    if (r.fn == "server.sim-hz") {
      double hz = 0.0;
      if (const se::list_ptr *l = std::get_if<se::list_ptr>(&r.args.v); l && *l && !(*l)->empty()) {
        const se::value_t &a = (**l)[0];
        if (const std::int64_t *i = std::get_if<std::int64_t>(&a.v))
          hz = static_cast<double>(*i);
        else if (const double *d = std::get_if<double>(&a.v))
          hz = *d;
        else if (const std::string *t = std::get_if<std::string>(&a.v))
          hz = std::atof(t->c_str());
      }
      if (!(hz == std::floor(hz)) || !cvc::sim_rate_valid(hz)) {
        calls->fail(r, "invalid",
                    "server.sim-hz takes a whole number of ticks a second from " +
                        std::to_string(static_cast<int>(cvc::kSimRateMin)) + " to " +
                        std::to_string(static_cast<int>(cvc::kSimRateMax)));
        return;
      }
      const double now = pendingHz > 0.0 ? pendingHz : simHz;
      const bool restarts = std::fabs(hz - now) > 1e-9;
      if (restarts)
        pendingHz = hz;
      calls->result(r.pid, r.id,
                    se::make_dict({{"hz", se::value_t(static_cast<std::int64_t>(hz))},
                                   {"from", se::value_t(static_cast<std::int64_t>(now))},
                                   {"restarted", se::value_t(restarts)}}));
      return;
    }
    if (r.fn == "server.rules") {
      // (room-call "server.rules" TEXT): the room's rules changed while it runs. TEXT is a world:
      // block's content as a document writes it (YAML; JSON is YAML too), amending the rules in
      // force (amend_world_block): a room policy key given replaces that key; a controller named
      // is amended, each param and each key of its own policy: given replacing that one (~ gives
      // a policy key back to the room), the rest kept; archetypes: replaces the list, spawns: the
      // spawns. vehicles: is the document's alone (a relay's vehicles are made at its start).
      // Checked as a document's rules are: one that does not hold changes nothing. The four
      // sections are published at rules_activation_tick, half a second ahead, and every holon,
      // this relay's and each client's, switches on that tick (WD2). The reply: the tick, and
      // what the block had that is not a rule.
      const std::string text = arg_str(0);
      if (text.empty()) {
        calls->fail(r, "invalid",
                    "server.rules takes a world: block's text, e.g. \"avatars: { policy: { "
                    "max_speed: 3 } }\"");
        return;
      }
      cvc::ariadne::Value block;
      std::string why;
      if (!cvc::ariadne::parse_value(text, block, &why)) {
        calls->fail(r, "invalid", "server.rules: " + why);
        return;
      }
      if (block.is_map() && block.find("vehicles")) {
        calls->fail(r, "invalid",
                    "server.rules: vehicles: are the document's (a relay makes them at its start)");
        return;
      }
      cvc::ariadne::world_rules next = rules;
      std::vector<std::string> warnings;
      if (std::string e = cvc::ariadne::amend_world_block(block, next, &warnings); !e.empty()) {
        calls->fail(r, "invalid", "server.rules: " + e);
        return;
      }
      const std::uint64_t at = rconf::rules_activation_tick(server_holon->tick());
      rules = next;
      rconf::write_room_rules(app, room, rules, at);
      server_holon->set_avatar_spawns(rules.spawns);
      const cvc::ariadne::avatar_energy_policy &e = rules.policy.energy;
      std::printf("[arisrv] rcon: client %s changes the rules from tick %llu: avatars are %s on "
                  "%s, at most %.1f m/s; energy %s\n",
                  clients.identity_key(r.pid).c_str(), static_cast<unsigned long long>(at),
                  rules.avatar().id.c_str(), rules.controller().id.c_str(), rules.policy.max_speed,
                  e.enabled ? "on" : "off");
      for (const std::string &w : warnings)
        std::printf("[arisrv] rules: %s\n", w.c_str());
      std::fflush(stdout);
      std::vector<se::value_t> said;
      for (const std::string &w : warnings)
        said.push_back(se::value_t(w));
      calls->result(r.pid, r.id,
                    se::make_dict({{"at", se::value_t(static_cast<std::int64_t>(at))},
                                   {"warnings", se::make_list(std::move(said))}}));
      return;
    }
    if (r.fn == "server.regenerate") {
      // (room-call "server.regenerate" NODE PARAMS) (ARIADNE_WORLDS section 18.8, GB5): the
      // document's generated_world NODE made again from PARAMS, a JSON object's text or a dict of
      // generated_world_params_json's fields, any left out the world's own now. A joined lab's
      // Regenerate sends it (GeneratedWorldRelay). The world is made at the document's next sync,
      // and publish_world_on takes its params and its identity to every client. The reply names
      // the new world by its id (WORLD_IDENTITY.md section 6), "" when it cannot be made here.
      cvc::ariadne::SceneWorld *w = serverDoc ? serverDoc->runtime().scene_world() : nullptr;
      if (!w) {
        calls->fail(r, "unavailable", "this relay's document runs no world (--doc with a scene:)");
        return;
      }
      const std::string node = arg_str(0);
      const std::vector<std::string> nodes = w->generated_nodes();
      if (node.empty() || std::find(nodes.begin(), nodes.end(), node) == nodes.end()) {
        std::string names;
        for (const std::string &n : nodes)
          names += (names.empty() ? "" : ", ") + n;
        calls->fail(r, "invalid",
                    "server.regenerate takes a generated_world node of the document first (" +
                        (names.empty() ? std::string("it has none") : names) + ")");
        return;
      }
      cvc::world::generated_world_params now;
      if (!w->generated_params(node, now)) {
        calls->fail(r, "unavailable", node + " has no world yet");
        return;
      }
      // The params: a JSON object's text, or a dict of numbers, booleans and strings.
      std::string text = arg_str(1);
      if (text.empty()) {
        const se::list_ptr *l = std::get_if<se::list_ptr>(&r.args.v);
        const se::value_t *a = l && *l && (*l)->size() > 1 ? &(**l)[1] : nullptr;
        if (const se::dict_ptr *pd = a ? std::get_if<se::dict_ptr>(&a->v) : nullptr; pd && *pd) {
          const auto quoted = [](const std::string &s) {
            std::string q = "\"";
            for (const char ch : s) {
              if (ch == '"' || ch == '\\')
                q += '\\';
              if (static_cast<unsigned char>(ch) >= 0x20)
                q += ch;
            }
            return q + "\"";
          };
          text = "{";
          for (const auto &[k, v] : **pd) {
            std::string val;
            if (const bool *b = std::get_if<bool>(&v.v))
              val = *b ? "true" : "false";
            else if (const std::int64_t *i = std::get_if<std::int64_t>(&v.v))
              val = std::to_string(*i);
            else if (const double *d = std::get_if<double>(&v.v)) {
              char buf[64];
              std::snprintf(buf, sizeof buf, "%.17g", *d);
              val = buf;
            } else if (const std::string *s = std::get_if<std::string>(&v.v))
              val = quoted(*s);
            else {
              calls->fail(r, "invalid", "server.regenerate: " + k + " is not a number or a string");
              return;
            }
            text += (text.size() > 1 ? "," : "") + quoted(k) + ":" + val;
          }
          text += "}";
        } else if (a) {
          calls->fail(r, "invalid", "server.regenerate takes the params second: JSON or a dict");
          return;
        } else {
          text = "{}";
        }
      }
      cvc::world::generated_world_params p;
      try {
        p = cvc::world::generated_world_params_from_json(text, now);
      } catch (const std::exception &e) {
        calls->fail(r, "invalid", std::string("server.regenerate: ") + e.what());
        return;
      }
      std::vector<std::string> warnings;
      const std::string id = w->world_id_of(node, p);
      const bool asked = w->follow_generated(node, p, &warnings);
      for (const std::string &m : warnings)
        std::fprintf(stderr, "arisrv: %s\n", m.c_str());
      std::printf("[arisrv] rcon: client %s regenerates %s (seed %llu)%s\n",
                  clients.identity_key(r.pid).c_str(), node.c_str(),
                  static_cast<unsigned long long>(p.seed), asked ? "" : ": already that world");
      std::fflush(stdout);
      calls->result(r.pid, r.id,
                    se::make_dict({{"node", se::value_t(node)},
                                   {"asked", se::value_t(asked)},
                                   {"seed", se::value_t(static_cast<std::int64_t>(p.seed))},
                                   {"id", se::value_t(id)}}));
      return;
    }
    if (r.fn == "server.clients") {
      calls->result(r.pid, r.id, clients.list_value());
      return;
    }
    if (r.fn == "server.calls") { // the live call rooms (ARIADNE_CALLS.md §2.5)
      calls->result(r.pid, r.id, callRooms ? callRooms->list_value() : se::make_list());
      return;
    }
    if (admin_call && arg_str(0).empty()) {
      calls->fail(r, "invalid", r.fn + " takes a client id (or a pid) first");
      return;
    }
    const std::string target = admin_call ? client_of(arg_str(0)) : std::string();
    if (admin_call && target.empty()) {
      calls->fail(r, "invalid", "no client " + arg_str(0));
      return;
    }
    if (r.fn == "server.client") {
      calls->result(r.pid, r.id, clients.record_value(target));
      return;
    }
    if (r.fn == "server.kick") { // server.kick ID [REASON]: the reason a program's closer sends
      std::int64_t n = 0;
      for (const client_registry::link_ref &l : clients.links_of(target))
        n += kick_link(l, arg_str(1), "kick") ? 1 : 0;
      std::printf("[arisrv] rcon: client %s kicked %s (%lld connection(s))\n",
                  clients.identity_key(r.pid).c_str(), target.c_str(), static_cast<long long>(n));
      std::fflush(stdout);
      calls->result(r.pid, r.id, se::value_t(n));
      return;
    }
    if (r.fn == "server.ban" || r.fn == "server.unban") {
      const bool on = r.fn == "server.ban";
      clients.ban(target, on);
      if (on)
        for (const client_registry::link_ref &l : clients.links_of(target))
          kick_link(l, arg_str(1), "ban");
      std::printf("[arisrv] rcon: client %s %s %s\n", clients.identity_key(r.pid).c_str(),
                  on ? "banned" : "unbanned", target.c_str());
      std::fflush(stdout);
      calls->result(r.pid, r.id, clients.record_value(target));
      return;
    }
    if (r.fn == "server.rename") {
      client_registry::refusal why;
      if (!clients.rename(target, arg_str(1), why)) {
        calls->fail(r, why.code, why.message);
        return;
      }
      clients.write(app, present_pids());
      calls->result(r.pid, r.id, clients.record_value(target));
      return;
    }
    if (r.fn == "server.limits") {
      // (room-call "server.limits" ID (dict "memory_mb" 64 "guests" true)): nil takes one back.
      const se::list_ptr *l = std::get_if<se::list_ptr>(&r.args.v);
      const se::dict_ptr *d =
          l && *l && (*l)->size() == 2 ? std::get_if<se::dict_ptr>(&(**l)[1].v) : nullptr;
      if (!d || !*d) {
        calls->fail(r, "invalid", "server.limits takes a client id and a dict of limits");
        return;
      }
      for (const auto &[k, v] : **d) {
        client_registry::refusal why;
        if (!clients.set_limit(target, k, v, why)) {
          calls->fail(r, why.code, why.message);
          return;
        }
      }
      calls->result(r.pid, r.id, clients.record_value(target));
      return;
    }
    calls->fail(r, "not_found",
                r.fn + " is not one of the relay's functions (server.whoami, "
                       "server.set, server.rcon, ...)");
  };
  // Clients' calls: to the Python program while it runs (it answers on a later step), else
  // answered here. Then the program's replies go out, each to its caller's connection.
  const auto call_step = [&] {
    // Each client's own profile.name write (one that predates server.set), refused by the gate:
    // granted as a rename now, every room step, so a client that joins and posts at once posts
    // under its name, as it did when it wrote the name itself.
    {
      std::vector<std::pair<std::string, std::string>> asked;
      {
        std::lock_guard<std::mutex> lk(nameRequestsMu);
        asked.swap(nameRequests);
      }
      if (!asked.empty() && clients.identity_key(asked.front().first).empty())
        clients.update(client_links(), clients_now(), clients_wall()); // asked before a pass saw it
      for (const auto &[pid, name] : asked) {
        client_registry::refusal why;
        if (clients.set_username(pid, name, clients_now(), why, /*make_unique=*/true))
          clients.write_name(app, pid);
      }
    }
    std::vector<cvc::ariadne::conference::room_call_request> in = calls->take();
#ifdef CVC_ARIADNE_PYTHON
    const bool takes = scriptThread.joinable() && !scriptStopping && !scriptLink.finished();
#endif
    for (cvc::ariadne::conference::room_call_request &r : in) {
      if (!bindGate) {
        calls->fail(r, "unavailable",
                    "room-call needs bound writes (--bind-writes on): without them a connection "
                    "could call as another participant");
        continue;
      }
      if (r.program.empty() && r.guest.empty() && r.fn.rfind("server.", 0) == 0) {
        server_call(r); // the relay's own, never the program's
        continue;
      }
      if (!r.program.empty()) {
        // A client program (S3): the document runs it as the caller's own, chrooted to its
        // participant, in a stock arisrv as in arisrvx (never in Python). Its reply comes from
        // the doc_step whose drain sees it end, or now for a refusal.
        if (!serverDoc) {
          calls->fail(r, "unavailable",
                      "this relay runs no client programs (a --doc whose server: block has "
                      "client_programs: runs them)");
          continue;
        }
        cvc::ariadne::conference::room_call_relay *relay = calls.get();
        serverDoc->run_client_program(
            r.pid, r.program, r.args,
            [relay, pid = r.pid, id = r.id](const cvc::ariadne::ServerDocument::ClientOutcome &o) {
              if (o.ok)
                relay->result(pid, id, o.value);
              else
                relay->error(pid, id, o.code, o.message);
            });
        continue;
      }
      if (!r.guest.empty()) {
        // A client's WebAssembly guest (G4): run as its program is, in arisrvx, whose document
        // opts in with client_guests:.
        if (!serverDoc) {
          calls->fail(r, "unavailable",
                      "this relay runs no clients' guests (arisrvx with a --doc whose server: "
                      "block has client_guests: runs them)");
          continue;
        }
        cvc::ariadne::conference::room_call_relay *relay = calls.get();
        serverDoc->run_client_guest(
            r.pid, std::move(r.guest), r.guest_export, r.args,
            [relay, pid = r.pid, id = r.id](const cvc::ariadne::ServerDocument::ClientOutcome &o) {
              if (o.ok)
                relay->result(pid, id, o.value);
              else
                relay->error(pid, id, o.code, o.message);
            });
        continue;
      }
#ifdef CVC_ARIADNE_PYTHON
      if (takes && scriptLink.converts()) {
        namespace se = cvc::state_exec;
        se::value_t call = r.to_value();
        // The caller as the program sees it (ctx.principal): the principal its connection was
        // admitted as (the authenticate hook's verdict), or, without a hook, its pid.
        se::value_t principal =
            se::make_dict({{"id", se::value_t(r.pid)}, {"roles", se::make_list()}});
        if (relayAuthenticator) {
          const std::string id = bindGate->principal_of(r.pid);
          std::lock_guard<std::mutex> lk(principalsMu);
          const auto it = principals.find(id);
          if (id.empty() || it == principals.end()) {
            calls->fail(r, "unauthenticated", "the caller has no principal");
            continue;
          }
          principal = it->second;
        }
        // A connection rcon made an admin (ID3) has the role admin too, for its connection only,
        // so a program's @export(roles=["admin"]) is an admin command. A copy: the principal kept
        // for its id is unchanged.
        if (clients.is_admin(r.pid)) {
          std::vector<se::value_t> roles;
          if (const se::value_t *rs = se::field(principal, "roles"))
            if (const se::list_ptr *rl = std::get_if<se::list_ptr>(&rs->v); rl && *rl)
              roles = **rl;
          roles.push_back(se::value_t(std::string("admin")));
          std::vector<std::pair<std::string, se::value_t>> entries;
          if (const se::dict_ptr *pd = std::get_if<se::dict_ptr>(&principal.v); pd && *pd)
            for (const auto &[k, v] : **pd)
              if (k != "roles")
                entries.emplace_back(k, v);
          entries.emplace_back("roles", se::make_list(std::move(roles)));
          principal = se::make_dict(std::move(entries));
        }
        se::set_field(call, "principal", principal);
        // ctx.client (ID4c): the caller's client record, as server.whoami has it (its client id,
        // username, kind and capabilities). The links as they are now when no pass has seen its
        // Hello yet.
        se::value_t caller = clients.whoami(r.pid);
        if (caller.is_nil()) {
          clients.update(client_links(), clients_now(), clients_wall());
          caller = clients.whoami(r.pid);
        }
        se::set_field(call, "client", std::move(caller));
        scriptLink.post(cvc::ariadne::python::ServerLink::Event{"call", 0, std::move(call)});
        continue;
      }
      if (takes) {
        calls->fail(r, "unavailable",
                    "this relay's Python has no pycvc to convert the call's values (install "
                    "pycvc-cp312 beside arisrvx)");
        continue;
      }
      if (scriptThread.joinable()) {
        calls->fail(r, "unavailable", "the relay's Python program has stopped");
        continue;
      }
#endif
      calls->fail(r, "unavailable", "this relay runs no functions (arisrvx --python runs them)");
    }
#ifdef CVC_ARIADNE_PYTHON
    for (const std::string &principal : scriptLink.take_disconnects())
      disconnect_principal(principal);
    for (const std::string &principal : scriptLink.take_scope_refreshes())
      refresh_scope(principal);
    // The program's connections in the client registry (host.clients; ARISRV_IDENTITY.md 2.8),
    // each answered with a "clients_answer" event: ["ok", client id] for an open, ["ok"] for the
    // rest, or ["error", code, message]; and @host.geolocate's answers, unanswered. The mirror is
    // written before the answers go, so host.clients reads what an answered op did.
    {
      namespace se = cvc::state_exec;
      using ClientOp = cvc::ariadne::python::ServerLink::ClientOp;
      std::vector<cvc::ariadne::python::ServerLink::Event> answers;
      const auto answer = [&](std::uint64_t id, std::vector<std::string> parts) {
        std::vector<se::value_t> elems;
        for (std::string &part : parts)
          elems.emplace_back(std::move(part));
        answers.push_back({"clients_answer", id, se::make_list(std::move(elems))});
      };
      const std::vector<ClientOp> ops = scriptLink.take_client_ops(256);
      for (const ClientOp &op : ops) {
        client_registry::refusal why;
        client_registry::client_info said;
        said.kind = op.client_kind;
        said.version = op.version;
        said.capabilities = op.capabilities;
        switch (op.kind) {
        case ClientOp::Kind::open: {
          client_registry::geo_info geo;
          geo.country = op.country;
          geo.region = op.region;
          geo.city = op.city;
          geo.asn = op.asn;
          const std::string id = clients.open_engine(op.key, op.transport, op.address, op.local,
                                                     said, geo, clients_now(), clients_wall(), why);
          if (id.empty()) {
            answer(op.id, {"error", why.code, why.message});
            break;
          }
          std::printf("[arisrv] client %s: the program's connection %s (%s) opened\n", id.c_str(),
                      op.key.c_str(), op.transport.c_str());
          std::fflush(stdout);
          answer(op.id, {"ok", id});
          break;
        }
        case ClientOp::Kind::name:
          if (clients.name_engine(op.key, op.nick, why))
            answer(op.id, {"ok"});
          else
            answer(op.id, {"error", why.code, why.message});
          break;
        case ClientOp::Kind::update:
          if (clients.update_engine(op.key, said))
            answer(op.id, {"ok"});
          else
            answer(op.id, {"error", "unavailable", "no open connection " + op.key});
          break;
        case ClientOp::Kind::close:
          if (clients.close_engine(op.key, clients_wall())) {
            std::printf("[arisrv] the program's connection %s closed\n", op.key.c_str());
            std::fflush(stdout);
            answer(op.id, {"ok"});
          } else {
            answer(op.id, {"error", "unavailable", "no open connection " + op.key});
          }
          break;
        case ClientOp::Kind::geo: {
          client_registry::geo_info geo;
          geo.country = op.country;
          geo.region = op.region;
          geo.city = op.city;
          geo.asn = op.asn;
          clients.set_geo(op.key, op.seq, geo); // false: trimmed from the log since
          break;
        }
        }
      }
      if (!ops.empty())
        clients.write(app, {});
      for (auto &e : answers)
        scriptLink.post(std::move(e));
    }
    using Reply = cvc::ariadne::python::ServerLink::Reply;
    for (const Reply &rep : scriptLink.take_replies()) {
      if (rep.kind == Reply::Kind::progress)
        calls->progress(rep.pid, rep.id, rep.fraction, rep.message);
      else if (rep.kind == Reply::Kind::error)
        calls->error(rep.pid, rep.id, rep.code, rep.message, rep.value);
      else
        calls->result(rep.pid, rep.id, rep.value);
    }
#endif
  };
  const auto doc_step = [&] {
    call_step();
#ifdef CVC_ARIADNE_PYTHON
    if (scriptThread.joinable())
      scriptWrites += scriptLink.apply(app.root(), static_cast<std::size_t>(writeBudget)).writes;
#endif
    if (!serverDoc || docFailed)
      return;
    docOutput->step(); // its log's share of this step
    serverDoc->step(server_holon->tick(), server_holon->clock().t());
    if (serverDoc->should_close() && !signals.stop_requested()) {
      std::printf("[arisrv] the server document asked to stop (quit %d)\n", serverDoc->exit_code());
      std::fflush(stdout);
      signals.request_stop();
    }
  };
  // Each room step's cost -- the document's step (its world at the room's rate, the navigators),
  // the server pump (the holon) and the room step (entities, the room tree, the pose stream) --
  // for the minute's line (ARIADNE_WORLDS.md section 18.7: what 120 Hz costs on the relay).
  struct room_step_cost {
    std::vector<double> total, doc, pump, room;        // ms, since the last line
    cvc::ariadne::WorldVehicles::navigator_timing nav; // at the last line
  } stepCost;
  const auto timed_room_step = [&] {
    using clk = std::chrono::steady_clock;
    const auto t0 = clk::now();
    doc_step();
    const auto t1 = clk::now();
    pump_room();
    const auto t2 = clk::now();
    room_step();
    const auto t3 = clk::now();
    const auto ms = [](clk::time_point a, clk::time_point b) {
      return std::chrono::duration<double, std::milli>(b - a).count();
    };
    if (stepCost.total.size() < 8192) { // a minute is 3600
      stepCost.total.push_back(ms(t0, t3));
      stepCost.doc.push_back(ms(t0, t1));
      stepCost.pump.push_back(ms(t1, t2));
      stepCost.room.push_back(ms(t2, t3));
    }
  };
  const auto log_room_step_cost = [&] {
    if (stepCost.total.empty())
      return;
    std::vector<double> sorted = stepCost.total;
    std::sort(sorted.begin(), sorted.end());
    const auto at = [&](double q) {
      return sorted[std::min(sorted.size() - 1, static_cast<std::size_t>(q * sorted.size()))];
    };
    const auto mean = [](const std::vector<double> &v) {
      double sum = 0.0;
      for (double x : v)
        sum += x;
      return v.empty() ? 0.0 : sum / static_cast<double>(v.size());
    };
    std::printf("[arisrv] room step: %zu, p50 %.2f p99 %.2f max %.2f ms (of 16.67) | doc %.2f "
                "pump %.2f room %.2f ms mean",
                sorted.size(), at(0.5), at(0.99), sorted.back(), mean(stepCost.doc),
                mean(stepCost.pump), mean(stepCost.room));
    const cvc::ariadne::SceneWorld *w = serverDoc ? serverDoc->runtime().scene_world() : nullptr;
    if (const cvc::ariadne::WorldVehicles *v = w ? w->vehicles() : nullptr) {
      const cvc::ariadne::WorldVehicles::navigator_timing now = v->navigator_time();
      const std::uint64_t ticks = now.ticks - std::min(now.ticks, stepCost.nav.ticks);
      const double secs = now.seconds - std::min(now.seconds, stepCost.nav.seconds);
      std::printf(" | navigator %llu tick(s), %.2f ms mean", static_cast<unsigned long long>(ticks),
                  ticks ? 1000.0 * secs / static_cast<double>(ticks) : 0.0);
      stepCost.nav = now;
    }
    std::printf("\n");
    std::fflush(stdout);
    stepCost.total.clear();
    stepCost.doc.clear();
    stepCost.pump.clear();
    stepCost.room.clear();
  };
  // server.sim-hz: the world's rate changed while the relay runs (ARIADNE_WORLDS.md section 18.9).
  // The holon's rate is fixed when it is built, so it is built again: every avatar carried on
  // where it stands (drivers on foot), the document's world restarted at the new rate (its bodies
  // and vehicles where the document puts them, the navigators' tick whole steps of it), the clock
  // carrying on from the old one's tick so the pose stream and the clients' intents stay in order,
  // every viewer's stream restarted with a keyframe, and the room's clock section rewritten, from
  // which every client builds its holon again (holon_sync's on_room_clock).
  const auto restart_rate = [&](double hz) {
    const auto t0 = std::chrono::steady_clock::now();
    // The document's world is restarted and attached again: held, as a step holds it (arisrvx's
    // Python reaches it between steps through host.entities).
    const cvc::ariadne::world_worker::frame_lock held(docWorldHold);
    const double from = simHz;
    const std::vector<cvc::ariadne::carried_participant> carried =
        cvc::ariadne::carry_participants(*server_holon);
    cvc::ariadne::avatar_shared_reserve shared; // the room's (ARIADNE_WORLDS.md section 18.13)
    const bool has_shared =
        server_holon->shared_reserve(shared) && server_holon->rules().shared_reserve.enabled;
    const std::uint64_t tick = server_holon->tick();
    cvc::ariadne::SceneWorld *w =
        serverDoc && !docFailed ? serverDoc->runtime().scene_world() : nullptr;
    const bool attached = w && server_holon->attached_world() == w;
    server_holon.reset(); // first: it lets go of the world
    simHz = hz;
    if (serverDoc && !docFailed)
      serverDoc->runtime().restart_world_at(hz);
    server_holon =
        std::make_unique<cvc::ariadne::holon>(cvc::ariadne::holon_role::server, room_config_at(hz));
    server_holon->clock().seek_tick(tick + 1);
    server_holon->set_avatar_spawns(rules.spawns);
    if (attached) {
      std::string why;
      if (!server_holon->attach_world(w, &why))
        std::printf("[arisrv] clock: the world is not the holon's at %.0f Hz (%s)\n", hz,
                    why.c_str());
    }
    cvc::ariadne::restore_participants(*server_holon, carried);
    if (has_shared) // at its level, as each battery at its own (not refilled by the restart)
      server_holon->set_shared_reserve(shared.level);
    // The minute's room-step line counts the navigators' ticks from the restarted world's count.
    if (const cvc::ariadne::WorldVehicles *v = w ? w->vehicles() : nullptr)
      stepCost.nav = v->navigator_time();
    pose_relay.restart(pose_config_at(server_holon->clock().fixed_dt()));
    rconf::write_room_clock(app, room, hz);
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("[arisrv] clock: %.0f Hz (was %.0f; server.sim-hz): the world restarted, %zu "
                "avatar(s) carried on, from tick %llu (%.1f ms)\n",
                hz, from, carried.size(), static_cast<unsigned long long>(tick + 1), ms);
    std::fflush(stdout);
  };
  // The room steps on a fixed 50 ms grid (sleep_until, not sleep_for after each step's work), so
  // pose samples leave evenly spaced: a client shows each peer a fixed delay behind its newest
  // sample, and every late one is a stall it has to cover. A loop that falls a step behind (a
  // stall) restarts the grid rather than running the missed steps back to back.
  auto next_room_step = std::chrono::steady_clock::now();
  const auto wait_room_step = [&]() {
    next_room_step += kRoomStep;
    const auto now = std::chrono::steady_clock::now();
    if (next_room_step + kRoomStep < now)
      next_room_step = now;
    std::this_thread::sleep_until(next_room_step);
  };
  // Whether the relay runs on. In arisrvx a stop goes to the Python program first, and the relay
  // runs on while it shuts down (its ASGI servers, its app's shutdown), so its last writes reach
  // clients; it stops once the program has ended, or after the shutdown timeout and a grace. A
  // program that ends by itself stops the relay too.
  const auto relay_running = [&]() -> bool {
#ifdef CVC_ARIADNE_PYTHON
    if (scriptThread.joinable()) {
      if (scriptLink.finished()) {
        if (!signals.stop_requested()) {
          std::printf("[arisrvx] the python program stopped (status %d); stopping the relay\n",
                      scriptLink.status());
          std::fflush(stdout);
          signals.request_stop();
        }
        return false;
      }
      if (signals.stop_requested()) {
        const auto now = std::chrono::steady_clock::now();
        if (!scriptStopping) {
          scriptStopping = true;
          scriptDeadline = now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                     std::chrono::duration<double>(shutdownTimeout + 5.0));
          scriptLink.post("shutdown");
          std::printf("[arisrvx] stopping: the python program shuts down first (at most %.0f s), "
                      "then the relay\n",
                      shutdownTimeout);
          std::fflush(stdout);
        }
        if (now >= scriptDeadline) {
          std::printf("[arisrvx] the python program did not stop in time; stopping the relay\n");
          std::fflush(stdout);
          return false;
        }
        return true;
      }
    }
#endif
    return !signals.stop_requested();
  };
  // The room steps from here, and its first step sends it to every client. The relay listened
  // before the room and the server document were set up (a generated world's load makes its
  // dataset: seconds natively, and over 10 s in a Debug build with coverage), so a client that
  // joined meanwhile has waited for this, as long as its join allows. tests/relay_pair.py starts
  // its client once it reads this line.
  if (!signals.stop_requested()) {
    std::printf("[arisrv] serving room '%s': it steps from now\n", room.c_str());
    std::fflush(stdout);
  }
  // --call-keys and --tls-cert/--tls-key again on SIGHUP, which a thread waits for (it was blocked
  // before any thread started), and when a file changes, checked each 10 s. One SIGHUP reads them
  // all. A file that does not parse keeps the keys there were, and a pair that does not load the
  // pair in use.
  std::atomic<bool> hupAsked{false}, hupStop{false};
  std::thread hupThread;
#ifndef _WIN32
  if (callRooms || tlsIdentity)
    hupThread = std::thread([&hupAsked, &hupStop] {
      sigset_t hup;
      sigemptyset(&hup);
      sigaddset(&hup, SIGHUP);
      while (!hupStop.load()) {
        int sig = 0;
        if (sigwait(&hup, &sig) == 0 && !hupStop.load())
          hupAsked.store(true);
      }
    });
#endif
  // The files' stamps were taken before they were first read, so a change since is seen at the
  // first check.
  const auto call_keys_stamp = [&] { return stamp_of(callKeysFile); };
  const auto tls_stamp = [&] { return std::make_pair(stamp_of(tlsCert), stamp_of(tlsKey)); };
  auto callKeysSeen = callKeysAtStart;
  // --tls-cert/--tls-key: the stamps of the files last read (tlsRead), the stamps the last check
  // saw (tlsChecked), and why the last reload was refused ("" when it was not).
  auto tlsRead = tlsAtStart, tlsChecked = tlsAtStart;
  std::string tlsRefused;
  auto reloadCheck = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  const auto reload_call_keys = [&](const char *why) {
    std::ifstream in(callKeysFile, std::ios::binary);
    std::string error = "cannot read it";
    std::optional<cvc::net::call_key_set> keys;
    if (in)
      keys = cvc::net::parse_call_keys(std::string(std::istreambuf_iterator<char>(in), {}), &error);
    if (keys) {
      callRooms->set_keys(std::move(*keys));
      std::printf("[arisrv] calls: %s: %zu key(s) from %s\n", why, callRooms->key_count(),
                  callKeysFile.c_str());
    } else {
      std::printf("[arisrv] calls: %s: %s not taken (%s); the %zu key(s) there were stay\n", why,
                  callKeysFile.c_str(), error.c_str(), callRooms->key_count());
    }
    std::fflush(stdout);
  };
  // The planes' next handshakes take the new pair; their open connections keep theirs. QUIET: a
  // refusal for the reason the last one gave is not printed again (a retry).
  const auto reload_tls = [&](const char *why, bool quiet) {
    std::string certPem, keyPem, error;
    cvc::state_tls_identity::outcome o = cvc::state_tls_identity::outcome::refused;
    if (!slurp(tlsCert, certPem))
      error = "cannot read '" + tlsCert + "'";
    else if (!slurp(tlsKey, keyPem))
      error = "cannot read '" + tlsKey + "'";
    else
      o = tlsIdentity->update(certPem, keyPem, &error);
    const bool repeat = o == cvc::state_tls_identity::outcome::refused && error == tlsRefused;
    tlsRefused = o == cvc::state_tls_identity::outcome::refused ? error : std::string();
    if (quiet && repeat)
      return;
    const std::string day = not_after(tlsIdentity->current());
    if (o == cvc::state_tls_identity::outcome::taken)
      std::printf("[arisrv] tls: %s: --tls-cert reloaded (notAfter %s)\n", why, day.c_str());
    else if (o == cvc::state_tls_identity::outcome::unchanged)
      std::printf("[arisrv] tls: %s: --tls-cert unchanged (notAfter %s)\n", why, day.c_str());
    else
      std::printf("[arisrv] tls: %s: --tls-cert and --tls-key not taken (%s); the pair in use "
                  "stays (notAfter %s)\n",
                  why, error.c_str(), day.c_str());
    std::fflush(stdout);
  };
  while (relay_running()) {
    const bool hup = hupAsked.exchange(false);
    bool check = false;
    if (const auto t = std::chrono::steady_clock::now(); !hup && t >= reloadCheck) {
      reloadCheck = t + std::chrono::seconds(10);
      check = true;
    }
    if (callRooms) {
      if (hup) {
        callKeysSeen = call_keys_stamp();
        reload_call_keys("SIGHUP");
      } else if (const auto stamp = check ? call_keys_stamp() : callKeysSeen;
                 stamp != callKeysSeen) {
        callKeysSeen = stamp;
        reload_call_keys("the file changed");
      }
    }
    // SIGHUP reads the pair at once. A check reads it once two checks in a row saw the same
    // stamps, so a pair being written (a chain cut between two certificates, a key not yet
    // replaced) is not read half done. It reads it again while the last reload was refused, as a
    // retry (a file whose permissions were refusing it), saying so only when the reason changes.
    // The stamps are taken before the files are read: a write that ends after the read moves them
    // on again.
    if (tlsIdentity) {
      if (hup) {
        tlsRead = tlsChecked = tls_stamp();
        reload_tls("SIGHUP", false);
      } else if (check) {
        if (const auto stamp = tls_stamp(); stamp != tlsChecked) {
          tlsChecked = stamp; // changing: taken once it holds still
        } else if (stamp != tlsRead || !tlsRefused.empty()) {
          const bool changed = stamp != tlsRead;
          tlsRead = stamp;
          reload_tls(changed ? "the file changed" : "a retry", !changed);
        }
      }
    }
    // Reap ghosts (~every second): a peer gone without closing its connection (a tab that
    // navigated or reloaded away, a crash behind NAT, a suspended phone) sends nothing more, while
    // a live one answers the 2 s probe at least; reap_idle closes such a connection after
    // --idle-timeout-s, so its on-close retraction fires and it departs like any other.
    const bool reapTick = ++reapticks % 5 == 0;
    if (reapTick && idleTimeoutS > 0)
      state_tp.reap_idle(std::chrono::seconds(idleTimeoutS));
#if CVC_ENABLE_WS
    if (reapTick) {
      if (idleTimeoutS > 0)
        ws_tp.reap_idle(std::chrono::seconds(idleTimeoutS));
      else
        ws_tp.reap_idle(std::chrono::hours(24 * 365)); // only its sweep of finished readers
      // Re-broadcast the room/scene snapshot to every client (~1s). A client-to-client live re-fan
      // is single-shot with no retry, so a join that races an already-connected peer's socket is
      // otherwise lost for good (an established client never sees a later joiner). This idempotent
      // re-sync makes every client re-converge within ~1s — and is the reliable push the
      // server-authoritative room+scene tree rides on. It sends each client only what it does not
      // already hold (a diff), and the whole tree only to a client that asks for a full refresh.
      ws_tp.broadcast_snapshot();
    }
#endif
    // Apply any queued departures (a native client exited or a browser tab closed) before pumping,
    // so each retraction goes out to the remaining clients this tick. The departed participant's
    // proposed intent is zeroed too: the server holon drops them now (server_pump follows the
    // roster), and a client that rejoins under the same id must not resume a walk it proposed
    // before it left.
    {
      std::vector<std::string> gone;
      {
        std::lock_guard<std::mutex> lk(departed_mu);
        gone.swap(departed);
      }
      for (const std::string &nid : gone) {
        cvc::ariadne::conference::room_leave(app, room, nid);
        chat->participant_left(nid);
        cvc::ariadne::write_intent(app, room, nid, cvc::ariadne::avatar_intent{});
        shaper.forget_viewer(nid);
        shaper.forget_publisher(nid);
        pose_relay.forget(nid); // a connection back on its pid starts its stream with a keyframe
        if (laneRelay)
          laneRelay->forget(nid);
        departures.left(nid, std::chrono::steady_clock::now());
        std::printf("[arisrv] participant left: %s\n", nid.c_str());
      }
      if (!gone.empty())
        std::fflush(stdout);
    }
    // Who may stream now (the table's admit hook): the room's present participants.
    if (streams) {
      std::set<std::string> present = present_pids();
      std::lock_guard<std::mutex> lk(streamJoinedMu);
      streamJoined.swap(present);
    }
    // A departed participant still away after the grace goes from the room tree: one delete, which
    // every client applies. One whose connection is back has the whole grace to join again.
    if (const auto t = std::chrono::steady_clock::now(); t >= nextReap) {
      nextReap = t + std::chrono::seconds(1);
      std::set<std::string> connected;
      for (const cvc::state_link_report &r : state_tp.link_reports())
        if (r.holds_id)
          connected.insert(r.remote_node_id);
#if CVC_ENABLE_WS
      for (const cvc::state_link_report &r : ws_tp.link_reports())
        if (r.holds_id)
          connected.insert(r.remote_node_id);
#endif
      for (const std::string &pid : departures.reap(app, room, connected, t)) {
        // Its streams went with it: one it publishes again after a rejoin is relayed afresh
        // (room_relay_tick marks it ready again).
        for (auto it = relayed.lower_bound(pid + "/");
             it != relayed.end() && it->rfind(pid + "/", 0) == 0;)
          it = relayed.erase(it);
        std::printf("[arisrv] participant removed: %s\n", pid.c_str());
        std::fflush(stdout);
      }
    }
    cvc::ariadne::conference::room_relay_tick(app, room, relay, relayed);
    // Advance the authoritative avatar holon and write each participant's pose, then fan them out
    // at once: the pose writes are local shard mutations, and the housekeeping below would
    // otherwise make this step's samples later than the other three's. A rate server.sim-hz asked
    // for first (restart_rate).
    if (pendingHz > 0.0) {
      restart_rate(pendingHz);
      pendingHz = 0.0;
    }
    timed_room_step();
    // CVC_ARISRV_ROOM_DEBUG=1: every ~5 s, log the room as the server holds it -- each present
    // participant's authoritative position and its proposed intent -- so replication across the
    // gRPC and WebSocket planes can be checked from the relay without a client.
    if (++net_ticks % 5 == 0) {
      std::vector<cvc::state_link_report> links = state_tp.link_reports();
#if CVC_ENABLE_WS
      for (cvc::state_link_report &r : ws_tp.link_reports())
        links.push_back(std::move(r));
#endif
      const double now_s =
          std::chrono::duration<double>(std::chrono::steady_clock::now() - net_start).count();
      const bool publish = net_ticks % netPublishTicks == 0;
      std::map<std::string, cvc::state_link_rate_meter::rate> rates;
      if (publish)
        rates = link_meter.update(links, now_s);
      cvc::ariadne::conference::server_net total;
      std::set<std::string> present;
      for (const auto &p : cvc::ariadne::conference::room_roster(app, room))
        present.insert(p.pid);
      // The room's watchers (room_watch: a relay: document's host drawing the room's entities),
      // each one only while a link holds its pid, as a participant's leaves come only from the
      // link that holds it: the pose relay sends each its own stream of the entities.
      std::set<std::string> watchers;
      {
        std::set<std::string> held;
        for (const cvc::state_link_report &r : links)
          if (r.holds_id && !r.call)
            held.insert(r.remote_node_id);
        for (std::string &pid : cvc::ariadne::conference::room_watchers(app, room))
          if (held.count(pid))
            watchers.insert(std::move(pid));
        pose_relay.set_watchers(std::vector<std::string>(watchers.begin(), watchers.end()));
      }
      for (const cvc::state_link_report &r : links) {
        const auto it = rates.find(cvc::state_link_rate_meter::key_of(r));
        const double in_kbps = it == rates.end() ? 0.0 : it->second.in_bps * 8.0 / 1000.0;
        const double out_kbps = it == rates.end() ? 0.0 : it->second.out_bps * 8.0 / 1000.0;
        total.in_kbps += in_kbps;
        total.out_kbps += out_kbps;
        ++total.links;
        // A call member's link, in its call's room (a joined one: r.call).
        if (r.call) {
          if (publish && r.holds_id && callRooms->in_room(r.call->room, r.remote_node_id))
            cvc::ariadne::conference::write_relay_net(app, r.call->room, r.remote_node_id,
                                                      {r.stats.rtt_ms, in_kbps, out_kbps});
          continue;
        }
        // A participant's per-link leaves come from the link holding its pid only (bound writes):
        // another connection claiming it is not that participant. A watcher's link sets only its
        // pose snapshot rate.
        if (r.holds_id && watchers.count(r.remote_node_id)) {
          if (r.stats.rtt_ms >= 0.0)
            pose_relay.set_rtt(r.remote_node_id, r.stats.rtt_ms);
          continue;
        }
        if (!r.holds_id || !present.count(r.remote_node_id))
          continue;
        if (publish)
          cvc::ariadne::conference::write_relay_net(app, room, r.remote_node_id,
                                                    {r.stats.rtt_ms, in_kbps, out_kbps});
        if (r.stats.rtt_ms >= 0.0) // its pose snapshot rate
          pose_relay.set_rtt(r.remote_node_id, r.stats.rtt_ms);
      }
      // A viewer whose poses ride its pose lane gets its snapshot rate from that lane's round trip.
      if (lanes)
        for (const cvc::state_link_report &r : lanes->link_reports())
          if (r.stats.rtt_ms >= 0.0 && present.count(r.remote_node_id))
            pose_relay.set_rtt(r.remote_node_id, r.stats.rtt_ms);
      cvc::ariadne::conference::write_link_devices(app, room, links, present);
      // And each call room's members' device tags, and its links' bytes for server.calls.
      if (callRooms) {
        callRooms->note_links(links);
        for (const auto &[callRoom, members] : callRooms->present())
          cvc::ariadne::conference::write_link_devices(app, callRoom, links, members);
      }
      // Each client's record, each client's own profile.name write as a rename (one that predates
      // server.set), and each present participant's username (ID1).
      clients.update(links, now_s, clients_wall());
      for (const client_registry::link_ref &l : clients.take_banned_links())
        kick_link(l, "banned", "ban");
      save_clients(now_s, false);
      // Where each new native connection is: the program's @host.geolocate, off this loop.
      {
        std::vector<client_registry::to_locate> asked = clients.take_to_locate();
#ifdef CVC_ARIADNE_PYTHON
        if (scriptThread.joinable() && scriptLink.geolocates())
          for (client_registry::to_locate &l : asked)
            scriptLink.post(cvc::ariadne::python::ServerLink::Event{
                "geolocate", 0,
                cvc::state_exec::make_list({cvc::state_exec::value_t(std::move(l.client_id)),
                                            cvc::state_exec::value_t(std::to_string(l.seq)),
                                            cvc::state_exec::value_t(std::move(l.address))})});
#endif
      }
      // Without bound writes the names stay the clients' own, as before: no gate keeps them out.
      clients.write(app, bindGate ? present : std::set<std::string>());
      // Each viewer's video rung for its link, to the shaper and to the room (its net.relay.video,
      // which its client shows).
      // A viewer's video rung follows the link that carries its media: its lane's report, when it
      // has one, comes first (the controller takes the first report per participant).
      std::vector<cvc::state_link_report> mediaLinks =
          mediaLanes ? mediaLanes->link_reports() : std::vector<cvc::state_link_report>{};
      // A call member has no rung: its media is sent as it came (ARIADNE_CALLS.md §2.4).
      std::copy_if(links.begin(), links.end(), std::back_inserter(mediaLinks),
                   [](const cvc::state_link_report &r) { return !r.call; });
      for (const auto &[pid, s] : rung_ctl.step(mediaLinks, now_s)) {
        shaper.set_rung(pid, s.rung);
        if (present.count(pid))
          cvc::ariadne::conference::write_relay_video_rung(app, room, pid,
                                                           cvc::video_rung_name(s.rung));
        if (s.changed) {
          std::printf("[arisrv] video: %s now %s (queue %.0f ms, %.0f%% dropped, %.0f kb/s)\n",
                      pid.c_str(), cvc::video_rung_name(s.rung), s.queue_ms, 100.0 * s.drop,
                      s.out_kbps);
          std::fflush(stdout);
        }
      }
      if (publish)
        cvc::ariadne::conference::write_server_net(app, room, total);
      // A client writing outside its own participant, or as another peer, is refused: say so (at
      // most every ~5 s) whenever the count has grown.
      if (net_ticks % 25 == 0) {
        std::uint64_t refused = state_tp.total_inbound_rejected();
#if CVC_ENABLE_WS
        refused += ws_tp.total_inbound_rejected();
#endif
        if (refused > lastRefused) {
          std::printf("[arisrv] bound writes: refused %llu client frame(s) (%llu in all): writes "
                      "outside the sender's own participant, or as another peer\n",
                      static_cast<unsigned long long>(refused - lastRefused),
                      static_cast<unsigned long long>(refused));
          std::fflush(stdout);
          lastRefused = refused;
        }
        // And a connection refused for a missing or wrong room token.
        std::uint64_t unauthorized = state_tp.total_auth_rejected();
#if CVC_ENABLE_WS
        unauthorized += ws_tp.total_auth_rejected();
#endif
        if (unauthorized > lastUnauthorized) {
          std::printf("[arisrv] room token: refused %llu connection(s) (%llu in all)\n",
                      static_cast<unsigned long long>(unauthorized - lastUnauthorized),
                      static_cast<unsigned long long>(unauthorized));
          std::fflush(stdout);
          lastUnauthorized = unauthorized;
        }
        // And a device whose proof did not check out against its pin: it stays in the room, with
        // no device tag.
        std::uint64_t proofsRefused = state_tp.total_device_proofs_refused();
#if CVC_ENABLE_WS
        proofsRefused += ws_tp.total_device_proofs_refused();
#endif
        if (proofsRefused > lastProofsRefused) {
          std::printf("[arisrv] device keys: refused %llu proof(s) (%llu in all): no device tag\n",
                      static_cast<unsigned long long>(proofsRefused - lastProofsRefused),
                      static_cast<unsigned long long>(proofsRefused));
          std::fflush(stdout);
          lastProofsRefused = proofsRefused;
        }
      }
      const bool detail = room_debug && publish;
      if (detail || (publish && net_ticks % 300 < netPublishTicks)) {
        std::printf("[arisrv] net: %d link(s) | in %.1f kb/s | out %.1f kb/s\n", total.links,
                    total.in_kbps, total.out_kbps);
        log_room_step_cost();
        if (detail)
          for (const cvc::state_link_report &r : links) {
            const auto it = rates.find(cvc::state_link_rate_meter::key_of(r));
            std::printf("[arisrv]   %-4s %-16s %-7s rtt %6.1f ms (min %.1f) | in %7.1f kb/s | out "
                        "%7.1f kb/s | idle %.1fs\n",
                        r.transport.c_str(), r.remote_node_id.c_str(),
                        r.accepted ? "client" : "peer", r.stats.rtt_ms, r.stats.rtt_min_ms,
                        it == rates.end() ? 0.0 : it->second.in_bps * 8.0 / 1000.0,
                        it == rates.end() ? 0.0 : it->second.out_bps * 8.0 / 1000.0, r.idle_s);
          }
        if (detail && lanes) {
          cvc::fast_lane_server::totals t = lanes->counters();
          const cvc::fast_lane_server::totals m =
              mediaLanes ? mediaLanes->counters() : cvc::fast_lane_server::totals{};
          t.offers += m.offers;
          t.opened += m.opened;
          t.datagrams_in += m.datagrams_in;
          t.datagrams_out += m.datagrams_out;
          t.dropped_full += m.dropped_full;
          t.media_in = m.media_in;
          t.media_out = m.media_out;
          std::printf("[arisrv]   lanes: %llu offer(s), %llu opened | datagrams in %llu out %llu, "
                      "%llu dropped at a full buffer | media in %llu out %llu\n",
                      static_cast<unsigned long long>(t.offers),
                      static_cast<unsigned long long>(t.opened),
                      static_cast<unsigned long long>(t.datagrams_in),
                      static_cast<unsigned long long>(t.datagrams_out),
                      static_cast<unsigned long long>(t.dropped_full),
                      static_cast<unsigned long long>(t.media_in),
                      static_cast<unsigned long long>(t.media_out));
          std::vector<cvc::state_link_report> laneLinks = lanes->link_reports();
          laneLinks.insert(laneLinks.end(), mediaLinks.begin(), mediaLinks.end());
          for (const cvc::state_link_report &r : laneLinks)
            if (r.transport.rfind("webrtc", 0) == 0)
              std::printf("[arisrv]   %-12s %-16s rtt %6.1f ms (min %.1f) | in %llu B | out %llu "
                          "B | idle %.1fs\n",
                          r.transport.c_str(), r.remote_node_id.c_str(), r.stats.rtt_ms,
                          r.stats.rtt_min_ms, static_cast<unsigned long long>(r.stats.bytes_in),
                          static_cast<unsigned long long>(r.stats.bytes_out), r.idle_s);
        }
        if (detail)
          std::printf(
              "[arisrv]   video shaping: %llu variant(s) made, %llu delivered, %llu KB saved\n",
              static_cast<unsigned long long>(shaper.total_transcoded()),
              static_cast<unsigned long long>(shaper.total_shaped()),
              static_cast<unsigned long long>(shaper.total_bytes_saved() / 1024));
        std::fflush(stdout);
      }
    }
    if (room_debug && ++room_debug_ticks % 25 == 0) {
      const auto roster = cvc::ariadne::conference::room_roster(app, room);
      std::printf("[arisrv] room '%s': %zu present, holon tick %llu, %llu intent(s) vetoed\n",
                  room.c_str(), roster.size(),
                  static_cast<unsigned long long>(server_holon->tick()),
                  static_cast<unsigned long long>(server_holon->vetoes()));
      for (const auto &p : roster) {
        cvc::physics::body_state s;
        std::uint64_t t = 0;
        cvc::ariadne::avatar_intent in;
        const bool has_pose = cvc::ariadne::read_pose(app, room, p.pid, s, t);
        const bool has_intent = cvc::ariadne::read_intent(app, room, p.pid, in);
        // Facings in degrees about +Z: the pose's (from its orientation) and the one asked for.
        constexpr double kDeg = 180.0 / 3.14159265358979323846;
        std::printf("[arisrv]   %-16s pos %s (%.2f, %.2f) facing %.1f intent %s (%.2f, %.2f) "
                    "yaw %.1f\n",
                    p.pid.c_str(), has_pose ? "" : "none", s.position.x, s.position.y,
                    2.0 * std::atan2(s.rotation.z, s.rotation.w) * kDeg, has_intent ? "" : "none",
                    in.move.x, in.move.y, in.yaw * kDeg);
      }
      // The AOI over the same ~5 s: the pairs in each tier now, the pose pushes and the media
      // frames the gate passed whole, as thumbnails or not at all, and the room-tree deliveries
      // the registries filtered; then the transports' own S7 counters (cumulative) and the
      // relay journal's size (about 0 while it is trimmed).
      unsigned long long ws_withheld = 0, ws_gated = 0, ws_backlog = 0;
      // Admissions the hold delayed, and those it released without a filter (timed out).
      unsigned long long held = state_tp.total_admissions_held();
      unsigned long long held_timeouts = state_tp.total_admission_timeouts();
#if CVC_ENABLE_WS
      ws_withheld = static_cast<unsigned long long>(ws_tp.total_relay_withheld());
      ws_gated = static_cast<unsigned long long>(ws_tp.total_media_gated());
      ws_backlog = static_cast<unsigned long long>(ws_tp.total_media_backlog_dropped());
      held += ws_tp.total_admissions_held();
      held_timeouts += ws_tp.total_admission_timeouts();
#endif
      cvc::ariadne::conference::room_aoi_relay::stats st;
      if (aoi_relay)
        st = aoi_relay->take_stats();
      std::printf(
          "[arisrv] aoi %s: pairs inner %zu middle %zu outer %zu | pushes %llu (%llu entries) | "
          "media full %llu thumb %llu dropped %llu | state filtered %llu | relay withheld grpc "
          "%llu ws %llu | media gated grpc %llu ws %llu, stalled %llu, backlog %llu | "
          "admissions held %llu (timed out %llu) | journal %zu\n",
          aoiMode.c_str(), st.inner, st.middle, st.outer,
          static_cast<unsigned long long>(st.pushes),
          static_cast<unsigned long long>(st.push_entries),
          static_cast<unsigned long long>(st.media_full),
          static_cast<unsigned long long>(st.media_thumb),
          static_cast<unsigned long long>(st.media_dropped),
          static_cast<unsigned long long>(st.state_filtered),
          static_cast<unsigned long long>(state_tp.total_relay_withheld()), ws_withheld,
          static_cast<unsigned long long>(state_tp.total_media_gated()), ws_gated,
          static_cast<unsigned long long>(state_tp.total_media_stall_dropped()), ws_backlog, held,
          held_timeouts, shard.journal().size());
      const auto cs = chat->take_stats();
      std::printf(
          "[arisrv] chat: %llu post(s) (%llu direct, %llu bridged) | %llu page(s) | %llu refused "
          "| %llu dropped | %llu push(es) | %llu heard by the program\n",
          static_cast<unsigned long long>(cs.posts), static_cast<unsigned long long>(cs.dms),
          static_cast<unsigned long long>(cs.bridged), static_cast<unsigned long long>(cs.pages),
          static_cast<unsigned long long>(cs.refused), static_cast<unsigned long long>(cs.dropped),
          static_cast<unsigned long long>(cs.pushes), static_cast<unsigned long long>(cs.heard));
      const auto ps = pose_relay.take_stats();
      std::printf(
          "[arisrv] poses: %llu snapshot(s) (%llu on pose lanes, %llu acks), %llu entries, "
          "%llu unsent, entities %llu in / %llu out of interest |",
          static_cast<unsigned long long>(ps.snapshots), static_cast<unsigned long long>(ps.lane),
          static_cast<unsigned long long>(ps.acks), static_cast<unsigned long long>(ps.entries),
          static_cast<unsigned long long>(ps.unsent), static_cast<unsigned long long>(ps.entity_in),
          static_cast<unsigned long long>(ps.entity_out));
      for (const auto &p : cvc::ariadne::conference::room_roster(app, room))
        std::printf(" %s %u Hz", p.pid.c_str(),
                    60u / std::max(1u, pose_relay.interval_steps(p.pid)));
      std::printf("\n");
      std::fflush(stdout);
    }
    const std::size_t n = relay.stream_count();
    const bool heartbeat = (n > 0 && ++ticks % 25 == 0); // ~every 5s while gRPC media is live
    if (n != last || heartbeat) {
      last = n;
      std::printf("[arisrv] relaying %zu stream(s); %llu frames forwarded\n", n,
                  static_cast<unsigned long long>(relay.frames_forwarded()));
      std::fflush(stdout);
    }
    // Media heartbeat (~every 5s while anyone is connected). Conference media rides the control
    // channels (WS MediaFrame + gRPC MediaFrame), fanned by the media_router — NOT in the gRPC
    // `relay` stream stats above. Report the router total plus per-plane conns/recv/fanned so a
    // quiet relay is distinguishable from a stuck one, and so WS<->gRPC interop is visible (a frame
    // received on one plane is fanned on BOTH).
    if (++mediaticks % 25 == 0) {
      const std::uint64_t routed = mrouter.total_routed();
      std::size_t wsc = 0;
      std::uint64_t wsr = 0, wsf = 0;
#if CVC_ENABLE_WS
      wsc = ws_tp.connection_count();
      wsr = ws_tp.total_media_received();
      wsf = ws_tp.total_media_forwarded();
#endif
      const std::size_t gc = state_tp.connection_count();
      const std::uint64_t gr = state_tp.total_media_received();
      const std::uint64_t gf = state_tp.total_media_forwarded();
      if (wsc + gc > 0 || routed != lastRouted) {
        lastRouted = routed;
        std::printf("[arisrv] media: routed %llu | ws %zu conn recv %llu fan %llu | grpc %zu conn "
                    "recv %llu "
                    "fan %llu\n",
                    static_cast<unsigned long long>(routed), wsc,
                    static_cast<unsigned long long>(wsr), static_cast<unsigned long long>(wsf), gc,
                    static_cast<unsigned long long>(gr), static_cast<unsigned long long>(gf));
        std::fflush(stdout);
      }
    }
    // The rest of this pass's room steps (the first ran above): advance the holon and fan its
    // poses between the loop's slower housekeeping.
    for (int i = 1; i < kRoomSubsteps && relay_running(); ++i) {
      wait_room_step();
      timed_room_step();
    }
    wait_room_step();
  }
#ifndef _WIN32
  if (hupThread.joinable()) {
    hupStop.store(true);
    pthread_kill(hupThread.native_handle(), SIGHUP); // its sigwait takes it, and it ends
    hupThread.join();
  }
#endif
#ifdef CVC_ARIADNE_PYTHON
  // The program has ended (or is hung): what it wrote last goes out now, while the transports
  // still run.
  bool scriptHung = false;
  if (scriptThread.joinable()) {
    if (scriptLink.finished()) {
      scriptThread.join();
      scriptWrites += scriptLink.apply(app.root(), 0).writes;
      call_step(); // its last replies, and the calls that came as it stopped answered
      room_step();
      std::printf("[arisrvx] the python program ended (status %d): %zu write(s) applied\n",
                  scriptLink.status(), scriptWrites);
    } else {
      scriptHung = true;
    }
    std::fflush(stdout);
  }
#endif

  {
    const cvc::ariadne::ProcHostStatus procStatus = cvc::ariadne::proc_host_status(app);
    std::string ran =
        procStatus.enabled ? ", " + cvc::ariadne::proc_starts_line(procStatus) : std::string();
    if (docOutput && docOutput->dropped() > 0)
      ran += ", " + std::to_string(docOutput->dropped()) + " of the document's lines dropped";
    std::printf("[arisrv] shutting down (relayed %zu stream(s), %llu frames forwarded%s)\n",
                relay.stream_count(), static_cast<unsigned long long>(relay.frames_forwarded()),
                ran.c_str());
    std::fflush(stdout);
    for (const std::string &w : procWarnings) // once more, where an operator reads last
      std::fprintf(stderr, "[arisrv] %s\n", w.c_str());
  }
  save_clients(clients_now(), true); // the names and last seen as of now
  // The AOI first, while the transports still run: it clears the media gates and the registry
  // filters it installed. Chat too: it unsubscribes from the shard's message bus.
  aoi_relay.reset();
  chat.reset();
  calls.reset();
  if (serverDoc)
    serverDoc->set_client_limits(nullptr); // it reads `clients`, which goes before the document
  relay.stop();
  media_tp.stop();
#if CVC_ENABLE_WS
  // Drop the bridge cross-pointers before stopping, so an in-flight inbound frame cannot forward
  // onto a transport that is being torn down.
  state_tp.set_bridge(nullptr);
  ws_tp.set_bridge(nullptr);
  ws_tp.unregister_shard(&shard);
  ws_tp.stop();
#endif
  state_tp.unregister_shard(&shard);
  state_tp.stop();
  shard.detach();
  int status = docFailed ? 1 : serverDoc && serverDoc->should_close() ? serverDoc->exit_code() : 0;
#ifdef CVC_ARIADNE_PYTHON
  if (status == 0 && (!pythonScript.empty() || docPython))
    status = scriptLink.status();
  if (scriptHung) { // its thread still holds the interpreter, which may not be finalized under it
    std::fflush(stdout);
    std::fflush(stderr);
    std::_Exit(status ? status : 1);
  }
#endif
  return status;
}
