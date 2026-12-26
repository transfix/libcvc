/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Native clients of a relay serving grpcs://, for tls_reload.py (the arisrv_tls_reload ctest):
//
//   arisrv_tls_reload_client available
//       exit 0 where this build checks a certificate and key (OpenSSL), else 77
//   arisrv_tls_reload_client join ADDR CA_PEM
//       a client of the main room dials grpcs://ADDR trusting CA_PEM alone: exit 0 when it joins,
//       1 when it is refused
//   arisrv_tls_reload_client hold ADDR CA_PEM
//       two clients of the main room, J1 and J2, join trusting CA_PEM alone and stay. Each line
//       read from stdin is a value J1 writes and J2 must see. One line is printed for each:
//       "tls_reload: link ok VALUE", or a FAILED line when it does not cross. Exit 0 at the end of
//       stdin when every value crossed, else 1
//
// ADDR is localhost:PORT, the name the relay's certificate has.

#include <chrono>
#include <cstdio>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_device_key.h>
#include <cvc/state/state_tls_identity.h>
#include <cvc/state/state_transport_grpc.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>

namespace {

using namespace std::chrono_literals;

const char *kRoom = "ctest";

template <typename Pred> bool wait_until(Pred pred, std::chrono::milliseconds to = 8000ms) {
  const auto deadline = std::chrono::steady_clock::now() + to;
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred())
      return true;
    std::this_thread::sleep_for(10ms);
  }
  return pred();
}

std::string part(const std::string &pid, const std::string &rest) {
  return std::string("conf.rooms.") + kRoom + ".participants." + pid + "." + rest;
}

// One client of the relay's main room over gRPC, trusting one CA.
struct client {
  explicit client(std::string pid_) : pid(std::move(pid_)) {
    shard = std::make_unique<cvc::state_cluster_shard>(app, "conf", pid);
    shard->add_interest("conf");
    shard->set_enforce_interest(true);
    shard->attach();
    std::string seed = "tls-reload-device-" + pid;
    seed.resize(32, '#');
    signer = cvc::state_device_signer::derive(seed, "relay");
  }
  ~client() {
    if (g) {
      g->stop();
      g->unregister_shard(shard.get());
    }
    shard->detach();
  }
  bool join(const std::string &addr, const std::string &ca_pem) {
    g = std::make_unique<cvc::state_transport_grpc>();
    g->set_tls_config({std::string(), std::string(), ca_pem, false, false, nullptr});
    g->set_device_id("tls-reload-" + pid);
    g->set_device_signer(signer);
    g->start("127.0.0.1:0", pid, "conf");
    g->register_shard(shard.get());
    shard->set_transport(g.get());
    return g->connect_to_peer(addr, 4000ms);
  }
  void write(const std::string &path, const std::string &v) {
    cvc::state &n = app.root()(path);
    n.touch();
    n.value(v);
    g->pump_all();
  }
  std::string read(const std::string &path) {
    cvc::state *n = app.root().findDescendant(path);
    return n ? n->value() : std::string();
  }

  std::string pid;
  cvc::app app;
  std::unique_ptr<cvc::state_cluster_shard> shard;
  std::shared_ptr<const cvc::state_device_signer> signer;
  std::unique_ptr<cvc::state_transport_grpc> g;
};

bool read_file(const std::string &path, std::string &out) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return false;
  out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return !out.empty();
}

int hold(const std::string &addr, const std::string &ca) {
  client j1("J1"), j2("J2");
  if (!j1.join(addr, ca) || !j2.join(addr, ca)) {
    std::printf("tls_reload: FAILED: J1 and J2 did not join %s\n", addr.c_str());
    return 1;
  }
  const auto crosses = [&](const std::string &v) {
    j1.write(part("J1", "presence.n"), v);
    return wait_until([&] { return j2.read(part("J1", "presence.n")) == v; });
  };
  if (!crosses("joined")) {
    std::printf("tls_reload: FAILED: J1's first write did not reach J2\n");
    return 1;
  }
  std::printf("tls_reload: joined\n");
  std::fflush(stdout);
  int failures = 0;
  for (std::string line; std::getline(std::cin, line);) {
    if (line.empty())
      continue;
    if (crosses(line)) {
      std::printf("tls_reload: link ok %s\n", line.c_str());
    } else {
      std::printf("tls_reload: FAILED: %s did not cross from J1 to J2 (the links were dropped?)\n",
                  line.c_str());
      ++failures;
    }
    std::fflush(stdout);
  }
  return failures ? 1 : 0;
}

} // namespace

int main(int argc, char **argv) {
  const std::string cmd = argc > 1 ? argv[1] : "";
  if (cmd == "available" && argc == 2)
    return cvc::state_tls_identity::checks_available() && cvc::device_keys_available() ? 0 : 77;
  if ((cmd == "join" || cmd == "hold") && argc == 4) {
    std::string ca;
    if (!read_file(argv[3], ca)) {
      std::fprintf(stderr, "arisrv_tls_reload_client: cannot read '%s'\n", argv[3]);
      return 2;
    }
    if (cmd == "hold")
      return hold(argv[2], ca);
    client c("N");
    const bool joined = c.join(argv[2], ca);
    std::printf("tls_reload: %s %s\n", joined ? "joined" : "refused", argv[2]);
    return joined ? 0 : 1;
  }
  std::fprintf(stderr, "usage: arisrv_tls_reload_client available\n"
                       "       arisrv_tls_reload_client join|hold localhost:PORT CA_PEM\n");
  return 2;
}
