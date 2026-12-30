# Applications on the relay: pushed and moved apps, a room each, and client code from the relay

Status: scope, 2026-12-30, with the owner's first four decisions folded in (section 5). Nothing
here is built. It extends
[ARISRV_SCENES.md](ARISRV_SCENES.md) (SC3, SC5, SC7, SC8) from one room per relay
to many. It also extends SH17h (ARIADNE_SHELL_SH17.md 4.15 and 5.9, transfix/libcvc#2161) from
ari-to-ari moves to the relay. Paths are relative to the libcvc repository.

The owner, 2026-12-30:
- An admin can push an application to the running relay.
- Each application running on the relay controls its own room (holon, conference).
- The relay keeps a copy of the code and data that run on the client side, and a client that
  joins the room gets them from the relay if it lacks them.
- So a stock ari client pointed at the relay runs the application, and an update needs no
  client redeploy.

## 1. What there is today

**The relay: one room, one document, fixed at start.**
- arisrv runs one `ServerDocument` for one room (`src/arisrv/main.cpp:1170`, `:1193`; `--room`
  defaults to `standup`, `:227`).
- The document comes from `--doc` and is loaded once (`main.cpp:2449`). There is no reload: a
  second `load()` throws when its `publish:` list changed
  (`src/cvc/ariadne/server_document.cpp:240-243`).
- Rooms made at run time are only call rooms, `call-<call>`
  (`inc/cvc/ariadne/conference/call_rooms.h:44-49`).
- There is one holon, a world clock plus its avatars (`inc/cvc/ariadne/holon.h:51-71`), per relay
  (`main.cpp:2048-2049`).
- So a change to a room's logic is a relay redeploy: `deploy-relay.sh` restarts arisrv with the
  new document, as the cyprty relay's deploys do.

**Admin.** rcon elevates a connection with a shared password (`--rcon-password-file`,
`main.cpp:310-323`). It covers clients, kick, ban, rename, limits, regenerate, sim-hz and rules
(`main.cpp:2653-2660`). No admin call loads or pushes code.

**What clients get from the relay.**
- They get room state only: the scene, the rules, `world_source` (the document's URI and SHA-256,
  `room_scene.h:202-213`) and the document's published namespaces.
- They never get code. In ARISRV_SCENES.md's words, the server "can't hand a client an
  application, a component or a UI to run on the client's side" (`ARISRV_SCENES.md:42-45`).

**Where a client's document comes from.**
- Natively, from a path: a URL main document exits 2 (`web_document.cpp:139-144`).
- In the browser, from the page's origin: `?src=`, the config or `main.ari`
  (`arigl-web.js:356-364`).
  `cyprty.html` hard-codes `/conference_roster.ari` (`cyprty.html:4-5`).

**Fetched code, which this scope reuses.**
- An https link is fetched into `DocCache`, `<root>/<principal>/<sha256>/`, capped at 1 GiB
  (`inc/cvc/ariadne/doc_link.h:26-36`).
- A `#sha256=` pin refuses bytes that don't match it.
- An `.aria` archive has a manifest of SHA-256s and may carry an Ed25519 `aria.sig` checked
  against the client's publisher keys (`docs/ARIADNE.md:10536-10553`; `set_publisher_keys`,
  `app_runtime.h:245`).
- Fetched code runs as `remote:<origin>` in the SH12 sandbox.
- There is no version signal for documents, and no persistent cache in the browser (MEMFS).

**Moves (SH17h).**
- Applications move between ari hosts over TCP or `relay:NAME`. arisrv only forwards the move's
  streams; no `accept-moves` exists in `src/arisrv`.
- A move carries the document's URI and its state, not its code: the target opens the same URI
  itself (`ARIADNE_SHELL_SH17.md:1235-1246`).

## 2. What is designed already, and what this adds

| The owner asked for | Designed (unbuilt) | What this scope adds |
|---|---|---|
| An admin pushes an app to the relay | SC8 `server.scene.push`: an index first, then only the files the relay lacks, kept content-addressed | Pushes per room, several apps per relay; a push of a running app with its state (a move); admin keys |
| Each app controls its own room | One room, holon and document per relay; ServerDocument notes "a relay with many rooms can build one each" (`server_document.h:43-44`); RM1 and RM2 in ARIADNE_WORLDS.md | Rooms made by a deploy, each with its own document, holon, clock and rules |
| The relay keeps the client side's code and data | SC5 `server.fetch HASH` and a client cache; SC7 `clients:`, `conf.rooms.<room>.clients`, a `shell.room_apps` slot, the `room:<server>/<room>` principal | A stock client with no document of its own runs the room's app; a persistent browser cache |
| Updates without redeploying clients | SC3 swaps a scene at a tick T; SC7 remounts at T | Live update of running server and client halves with their state |

**SC7 is not blocked any more.** SC7 waits on the shell's SH1, SH3, SH7, SH11, SH12 and SH14
(`ARISRV_SCENES.md:382-389`). Each now has an "As built" note in `docs/roadmap/ARIADNE_SHELL.md`.
That doc's header line, which says only SH0, SH1, SH2, SH4, SH8 and SH11 are built, is stale.

## 3. Design

### 3.1 A room app

A room app is one package with two halves:
- **The server half:** the room's document, what `--doc` is today. That is its `server:` block,
  `init:` and `on_tick:`, the world, the rules, the published namespaces, and `python:` on arisrvx.
- **The client half:** the `clients:` block (SC7) and the files it names: apps, components, UIs
  and assets.

**The package is an `.aria` (recommended).**
- It already has a manifest of SHA-256s, a strict reader, an Ed25519 signature and publisher keys.
- `DocCache` already keys a set by the manifest's hash.
- SC8 named a world pack (OW5k) instead. World packs stay for datasets, as files inside the
  package or fetched by hash.

**Identity.** An app is named by its id, its version and its manifest's SHA-256.

### 3.2 Many rooms per relay (R3)

- arisrv keeps one room host per app: a `ServerDocument`, a holon, a clock, rules, area of
  interest and chat, all under `conf.rooms.<room>`.
- The `--doc` room stays as today, so existing relays and their deploy scripts don't change.
- **One process, many rooms, at first.** That is the TEXMOL roadmap's recommendation
  (`TEXMOL-F2DOCK-ARISRV-ROADMAP.md:1079-1083`).
  - Each room's document runs in its own exec group, so one room's programs can't stall another
    room's tick.
  - A process per room comes later (R7), on SH17e's confined processes.
- An admin names the room at deploy. A client joining a room with no app is refused, as an unknown
  room is today (open: 5.7).

### 3.3 Admins, and what they may push (R4)

**Keys, and rcon too (the owner, 2026-12-30: both).**
- `--admin-keys FILE` lists Ed25519 public keys. A push or a move into the relay is authorized by
  SH17h's handshake: a challenge, a signature by the key, and the payload's checksum sealed to it.
  The relay records which key pushed, and one key can be revoked without touching the others.
- An rcon-elevated connection may push too. rcon is one password for everyone, so its pushes are
  recorded as "rcon", not as a person.
- A relay with admin keys may turn rcon pushes off (`--push-by keys`). The default allows both.
- rcon keeps its existing calls (kick, ban, rules, regenerate).

**The admin calls** (`server.apps.*`):
- `push`: SC8's protocol. The index goes first, the relay answers which hashes it lacks, then
  `put` sends them in chunks, each checked against the index.
- `start ROOM`, `stop`, `list`, `logs`, `rollback` and `remove`.

**The command line.** `ari admin --relay URL --admin-key FILE push app.aria --room R`, and the same
for the other calls.

**What a pushed server half may do.** It runs as `--doc` does: the pusher is trusted with the
server (SC8). With keys, the client's badge can say "pushed by <key's name>".

### 3.4 Three ways an app gets onto the relay

1. **A cold deploy (R4).** Push a package and start it in a room. This is SC8 made per room.
2. **A live move (R6).** A server half running in another arisrv, such as a dev or staging relay,
   moves into this one with its state.
   - SH17h's offer (the state, the family and its manifest) goes with the package, sent by hash.
     The target can't reopen a URI on the sender's disk, so it asks for the hashes it lacks first,
     as a push does.
   - The target restores the family into the new room's `ServerDocument`. The snapshot and restore
     of #2162 are state_exec's own, so they should apply to a server document's processes too.
     That is not checked yet: `ServerDocument` has no restore path today.
   - SH17h's rules hold: the checksum and the seal, and a refused move runs on at the source.
   - **Only a server half moves to a relay.** An application in an ari shell has windows and UI,
     which mean nothing on a headless relay. Its move to a relay is refused, saying so.
   - It needs a `MoveHost` in arisrv, as both source and target.
3. **A live update in place (R5).** A new version of a running room app.
   - SC3's swap at tick T, with the state carried over: snapshot the old server half's family,
     load the new code, and restore into it if the new version takes the old state (a `migrate:`
     entry, or the same state schema). Otherwise it runs `init:` fresh.
   - A load that fails leaves the old version running (SC3).

### 3.5 Client code from the relay (R1, R2)

**The store.**
- The relay keeps content-addressed files on its disk (`--store DIR`), one copy per hash across
  apps and versions.
- `server.fetch HASH [OFFSET LENGTH]` (SC5) answers anyone joined to a room whose app names that
  hash.

**What the room says clients run.** `conf.rooms.<room>.clients` (SC7) holds each entry's manifest
hash, args and view, and the app's version, stamped.

**A stock client.**
- `ari join wss://relay.example/room` natively, or the browser page with `?room=` (or its config).
- With no document of its own, it runs a built-in room host (`cvc://shell/room.ari`). The room host
  joins the room, reconciles `clients` into `shell.room_apps`, and shows the apps.
- With a document of its own, it does the same in the shell's room slot, beside its own apps
  (SC7).

**Fetching.**
- The client looks in `DocCache` by hash first, then asks the relay (`server.fetch`).
- It checks every file against the manifest before using it (SC5).
- In the browser, `DocCache` needs a persistent backing (IndexedDB or OPFS; today it's MEMFS), so a
  page reload doesn't fetch everything again.

**Trust.**
- The principal is `room:<origin>/<room>` (SC7): sandboxed (SH12), with no admin calls, no
  credentials, and its own storage. What it asks for beyond the defaults is shown on first join.
- The bytes come over the relay's TLS connection.
- **Signatures are optional, unless the client requires them** (the owner, 2026-12-30).
  - When an `.aria` is signed, the client checks the signature against its publisher keys (SH13:
    verified, retired, unbound or wrong).
  - A client setting, *Require a valid publisher signature* (the existing *Refuse unsigned*, also
    applied to room apps), refuses any room app that isn't `verified`.
  - Every room app shows a badge saying whether it is signed: "signed by <publisher>", "signed
    with a retired key", "signature does not check" or "unsigned". It is SH14's badge, which link
    mounts already show (`src/cvc/ariadne/ariadne.cpp:14629`), with "from <relay>, room <room>"
    (SC7). The relay's `server.apps.list` shows the same state for each app.

### 3.6 Updates without redeploying clients

**The client decides** (the owner, 2026-12-30). A client setting, *Room app updates*, takes one of:
- **apply** (the default): the update is applied at once, as below;
- **ask**: the client shows "a new version of <app> is available" and swaps only when the user
  agrees. Until then the old version keeps running;
- **next join**: the client keeps the old version for this visit, and gets the new one when it
  joins again.

The setting can be overridden per relay (and per room). Under *ask* and *next join* the relay
keeps serving the old version's files while a joined client still runs it.

**Applying an update.**
- A push of a new version moves the stamp. At tick T, a joined client mounts what is new, unmounts
  what is gone, keeps what is unchanged, and reloads what changed.
- **A reloaded client app keeps its state when the new version takes it.** The client snapshots the
  old app's family and restores it into the new code: the same mechanism as 3.4's live update, in
  one process. Otherwise the app starts fresh.
- The old version runs until the new one opens. A failed open keeps the old one running and says
  why.
- A client that joins later gets only the new version.
- Rollback is a push of an earlier manifest hash. It costs nothing, since the relay still holds
  those files.

### 3.7 Restarts

- The relay keeps each room's app (its manifest hash, room and args) in the store's index, and a
  restart starts them again.
- The last state is kept only when the app asks for it (a periodic snapshot). This generalizes
  ARISRV_SCENES.md's open question about a pushed scene after a restart.

### 3.8 Publishing and validating apps (R8)

The owner, 2026-12-30, asked for a workflow that actually validates apps, not only signs them.

**What exists.**
- `ari pack DIR [-o OUT.aria] [--entry PATH] [--publisher NAME] [--sign KEYFILE]` makes an
  `.aria`.
- `ari pack --new-key KEYFILE` makes a signing key.
- `ari pack --check FILE.aria [--pin SHA256]` checks a package and its signature
  (`src/ari/main.cpp:29`, `:792-810`).
- Publisher keys reach a client only through its host (`set_publisher_keys`). Looking them up on
  TX.WTF is not built (`ARIADNE_SHELL.md:1604-1605`).

**What is missing: validation before signing, and a way for keys to reach clients.**

`ari validate DIR` checks a package before it is signed:
1. Every document parses and passes the closed schema: the server half as a server document, the
   client half as a `room:` document.
2. The client half loads only formats on SH12's list, asks only for tokens the `room:` principal
   may be granted, and has no `python:` block or native extension.
3. Its tests pass: `ari test` on the client half, and the server half under a test relay
   (`ServerHarness`, or the two-process harness `ari_move_test` uses).
4. When the package declares `migrate: from <version>`, a test restores a snapshot of the old
   version into the new one.
5. A size report.

**The report travels with the package.**
- `ari validate` writes `validation.json` into the package. The manifest covers it, and so the
  signature does.
- The badge can then say "validated by ari <version> on <date>" next to "signed by <publisher>".

**Signing comes after validation.** `ari pack --sign` refuses a directory that hasn't passed
`ari validate`, unless given `--no-validate`.

**A CI template** runs four steps:
1. validate;
2. pack;
3. sign, with the publisher key from a CI secret;
4. push to a staging relay with an admin key (`ari admin push`). Production is a second push, by
   hand or by an approved job.

**The relay can check pushes too.** With `--validate-pushes`, it runs the static checks (1, 2 and
5) before storing a package, and refuses one that fails, saying why.

**Publisher keys on the client.** Until TX.WTF's lookup exists, they come from the client's
settings: a file of trusted publishers, and "Always trust this publisher" on the opening sheet
(ARIADNE_SHELL.md 4.13).

## 4. Phases

| Phase | What | Needs | Size |
|---|---|---|---|
| R1 | Content store on the relay, `server.fetch`, the client cache by hash; a persistent browser cache (= SC5, plus the browser) | none | L |
| R2 | Client apps from the room: the `clients:` block, `conf.rooms.<room>.clients`, the room slot, the `room:` principal, and the stock client's room host, native and browser (= SC7, plus the stock client) | R1 | L |
| R3 | Many rooms per relay: a room host per app, each with its own document, holon, clock and rules | none | L |
| R4 | Admin keys and the push (= SC8, per room): push, start, stop, list, rollback, remove; restart from the store | R1, R3 | L |
| R5 | Live update: the server half swapped at tick T with its state (SC3's swap), and client apps reloaded with theirs | R2, R4 | M–L |
| R6 | Live move into the relay: arisrv as a move source and target, the package sent by hash with the move | R4, SH17h (#2161) | M |
| R7 | Later: a process per room, quotas per app, several admins with scopes | R3, R4 | — |
| R8 | Validation: `ari validate` and its report in the package, `ari pack --sign` after validation, a CI template, the relay's checks on push (`--validate-pushes`), publisher keys in the client's settings | none | M |

**Order.**
- R1 and R2 come first. With them, a relay started with `--doc` and a `clients:` block already
  serves its client code to stock clients. An update is then a relay restart, not a client
  redeploy, which is the owner's main ask.
- R3 and R4 then remove the restart: deploys go per room, while the relay runs.
- R5 and R6 come last.
- R1, R3 and R8 don't depend on each other, so they can run in parallel. R8 should land before
  R4, so pushes are validated from the start.

## 5. Decisions

**Decided by the owner, 2026-12-30.**
1. **Who may push or move code:** both. Admin keys, and an rcon-elevated connection (3.3).
2. **Updates to joined clients:** applied at once by default, with state carried when the new
   version takes it. The client has control: its setting can be *ask* or *next join* instead
   (3.6).
3. **Room apps:** one arisrv process, many rooms (3.2).
4. **Signing:** optional, unless a client's setting requires a valid publisher signature. A badge
   shows signed or unsigned, and a workflow validates apps before they are signed (3.5, 3.8).

**Still open.**
5. **The package:** an `.aria` (recommended: signed, and already read by the link loader), or
   SC8's world pack.
6. **After a relay restart:**
   - deployed apps restart without their state (recommended);
   - or with their last snapshot;
   - or only the `--doc` room comes back.
7. **A client joining a room that has no app:** refused (recommended), or sent to the `--doc` room.
8. **The `room:` principal's defaults:** SC7's open list (ARISRV_SCENES.md 3.4), still to settle.
9. **rcon pushes on a relay with keys:** allowed by default, as decided. Should `--push-by keys`
   exist, so such a relay can turn them off?

## 6. Risks and notes

- **A server half runs trusted, as `--doc` does.** A stolen admin key runs code on the relay. That
  is the reason for keys: one can be revoked without changing everyone's password.
- **State carried across versions** is only as safe as the app's `migrate:`. The default is a fresh
  start.
- **The relay's store grows.** It is pruned by hashes no room app or rollback window refers to.
- **Stale docs this survey found:**
  - `ARIADNE_SHELL.md`'s header line, on which phases are built;
  - `ARIADNE_SHELL.md:1606` and `:1779-1781`, which say the browser can't fetch a link (it can since
    e20dc4eaa, on #2161);
  - `TEXMOL-F2DOCK-ARISRV-ROADMAP.md:805-833` and `ARIADNE.md:11055`, which predate `room-call`,
    `--net-allow` for the document, and arisrvx's `python:` block.
