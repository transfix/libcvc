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
//
// The clients: A1 (gRPC) and A2 (the WebSocket), members of call e2e1; B1 (gRPC), the one member
// of call e2e2; and M (the WebSocket), a client of the relay's main room, its admin by rcon. Each
// step checks what the clients got; the driver checks the relay's log. Exit 0 when every check
// holds, else 1 after saying which failed.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cvc/ariadne/conference/room_calls.h>
#include <cvc/ariadne/conference/room_net.h> // read_participant_device_key
#include <cvc/core/app.h>
#include <cvc/net/oidc.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_device_key.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_transport_grpc.h>
#include <cvc/state/state_transport_ws.h>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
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

// One client of the relay: over gRPC or the WebSocket, a call member when it holds a token.
struct client {
  client(std::string pid_, bool grpc_) : pid(std::move(pid_)), grpc(grpc_) {
    shard = std::make_unique<cvc::state_cluster_shard>(app, "conf", pid);
    shard->add_interest("conf");
    shard->set_enforce_interest(true);
    shard->attach();
    std::string seed = "e2e-device-" + pid;
    seed.resize(32, '#');
    signer = cvc::state_device_signer::derive(seed, "relay");
  }
  ~client() {
    calls.reset();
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
      std::lock_guard<std::mutex> lk(mu);
      ++media[f.origin_node_id + "/" + f.stream_id];
    };
    if (grpc) {
      g = std::make_unique<cvc::state_transport_grpc>();
      g->set_auth_config({std::string(), bearer});
      g->set_device_id("e2e-" + pid);
      g->set_device_signer(signer);
      g->start("127.0.0.1:0", pid, "conf");
      g->register_shard(shard.get());
      g->set_on_media(on_media);
      shard->set_transport(g.get());
      return g->connect_to_peer(addr, 4000ms);
    }
    w = std::make_unique<cvc::state_transport_ws>();
    w->set_auth_config({std::string(), bearer});
    w->set_device_id("e2e-" + pid);
    w->set_device_signer(signer);
    w->register_shard(shard.get());
    w->set_on_media(on_media);
    w->set_media_backlog_drop(0);
    shard->set_transport(w.get());
    return w->connect_to_peer("ws://" + addr, 4000ms);
  }
  cvc::state_transport *tp() { return g ? static_cast<cvc::state_transport *>(g.get()) : w.get(); }
  void write(const std::string &path, const std::string &v) {
    cvc::state &n = app.root()(path);
    n.touch();
    n.value(v);
    tp()->pump_all();
  }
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

  std::string pid;
  bool grpc;
  cvc::app app;
  std::unique_ptr<cvc::state_cluster_shard> shard;
  std::shared_ptr<const cvc::state_device_signer> signer;
  std::unique_ptr<cvc::state_transport_grpc> g;
  std::unique_ptr<cvc::state_transport_ws> w;
  std::unique_ptr<rc::room_call_client> calls;
  std::mutex mu;
  std::map<std::string, int> media;
  std::int64_t seq = 0;
};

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

} // namespace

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
  std::fprintf(stderr, "usage: arisrv_calls_e2e keys DIR | run DIR GRPC_ADDR WS_ADDR RCON | mint "
                       "DIR SEED_HEX URL CALL SUB [EXP_IN] | device-key SEED_HEX URL\n");
  return 2;
}
