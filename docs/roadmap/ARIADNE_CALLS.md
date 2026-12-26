# Call rooms and end-to-end encrypted call media (CR1 to CR4)

Status: AGREED (Joe, 2026-12-09). CR1 is built (transfix/libcvc#1805, merged 2026-12-11; §2.6), and
so are CR2's run-time links and room verbs (CR2a: transfix/libcvc#1807, merged 2026-12-12; §3.1).
CR2's media on a link (CR2b, CR2c) is built (§3.2). So is CR3 (transfix/libcvc#1865, merged
2026-12-17, and its bounds, #1925; §4.6), and CR4's components (§5.1). Asked for by sublevels'
D21 (cy-pca/sublevels docs/CALLS.md §5.2, §5.3, §9 C2): private audio and video calls of up to 8
people, in nicotina alone or in a sublevels hub. TX.WTF rings the call and signs a call token for
each member who accepts. An arisrv relay admits each token's holder into a call room, routes media
among that room's members only, and never sees the media, which is end-to-end encrypted. The TX.WTF
half is cy-pca/txwtf docs/roadmap/CALLS_AND_GUESTS.md. The named sections below are the parts of
libcvc this builds on, as they stand on master 87b564733, with X8b and X9a (transfix/libcvc#1796,
#1798) taken as merged.

## 0. What is asked

1. **Call rooms (CR1):** any number of short-lived rooms on one relay, beside its main room. Each is
   made when its first member arrives with a valid call token and dropped when it is empty. Media,
   state and streams go among a call room's members only.
2. **Token admission (CR1):** the relay checks a call token signed by TX.WTF before a connection
   sends or receives anything. Plain arisrv does this, with no arisrvx program, since nicotina alone
   runs a stock arisrv beside its TX.WTF (CALLS.md Q2).
3. **Media on any relay link (CR2):** publishing and receiving audio and video on a document's
   `relay:` link, a mounted app's, or a link opened at run time for a call, not only in arigl's
   process-wide conference session. This includes the room verbs on `relay:` documents (#1655).
4. **Encrypted media frames (CR3):** each member's frames encrypted under its own sender key, the
   keys handed out pairwise and replaced whenever someone joins or leaves, and a safety code over
   all members' device keys. Native and browser alike.
5. **Call components (CR4):** the incoming-call dialog and the call window in `cvc://components/`,
   shared by nicotina, the sublevels hub app and cyprty.

Not asked:
- calls of more than 8 (CALLS.md Q4: that needs simulcast or an encrypted SFU);
- encrypting the general conference, which stays relay-routed with its area of interest and rungs
  (CALLS.md Q1);
- RM1's lobby, worlds and holons per room: a call room has no scene;
- the WebRTC media lane;
- signalling. Ringing, accepting, declining, call policy and who may call whom are TX.WTF's. libcvc
  never talks to TX.WTF about a call: the app hands it a relay URL and a token.

## 1. What exists, and what is missing

- **One room per relay.** `arisrv --room` (default `standup`) names the only room. The write gate,
  the area of interest, chat, room-calls and the stream admit seam are all built for it, and
  arisrvx's `host.room` refuses any other name (ARIADNE_WORLDS.md §1 "Rooms"). RM1, many rooms on
  one relay (ARIADNE_WORLDS.md §10, §15), is not built.
- **Joining is a self-insert.** There is no join frame. A connection is admitted by the room token,
  an ID2 guest password or arisrvx's `@host.authenticate`; its Hello `node_id` becomes its bound pid
  (`--bind-writes`); and `room-join` writes `presence.joined=1` under
  `conf.rooms.<room>.participants.<pid>` (room_intrinsics.h). There is no per-room admission hook
  (ARIADNE_CONFERENCE_ROADMAP.md §5e).
- **Media goes to every connection.** `MediaFrame` (`Frame.media`) is fanned out by `media_router`
  to every connection but its origin (media_router.h). For each receiver the area of interest gates
  it and the rung shaper re-encodes MJPEG (media_rungs.h). The area of interest fails open, and
  nothing checks membership. The WS ingest does drop a frame whose `origin_node_id` isn't its
  sender's bound pid.
- **No signed tokens.** The room token is a shared secret compared in constant time.
  `oidc::check_id_token` (oidc.h) checks a JWT's claims but not its signature. Ed25519 verification
  exists twice: `verify_device_proof` (OpenSSL, state_device_key.h), and libsodium's
  `crypto_sign_verify_detached` (net/e2ee.cpp). There is no RSA or EC verification in every build
  (ARIADNE.md §9.8.4 notes).
- **Conference media lives in arigl's `ConferenceSession`,** one per process, started from
  `CVC_ARIADNE_RELAY` (src/arigl/main.cpp). It holds capture, Opus and MJPEG encoding, publishing,
  per-peer decoding, the voice mixer and the jitter buffers. `register_room_intrinsics` is called
  only there.
  - A `relay:` block (`relay_session`) has room-calls, subscriptions, status and, with X8b, byte
    streams. It has no media and no room verbs.
  - #1655, still open, asks for the room and chat verbs on `relay:` documents. #1715 gave mounted
    apps their own `relay:` links.
- **Media is plaintext apart from TLS.** X9a's stream encryption (RELAY_STREAMS.md §2) gives CR3 its
  parts: device keys published by the relay at `participants.<pid>.device.key`, the length-prefixed
  signed hello (`x9_signed_message`), and libsodium in arigl-web and ariglx-web.
- **Device keys are per relay URL:** an HMAC of the device seed and the relay's URL, pinned by the
  relay on first use (state_device_key.h). Nothing ties one to a TX.WTF identity. CR1's token does,
  for the length of a call.
- **The planned private-room encryption** (ARIADNE_WORLDS.md §13, E0 to E5) uses X3DH and Double
  Ratchet sessions between members' long-term keys, sender keys, and SFrame media. None of it is
  built. CR3 is a narrower first step, with per-call keys and no long-term identity keys, so that
  guests and browsers are covered: TX.WTF's E2EE store doesn't open in a browser (docs/E2EE.md).
  §4.8 says how CR3 grows into E3.

## 2. CR1: call rooms and token admission

### 2.1 The call token

TX.WTF issues one token to each member who accepts a call. It is a JWT (RFC 7519) signed with
Ed25519 (`alg: EdDSA`, RFC 8037). The header is `{"alg":"EdDSA","typ":"cvc-call+jwt","kid":…}`.

| Claim | Meaning |
|---|---|
| `iss` | The TX.WTF instance's base URL. |
| `aud` | The relay's public URL, as the relay is configured to know itself (`--call-audience`). |
| `call` | TX.WTF's call id: 1 to 64 of `[A-Za-z0-9_-]`. |
| `sub` | The member's TX.WTF identity: a user id, or `guest:<id>` for a guest. |
| `name` | The name to show for the member: at most 64 bytes of UTF-8. |
| `guest` | `true` for a guest. |
| `dk` | The member's device public key for this relay: base64url of 32 bytes (§3.1). |
| `max` | The call's member cap, 2 to 8. |
| `media` | `audio` or `video`: the most the member may send. |
| `iat`, `exp` | Issued and expiry, Unix seconds. `exp - iat` is at most 300. |
| `jti` | The token's unique id. |

- **One token a member, not a member list** (CALLS.md §5.1 sketched a list). A token stays the size
  of one member, the list stays TX.WTF's to keep, and a member who accepts late is given a token
  then. "Exactly the token's members" becomes "exactly the holders of a valid token for that call".
- **Why `dk`:** a token copied off a client is useless without that device's private key.
- **Why Ed25519, and not TX.WTF's OIDC keys:** those are RSA (RS256). Every Ariadne client has
  libsodium, which verifies Ed25519 and not RSA, and CR3 has clients check each other's tokens.
  TX.WTF keeps a separate Ed25519 key for calls, with a `kid` and rotation (its spec).
- **Why a JWT:** TX.WTF signs with a stock library (PyJWT on `cryptography`), and libcvc already
  decodes JWT claims (oidc.h). Only `EdDSA` is accepted, and the algorithm comes from the key, never
  from the token's header.

### 2.2 The relay's keys

- `--call-keys FILE`: a JWK Set (RFC 7517) of Ed25519 public keys (`kty: OKP`, `crv: Ed25519`, `x`,
  `kid`), the set TX.WTF publishes at `GET /calls/keys`. It is read again on SIGHUP and when the
  file changes (checked every 10 s).
- `--call-issuer URL` is the one `iss` accepted, and `--call-audience URL` the one `aud`.
- Without `--call-keys` there are no call rooms, and a call token is refused like any other bad
  bearer.
- The relay never fetches keys itself. The deploy writes the file: a sublevels hub from its embedded
  TX.WTF, and the fleet's arisrv unit from the TX.WTF beside it. TX.WTF publishes a new key before
  it signs with it.

### 2.3 Admission

- **The token travels** as the gRPC header `authorization: Bearer cvc-call.<jwt>`, or as the
  relay-ws subprotocol `cvc-call.<jwt>`. A subprotocol is an RFC 7230 token, and every character a
  JWT uses is allowed in one. The limit is 4096 bytes; the room token's 256 doesn't apply.
- **It is checked before anything is sent,** as the room token is:
  1. its form, `alg`, `typ`, and a `kid` in the key set;
  2. the signature;
  3. `iss` and `aud` equal the configured ones; `exp` hasn't passed and `iat` isn't in the future,
     each with 30 s of skew; `exp - iat` is at most 300;
  4. its `jti` hasn't been used before (the relay keeps each until its `exp`);
  5. after the Hello, the connection's DeviceProof verifies and its device key equals `dk`. A call
     connection with no device proof is closed;
  6. the Hello's `node_id` isn't already bound in that call room;
  7. the call room has fewer than `min(max, --call-max-members)` members, and either it exists or
     the relay has fewer than `--call-rooms-max` call rooms (default 64).
- **A refusal** closes the connection with a reason a client can show: `expired`, `full` or
  `refused`. The relay logs the call id, the `sub` and the reason, never the token.
- **Under arisrvx,** arisrv checks a call token before `@host.authenticate`, which never sees it.
  The principal is `{id: sub, name, roles: ["call"], call, guest}`, as `ctx.principal` and
  `host.clients` show it. A program veto, `@host.call_admit(claims)`, can come later; it isn't in
  CR1.
- **`exp` bounds admission only.** A member stays until it leaves or its connection drops. A member
  who reconnects needs a new token, which TX.WTF gives to a member of a live call.

### 2.4 The call room

- **One connection, one room.** A call connection is in the room `call-<call>` and in no other. It
  never sees the relay's main room, and a main-room connection never sees a call room. A client
  already on the relay (in a sublevels hub) opens a second connection for the call. Admission stays
  per connection, as it is today, and none of RM1's per-room join is needed.
- **Made and dropped.** The room is made when its first member is admitted. It is dropped
  `--call-grace-s` (default 30) after its last member leaves, unless someone comes back. Dropping it
  removes `conf.rooms.call-<call>`.
- **Its tree** is `conf.rooms.call-<call>.participants.<pid>`.
  - The relay writes these, and they are relay-owned:
    - `call.sub`, `call.guest` and `profile.name`, from the token;
    - `call.token`: the member's token itself, so every member can check TX.WTF's signature over
      `sub`, `name` and `dk` (§4.2). It holds no secret, since using it takes `dk`'s private key;
    - `device` and `device.key`, as X9a writes them;
    - `presence.joined`: 1 while the member is connected. A member doesn't insert itself;
    - `net.*` and `streams.<kind>.ready`.
  - The member writes its own `voice.talking`, `video.off`, `call.hello`, `call.keys.*` and
    `call.acks.*` (§4).
- **Reads and writes.** A call connection receives `conf.rooms.call-<call>` and nothing else. The
  write gate drops its writes outside its own participant subtree.
- **Media.** `media_router` delivers a frame only to the other connections in its origin's room. A
  call room has no area of interest and no rung shaping, since the payload is ciphertext. Backlog
  drops still apply. A frame whose `stream_id` is neither `mic` nor `camera` is dropped, and so is
  `camera` from a member whose token says `media: audio`.
- **Streams (X8)** in a call room need `StreamOpen.room` to be that room, with both pids in it.
- **No room-calls and no chat** in a call room in CR1. A call's text chat is the TX.WTF conversation
  it belongs to.
- **Limits:** `--call-max-members` (default 8, at most 8), and `--call-kbps-max` per member (default
  1500 kbit/s in), enforced as today's per-connection media budget is.
- **The main room is unchanged.** Its connections, media, area of interest and rungs work as now,
  and a relay without `--call-keys` behaves exactly as it does today.

### 2.5 What an admin sees

- ID3's `server.clients` lists call connections with their `call`, `sub` and `guest`, and
  `server.kick` works on them.
- A new admin call, `server.calls`, lists the live call rooms: id, members, age and bytes. There is
  nothing else to show: the relay can't see the content.

### 2.6 As built (CR1, transfix/libcvc#1805)

The pieces: the token in `cvc/net/call_token.h`, the transports' three-step hook in
`cvc/state/state_call_gate.h` (check, join, leave), and the rooms in
`cvc/ariadne/conference/call_rooms.h`. ARIADNE.md §9.8.9 is the guide for running it. What this
section left open, as CR1 settled it:

- **The token.**
  - `aud` is a string, the relay's `--call-audience`.
  - An `nbf`, if present, must have passed (with the skew); a `crit` is refused.
  - `sub`, `kid` and `jti` are at most 128 bytes of text.
  - Each part is canonical base64url (no padding, unused bits zero), no JSON member repeats, and
    `iat`, `exp` and `nbf` are below 2^40.
- **The key set.**
  - Keys of another type than Ed25519 are skipped. A key that says `alg` must say EdDSA, and one
    that says `use` must say `sig`. A `kid` may not repeat, and a set holds at most 64 keys.
  - A set with no key is valid, and refuses every token: a key is revoked by leaving it out. A
    file that doesn't parse leaves the relay with the keys it had.
- **The refusals.**
  - Before the WebSocket upgrade: an HTTP 401 whose body is the reason. After it: a close (1008)
    whose reason is the reason.
  - gRPC: UNAUTHENTICATED before the stream is admitted; after, RESOURCE_EXHAUSTED for `full` and
    PERMISSION_DENIED for `refused`. The status message is the reason.
  - The jti is spent at step 4, so a token refused later (its `dk`, a full room) is not tried again:
    the client asks TX.WTF for a new one. The relay keeps at most 65536 spent jtis; past that, a
    new token is refused until some expire.
- **The pid.** Step 6 also refuses a pid that is not an identifier of at most 64 bytes (or begins
  with `_`), one any connection on the relay holds (the main room's or another call's: the relay
  binds one pid to one connection), and another member's pid in the call room until its grace has
  removed it, since what it wrote is still in the tree. A member's next connection, with a new token
  for the same call and `sub`, may take over its own silent pid after the inbound gate's takeover
  time (6 s), and replaces it in the room.
- **The device key.** The token's `dk` is the authority for a call connection: the relay's
  trust-on-first-use pins are neither asked nor added to. The client must send a device id (the
  proof signs it). The relay publishes the proven key as `device.key` through X9a's writer. A call
  connection that hasn't joined 10 s after it opened is closed.
- **Members who leave** are marked `presence.joined = 0`, and their subtree is removed
  `--call-grace-s` later unless they come back, as the room is.
- **Writes.** The write gate takes from a member only its own `voice.talking`, `video.off`,
  `call.hello`, and `call.keys.<pid>` and `call.acks.<pid>` entries; the rest of its participant is
  the relay's.
- **The media budget.** The relay had no per-connection media budget to reuse. `--call-kbps-max` is
  a one-second bucket on each member's media in; a frame past it is dropped and counted.
- **`streams.<kind>.ready`** is relay-owned in a call room but never written: a call room has no
  stream relay (SFU) streams, since its media rides the control connection.
- **`server.calls`** answers `{id, room, members, present: [{pid, sub, name, guest}], age_s,
  bytes_in, bytes_out}`. The bytes are the members' links' counters, read each second, so a leaver's
  last second may be missed.
- **Under arisrvx** the gate binds a member's pid with the principal `call:<call>/<sub>`, and the
  authenticate hook never sees a call token; a principal id it returns that begins `call:` is
  refused. `server.clients` and the `host.clients` mirror show `call`, `sub` and `guest`. The
  principal dict `{id: sub, name, roles: ["call"], call, guest}` is not put in arisrvx's
  principals, where it would replace a main-room principal of the same id; a call member makes no
  `room-call` in CR1, so nothing reads it. Nor do `@host.stream_admit` and `@host.stream_closed` see
  a call room's byte streams: the tokens and the room decide them (§2.4), and their pids, kinds and
  bytes are the call's. A program's say on a call would be a later `@host.call_admit`.
- **The room's name** `call-<call>` is not a C identifier. The tree takes it; a document reads it by
  a string path. With `--call-keys`, `--room` may not be a `call-*` name.
- **SIGHUP** is blocked, and taken by a thread that reloads the keys, only with `--call-keys`
  (or `--tls-cert`, whose pair one SIGHUP reloads too: transfix/libcvc#1656); without either,
  SIGHUP ends arisrv as before. The file is also checked for a change each 10 s; on Windows that
  is the only reload.

## 3. CR2: media on any relay link

### 3.1 Links opened at run time

A call's relay URL and token arrive at run time, from TX.WTF, so a document needs to open a link
itself. And a guest signs in to TX.WTF by signing a challenge with its device key.

| Verb | Does |
|---|---|
| `(relay-device-key URL)` | This device's public key for the relay at URL, base64url, without connecting. The app sends it to TX.WTF when it accepts a call, and TX.WTF puts it in the token as `dk`. |
| `(relay-open URL OPTS)` | Opens a link and returns its handle. OPTS: `call` (a call token, sent as `cvc-call.`), or `token` (a room token). The link's status is at `relays.<h>.{state, error, pid, room}`, as a `relay:` block's is. |
| `(relay-close H)` | Closes it. |
| `(device-sign-challenge URL CHALLENGE)` | Signs TX.WTF's guest challenge with this device's key for URL (the TX.WTF instance's base URL), and returns `{key, signature}`. libcvc builds the signed bytes itself, `"txwtf-guest-v1\0"` ‖ URL ‖ NUL ‖ CHALLENGE, so a document can't use the verb to sign anything else, such as a device proof for a relay (cy-pca/txwtf CALLS_AND_GUESTS.md §1). |

A sandboxed mounted app (file:, remote:) opens its own connection only, as #1715's rules say, and
needs `relay-open` in its `requires:`.

**As built (CR2a, transfix/libcvc#1807).** The verbs are in `cvc/ariadne/conference/relay_links.h`,
attached with every `relay:` host (`attach_relay`), so ari, arigl and arigl-web have them. What this
section left open, as CR2a settled it:

- **`relay-open`'s OPTS** are `call` (a call token), `token` (a room token, not with `call`), `room`
  and `name`. A call link's room is `call-<call>`, read from the token's unverified `call` claim; a
  `room` that differs is an error. It returns a handle, `rl<n>`.
- **A call link connects once.** Refused (the relay's `expired`, `full` or `refused`) or dropped, it
  ends and doesn't dial again. `state_transport::refusal()` reads the reason from a WebSocket's 401
  body or close reason, or from a gRPC status. A room-token link dials again, as a `relay:` block
  does.
- **Its status** is at `<scope>.relays.<h>`. `state` is `connecting`, `joined` (for a call link,
  once the relay has written the member's `presence.joined`), `ended` or `closed`. `error` is the
  refusal, or why it is waiting. `pid` and `room` are the link's.
- **Links belong to their opener.** A handle works only in the document or mounted application that
  opened it, and its links close when that document loads again or the application closes.
  `relay-close` doesn't wait for a dial in progress.
- **More than one relay in an app:** each link's session sends only its own participant's writes,
  and takes only its own room. Once a link is open, the document's `relay:` link does the same.
- **A sandboxed application** (`file:`, `remote:`) may `relay-open` only where its own network
  reaches (its `net.origin` grants). It never gets `relay-device-key` or `device-sign-challenge`:
  the device's keys are the host's. An argument with a NUL in it is refused.
- **`device-sign-challenge`** signs CHALLENGE as the text TX.WTF returned (its base64url, not the
  bytes it decodes to), as cy-pca/txwtf#61 does. `call_rooms_test` pins the signed bytes to
  TX.WTF's vector, and checks that TX.WTF's key and signature verify over them.
- **The room and chat verbs** take a link's handle as ROOM, and on a `relay:` document its room's
  name. On a call link, `room-join` writes no presence. Chat on a room's name is read-only: posting
  takes `room-join`.
- In arigl's conference mode a document has `relay-open` too (§3.2). The conference holds the
  `relay:` link; once a document opens a link of its own, the conference sends only its own
  participant.

### 3.2 Media on a link

The verbs, the rules and the state below were settled on 2026-12-12, before CR2b was built.

- What `ConferenceSession` does for media is in a `room_media_client` (`room_media.h`) for each
  link, beside X8b's `room_stream_client`: the mic and camera publishers, the per-peer decoders,
  the jitter buffers and `media.<pid>.jb.*`. `ConferenceSession` keeps its world, holon,
  area-of-interest view and avatar, and uses a `room_media_client` for its media. Every client's
  voices go to one `media_output`: the mixer, and the device the host opens on it.
- **`link: H`.** `stream-capture-camera`, `stream-capture-audio`, `stream-set-muted` and the
  `stream_view` widget take an optional `link: H`:
  - `stream-capture-camera` and `stream-capture-audio` publish that capture on H, as this member's
    `camera` or `mic`.
  - `stream-set-muted` writes `video.off`, or stops the mic, on H.
  - `stream_view` with `peer: PID` shows that peer's camera on H.
  - H is a handle from the document's own `relay-open`, or `"relay"` for its `relay:` block. A
    document publishes only on links it holds itself: a mounted app can't publish on the shell's
    link or another app's (#1715).
  - When H closes, or the capture is closed, publishing on H stops at once, and its state keys are
    cleared.
- **No publishing without `link:`.** Without it the verbs work as they always have: in arigl's
  conference mode the conference session sends the document's camera and mic; otherwise a capture
  is local, and nothing sends it. A `relay:` document with a camera or mic preview doesn't start
  sending them to its room unless it says so.
- **Receiving is opt-in too** (decided 2026-12-12). A link takes in its peers' media only once the
  document first names it with `link: H` (a capture, a mute or a `stream_view`). Until then the
  relay's media frames for it are dropped, as they always were for a `relay:` document. A call
  link starts receiving as call-join starts its mic on it. Closing H stops it, and its media state
  goes at once.
- **`link: "relay"` is strict** (decided 2026-12-12): it names the `relay:` session only for the
  scope that holds it alone, the host document or an application with a session of its own. An
  application sharing its host's session is refused, and told to `relay-open` a link of its own.
- **State.** A run-time link's media is under `<scope>.relays.<h>`: `media.<pid>.{camera,talking}`,
  `media.<pid>.jb.*` and `audio.*`. The `relay:` link's is under `<scope>.relay`. Each peer's local
  volume and mute are at `<base>.peer.<pid>.{vol,muted}`.
- **The room verbs on a `relay:` or run-time link (#1655):** `room-join`, `room-leave`,
  `room-roster`, `room-bridged-rev` and the `chat-*` verbs, with ROOM the link's room. On a call
  link, `room-join` does nothing, since the relay joined the member.
- **The browser** (CR2c, decided 2026-12-12). arigl-web's capture (getUserMedia and its
  AudioWorklets) feeds the link's publisher, not a process-wide one: each capture verb with
  `link: H` publishes on H. The device is the browser's default, as now. libopus has no `-pthread`
  wasm build, so the wasm-mt page has no WebSocket transport and no links: this is the
  single-threaded page.
  - **One page-wide clock.** `media_output` keeps a list of audio steps. Every client whose audio
    runs on the page's thread (`audio_threads` false) puts its `audio_tick` there while it runs,
    and takes it off in `stop()`. arigl owns the page's one `web_audio::audio_clock`, which runs
    them all (`media_output::tick`) on every worklet message, so a link's mic and its members'
    voices go on between frames and in a hidden tab, as the conference's did. The conference's own
    clock is gone; its client is on the same list. The host marks its frame (`frame_scope`, around
    `rt.step` and the conference's pump), and no step runs inside it, since JSPI can re-enter
    mid-frame.
  - **A hidden tab's camera stops**, as the conference's does: the browser runs no camera frames
    there. That is accepted, and no `video.off` is written for it. A `stream_view` with `link:` and
    `peer:` shows the member's last frame dimmed, marked "paused", once none has come for 2 s.
  - **A mic or camera stream with no room for another subscriber is refused.** Each link and the
    conference it is sent on is one subscriber, so the stream needs `expected_subscribers` for
    them all, and a mic `subscriber_depth` 8. `stream-capture-audio` or `stream-capture-camera`
    with `link: H` then answers `ok: #f` with the reason, and the client logs it once.
  - **Tests:** `arigl_web_links.mjs` in the arigl-web CI job. Two pages, each a `relay:` document,
    send Chrome's fake mic and camera with `link: "relay"` through stock arisrv over WS. Each gets
    the other's camera, and the voice is heard at least 90% of the time with both tabs visible,
    the sender's hidden, or the receiver's.
  - **For later:** call-token links in the browser. The page's device key is random and kept in
    its localStorage, so a test reads `(relay-device-key URL)` from the page and then mints the
    token. `relay:` links take the same media path.
- **One output.** The voice mixer mixes every link's peers to the one output device. A call and the
  general conference can both be open: arigl's conference mode registers `relay-open` too. Muting
  the conference while a call is live is the call components' job (§5), not libcvc's.
- **Not on links (CR2b), for later:** the RTC fast lane (a link's media rides its state
  connection), and spatial gain (a link's peer plays at its own volume, with no distance fade).

## 4. CR3: encrypted media frames

### 4.1 Keys

Each member has, for each call:
- its **device key** (Ed25519, for this relay's URL), vouched for twice: by the relay (`device.key`)
  and by TX.WTF (`dk` in the signed `call.token`);
- an **ephemeral X25519 key**, made when it is admitted and never reused;
- a **sender key**: 32 random bytes with a key id (`kid`: 0, 1, 2 and so on), replaced whenever
  someone joins or leaves.

### 4.2 The hello

- When admitted, each member writes `call.hello`: a version byte (1), its device key (32), its
  ephemeral key (32) and an Ed25519 signature (64). That is 129 bytes, as X9's hello is.
- The signed bytes are `"cvc-call-v1"`, the call id, its own pid, the BLAKE2b-256 digest of its
  own `call.token`, its device key and its ephemeral key, each length-prefixed as
  `x9_signed_message` does it.
  - The digest binds the hello to the token (decided 2026-12-13). A receiver hashes the
    `call.token` the relay shows at that pid, so another valid token that names the same device
    key doesn't verify there.
  - The hello on the wire stays 129 bytes.
  - TX.WTF's own check, that an app holds the device key it asks a token for, is a later item
    (§4.7).
- A member uses a peer's hello only if:
  - the peer's `call.token` verifies under TX.WTF's key (fetched from TX.WTF by the app, not from
    the relay), with the right `call` and `aud`;
  - its `dk` equals the relay's `device.key`;
  - and the hello's signature verifies under that key.
- **The token's times** (decided 2026-12-13). A member doesn't check a peer's `iat`, `nbf` or
  `jti` against its own clock: the relay checked them at admission, and `exp` bounds admission
  only. But a peer's token whose `exp` is more than a day past (`kCallTokenMaxAgeS`) is refused,
  so an old token isn't replayed across days. Replaying one at all takes its `dk`'s private key,
  since the hello must verify under it.
- **The known limit:** a member whom TX.WTF removes can be readmitted by a misbehaving relay until
  that bound, since members see no revocations. Real revocation is later work.
- **The keys come from the app.** `relay-open` takes them as `call_keys` and `call_issuer`, and
  refuses a call's link without them: it fails closed.

### 4.3 Handing out sender keys

- **The wrapping.** For each other member B, A derives a pairwise key with `crypto_kx` from A's
  ephemeral pair and B's ephemeral public key; the member whose pid sorts lower takes the client
  side. A then writes `call.keys.<B>`: the `kid` (4 bytes), a nonce (24), and the sender key
  encrypted with XChaCha20-Poly1305 (48). That is 76 bytes. The associated data is
  `"cvc-call-keys-v1"`, the call id, A's pid, B's pid and the `kid`. Only B can open it; the relay
  and the others see opaque bytes.
- **When.** Each member hands out a key when it is admitted, to everyone present. When someone
  joins, each member makes a new key and hands it to everyone, the newcomer included. When someone
  leaves, each member makes a new key and hands it to those left.
- **Switching.**
  - After a join, a sender waits until each member has written `call.acks.<A> = kid` (it holds the
    key), or 1 s has passed, then sends under the new key.
  - After a leave, it switches at once: the leaver mustn't read another frame. A member still
    waiting for the key drops a few frames.
- **Old keys** (as decided 2026-12-13). A receiver keeps a sender's older key, for frames still in
  flight, until a newer one has either opened a frame 2 s ago or been taken 3 s ago, whichever
  comes first, so a quiet sender's old key goes too.
  - After a leave it sees, every key it took before the leave goes 3 s later, a newer one or not
    (the leaver's own keys aside). A relay that holds back a sender's new wrap doesn't keep alive
    the old key the leaver also has. A relay that hides the leave shows in the safety code: that is
    the limit.
  - It never drops the key that last opened a frame to make room.
  - A member that left is opened for 2 s more, then not, and its state goes.
- **No going back.** A receiver keeps, for the whole call, a record per sender pid, ephemeral key
  (an epoch) and kid: the key's replay windows (one per stream) and when it goes. The record outlives
  the sender's entry, so a relay that hides a member and shows it again, or shows inputs that fail
  a check for a while, changes nothing.
  - Within an epoch it takes only a kid newer than any it has taken, or one it took before that
    hasn't gone yet. That one comes back with its old windows and its deadline, so what was
    sealed under it doesn't open again. A wrap of a key that has gone brings nothing back.
  - A key that has gone has its record erased. The epoch keeps only the newest kid it has taken, and
    that is enough for the rule above. So a member that rekeys at will costs the others only the
    keys still in their time.
  - A hello whose ephemeral key the sender has already replaced is refused, so an old epoch's keys
    and frames don't come back either.
  - A replay window is added only for a frame that authenticates, and for at most 16 streams a key.
    A frame on a 17th stream counts as failed.

### 4.4 The frame

- **The layout.** `MediaFrame.payload` is an SFrame header, the ciphertext, and a 16-byte tag. The
  header is RFC 9605's: a config byte, then KID and CTR, each 0 to 8 bytes. KID is the sender key's
  `kid`. CTR is a counter kept by the sender across all its streams; it starts at 0 and never
  repeats under one key.
- **The cipher** is ChaCha20-Poly1305 (IETF, `crypto_aead_chacha20poly1305_ietf`), not one of RFC
  9605's AES suites. libsodium's AES-GCM needs AES-NI and isn't in the browser build. So the frames
  are SFrame-shaped, not SFrame.
- **The key and nonce.** From each sender key:
  - `key = crypto_kdf_derive_from_key(32, 1, "cvccall1", sender key)`;
  - `salt` = the first 12 bytes of `crypto_kdf_derive_from_key(16, 2, "cvccall1", sender key)`.
  - The nonce is the salt XOR the counter, taken as a 96-bit big-endian number, as RFC 9605 forms
    it.
- **The associated data** is the SFrame header, then the call id and every clear field of the
  `MediaFrame`, each length-prefixed: `origin_node_id`, `stream_id`, `codec`, `width`, `height`,
  `layer`, `seq`, `pts_seconds`, `sample_rate` and `channels`. The relay can read them, but can't
  change any of them without the frame failing.
- **The layer** (decided 2026-12-12, §7 Q5). `MediaFrame` gains a clear `layer`, one byte: 0 is the
  full encoding, 1 a reduced one. CR3 always sends 0. With simulcast (CR3c), a camera sends both,
  each encrypted on its own, under the same sender key, its CTR from the sender's one counter, as
  for every stream (above): two layers never share a nonce. The relay picks one for each receiver.
  Fixed now, it means the frame doesn't change when simulcast comes.
- **Replays.** A receiver keeps, for each sender and key, the highest counter and a 64-frame window.
  A repeated or older frame is dropped.
- **The cost** is about 20 bytes a frame: 1 config byte, about 3 bytes of KID and CTR, and the
  16-byte tag. On 20 ms Opus frames that is 8 kbit/s; on video it is negligible.
- **A frame that fails** is dropped and counted, in `media.<pid>.e2ee.{ok, failed, nokey}`.

### 4.5 The safety code

- **What's hashed** (decided 2026-12-13): BLAKE2b (`crypto_generichash`, 64 bytes, no key) over
  `"cvc-call-safety-v1"`, the call id (length-prefixed), and the 32-byte device keys of every
  present verified member, this one's included, sorted and without repeats.
  - Not the pids or the ephemeral keys. The ephemeral keys are already bound by the device keys'
    signatures on the hellos, and both change at every reconnect.
  - A code that changed whenever someone rejoined would teach members to ignore it. This one
    changes only when the set of devices does, which is what a substituted `dk` changes, whether
    it came from a relay or from a token mint.
- **The digits, without bias:**
  - Take the 64 bytes as eight 8-byte big-endian numbers, and keep those below
    floor(2^64 / 10^10) × 10^10.
  - The first two kept give the two halves, each that number mod 10^10, zero-padded to 10
    digits.
  - A number is set aside with a chance of about 2 × 10^-10. If fewer than two of the eight are
    kept, the hash is taken again with a counter byte after the domain string.
  - It shows as 20 digits in 4 groups of 5, short enough to read aloud on the call.
- **When it changes:** a device joins or leaves. A member who reconnects from the same device
  leaves it as it was, and two members whose views differ by a hidden or swapped device see
  different codes. The call window says when it changes, and reads it at
  `relays.<H>.call.safety`, with how many devices it covers at `call.safety_members`.
- **Who's who.** The window names each tile from the member's verified `call.token`: its `name`, its
  `sub` and a guest badge. A relay that lies about names is caught, unless TX.WTF itself lies. The
  safety code is for members who trust neither.

### 4.6 As built (CR3)

The pieces:
- the byte formats in `cvc/ariadne/conference/call_frame.h`: the hello's signed bytes, the wrap,
  the SFrame header and frame, and the replay window;
- each call link's session in `cvc/ariadne/conference/call_e2ee.h`;
- the member's token check, `check_call_token_member`, in `cvc/net/call_token.h`.

`relay_session` runs a call link's media through the session: it seals each frame it sends and
opens each frame it takes. ARIADNE.md §9.8.10 is the guide. What this section left open, as CR3
settled it:

- **Acks are per pair.** In each receiver B's own subtree, `call.acks.<A>` is the decimal kid of
  sender A's key that B holds. It's the `call.acks.<pid>` entry CR1's write gate takes. A sender
  switches to its new key once every present verified member's `call.acks.<sender>` names it, or
  1 s after a join, or at once after a leave.
- **The sender's pid** is in the frame's associated data as `origin_node_id`. The receiver also
  finds the key by it, and the relay pins it to the connection that sent the frame.
- **The layer's byte is injective.** `MediaFrame.layer` is a `uint32` in the proto, carried by
  both transports. The associated data holds it as one byte, so a sender refuses a layer above
  255, and a receiver drops one before decrypting.
- **The counter** is one 64-bit counter per sender key, across every stream and layer, starting at
  0. It isn't kept across connections, and needn't be: a call's link connects once, and a new
  connection is a new session with a new ephemeral key and new random sender keys. If the counter
  ever reaches its end, a new key is made.
- **A peer's new hello** (its next connection, taking over its silent pid) starts a new epoch.
  Its old epoch's keys and records go (only that the epoch was replaced is kept), and it counts as
  a join. So does a member that comes back
  present with the hello it had, since it holds none of the keys made while it was away.
- **Replay windows are per stream.** The 64-frame window is kept per (key, `stream_id`), since
  `stream_id` is in the associated data, in the key's record. A frame that doesn't authenticate
  adds none, so a relay inventing streams costs nothing. A key keeps windows for 16 streams at
  most, since its sender picks the stream ids. A key that has gone is erased with its windows.
- **A member that doesn't verify is checked again at most once a second,** or when what it shows
  changes, so a bad token doesn't cost a check every frame.
- **Only a call's link takes a call's token.** A `cvc-call.` token given any other way is refused:
  through `token`, a `relay:` block, a credential, `env:` or `file:`. So is a `call-` room on a
  room token's link. Otherwise the link's media would go in the clear.
  - A link's token is one bearer token, however it was given. The WebSocket relay reads a comma as
    a second subprotocol, so `x,cvc-call.…` would otherwise be offered as a call's token.
- **Ending wipes the keys.** A call link that ends, refused or lost, wipes its keys then, not at
  `relay-close`. A peer that fails a check has its pair keys wiped.
- **The known answer.** `call_frame_test` pins one frame to bytes computed apart from libcvc
  (Python's BLAKE2b and the cryptography package's ChaCha20-Poly1305).

### 4.7 What the relay sees

The relay sees:
- who is in which call (each `sub`, as its token says) and each member's device key;
- frame sizes and timing, and the clear fields: stream kind, codec, video size;
- each member's `voice.talking` and `video.off`, which stay in the clear in the room's tree.

It doesn't see audio, video or keys. What it can still do, as in SFrame:
- **Forge, with a member's help.** Sender keys are symmetric, so a member who holds another's key
  can, with the relay, forge frames as that member.
- **Readmit a removed member for a day.** A member removed by TX.WTF can be readmitted by a
  misbehaving relay until its token's `exp` is a day past, since members see no revocations.
- **Show a newcomer's refusal in a long call.** A call longer than 24 h has a newcomer refuse a
  long-present member's token.
- **Cut off a sender's media to a member until its next rekey.** The relay can deliver a sender's
  new wrap, the one made after a leave, before the leave itself. Then the leave's deadline expires
  that new key, and the member gets `nokey` for the sender until the sender rekeys again. A relay can
  deny service anyway; this is one more way.

Real revocation, and TX.WTF checking that an app holds the device key it asks a token for, are
later work.

### 4.8 Growing into E3

ARIADNE_WORLDS.md §13's E2 and E3 keep sender keys and SFrame-shaped media. What changes is how keys
travel, over Double Ratchet sessions between long-term identity keys instead of per-call ephemeral
X25519, and who admits a member: an invitation instead of a TX.WTF token. The frame format of §4.4
is meant to stay.

## 5. CR4: the call components

`cvc://components/call.ari`, imported by nicotina, the sublevels hub app and cyprty. It knows
nothing of TX.WTF: the app that rang does the signalling, and hands the component a relay URL, a
token and what to show.

- **`call_incoming`** (args: `id`, `from`, `guest`, `video`, `group`, `warn`): who is calling, a
  guest badge, `warn` when the app sets it, Accept with audio, Accept with video (shown only when
  `video` is true), and Decline. `warn` is for TX.WTF's `blocked_present`: someone the user blocked
  is in the call, and the user is told before accepting (Joe, 2026-12-09). It writes `<id>.choice`
  as `audio`, `video` or `decline`, and the app acts on that. It rings with a short tone through the
  mixer unless the app mutes it.
- **`call_window`** (args: `id`, `title`): a tile for each member, showing its camera's
  `stream_view`, or its name and a talking dot when its camera is off. Then Mute, Camera, Hang up,
  and the safety code, shown on demand and marked when it changes. The tiles are laid out for 1 to 8
  members.
- **Functions:**
  - `(call-join ID URL TOKEN MEDIA KEYS)` opens the link (`relay-open`), starts the mic, and the
    camera if MEDIA is `video`, and runs CR3. KEYS is TX.WTF's call key set, which the app fetched.
  - `(call-step ID)` goes in `on_tick`.
  - `(call-leave ID)` closes the link.
  - `ID.state` is `connecting`, `live` or `ended`, with `ID.reason`.
- **A host with no audio,** such as ari in a terminal, shows the members, their talking dots and the
  safety code, and says it can't play the call.

### 5.1 As built (CR4)

Decided 2026-12-18, from the plan the spec writer reviewed:
- **`(call-join ID URL TOKEN OPTS)`**, with OPTS a dict `{media, keys, issuer}`, as relay-open takes
  its options. With no keys or no issuer the call ends at once (`ID.state` is `ended`, with the
  reason): a call is never joined without its end-to-end encryption.
- **`call_incoming`'s per-call values are state, not args.** A unit's args are fixed when the
  document loads, and a call rings later. The app writes `ID.from`, `ID.guest`, `ID.video`,
  `ID.group` and `ID.warn`, and shows the dialog with `ID.open` set to "1". Its args are `id` and
  `title`.
- **A window's title is state as well** (2026-12-19). `call_window` and `call_incoming` each
  show `ID.title` while it holds a non-empty value, such as "Call with Ada" written before
  `call-join`, and otherwise their `title` arg (Call, Incoming call). It is the window's `bind:`
  (ARIADNE_SPEC.md, `window:`), so every host draws it, and the window's identity, `ID_window`,
  stays the same as the title changes.
- **The ring:** `(call-incoming-step ID)` calls `(audio-tone "call-ring" ...)` each tick while the
  dialog is open, unless `ID.ring` is "0". `audio-tone` is new: a cadence of two tones, 1 s on and
  2 s off, fed into the app's one output (`media_output`'s mixer) just ahead of now, so it runs dry
  by itself once the calls stop. It only plays: nothing of it is captured or sent. It stops on a
  choice, on `call-join`, when `ID.open` goes "0", and on `(audio-tone-stop KEY)`. With no audio
  output it answers `ok #f`. A KEY is at most 64 bytes (a ValueError past it), and at most 4 tones
  play at once in an app (a fifth answers `ok #f`, "too many tones playing"; one already playing
  always tops up), so a document can't grow the tones or the mixer without bound.
  - As a new tone starts, every tone not fed for a second gives up its place, so tones a closed
    document left behind don't block a ring.
  - The 4 is the app's tree setting `ariadne.limits.audio_tones`, 1 to 64, read on every new tone.
    Anything else keeps 4, 0 included: there is no "no limit".
  - The host sets it, or a document in its `state:` block, `/ariadne.limits.audio_tones: 8` (a
    leading `/` is the app root there, §7.1), a mounted one included. A sandboxed document's
    (`file:` or `remote:`) app-root seeds are left out, and a program's writes stay in its own
    subtree, so a sandboxed application can't raise it.
- **The tiles:** you first, then the others in pid order, at most 8 (a 9th and more are counted
  under them). A member's name comes only from its verified call token (`call.members.<pid>.name`),
  never from the relay's roster. A present member that doesn't verify shows "not verified: <why>",
  and no camera. A tile shows the member's camera while it sends one, and otherwise the name. The
  name is green, with "talking" beside it, while the member talks (`media.<pid>.talking`, or,
  where the link has no media, its `room-roster` entry's `talking`, the room's `voice.talking`; a
  program can't read the room's tree itself, which is outside its document's subtree). That is
  text, not a `status_dot`, which only cvcGL hosts register, so `ari` would warn at load.
  - The layouts are 1, 2 side by side, 2×2, 3×2 and 4×2, each a fixed grid chosen by `ID.layout`.
    `call_tile` is the tile, a unit that isn't a window, included with `i: "{i}"` from the repeat.
  - `call-step` runs every tick inside `on_tick`'s step budget (5,000 by default,
    `ariadne.limits.action_max_steps`). So each tile is written only when what it shows changes. In
    a call of more than 4 it looks at two tiles a tick, in turn, each every fourth tick, and at once
    at a tile whose member changed. A tick of a call of 8 costs about 2,300 steps.
- **The buttons** are one each, whatever the state: Mute, Camera, Safety code and Hang up. Your
  tile says when you're muted, and "(changed)" stands beside Safety code. A terminal's focus stays
  on a button as it's pressed.
- **The safety code** shows on demand, and "(changed)" marks it while it differs from the one last
  shown.
- **A host without audio** is `(not (has? "audio.out"))`. `audio.out` is a new capability token:
  the host installed an audio output (arigl's window, a browser), which `arigl --terminal` and `ari`
  don't. Such a member joins without sending media, its own tile says so, and its window shows who
  is in the call, who talks and the code, with a line that it can't play the call.
- **Synthetic media:** where `cam_synthetic` is "1" the component captures arigl's test pattern
  and a tone, as conference.ari does. arigl seeds it from `CVC_ARIADNE_SYNTHETIC_CAM` in any mode
  now, not only in conference mode.
- **Out of scope:** device pickers (device 0, as conference.ari's first open), per-member volume,
  more than 8 tiles, and the ring's timeout, which is the signalling's.
- **Tests:**
  - goldens of the call window at 1, 2, 5 and 8 members, and of the dialog (`cvcgl_ari_golden`,
    which now has the streaming widgets and an audio output that never opens);
  - `call_titled`, a golden of both windows titled from `ID.title`. In `call_window_2`, the
    call.title is empty, so the window keeps Call;
  - `ari_call_component`, the functions over fakes;
  - `ari_run_call_{ftxui,tvision}`, a tmux walk of the terminal form, with the window titled from
    `call.title`;
  - `arisrv_calls_arigl`, whose two arigl members now join, step and leave through the component,
    with its window drawn.

## 6. Phases

1. **CR1: call rooms and token admission in arisrv** (§2).
   - Tests: a token refused for each bad part (signature, `iss`, `aud`, `exp`, `iat`, a reused
     `jti`, `dk` not the device's, no device proof, a full room, too many rooms). Two calls and the
     main room on one relay, with no media, state or stream crossing between them. A room made on
     first admission and dropped after the grace. `server.calls`.
   - Depends on nothing new; it reuses X9a's `device.key`.
2. **CR2: media on any relay link, links opened at run time, and the room verbs on `relay:`
   documents, which closes #1655** (§3).
   - Tests: two arigl processes, each running a `relay:` document, exchange mic and camera through
     stock arisrv over WS and gRPC. arigl-web does the same in the wasm CI lane. arigl's conference
     mode passes its existing tests unchanged.
   - It can be built alongside CR1.
3. **CR3: encrypted media frames** (§4). It needs CR1 (the call room's tree) and CR2 (media on a
   link).
   - Tests: each of these relay misbehaviours is caught: a changed clear field, a replayed frame, a
     swapped `call.keys` entry, a different `device.key`, a `call.token` from another call.
   - A leaver can't open frames sent after it left, and the safety code matches at every end.
   - The browser path runs under node, as X9a's test does.
4. **CR4: the call components** (§5). It needs CR2 and CR3.
   - Tests: snapshots of both units at 1, 2, 5 and 8 members, and a tmux walk of the terminal
     version.
   - arigl in Xvfb with synthetic cameras (`CVC_ARIADNE_SYNTHETIC_CAM`).

## 7. Open questions

- **Q1: the token's form.** A JWT signed with EdDSA (proposed, §2.1), or a signed blob of libcvc's
  own. A JWT costs a JSON parse and base64url, which libcvc has, and lets TX.WTF use PyJWT.
- **Q2: how sender keys travel.** Through the room's tree (proposed, §4.3), or over X9 streams
  between each pair of members. The tree is simpler and survives a reconnect. Streams would mean 28
  of them for 8 members.
- **Q3: whether the relay should see names.** In CR1 it reads `name` from the token for
  `server.clients`. It could see only `sub`, and leave names to the members, who read them from the
  verified tokens anyway.
- **Q4: one connection per call** (proposed, §2.4), or joining a call room on a connection already
  open, which needs RM1's per-room join first.
- **Q5: rate adaptation on encrypted media. Decided (2026-12-12): the sender adapts, and the relay
  only chooses.** Joe asked whether, since the relay can't re-encode encrypted media for
  bandwidth, the clients, which "have visibility on their own connectivity to the server and the
  other clients in the chat/call", can "adjust their own encoding data rates shaped against their
  connectivity" ("yes, send the rate adaptation question to the spec writer"). They can:
  - **CR3b, the sender adapts** (after CR3). It sets the Opus bitrate (16 to 48 kbit/s, with Opus
    FEC on while there is loss) and the camera's size, frame rate and JPEG quality. It works from
    its own uplink (`link_reports`, the media it has queued, write stalls), from the members'
    `net.*` in the call room, and from the receivers' reports.
  - **The receivers' reports.** Each member writes `call.rx.<pid>` = `{loss, late, underruns}`,
    what it sees of PID's media, at most once a second. The short list of keys a member writes
    (§2.4) gains it. It is metadata about the call's own quality, which the relay and the other
    members can read, and that is accepted.
  - **CR3c, simulcast for the camera.** Two layers, for example 320x240 at 15 fps and 160x120 at
    7.5. Each is encrypted on its own, under the same sender key, its CTR from the sender's one
    counter, as for every stream (§4.4), and the relay picks one for each receiver from that
    receiver's backlog, without decrypting. In a call room this takes the place of `media_rungs`,
    which re-encodes, and can't with ciphertext. Audio stays one layer and adapts by its bitrate.
  - **Now:** §4.4's clear fields gain `layer`, in the associated data, so CR3's frame doesn't change
    when simulcast lands.
  - **The order:** CR3 (with `layer`, always 0), then CR3b (the sender's adaptation and
    `call.rx.<pid>`), then CR3c (the second camera layer and the relay's choice). None of it touches
    CR2.
