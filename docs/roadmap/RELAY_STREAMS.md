# Relay byte streams and their end-to-end encryption (X8, X9)

Status: X8a, X8b, X9a and X8c built. X8a (2026-12-08): the frames, the relay's stream table, its
queues and limits, over WebSocket (transfix/libcvc#1782) and gRPC (transfix/libcvc#1783). X8b
(2026-12-09): the Ariadne verbs in arigl and arigl-web (transfix/libcvc#1796; §1.7). X9a: end-to-end
encryption with relay-published device keys and fingerprints (transfix/libcvc#1798; §2.4). X8c: the
arisrvx hooks, `@stream_admit` with a per-stream rate cap and `@stream_closed`
(transfix/libcvc#1803; §3). Asked for by sublevels' D20 F3 (cy-pca/sublevels
docs/FILES.md §3 "libcvc", P5 §6.5): moving file bytes between two Ariadne clients in a room, native
or browser, through the relay. The relay carries ciphertext and never holds a key. The named
sections below are the parts of libcvc this builds on, as they stand on master 285540984.

## 0. What is asked

1. **X8, a byte stream from one participant to another**, opened by either client through the
   relay it is joined to, addressed by room and participant id, with backpressure, so that a slow
   receiver slows its sender instead of growing a queue on the relay or losing bytes.
2. **X9, end-to-end encryption of that stream**, in native and browser clients alike, keyed by the
   two clients' device keys, so the relay (and so the hub that runs it) sees only sizes and timing.
3. **A host hook** that lets the relay's program (arisrvx) admit or refuse each stream, and count
   its bytes, without seeing its contents.

Not asked: multicast, unreliable delivery, or resuming one stream across a reconnect. A transfer
that breaks is resumed by opening a new stream at an offset (§1.6); the application knows the
offset (sublevels asks for TTH-addressed ranges, checked by the Tiger tree).

## 1. X8: relay byte streams

### 1.1 What exists, and what is missing

- **The transport.** `cvc.transport.v1.Frame` (proto/state_transport.proto) over relay-ws (one binary
  WS message per Frame) and gRPC. The WS read cap is 64 MiB a message.
- **Addressing.** A client is a pid in `conf.rooms.<room>.participants.<pid>`, bound to its
  connection (room_write_gate.h, `--bind-writes`). Only the relay can unicast
  (`send_message_to` / `send_message_to_holder`, state_transport.h). A client's own-path message
  with ttl > 0 goes to every other connection; there is no client-to-client addressing. Chat DMs
  (`{"op":"post","to":<pid>}`, room_chat.h) are the one participant-addressed flow, relayed and
  capped at 2000 B.
- **Room-calls** go client to relay only, with results capped at 1 MiB (`--call-result-max`) and
  8 calls in flight per principal. ARIADNE_SCRIPTING_HOSTS.md §6.5.5 says "anything bigger belongs
  behind HTTP".
- **Backpressure.** Relay writes are synchronous under each connection's `write_mu`, with no send
  queue. Mutations and broadcasts are skipped for a receiver more than 2 MB behind, and media and
  poses are dropped. A write blocked for more than 3 s closes the connection (`kWriteStallNs`).
  None of this suits a byte stream, which must neither drop nor stall the relay.
- **Planned elsewhere:** ARIADNE_RESIDENT_GUESTS.md "Channels and streams: each side pays" (a
  window of 8 chunks, a send into a full window refused) and CONFERENCE_SHARING.md SH2a (a
  priority send queue on WS). X8 should share their queue and window where they meet.

### 1.2 Frames

Four new members of `Frame`'s oneof:

| Frame | Fields | Sent by |
|---|---|---|
| `StreamOpen` | `stream_id` (16 random bytes, the opener's), `room`, `to_pid`, `from_pid` (set by the relay; a client's value is ignored), `meta` (opaque bytes, at most 4 KiB), `max_chunk` | the opener; forwarded to `to_pid` |
| `StreamCredit` | `stream_id`, `bytes` (more the receiver will take) | the receiver; forwarded to the opener |
| `StreamData` | `stream_id`, `seq` (from 0), `bytes` (at most `max_chunk`, at most 256 KiB) | the opener; forwarded to the receiver |
| `StreamClose` | `stream_id`, `code` (`done`, `refused`, `flow`, `gone`, `limit`, `error`), `reason` (at most 200 B) | either end, or the relay |

- A stream carries bytes one way, opener to receiver. A request-and-answer is two streams, or a
  room-call and one stream (sublevels' case: the downloader asks by room-call, the holder opens).
- The relay keys a stream by (opener's connection, `stream_id`), so ids from different clients
  never collide.

### 1.3 The relay

- **Opening.** The relay forwards `StreamOpen` only when both pids are joined in `room` with live
  holder connections, the opener is within its limits (§1.5), and the host hook admits it (§3).
  Otherwise it answers `StreamClose` with `refused` or `limit`.
  - arisrv reads "joined" from the room's roster as it stood at its loop's last pass, at most about
    200 ms old. So an open sent right after a join can be refused: a client retries a `refused`
    open once, a moment later (X8b's verbs should).
- **Accepting.** The receiver accepts by sending a first `StreamCredit` (its window), or refuses with
  `StreamClose refused`. An open stream with no credit after 30 s is closed `refused`.
- **Credit.** The opener may have in flight at most the credit it was granted, less the bytes it has
  sent. The relay checks this; `StreamData` past the credit closes the stream with `flow`. So the
  bytes the relay holds for one stream are bounded by its window.
- **Queues.** Stream frames go through a per-connection queue, drained by that connection's writer.
  They are never skipped the way snapshots are, and never block the relay's other writes. A
  receiver whose queued stream bytes pass a cap (§1.5) has its streams closed with `limit`, not its
  connection.
- **Teardown.** When either end's connection goes, the relay closes its streams and sends
  `StreamClose gone` to the other end. A `done` close from the opener follows its last `StreamData`.
- **Order.** Frames of one stream arrive in order; `seq` lets a receiver check that.

### 1.4 Windows and chunks

- The receiver chooses its window. Suggested defaults: 1 MiB initial credit, topped up as the
  application consumes, so that about 1 MiB is in flight; chunks of 64 KiB.
- These keep a stream polite next to the room's poses, audio and chat on the same connection. The
  priority queue of SH2a would put stream frames below control, poses and audio.

### 1.5 Limits (relay flags, with arisrvx able to lower them per principal)

| Limit | Suggested |
|---|---|
| Open streams per connection, each way | 8 |
| Window a receiver may grant per stream | 4 MiB |
| Queued stream bytes per receiving connection | 16 MiB |
| Opens per connection per minute | 60 |
| Bytes per second per sender, all its streams | off (the host may set it) |

### 1.6 Resume

None in the stream. A broken stream closes `gone` or `error`. The application opens a new one at
the offset it needs, carried in `meta`.

### 1.7 In the client: Ariadne verbs

| Verb | Does |
|---|---|
| `(room-stream-open pid meta)` | Opens a stream to `pid` in the joined room. Returns a handle once the receiver's first credit arrives, or an error (`refused`, `limit`, `gone`). |
| `(room-stream-send h bytes)` | Sends within credit. Returns how many bytes were taken (0 when the window is full), so callers can wait for `room-stream-writable`. |
| `(room-stream-writable h)` | An event when credit returns. |
| `(room-stream-close h code)` | Closes. |
| `(on-room-stream (lambda (h from-pid meta) ...))` | Offers an incoming stream. The handler accepts with `(room-stream-accept h window)` or refuses with `(room-stream-close h "refused")`. |
| `(room-stream-read h)` / `on-room-stream-data` | Takes bytes, granting credit as they are taken. |
| `(room-stream-file-send h file-handle offset length)` | Sends a range of a picked or host-held file (`FileSource::read`, files.h) without bringing it into the program. |

They work the same in arigl and arigl-web. In the browser the bytes go over the same relay-ws
connection, and reading a picked file is asynchronous, as `http-upload`'s is.

**As built (X8b, transfix/libcvc#1796).** `cvc::ariadne::conference::room_stream_client`
(room_streams.h) is a host's end; ARIADNE.md §10.9 documents the verbs. What the table above did
not settle:
- `StreamOpen.meta` is a CBOR map, `{"meta": bytes, "tag": text}`. `meta` is the application's
  value as typed CBOR, as room-call's arguments are. `tag` is the plain admission tag (§3).
- The relay marks the opens it refuses as they come (`StreamClose.by_relay`, field 4): its
  admission and its limits, not the 30 s credit deadline. The client sends such an open once more
  after 300 ms. It never resends one the receiver refused.
- `on-room-stream` and `on-room-stream-data` take the waiting offer, or the waiting bytes, and call
  the function once per call. A program calls them from `on_tick`, or parks instead in
  `room-stream-read` and `room-stream-writable`.
- A receiver grants credit back after reading a quarter of its window, or once it has read
  everything that came.
- A stream that ended any way but `done` raises where it is read.
- A client's timers (the retry, a wait's deadline) run on one thread of its own, or on the page's
  event loop in a browser, and a wait's deadline goes when the wait is answered.
- `room-stream-status` and `room-stream-list` were added.

## 2. X9: stream end-to-end encryption

### 2.1 What exists

- **libsodium** is linked in every build, wasm and wasm-mt included (static `libsodium.a`). E2EE.md
  and `cvc::net::E2eeStore` reproduce TX.WTF's X3DH and Double Ratchet. `crypto_secretstream` isn't
  used anywhere yet. The E2EE store doesn't open in a browser, but X9 needs no stored keys beyond the
  device key.
- **Device keys** (state_device_key.h): Ed25519 per relay, derived with HMAC, pinned by the relay on
  first use, proven at join (`DeviceProof`), and present in wasm through `CVC_DEVICE_KEY`. Today the
  relay checks them but publishes them nowhere a peer can read.

### 2.2 What X9 adds

1. **The relay publishes each verified device key**, at
   `conf.rooms.<room>.participants.<pid>.device.key` (32 bytes, base64), written by the relay after
   `DeviceProof` passes and read-only to clients.
2. **A handshake in the first frames.**
   - Each end makes an ephemeral X25519 key (`crypto_kx_keypair`). It signs `"cvc-x9-v1" ‖ stream_id ‖
     role ‖ own pid ‖ peer pid ‖ ephemeral public key` with its device key.
   - The opener's signed key rides in `StreamOpen.meta`'s X9 part. The receiver's rides in a field
     of its first `StreamCredit`.
   - Each end checks the other's signature against the published device key of that pid. A
     mismatch closes the stream with `error`.
3. **Keys and the stream cipher.**
   - `crypto_kx_client_session_keys` (opener) and `crypto_kx_server_session_keys` (receiver) give
     one key per direction. The opener's key encrypts the data with
     `crypto_secretstream_xchacha20poly1305`.
   - The secretstream header is the first 24 bytes of `StreamData` seq 0. The last chunk carries
     `TAG_FINAL`, so a stream cut short is detected and never taken as complete.
   - Each `StreamData` holds one secretstream message, so `max_chunk` counts plaintext plus 17
     bytes.
   - `StreamOpen.meta` carries only what must be plain: the X9 handshake, and an optional admission
     tag for the host hook (§3). The application's own meta (for sublevels, the TTH and the range)
     goes as the first encrypted message.
4. **Forward secrecy per stream:** ephemeral keys, dropped at close.

### 2.3 Trust, and its limit

- The device keys are attested by the relay, which checked each `DeviceProof` and pins keys per
  device id. That protects against anyone who can read relay traffic or logs, and against a relay
  that is only curious.
- A relay that lies, publishing its own key for a pid, can sit in the middle. The defence is to
  compare: each end can show a short fingerprint of both device keys for the users to compare
  (`(room-stream-fingerprint h)`).
- The later fix is a key directory that doesn't depend on the relay: account-level keys that sign
  device keys, as in ARIADNE_WORLDS.md §13. X9 must leave room for that: the signature covers the
  device key, so a directory can vouch for it later without changing the stream.
- For sublevels, the relay is the hub, so its operator could do this. sublevels documents it as
  such: end-to-end against everyone but an actively malicious hub, unless the users compare
  fingerprints.

### 2.4 As built (X9a)

- **The code.** `cvc/state/relay_stream_e2ee.h` holds the handshake and the cipher. The client
  (room_streams.h) uses it whenever its host has a device key (`set_e2ee`).
- **What the relay publishes.** It writes `device.key` beside the device tag, from the same link
  and under the same rule (room_net.h's `write_link_devices`). Its value is base64.
- **The hello.** Each end's hello is 129 bytes: a version byte (1), the device key, the ephemeral
  key and the signature.
  - The signed bytes are `"cvc-x9-v1"`, then the stream id, `opener` or `receiver`, its own pid,
    the peer's pid, its device key, the ephemeral key and the admission tag. Each part is
    length-prefixed, as `device_proof_message` does it.
  - Both ends sign the tag as they have it, so a relay that changes it fails the handshake. On a
    plain stream the tag is not authenticated.
  - Since the hello names the device key, a key directory can vouch for that key later (§2.3).
  - The opener's hello is `meta`'s `x9` entry. The receiver's goes in the new
    `StreamCredit.handshake` (field 3, at most 4 KiB). The relay passes it on and refuses one on a
    later credit.
- **Waiting for a key.** A hello may arrive before the peer's published key does: the tree and the
  stream go by different paths. The end looks again every 100 ms, for up to 5 s, and then closes
  the stream with `error`.
- **The meta, before the accept.** The application's meta is the first message. The receiver's
  first credit is the handshake plus room for that message: 24 + 17 + 4096 bytes. The program is
  offered the stream only once that message has been decrypted, so `on-room-stream` hands it the
  meta as before.
  - The program's accept is the receiver's next credit, sized so that the window it named is what
    is outstanding.
  - The opener's `room-stream-open` returns on that accept.
  - The relay's 30 s first-credit deadline no longer applies once the handshake credit has gone, so
    the receiver itself refuses the stream if the first message and then the program's accept have
    not both come 30 s after that credit.
  - The first frame holds the header and the meta, so an encrypted open needs `max_chunk` of at
    least 24 + 17 bytes and the meta. An open whose handshake is done is never sent again.
- **The last message.** The opener keeps 17 bytes of credit back, and an encrypted window is at
  least 1 KiB, so its last message always fits. A `done` ends a read with nil only after that
  message has come; a `done` without it is `error`.
- **Keys at the end.** The ephemeral secret key is wiped once the session key is made, the session
  key once the secretstream holds it, and the secretstream's state when the stream ends. The device
  keys stay, for the fingerprint.
- **Refusals.** A host with a device key refuses a plain offer ("only end-to-end encrypted
  streams"). That includes one whose handshake a relay stripped. A host without one refuses an
  encrypted offer.
- **The fingerprint.** `(room-stream-fingerprint h)` is a BLAKE2b hash (`crypto_generichash`) of
  "cvc-x9-fingerprint-v1" and the two device keys in sorted order. It is shown as 40 hex digits in
  groups of 5, as `e2ee-fingerprint` is.

## 3. The host hook (arisrvx)

`@stream_admit(from_principal, from_pid, to_pid, tag)`. `tag` is the plain admission tag in
`StreamOpen.meta` (§2.2), if the application put one there. sublevels puts the offer id from its
`sublevels.files.offer` room-call there, so the hub admits only streams it set up.
The hook returns allow or deny, and may set a byte-rate cap. On close the relay calls
`@stream_closed(stream_id, from_pid, to_pid, bytes, code)` for analytics.

**As built (X8c).** ARIADNE.md §9.8.8 documents the hooks for a program. What the paragraph above
did not settle:
- **The table asks, and the open waits.** `relay_streams::set_host_admit` (relay_streams.h) asks the
  host about each open its admit hook (the roster) let through, once the table's lock is let go,
  with a ticket. The open waits in the table, holding its id and its place among its opener's
  streams, until `answer_admit(ticket, verdict)` comes, from any thread. An opener's close or its
  connection going takes it back. One unanswered after `relay_stream_limits::admit_timeout` is
  refused at the next sweep. The table tells the host of each ticket it gave up on (the optional
  forget hook), so arisrvx lets go of the answer it was waiting for. A yes goes through the admit
  hook (the roster) again before the open is forwarded.
- **In arisrvx** the ask is a `stream_admit` event to the script thread, `[principal id, from pid,
  to pid, tag]`. The relay reads the tag from the open's meta (`parse_stream_meta`). The answer is
  `_arihost.stream_verdict`, and the timeout is `--auth-timeout` plus a second. A dict admits only
  with `"allow": True`, and `rate` is checked to be at most 2**40 (an int past 2**64 cannot wrap
  to 0, no cap). Both hooks' events are lists of str, so they need no pycvc. Without the hooks the
  roster decides, as in stock arisrv.
- **A refusal** is the relay's: `refused` (or `limit`) with `by_relay` set and the program's reason.
  So the client's one retry asks the program again, unless the open was made with `retry #f`.
- **The cap is per stream**, not per sender as §1.5's table has it. The relay holds back the
  receiver's credit and passes it on to the opener at no more than the rate, a second's worth at
  once. The sweep (every 50 ms) and each credit and data frame pass on what has come due. So the
  opener cannot send faster, and the relay never queues more than the window. A credit that
  carries the X9 handshake goes whole, since it is the room for the opener's first message, and
  the cap counts it. So a cap delays an encrypted stream's start by about 4 KiB over the rate.
  Below about 80 bytes a second that outlasts the opener's wait (about 50 s), and the open fails.
  Data past the credit passed on is `flow`, as before.
- **`@stream_closed`** gets the stream's handle (`rs:` and its id in hex, as the ends name it), the
  data bytes the relay passed on to the receiver (encrypted, with their overhead) and the close
  code. A close other than the opener's own drops what was still queued for the receiver, and
  those bytes are not counted (`relay_stream_link::drop` returns them). `relay_streams::set_on_closed` reports each forwarded stream once, outside the lock;
  an open refused, or taken back while it waited, is not a stream.
- **Tests:** relay_streams_test (the table's hook path: the ask after the roster, waiting, the
  verdicts, the timeout, the opener taking an open back, the forget hook, the roster again after
  the wait, the closes and their bytes, and the cap), and the arisrvx_stream_hooks_{grpc,ws}
  ctests. In those, two arigl clients run against a program that refuses six tags (with a
  reason, a dict without allow, a raise, a raise after an await, a wrong answer, an answer past
  `--auth-timeout`) and admits another at 512 KiB/s. Its @stream_closed checks the bytes and the
  pacing.

## 4. Phases

1. **X8a:** the four frames, the relay's forwarding, credit checking and per-connection queue on WS
   and gRPC, and the limits. Tests: two clients in a room stream 100 MiB with a slow receiver, and the
   relay's memory stays within the window; a close on disconnect; refusals.
2. **X8b:** the Ariadne verbs in arigl and arigl-web, and `room-stream-file-send`.
3. **X9a:** publishing device keys, the handshake, secretstream, and the fingerprint. Tests: a relay
   that swaps a key is caught, and a truncated stream is caught.
4. **X8c:** the arisrvx hooks (§3).

## 5. Open questions

- **Q1:** the window and chunk defaults (§1.4), to be measured on catx and in browsers.
- **Q2:** whether stream frames share SH2a's priority queue from the start, or X8a adds its own
  queue and SH2a merges them later.
- **Q3, decided (Joe, 2026-12-08):** X9 ships with relay-attested device keys and fingerprints. The
  key directory (ARIADNE_WORLDS §13) comes later, without changing the stream format (§2.3).
