/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_CONFERENCE_ROOM_STREAMS_H__
#define __CVC_ARIADNE_CONFERENCE_ROOM_STREAMS_H__

// Relay byte streams in a client (docs/roadmap/RELAY_STREAMS.md §1.7, X8b): a participant sends
// bytes to another participant of its room through the relay both are joined to, with credit
// the receiver grants (relay_streams.h has the frames and the relay's side). A host that joins a
// relay (arigl's conference, a document's relay: block) keeps one room_stream_client for it and
// installs it for its app, as it does room-call's client (room_calls.h); the DSL verbs below find
// it there.
//
//   THE CLIENT  holds each stream this host is an end of: as opener, the credit the receiver
//               granted and what was sent of it; as receiver, the bytes that came and have not
//               been read, and the credit to grant back as they are read. It sends through the
//               transport's send_stream_frame (attach()), takes the relay's frames from its
//               set_on_stream_frame callback (on_frame()), and ends every stream `gone` when the
//               host loses its relay (fail_all()). Thread-safe: frames arrive on a reader thread
//               (or a browser's event loop), the verbs run on the program's.
//   META        a StreamOpen's meta is a CBOR map, {"meta": bytes, "tag": text, "x9": bytes}: the
//               application's own (the opener's value, typed CBOR as room-call's arguments are),
//               an optional plain admission tag for the relay's program (RELAY_STREAMS.md §3), and
//               the opener's half of the end-to-end handshake. An open whose meta is not that map
//               came from another kind of client: its meta is the application's, as bytes, with
//               no tag.
//   E2EE        a client given its device key (set_e2ee) encrypts every stream it opens end to end
//               (RELAY_STREAMS.md §2.2, X9; relay_stream_e2ee.h) and refuses every offer that is
//               not. Each end checks the other's handshake against the device key the relay
//               published for it (participants.<pid>.device.key, room_net.h), waiting up to
//               kStreamKeyWaitMs for it to arrive; a mismatch closes the stream `error`. The
//               application's meta then goes as the stream's first message, for which the receiver
//               gives room at once (kStreamMetaCredit): the program is offered the stream with its
//               meta decrypted, and its accept is the opener's answer. The first message, and then
//               the program's answer, must come within kStreamOfferWaitMs of the handshake credit,
//               or this end refuses the stream (the relay has had its first credit). Both ends sign
//               the tag, so a relay that changes it fails the handshake; on a plain stream the tag
//               is not authenticated, and a receiver must not trust it. The opener's `done`
//               follows its last message, which the receiver must see before a `done` ends a read
//               with nil; the opener keeps 17 bytes of credit for it, and an encrypted window is at
//               least kStreamWindowMinE2ee. A stream's keys are wiped when it ends. Without a
//               device key (no OpenSSL in the build, no seed) a client's streams are plain, and a
//               client with one refuses them.
//   RETRY       a relay admits an open only when both ends are in its room's roster, which arisrv
//               reads about five times a second, so an open sent just after either end joined can
//               be refused. An open the RELAY refuses as it comes (StreamClose.by_relay) is sent
//               once more, 300 ms later; a receiver's refusal is final, and so is the relay's when
//               no first credit came in time.
//   CHUNKS      the opener cuts what it sends into frames of at most its max_chunk (64 KiB by
//               default; the relay's --stream-chunk-max caps it, 256 KiB by default). A receiver
//               grants 1 MiB at first by default and grants again as the program reads: once a
//               quarter of its window has been read, or when it has read everything that came.
//
// In the DSL (register_room_stream_intrinsics; a host that joined a relay), H is a stream's handle
// ("rs:" and 32 hex digits, its id). An ended stream's handle answers room-stream-status until
// kStreamEndedKept more streams have ended here:
//   (room-stream-open PID [META [OPTS]])  opens a stream to PID and parks until the receiver's
//                                         first credit (the handle) or its end (raises, with
//                                         `code`: refused, limit, gone or error, and `reason`).
//                                         OPTS: "tag" (the plain admission tag), "max_chunk",
//                                         "retry" (#f: no second try). -async: a future.
//   (room-stream-send H DATA)             sends what credit allows of DATA (bytes or a string)
//                                         and returns how many bytes it took: 0 when the window is
//                                         full, so a program waits for room-stream-writable.
//   (room-stream-writable H [SECONDS])    parks until H has credit (#t) or has ended (#f; also
//                                         when SECONDS pass). -async.
//   (room-stream-close H [CODE [REASON]]) ends H: the opener's default code is "done" (after its
//                                         data), a receiver's "refused" before it accepted and
//                                         "done" after. #t when H was open.
//   (on-room-stream F)                    takes the oldest stream offered to this host and
//                                         returns (F H FROM-PID META); nil when none is waiting.
//                                         F accepts with (room-stream-accept H [WINDOW]) or
//                                         refuses with (room-stream-close H "refused"); an offer
//                                         left waiting 30 s is refused: by the relay, or for an
//                                         encrypted stream by this host.
//   (room-stream-accept H [WINDOW])       grants the first WINDOW bytes (1 MiB; at least
//                                         kStreamWindowMinE2ee for an encrypted stream).
//   (room-stream-read H [MAX])            parks until bytes have come (at most MAX of them, as
//                                         bytes) or the stream has ended: nil after a `done`; any
//                                         other end raises with its code and reason, so a stream
//                                         cut short is never taken for a whole one. -async.
//   (on-room-stream-data H F)             (F H BYTES) with the bytes waiting, or (F H nil) once
//                                         at a `done` end; any other end raises, each time, as a
//                                         read does. Nil when there is nothing to take.
//   (room-stream-file-send H FILE OFFSET LENGTH)
//                                         sends LENGTH bytes of FILE (a file-pick handle, files.h)
//                                         from OFFSET, as credit comes, and returns how many it
//                                         sent; the program never holds them. A browser's file is
//                                         read slice by slice from the page's event loop. -async.
//   (room-stream-status H)                {handle peer role state code reason sent received
//                                         credit waiting window unsent tag e2ee}, or nil.
//   (room-stream-fingerprint H)           what the two users compare to know no relay sits
//                                         between their devices: 40 hex digits in groups of 5,
//                                         the same at both ends. Nil for a plain stream.
//   (room-stream-list)                    the status of each stream this host holds.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cvc/state/relay_streams.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cvc {
class app;
class state_device_signer;
namespace ariadne {
namespace conference {

// The window a receiver grants when it names none, a chunk when the opener names none, and how
// long a relay's refusal of an open waits before its one retry.
constexpr std::uint64_t kStreamWindowDefault = 1u << 20;
constexpr std::uint32_t kStreamChunkDefault = 64u << 10;
constexpr int kStreamRetryMs = 300;
// End to end: how long a handshake waits for the peer's published key (looked for every
// kStreamKeyPollMs), an offer for the program to take it, and the room a receiver gives the
// opener's first message (the header, and at most 4 KiB of meta in one message).
constexpr int kStreamKeyWaitMs = 5000;
constexpr int kStreamKeyPollMs = 100;
constexpr int kStreamOfferWaitMs = 30000;
constexpr std::uint64_t kStreamMetaCredit = 24 + 17 + 4096;
// The least window a receiver grants an encrypted stream (a smaller one is raised to it): room for
// chunks beside the 17 bytes the opener keeps back for its last message.
constexpr std::uint64_t kStreamWindowMinE2ee = 1024;
// Offers waiting for on-room-stream at once; one more is refused `limit`.
constexpr std::size_t kStreamOffersMax = 32;
// Ended streams kept for room-stream-status before the oldest is forgotten.
constexpr std::size_t kStreamEndedKept = 64;

// "rs:" and the stream id in hex; "" for an id that is not kRelayStreamIdBytes long.
std::string stream_handle(const std::string &stream_id);
// A StreamOpen's meta from the application's (META), the admission tag (TAG) and the opener's half
// of the handshake (HELLO), and back. A meta that is not one decodes as the application's with no
// tag (and false).
std::string stream_meta_wire(const std::string &meta, const std::string &tag,
                             const std::string &hello = std::string());
bool parse_stream_meta(const std::string &wire, std::string &meta, std::string &tag,
                       std::string *hello = nullptr);

class room_stream_client {
public:
  room_stream_client(std::string room, std::string pid);
  ~room_stream_client();
  room_stream_client(const room_stream_client &) = delete;
  room_stream_client &operator=(const room_stream_client &) = delete;

  const std::string &room() const;
  const std::string &pid() const;

  // ── the relay link ──
  // How a frame goes out: the transport's send_stream_frame (the connections it was queued on; 0
  // is not sent), and the bytes the transport has queued and not yet written (its
  // stream_queued_bytes; null: 0).
  using send_fn = std::function<std::size_t(cvc::relay_stream_frame frame)>;
  using queued_fn = std::function<std::uint64_t()>;
  // Send through SEND from now on (each connection to the relay the host makes). A send that
  // reaches no connection ends its stream `gone`.
  void attach(send_fn send, queued_fn queued = nullptr);
  // The link went: every stream ends `gone` (fail_all), and nothing is sent until attach().
  // Waits for a send in progress, so SEND's transport may go once this returns.
  void detach(const std::string &why);
  // Every stream not ended yet ends `gone` with WHY, and every offer not taken goes.
  void fail_all(const std::string &why);
  // A stream frame from the relay: the transport's set_on_stream_frame callback.
  void on_frame(cvc::relay_stream_frame &&f);

  // ── end to end ──
  // The device key the relay published for PID (32 raw bytes, room_net.h's
  // read_participant_device_key), or "" when there is none yet. Called on any thread.
  using key_lookup_fn = std::function<std::string(const std::string &pid)>;
  // Encrypt every stream from now on with SIGNER, this device's key for the relay, and check each
  // peer's handshake against LOOKUP; refuse offers that are not encrypted. A null SIGNER, or a
  // build without relay_stream_e2ee_available(), leaves the streams plain.
  void set_e2ee(std::shared_ptr<const cvc::state_device_signer> signer, key_lookup_fn lookup);
  bool e2ee() const;
  // How long a handshake waits for a peer's key, and an offer for the program (tests shorten them).
  void set_waits(std::chrono::milliseconds key_wait, std::chrono::milliseconds offer_wait);
  // What the users of both ends compare (x9_fingerprint of both device keys); "" for a plain
  // stream, or one whose handshake is not done.
  std::string fingerprint(const std::string &h) const;

  // ── the opener ──
  struct open_options {
    std::string tag;                               // the plain admission tag ("" for none)
    std::uint32_t max_chunk = kStreamChunkDefault; // the largest frame this end sends
    bool retry = true;                             // send once more after the relay refuses it
  };
  struct outcome {
    bool ok = false;
    std::string handle;
    std::string code;   // not ok: refused, limit, gone or error
    std::string reason; // ... and why
  };
  using open_done = std::function<void(const outcome &)>;
  // Open a stream to TO_PID with META (the application's bytes) and return its handle at once.
  // DONE runs once: on the thread the receiver's first credit (ok) or the stream's end arrives
  // on, or here when it cannot be sent. An empty string, with DONE not run, when META is too big
  // (`error`, why).
  std::string open(const std::string &to_pid, const std::string &meta, const open_options &opts,
                   open_done done, std::string *error = nullptr);
  // Send what credit allows of BYTES; how many it took (0: the window is full or the stream has
  // ended). False, with ERROR, when H is not a stream this host opened.
  bool send(const std::string &h, std::string_view bytes, std::size_t &taken, std::string &error);
  // The most this host may send on H now (0 for a stream that has ended or is not its own).
  std::uint64_t room_for(const std::string &h) const;

  // ── the receiver ──
  struct offer {
    std::string handle;
    std::string from_pid;
    std::string meta; // the application's
    std::string tag;
  };
  // The oldest offer not taken yet; false when none is waiting. An offer whose tag is reserved
  // (reserve_tag) is left for the host.
  bool take_offer(offer &out);
  // The oldest offer with TAG not taken yet (the host's own streams: an ari move's, ari_move.h).
  bool take_offer(offer &out, std::string_view tag);
  // Offers tagged TAG are the host's from now on: take_offer(out) leaves them, so a program's
  // on-room-stream never sees one.
  void reserve_tag(const std::string &tag);
  // Grant H's first WINDOW bytes. False, with ERROR, when H is not an offer this host took, or
  // has ended or been accepted.
  bool accept(const std::string &h, std::uint64_t window, std::string &error);
  // What a read found.
  struct read_result {
    bool known = false;     // H is a stream this host received
    bool ended = false;     // nothing came and nothing will: the stream ended (code, reason)
    bool first_end = false; // ... and no read (or close) here had found that before
    std::string bytes;      // what was taken (empty when ended, or when nothing has come yet)
    std::string code;
    std::string reason;
  };
  // Take at most MAX bytes of what has come on H (0: all of it), granting credit for them.
  read_result read(const std::string &h, std::size_t max = 0);

  // ── either end ──
  // End H with CODE ("" for the end's default) and REASON. False when H was not open (it has
  // ended, or is not this host's). Either way the program has seen its end.
  bool close(const std::string &h, const std::string &code, const std::string &reason);

  struct status {
    std::string handle;
    std::string peer;           // the other end's pid
    bool opener = false;        // this host opened it
    std::string state;          // "opening", "offered", "open" or "ended"
    std::string code;           // ended: how
    std::string reason;         //        and why
    std::uint64_t sent = 0;     // opener: the bytes it sent
    std::uint64_t received = 0; // receiver: the bytes that came
    std::uint64_t credit = 0;   // opener: what it may send now; receiver: what it granted unused
    std::uint64_t waiting = 0;  // receiver: the bytes that came and have not been read
    std::uint64_t window = 0;   // receiver: the window it granted
    std::uint64_t unsent = 0;   // the stream bytes this host's transport has not written yet
    std::string tag;            // the admission tag
    bool e2ee = false;          // encrypted end to end
  };
  bool status_of(const std::string &h, status &out) const;
  std::vector<status> statuses() const;

  // Run FN now and again after each change to H (credit, data, its end), with no lock held,
  // until it returns true. Returns an id for unwatch (0 when FN returned true at once).
  std::uint64_t watch(const std::string &h, std::function<bool()> fn);
  void unwatch(std::uint64_t id);

  // FN after MS (at most about 11 days) on this client's timer: one thread for all its timers,
  // started with the first, or the page's event loop in a browser. Unless cancel_timer(id) comes
  // first. Returns the timer's id (0: the client is going, and FN will not run).
  std::uint64_t after(std::chrono::milliseconds ms, std::function<void()> fn);
  void cancel_timer(std::uint64_t id);

  // The client a host installed for `app`, which the verbs use; null when it joined no relay.
  // As room_call_client's: an application mounted with a relay of its own has its own, by scope.
  static void install(cvc::app &app, std::shared_ptr<room_stream_client> client);
  static std::shared_ptr<room_stream_client> for_app(cvc::app &app);
  static void install_scope(cvc::app &app, const std::string &scope,
                            std::shared_ptr<room_stream_client> client);
  static void uninstall_scope(cvc::app &app, const std::string &scope);
  static std::shared_ptr<room_stream_client> for_scope(cvc::app &app, const std::string &scope);

private:
  struct impl;
  std::shared_ptr<impl> _impl;
};

// The room-stream-* verbs and on-room-stream for every document of `app`, against the client
// room_stream_client::for_scope(app, <the program's scope>) finds at each call. Idempotent;
// register_room_intrinsics and a relay: block's host call it.
void register_room_stream_intrinsics(cvc::app &app);

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif
