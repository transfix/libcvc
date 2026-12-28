/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_STATE_IDENTITY_H__
#define __CVC_STATE_IDENTITY_H__

#include <chrono>
#include <cvc/core/namespace.h>
#include <string>

namespace cvc {

// ----------------
// Peer identity helpers (ARIADNE_CONFERENCE_ROADMAP §5f)
// ----------------
// Two credentials a peer can carry before there are usernames:
//
//   room token  A shared secret the relay checks before it takes a connection
//               (state_transport_grpc / state_transport_ws auth_config): who may join at all.
//   device id   A stable identifier for the device a peer runs on, sent in its Hello. It is NOT
//               a secret -- it is computed from values others can know -- so it recognises a
//               returning device but proves nothing.

// Whether `a` and `b` are equal, in time that depends only on their lengths (a token check that
// does not leak how much of a guess was right).
bool constant_time_equal(const std::string &a, const std::string &b) noexcept;

// Whether `token` can be a room token: 16 to 256 characters from [A-Za-z0-9._~-]. The WebSocket
// transport carries it in a Sec-WebSocket-Protocol entry, which allows no other characters.
bool valid_room_token(const std::string &token) noexcept;

// Whether `token` can be presented as a bearer to a relay's authenticate hook (state_transport::
// set_authenticator): 1 to 4096 characters from a room token's set, which an OIDC access token (a
// JWT) is in. A room token is one too.
bool valid_bearer_token(const std::string &token) noexcept;

// Whether `id` can be a device id on the wire: 1 to 64 characters from [A-Za-z0-9._-]. A receiver
// ignores any other (an oversized one would cost it work on every link report).
bool valid_device_id(const std::string &id) noexcept;

// This device's default identity: CVC_DEVICE_ID when set (a test, or a browser page that keeps
// a random id in localStorage, since browsers expose no hardware identity), otherwise the first
// 32 hex digits of a salted SHA-256 over the OS machine id (/etc/machine-id, /var/lib/dbus/
// machine-id or /etc/hostid; the Windows MachineGuid; the macOS host UUID), the host name and the
// OS user. The raw values never leave the process, and the salt keeps the hash from matching
// another program's. Stable across launches on one machine and user; the same for two clients
// started there; "" when none of the inputs could be read, and always "" under Emscripten
// without CVC_DEVICE_ID (a browser has no machine inputs, and its constant environment would give
// every browser the same id).
std::string default_device_id();

// `device_id` as one relay sees it: the first 32 hex digits of a salted SHA-256 over SCOPE (the
// relay's address) and the id, so two relays (two operators) cannot match one device's ids. ""
// for an empty id. A client sends this, not the raw default_device_id().
std::string scoped_device_id(const std::string &device_id, const std::string &scope);

// The address this host's end of a connection to TARGET would have ("host:port", "[v6]:port", a
// gRPC target such as "dns:///host:port" or "ipv4:1.2.3.4:5", or a ws:// URL): a UDP socket
// connected toward it, which sends nothing, then its local address. "" when that fails, and always
// under Emscripten (a browser can't see its own address). A client's Hello carries it, and a relay
// logs it (client_registry.h).
std::string local_address_toward(const std::string &target);

// Whether ADDRESS can be a reported local address: 1 to 64 characters of [0-9A-Za-z.:%_-]. A
// relay ignores any other.
bool valid_reported_address(const std::string &address) noexcept;

// TARGET's host and port, from "host:port", "[v6]:port", a gRPC target ("dns:///host:port",
// "ipv4:1.2.3.4:5", "ipv6:[::1]:5") or a URL ("ws://host:port/path"). An IPv6 host comes back
// without its brackets ("[::]:7702" is "::" and "7702"), and a URL's zone id "%25eth0" as
// "%eth0" (RFC 6874); PORT is "" when TARGET has none. False when it names no host, when a
// bracket is not closed or anything but ":port" follows it, or when the port is not a number from
// 0 to 65535.
bool split_target(std::string target, std::string &host, std::string &port);

// Whether TARGET (as split_target takes it; a ws:// URL's port is 80 and a wss:// one's 443 when
// it names none) takes a TCP connection within TIMEOUT: "" when it does, else why not. Blocks
// for up to TIMEOUT, and longer while the host's name resolves, so a caller with a frame to draw
// asks it off that thread (arigl's world link, before its session dials). Under Emscripten,
// always "": a browser has no socket to ask with.
std::string tcp_answers(const std::string &target, std::chrono::milliseconds timeout);

// ADDRESS with an IPv4-mapped IPv6 address ("::ffff:203.0.113.7", how a dual-stack socket names an
// IPv4 peer) written as its IPv4 address; any other ADDRESS as it is.
std::string unmapped_address(const std::string &address);

// The key per-address limits and address-derived ids use for ADDRESS: an IPv4 address itself, an
// IPv6 address its /64 ("2001:db8:1:2::/64", since one host can use any address in its /64), an
// IPv4-mapped address its IPv4 address, and anything else as it is. Under Emscripten and WASI (no
// sockets, so no relay) ADDRESS as it is.
std::string address_group(const std::string &address);

// Whether PASSWORD can be a relay's guest password (docs/roadmap/ARISRV_IDENTITY.md, ID2): 1 to
// 256 bytes with no control character (C0 or DEL), which a person can type.
bool valid_guest_password(const std::string &password) noexcept;

// The bearer a client presents for the guest password PASSWORD: the 64 hex digits of SHA-256
// over "cvc-guest-password/1", a NUL and the password. It fits valid_bearer_token's character set
// on both transports, and keeps the password itself off the wire and out of proxy logs. It is
// password-equivalent: someone who sees it can replay it, so use grpcs:// or wss:// where that
// matters. A relay with a guest password expects exactly this as the room token.
std::string guest_password_bearer(const std::string &password);

} // namespace cvc

#endif // __CVC_STATE_IDENTITY_H__
