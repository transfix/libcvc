/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Compiled only with CVC_ENABLE_GRPC (CMake gates it): the media verbs wrap stream_bridge, which is
// itself grpc-gated. See room_media_intrinsics.h.

#include <chrono>
#include <cstdlib>                                        // std::atoi / std::strtoull
#include <cvc/ariadne/ariadne.h>                          // register_action_intrinsics
#include <cvc/ariadne/conference/room_intrinsics.h>       // room_participant_path
#include <cvc/ariadne/conference/room_media_intrinsics.h> // this
#include <cvc/ariadne/stream/stream.h>
#include <cvc/ariadne/stream/stream_bridge.h>
#include <cvc/ariadne/stream/stream_relay.h> // room_relay_tick (SFU server-side fan-out)
#include <cvc/ariadne/stream_intrinsics.h>   // document_stream / own_document_stream
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h> // default_for / local_node_id (the publisher's pid)
#include <cvc/state/state_exec/async_host.h> // ictx.host->parking_scheduler(): the caller's group
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/types.h>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace se = cvc::state_exec;
namespace sx = cvc::ariadne::stream;

namespace cvc {
namespace ariadne {
namespace conference {

namespace {

// <participant>.streams.<kind> — the descriptor subtree a publisher advertises and a subscriber
// reads. One more level down are the leaf fields written/read below.
std::string stream_desc_path(const std::string &room, const std::string &pid,
                             const std::string &kind) {
  const std::string sep = cvc::state::SEPARATOR;
  return room_participant_path(room, pid) + sep + "streams" + sep + kind;
}
std::string field(const std::string &base, const char *leaf) {
  return base + cvc::state::SEPARATOR + leaf;
}

// touch-before-write replicated set (the stream.cpp idiom; see room_intrinsics.cpp), pinned as that
// is.
void set_replicated(cvc::app &app, const std::string &path, const std::string &val) {
  cvc::pin_vector chain;
  const cvc::state::state_ptr n = app.root().sharedChild(path, &chain);
  n->touch();
  n->value(val);
}
// Pinned: a connection's thread may be applying a peer's deletes.
std::string read_str(cvc::app &app, const std::string &path) {
  const cvc::state::state_ptr n = app.root().findDescendantShared(path);
  return n ? n->value() : std::string();
}
int read_int(cvc::app &app, const std::string &path) {
  const std::string s = read_str(app, path);
  return s.empty() ? 0 : std::atoi(s.c_str());
}

// Rebuild the stream_params a proxy/relay opens from a published descriptor at <base>: the same
// (scope, id, format) so the opened stream's token matches the publisher's (what the pull/relay
// routes on). The caller sets subscriber_depth (8 for a player; the relay leaves the default).
sx::stream_params read_descriptor_params(cvc::app &app, const std::string &base) {
  sx::stream_params p;
  p.id = read_str(app, field(base, "id"));
  p.root_path = read_str(app, field(base, "scope"));
  p.format.codec = read_str(app, field(base, "codec"));
  p.format.kind = static_cast<sx::frame_kind>(read_int(app, field(base, "fkind")));
  p.format.w = read_int(app, field(base, "w"));
  p.format.h = read_int(app, field(base, "h"));
  p.format.stride = read_int(app, field(base, "stride"));
  p.format.sample_rate = read_int(app, field(base, "rate"));
  p.format.channels = read_int(app, field(base, "ch"));
  const std::string b = read_str(app, field(base, "bytes"));
  p.format.bytes = b.empty() ? 0u : static_cast<std::size_t>(std::strtoull(b.c_str(), nullptr, 10));
  return p;
}

// ── small value_t helpers (same shapes as room_intrinsics / stream_intrinsics) ──
const se::value_t *dict_get(const std::vector<std::pair<std::string, se::value_t>> &d,
                            const std::string &k) {
  for (const auto &kv : d)
    if (kv.first == k)
      return &kv.second;
  return nullptr;
}
std::string get_str(const se::value_t *v, const std::string &def = std::string()) {
  if (v)
    if (const std::string *s = std::get_if<std::string>(&v->v))
      return *s;
  return def;
}
se::value_t err(const std::string &msg) {
  return se::make_dict({{"ok", se::value_t(false)}, {"error", se::value_t(msg)}});
}
// The room id from a (room-join) handle dict (its "room" field) OR a bare room-id string — so a
// .ari can pass (state-get "...") directly, without persisting the handle dict across program-lane
// ticks.
std::string room_id_of(const se::value_t &v) {
  if (const std::string *s = std::get_if<std::string>(&v.v))
    return *s;
  if (const se::dict_ptr *dp = std::get_if<se::dict_ptr>(&v.v))
    if (*dp)
      return get_str(dict_get(**dp, "room"));
  return std::string();
}

} // namespace

bool room_publish(cvc::app &app, sx::stream_bridge &bridge, const std::string &local_endpoint,
                  const std::string &room_id, const std::string &pid, const std::string &kind,
                  sx::stream &local, const std::string &relay_endpoint) {
  if (room_id.empty() || pid.empty() || kind.empty())
    return false;
  const bool sfu = !relay_endpoint.empty();
  // SFU: push the stream to the relay (the server fans it out to subscribers), and advertise the
  // RELAY as the source so subscribers pull the relayed copy through the server (NAT-safe). MESH:
  // publish on our own bridge for peers to pull directly, advertising our own endpoint.
  if (sfu)
    bridge.serve(local, relay_endpoint);
  else
    bridge.serve_port(local);
  const std::string base = stream_desc_path(room_id, pid, kind);
  const sx::format_desc &f = local.format();
  set_replicated(app, field(base, "endpoint"), sfu ? relay_endpoint : local_endpoint);
  set_replicated(app, field(base, "token"), local.token());
  set_replicated(app, field(base, "id"), local.id());
  set_replicated(app, field(base, "scope"), local.scope());
  set_replicated(app, field(base, "codec"), f.codec);
  set_replicated(app, field(base, "fkind"), std::to_string(static_cast<int>(f.kind)));
  set_replicated(app, field(base, "w"), std::to_string(f.w));
  set_replicated(app, field(base, "h"), std::to_string(f.h));
  set_replicated(app, field(base, "stride"), std::to_string(f.stride));
  set_replicated(app, field(base, "rate"), std::to_string(f.sample_rate));
  set_replicated(app, field(base, "ch"), std::to_string(f.channels));
  set_replicated(app, field(base, "bytes"),
                 std::to_string(static_cast<unsigned long long>(f.bytes)));
  // Readiness: a subscriber pulls only once the SERVING side is actually up. In mesh the publisher
  // serves immediately (serve_port above), so announce ready now. In SFU the RELAY serves, so the
  // publisher does NOT mark ready here — room_relay_tick does, once the relay has wired ingest +
  // egress. That closes the race where the descriptor (hence the relay endpoint) is visible a few
  // hundred ms before the relay has registered the stream, so an early pull would find no egress
  // and silently fall back to a dead sink (pull_from succeeds on the open send alone).
  if (!sfu)
    set_replicated(app, field(base, "ready"), "1");
  return true;
}

namespace {
// room_subscribe, with the proxy's events posted to `sched` (null: group 0, the app's).
std::unique_ptr<sx::stream> subscribe_on(cvc::app &app, sx::stream_bridge &bridge,
                                         const std::string &room_id, const std::string &target_pid,
                                         const std::string &kind, se::async_scheduler *sched) {
  const std::string base = stream_desc_path(room_id, target_pid, kind);
  const std::string endpoint = read_str(app, field(base, "endpoint"));
  const std::string id = read_str(app, field(base, "id"));
  // "ready" flips to "1" only when the serving side is up: the publisher itself in mesh, or the
  // relay (once ingest + egress are wired) in SFU. Gating the pull on it closes the SFU race where
  // the relay endpoint is visible a few hundred ms before the relay has registered the stream, so
  // an early pull would hit no egress, fall back to a sink, and never deliver a frame.
  if (endpoint.empty() || id.empty() || read_str(app, field(base, "ready")) != "1")
    return nullptr; // not published, not replicated here yet, or the serving side isn't ready

  // Rebuild the publisher's (scope, id, format) so the proxy's token matches it (what pull routes
  // on).
  sx::stream_params p = read_descriptor_params(app, base);
  p.subscriber_depth = 8; // room for a downstream ring subscription (player / widget)
  p.scheduler = sched;
  std::unique_ptr<sx::stream> proxy = sx::stream::open(app, p);
  if (!proxy)
    return nullptr; // unsized/duplicate
  if (!bridge.pull_from(endpoint, *proxy, std::chrono::milliseconds(3000))) {
    proxy->close();
    return nullptr;
  }
  return proxy;
}
} // namespace

std::unique_ptr<sx::stream> room_subscribe(cvc::app &app, sx::stream_bridge &bridge,
                                           const std::string &room_id,
                                           const std::string &target_pid, const std::string &kind) {
  return subscribe_on(app, bridge, room_id, target_pid, kind, nullptr);
}

void room_relay_tick(cvc::app &app, const std::string &room_id, sx::stream_relay &relay,
                     std::set<std::string> &relayed) {
  // For each PRESENT participant, scan its advertised streams and open an SFU relay for any we are
  // not relaying yet. relay() ingests the publisher's pushed frames (receive_into on the stream's
  // token) and serve_port()s them for subscribers to pull — both over the server's own transport.
  for (const room_participant &part : room_roster(app, room_id)) {
    const std::string streams_path =
        room_participant_path(room_id, part.pid) + cvc::state::SEPARATOR + "streams";
    // Pinned: a client may delete its own streams, on its connection's thread.
    const cvc::state::state_ptr streams = app.root().findDescendantShared(streams_path);
    if (!streams)
      continue;
    const std::string sprefix = streams_path + cvc::state::SEPARATOR;
    for (const std::string &kind : streams->childNames()) {
      const std::string sfull = sprefix + kind;
      const std::string key = part.pid + "/" + kind;
      if (relayed.count(key))
        continue;
      sx::stream_params p = read_descriptor_params(app, sfull); // base path == the descriptor node
      if (p.id.empty() || p.format.frame_bytes() == 0)
        continue;             // not fully published / replicated here yet — retry next tick
      p.subscriber_depth = 8; // room for each subscriber's server-push ring
      p.expected_subscribers = 4;
      if (!relay.relay(p).empty()) {
        relayed.insert(key);
        // The relay now ingests this publisher's frames AND serves them to subscribers. Announce
        // readiness on the (replicated) descriptor so a subscriber — which pulls the RELAY, not the
        // publisher — starts pulling only now, never in the window before this tick wired the
        // stream (a pull then would silently attach to a dead sink). The server pump_all()s each
        // loop.
        set_replicated(app, field(sfull, "ready"), "1");
      }
    }
  }
}

void register_room_media_intrinsics(cvc::app &app, sx::stream_bridge &bridge,
                                    const std::string &local_endpoint,
                                    const std::string &relay_endpoint) {
  register_action_intrinsics(
      app,
      [&app, &bridge, local_endpoint, relay_endpoint](std::shared_ptr<se::environment> env,
                                                      se::intrinsics_context &ictx) {
        se::document_scope *doc = ictx.document;
        const std::string scope = ictx.root_path; // whose a subscribed proxy is (SH17d-7c)
        // The calling program's group, where a subscribed proxy posts its events (td 4.9); null
        // (an inline host): group 0. The host-side bridge and relay streams stay on group 0.
        se::async_scheduler *group = ictx.host ? ictx.host->parking_scheduler() : nullptr;

        // (room-publish ROOM {kind token}) -> { ok kind token }.
        se::builtins::register_fn(
            env, "room-publish",
            [&app, &bridge, local_endpoint, relay_endpoint,
             doc](std::span<const se::value_t> args) -> se::value_t {
              if (!doc)
                return err("room-publish: no document scope");
              if (args.size() < 2)
                return err("room-publish: (room-publish ROOM {kind token})");
              const std::string room_id = room_id_of(args[0]);
              if (room_id.empty())
                return err("room-publish: ROOM must be a room-join handle or a room-id");
              // The publisher is always THIS node, so derive the pid from the cluster shard (as
              // room-join does), not from the handle — publish works with a bare room-id too.
              std::string pid = "local";
              if (auto *shard = cvc::state_cluster_shard::default_for(app))
                if (!shard->local_node_id().empty())
                  pid = shard->local_node_id();
              const se::dict_ptr *dp = std::get_if<se::dict_ptr>(&args[1].v);
              if (!dp || !*dp)
                return err("room-publish: second argument must be a { kind token } dict");
              const std::string kind = get_str(dict_get(**dp, "kind"));
              const std::string token = get_str(dict_get(**dp, "token"));
              if (kind.empty() || token.empty())
                return err("room-publish: 'kind' and 'token' are required");
              sx::stream *local = document_stream(doc, token);
              if (!local)
                return err("room-publish: no open stream for that token (stream-open it first)");
              room_publish(app, bridge, local_endpoint, room_id, pid, kind, *local, relay_endpoint);
              return se::make_dict({
                  {"ok", se::value_t(true)},
                  {"kind", se::value_t(kind)},
                  {"token", se::value_t(token)},
              });
            });

        // (room-subscribe ROOM PID KIND) -> { ok token pid kind }.
        se::builtins::register_fn(
            env, "room-subscribe",
            [&app, &bridge, doc, group, scope](std::span<const se::value_t> args) -> se::value_t {
              if (!doc)
                return err("room-subscribe: no document scope");
              if (args.size() < 3)
                return err("room-subscribe: (room-subscribe ROOM PID KIND)");
              const std::string room_id = room_id_of(args[0]);
              const std::string target_pid = get_str(&args[1]);
              const std::string kind = get_str(&args[2]);
              if (room_id.empty() || target_pid.empty() || kind.empty())
                return err("room-subscribe: ROOM handle, PID and KIND are required");
              std::unique_ptr<sx::stream> proxy =
                  subscribe_on(app, bridge, room_id, target_pid, kind, group);
              if (!proxy)
                return err("room-subscribe: no such published stream (or the pull failed)");
              // Hand the proxy to the document so stream-play-audio / a stream_view can consume it.
              const std::string token = own_document_stream(doc, std::move(proxy), scope);
              return se::make_dict({
                  {"ok", se::value_t(true)},
                  {"token", se::value_t(token)},
                  {"pid", se::value_t(target_pid)},
                  {"kind", se::value_t(kind)},
              });
            });
      },
      // host_proxied (S1-Q7): the verbs write the app-global room tree raw and drive the bridge,
      // so in an `any` group they run on the host thread. The body reads only the context and
      // binds natives into the new env, so a spawned child may run it on a worker.
      se::provider_affinity::host_proxied);
}

} // namespace conference
} // namespace ariadne
} // namespace cvc
