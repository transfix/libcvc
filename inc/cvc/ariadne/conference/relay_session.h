/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_CONFERENCE_RELAY_SESSION_H__
#define __CVC_ARIADNE_CONFERENCE_RELAY_SESSION_H__

// A host joins a relay as a client (docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md §6.5.7, S2): ari,
// arigl (in a window, in a terminal and in a browser page) and the x hosts, from a document's
// relay: block or the host's --relay URL. Joined, the document may
// call the relay's functions with (room-call ...) (room_calls.h), and the namespaces it subscribes
// to are mirrored into its tree, read-only.
//
//   relay:
//     url: grpcs://example.com:7700   # grpc://, grpcs:// (TLS), or ws:// (plain WebSocket)
//     room: ops                       # the relay's --room (default standup)
//     token: env:OPS_ROOM_TOKEN       # env:NAME, file:PATH, or credential:NAME / oidc:NAME
//     password: env:OPS_GUEST_PW      # or the relay's guest password (env:NAME, file:PATH), sent
//                                     # as its hash (guest_password_bearer); not with token:
//     ca: certs/ops-ca.pem            # grpcs://: the CA the relay's certificate chains to
//                                     # (default: gRPC's roots, a public CA)
//     subscribe: [cyprov]             # published namespaces to mirror
//     optional: true                  # the document runs without the relay (default false)
//     entities: true                  # the host draws the room's entities (default false)
//
// Without optional:, a block that names no URL (and no --relay), or a relay that can't be joined
// at the load, fails the load. With it, the document runs without a relay: room-call raises
// unavailable, as after a lost one, and relay.status says why ("none" for no URL; "unreachable:
// could not reach grpc://..." for a relay that did not answer, which is dialed again from the
// frames, after 1 s and then twice as long each time up to 30 s, until it joins).
//
// The token is never in the document itself:
//   env:NAME, file:PATH       read once, at the load; the join happens then, and fails the load
//                             when it can't.
//   credential:NAME           the host's credential NAME (net_host.h, cvc/net/credentials.h), read
//   oidc:NAME                 at every join: oidc:NAME is the credential an (oidc-sign-in ...)
//                             keeps (oidc_host.h), refreshed by its sign-in before it expires.
//                             The credential must be bound to the relay's origin by a policy line
//                             (credential NAME https://host:port for grpcs:// or wss://, http://
//                             for grpc:// or ws://), and that origin allowed. The join waits until
//                             the credential holds a token (a sign-in that has yet to happen);
//                             until it has joined, room-call answers unavailable.
//
// Once joined, a connection the relay closes (it restarted, host.disconnect, a network drop) is
// dialed again, after 1 s and then twice as long each time up to 30 s, with the token read again
// (a credential's renewed first when the relay refused the last one). Meanwhile room-call answers
// unavailable. The participant keeps its node id, so its bound writes are its own again.
//
// The document sees where the session stands under its root: relay.status ("joined", "dialing",
// "waiting for credential NAME (...)", "lost; dialing again (...)", an optional block's "none" or
// "unreachable: ...") and relay.joins (1 after the first join, 2 after a reconnect, ...), written
// at the load, before its init: runs, and then as they change.
//
// Paths are relative to the document's directory. A subscribed namespace lands at its own path
// in the app's tree (cyprov.*) and is linked read-only at the same path under the document's root,
// so a widget binds `cyprov.projects` as it binds any of the document's state. Natively, wss://
// is the WebSocket over libcurl's TLS (state_transport_ws), the relay's certificate verified as
// an https:// request's is: the system's roots, or ca_pem's CA alone, and the URL's host against
// it; a TLS failure is a join that could not reach the relay, saying why ("could not reach
// wss://...: the relay's certificate failed verification: ..."). A build without it refuses
// wss://, saying so. In a browser page (arigl-web), the page's own WebSocket dials ws:// and
// wss:// (TLS is the browser's), and no join waits: the page's event loop opens the socket, so
// every join, a token's too, is begun at the load and made from the frames (relay.status says
// how it goes).
//
// With entities: true (ARIADNE.md 9.8.3), a host that draws (arigl in a window) shows the room's
// entities, its vehicles, as a conference client does, without joining the room: the session
// watches them (play_entities: its participant's watch.entities leaf, room_watch, so the relay
// sends it their poses and no one sees it in the roster), and the host draws what entities()
// plays out. Only the document's own relay: block draws them: a mounted application's that asks
// joins without them and says so. A host that draws nothing says so and ignores it.

#include <chrono>
#include <cstdint>
#include <cvc/ariadne/conference/call_e2ee.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
class state_cluster_shard;
namespace ariadne {
class AppRuntime;
class entity_playout;
struct HostOptions;
struct Value;
namespace conference {

struct relay_join {
  std::string url; // grpc://host:port, grpcs://host:port, ws://host:port[/path] or wss://...
  std::string room = "standup"; // the relay's --room
  std::string token;            // the token (env:, file:), "" for none
  std::string credential;       // or the host's credential that holds it (credential:, oidc:)
  std::string ca_pem; // grpcs://, wss://: the CA, "" for gRPC's roots or the system's (wss://)
  std::vector<std::string> subscribe; // published namespaces to mirror
  std::string name = "ari";           // the participant's node id is this plus a random suffix
  bool optional = false; // optional: true: the document runs without the relay (see above)
  bool entities = false; // entities: true: the host draws the room's entities (see above)
};

// A relay: block into `out`, its paths relative to the document at `doc_path`: "" or the problem.
// An optional block may name no URL, and `out.url` is then left as it was.
std::string relay_join_from_block(const Value &block, const std::string &doc_path, relay_join &out);

// The origin a relay URL's credential is bound to: https://host:port for grpcs:// and wss://,
// http://host:port for grpc:// and ws://. "" for a URL that is none of them.
std::string relay_credential_origin(const std::string &url);

class room_media_client;

class relay_session {
public:
  explicit relay_session(cvc::app &app);
  ~relay_session(); // leaves the relay
  relay_session(const relay_session &) = delete;
  relay_session &operator=(const relay_session &) = delete;

  // Dial the relay and wait, at most `timeout`, until it has admitted this host (its room's tree
  // has arrived). Then (room-call ...) reaches it and the subscriptions are mirrored. "" or why
  // not. Joined, pump() keeps the session: a lost connection is dialed again. An optional join
  // (relay_join::optional) the relay did not admit says why too, but stays started(): pump() dials
  // it again, as a lost one, and status() is "unreachable: <why>" until it joins.
  std::string join(const relay_join &j, std::chrono::milliseconds timeout);
  // Join from pump() instead: as soon as the token is there (a credential's), on a thread of its
  // own, and again whenever the connection is lost. "" or what is wrong with `j` (its URL).
  std::string begin(const relay_join &j);
  // Each frame: send this host's own writes (its participant subtree) to the relay; notice a lost
  // connection; take a finished dial; play the entities out (play_entities). Then show_status().
  void pump();
  // Write where it stands (status() without the countdown, and joins()) to set_status_path's
  // place and each scope's (add_scope), as they change: at the load too, so a document's init:
  // finds relay.status set.
  void show_status();
  // Link the subscribed namespaces under `prefix` (the document's root), read-only.
  void link_subscriptions(const std::string &prefix);

  // Mounted applications (transfix/libcvc#1683; attach_relay's pool). With `app_wide` false, the
  // session's room-call client is not the app's, only its applications' (a session of its own for
  // one of them). Before begin() or join().
  void set_app_wide(bool app_wide);
  // The application at `scope` uses this session: its relay.status and relay.joins go to
  // <scope>.relay, its programs' room-call goes through it (unavailable while it is not joined),
  // and `subscribe` is linked read-only under `scope`. A namespace the session does not mirror yet
  // is added to it, and a joined session dials again for it (its calls in flight end unavailable).
  void add_scope(const std::string &scope, const std::vector<std::string> &subscribe);
  void remove_scope(const std::string &scope); // ... no longer (it closed)
  std::size_t scopes() const;
  // One connection only (a call's link, docs/roadmap/ARIADNE_CALLS.md §3.1: its token is good for
  // one): once it is refused or lost the session is ended, with the relay's reason when it gave one
  // (refusal()), and never dials again. Before begin() or join().
  void set_once(bool once);
  bool ended() const;
  // A call's link (docs/roadmap/ARIADNE_CALLS.md §4, CR3): its media is end-to-end encrypted. Once
  // joined, the session makes a call_e2ee from OPTS (its pid and device signer are the session's),
  // and seals every frame it sends and opens every frame it takes through it. Without one (it
  // could not be made, or is not made yet) nothing is sent and the relay's frames are dropped: a
  // call's media never goes in the clear. Before begin().
  void set_call_e2ee(call_e2ee::options opts);
  // What the relay said as it closed or refused this session's connection (state_transport::
  // refusal(): a call's "expired", "full" or "refused"), "" when it said nothing.
  std::string refusal() const;
  // The join's room (relay_join::room), and the shard this session replicates the room through:
  // null before begin() or join(). Its transport is the live link's, while it is joined.
  const std::string &room() const;
  cvc::state_cluster_shard *shard() const;
  // Take the room's tree again: the host has removed its copy (conf.rooms.<room>), which the
  // relay cannot see, and the relay sends a link the whole tree only as it opens. A joined session
  // (or one whose dial has heard the relay) dials again at its next step(), and the relay's
  // snapshot on the new link brings the room back whole; as after a lost link, its room-calls
  // fail and its media and entities start again. One not joined gets it with its next join. WHY
  // is logged. Frame thread.
  void refetch_room(const std::string &why);
  // Send only this host's participant subtree (the client invariant a relay's bound writes keep):
  // for an app with more than one session, whose shards all watch conf. Before or after begin() or
  // join().
  void own_writes_only();
  // Take only its room (conf.rooms.<room>) and its subscriptions from the relay, not all of conf:
  // for an app with sessions to more than one relay, so none writes another's room. Before or
  // after begin() or join().
  void own_room_only();
  // A dial is under way (its thread may still be waiting for the relay): destroying the session
  // now waits for it.
  bool dialing() const;
  // A credential's token from the credential store of the principal `scope` runs as (an
  // application's own: principal.h), in place of the host's.
  void set_scope_token_source(const std::string &scope);

  bool joined() const;
  bool started() const; // join() succeeded or begin() was called

  // This session's audio and video (room_media.h, ARIADNE_CALLS.md §3.2), under BASE (the link's
  // state: <scope>.relays.<h>, or <scope>.relay). Made the first time it is asked for: until then
  // the relay's media frames are dropped, as before CR2b, and from then on they are taken in, and
  // what it publishes is sent while the session is joined. Null before begin() or join(), or for a
  // session whose room is not known. Any thread; its steps run in the frames (step()).
  std::shared_ptr<room_media_client> media(const std::string &base);
  std::shared_ptr<room_media_client> media_if_made() const;

  // Whether the join asked for the room's entities (relay_join::entities): false before begin()
  // or join().
  bool entities_asked() const;
  // Watch the room's entities from now on: on each join (a reconnect's too), once the room's tree
  // has come, the session writes its watch leaf (room_watch), and writes it again whenever the
  // tree loses it (the relay removed the node); the relay's pose snapshots are played out into
  // entities(). Until it is called they are dropped, as the media's frames are until media(). A
  // second call does nothing. Frame thread.
  void play_entities();
  // The room's entities as played out: null before play_entities(), and while the session is not
  // joined (a lost link takes them away; the next join starts afresh). Pumped in the frames
  // (pump()). Valid until the next pump(), which builds it again when the room's clock moves.
  // Frame thread.
  const entity_playout *entities() const;
  // What the session is doing: "joined", "waiting for credential relaytok", "dialing",
  // "lost; dialing again in 4 s (refused: unauthenticated...)", for an optional join not made yet
  // "unreachable: could not reach grpc://h:7700; dialing again in 2 s", and once ended (set_once)
  // "ended" or "ended (full)".
  std::string status() const;
  // Joins since it started: 1 after the first, 2 after a reconnect, ...
  std::uint64_t joins() const;
  const std::string &pid() const;
  // "grpcs://host:7700 (room ops) as ari_k3x9qa, mirroring cyprov".
  std::string describe() const;

  // Where a credential's token comes from (the host's credential store, by default): the token
  // credential `name` sends to `origin`, renewed first when `rejected` (the token the relay last
  // refused) is set or it is expiring; "" with `why` when there is none. Called on the dialing
  // thread.
  using token_source = std::function<std::string(const std::string &name, const std::string &origin,
                                                 const std::string &rejected, std::string &why)>;
  void set_token_source(token_source source);
  // Write status() and joins() to `<path>.status` and `<path>.joins` in the app's tree as they
  // change (pump()); "" writes nothing.
  void set_status_path(std::string path);

private:
  void step(); // pump() without the status
  std::string status_shown() const; // status(), with no countdown (it changes less often)
  void write_status(const std::string &path, const std::string &shown);
  struct link;
  struct impl;
  std::shared_ptr<impl> _impl;
};

// The relay: block on `app`, kept for the host's load hook (LoadResult::extras). Idempotent.
void register_relay_block(cvc::app &app);

// A host's join, as ari and the x hosts make it: a load hook on `rt` that joins the relay before
// the document's requires: is checked and its init: runs: the document's relay: block, with what
// `cli` sets over it (--relay's URL, room, CA, token and credential; its empty fields set nothing),
// or `cli` alone for a document with no block. With a token, a join that fails fails the load;
// with a credential, the join is begun and happens when the credential holds a token. An optional
// block (relay_join::optional) never fails the load for want of its relay: with no URL the
// document runs without one (relay.status "none"), and a join that fails is dialed again from
// the frames. relay.status is written before init: runs. Each frame pumps the session, which
// dials a lost connection again. What happens is told to `note`. Returns the session (not joined
// until a document loads).
//
// Mounted applications (transfix/libcvc#1683, ARIADNE.md §9.8.3): a mount hook on `rt` joins each
// mounts: entry's relay: block as it opens, before its init:, and leaves it as it closes. Who it
// joins as is its principal's (principal.h, ARIADNE_SHELL.md 4.12):
//   - a `local` application's block is read as the document's is, `cli` over it. It shares a
//     connection (the document's, or another application's) whose URL, room, CA, token and
//     credential are its own and whose principal's network (net_policy, credential_store) is the
//     same; else it gets one of its own.
//   - a sandboxed one (file:, remote:) gets a connection of its own, never the host's flags: its
//     URL's origin must be one its principal's network allows, and its token is a credential of
//     its own principal's (credential:NAME, oidc:NAME) or none; env:, file: and password: refuse
//     the mount.
// Its subscriptions are linked under its scope, relay.status and relay.joins written there (before
// its init:; "none" for an optional block with no URL), and its programs' room-call goes through
// its connection (room_call_client::for_scope). Its block's entities: is ignored (only the
// document's session is drawn), with a note.
std::shared_ptr<relay_session> attach_relay(cvc::app &app, AppRuntime &rt, relay_join cli,
                                            std::function<void(const std::string &)> note = {});

// The relay: session SCOPE holds alone (ARIADNE_CALLS.md §3.2): the document's own, or a mounted
// application's that no other shares; null for an application on the document's session or
// sharing one, and before attach_relay. What `link: "relay"` names.
std::shared_ptr<relay_session> relay_held_by(cvc::app &app, const std::string &scope);

// The join a host's flags ask for (host_cli.h): --relay URL, --relay-room, --relay-ca and
// --relay-credential over the document's relay: block, and with --relay the room token in
// CVC_ARIADNE_ROOM_TOKEN. `name` begins the participant's node id. With `join` false (`check`),
// the block is read but nothing is joined. Attached to `rt` as attach_relay does; null, with
// `error` set, when the flags are wrong.
std::shared_ptr<relay_session>
attach_host_relay(cvc::app &app, AppRuntime &rt, const HostOptions &o, const std::string &name,
                  bool join, std::string &error,
                  std::function<void(const std::string &)> note = {});

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif
