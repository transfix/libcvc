# arirov's shared scene on arisrvx (AR4)

Status: planned (2026-12-20). Nothing here is built. It uses libcvc as released in 4.0.21, with no
libcvc change for its first phases. arirov is transfix/volrover's `share/arirov`
([VOLROVER-TEXMOL-APPS-ROADMAP.md](VOLROVER-TEXMOL-APPS-ROADMAP.md) §5).

## 0. What is asked

Joe, 2026-12-13 and 2026-12-20:

- "connect arirov to arisrvx for a shared scene", on a server at paladin.sublevels.net set up
  "like we have for cyprty", following cy-pca's provisioning docs.
- "clients should be able to pull data directly from the server, as well as push data back in a
  permissioned way. for now everyone can be a guest with unique but stable client ids and we will
  sort out logins later".
- Decisions (2026-12-20): a new guest may upload and edit by default, within caps; the ports and
  paths of §2.6; the store holds at most 10 GB, 2 GB a file, on paladin's disk (grown for it) or
  in S3 on the catx Garage; deploys run from Joe's Windows machine over PuTTY, on his typed OK.

## 1. What exists

- **One room for every client.** Native clients join arisrv's room over gRPC, browsers over
  WebSocket, through a document's `relay:` block or the host's `--relay URL` (ARIADNE.md §9.8.3).
  A client writes only its own `conf.rooms.<room>.participants.<pid>`. The server writes the
  namespaces its document publishes (`server: publish:`), and arisrvx's Python program writes
  them with `host.set` and `host.set_tree` (§9.8).
- **Calls with the caller's identity.** A client calls a function the program exports with
  `room-call` (§9.8.1). The function gets `ctx.principal` and, since ID4c (transfix/libcvc#1583),
  `ctx.client`, the caller's registry record: `client_id`, `username`, `verified` and `device`.
- **A stable device identity.**
  - Every native host keeps a device key, made on first use (`state_device_key.h`:
    `%LOCALAPPDATA%\cvc\device-key`, else `~/.config/cvc/device-key`).
  - A browser page keeps one in `localStorage` when its config sets `device_identity: true`.
  - The relay pins each device id to its key, and `--device-pins PATH` keeps the pins on disk.
  - A record's `device` is the room-scoped device tag, `room_device_tag(room, device id)`: 16 hex
    digits, with no per-run salt. It is set only once the device proved its key, and a device id
    pinned to another key doesn't prove it. So it is unique, stable across reconnects and
    restarts, and can't be borrowed.
  - The registry's `client_id` is salted per run (ARISRV_IDENTITY.md §2.1; `--identity-salt-file`
    is not built), so it can't be the stable id.
- **An HTTP service beside the relay.** arisrvx serves the program's ASGI apps (FastAPI on
  uvicorn) on its script thread (§9.8). Bytes to and from the server go there: relay byte streams
  (RELAY_STREAMS.md) run between two clients, and the program isn't an end of one.
- **Files on the client.** `file-pick` and `http-upload` send a file the user picked without the
  document holding its bytes, resumably in chunks (ARIADNE.md §10.8). `(data-load NAME URI)`
  loads an `https://` URI as a dataset when the host allows its origin (`--net-allow`, §10.3; a
  page's config passes it in `flags`, CVCGL_WASM.md).

## 2. Design

### 2.1 The guest id

- **A guest is its verified device tag:** `g<device tag>`, for example `g3fa91c07d2be4410`. A
  device that didn't prove its key has no guest id: it may join, see the room and load its
  datasets, and is refused every call that changes something (`unverified`).
- **Its name** is the registry's `guest-<hex>` until logins come.
- **Logins later.** A `host.authenticate` hook (OIDC through TX.WTF, as sublevels plans) makes
  the principal an account. An account can then adopt a guest id's datasets and role.

### 2.2 Roles

| Role | May |
|---|---|
| `viewer` | join, load the room's datasets, follow the shared view and others' cameras |
| `contributor` | as viewer, and upload datasets, remove its own, change the shared view, add marks |
| `admin` | as contributor, and remove any dataset, set a guest's role, ban a guest id |

- A new verified guest is a `contributor` (Joe, 2026-12-20). `ARIROV_DEFAULT_ROLE` changes it.
- `ARIROV_ADMINS` lists the admins' guest ids. The roles the admins set are kept in
  `roles.json` in the server's data directory.
- Each exported function checks the caller's role before it runs.
- A ban refuses the guest's calls and disconnects it (`host.disconnect`).

### 2.3 Datasets: pull and push

- **The store** is content-addressed: a dataset's bytes are kept under their SHA-256.
  - `local`: `<data dir>/blobs/<sha256>`.
  - `s3`: a bucket's `blobs/<sha256>`, on the catx Garage (`garage` VM, `10.10.10.42:3900` on
    catx's internal network, as cy-pca/provisioning docs/CVCPKG-COM.md §4 uses it). Garage
    isn't reachable from the internet, so the server streams each download itself, and keeps a
    bounded local cache of the latest ones.
  - The catalog, `datasets.json`, stays in the data directory, and is written to the store too.
- **Caps.** At most 10 GB in the store, 2 GB a file, 4 GB a guest (`ARIROV_STORE_MAX`,
  `ARIROV_FILE_MAX`, `ARIROV_GUEST_MAX`), and 4 uploads in progress at once. An upload that would
  pass a cap is refused before any byte moves.
- **The room's list.** The server publishes each dataset at
  `rov.datasets.<id>.{name, kind, size, sha256, url, owner, owner_name, added}`. `kind` is from
  the file's extension, which must be one arirov opens. The server doesn't parse the file.
- **Pull.** `GET /arirov/data/<sha256>/<name>`:
  - It sends the bytes with `ETag` (the SHA-256), `Cache-Control: immutable` and `Range` support,
    so a browser caches a dataset and a dropped download resumes.
  - It allows CORS from the page origins `ARIROV_ORIGINS` lists (transfix.github.io).
  - A digest is a capability: it is learned only from the room's list.
  - A client loads the URL as a dataset (`data-load`), with the server's origin allowed
    (`--net-allow https://paladin.sublevels.net`).
- **Push.** Three steps:
  1. `(room-call "rov_upload_begin" (dict "name" N "size" S))` checks the caller's role and the
     caps, and returns `{url, ticket, chunk_size}`. A ticket is 32 random bytes, bound to the
     guest, the name and the size, and lasts an hour.
  2. `(http-upload url handle (dict "as" "chunks" "headers" (dict "X-Arirov-Ticket" ticket)))`
     sends the picked file in chunks of `chunk_size` (8 MiB). Each `PATCH` carries
     `Upload-Offset`, and the server answers with its own offset, so a dropped upload resumes.
  3. After the last byte the server checks the size, hashes the file and puts it in the store.
     Then it publishes the dataset and answers the last `PATCH` with `{id, sha256}`.
- **Remove.** `rov_dataset_remove(id)`: the owner or an admin. Its bytes go once no dataset
  names them.

### 2.4 The shared view

- **On the server.** `rov.view.{dataset, tf, slices.{x, y, z}, marks.<id>, rev}`, written only by
  `rov_view_set(path, value)` (a contributor). `tf` is the transfer function's model string, as
  TF's `follow:` shares it (transfix/libcvc#1899). `rev` counts the changes.
- **Following the room.** A client that follows applies `rov.view` to its own state: it loads the
  view's dataset if it hasn't yet, makes it current, and takes the transfer function and the
  slices. A contributor's own changes, while it follows, go back through `rov_view_set`, at most
  ten a second.
- **Cameras** stay out of the server. Each client writes its camera to its own participant
  subtree (`participants.<pid>.rov.camera`), at most ten times a second. "Follow <name>" copies
  that participant's camera.
- **Presence** is the room's participants: each one's guest name, role and the dataset it shows.

### 2.5 The arirov client

- A **Shared session** window (File > Shared session...):
  - the server, Connect and Disconnect;
  - your guest id, name and role;
  - the people in the room, with Follow; an admin also gets a role menu and Ban;
  - the room's datasets, with Load, Upload... (`file-pick`, then §2.3's push, with its progress),
    and Remove;
  - Follow the room.
- **Off by default.** arirov runs alone as now. Connecting is the window's, or the launcher's
  `--relay` and `--net-allow`.
- **Native** dials `grpcs://paladin.sublevels.net:7710`.
- **The page** gets `CVC_ARIADNE_RELAY` `wss://paladin.sublevels.net/arirov-ws`,
  `device_identity: true` and `--net-allow https://paladin.sublevels.net` in its `flags`.
  arirov's page is the single-threaded wasm build, whose relay WebSocket works.

### 2.6 The server on paladin

paladin is an LXD VM on catx-00 (`lxc exec paladin --project catx`): 2 vCPU, 3.8 GiB, Ubuntu
22.04, Apache with certbot for paladin.sublevels.net. cyprty's relay holds 7700-7702 there (an
`arisrv` process; cyprty's `deploy/relay`).

- **Ports.** 7710: gRPC state over TLS with paladin's certificate, public. 7711: media, on
  loopback and unused. 127.0.0.1:7712: WebSocket, behind Apache's
  `ProxyPass /arirov-ws ws://127.0.0.1:7712/ upgrade=websocket`. 127.0.0.1:7713: the program's
  HTTP, behind `ProxyPass /arirov/ http://127.0.0.1:7713/`, with a request body limit above
  `chunk_size`.
- **The install**, as sublevels' thistledown (cy-pca/sublevels docs/SERVER_SETUP.md):
  - a cvcpkg prefix per release, `/opt/arirov-<version>`, with `libcvc`, `arisrvx`,
    `pycvc-cp312`, `fastapi-cp312` and `uvicorn-cp312` pinned to one release, and
    `/opt/arirov` a link to the live one. A release is never installed into the running prefix.
  - a system user `arirov`;
  - the data directory `/var/lib/arirov`: blobs, the catalog, roles, the device pins and the
    cache;
  - `/etc/arirov/arirov.env`, and `/etc/arirov/s3.env` (root:arirov, 0640) with the Garage key;
  - a systemd unit, `arirov.service`, with `Restart=on-failure`, logging to the journal;
  - a certbot deploy hook that copies the certificate to `/etc/arirov/tls` and runs
    `systemctl try-restart arirov`, since the relay reads its certificate at start. Since
    transfix/libcvc#1656 the relay reads it again on SIGHUP and when the files change, so the hook
    can send `systemctl kill --signal=HUP arirov` instead and keep the room up.
- **The disk.** paladin's root disk is grown before the store goes on it (Joe, 2026-12-20). On
  LXD that may need the VM restarted, and cyprty's relay doesn't come back by itself after a
  restart, so it is redeployed after, while its room is empty.
- **Garage.** A bucket `arirov-datasets` and a key allowed on it alone. The key's secret goes from
  the garage VM into paladin's `s3.env` in one command on catx-00, and is never printed. Garage's
  disk was 97% full on 2026-10-17 (17.5 GB free of 45 GB; cvcpkg's tracker), so its free space is
  checked first, and the store stays local until it has room.
- **Its version of record** is volrover's `deploy/arisrvx/`: the install script, the unit, the env
  templates, the Apache conf, the certificate hook and a README. cy-pca/provisioning gets the
  ports and paths in its paladin doc.
- **Rules.** Each install, restart or disk change on paladin waits for Joe's typed word in the
  session doing it, and is backed up first. Nothing touches cyprty's relay, except bringing it
  back after a VM restart.

### 2.7 Tests

- **The program.** Under plain Python with `pycvc.ariadne.testing.ServerHarness` and FastAPI's
  test client, in volrover's CI, for each role and cap:
  - the guest id from a verified device, and an unverified device refused;
  - a ticket's limits;
  - chunked uploads with a resume and a bad offset;
  - the hash check, the catalog and the list in the room, removal;
  - `rov_view_set`, bans;
  - the S3 store against a fake S3.
- **End to end.** In volrover's CI, arisrvx runs the program on loopback. Two `ariglx` clients
  (`snapshot --terminal`), each with a fixed `CVC_DEVICE_KEY`, join it: one sees the other, both
  load a dataset the test uploaded over HTTP, and one follows the other's view.
- **On paladin**, after each deploy: the unit is active, the ports listen, an upload and a
  download through Apache round-trip, and the page joins.

## 3. Phases

| Phase | Where | What |
|---|---|---|
| SS1 | volrover `share/arirov/server/` | The program: guest ids, roles, the store (local and S3), uploads, downloads, the room's list, the view; its tests |
| SS2 | volrover `share/arirov` | The Shared session window, following the room and cameras; the end-to-end test |
| SS3 | volrover `deploy/arisrvx/`, cy-pca/provisioning | The install kit and the paladin doc |
| SS4 | paladin, catx | Grow paladin's disk, the Garage bucket, the install; the page points at it |
| later | libcvc, TX.WTF | Logins, a guest adopted by an account, private datasets (`host.read_scope`), large volumes in pieces |
