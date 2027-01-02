// relay_session.cpp — see the header: a host joins a relay as a client.

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/conference/relay_links.h>
#include <cvc/ariadne/conference/relay_session.h>
#include <cvc/ariadne/conference/room_calls.h>
#include <cvc/ariadne/conference/room_intrinsics.h> // room_participant_path, room_watch
#include <cvc/ariadne/conference/room_media.h>
#include <cvc/ariadne/conference/room_net.h> // read_participant_device_key: a stream's peer
#include <cvc/ariadne/conference/room_streams.h>
#include <cvc/ariadne/holon_sync.h>     // entity_playout, apply_pose_snapshot: the room's entities
#include <cvc/ariadne/host_cli.h>       // HostOptions: a host's --relay flags
#include <cvc/ariadne/loader.h>         // register_ari_block, LoadResult
#include <cvc/ariadne/net_host.h>       // net_host_access: the host's credentials
#include <cvc/ariadne/net_intrinsics.h> // NetAccess
#include <cvc/ariadne/principal.h>      // scope_principal: who a mounted application runs as
#include <cvc/ariadne/value.h>
#include <cvc/core/app.h>
#include <cvc/core/server_clock.h> // the relay's time, for the tray clock's tooltip
#include <cvc/net/credentials.h>   // CredentialStore, CredentialRenewer
#include <cvc/net/net_policy.h>    // parse_origin
#include <cvc/state/state.h>
#include <cvc/state/state_call_gate.h> // kCallBearerPrefix: a call's token
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_device_key.h> // load_device_seed, state_device_signer
#include <cvc/state/state_identity.h>   // default_device_id, scoped_device_id, valid_bearer_token
#include <cvc/state/state_transport.h>  // stream_frame_fn, send_stream_frame
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>
#ifdef CVC_ENABLE_GRPC
#include <cvc/state/state_transport_grpc.h>
#endif
#ifdef CVC_ENABLE_WS
#include <cvc/state/state_transport_ws.h>
#endif

namespace cvc {
namespace ariadne {
namespace conference {

namespace fs = std::filesystem;

namespace {

bool starts_with(const std::string &s, const char *p) { return s.rfind(p, 0) == 0; }

// `path`, relative to the document's directory unless it is absolute.
std::string beside(const std::string &doc_path, const std::string &path) {
  const fs::path p(path);
  if (p.is_absolute() || doc_path.empty())
    return path;
  return (fs::path(doc_path).parent_path() / p).string();
}

bool read_file(const std::string &path, std::string &out) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return false;
  out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return true;
}

// A credential's name: 1 to 56 of A-Z a-z 0-9 . _ - (an (oidc-sign-in ...)'s "credential").
bool valid_credential_name(const std::string &name) {
  return !name.empty() && name.size() <= 56 &&
         std::all_of(name.begin(), name.end(), [](unsigned char c) {
           return std::isalnum(c) != 0 || c == '.' || c == '_' || c == '-';
         });
}

// token: env:NAME or file:PATH (its first line) as the token, or credential:NAME / oidc:NAME as the
// host's credential to read it from at each join; "" or the problem.
std::string resolve_token(const std::string &spec, const std::string &doc_path, std::string &out,
                          std::string &credential) {
  if (spec.empty())
    return std::string();
  if (spec == "oidc")
    return "relay: token: oidc names the sign-in's credential: oidc:NAME, as its (oidc-sign-in "
           "...) keeps it";
  if (starts_with(spec, "credential:") || starts_with(spec, "oidc:")) {
    credential = spec.substr(spec.find(':') + 1);
    if (!valid_credential_name(credential))
      return "relay: token: " + spec + ": a credential's name is 1 to 56 of A-Z a-z 0-9 . _ -";
    return std::string();
  }
  if (starts_with(spec, "env:")) {
    const char *v = std::getenv(spec.substr(4).c_str());
    if (!v || !*v)
      return "relay: token: " + spec + ": the variable is not set";
    out = v;
  } else if (starts_with(spec, "file:")) {
    const std::string path = beside(doc_path, spec.substr(5));
    std::ifstream in(path);
    if (!in || !std::getline(in, out))
      return "relay: token: cannot read '" + path + "'";
    while (!out.empty() && std::isspace(static_cast<unsigned char>(out.back())))
      out.pop_back();
  } else {
    return "relay: token: is env:NAME, file:PATH, credential:NAME or oidc:NAME, never the token "
           "itself (a document is read by whoever has it)";
  }
  // A room token, or a bearer for the relay's authenticate hook (an OIDC access token, say).
  if (!cvc::valid_bearer_token(out))
    return "relay: token: " + spec + " is not a token (1 to 4096 characters from [A-Za-z0-9._~-])";
  return std::string();
}

// password: env:NAME or file:PATH (its first line, as it is but its line ending), the relay's guest
// password (docs/roadmap/ARISRV_IDENTITY.md, ID2), presented as its hash
// (guest_password_bearer) where a room token goes; "" or the problem.
std::string resolve_password(const std::string &spec, const std::string &doc_path,
                             std::string &out) {
  std::string pw;
  if (starts_with(spec, "env:")) {
    const char *v = std::getenv(spec.substr(4).c_str());
    if (!v || !*v)
      return "relay: password: " + spec + ": the variable is not set";
    pw = v;
  } else if (starts_with(spec, "file:")) {
    const std::string path = beside(doc_path, spec.substr(5));
    std::ifstream in(path, std::ios::binary);
    if (!in || !std::getline(in, pw))
      return "relay: password: cannot read '" + path + "'";
    while (!pw.empty() && (pw.back() == '\r' || pw.back() == '\n'))
      pw.pop_back();
  } else {
    return "relay: password: is env:NAME or file:PATH, never the password itself (a document is "
           "read by whoever has it)";
  }
  if (!cvc::valid_guest_password(pw))
    return "relay: password: " + spec +
           " is not a password (1 to 256 bytes, no control characters)";
  out = cvc::guest_password_bearer(pw);
  return std::string();
}

// A participant's node id: `name` as a C identifier, plus a random per-launch suffix (the relay
// drops a write whose origin and sequence it has seen, so a relaunch under one id would be
// ignored, as arigl's ConferenceSession explains).
std::string node_id_for(const std::string &name) {
  std::string id;
  for (char c : name)
    id += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
  if (id.empty() || std::isdigit(static_cast<unsigned char>(id.front())))
    id.insert(0, "n_");
  std::random_device rd;
  const char *digits = "0123456789abcdefghijklmnopqrstuvwxyz";
  id += '_';
  for (int i = 0; i < 6; ++i)
    id += digits[rd() % 36];
  return id;
}

} // namespace

std::string relay_join_from_block(const Value &block, const std::string &doc_path,
                                  relay_join &out) {
  if (block.is_scalar()) { // relay: grpc://host:port
    out.url = block.as_string();
  } else if (block.is_map()) {
    for (const Value::Entry &e : block.entries) {
      const std::string &k = e.first;
      if (k.rfind("x-", 0) == 0)
        continue; // ARIADNE_SPEC.md 2.4 an extension key: the reader ignores it
      if (k != "url" && k != "room" && k != "token" && k != "password" && k != "ca" &&
          k != "subscribe" && k != "optional" && k != "entities")
        return "relay: unknown key '" + k +
               "' (it takes url, room, token, password, ca, subscribe, optional, entities)";
    }
    if (block.find("token") && block.find("password"))
      return "relay: token: and password: are two ways to say who may join; give one";
    if (const Value *v = block.find("optional")) {
      if (v->as_bool(false) != v->as_bool(true))
        return "relay: optional: is true or false";
      out.optional = v->as_bool();
    }
    if (const Value *v = block.find("entities")) {
      if (v->as_bool(false) != v->as_bool(true))
        return "relay: entities: is true or false";
      out.entities = v->as_bool();
    }
    if (const Value *v = block.find("url"))
      out.url = v->as_string();
    if (const Value *v = block.find("room"); v && !v->as_string().empty())
      out.room = v->as_string();
    if (const Value *v = block.find("token"))
      if (const std::string e = resolve_token(v->as_string(), doc_path, out.token, out.credential);
          !e.empty())
        return e;
    if (const Value *v = block.find("password"))
      if (const std::string e = resolve_password(v->as_string(), doc_path, out.token); !e.empty())
        return e;
    if (const Value *v = block.find("ca")) {
      const std::string path = beside(doc_path, v->as_string());
      if (!read_file(path, out.ca_pem) || out.ca_pem.empty())
        return "relay: ca: cannot read '" + path + "'";
    }
    if (const Value *v = block.find("subscribe")) {
      if (v->is_scalar() && !v->as_string().empty())
        out.subscribe.push_back(v->as_string());
      else
        for (const Value &i : v->items)
          if (!i.as_string().empty())
            out.subscribe.push_back(i.as_string());
    }
  } else {
    return "relay: is a URL, or a map of url, room, token, password, ca, subscribe, optional and "
           "entities";
  }
  if (out.url.empty() && !out.optional)
    return "relay: names no url";
  return std::string();
}

namespace {

// The token credential `name` sends to `origin` from the host's credential store (net_host.h),
// renewed first when the relay refused `rejected` or the token is about to expire.
// A mounted application's (`scope` not empty, transfix/libcvc#1683) is its principal's.
std::string host_credential_token(cvc::app &app, const std::string &scope, const std::string &name,
                                  const std::string &origin, const std::string &rejected,
                                  std::string &why) {
  const std::optional<NetAccess> access =
      scope.empty() ? net_host_access(app) : net_host_access(app, scope);
  if (!access || !access->credentials) {
    why = "the host keeps no credentials (turn the network on: --net-policy, --credential-store)";
    return std::string();
  }
  const std::optional<cvc::net::Origin> to = cvc::net::parse_origin(origin, &why);
  if (!to)
    return std::string();
  if (const std::shared_ptr<cvc::net::CredentialRenewer> renewer =
          access->credentials->renewer(name))
    if (!rejected.empty() || renewer->expiring())
      if (const std::string e = renewer->renew(rejected); !e.empty())
        why = "renewing credential " + name + ": " + e;
  const std::optional<std::string> token = access->credentials->token_for(name, *to);
  if (!token || token->empty()) {
    if (why.empty())
      why = "credential " + name + " holds no token for " + origin +
            " (sign in, or bind it there "
            "with a policy line: credential " +
            name + " " + origin + ")";
    return std::string();
  }
  why.clear();
  return *token;
}

} // namespace

std::string relay_credential_origin(const std::string &url) {
  std::string scheme;
  std::size_t at = 0;
  for (const auto &[prefix, origin_scheme] :
       {std::pair<const char *, const char *>{"grpcs://", "https"},
        {"wss://", "https"},
        {"grpc://", "http"},
        {"ws://", "http"}})
    if (starts_with(url, prefix)) {
      scheme = origin_scheme;
      at = std::strlen(prefix);
      break;
    }
  if (scheme.empty())
    return std::string();
  const std::string authority = url.substr(at, url.find('/', at) - at);
  return authority.empty() ? std::string() : scheme + "://" + authority;
}

// One connection to the relay: its transport, of the URL's kind.
struct relay_session::link {
#ifdef CVC_ENABLE_GRPC
  std::unique_ptr<cvc::state_transport_grpc> grpc;
#endif
#ifdef CVC_ENABLE_WS
  std::unique_ptr<cvc::state_transport_ws> ws;
#endif
  cvc::state_transport *tp = nullptr;

  void stop(cvc::state_cluster_shard *shard) {
#ifdef CVC_ENABLE_GRPC
    if (grpc) {
      grpc->stop();
      if (shard)
        grpc->unregister_shard(shard);
    }
#endif
#ifdef CVC_ENABLE_WS
    if (ws) {
      ws->stop();
      if (shard)
        ws->unregister_shard(shard);
    }
#endif
    tp = nullptr;
  }
  // The relay's Hello has arrived over it: the relay admitted it. False once it has closed.
  bool admitted(bool &gone) const {
    const std::vector<cvc::state_link_report> links = tp->link_reports();
    gone = links.empty();
    for (const cvc::state_link_report &l : links)
      if (!l.remote_node_id.empty())
        return true;
    return false;
  }
};

// Why a call's token is refused on a link that is not a call's (relay_session::impl::token).
constexpr const char *kCallTokenElsewhere =
    "a call's token opens only a call's link (relay-open with call:, call_keys and call_issuer), "
    "whose media is end-to-end encrypted";
// Why a token that is not one bearer token is refused (relay_session::impl::prepare and token).
constexpr const char *kNotOneToken =
    "the token is not one token (1 to 4096 characters from [A-Za-z0-9._~-])";

struct relay_session::impl {
  explicit impl(cvc::app &a)
      : app(a), source([&a](const std::string &name, const std::string &origin,
                            const std::string &rejected, std::string &why) {
          return host_credential_token(a, std::string(), name, origin, rejected, why);
        }) {}
  // How a dial ended.
  enum class outcome { joined, no_token, unreachable, refused, silent };

  cvc::app &app;
  relay_join join;
  std::string pid, address, origin;
  bool grpc = false, grpcs = false, ws = false, wss = false; // wss: ws over TLS
  std::string device_id;
  std::shared_ptr<const cvc::state_device_signer> device_key;
  token_source source;     // the host's credential store (host_credential_token) unless set
  std::string status_path; // set_status_path: where status() and joins() are written
  // What was written last at each place status() and joins() go (status_path's, each scope's).
  std::map<std::string, std::pair<std::string, std::uint64_t>> shown;
  // transfix/libcvc#1683: whether room-call's app-wide client is this session's (the host
  // document's), and the mounted applications it serves, each with its subscriptions.
  bool app_wide = true;
  struct scope_use {
    std::string scope;
    std::vector<std::string> subscribe;
  };
  std::vector<scope_use> uses;
  bool resubscribe = false; // a namespace added once joined: dial again for its snapshot
  std::string refetch;      // refetch_room(): its room's tree was dropped here; why
  bool own_writes = false;  // own_writes_only(): it sends only its participant's subtree
  bool own_room = false;    // own_room_only(): it takes only its room's subtree and subscriptions
  // The shard first: a link (whose transport's destructor stops its reader) goes before it.
  std::unique_ptr<cvc::state_cluster_shard> shard;
  std::unique_ptr<link> live;
  std::shared_ptr<room_call_client> calls;
  // Relay byte streams (room_streams.h): one client for the session, so a stream's handle
  // outlives a reconnect (the stream ends `gone`). Each link's transport hands it the relay's
  // stream frames, and it sends through the live one.
  std::shared_ptr<room_stream_client> streams;
  // Its audio and video (room_media.h), made the first time the document asks (media()): until
  // then each link's media sink drops the relay's frames. The sink finds it under the holder's
  // lock; the frames attach it to the live link (media_on) and step it.
  struct media_holder {
    std::mutex mu;
    std::shared_ptr<room_media_client> client;
    bool sealed = false;             // a call's link: its media only through e2ee
    std::shared_ptr<call_e2ee> e2ee; // once joined (a call's link)
  };
  std::optional<call_e2ee::options> e2ee_opts; // set_call_e2ee
  bool e2ee_failed = false;                    // it could not be made: said once
  std::shared_ptr<media_holder> media_box = std::make_shared<media_holder>();
  const link *media_on = nullptr; // the link its sends go through (the frame's)

  // The room's entities (play_entities). Each link's transport hands the relay's pose snapshots
  // to the box on its reader thread, which keeps them only once the host asked (on); the frames
  // swap them out, decode them in order and play the entities out. The box is shared with the
  // sinks, as media_box is, so a link's reader never outlives what it writes to.
  struct pose_box {
    std::mutex mu;
    bool on = false;
    std::vector<cvc::pose_snapshot> inbox;
  };
  // Snapshots held for frames that have not come (a stalled frame thread): past it the oldest is
  // dropped, which leaves the stream out of step until the relay's next keyframe.
  static constexpr std::size_t kPoseInboxMax = 256;
  std::shared_ptr<pose_box> poses = std::make_shared<pose_box>();
  // play_entities() was called.
  bool watching = false;
  // The live link's stream: a new link is a new stream, which starts with a keyframe.
  pose_stream_decoder pose_decoder;
  // The entities played out, while joined and watching.
  std::unique_ptr<entity_playout> playout;
  // This join's watch leaf is written (once the room's tree came), and when the tree is looked at
  // next for it.
  bool watch_written = false;
  std::chrono::steady_clock::time_point next_watch{};

  std::chrono::steady_clock::time_point next_clock{}; // when the relay's time is read next
  std::chrono::steady_clock::time_point next_reap{};  // when a silent link is looked for next

  // Once a second while joined: the relay's clock as our link to it measures it (the Pong's wall
  // time), for the tray clock (cvc/core/server_clock.h).
  void publish_clock(std::chrono::steady_clock::time_point t) {
    if (t < next_clock || !live || !live->tp)
      return;
    next_clock = t + std::chrono::seconds(1);
    for (const cvc::state_link_report &l : live->tp->link_reports())
      if (!l.remote_node_id.empty() && l.stats.peer_clock) {
        cvc::set_server_clock(app, l.stats.clock_offset_ms, l.stats.clock_rtt_ms, join.url);
        return;
      }
  }

  enum class phase { idle, waiting, dialing, joined, backoff, ended };
  phase now = phase::idle;
  bool started = false;
  std::uint64_t joins = 0;
  std::chrono::steady_clock::time_point next_try;
  std::chrono::seconds wait{1};
  std::string why;       // the last attempt's failure
  std::string unreached; // an optional join's (relay_join::optional) last failure, until it joins
  bool once = false;     // set_once: one connection, never dialed again
  std::string refusal;  // what the relay said as it closed or refused the last link (dial_mu)
  std::string rejected; // the token the relay last refused (its credential is renewed first)

  // The dial in flight, on its own thread; its result, taken by pump().
  std::thread dialer;
  mutable std::mutex dial_mu;
  bool dial_done = false;
  std::unique_ptr<link> dialed;
  outcome dial_outcome = outcome::no_token;
  std::string dial_why, dial_token;
  std::string dial_detail; // why it was unreachable, where the transport said (open_link's `w`)
#ifdef __EMSCRIPTEN__
  // The browser's dial: its WebSocket opens from the page's event loop, which nothing here may
  // block, so the relay's Hello is looked for in the frames (step()) until this deadline.
  std::unique_ptr<link> connecting;
  std::chrono::steady_clock::time_point connect_deadline;
#endif

  // URL checks and the shard; "" or what is wrong with `j`.
  std::string prepare(const relay_join &j) {
    // Whatever gave it (relay-open's token, a room token's variable), one token: the transports
    // offer it as it is, and one with a comma would be offered as two.
    if (!j.token.empty() && !cvc::valid_bearer_token(j.token))
      return std::string("relay: ") + kNotOneToken;
    if (!e2ee_opts &&
        j.token.compare(0, std::strlen(cvc::kCallBearerPrefix), cvc::kCallBearerPrefix) == 0)
      return std::string("relay: ") + kCallTokenElsewhere;
    join = j;
    const std::string &url = j.url;
    grpc = starts_with(url, "grpc://");
    grpcs = starts_with(url, "grpcs://");
    // In a page the browser's own WebSocket dials, and it speaks TLS; natively, libcurl's TLS is
    // under the WebSocket (state_transport_ws::dials_wss).
    wss = starts_with(url, "wss://");
    ws = starts_with(url, "ws://") || wss;
    if (!grpc && !grpcs && !ws)
#ifdef __EMSCRIPTEN__
      return "relay: " + url + ": the URL is ws:// or wss:// in a browser";
#else
      return "relay: " + url + ": the URL is grpc://, grpcs://, ws:// or wss://";
#endif
    address = url.substr(grpcs ? 8 : 7);
    if ((grpc || grpcs) && !address.empty() && address.back() == '/')
      address.pop_back();
    if ((grpc || grpcs) && (address.empty() || address.find('/') != std::string::npos))
      return "relay: " + url + ": a gRPC relay is host:port, with no path (the room is room:)";
#ifndef CVC_ENABLE_GRPC
    if (grpc || grpcs)
      return "relay: " + url + ": this build has no gRPC (CVC_ENABLE_GRPC=OFF)";
#endif
#ifndef CVC_ENABLE_WS
    if (ws)
      return "relay: " + url + ": this build has no WebSocket transport (CVC_ENABLE_WS=OFF)";
#else
    if (wss && !cvc::state_transport_ws::dials_wss())
      return "relay: " + url +
             ": this build has no TLS for a relay's WebSocket (libcvc without libcurl 7.77 or "
             "later, or a libcurl without TLS); dial ws:// or grpcs:// instead";
#endif
    origin = relay_credential_origin(url);
    pid = node_id_for(j.name);
    streams = std::make_shared<room_stream_client>(j.room, pid);
    // As arigl's conference session: the shard replicates conf (this host's participant subtree)
    // and applies only what it subscribed to: conf, and the published namespaces.
    shard = std::make_unique<cvc::state_cluster_shard>(app, "conf", pid, "conf");
    shard->add_interest(own_room ? "conf.rooms." + j.room : std::string("conf"));
    if (own_writes)
      shard->add_publish_prefix(room_participant_path(j.room, pid));
    for (const std::string &ns : j.subscribe)
      shard->add_interest(ns);
    shard->set_enforce_interest(true);
    shard->attach();
    // Who this device is to the relay (state_identity.h, state_device_key.h), scoped to it.
    device_id = cvc::scoped_device_id(cvc::default_device_id(), url);
    device_key = cvc::state_device_signer::derive(cvc::load_device_seed(), url);
    // Streams are end to end encrypted with it (RELAY_STREAMS.md §2.2); without it, plain.
    streams->set_e2ee(device_key, [&a = app, room = j.room](const std::string &p) {
      return read_participant_device_key(a, room, p);
    });
    started = true;
    return std::string();
  }

  // The token for the next dial: the join's own, or its credential's; "" and `w` when none.
  std::string token(std::string &w) {
    const std::string t =
        join.credential.empty()
            ? join.token
            : (source ? source(join.credential, origin, rejected, w) : std::string());
    if (!t.empty() && !cvc::valid_bearer_token(t)) {
      w = kNotOneToken;
      return std::string();
    }
    // A call's token only on a call's link, whose media is end-to-end encrypted
    // (set_call_e2ee): given any other way (a credential, a relay: block's token) it would admit a
    // link whose media goes in the clear.
    if (!e2ee_opts &&
        t.compare(0, std::strlen(cvc::kCallBearerPrefix), cvc::kCallBearerPrefix) == 0) {
      w = kCallTokenElsewhere;
      return std::string();
    }
    return t;
  }

  // Wording for a failed dial, after "relay: <url> ". `w` is a missing token's reason, or why it
  // was unreachable where the transport can say (a wss:// relay's certificate, its handshake).
  static std::string said(outcome o, const std::string &w) {
    switch (o) {
    case outcome::no_token:
      return w;
    case outcome::unreachable:
      return w.empty() ? "could not be reached" : "could not be reached: " + w;
    case outcome::refused:
      return "refused this host (unauthenticated: a wrong token, or the relay's authenticate "
             "hook turned it away)";
    case outcome::silent:
      return "admitted nothing in time";
    case outcome::joined:
      break;
    }
    return std::string();
  }

  // Why a dial of `url` failed, as a join says it after "relay: ".
  static std::string failed(outcome o, const std::string &url, const std::string &w) {
    return o == outcome::unreachable ? "could not reach " + url + (w.empty() ? "" : ": " + w)
                                     : url + " " + said(o, w);
  }

  // An optional join that has not been made yet, dialed again from the frames: relay.status
  // says why it was not ("unreachable: could not reach grpc://..."), between the dials and
  // during them.
  bool unjoined() const {
    return !unreached.empty() && (now == phase::backoff || now == phase::dialing);
  }

  // Where a link's transport hands the relay's stream frames: the session's stream client.
  cvc::state_transport::stream_frame_fn stream_sink() const {
    std::weak_ptr<room_stream_client> w = streams;
    return [w](cvc::relay_stream_frame &&f) {
      if (const std::shared_ptr<room_stream_client> s = w.lock())
        s->on_frame(std::move(f));
    };
  }

  // Where a link's transport hands the relay's media frames: the session's media, once made.
  std::function<void(const cvc::media_frame &)> media_sink() const {
    return [box = media_box](const cvc::media_frame &m) {
      std::shared_ptr<room_media_client> c;
      std::shared_ptr<call_e2ee> e;
      bool sealed = false;
      {
        std::lock_guard<std::mutex> lk(box->mu);
        c = box->client;
        e = box->e2ee;
        sealed = box->sealed;
      }
      if (!c)
        return;
      if (!sealed) {
        c->on_frame(m);
        return;
      }
      cvc::media_frame plain = m; // a call's frame: opened, or dropped
      if (e && e->open(plain))
        c->on_frame(plain);
    };
  }

  // Where a link's transport hands the relay's pose snapshots: the box, once the host watches the
  // room's entities (play_entities). On the transport's reader thread.
  cvc::state_transport::pose_snapshot_fn pose_sink() const {
    return [box = poses](const cvc::pose_snapshot &snap) {
      std::lock_guard<std::mutex> lk(box->mu);
      if (!box->on)
        return;
      if (box->inbox.size() >= kPoseInboxMax)
        box->inbox.erase(box->inbox.begin());
      box->inbox.push_back(snap);
    };
  }

  // The snapshots taken so far, and a fresh stream: the link they came over is gone, so the next
  // one's starts again with a keyframe. After the link has stopped, so no reader adds one late.
  void forget_poses() {
    {
      std::lock_guard<std::mutex> lk(poses->mu);
      poses->inbox.clear();
    }
    pose_decoder = pose_stream_decoder();
  }

  // The playout at the room's rate (room_holon_config: the relay's clock section, or 120 Hz while
  // the room's tree has none). Joined and watching only.
  void make_playout() {
    if (watching && now == phase::joined && !playout)
      playout = std::make_unique<entity_playout>(room_holon_config(app, join.room));
  }

  // Each frame while joined and watching: the watch leaf, so the relay sends this link the room's
  // entities, then the snapshots since the last frame, in order, played out.
  void step_entities(std::chrono::steady_clock::time_point t) {
    if (!watching)
      return;
    // The leaf once this link has brought the room's tree (the relay's snapshot of it may replace
    // what was written before), whatever the tree holds: a relay that restarted, or removed this
    // participant's node while the link was down, sends nothing to a pid it does not know
    // watches, and set_replicated sends even a value the tree has already. Then, once a second,
    // again whenever the tree has lost it (the relay removed the node).
    const std::string room_path = "conf.rooms." + join.room;
    if (!watch_written || t >= next_watch) {
      next_watch = t + std::chrono::seconds(1);
      // Pinned: the relay's delete of the node arrives on this link's own thread.
      if (app.root().findDescendantShared(room_path)) {
        const cvc::state::state_ptr leaf = app.root().findDescendantShared(
            room_participant_path(join.room, pid) + cvc::state::SEPARATOR + "watch" +
            cvc::state::SEPARATOR + "entities");
        if (!watch_written || !leaf || leaf->value() != "1")
          room_watch(app, join.room, pid, true);
        watch_written = true;
      }
    }
    make_playout();
    // A relay that runs its world at another rate: a holon cannot change its quantum in place, so
    // the playout is built again at it (arigl's ConferenceSession does the same).
    if (!on_room_clock(playout->playout(), app, join.room))
      playout = std::make_unique<entity_playout>(room_holon_config(app, join.room));
    std::vector<cvc::pose_snapshot> snaps;
    {
      std::lock_guard<std::mutex> lk(poses->mu);
      snaps.swap(poses->inbox);
    }
    for (const cvc::pose_snapshot &snap : snaps)
      apply_pose_snapshot(*playout, pose_decoder, snap);
    playout->pump(app, join.room, -1.0);
  }

  // A call's link, joined: its e2ee made once (or why not, said once), then stepped each frame.
  void step_e2ee() {
    if (!e2ee_opts || e2ee_failed)
      return;
    std::shared_ptr<call_e2ee> e;
    {
      std::lock_guard<std::mutex> lk(media_box->mu);
      e = media_box->e2ee;
    }
    if (!e) {
      call_e2ee::options o = *e2ee_opts;
      o.pid = pid;
      o.signer = device_key;
      std::string why;
      std::unique_ptr<call_e2ee> made = call_e2ee::make(app, std::move(o), why);
      if (!made) {
        e2ee_failed = true;
        std::fprintf(stderr, "relay: %s: no end-to-end encryption, so no media: %s\n",
                     join.url.c_str(), why.c_str());
        cvc::state &n = app.root()(e2ee_opts->base + cvc::state::SEPARATOR + "call" +
                                   cvc::state::SEPARATOR + "e2ee");
        n.value("refused: " + why);
        return;
      }
      e = std::move(made);
      std::lock_guard<std::mutex> lk(media_box->mu);
      media_box->e2ee = e;
    }
    e->step(
        std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  std::shared_ptr<room_media_client> media_client() const {
    std::lock_guard<std::mutex> lk(media_box->mu);
    return media_box->client;
  }

  // Each frame while joined: the media sends through the live link, and takes its steps, on one
  // clock (the steady clock's seconds; a link has no world clock).
  void step_media() {
    const std::shared_ptr<room_media_client> m = media_client();
    if (!m || !live)
      return;
    if (media_on != live.get()) {
      room_media_client::send_fn send;
#ifdef CVC_ENABLE_GRPC
      if (live->grpc)
        send = [p = live->grpc.get()](const cvc::media_frame &f) { p->publish_media_frame(f); };
#endif
#ifdef CVC_ENABLE_WS
      if (live->ws)
        send = [p = live->ws.get()](const cvc::media_frame &f) { p->publish_media_frame(f); };
#endif
      // A call's link: each frame sealed first, and nothing sent without its e2ee.
      if (send && e2ee_opts)
        send = [plain = std::move(send), box = media_box](const cvc::media_frame &f) {
          std::shared_ptr<call_e2ee> e;
          {
            std::lock_guard<std::mutex> lk(box->mu);
            e = box->e2ee;
          }
          cvc::media_frame sealed = f;
          if (e && e->seal(sealed))
            plain(sealed);
        };
      m->attach(std::move(send));
      media_on = live.get();
    }
    const double t =
        std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    m->set_clock(t, t);
    m->forward(t);
    m->drain();
    m->mix(nullptr);
    m->show();
    m->publish_activity(nullptr);
  }

  // The stream client sends through L from now on.
  void attach_streams(link &l) {
    if (!streams)
      return;
    room_stream_client::queued_fn queued;
#ifdef CVC_ENABLE_GRPC
    if (l.grpc)
      queued = [p = l.grpc.get()] { return p->stream_queued_bytes(); };
#endif
#ifdef CVC_ENABLE_WS
    if (l.ws)
      queued = [p = l.ws.get()] { return p->stream_queued_bytes(); };
#endif
    streams->attach(
        [tp = l.tp](cvc::relay_stream_frame f) { return tp->send_stream_frame(std::move(f)); },
        std::move(queued));
  }

  // The stream client for the document (app_wide) and each application this session serves.
  void install_streams(const std::shared_ptr<room_stream_client> &c) {
    if (app_wide)
      room_stream_client::install(app, c);
    for (const scope_use &u : uses)
      room_stream_client::install_scope(app, u.scope, c);
  }

  // Connect with `token`: the link, or null with `o` unreachable and `w` why, where the transport
  // says ("" else). Its Hello is still to come.
  std::unique_ptr<link> open_link(const std::string &tok, std::chrono::milliseconds timeout,
                                  outcome &o, std::string &w) {
    auto l = std::make_unique<link>();
    bool ok = false;
#ifdef CVC_ENABLE_GRPC
    if (grpc || grpcs) {
      l->grpc = std::make_unique<cvc::state_transport_grpc>();
      if (grpcs)
        l->grpc->set_tls_config(
            {std::string(), std::string(), join.ca_pem, false, /*client_tls=*/true});
      l->grpc->set_auth_config({std::string(), tok});
      l->grpc->set_device_id(device_id);
      l->grpc->set_device_signer(device_key);
      l->grpc->start("127.0.0.1:0", pid, "conf"); // gRPC starts (an ephemeral port) even to dial
      l->grpc->register_shard(shard.get());
      l->grpc->set_on_stream_frame(stream_sink());
      l->grpc->set_on_media(media_sink());
      l->grpc->set_on_pose_snapshot(pose_sink());
      l->tp = l->grpc.get();
      ok = l->grpc->connect_to_peer(address, timeout);
    }
#endif
#ifdef CVC_ENABLE_WS
    if (ws) {
      l->ws = std::make_unique<cvc::state_transport_ws>();
      if (wss)
        l->ws->set_tls_config({join.ca_pem}); // "": the system's roots, as https:// has
      l->ws->set_auth_config({std::string(), tok});
      l->ws->set_device_id(device_id);
      l->ws->set_device_signer(device_key);
      l->ws->register_shard(shard.get());
      l->ws->set_on_stream_frame(stream_sink());
      l->ws->set_on_media(media_sink());
      l->ws->set_on_pose_snapshot(pose_sink());
      l->tp = l->ws.get();
      ok = l->ws->connect_to_peer(join.url, timeout);
    }
#endif
    // A relay that refuses the connection (a wrong token, or its authenticate hook turned it
    // away) closes it before its Hello, at once. (A WebSocket relay refuses the upgrade itself, so
    // there it looks like no answer.)
    if (!ok) {
      o = outcome::unreachable;
      w.clear();
#ifdef CVC_ENABLE_WS
      if (l->ws)
        w = l->ws->dial_error();
#endif
      note_refusal(*l);
      l->stop(shard.get());
      return nullptr;
    }
    return l;
  }

  // What L's transport heard the relay say as it ended (a refusal's reason), kept for refusal().
  void note_refusal(const link &l) {
    if (!l.tp)
      return;
    const std::string r = l.tp->refusal();
    if (r.empty())
      return;
    std::lock_guard<std::mutex> lk(dial_mu);
    refusal = r;
  }

  // Connect with `token` and wait, at most `timeout`, for the relay's Hello. On this thread. `w`
  // as open_link's.
  std::unique_ptr<link> dial(const std::string &tok, std::chrono::milliseconds timeout, outcome &o,
                             std::string &w) {
    std::unique_ptr<link> l = open_link(tok, timeout, o, w);
    if (!l)
      return nullptr;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    bool gone = false;
    while (!l->admitted(gone) && !gone && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (gone || !l->admitted(gone)) {
      o = gone ? outcome::refused : outcome::silent;
      note_refusal(*l);
      l->stop(shard.get());
      return nullptr;
    }
    o = outcome::joined;
    return l;
  }

  // A dial succeeded: it is the live link, and room-call reaches the relay through it.
  void take(std::unique_ptr<link> l) {
    live = std::move(l);
    shard->set_transport(live->tp);
    calls = std::make_shared<room_call_client>(*shard, join.room, pid);
    install_calls(calls);
    attach_streams(*live);
    install_streams(streams);
    now = phase::joined;
    wait = std::chrono::seconds(1);
    rejected.clear();
    why.clear();
    unreached.clear();
    ++joins;
    // Watching: the leaf goes out again once this link brings the room's tree (step_entities),
    // and the entities play out afresh from the relay's first keyframe to it. The snapshots this
    // link has brought already are kept: they are its stream's start.
    watch_written = false;
    make_playout();
  }

  // room-call's client for the document (app_wide) and for each application this session serves.
  void install_calls(const std::shared_ptr<room_call_client> &c) {
    if (app_wide)
      room_call_client::install(app, c);
    for (const scope_use &u : uses)
      room_call_client::install_scope(app, u.scope, c);
  }

  // The live link is gone: calls end unavailable (with `fail`).
  void drop(const std::string &fail) {
    cvc::clear_server_clock(app);
    if (calls) {
      install_calls(nullptr);
      calls->fail_all(fail);
      calls.reset();
    }
    if (streams) // before the link goes: a send in progress finishes first
      streams->detach("this host lost its relay");
    if (const std::shared_ptr<room_media_client> m = media_client()) // ... and the media's
      m->detach();
    media_on = nullptr;
    // The entities go with the link: none would be sampled again, and each would hang where it
    // was last seen (the playout lets one go only kStaleS behind a newer sample).
    playout.reset();
    if (shard)
      shard->set_transport(nullptr);
    if (live)
      live->stop(shard.get());
    live.reset();
    forget_poses();
  }

  // ... lost: the next dial is due after `wait`; or, for a one-connection session, it has ended.
  void lose(const std::string &w) {
    if (live)
      note_refusal(*live);
    drop("room-call: the relay closed this host's connection");
    if (once)
      return end(w);
    back_off(w);
  }

  // A one-connection session's end: nothing is dialed again, and a call's keys are wiped now
  // rather than when the link is closed (which may be never).
  void end(const std::string &w) {
    {
      std::lock_guard<std::mutex> lk(dial_mu);
      why = refusal.empty() ? w : refusal;
    }
    now = phase::ended;
    std::shared_ptr<call_e2ee> e;
    {
      std::lock_guard<std::mutex> lk(media_box->mu);
      e = std::move(media_box->e2ee);
    }
    if (e)
      e->stop();
  }

  void back_off(const std::string &w) {
    why = w;
    now = phase::backoff;
    next_try = std::chrono::steady_clock::now() + wait;
    wait = (std::min)(wait * 2, std::chrono::seconds(30));
  }

  // Start a dial on its own thread: the token (a credential's, which may be renewed), then the
  // connection. pump() takes its result. A single-threaded browser build, where std::thread would
  // throw, dials in the frame instead, as a token join's dial does at the load.
  void start_dial() {
    if (dialer.joinable())
      dialer.join();
    now = phase::dialing;
    {
      std::lock_guard<std::mutex> lk(dial_mu);
      dial_done = false;
      dialed.reset();
    }
    auto run = [this] {
      std::string w;
      const std::string tok = token(w);
      outcome o = outcome::no_token;
      std::unique_ptr<link> l;
      if (join.credential.empty() || !tok.empty())
        l = dial(tok, std::chrono::milliseconds(10000), o, w);
      std::lock_guard<std::mutex> lk(dial_mu);
      dialed = std::move(l);
      dial_outcome = o;
      dial_why = said(o, w);
      dial_detail = o == outcome::unreachable ? w : std::string();
      dial_token = tok;
      dial_done = true;
    };
#ifdef __EMSCRIPTEN__
    // In a page: open the socket now and look for the relay's Hello in the frames (step()), since
    // waiting here would hold up the very event loop that opens it.
    (void)run;
    std::string w;
    const std::string tok = token(w);
    outcome o = outcome::no_token;
    std::unique_ptr<link> l;
    if (join.credential.empty() || !tok.empty())
      l = open_link(tok, std::chrono::milliseconds(10000), o, w);
    std::lock_guard<std::mutex> lk(dial_mu);
    dial_token = tok;
    if (l) {
      connecting = std::move(l);
      connect_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      return;
    }
    dial_outcome = o;
    dial_why = said(o, w);
    dial_detail = o == outcome::unreachable ? w : std::string();
    dial_done = true;
#else
    dialer = std::thread(run);
#endif
  }

  // A dial under way whose link has not heard the relay's Hello yet (a page's, which the frames
  // watch): nothing of the relay's has reached the shard. Natively the dial's own thread holds
  // its link, so this cannot tell, and says no.
  bool dial_unheard() {
#ifdef __EMSCRIPTEN__
    std::lock_guard<std::mutex> lk(dial_mu);
    bool gone = false;
    return connecting && !dial_done && !connecting->admitted(gone);
#else
    return false;
#endif
  }

  // A dial has just been taken with an application's new namespaces pending (resubscribe): dial
  // again at once, before anyone is told it joined.
  bool redial_if_resubscribed() {
    if (!resubscribe && refetch.empty())
      return false;
    if (resubscribe) {
      std::fprintf(stderr, "relay: dialing again for an application's subscriptions: %s\n",
                   join.url.c_str());
      drop("room-call: the host dialed its relay again (an application subscribed to more)");
    } else {
      std::fprintf(stderr, "relay: dialing again for room %s's tree (%s): %s\n", join.room.c_str(),
                   refetch.c_str(), join.url.c_str());
      drop("room-call: the host dialed its relay again (it took its room's tree again)");
    }
    resubscribe = false;
    refetch.clear();
    start_dial();
    return true;
  }

#ifdef __EMSCRIPTEN__
  // The browser's dial, each frame: the relay's Hello has come (joined), or the deadline has
  // passed (silent). A refused upgrade looks like no answer, as it does natively over a
  // WebSocket. A socket that has yet to open is not in link_reports(), so "none" is not "gone".
  void poll_connecting() {
    std::lock_guard<std::mutex> lk(dial_mu);
    if (!connecting)
      return;
    bool gone = false;
    const bool in = connecting->admitted(gone);
    if (!in && std::chrono::steady_clock::now() < connect_deadline)
      return;
    if (in) {
      dialed = std::move(connecting);
      dial_outcome = outcome::joined;
    } else {
      connecting->stop(shard.get());
      connecting.reset();
      dial_outcome = outcome::silent;
    }
    dial_why = said(dial_outcome, std::string());
    dial_detail.clear();
    dial_done = true;
  }
#endif

  void leave() {
    cvc::clear_server_clock(app);
    if (dialer.joinable())
      dialer.join();
#ifdef __EMSCRIPTEN__
    if (connecting)
      connecting->stop(shard.get());
    connecting.reset();
#endif
    if (calls && app_wide)
      room_call_client::install(app, nullptr);
    for (const scope_use &u : uses)
      room_call_client::uninstall_scope(app, u.scope);
    calls.reset();
    if (streams) {
      if (app_wide && room_stream_client::for_app(app) == streams)
        room_stream_client::install(app, nullptr);
      for (const scope_use &u : uses)
        room_stream_client::uninstall_scope(app, u.scope);
      streams->detach("the host left its relay");
    }
    // The media stops sending, and drops what comes, before the links stop; it goes after them,
    // when no reader holds it.
    std::shared_ptr<room_media_client> m = media_client();
    if (m)
      m->stop();
    std::shared_ptr<call_e2ee> e;
    {
      std::lock_guard<std::mutex> lk(media_box->mu);
      e = media_box->e2ee;
    }
    if (e)
      e->stop(); // its secrets wiped; nothing more is sealed or opened
    {
      std::lock_guard<std::mutex> lk(media_box->mu);
      media_box->client.reset();
      media_box->e2ee.reset();
    }
    media_on = nullptr;
    playout.reset();
    if (dialed)
      dialed->stop(shard.get());
    dialed.reset();
    if (live)
      live->stop(shard.get());
    live.reset();
    forget_poses();
    m.reset();
    if (shard)
      shard->detach();
    unreached.clear();
    now = phase::idle;
  }
};

relay_session::relay_session(cvc::app &app) : _impl(std::make_shared<impl>(app)) {}

relay_session::~relay_session() { _impl->leave(); }

void relay_session::set_token_source(token_source source) { _impl->source = std::move(source); }

void relay_session::set_status_path(std::string path) { _impl->status_path = std::move(path); }

std::string relay_session::join(const relay_join &j, std::chrono::milliseconds timeout) {
  impl &s = *_impl;
  if (s.started)
    return "relay: this host has joined a relay already";
#ifdef __EMSCRIPTEN__
  (void)timeout;
  return "relay: " + j.url + ": a page cannot wait for a join; begin() it and pump() the frames";
#else
  if (const std::string e = s.prepare(j); !e.empty()) {
    s.started = false;
    return e;
  }
  std::string w;
  const std::string tok = s.token(w);
  if (!j.credential.empty() && tok.empty()) {
    s.leave();
    s.started = false;
    return "relay: " + j.url + ": " + w;
  }
  // A join that could not be made: an optional one is dialed again from pump(), as a lost one is
  // (status() says why meanwhile); any other leaves the session as it was.
  const auto fail = [&s, &j](const std::string &why) {
    if (j.optional) {
      if (s.live) { // it never joined: the room's tree did not come
        s.lose(why);
        s.joins = 0;
      } else {
        s.back_off(why);
      }
      s.unreached = why;
    } else {
      s.leave();
      s.started = false;
    }
    return "relay: " + why;
  };
  impl::outcome o = impl::outcome::no_token;
  std::unique_ptr<link> l = s.dial(tok, timeout, o, w);
  if (!l) {
    if (o == impl::outcome::refused)
      s.rejected = tok;
    return fail(impl::failed(o, j.url, w));
  }
  s.take(std::move(l));
  // The first join waits for the room's tree too, so the subscriptions' snapshot has arrived and a
  // relay with no such room is said to have none.
  const std::string roomPath = "conf.rooms." + j.room;
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!s.app.root().findDescendantShared(roomPath)) {
    bool gone = false;
    (void)s.live->admitted(gone);
    if (gone || std::chrono::steady_clock::now() >= deadline)
      return fail(gone ? j.url + " closed the connection as this host joined"
                       : j.url + " admitted no room '" + j.room +
                             "' in time (is it the relay's --room?)");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return std::string();
#endif
}

std::string relay_session::begin(const relay_join &j) {
  impl &s = *_impl;
  if (s.started)
    return "relay: this host has joined a relay already";
  if (const std::string e = s.prepare(j); !e.empty()) {
    s.started = false;
    return e;
  }
  s.start_dial();
  return std::string();
}

void relay_session::pump() {
  if (!_impl->started)
    return;
  step();
  show_status();
}

void relay_session::show_status() {
  impl &s = *_impl;
  // Where it stands, for the document (a "status" without the countdown, so it changes only when
  // the phase or the reason does).
  const std::string shown = status_shown();
  if (!s.status_path.empty())
    write_status(s.status_path, shown);
  for (const impl::scope_use &u : s.uses) // #1683 each application's, under its scope
    write_status(u.scope + cvc::state::SEPARATOR + "relay", shown);
}

std::string relay_session::status_shown() const {
  const impl &s = *_impl;
  if (s.unjoined())
    return "unreachable: " + s.unreached;
  if (s.now == impl::phase::backoff)
    return "lost; dialing again" + (s.why.empty() ? std::string() : " (" + s.why + ")");
  return status();
}

void relay_session::write_status(const std::string &path, const std::string &shown) {
  impl &s = *_impl;
  auto &[was, joins] = s.shown.try_emplace(path, std::string(), ~std::uint64_t(0)).first->second;
  cvc::state &root = cvc::state::instance(s.app);
  if (shown != was) {
    root(path + ".status").value(shown);
    was = shown;
  }
  if (s.joins != joins) {
    root(path + ".joins").value(std::to_string(s.joins));
    joins = s.joins;
  }
}

void relay_session::step() {
  impl &s = *_impl;
  const auto t = std::chrono::steady_clock::now();
  switch (s.now) {
  case impl::phase::joined: {
    // Once a second: a link silent for 10 s (the relay, or the path to it, gone without closing;
    // the relay probes it every 2 s) is closed, so it is gone below and we dial again.
    if (t >= s.next_reap) {
      s.next_reap = t + std::chrono::seconds(1);
      s.live->tp->reap_idle(std::chrono::seconds(10));
    }
    bool gone = false;
    (void)s.live->admitted(gone);
    if (gone) {
      std::fprintf(stderr, "relay: lost %s%s\n", s.join.url.c_str(),
                   s.once ? "" : "; dialing again");
      s.lose("the relay closed the connection");
      return;
    }
    // #1683 an application's namespace this link has not mirrored: dial again, and the relay's
    // snapshot on the new link brings it.
    if (s.redial_if_resubscribed())
      return;
    s.live->tp->pump_all();
    s.publish_clock(t);
    s.step_e2ee();
    s.step_media();
    s.step_entities(t); // after pump_all: the room's entities section as the relay has it now
    return;
  }
  case impl::phase::dialing: {
#ifdef __EMSCRIPTEN__
    s.poll_connecting();
#endif
    std::unique_ptr<link> l;
    std::string w, detail, tok;
    impl::outcome o = impl::outcome::no_token;
    {
      std::lock_guard<std::mutex> lk(s.dial_mu);
      if (!s.dial_done)
        return;
      l = std::move(s.dialed);
      o = s.dial_outcome;
      w = s.dial_why;
      detail = s.dial_detail;
      tok = s.dial_token;
      s.dial_done = false;
    }
    if (s.dialer.joinable())
      s.dialer.join();
    if (l) {
      s.take(std::move(l));
      if (s.redial_if_resubscribed())
        return;
      std::fprintf(stderr, "relay: %s %s\n", s.joins > 1 ? "joined again" : "joined",
                   describe().c_str());
    } else if (o == impl::outcome::no_token) {
      s.why = w; // a credential with no token yet: look again in a second
      s.now = impl::phase::waiting;
      s.next_try = t + std::chrono::seconds(1);
    } else if (s.once) {
      s.end(w);
    } else {
      if (o == impl::outcome::refused)
        s.rejected = tok; // its credential is renewed before the next dial
      if (s.join.optional && s.joins == 0) {
        // An optional join not made yet: the document runs without it. Said the first time (a
        // join begun from the frames, a page's or a credential's; one made at the load said so).
        const std::string reason = impl::failed(o, s.join.url, detail);
        if (s.unreached.empty())
          std::fprintf(stderr, "relay: %s: running without a relay; dialing again\n",
                       reason.c_str());
        s.unreached = reason;
      }
      s.back_off(w);
    }
    return;
  }
  case impl::phase::waiting:
  case impl::phase::backoff:
    if (t >= s.next_try)
      s.start_dial();
    return;
  case impl::phase::idle:
  case impl::phase::ended:
    return;
  }
}

namespace {
// The namespace `ns` linked read-only under `prefix`; nothing for the app's root.
void link_namespace(cvc::app &app, const std::string &prefix, const std::string &ns) {
  if (prefix.empty())
    return; // the document's root is the app's: the namespaces are at their own paths already
  cvc::state &link = cvc::state::instance(app)(prefix + cvc::state::SEPARATOR + ns);
  link.linkTo(ns, cvc::state::link_mode::transparent);
  link.setLinkWritable(false);
}
} // namespace

void relay_session::link_subscriptions(const std::string &prefix) {
  for (const std::string &ns : _impl->join.subscribe)
    link_namespace(_impl->app, prefix, ns);
}

void relay_session::set_app_wide(bool app_wide) { _impl->app_wide = app_wide; }

void relay_session::add_scope(const std::string &scope, const std::vector<std::string> &subscribe) {
  impl &s = *_impl;
  remove_scope(scope);
  s.uses.push_back({scope, subscribe});
  for (const std::string &ns : subscribe) {
    if (std::find(s.join.subscribe.begin(), s.join.subscribe.end(), ns) == s.join.subscribe.end()) {
      s.join.subscribe.push_back(ns);
      if (s.shard)
        s.shard->add_interest(ns);
      // The relay sent its snapshot as this link opened, and the shard dropped what it had no
      // interest in then: a new link brings it. A dial under way may have had it already, unless
      // its link has yet to hear the relay's Hello, which comes first.
      if (s.now == impl::phase::joined || (s.now == impl::phase::dialing && !s.dial_unheard()))
        s.resubscribe = true;
    }
    link_namespace(s.app, scope, ns);
  }
  room_call_client::install_scope(s.app, scope, s.now == impl::phase::joined ? s.calls : nullptr);
  if (s.now == impl::phase::joined)
    room_stream_client::install_scope(s.app, scope, s.streams);
}

void relay_session::remove_scope(const std::string &scope) {
  impl &s = *_impl;
  const auto it = std::find_if(s.uses.begin(), s.uses.end(),
                               [&](const impl::scope_use &u) { return u.scope == scope; });
  if (it == s.uses.end())
    return;
  s.uses.erase(it);
  const std::string at = scope + cvc::state::SEPARATOR + "relay";
  s.shown.erase(at);
  cvc::state::instance(s.app)(at + ".status").value(std::string("not joined")); // it closed
  room_call_client::uninstall_scope(s.app, scope);
  room_stream_client::uninstall_scope(s.app, scope);
}

std::size_t relay_session::scopes() const { return _impl->uses.size(); }

void relay_session::own_writes_only() {
  impl &s = *_impl;
  if (s.own_writes)
    return;
  s.own_writes = true; // prepare() applies it to a shard made later
  if (s.shard)
    s.shard->add_publish_prefix(room_participant_path(s.join.room, s.pid));
}

void relay_session::own_room_only() {
  impl &s = *_impl;
  if (s.own_room)
    return;
  s.own_room = true; // prepare() applies it to a shard made later
  if (s.shard) {
    s.shard->add_interest("conf.rooms." + s.join.room);
    s.shard->remove_interest("conf");
  }
}

bool relay_session::dialing() const { return _impl->now == impl::phase::dialing; }

void relay_session::set_scope_token_source(const std::string &scope) {
  cvc::app &app = _impl->app;
  _impl->source = [&app, scope](const std::string &name, const std::string &origin,
                                const std::string &rejected, std::string &why) {
    return host_credential_token(app, scope, name, origin, rejected, why);
  };
}

bool relay_session::joined() const { return _impl->now == impl::phase::joined; }
bool relay_session::ended() const { return _impl->now == impl::phase::ended; }
void relay_session::set_once(bool once) { _impl->once = once; }
void relay_session::set_call_e2ee(call_e2ee::options opts) {
  impl &s = *_impl;
  s.e2ee_opts = std::move(opts);
  std::lock_guard<std::mutex> lk(s.media_box->mu);
  s.media_box->sealed = true;
}
std::string relay_session::refusal() const {
  std::lock_guard<std::mutex> lk(_impl->dial_mu);
  return _impl->refusal;
}
const std::string &relay_session::room() const { return _impl->join.room; }
void relay_session::refetch_room(const std::string &why) {
  impl &s = *_impl;
  // As add_scope: a dial that has heard the relay may hold the snapshot already.
  if (s.now == impl::phase::joined || (s.now == impl::phase::dialing && !s.dial_unheard()))
    s.refetch = why.empty() ? std::string("its copy was removed") : why;
}
cvc::state_cluster_shard *relay_session::shard() const { return _impl->shard.get(); }
bool relay_session::started() const { return _impl->started; }

std::shared_ptr<room_media_client> relay_session::media(const std::string &base) {
  impl &s = *_impl;
  std::lock_guard<std::mutex> lk(s.media_box->mu);
  if (s.media_box->client)
    return s.media_box->client;
  if (!s.started || s.join.room.empty() || s.pid.empty() || base.empty())
    return nullptr;
  room_media_client::options o;
  o.base = base;
  o.room = s.join.room;
  o.pid = s.pid;
#ifdef __EMSCRIPTEN__
  o.audio_threads = false; // the page's one thread: its frames and the page's clock step it
#endif
  o.log_prefix = "relay";
  o.link = true;
  s.media_box->client =
      std::make_shared<room_media_client>(s.app, media_output::for_app(s.app), std::move(o));
  return s.media_box->client;
}

std::shared_ptr<room_media_client> relay_session::media_if_made() const {
  return _impl->media_client();
}

bool relay_session::entities_asked() const { return _impl->join.entities; }

void relay_session::play_entities() {
  impl &s = *_impl;
  if (s.watching)
    return;
  s.watching = true;
  {
    std::lock_guard<std::mutex> lk(s.poses->mu);
    s.poses->on = true;
  }
  // Joined already: the playout now, the leaf at the next pump (once the room's tree is here).
  s.watch_written = false;
  s.make_playout();
}

const entity_playout *relay_session::entities() const {
  const impl &s = *_impl;
  return s.now == impl::phase::joined ? s.playout.get() : nullptr;
}

std::uint64_t relay_session::joins() const { return _impl->joins; }
const std::string &relay_session::pid() const { return _impl->pid; }

std::string relay_session::status() const {
  const impl &s = *_impl;
  switch (s.now) {
  case impl::phase::joined:
    return "joined";
  case impl::phase::dialing:
    return s.unjoined() ? "unreachable: " + s.unreached + "; dialing again" : "dialing";
  case impl::phase::waiting:
    return "waiting for credential " + s.join.credential +
           (s.why.empty() ? "" : " (" + s.why + ")");
  case impl::phase::backoff: {
    const auto left = std::chrono::duration_cast<std::chrono::seconds>(
        s.next_try - std::chrono::steady_clock::now());
    // The zero in the count's own type: seconds::rep is long long where std::int64_t is long
    // (FreeBSD's libc++), and max deduces one type from both.
    const std::string in = "dialing again in " +
                           std::to_string((std::max)(left.count(), decltype(left.count()){0})) +
                           " s";
    if (s.unjoined())
      return "unreachable: " + s.unreached + "; " + in;
    return "lost; " + in + (s.why.empty() ? "" : " (" + s.why + ")");
  }
  case impl::phase::ended:
    return "ended" + (s.why.empty() ? "" : " (" + s.why + ")");
  case impl::phase::idle:
    break;
  }
  return "not joined";
}

std::string relay_session::describe() const {
  const relay_join &j = _impl->join;
  std::string d = j.url + " (room " + j.room + ") as " + _impl->pid;
  if (!j.subscribe.empty()) {
    d += ", mirroring ";
    for (std::size_t i = 0; i < j.subscribe.size(); ++i)
      d += (i ? ", " : "") + j.subscribe[i];
  }
  return d;
}

void register_relay_block(cvc::app &app) {
  register_ari_block(app, "relay", [](const Value &content, LoadResult &out) {
    out.extras.emplace_back("relay", content);
  });
}

namespace {

// A document's relay: block (`block`, null for none) with `cli` over it: --relay's URL (a block may
// name none then), room, CA and token. Its subscriptions stay the block's. Throws what is wrong.
relay_join merged_join(const Value *block, const std::string &path, const relay_join &cli) {
  relay_join j;
  j.name = cli.name;
  if (block) {
    relay_join from_block;
    from_block.url = cli.url; // so a block that names no url is no error under --relay
    if (const std::string e = relay_join_from_block(*block, path, from_block); !e.empty())
      throw std::runtime_error(e);
    j.url = from_block.url;
    j.room = from_block.room;
    j.token = from_block.token;
    j.credential = from_block.credential;
    j.ca_pem = from_block.ca_pem;
    j.subscribe = from_block.subscribe;
    j.optional = from_block.optional;
    j.entities = from_block.entities;
  }
  if (!cli.url.empty())
    j.url = cli.url;
  if (!cli.room.empty())
    j.room = cli.room;
  if (!cli.ca_pem.empty())
    j.ca_pem = cli.ca_pem;
  if (!cli.token.empty()) {
    j.token = cli.token;
    j.credential.clear();
  }
  if (!cli.credential.empty()) {
    j.credential = cli.credential;
    j.token.clear();
  }
  return j;
}

// relay.status at `at` (<root>.relay) for a document, or an application, whose optional relay:
// block names no URL and whose host was given none: it runs without a relay.
void show_no_relay(cvc::app &app, const std::string &at) {
  cvc::state::instance(app)(at + ".status").value(std::string("none"));
}

// Join `j` on `s`: at once, or (a credential's, and every join in a page) from the frames. Throws
// why not. "joined ...", "joining ..." or, for an optional join the relay did not admit (dialed
// again from the frames), why not and that the document runs without it, for the host's note.
std::string start_join(relay_session &s, const relay_join &j) {
#ifdef __EMSCRIPTEN__
  // A page cannot wait at its load for a socket its event loop opens: every join is made from
  // the frames, and relay.status says how it goes.
  const bool deferred = true;
#else
  const bool deferred = !j.credential.empty();
#endif
  if (deferred) {
    // A credential's token may come later (a sign-in this document starts): the join happens
    // from the frames once it is there.
    if (const std::string e = s.begin(j); !e.empty())
      throw std::runtime_error(e);
    return j.credential.empty()
               ? "joining " + s.describe()
               : "joining " + s.describe() + " once credential " + j.credential + " holds a token";
  }
  if (const std::string e = s.join(j, std::chrono::milliseconds(10000)); !e.empty()) {
    if (!s.started()) // not optional, or what is wrong is the join itself (its URL)
      throw std::runtime_error(e);
    return (starts_with(e, "relay: ") ? e.substr(7) : e) +
           ": running without a relay; dialing again";
  }
  return "joined " + s.describe();
}

// Which connections may be one (ARIADNE_SHELL.md 4.12, SH11: credentials are per principal): the
// same relay, room, CA and token or credential, read through the same principal's network.
std::string share_key(const relay_join &j, const ScopePrincipal &who) {
  std::string k;
  for (const std::string *f : {&who.principal, &who.net_policy, &who.credential_store, &j.url,
                               &j.room, &j.ca_pem, &j.token, &j.credential})
    k += *f + '\n';
  return k;
}

// transfix/libcvc#1683: the host's relay connections, the document's and its mounted
// applications'.
struct relay_pool {
  explicit relay_pool(cvc::app &a) : app(a) {}
  // Covers conns, on_host and host_key: held() reads them from a program's thread.
  mutable std::mutex mu;
  cvc::app &app;
  relay_join cli;
  std::function<void(const std::string &)> note;
  std::weak_ptr<relay_session> host; // the document's (attach_relay's), once it joined
  std::string host_key;
  bool said_none = false;        // the document's optional block named no URL, and the host said so
  std::set<std::string> on_host; // the applications sharing it
  struct conn {
    std::string key;
    std::shared_ptr<relay_session> s;
    std::set<std::string> scopes; // the applications on it
  };
  std::vector<conn> conns; // the applications' own

  void say(const std::string &what) const {
    if (note)
      note(what);
  }

  // As an application opens: its relay: block, joined or shared.
  void open(const Runtime::MountEvent &e) {
    close(e.scope); // a reparse: what it had goes first
    std::lock_guard<std::mutex> lk(mu);
    if (!e.relay)
      return; // its room-call, if any, is the host's (room_call_client::for_scope)
    const ScopePrincipal who = scope_principal(app, e.scope);
    relay_join j;
    if (who.local()) {
      j = merged_join(e.relay.get(), e.path, cli);
    } else {
      // A sandboxed one is never the host's: its own block, its own principal's network and
      // credentials, no secret from the host's environment or disk.
      relay_join b;
      if (const std::string err = relay_join_from_block(*e.relay, e.path, b); !err.empty())
        throw std::runtime_error(err);
      if (!b.token.empty())
        throw std::runtime_error("relay: " + e.name + " runs as " + who.principal +
                                 ", which joins with a credential of its own (token: "
                                 "credential:NAME or oidc:NAME), never env:, file: or password:");
      if (!b.url.empty()) {
        const std::optional<NetAccess> access = net_host_access(app, e.scope);
        if (!access)
          throw std::runtime_error("relay: " + e.name + " runs as " + who.principal +
                                   " and this host's network is off");
        std::string why;
        const std::optional<cvc::net::Origin> to =
            cvc::net::parse_origin(relay_credential_origin(b.url), &why);
        if (!to || (access->policy && !access->policy->allows(*to)))
          throw std::runtime_error(
              "relay: " + b.url + ": " + who.principal +
              " may not reach it (a net.origin grant names the origins it may)");
      }
      j = b;
      j.name = cli.name;
    }
    // The host draws the entities of the document's session alone: an application's would be a
    // second copy of the vehicles, or another room's on top of them. Its block still joins (a
    // document run under $CVC_ARIGL_GALLERY is mounted in the shell, and must still open).
    if (j.entities) {
      j.entities = false;
      say("relay: " + e.name +
          ": entities: is for the document's own relay: block; a mounted application's session "
          "draws no entities");
    }
    if (j.url.empty()) { // an optional block with no URL (and, for a local one, no --relay)
      show_no_relay(app, e.scope + cvc::state::SEPARATOR + "relay");
      say("relay: " + e.name + ": no URL given: running without a relay");
      return;
    }
    const std::string key = share_key(j, who);
    const std::shared_ptr<relay_session> h = host.lock();
    if (h && h->started() && key == host_key) {
      h->add_scope(e.scope, j.subscribe);
      h->show_status(); // its relay.status before its init:
      on_host.insert(e.scope);
      say("relay: " + e.name + " shares " + h->describe());
      return;
    }
    for (conn &c : conns)
      if (c.key == key) {
        c.s->add_scope(e.scope, j.subscribe);
        c.s->show_status();
        c.scopes.insert(e.scope);
        say("relay: " + e.name + " shares " + c.s->describe());
        return;
      }
    auto s = std::make_shared<relay_session>(app);
    s->set_app_wide(false);
    s->set_scope_token_source(e.scope);
    const std::string how = start_join(*s, j);
    s->add_scope(e.scope, j.subscribe);
    s->show_status();
    conns.push_back({key, s, {e.scope}});
    say("relay: " + e.name + " " + how);
    narrow();
  }

  // As an application closes: its share, or its connection when it was the last on it.
  void close(const std::string &scope) {
    std::lock_guard<std::mutex> lk(mu);
    if (on_host.erase(scope)) {
      if (const std::shared_ptr<relay_session> h = host.lock())
        h->remove_scope(scope);
      return;
    }
    for (auto c = conns.begin(); c != conns.end(); ++c)
      if (c->scopes.erase(scope)) {
        c->s->remove_scope(scope);
        if (c->scopes.empty())
          conns.erase(c); // it leaves the relay
        else              // its token is read as one that is still open runs
          c->s->set_scope_token_source(*c->scopes.begin());
        return;
      }
  }

  // With more than one connection, every one's shard watches conf: each sends only its own
  // participant's subtree, as the relay's bound writes would keep it anyway.
  void narrow() {
    const std::shared_ptr<relay_session> h = host.lock();
    if (conns.size() + (h && h->started() ? 1 : 0) < 2)
      return;
    if (h && h->started())
      h->own_writes_only();
    for (conn &c : conns)
      c.s->own_writes_only();
  }

  void pump() {
    std::lock_guard<std::mutex> lk(mu);
    for (const conn &c : conns) // a pump never changes the pool
      c.s->pump();
  }

  // The relay: session SCOPE holds alone: the document's own (HOST_SCOPE's), or a mounted
  // application's that no other application shares. An application on the document's session, or
  // sharing one, holds none.
  std::shared_ptr<relay_session> held(const std::string &scope, const std::string &host_scope) {
    std::lock_guard<std::mutex> lk(mu);
    if (scope == host_scope) {
      const std::shared_ptr<relay_session> h = host.lock();
      return h && h->started() ? h : nullptr;
    }
    for (const conn &c : conns)
      if (c.scopes.size() == 1 && *c.scopes.begin() == scope)
        return c.s;
    return nullptr;
  }
};

// Where relay_held_by finds the pool, and the document's scope.
struct held_relays_slot {
  static constexpr const char *app_slot = "cvc.ariadne.held-relays";
  std::mutex mu;
  std::weak_ptr<relay_pool> pool;
  std::string host_scope;
};

} // namespace

std::shared_ptr<relay_session> attach_relay(cvc::app &app, AppRuntime &rt, relay_join cli,
                                            std::function<void(const std::string &)> note) {
  register_relay_block(app);
  // The room and chat verbs on the relay's room (#1655), room-call with them, the byte streams, and
  // the links a document opens itself (relay_links.h, ARIADNE_CALLS.md §3.1).
  register_room_intrinsics(app);
  register_room_stream_intrinsics(app);
  auto session = std::make_shared<relay_session>(app);
  attach_relay_links(app, rt, session);
  auto pool = std::make_shared<relay_pool>(app);
  pool->cli = cli;
  pool->note = note;
  pool->host = session;
  std::weak_ptr<relay_session> weak = session;
  const std::string prefix = rt.prefix();
  // relay.status and relay.joins under the document's root.
  session->set_status_path(prefix.empty() ? std::string("relay") : prefix + ".relay");
  {
    held_relays_slot &h = app.slot<held_relays_slot>();
    std::lock_guard<std::mutex> lk(h.mu);
    h.pool = pool;
    h.host_scope = prefix;
  }
  rt.add_load_hook([weak, pool, cli, prefix, note](LoadResult &lr, const std::string &path) {
    const std::shared_ptr<relay_session> s = weak.lock();
    if (!s || s->started())
      return; // a reload keeps the relay it joined
    const Value *block = nullptr;
    for (const auto &[key, value] : lr.extras)
      if (key == "relay")
        block = &value;
    if (!block && cli.url.empty())
      return; // a local document
    const relay_join j = merged_join(block, path, cli);
    if (j.url.empty()) {
      // An optional block that names no URL, and no --relay: the document runs without a relay,
      // and its room-call raises unavailable, as after a lost one. Said once, not at each reload.
      show_no_relay(pool->app, prefix.empty() ? std::string("relay") : prefix + ".relay");
      if (note && !pool->said_none)
        note("relay: no URL given: running without a relay");
      pool->said_none = true;
      return;
    }
    const std::string how = start_join(*s, j);
    s->link_subscriptions(prefix);
    s->show_status(); // relay.status before init:, so a join under way is not taken for none
    pool->host_key = share_key(j, ScopePrincipal{});
    if (note)
      note("relay: " + how);
  });
  // transfix/libcvc#1683 each mounted application's relay: block, as it opens and closes.
  rt.add_mount_hook([pool](const Runtime::MountEvent &e) {
    if (e.opened)
      pool->open(e);
    else
      pool->close(e.scope);
  });
  rt.add_frame_hook([weak, pool] {
    if (const std::shared_ptr<relay_session> s = weak.lock())
      s->pump();
    pool->pump();
  });
  return session;
}

std::shared_ptr<relay_session> relay_held_by(cvc::app &app, const std::string &scope) {
  held_relays_slot &h = app.slot<held_relays_slot>();
  std::shared_ptr<relay_pool> pool;
  std::string host;
  {
    std::lock_guard<std::mutex> lk(h.mu);
    pool = h.pool.lock();
    host = h.host_scope;
  }
  return pool ? pool->held(scope, host) : nullptr;
}

std::shared_ptr<relay_session> attach_host_relay(cvc::app &app, AppRuntime &rt,
                                                 const HostOptions &o, const std::string &name,
                                                 bool join, std::string &error,
                                                 std::function<void(const std::string &)> note) {
  relay_join cli;
  cli.name = name;
  cli.url = o.relay;
  cli.room = o.relay_room; // "" = the block's, else standup
  if ((!o.relay_room.empty() || !o.relay_ca.empty()) && o.relay.empty()) {
    error = "--relay-room and --relay-ca go with --relay URL";
    return nullptr;
  }
  cli.credential = o.relay_credential;
  if (!o.relay_ca.empty()) {
    // An empty file is no CA: for wss:// it would mean the system's roots (as a block's ca:).
    if (!read_file(o.relay_ca, cli.ca_pem) || cli.ca_pem.empty()) {
      error = "--relay-ca: cannot read '" + o.relay_ca + "'";
      return nullptr;
    }
  }
  if (!o.relay.empty() && cli.credential.empty()) {
    if (const char *t = std::getenv("CVC_ARIADNE_ROOM_TOKEN"); t && *t)
      cli.token = t;
    // A relay's guest password (ID2), as its hash, where no room token is given.
    else if (const char *p = std::getenv("CVC_ARIADNE_GUEST_PASSWORD");
             p && *p && cvc::valid_guest_password(p))
      cli.token = cvc::guest_password_bearer(p);
  }
  if (!join) {
    register_relay_block(app);
    return std::make_shared<relay_session>(app);
  }
  return attach_relay(app, rt, std::move(cli), std::move(note));
}

} // namespace conference
} // namespace ariadne
} // namespace cvc
