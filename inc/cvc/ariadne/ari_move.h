/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// ari_move.h — moving a running application from one ari to another that is already running
// (docs/roadmap/ARIADNE_SHELL_SH17.md 4.15, SH17h). The move itself is the Runtime's (ariadne.cpp:
// the sender's MoveOut, the receiver's MoveIn); this is how the two ends reach each other and
// know each other.
//
// Where: a target ari accepts moves only when it was started to (--accept-moves), at
//   HOST:PORT    a TCP port it listens on (native only: a browser page cannot listen), or
//   relay:NAME   the relay it joined (--relay): it publishes NAME in its participant subtree
//                (participants.<pid>.ari.moves), and a sender in the same room finds it there.
//                The bytes go as two relay byte streams (room_streams.h), one each way, tagged
//                ari.move and ari.move.back, end to end encrypted where the hosts have device keys
//                (RELAY_STREAMS.md X9). Native and browser ari move to each other this way.
// A sender names the target with --move-to, in the same two forms.
//
// Who: the target takes a move only from a sender that proves one of
//   a token     both have the same secret (--move-token FILE, file:PATH or env:NAME; the target
//               writes a fresh 256-bit one to FILE when there is none); the sender answers the
//               target's random challenge with HMAC-SHA256 under it, so the token never crosses;
//   a key       the target trusts the sender's Ed25519 public key (--move-trust HEX|FILE), and
//               the sender signs the challenge with its private key (--move-key FILE|env:NAME|
//               device: this machine's device key, state_device_key.h); `ari move-key` prints the
//               public key to give the target.
// The signed or MACed bytes are move_proof_message: a label, the challenge, both names.
//
// The wire: frames, each a CBOR map (value_cbor.h) behind its length (4 bytes, little-endian),
// with "k" naming its kind:
//   sender -> target   hello {v, from}          who it is
//   target -> sender   challenge {nonce, to}    32 random bytes, and who the target is
//                      refused {why}            it takes no moves, or no move from this sender
//   sender -> target   proof {hmac} or {key, sig}
//   target -> sender   welcome {how}            "token" or "key <first 16 hex digits>"
// and once welcomed, the move's own frames (ariadne.cpp, 4.15): offer, part, adopted, thaw,
// running, post and kill.

#ifndef CVC_ARIADNE_ARI_MOVE_H
#define CVC_ARIADNE_ARI_MOVE_H

#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
class app;
}

namespace cvc::ariadne {

namespace conference {
class relay_session;
}

// 4.15: how long a sender waits for the target to reach and welcome it, then to restore what it
// sent (the target may fetch the application's document first), and then to say it runs.
constexpr double kAriMoveHelloSeconds = 10.0;
constexpr double kAriMoveAckSeconds = 15.0;
// The most one frame holds: a part of the snapshot (kMovePartBytes) and its map.
constexpr std::size_t kAriMoveFrameMax = (std::size_t{1} << 20) + (std::size_t{64} << 10);
// The relay streams' tags (room_stream_client reserves them: no program's on-room-stream sees one).
constexpr const char *kAriMoveTag = "ari.move";
constexpr const char *kAriMoveBackTag = "ari.move.back";
// Where a target that accepts moves on its relay says so: <its participant path>.ari.moves = NAME.
constexpr const char *kAriMoveNameKey = "ari.moves";

// HOST:PORT ([HOST]:PORT for IPv6) or relay:NAME.
struct MoveAddress {
  enum class Kind { tcp, relay };
  Kind kind = Kind::tcp;
  std::string host;
  std::uint16_t port = 0; // 0: any free port (accepting only)
  std::string name;
  std::string text; // as given
};
// "" and `out` set, or what is wrong with `text`.
std::string parse_move_address(const std::string &text, MoveAddress &out);

// What one end proves itself with, and what a target takes.
struct MoveCredentials {
  std::string token;                // the shared secret's bytes ("" for none)
  std::string seed;                 // this end's Ed25519 seed, 32 bytes ("" for none)
  std::vector<std::string> trusted; // a target's: the public keys it takes moves from (32 bytes)
  // --move-insecure, for testing on one machine or a trusted LAN: a target takes a move with no
  // proof of who sent it (how() is "insecure", and no seal is asked for); a sender with no token
  // or key sends one. A target without it still refuses a move that proves nothing. The
  // checksum is checked either way.
  bool insecure = false;
};
// A token: env:NAME, file:PATH or a path. With `create` (a target), a file that does not exist is
// written with a fresh one (64 hex digits), readable by its owner alone. "" or why not.
std::string read_move_token(const std::string &spec, bool create, std::string &token);
// A private key's seed: env:NAME or file:PATH or a path holding 64 hex digits, or "device" (this
// machine's device key, CVC_DEVICE_KEY or its file). "" or why not.
std::string read_move_seed(const std::string &spec, std::string &seed);
// Trusted public keys: 64 hex digits, or a file of them, one a line (# comments). "" or why not.
std::string read_move_trust(const std::string &spec, std::vector<std::string> &keys);
// The public key of `seed`, 32 bytes; "" where this build has no Ed25519 (OpenSSL).
std::string move_public_key(const std::string &seed);
// Lowercase hex, and back ("" for text that is not hex).
std::string move_hex(const std::string &bytes);
std::string move_unhex(const std::string &hex);
// The bytes a proof covers: "cvc-ari-move-v1", the challenge, the sender's and the target's names,
// each behind its length (4 bytes, little-endian).
std::string move_proof_message(const std::string &nonce, const std::string &from,
                               const std::string &to);
// HMAC-SHA256 (RFC 2104) of `message` under `key`: 32 bytes.
std::string move_hmac(const std::string &key, const std::string &message);

// One frame on the wire: the CBOR of `frame` behind its length.
std::string encode_move_frame(const cvc::state_exec::value_t &frame);
// Frames from bytes as they come, in pieces of any size.
class MoveFrameReader {
public:
  // Add what came; false (and error() set) once the bytes are not frames: a frame past
  // kAriMoveFrameMax, or one that is not a CBOR map.
  bool feed(const std::string &bytes);
  // The next whole frame, oldest first.
  bool next(cvc::state_exec::value_t &out);
  const std::string &error() const { return error_; }

private:
  std::string buf_;
  std::vector<cvc::state_exec::value_t> ready_;
  std::size_t taken_ = 0;
  std::string error_;
};

// A link between two ari: frames both ways, in order. A TCP connection or two relay streams.
class MoveLink {
public:
  virtual ~MoveLink() = default;
  // Queue a frame to go; false once the link is closed.
  virtual bool send(const cvc::state_exec::value_t &frame) = 0;
  // The frames that came since the last take.
  virtual std::vector<cvc::state_exec::value_t> take() = 0;
  // Connected (a dial reached the other end): sends go from now on.
  virtual bool up() const = 0;
  // Open until either end closes it, or it fails (why()).
  virtual bool open() const = 0;
  virtual std::string why() const = 0;
  virtual void close(const std::string &why) = 0;
  // What a message calls the other end: "127.0.0.1:7781", "relay:lab (pid ari_k3x9qa)".
  virtual std::string peer() const = 0;
  // Each frame, on the frame thread: a relay link sends what its credit allows, and reads.
  virtual void pump() {}
};

// A link once both ends know each other (the handshake above).
class MoveChannel {
public:
  enum class Phase { greeting, ready, closed };
  // The sender's end of `link`, which it dialed, as `self`.
  static std::unique_ptr<MoveChannel> sender(std::unique_ptr<MoveLink> link,
                                             const MoveCredentials &creds, const std::string &self);
  // The target's end of `link`, which it accepted, as `self`; one that does not accept moves
  // refuses every hello.
  static std::unique_ptr<MoveChannel> receiver(std::unique_ptr<MoveLink> link,
                                               const MoveCredentials &creds,
                                               const std::string &self, bool accepting);
  ~MoveChannel();
  MoveChannel(const MoveChannel &) = delete;
  MoveChannel &operator=(const MoveChannel &) = delete;

  // Each frame: the link's pump, then the handshake. Frame thread.
  void pump();
  Phase phase() const;
  std::string why() const;       // closed: why
  std::string peer() const;      // the link's peer()
  std::string peer_name() const; // what the other end called itself
  std::string how() const;       // the target's: "token" or "key <16 hex>" once welcomed
  // Once ready: a frame to the other end, and the frames that came.
  bool send(const cvc::state_exec::value_t &frame);
  std::vector<cvc::state_exec::value_t> take();
  void close(const std::string &why);
  // The checksum alone shows the bytes came whole, not who sent them: anyone on the link could
  // change them and the checksum with them. The sender's seal binds `digest` to this channel's
  // challenge, as its proof did (the token's HMAC, the key's signature): fields for its offer.
  // The target's seal_ok checks the offer's against the proof it took, before it restores
  // anything. Neither encrypts: what crosses can be read on the way.
  std::vector<std::pair<std::string, cvc::state_exec::value_t>>
  seal(const std::string &digest) const;
  bool seal_ok(const cvc::state_exec::value_t &offer, const std::string &digest) const;

private:
  MoveChannel() = default;
  struct Impl;
  std::unique_ptr<Impl> m_;
};

// An app's end of moves between ari: the port or the relay name it accepts moves at, and how it
// dials the one it moves to. ari makes one from its flags (--accept-moves, --move-to, --move-*)
// and installs it on the app, for the Runtime to find (move_host).
class MoveHost {
public:
  struct Options {
    std::string accept;    // --accept-moves: "" none, HOST:PORT or relay:NAME
    std::string to;        // --move-to: "" none
    std::string name;      // what this ari calls itself in a hello ("" makes "ari@<host> <pid>")
    MoveCredentials creds; // its token or key; a target's trusted keys
    // Test hooks (CVC_ARI_MOVE_TEST): "corrupt" flips a byte of what a sender sends after its
    // checksum is made, so the target refuses it; "ignore" has a target never answer an offer.
    std::string test;
    // What a move says as it goes (sent, the checksum matched or not, refused, runs there): ari
    // prints each to stderr; the Runtime posts the same as a notice. Host thread. Empty: none.
    std::function<void(const std::string &)> note;
  };
  // "" or why not: a bad address, a port taken, a relay: address with no relay joined, a target
  // with neither token nor trusted keys. `relay` is the session relay: addresses go through.
  // The host does not keep it: the caller holds it, and must let it go before the runtime it
  // was attached to goes (a session that outlived it would leave into freed memory).
  static std::shared_ptr<MoveHost> make(cvc::app &app, Options o,
                                        std::shared_ptr<conference::relay_session> relay,
                                        std::string &error);
  ~MoveHost();
  MoveHost(const MoveHost &) = delete;
  MoveHost &operator=(const MoveHost &) = delete;

  const Options &options() const;
  // Where it accepts moves, as a sender would name it ("127.0.0.1:54321" once the port is bound,
  // "relay:lab"); "" when it accepts none.
  std::string accepting() const;
  // A channel to `to` (HOST:PORT or relay:NAME), its hello under way; null, with why, when it
  // cannot be begun (a bad address, no relay, no such name in the room).
  std::unique_ptr<MoveChannel> dial(const std::string &to, std::string &why);
  // The channels other ari opened since: each still greeting.
  std::vector<std::unique_ptr<MoveChannel>> take_incoming();
  // Each frame: the relay's offers and the name it publishes. Frame thread.
  void pump();

private:
  MoveHost() = default;
  struct Impl;
  std::shared_ptr<Impl> m_;
};

// The MoveHost an app's Runtimes use: one per app (cvc::app::slot), null when none was installed.
void install_move_host(cvc::app &app, std::shared_ptr<MoveHost> host);
std::shared_ptr<MoveHost> move_host(cvc::app &app);

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_ARI_MOVE_H
