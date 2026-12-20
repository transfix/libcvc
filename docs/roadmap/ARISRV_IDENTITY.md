# arisrv identity, admission and admin (ID1–ID5)

Status: ID1 (#1293), ID2 and ID3 are built, and so is ID4a (#1296) with arisrv's wiring of it;
ID4b and ID4c are the plan. It extends the conference roadmap's §5f (room token,
device id, device keys) and the scripting hosts' S5 (`set_authenticator`, principals, role gates),
S3 (client programs) and G4 (client WebAssembly guests, #1283). It sits beside the resident guests
plan (#1290, `ARIADNE_RESIDENT_GUESTS.md`), whose gas ledger keys on this plan's identity.

## 0. What is asked

1. **A stable identity for every client**, both connected and previously connected. By default it
   is a semi-anonymous id hash made from the client's hardware, OS user, and the public and local
   IP addresses it connects from.
2. **A log for each id**: its connections, with IP and geographic information where available,
   and which of them are active. The log is kept in the state tree, in an area private to the
   server.
3. **A username for each id.** A client can change its own, and any other self settings the
   server offers, through a room call.
4. **Basic authentication that works without OIDC.** There are no per-user passwords yet. There
   is an optional **guest password** a client may need to connect at all. There is also a
   Quake-style **rcon password**: a connection that submits it may use admin commands, and a new
   connection must submit it again.
5. **Client guest programs on the server**, WebAssembly and Python, allowed by the server's
   settings, with memory and compute limits for each client.
6. Identities may be ephemeral. Nothing has to survive a restart yet. (Since D9, 2026-12-20, a
   relay may keep ids and names across a restart: 2.10.)
7. **What kind of client each identity is, and what it can do** (Joe, 2026-11-26). Each identity
   is flagged with the kind of client it operates as and the services it is capable of: a legacy
   NMDC client, a full sublevels or nicotina client with file sharing and conference features, a
   generic arigl client, and so on. NMDC users connected through the net engine are in the same
   client list, so `server.clients`, kick and ban cover them too.

## 1. What exists

| Piece | Where | What it gives |
|---|---|---|
| Device id | `state_identity.h` `default_device_id`, `scoped_device_id`; `Hello.device_id` | A salted SHA-256 of the machine id, host name and OS user, scoped to the relay. A browser keeps a random one in `localStorage`. An identifier, not a credential. |
| Device key | `state_device_key.h`, `Hello.nonce` + `DeviceProof` | Ed25519 per relay, pinned on first use. A verified device gets `participants.<pid>.device` (`room_net.cpp` `write_link_devices`). |
| Room token | `--room-token-file`, `CVC_ARISRV_ROOM_TOKEN` | A shared secret in the bearer slot, checked before admission: gRPC `authorization: Bearer`, WebSocket `cvc-token.<t>`. `valid_bearer_token` allows 1–4096 characters of `[A-Za-z0-9._~-]`. |
| Authenticate hook | `state_transport::set_authenticator`, `@host.authenticate` | A principal `{id, roles}` per connection, from `{bearer, transport, peer}`. It keys bound writes, `ctx.principal`, call limits and `host.disconnect`. When it is set, it decides instead of the room token. |
| Role gates | `@export(roles=[...])` | A caller without one of the roles gets `forbidden`. |
| Private tree | arisrv `main.cpp`: the shard's interest is `conf`; `ServerDocument::scope` adds each `publish:` namespace | **Nothing else in the relay's tree is ever sent.** A root outside `conf` and every `publish:` namespace is private by construction. S6's read scope only narrows what is published. |
| Room calls | `call_step` in arisrv `main.cpp` | Handles `program` (S3) and `guest` (G4). Every `fn` goes to arisrvx's Python, or fails with `unavailable`. |
| Client caps | `ServerBlock::client_programs`, `client_guests` (`server_document.h`) | `{steps, time, memory_mb}` for every client alike, below `ariadne.limits.action_max_*`. A guest's memory is 16 MiB by default, and a module at most 1 MiB. |
| Participant name | `participants.<pid>.profile.name`, set by `room_join` (`room_intrinsics.cpp`) | Written by the client itself. The gate allows it, because it is in the client's own subtree. |

What is missing: a server-side record of who connected, a username the server owns, a password a
person can type, an admin layer, and caps that differ by client.

## 2. Design

### 2.1 The client id (ID1)

```
client_id = "c" + first 31 hex of SHA-256("cvc-client-id/1" | relay salt | "device" | device id)
          = "c" + first 31 hex of SHA-256("cvc-client-id/1" | relay salt | "address" | local address | public address)   with no device id
```

The leading `c` makes the id a state name (a letter, then letters and digits), so it keys a node.

- **device id**: the `Hello.device_id` the relay already takes. It covers the hardware, host name
  and OS user, and is already scoped to the relay. The device key's pin already ties one key to
  each device id, so the key isn't hashed in. The record's `verified` says whether it was proved.
- **The addresses are logged, not hashed in (D1).** Each connection's entry has both:
  - the **public address** the transport sees (`state_credential.peer`). Behind a reverse proxy
    that is the proxy's address. Trusting `X-Forwarded-For` needs a flag of its own, which is left
    for later.
  - the **local address**, from a new `Hello.local_address`: the client's own end of the
    connection (`getsockname`). A browser can't see it and sends "".

  A laptop on a new network keeps its id and its username.
- **A client that sends no device id** is hashed on its two addresses. That covers an old client,
  or a browser page with no storage.
- **relay salt**: random for each process, unless `--identity-salt-file` keeps one (2.10). A
  random one means two relays, or one relay across a restart, cannot link ids.
- Each input is length-prefixed, so no two inputs collide by concatenation.

The id is an **identifier, not a credential**, as the device id is. The record says whether the
device behind it proved its key (`verified`), and notes the device tag. An admin can then see "the
same device on another network" even when the ids differ.

### 2.2 The registry (ID1)

The relay keeps one `client_registry`, a caller-owned object made in arisrv's `main()` beside the
gate, so there is no singleton. Its records are mirrored under one private root, outside `conf`:

```
arisrv.clients.<client_id>.
    username            the server's name for it (2.3)
    device              its room-scoped device tag, "" if unverified
    verified            whether its device proved its key
    first_seen          last_seen         (UTC, ISO 8601)
    active              whether any of its connections is open
    admin               whether a connection of it holds rcon now (2.5)
    limits.*            its caps when they differ from the defaults (2.6)
    connections.n<seq>.
        pid  transport  public  local  opened  closed  active     (geo.{country, region, city}: ID4c)
```

- **Private, with a test.** The root is outside the shard's interest and every `publish:`
  namespace, so it is never sent. A test joins a client and checks that nothing under
  `arisrv.` reaches it, in the live stream, the bootstrap or a snapshot reply. `room_write_gate`
  already refuses a client's write there. The server document doesn't see it either, unless a
  later part gives it a read-only link, as S0 does for `room`.
- **Bounded.** A record keeps its last 32 connections. The registry keeps at most 4096 records and
  drops the inactive one that was seen longest ago. Each cap is a flag. A client that reconnects
  over and over adds connections to one record, not new records.
- **Active flags.** A connection's entry is written at its Hello and closed when the transport
  reports it gone (`set_on_connection_closed`, applied in the room step where `room_leave` runs).
  `active` on the record is "any connection active".
- **Geographic info.** Empty by default, and never a network call on the relay loop. arisrvx gets
  an optional `@host.geolocate(address)` hook that returns `{country, region, city}` on the script
  thread, so an operator can use their own GeoIP database. Bundling one is left out: GeoLite2
  needs a licence key, and DB-IP Lite needs attribution.
- **The seam for other parts:**
  - `client_registry::identity_key(pid)`: the client id behind a pid, for this relay's records.
  - **#1290's gas ledger must not key on the client id.** Its salt is new each run unless the
    relay keeps one (2.10), and a client with no device id is hashed on its addresses. The ledger keys on the principal, else on the
    verified device tag (`record_of(pid)->device`).
  - `client_registry::is_admin(pid)`: whether the connection holding that pid holds rcon (2.5).
    #1290's D10 uses it beside `admin_role`.
  - `client_registry::limits(pid)`: that client's overrides (2.6), or nullopt.
- **In Python** (ID4's side): `host.clients` is a read-only view (`host.clients[id]`,
  `host.clients.active()`), and `ctx.client` is the caller's record.

### 2.3 The username and self settings (ID1)

- `participants.<pid>.profile.name` becomes **relay-owned**: it goes on `room_write_gate`'s list
  beside `pose`, `net.relay`, `device` and `streams.<kind>.ready`. The relay writes it from the
  record's `username`, so the name peers see is the server's.
- `room_join` asks for a name instead of writing one. On a relay (a host with a room-call
  client for the room) it calls `server.set` with the name and `unique`, and writes nothing
  itself. Without one, in a mesh, it writes `profile.name` as before.
  - The relay checks the name: 1–32 bytes of UTF-8, trimmed, with no control characters. `unique`
    makes it unique among the active clients by adding `-2`, `-3`, and so on.
  - A client that asks for none is `guest-<first 4 hex of its id>`.
  - A returning client id keeps its last username. If an active client took that name meanwhile,
    it gets a suffix.
  - A Hello can't carry the name, because a host joins the relay before its document runs
    `room-join`.
- **A client that predates `server.set`** writes `profile.name` itself: a packaged ari or arigl,
  which cypkg's and nicotina's CI and users run until a release ships this.
  - The gate refuses that write, as it refuses any write to a relay-owned key. It also hands the
    value to the relay (`room_write_gate::set_name_requests`), which grants it on the room loop as
    a rename with `unique`, under the same checks and rate limit.
  - Such a client keeps its name.
  - Without bound writes there is no gate, so the relay writes no names at all, and they stay the
    clients' own, as before.
- **Built-in calls.** These are reserved `fn` names that `call_step` answers itself, before the
  Python dispatch, in stock arisrv as in arisrvx. No change to `room_calls.*` and no new client
  native is needed. A Python `@export` under `server.` is refused at load.
  - `(room-call "server.whoami")` returns `{client_id, username, verified, admin, limits}`.
  - `(room-call "server.set" (dict "username" "ana"))` returns the same, after the change.
    - Only keys on a fixed list may be set. The list starts as `username`, plus `unique` (true:
      take `ana-2` instead of a refusal).
    - A name another active client has, in any case, is `invalid`.
    - A client may rename at most 4 times a minute (`rate_limited`).
  - Any other `server.*` name is `not_found`.

### 2.4 The guest password (ID2)

- `arisrv --guest-password-file PATH` or `CVC_ARISRV_GUEST_PASSWORD`, never on the command line.
  Any UTF-8 text of 1–256 bytes, which a person can type.
- **It rides the bearer slot, hashed.** The client sends
  `hex(SHA-256("cvc-guest-password/1\0" | password))` as its bearer. That fits
  `valid_bearer_token`'s character set over both transports, keeps the plaintext off the wire and
  out of proxy logs, and needs no transport change. The relay compares it, in constant time, with
  the same hash of its own password, before the connection is admitted. A client without it is
  sent nothing, and the refusal is counted.
  - The hash is password-equivalent: someone who sees it can replay it. Use `grpcs://` or `wss://`
    when that matters, as for the room token.
  - The relay's origin is not hashed in. A relay can't know which of its names (a host, an IP or a
    proxy) the client dialed, so the hashes would not match.
- **As built, the relay expects the hash where it would expect a room token.** The transports'
  existing check does the comparing, so neither transport changed. A relay takes a room token or a
  guest password, not both: arisrv refuses to start with both.
- **When an `@host.authenticate` hook is set, the hook decides,** as it does for the room token.
  A program that wants both OIDC and a guest password checks the password in its hook. Giving the
  hook a helper for that (`host.guest_password_ok(cred)`) belongs to ID4c.
- **Clients:**
  - ari and the x hosts with `--relay` take it from `CVC_ARIADNE_GUEST_PASSWORD` when no
    `CVC_ARIADNE_ROOM_TOKEN` is set.
  - A relay join's `password: env:NAME` or `password: file:PATH` sets it. As with `token:`, the
    password itself is never written in the document, and a block has one or the other.
  - arigl reads `CVC_ARIADNE_GUEST_PASSWORD`. A browser page takes it from the invite link's
    fragment (`#password=…`, which never reaches a server) when its config's `fragment_env` names
    it: `"password": "CVC_ARIADNE_GUEST_PASSWORD"`.
- **Not yet:** changing the guest password while the relay runs. The transports take their token
  when they start, so rotating it means restarting the relay.

### 2.5 rcon (ID3)

- `arisrv --rcon-password-file PATH` or `CVC_ARISRV_RCON_PASSWORD`. Without one, rcon is off and
  every admin call is `forbidden`.
- `(room-call "server.rcon" "<password>")` checks it in constant time. On success, **the
  connection holding the caller's pid** is elevated until it closes. The elevation is keyed by the
  pid and the connection, not by the client id or the principal. A new connection must send it
  again, as asked, and a takeover of the pid by another link drops it.
  `(room-call "server.rcon-logout")` drops it early.
- Hardening:
  - Failures are rate-limited by public address and by client id. After 3 failures, `server.rcon`
    answers `rate_limited` for 30 s, and the wait doubles after each further one.
  - Each failure goes into the record's log. The password is never written to the tree, the logs
    or a call's progress.
  - A connection without TLS, from an address that is not loopback, is refused (`forbidden`)
    unless `--rcon-plaintext` is given. A Quake server sends rcon in the clear. We don't have to.
- **Admin calls**, built in. Each is `forbidden` unless the caller's connection is elevated. ID
  is a client id, or the pid one of its connections holds.
  - `server.clients`: every record, active first, then by when each was last seen.
  - `server.client` ID: one record, with its limits, its rcon failures and its connection log.
  - `server.kick` ID: closes that client's open connections (`state_transport::
    disconnect_connection`, by the number each link report carries), and answers how many.
  - `server.ban` ID / `server.unban` ID: a banned client's open connections are closed, and so is
    each new one as soon as the relay's next pass sees it. Kept in memory.
  - `server.rename` ID NAME: with no rate limit, but still unique.
  - `server.limits` ID {key value ...}: a client's caps (2.6). A `nil` value puts one back to the
    document's.
    - The keys are S3's and G4's: `programs` and `guests` (true or false; false refuses the
      client that kind), `steps` and `memory_mb` (whole numbers), and `time` (seconds). 0 is the
      document's.
    - They're kept by client id, and mirrored under `limits.*`. ID4a (#1296) and arisrv's
      `main()` make them apply (2.6), from the client's next program or guest.
    - There's no `fuel`: gas is charged as steps. There's no `concurrency`: one program or guest at
      a time per client is by design, and #1290's residents get their own count. ID4c adds
      `python`.
  - `server.regenerate` NODE PARAMS: the relay document's generated_world NODE made again from
    PARAMS (a JSON object's text, or a dict of `generated_world_params_json`'s fields; the rest
    stay the world's), at the document's next sync, and published to every client through
    `world_on` (ARIADNE_WORLDS section 18.8, GB5). Answers `{node, asked, seed}`; `asked` is false
    when it is already that world. A joined terrain lab's Regenerate sends it.
  - `server.rules` TEXT: the room's rules changed while it runs (ARIADNE_WORLDS section 3).
    - TEXT is a `world:` block's content, YAML as a document writes it. The relay amends the rules
      in force with it: a room policy key given replaces that key; a controller named keeps what
      the block leaves out, each param and each key of its own `policy:` given replacing that one
      (`~` gives a policy key back to the room); `archetypes:` replaces the list, `spawns:` the
      spawns. `vehicles:` stay the document's. So an admin can change one controller's speed or
      energy (`controllers: { humanoid@1: { policy: { energy: { reserve_max: 500000 } } } }`)
      without sending the rest.
    - It is checked as the document's rules are, and a block that doesn't hold changes nothing
      (`invalid`, and why).
    - The four sections go out at `rules_activation_tick`, half a second on, and every holon
      switches on that tick. Answers `{at, warnings}`.
    - A change lasts until the relay restarts, when the document's rules are in force again.
  - Rotating the guest password at run time waits on the transports (2.4).
- The rate limit is `rcon_guard`, beside `client_registry` in `client_registry.h`. Its lock
  starts at 30 s and doubles, up to an hour. A right password clears it.
- **In arisrvx**, while a connection is elevated, its `ctx.principal["roles"]` include `"admin"`.
  A program's own `@export(clients=True, roles=["admin"])` is then an admin command too, so an
  operator adds commands without touching the relay.

### 2.6 Each client's guest limits (ID4, the arisrvx session)

- **The seam, as #1296 builds it:**
  - `using ClientLimits = ClientPrograms`: `{on, max_steps, max_time, max_memory}`.
  - `enum class ServerDocument::ClientKind { program, guest }`. Python guests add a third kind.
  - `ServerDocument::set_client_limits(std::function<ClientLimits(const std::string &pid,
    ClientKind kind, const ClientLimits &document)>)`. The callback returns the whole caps: it
    starts from `document` and changes what the client's record sets. `on = false` refuses the
    client that kind (`forbidden`), and 0 is the document's.
  - arisrv's `main()` sets it from `client_registry::limits(pid)`, on the room loop, where
    `run_client_*` asks at each start. A change applies to the client's next start, not to one
    already running. A flag set false turns `on` off; `steps`, `time` and `memory_mb` (as bytes)
    replace the document's caps where they aren't 0. ctest `arisrv_client_limits` has an admin
    refuse a client programs, allow them again, and lower their steps.
  - A client's caps replace the document's for that client, lower or higher, up to
    `ariadne.limits.action_max_*` (D2; `ServerDocument::kClientLimitsAboveDocument` is true). A
    guest's memory stays under `wasm_max_memory`, and the action lane's caps apply on top.
- **Python guests in python.wasm** (D3, D4).
  - CPython can't be sandboxed in the relay's process, because a client's Python could reach `os`,
    `ctypes` and the interpreter itself. A WebAssembly build of CPython on G4's engine gets the same
    memory and gas caps, chroot, gate and ledger as any guest.
  - **It isn't W5's Python.** W5 builds CPython for `wasm32-emscripten`, which needs Emscripten's
    JS glue. G4's wasmtime runs WASI modules, so this needs a new build.
  - **The module is the server's.** It is far over G4's 1 MiB module cap, and a client shouldn't
    choose the interpreter. The document opts in with
    `server: client_python: {module, steps, time, memory_mb}`. A client sends source as data:
    `(room-run-opts (dict "language" "python") "source" arg ...)`.
  - **It needs a new cvcpkg recipe**, CPython for `wasm32-wasip1` built with wasi-sdk, speaking
    the ari ABI:
    - it exports `memory`, `ari_alloc` and `run`;
    - a small `_ari` C module converts CBOR to and from Python objects, so values stay typed;
    - the stdlib is frozen into the module, since guests get no files;
    - the interpreter is snapshotted after `Py_Initialize` (Wizer-style), so each run starts
      warm.

    This is the biggest risk in the plan, so it comes first within ID4.
  - CPython needs about 64 MiB of memory, above G4's 16 MiB default. That is one reason per-client
    limits come first.
  - Compute caps for Python are in gas. CPython's eval loop costs many instructions per bytecode,
    so a DSL-sized step cap is far too small.

### 2.7 Client kinds and capabilities (ID5a)

- **What each connection says about itself.** A `client` beside the device id: its **kind**, its
  **version**, and its **capabilities**.
  - **kind** is one short lowercase word (1-32 bytes of `[a-z0-9._-]`; anything else is
    `unknown`). It is an app's own name when a document declares one (`sublevels`, `cyprty`), else
    the host's (`arigl`, `arigl-web`, `ari`, `ariglx`, `arix`), and `nmdc` for a legacy NMDC client
    that a relay's program serves (2.8).
  - **version** is free text for the log, at most 64 printable bytes: the app's and the host's
    (`sublevels 0.9 / libcvc 4.0.9`, from the document's `meta.version` and the host), or an NMDC
    client's `$MyINFO` tag.
  - **capabilities** are the services the client can use, as dotted names. The set is open: an
    unknown name is kept as given, so an app can add its own (`sublevels.hublist`). Each is 1-64
    bytes of `[a-z0-9._-]`, at most 32 of them, without repeats (`client_registry::clean_client`).
    The ones the relay and its documents know:

    | name | the client can |
    |---|---|
    | `chat` | read and post in the room's chat |
    | `chat.dm` | send and take direct messages |
    | `e2ee.dm.<scheme>` | send and take end-to-end encrypted DMs in that scheme (nicotina's would be `e2ee.dm.txwtf1`: libsodium sealed boxes with txwtf-hosted prekeys). The scheme is in the name, so two apps with incompatible schemes never both claim one |
    | `files.share` | offer a share list others can browse (as NMDC's are) |
    | `files.search` | search others' shares |
    | `files.transfer` | send a file, and take one it is sent |
    | `conference.audio`, `conference.video`, `conference.avatar` | take part in the room's media and 3D |
    | `programs`, `guests` | send client programs (S3) and guests (G4) |
- **Where it comes from.**
  - A native client sends it in its `Hello`: a new `ClientInfo client = 6` (`kind = 1`,
    `version = 2`, `repeated string capabilities = 3`). Older clients send none, and are recorded
    as kind `unknown`.
  - The host fills in its own defaults: arigl in conference mode `arigl` with `chat`,
    `conference.audio`, `conference.video` and `conference.avatar`; `arigl-web` the same; `ari`
    `chat`. A host leaves out what its build can't do (no media in `ari`).
  - A document names its app with a top-level `client:` block, which the host sends in place of
    its defaults, less the names the host knows it can't serve (`conference.*`, `files.*`):

    ```yaml
    client: { kind: sublevels, capabilities: [chat, chat.dm, files.share, files.search, files.transfer, conference.audio] }
    ```

    An app's own names depend on state the host can't see (no libsodium in a wasm build, no E2EE
    store open), so `capabilities:` may also be an expression, evaluated when the host dials:
    `capabilities: (if (has? "e2ee-seal") (list "chat.dm" "e2ee.dm.txwtf1") (list "chat.dm"))`.
    A static list can't over-claim what an expression checks.
  - A connection's are set by the relay's program that serves it (sublevels, for NMDC), through
    the registry (2.8): kind `nmdc`, the `$MyINFO` tag as its version, and what the protocol
    carries, updated as it changes (`chat` and `chat.dm` for a ChatOnly client; `files.share` only
    while its share is above 0).
- **A claim, not a credential.** Like the device id, it is what the client says. The relay and its
  programs may use it to route and to offer services (no video to an NMDC user, a DM button only
  for peers with `chat.dm`, "send a file" only to `files.transfer`), never for authority: roles
  come from the principal and rcon.
- **Where it shows.**
  - Each connection in the log keeps its kind, version and capabilities. The record's `kind` and
    `capabilities` are its newest active connection's.
  - `arisrv.clients.<id>.kind` and `.capabilities` (a comma list), with the rest of the private
    record.
  - `server.whoami`, `server.clients` and `server.client` add `kind` and `capabilities`.
  - The room tree: `participants.<pid>.client.{kind, capabilities}`, relay-owned like
    `profile.name` (room_write_gate refuses a client's write), so a peer's UI can show who has
    video or shares files. The version stays private: it would fingerprint a client (D6).
  - arisrvx: `host.clients` and `ctx.client` carry them (2.9).

### 2.8 A program's connections in the registry (ID5b)

The seam ARIADNE_NET_ENGINE.md §2.6 asks for: a record for a connection that has no `Hello` and no
pid. The relay's program serves it (an NMDC client, on the net engine or, until the engine's TLS
ships, on its own asyncio sockets) and reports it under a key of its own.

- **The entry points** (`client_registry`, transfix/libcvc#1571; on the room loop like the rest):
  - `open_engine(key, transport, public_address, local_address, client, geo, now, wall)` opens a
    connection in the record of the address-fallback client id (2.1, D1). `key` is the program's
    (1-128 bytes of `[A-Za-z0-9._:-]`, such as `nmdc:41` or `asyncio:7`), not reused while open.
    `transport` is its listener's name (`nmdc`, `nmdcs`, `tcp`, `tls`). `geo` is where the address
    is, when the program looked it up before its handshake (sublevels does, before `$Lock`), so
    arisrvx needn't ask `@host.geolocate` again. It returns the client id, or a refusal for a banned
    id, which the program applies at accept.
  - `name_engine(key, nick)` sets the username from the protocol (an NMDC nick, up to 64 bytes as
    NMDC's are; a native name stays at 32), unique among active clients. It refuses a taken nick
    and never adds a suffix, since a renamed NMDC nick breaks the client; the program refuses the
    login.
  - `update_engine(key, client)` changes what the connection says it is, as its protocol does.
  - `close_engine(key, wall)` closes the connection in its record's log.
- **The program drives it**, from its accept hook: arisrvx's `host.clients.open_engine(...)` from
  `on_accept`, after the program's own location policy and bans, then `name_engine` at
  `$ValidateNick` (ID4c). A listener option that registers every accepted connection
  (`register_clients`) can come later, for programs that want nothing of their own there.
- **Admin, one surface.** `links_of` returns a program's connections as `{transport, key}`, and
  `server.kick` and `server.ban` close them through a closer the program sets
  (`host.clients.set_closer(fn)`), called with `(key, reason, kind)` where `kind` is `kick` or
  `ban`, so the program can send its reason line before it closes. A ban also refuses the id at
  its next accept.
- **No pid.** A program's connection is in no room tree, so it has no participant node, and it
  can't hold rcon. `server.clients` lists it with its transport.

### 2.9 ID4c, now the identity session's

ID4c's scope is unchanged (3): the Python route, `host.clients`, `ctx.client`,
`@host.geolocate` and `host.guest_password_ok`, with ID5's kind and capabilities in `host.clients`
and `ctx.client`, and 2.8's `host.clients.open_engine` / `name_engine` / `update_engine` /
`close_engine` / `set_closer`. `@host.geolocate(address)` returns `{country, region, city, asn}`,
any of them `None` (GeoLite2 City has no ASN; sublevels supplies one from GeoLite2). arisrvx asks
it once per new native connection, off the room loop, and keeps the answer in that connection's
log entry (`geo.*`); a program's connection brings its own.

### 2.10 Ids and names across a restart (D9)

Joe, 2026-12-20: "each time i refresh, my guest id changes even though i come back with the same
machine. I wanted client IDs stable. Can the names be stable too?", then "Yes, keep both" to
keeping both across relay restarts, stored on the relay's host.

- **The client's side.** A client with no name set asks the relay for none: arigl leaves
  `conf.self` empty without `CVC_ARIADNE_NAME`, and a web page's config sets that only from
  `?name=` (no `guest-{random}` default). The relay names it as 2.3 says: `guest-<4 hex>` for a new
  client id, the last username for a returning one. The conference library's
  `conference-name-step` then takes that name into `conf.self`, so the Name field shows it, with no
  re-join. A name typed there is asked for with `server.set` as before, and kept by the relay.
- **`--identity-salt-file PATH`.** The salt in PATH's first line, 32 or more hex digits. When PATH
  does not exist, arisrv makes a random one there, owner-only, at start. The same device id then
  gives the same client id after a restart. Two relays given one file link their ids.
- **`--clients-file PATH`.** At start, arisrv restores the records saved in PATH, then rewrites it
  (a file it cannot write stops it there). It saves as they change, at most every 5 s, and at
  exit. A record keeps its id, username, first and last seen, and whether it is banned; its
  connections, limits, elevation and device tag are one run's. The format is a `cvc-clients/1` line,
  then a tab-separated line for each record (id, first seen, last seen, banned 0|1, username). A
  line that is not one is skipped. Restored records are inactive, and evicted before any client the
  run sees, longest gone first. Requires `--identity-salt-file`: under a new salt no saved id would
  match.
- **What is on disk.** Ids derived from device ids, names, and when each client was first and last
  seen, on the relay's host, owner-only. No addresses: the connection log stays in memory.
- **Still not kept.** Clearing a browser's site data, or a private window, makes a new device id,
  so a new client id and a new guest name. A login would be needed to carry a name past that.

## 3. Parts

| Part | What | Session | Files |
|---|---|---|---|
| ID1 | The client id, the registry and its private root, the username, `server.whoami` / `server.set`, `Hello.local_address`, each link report's addresses and connection number | the identity session (ID1-ID3) | `client_registry.{h,cpp}` (new, `conference/`), `state_local_address.cpp` (new), `state_transport.proto` + both transports, `state_link_stats.h`, `room_write_gate.*`, `room_intrinsics.cpp`, arisrv `main.cpp` |
| ID2 | The guest password | the identity session | `state_identity.{h,cpp}` (`valid_guest_password`, `guest_password_bearer`), arisrv `main.cpp`, `relay_session.{h,cpp}` (`password:`, `CVC_ARIADNE_GUEST_PASSWORD`), arigl `main.cpp`, `arigl-web.html`'s config notes |
| ID3 | rcon and the admin calls | the identity session | `client_registry.{h,cpp}` (elevation, ban, limits, `rcon_guard`), `state_transport*` (`disconnect_connection`, a link report's `secure`), arisrv `main.cpp`'s `call_step` |
| ID4a | Per-client limits (#1296) | "arisrvx S1: Python engine" | `server_document.{h,cpp}` |
| ID4b | The python-guest module (cvcpkg recipe) | "arisrvx S1: Python engine" | the cvcpkg recipe, `src/ariadne_wasm/*` |
| ID4c | The Python route and `host.clients` / `ctx.client` / `@host.geolocate` / `host.guest_password_ok` | the identity session (from 2026-11-26; was "arisrvx S1: Python engine") | `server_document.*`, `room_calls.*` if a `language` field is needed, `ariadne_server.py`, `python_engine.cpp`, `server_link.{h,cpp}` |
| ID5a | Client kinds and capabilities (2.7): `Hello.client`, the hosts' defaults and a document's `client:` block, the registry's fields, `server.*`, the participant's `client.*` | the identity session | `state_transport.proto` + both transports, `client_registry.*`, `room_write_gate.*`, `relay_session.*`, arigl `main.cpp`, the loader (`client:`), arisrv `main.cpp` |
| ID5b | A program's connections in the registry (2.8): `open_engine` / `name_engine` / `update_engine` / `close_engine` (transfix/libcvc#1571), the program's closer, kick and ban | the identity session | `client_registry.*`, arisrv `main.cpp`, `ariadne_server.py` (`host.clients`, with ID4c) |

- arisrv `main.cpp` is the identity session's in every part. Whatever ID4 needs wired there, it
  wires: the `set_client_limits` callback, the call event's `client` beside `principal`,
  geolocate requests, and `ServerLink::set_guest_password_bearer`. Python never sees the expected
  bearer: `host.guest_password_ok` compares in C++.
- Both sessions add ctests to `src/arisrv/CMakeLists.txt`, each in a block of its own. Whoever
  lands second merges.
- **Order.** ID1 first, then ID2 and ID3; ID4a can go beside ID1. ID4 stacks on #1283, and
  everything rebases onto master once #1283 lands.

## 4. Decisions (Joe, 2026-11-16)

- **D1. The addresses go in the log, not the client id.** He said the same to both sessions: "if
  no device ID then lean on IP for identity hash. but add it to the log either way". In the hash,
  a laptop on a new Wi-Fi network, or a phone moving between Wi-Fi and cellular, would be a new
  client. It would lose its
  username and, under #1290, get a fresh gas grant to farm. The id is the device id, and the
  addresses are the fallback only for a client that sends none. A browser's random id can be
  farmed either way, by clearing its storage.
- **D2. A client's limits may go above the document's caps,** up to the ceiling
  (`ariadne.limits.action_max_*`). The document's caps are the default, and an admin can raise or
  lower one client's.
  - His first answer to the arisrvx session read the other way: "no, the server should have a
    higher default to accommodate the biggest clients. there should be separate client limits
    possible too".
  - Asked again, he confirmed it to that session: "Yes, up to ceiling", as he had told the identity
    session.
  - #1296 sets `kClientLimitsAboveDocument = true`. Python needs this, since CPython wants about
    64 MiB.
- **D3. Clients' Python runs in python.wasm** on G4's engine (2.6). It does not run as in-process
  CPython.
- **D4. Python in wasm replaces S4** (RestrictedPython in worker processes) as tier 3 of the
  scripting hosts' §6.3.

## 5. Decisions (Joe, 2026-11-26)

- **D5. NMDC users go in the relay's client list,** and the identity work goes on: every identity
  is flagged with its kind of client and the services it can use (2.7, 2.8). The identity session
  takes ID4c too.
- **D6-D8, approved by Joe 2026-11-26 ("Approve D6-D8")** after the reviews below:
  - **D6.** A participant's kind and capabilities are in the room tree for its peers to see; its
    version stays in the private log.
  - **D7.** A document names its app with a top-level `client:` block; without one, the host's own
    kind and defaults go out.
  - **D8.** Kinds and capabilities are claims: used to route and offer services, never to grant
    anything.
  - Reviewed 2026-11-26: sublevels (prettyhatemachine) agrees with D6-D8 and asked for 2.8's
    program keys, the program's closer with a reason, `update_engine`, NMDC's 64-byte nicks and a
    geo at open; the cypkg/nicotina session asked for the scheme in `e2ee.dm.<scheme>`, the
    `files.share` / `files.transfer` split, an expression for an app's capabilities, the app's
    version in the log, and not to show nicotina's set before nicotina joins a relay. All are in
    2.7-2.9.

## 6. Decisions (Joe, 2026-12-20)

- **D9. A relay may keep ids and names across a restart** (2.10). Asked "Keep client ids and names
  across relay restarts, stored on paladin?", Joe answered "Yes, keep both". It changes 0.6's
  "Nothing has to survive a restart yet" for a relay given `--identity-salt-file` and
  `--clients-file`; without them, ids and names are still one run's.
