/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Call rooms end to end through stock arisrv (docs/roadmap/ARIADNE_CALLS.md §2, CR1), run by
// calls_e2e.py:
//
//   arisrv_calls_e2e keys DIR
//       write DIR/keys.json, a test TX.WTF's call key set (a JWK Set), and DIR/tx.seed, its seed
//   arisrv_calls_e2e run DIR GRPC_ADDR WS_ADDR RCON_PASSWORD
//       mint tokens with DIR/tx.seed and run the clients against the relay
//   arisrv_calls_e2e mint DIR SEED_HEX URL CALL SUB [EXP_IN]
//       print a token for the device whose seed is SEED_HEX (CVC_DEVICE_KEY) dialing URL: its dk is
//       that device's key for URL (CR2's relay-open, an ari document's), expiring in EXP_IN s (120;
//       negative: expired)
//   arisrv_calls_e2e device-key SEED_HEX URL
//       print that device's key for URL in base64url (what relay-device-key answers)
//   arisrv_calls_e2e streams DIR GRPC_ADDR WS_ADDR
//       byte streams under arisrvx with tests/call_stream_hooks.py, which refuses every stream but
//       one tag: two members of call e2e3 stream to each other all the same (the program is not
//       asked), and two clients of the main room are refused and then admitted by it
//
// The clients: A1 (gRPC) and A2 (the WebSocket), members of call e2e1; B1 (gRPC), the one member
// of call e2e2; and M (the WebSocket), a client of the relay's main room, its admin by rcon. Each
// step checks what the clients got; the driver checks the relay's log. Exit 0 when every check
// holds, else 1 after saying which failed.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cvc/ariadne/conference/call_e2ee.h>
#include <cvc/ariadne/conference/call_frame.h>
#include <cvc/ariadne/conference/room_calls.h>
#include <cvc/ariadne/conference/room_net.h> // read_participant_device_key
#include <cvc/ariadne/conference/room_streams.h>
#include <cvc/core/app.h>
#include <cvc/net/call_token.h>
#include <cvc/net/oidc.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_device_key.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_transport_grpc.h>
#include <cvc/state/state_transport_ws.h>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>

namespace {

namespace se = cvc::state_exec;
namespace rc = cvc::ariadne::conference;
using namespace std::chrono_literals;

const char *kIssuer = "https://txwtf.test";
const char *kAudience = "wss://relay.test/e2e";
const char *kRoom = "ctest";

int failures = 0;
#define CHECK(cond, what)                                                                          \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      std::fprintf(stderr, "calls_e2e: FAILED: %s (%s, line %d)\n", what, #cond, __LINE__);        \
      ++failures;                                                                                  \
    } else {                                                                                       \
      std::printf("calls_e2e: ok: %s\n", what);                                                    \
    }                                                                                              \
    std::fflush(stdout);                                                                           \
  } while (0)

std::string b64(const std::string &bytes) { return cvc::net::oidc::base64url_encode(bytes); }

std::string hex(const std::string &bytes) {
  static constexpr char d[] = "0123456789abcdef";
  std::string out;
  for (unsigned char c : bytes) {
    out.push_back(d[c >> 4]);
    out.push_back(d[c & 15]);
  }
  return out;
}
std::string unhex(const std::string &text) {
  std::string out;
  for (std::size_t i = 0; i + 1 < text.size(); i += 2)
    out.push_back(static_cast<char>(std::stoi(text.substr(i, 2), nullptr, 16)));
  return out;
}

template <typename Pred> bool wait_until(Pred pred, std::chrono::milliseconds to = 8000ms) {
  const auto deadline = std::chrono::steady_clock::now() + to;
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred())
      return true;
    std::this_thread::sleep_for(10ms);
  }
  return pred();
}

std::string value_at(cvc::app &a, const std::string &path) {
  cvc::state *n = a.root().findDescendant(path);
  return n ? n->value() : std::string();
}
bool has(cvc::app &a, const std::string &path) { return a.root().findDescendant(path) != nullptr; }
std::string part(const std::string &room, const std::string &pid, const std::string &rest) {
  return "conf.rooms." + room + ".participants." + pid + "." + rest;
}

std::shared_ptr<const cvc::state_device_signer> tx_signer(const std::string &seed) {
  return cvc::state_device_signer::derive(seed, "txwtf.test");
}

struct minter {
  std::shared_ptr<const cvc::state_device_signer> tx;
  int jtis = 0;
  std::string token(const std::string &call, const std::string &sub, const std::string &dk,
                    bool guest = false, std::int64_t exp_in = 120, bool forge = false) {
    const std::int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
    const std::int64_t iat = exp_in > 0 ? now : now + exp_in - 100;
    const std::string header = R"({"alg":"EdDSA","typ":"cvc-call+jwt","kid":"e2e-1"})";
    const std::string payload = std::string(R"({"iss":")") + kIssuer + R"(","aud":")" + kAudience +
                                R"(","call":")" + call + R"(","sub":")" + sub + R"(","name":"n)" +
                                sub + R"(","guest":)" + (guest ? "true" : "false") + R"(,"dk":")" +
                                b64(dk) + R"(","max":8,"media":"video","iat":)" +
                                std::to_string(iat) + R"(,"exp":)" + std::to_string(now + exp_in) +
                                R"(,"jti":"e2e)" + std::to_string(++jtis) + "-" +
                                hex(cvc::device_random_bytes(8)) + R"("})";
    const std::string signing = b64(header) + "." + b64(payload);
    std::string sig = tx->sign(signing);
    if (forge)
      sig[5] = static_cast<char>(sig[5] ^ 0x10);
    return signing + "." + b64(sig);
  }
};

// An open a client sent, and its outcome once the receiver accepts it or the relay refuses it.
struct pending_open {
  std::string handle;
  std::mutex mu;
  std::optional<rc::room_stream_client::outcome> out;
  std::optional<rc::room_stream_client::outcome> wait(std::chrono::milliseconds to = 8000ms) {
    wait_until(
        [&] {
          std::lock_guard<std::mutex> lk(mu);
          return out.has_value();
        },
        to);
    std::lock_guard<std::mutex> lk(mu);
    return out;
  }
};

// One client of the relay: over gRPC or the WebSocket, a call member when it holds a token (ROOM
// is then its call's room, for its byte streams).
struct client {
  client(std::string pid_, bool grpc_, std::string room_ = kRoom)
      : pid(std::move(pid_)), grpc(grpc_), room(std::move(room_)) {
    shard = std::make_unique<cvc::state_cluster_shard>(app, "conf", pid);
    shard->add_interest("conf");
    shard->set_enforce_interest(true);
    shard->attach();
    std::string seed = "e2e-device-" + pid;
    seed.resize(32, '#');
    signer = cvc::state_device_signer::derive(seed, "relay");
    streams = std::make_shared<rc::room_stream_client>(room, pid);
  }
  ~client() {
    calls.reset();
    streams->detach("the client is done");
    if (g) {
      g->stop();
      g->unregister_shard(shard.get());
    }
    if (w) {
      w->stop();
      w->unregister_shard(shard.get());
    }
    shard->detach();
  }
  bool connect(const std::string &addr, const std::string &token) {
    const std::string bearer = token.empty() ? std::string() : "cvc-call." + token;
    const auto on_media = [this](const cvc::media_frame &f) {
      {
        std::lock_guard<std::mutex> lk(mu);
        ++media[f.origin_node_id + "/" + f.stream_id];
      }
      if (watch)
        watch(f);
    };
    const auto on_stream = [s = streams](cvc::relay_stream_frame &&f) {
      s->on_frame(std::move(f));
    };
    if (grpc) {
      g = std::make_unique<cvc::state_transport_grpc>();
      g->set_auth_config({std::string(), bearer});
      g->set_device_id("e2e-" + pid);
      g->set_device_signer(signer);
      g->start("127.0.0.1:0", pid, "conf");
      g->register_shard(shard.get());
      g->set_on_media(on_media);
      g->set_on_stream_frame(on_stream);
      shard->set_transport(g.get());
      streams->attach(
          [t = g.get()](cvc::relay_stream_frame f) { return t->send_stream_frame(std::move(f)); });
      return g->connect_to_peer(addr, 4000ms);
    }
    w = std::make_unique<cvc::state_transport_ws>();
    w->set_auth_config({std::string(), bearer});
    w->set_device_id("e2e-" + pid);
    w->set_device_signer(signer);
    w->register_shard(shard.get());
    w->set_on_media(on_media);
    w->set_media_backlog_drop(0);
    w->set_on_stream_frame(on_stream);
    shard->set_transport(w.get());
    streams->attach(
        [t = w.get()](cvc::relay_stream_frame f) { return t->send_stream_frame(std::move(f)); });
    return w->connect_to_peer("ws://" + addr, 4000ms);
  }
  cvc::state_transport *tp() { return g ? static_cast<cvc::state_transport *>(g.get()) : w.get(); }
  void write(const std::string &path, const std::string &v) {
    cvc::state &n = app.root()(path);
    n.touch();
    n.value(v);
    tp()->pump_all();
  }
  std::function<void(const cvc::media_frame &)> watch; // each frame from the relay, as it came
  void send_media(const std::string &stream_id) {
    cvc::media_frame f;
    f.origin_node_id = pid;
    f.stream_id = stream_id;
    f.codec = stream_id == "mic" ? "f32" : "mjpeg";
    f.seq = ++seq;
    f.payload.assign(300, 1);
    if (g)
      g->publish_media_frame(f);
    else
      w->publish_media_frame(f);
  }
  int got(const std::string &from, const std::string &stream_id) {
    std::lock_guard<std::mutex> lk(mu);
    const auto it = media.find(from + "/" + stream_id);
    return it == media.end() ? 0 : it->second;
  }
  // A room-call from this client, waited for: its outcome.
  rc::room_call_client::outcome call(const std::string &fn, se::value_t args) {
    if (!calls)
      calls = std::make_unique<rc::room_call_client>(*shard, kRoom, pid);
    std::mutex m;
    std::optional<rc::room_call_client::outcome> out;
    calls->call(fn, std::move(args), se::make_dict(), std::string(), 5.0,
                [&](const rc::room_call_client::outcome &o) {
                  std::lock_guard<std::mutex> lk(m);
                  out = o;
                });
    wait_until([&] {
      std::lock_guard<std::mutex> lk(m);
      return out.has_value();
    });
    std::lock_guard<std::mutex> lk(m);
    if (!out) {
      rc::room_call_client::outcome none;
      none.code = "timeout";
      return none;
    }
    return *out;
  }
  // A byte stream to TO with TAG, sent once (a refusal is final).
  std::shared_ptr<pending_open> open_to(const std::string &to, const std::string &tag) {
    auto p = std::make_shared<pending_open>();
    rc::room_stream_client::open_options o;
    o.tag = tag;
    o.retry = false;
    std::string error;
    p->handle = streams->open(
        to, "calls_e2e", o,
        [p](const rc::room_stream_client::outcome &x) {
          std::lock_guard<std::mutex> lk(p->mu);
          p->out = x;
        },
        &error);
    if (p->handle.empty()) {
      rc::room_stream_client::outcome bad;
      bad.code = "error";
      bad.reason = error;
      std::lock_guard<std::mutex> lk(p->mu);
      p->out = bad;
    }
    return p;
  }

  std::string pid;
  bool grpc;
  std::string room;
  cvc::app app;
  std::unique_ptr<cvc::state_cluster_shard> shard;
  std::shared_ptr<const cvc::state_device_signer> signer;
  std::unique_ptr<cvc::state_transport_grpc> g;
  std::unique_ptr<cvc::state_transport_ws> w;
  std::unique_ptr<rc::room_call_client> calls;
  std::shared_ptr<rc::room_stream_client> streams;
  std::mutex mu;
  std::map<std::string, int> media;
  std::int64_t seq = 0;
};

// FROM streams BYTES to TO with TAG: TO takes the offer and accepts it, the bytes arrive, and
// FROM's close ends it `done` at TO. False, with WHY, at the first step that fails.
bool stream_between(client &from, client &to, const std::string &tag, const std::string &bytes,
                    std::string &why) {
  const std::shared_ptr<pending_open> p = from.open_to(to.pid, tag);
  rc::room_stream_client::offer offer;
  if (!wait_until([&] { return to.streams->take_offer(offer); })) {
    const auto o = p->wait(100ms);
    why = o ? "no offer: the open ended " + o->code + ": " + o->reason : "no offer came";
    return false;
  }
  if (offer.from_pid != from.pid || offer.tag != tag) {
    why = "the offer was " + offer.from_pid + "'s, tag " + offer.tag;
    return false;
  }
  std::string error;
  if (!to.streams->accept(offer.handle, 1u << 16, error)) {
    why = "the accept failed: " + error;
    return false;
  }
  const auto o = p->wait();
  if (!o || !o->ok) {
    why = o ? "the open ended " + o->code + ": " + o->reason : "the open had no answer";
    return false;
  }
  std::size_t taken = 0;
  if (!from.streams->send(p->handle, bytes, taken, error) || taken != bytes.size()) {
    why = "the send took " + std::to_string(taken) + " bytes " + error;
    return false;
  }
  std::string got;
  wait_until([&] {
    got += to.streams->read(offer.handle).bytes;
    return got.size() >= bytes.size();
  });
  if (got != bytes) {
    why = std::to_string(got.size()) + " of the bytes came";
    return false;
  }
  from.streams->close(p->handle, "", "");
  std::string code;
  wait_until([&] {
    const rc::room_stream_client::read_result r = to.streams->read(offer.handle);
    code = r.ended ? r.code : std::string();
    return r.ended;
  });
  if (code != "done") {
    why = "the stream ended " + (code.empty() ? std::string("never") : code) + " at " + to.pid;
    return false;
  }
  return true;
}

// The first room of server.calls' list with id ID; nullptr when none.
const se::value_t *room_in(const se::value_t &list, const std::string &id) {
  const se::list_ptr *l = std::get_if<se::list_ptr>(&list.v);
  if (!l || !*l)
    return nullptr;
  for (const se::value_t &r : **l)
    if (const se::value_t *v = se::field(r, "id"))
      if (const std::string *s = std::get_if<std::string>(&v->v); s && *s == id)
        return &r;
  return nullptr;
}
std::int64_t int_of(const se::value_t *dict, const char *key) {
  const se::value_t *v = dict ? se::field(*dict, key) : nullptr;
  const std::int64_t *i = v ? std::get_if<std::int64_t>(&v->v) : nullptr;
  return i ? *i : -1;
}

int keys(const std::string &dir) {
  const std::string seed = cvc::device_random_bytes(32);
  const auto tx = tx_signer(seed);
  if (!tx) {
    std::fprintf(stderr, "calls_e2e: no device keys in this build\n");
    return 77;
  }
  std::ofstream(dir + "/tx.seed") << hex(seed) << "\n";
  std::ofstream(dir + "/keys.json")
      << R"({"keys":[{"kty":"OKP","crv":"Ed25519","alg":"EdDSA","use":"sig","kid":"e2e-1","x":")"
      << b64(tx->public_key()) << R"("}]})" << "\n";
  return 0;
}

int run(const std::string &dir, const std::string &grpc_addr, const std::string &ws_addr,
        const std::string &rcon) {
  std::string seed;
  std::ifstream(dir + "/tx.seed") >> seed;
  minter mint{tx_signer(unhex(seed))};
  if (!mint.tx) {
    std::fprintf(stderr, "calls_e2e: no TX.WTF key\n");
    return 1;
  }
  client A1("A1", true), A2("A2", false), B1("B1", true), M("M", false);
  CHECK(A1.connect(grpc_addr, mint.token("e2e1", "41", A1.signer->public_key())),
        "A1 dials gRPC with its token");
  CHECK(A2.connect(ws_addr, mint.token("e2e1", "guest:42", A2.signer->public_key(), true)),
        "A2 dials the WebSocket with its token");
  CHECK(B1.connect(grpc_addr, mint.token("e2e2", "51", B1.signer->public_key())),
        "B1 dials gRPC with its token");
  CHECK(M.connect(ws_addr, std::string()), "M dials the main room");
  M.write(part(kRoom, "M", "presence.joined"), "1");

  CHECK(wait_until([&] {
          return value_at(A1.app, part("call-e2e1", "A2", "presence.joined")) == "1" &&
                 value_at(A2.app, part("call-e2e1", "A1", "presence.joined")) == "1" &&
                 value_at(B1.app, part("call-e2e2", "B1", "presence.joined")) == "1";
        }),
        "each member is joined in its call's room");
  CHECK(value_at(A1.app, part("call-e2e1", "A2", "call.sub")) == "guest:42" &&
            value_at(A1.app, part("call-e2e1", "A2", "call.guest")) == "1" &&
            value_at(A1.app, part("call-e2e1", "A2", "profile.name")) == "nguest:42" &&
            !value_at(A1.app, part("call-e2e1", "A2", "call.token")).empty(),
        "the relay wrote A2's sub, guest, name and token in the room");
  CHECK(wait_until([&] { return !value_at(A1.app, part("call-e2e1", "A2", "device")).empty(); }),
        "and its device tag");
  CHECK(wait_until([&] {
          return cvc::ariadne::conference::read_participant_device_key(A1.app, "call-e2e1", "A2") ==
                 A2.signer->public_key();
        }),
        "and its device key, the one its token named (dk)");

  A1.write(part("call-e2e1", "A1", "call.hello"), "h1");
  CHECK(wait_until([&] { return value_at(A2.app, part("call-e2e1", "A1", "call.hello")) == "h1"; }),
        "A1's own write reaches A2");
  std::this_thread::sleep_for(500ms);
  CHECK(!has(B1.app, "conf.rooms.call-e2e1") && !has(M.app, "conf.rooms.call-e2e1") &&
            !has(M.app, "conf.rooms.call-e2e2"),
        "no other call and not the main room sees a call's room");
  CHECK(!has(A1.app, "conf.rooms." + std::string(kRoom)) && !has(A2.app, "conf.rooms.call-e2e2") &&
            !has(B1.app, "conf.rooms." + std::string(kRoom)),
        "a member sees neither the main room nor another call");

  for (int i = 0; i < 5; ++i) {
    A1.send_media("mic");
    A1.send_media("camera");
    B1.send_media("mic");
    M.send_media("mic");
    M.send_media("camera");
    std::this_thread::sleep_for(30ms);
  }
  CHECK(wait_until([&] { return A2.got("A1", "mic") == 5 && A2.got("A1", "camera") == 5; }),
        "A1's mic and camera reach A2, across gRPC and the WebSocket");
  std::this_thread::sleep_for(500ms);
  CHECK(B1.got("A1", "mic") == 0 && M.got("A1", "mic") == 0 && M.got("A1", "camera") == 0,
        "A1's media reaches no one outside its room");
  CHECK(A1.got("B1", "mic") == 0 && A2.got("B1", "mic") == 0 && M.got("B1", "mic") == 0,
        "B1's media stays in its room");
  CHECK(A1.got("M", "mic") == 0 && A2.got("M", "camera") == 0 && B1.got("M", "mic") == 0,
        "the main room's media reaches no call");

  // The refusals the driver finds in the relay's log.
  client X("X", false), Y("Y", true);
  CHECK(!X.connect(ws_addr, mint.token("e2e1", "60", X.signer->public_key(), false, -60)),
        "an expired token's upgrade is refused");
  Y.connect(grpc_addr, mint.token("e2e1", "61", Y.signer->public_key(), false, 120, true));
  std::this_thread::sleep_for(500ms);
  CHECK(!has(Y.app, "conf"), "a forged token's stream is sent nothing");

  // The admin's view.
  rc::room_call_client::outcome o = M.call("server.calls", se::make_list());
  CHECK(!o.ok && o.code == "forbidden", "server.calls is an admin's");
  o = M.call("server.rcon", se::make_list({se::value_t(rcon)}));
  CHECK(o.ok, "M logs in by rcon");
  o = M.call("server.calls", se::make_list());
  CHECK(o.ok, "server.calls answers");
  const se::value_t *e1 = o.ok ? room_in(o.value, "e2e1") : nullptr;
  const se::value_t *e2 = o.ok ? room_in(o.value, "e2e2") : nullptr;
  CHECK(e1 && e2 && int_of(e1, "members") == 2 && int_of(e2, "members") == 1,
        "server.calls lists both rooms and their members");
  o = M.call("server.clients", se::make_list());
  bool saw_guest = false, saw_41 = false;
  if (const se::list_ptr *l = o.ok ? std::get_if<se::list_ptr>(&o.value.v) : nullptr; l && *l)
    for (const se::value_t &rec : **l) {
      const se::value_t *call = se::field(rec, "call"), *sub = se::field(rec, "sub"),
                        *guest = se::field(rec, "guest");
      const std::string *c = call ? std::get_if<std::string>(&call->v) : nullptr;
      const std::string *s = sub ? std::get_if<std::string>(&sub->v) : nullptr;
      const bool *gst = guest ? std::get_if<bool>(&guest->v) : nullptr;
      saw_guest = saw_guest || (c && *c == "e2e1" && s && *s == "guest:42" && gst && *gst);
      saw_41 = saw_41 || (c && *c == "e2e1" && s && *s == "41" && gst && !*gst);
    }
  CHECK(saw_guest && saw_41, "server.clients shows the members' call, sub and guest");

  // Leaving, and a room dropped after its grace (the driver gives --call-grace-s 1).
  A2.w->stop();
  CHECK(wait_until(
            [&] { return value_at(A1.app, part("call-e2e1", "A2", "presence.joined")) == "0"; }),
        "A2 leaving is marked in the room");
  B1.g->stop();
  CHECK(wait_until(
            [&] {
              rc::room_call_client::outcome now = M.call("server.calls", se::make_list());
              return now.ok && room_in(now.value, "e2e2") == nullptr &&
                     room_in(now.value, "e2e1") != nullptr;
            },
            10000ms),
        "e2e2 is dropped after its grace, e2e1 stays");
  std::printf("calls_e2e: %s\n", failures ? "FAILED" : "PASSED");
  std::fflush(stdout);
  return failures ? 1 : 0;
}

// Byte streams under arisrvx with tests/call_stream_hooks.py, whose @stream_admit refuses every tag
// but "main-ok" and whose hooks print each open asked about and each stream closed. A call room's
// streams are not the program's: A1 and A2 stream to each other with a tag it would refuse, and the
// driver checks it printed nothing about them. The main room's are: M1's open to M2 with that tag
// is refused, and the one it allows goes through and is heard closing.
int streams_run(const std::string &dir, const std::string &grpc_addr, const std::string &ws_addr) {
  std::string seed;
  std::ifstream(dir + "/tx.seed") >> seed;
  minter mint{tx_signer(unhex(seed))};
  if (!mint.tx) {
    std::fprintf(stderr, "calls_e2e: no TX.WTF key\n");
    return 1;
  }
  client A1("A1", true, "call-e2e3"), A2("A2", false, "call-e2e3"), M1("M1", false), M2("M2", true);
  CHECK(A1.connect(grpc_addr, mint.token("e2e3", "71", A1.signer->public_key())),
        "A1 dials gRPC with its token");
  CHECK(A2.connect(ws_addr, mint.token("e2e3", "72", A2.signer->public_key())),
        "A2 dials the WebSocket with its token");
  CHECK(M1.connect(ws_addr, std::string()), "M1 dials the main room");
  CHECK(M2.connect(grpc_addr, std::string()), "M2 dials the main room");
  M1.write(part(kRoom, "M1", "presence.joined"), "1");
  M2.write(part(kRoom, "M2", "presence.joined"), "1");
  CHECK(wait_until([&] {
          return value_at(A1.app, part("call-e2e3", "A2", "presence.joined")) == "1" &&
                 value_at(A2.app, part("call-e2e3", "A1", "presence.joined")) == "1" &&
                 value_at(M1.app, part(kRoom, "M2", "presence.joined")) == "1" &&
                 value_at(M2.app, part(kRoom, "M1", "presence.joined")) == "1";
        }),
        "the members are joined in the call's room, and M1 and M2 in the main room");
  std::this_thread::sleep_for(500ms); // the relay reads its roster for streams 5 times a second

  std::string why;
  const bool call_stream = stream_between(A1, A2, "deny-me", std::string(1000, 'c'), why);
  if (!call_stream)
    std::fprintf(stderr, "calls_e2e: the call room's stream: %s\n", why.c_str());
  CHECK(call_stream, "A1 streams to A2 in their call's room, with a tag the program refuses");
  const std::shared_ptr<pending_open> refused = M1.open_to("M2", "deny-me");
  const auto o = refused->wait();
  CHECK(o && !o->ok && o->code == "refused" && o->reason == "denied deny-me",
        "the program refuses M1's stream to M2 in the main room");
  why.clear();
  const bool admitted = stream_between(M1, M2, "main-ok", std::string(1000, 'm'), why);
  if (!admitted)
    std::fprintf(stderr, "calls_e2e: the main room's stream: %s\n", why.c_str());
  CHECK(admitted, "and admits the one it allows");
  std::printf("calls_e2e: %s\n", failures ? "FAILED" : "PASSED");
  std::fflush(stdout);
  return failures ? 1 : 0;
}

} // namespace

// `third`: a third member of CALL's room, joining two others (call_media_arigl.ari's, end-to-end
// encrypted) and then leaving (it may come first: it waits for them). It is a real member: its own
// token, hello and keys (call_e2ee), so the two rekey for it as it comes and as it goes, and their
// safety codes change and change back. While it is there it checks every frame as the relay
// delivered it: each is SFrame-shaped (a header that parses, a tag after it) and none is the clear
// media (a JPEG's start); and once it opens a member's first frame it opens nearly all that
// member's after (kOpenedShare: ciphertext and f32 audio are alike in shape, so the shape alone
// proves little). It leaves once it has opened frames from both, and held HOLD_S seconds more.
int third(const std::string &dir, const std::string &grpc_addr, const std::string &call,
          double hold_s) {
  std::string seed;
  std::ifstream(dir + "/tx.seed") >> seed;
  minter mint{tx_signer(unhex(seed))};
  std::stringstream keys_text;
  keys_text << std::ifstream(dir + "/keys.json").rdbuf();
  std::string why;
  const std::optional<cvc::net::call_key_set> keys =
      cvc::net::parse_call_keys(keys_text.str(), &why);
  if (!mint.tx || !keys) {
    std::fprintf(stderr, "calls_e2e third: no keys (%s)\n", why.c_str());
    return 1;
  }
  const std::string room = std::string("call-") + call;
  // What its watch writes, declared before the client so that it outlives it: ~client stops the
  // transports, which may deliver a frame meanwhile.
  std::mutex mu;
  std::map<std::string, int> raw, opened, since_first; // since_first: from its first opened on
  int clear = 0, shapeless = 0;
  bool leaving = false; // its e2ee stopping: nothing opens from then
  std::shared_ptr<rc::call_e2ee> e2ee;
  client c("n83", /*grpc=*/true, room);
  c.watch = [&](const cvc::media_frame &f) {
    std::uint64_t kid = 0, ctr = 0;
    std::size_t hb = 0;
    const std::string_view p(reinterpret_cast<const char *>(f.payload.data()), f.payload.size());
    const bool shaped =
        rc::call_sframe_parse(p, kid, ctr, hb) && f.payload.size() >= hb + rc::kCallFrameTagBytes;
    const bool jpeg = f.payload.size() >= 2 && f.payload[0] == 0xFF && f.payload[1] == 0xD8;
    std::shared_ptr<rc::call_e2ee> e;
    {
      std::lock_guard<std::mutex> lk(mu);
      ++raw[f.origin_node_id];
      clear += jpeg ? 1 : 0;
      shapeless += shaped ? 0 : 1;
      e = e2ee;
    }
    cvc::media_frame plain = f;
    const bool open = e && e->open(plain);
    std::lock_guard<std::mutex> lk(mu);
    if (leaving)
      return;
    opened[f.origin_node_id] += open ? 1 : 0;
    since_first[f.origin_node_id] += opened[f.origin_node_id] > 0 ? 1 : 0;
  };
  const std::string token = mint.token(call, "83", c.signer->public_key());
  if (!c.connect(grpc_addr, token)) {
    std::fprintf(stderr, "calls_e2e third: could not connect\n");
    return 1;
  }
  rc::call_e2ee::options o;
  o.call = call;
  o.room = room;
  o.pid = "n83";
  o.base = "third";
  o.token = token;
  o.issuer = kIssuer;
  o.keys = *keys;
  o.signer = c.signer;
  {
    std::unique_ptr<rc::call_e2ee> made = rc::call_e2ee::make(c.app, o, why);
    if (!made) {
      std::fprintf(stderr, "calls_e2e third: no e2ee: %s\n", why.c_str());
      return 1;
    }
    std::lock_guard<std::mutex> lk(mu);
    e2ee = std::move(made);
  }
  const auto t0 = std::chrono::steady_clock::now();
  const auto secs = [&] {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  };
  double both_at = -1.0;
  while (secs() < 120.0) {
    c.tp()->pump_all();
    e2ee->step(secs());
    {
      // The two members' pids are the relay's (call_...), not their tokens' names: any two.
      std::lock_guard<std::mutex> lk(mu);
      int members = 0;
      for (const auto &[pid, n] : opened)
        members += n >= 5 ? 1 : 0;
      if (both_at < 0.0 && members >= 2)
        both_at = secs();
    }
    if (both_at >= 0.0 && secs() - both_at >= hold_s)
      break;
    std::this_thread::sleep_for(50ms);
  }
  {
    std::lock_guard<std::mutex> lk(mu);
    leaving = true;
  }
  e2ee->stop();
  std::lock_guard<std::mutex> lk(mu);
  constexpr double kOpenedShare = 0.95;
  bool most = true;
  for (const auto &[pid, n] : raw) {
    std::printf("calls_e2e third: frames from %s %d (opened %d of the %d from its first opened)\n",
                pid.c_str(), n, opened[pid], since_first[pid]);
    if (opened[pid] > 0 && opened[pid] < kOpenedShare * since_first[pid])
      most = false;
  }
  std::printf("calls_e2e third: clear %d, not SFrame-shaped %d\n", clear, shapeless);
  if (!most)
    std::printf("calls_e2e third: opened less than %.0f%% of a member's frames once it had keys\n",
                kOpenedShare * 100);
  const bool ok = both_at >= 0.0 && clear == 0 && shapeless == 0 && most;
  std::printf("calls_e2e third: %s\n", ok ? "PASSED" : "FAILED");
  std::fflush(stdout);
  return ok ? 0 : 1;
}

int main(int argc, char **argv) {
  const std::string cmd = argc > 1 ? argv[1] : "";
  if (cmd == "keys" && argc == 3)
    return keys(argv[2]);
  if ((cmd == "mint" && (argc == 7 || argc == 8)) || (cmd == "device-key" && argc == 4)) {
    const std::string seed = unhex(argv[cmd == "mint" ? 3 : 2]);
    const std::string url = argv[cmd == "mint" ? 4 : 3];
    const auto device = cvc::state_device_signer::derive(seed, url);
    if (!device)
      return 77;
    if (cmd == "device-key") {
      std::printf("%s\n", b64(device->public_key()).c_str());
      return 0;
    }
    std::string tx;
    std::ifstream(std::string(argv[2]) + "/tx.seed") >> tx;
    minter mint{tx_signer(unhex(tx))};
    const std::int64_t exp_in = argc == 8 ? std::stoll(argv[7]) : 120;
    std::printf("%s\n", mint.token(argv[5], argv[6], device->public_key(), false, exp_in).c_str());
    return 0;
  }
  if (cmd == "run" && argc == 6)
    return run(argv[2], argv[3], argv[4], argv[5]);
  if (cmd == "streams" && argc == 5)
    return streams_run(argv[2], argv[3], argv[4]);
  if (cmd == "third" && argc == 6)
    return third(argv[2], argv[3], argv[4], std::stod(argv[5]));
  std::fprintf(stderr, "usage: arisrv_calls_e2e keys DIR | run DIR GRPC_ADDR WS_ADDR RCON | mint "
                       "DIR SEED_HEX URL CALL SUB [EXP_IN] | device-key SEED_HEX URL | streams DIR "
                       "GRPC_ADDR WS_ADDR | third DIR GRPC_ADDR CALL HOLD_S\n");
  return 2;
}
