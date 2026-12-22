"""pycvc.ariadne: Python services beside the Ariadne relay (ARIADNE_SCRIPTING_HOSTS.md 6.5).

``arisrvx --python main.py`` runs a Python program next to the relay, on a script thread of its own
with one asyncio event loop. An ASGI app (FastAPI on uvicorn) is served on that loop, and so, later,
are the functions clients call. The relay never runs Python and never waits on it::

    from pycvc.ariadne import Host, serve_asgi
    from myservice.api import app          # a FastAPI app

    host = Host()                          # the relay's tree, and the script thread's loop
    serve_asgi(app, host="127.0.0.1", port=8780)
    host.run()                             # until SIGTERM; then the ASGI shutdown, then the relay

``Host`` (one per program; ``current_host()`` returns it):

* ``host.loop`` is the script thread's asyncio loop. Under plain ``python`` it is the running loop,
  or a new one that ``run()`` runs. Keep the task ``host.loop.create_task()`` returns until it is
  done: asyncio holds a task only weakly, so one waiting on a stream of its own (a client of
  ``asyncio.open_connection``) is freed by the next full garbage collection, mid-await.
* ``host.set(key, value)``, ``set_tree``, ``set_series`` and ``set_plot`` write the relay's tree,
  as ``pycvc.ari.Host``'s do. A key is a path from the tree's root (``cyprov.status``; a leading
  ``/`` is allowed too). In arisrvx a write is queued, and the relay applies it on its next room step
  (60 Hz): coalesced per path, at most ``--script-write-budget`` bytes a step, the rest on the
  steps after in order. So ``get`` sees a write a step later. Clients receive the namespaces the
  server document publishes (``server: publish:``).
* ``host.get``, ``get_float``, ``get_int``, ``get_bool``, ``get_series`` and ``get_tree`` read it.
* ``host.run()`` runs the loop until SIGTERM or SIGINT (the host owns signals) or ``host.stop()``.
  Then every ASGI server stops accepting, finishes its requests within ``--shutdown-timeout`` (10 s)
  and runs its app's shutdown, and the loop's other tasks are cancelled. It returns the exit
  status. When the program returns without calling it, the host runs the loop itself.

``export`` makes a function callable: by the server document's programs as ``(name a b ...)``, and,
with ``clients=True``, by clients with ``(room-call "name" ...)`` (ARIADNE_SCRIPTING_HOSTS.md
6.5.5)::

    from pycvc.ariadne import export, CallError

    @export(clients=True, roles=["staff"], timeout=600)
    async def instance_create(ctx, project: str, spec: dict):
        job = await service.create(ctx.principal, project, spec, key=ctx.idempotency_key)
        async for step in job.steps():
            ctx.progress(step.fraction, step.message)   # lands in the caller's tree
        return job.result

* A client's function takes ``ctx`` first: ``principal`` (``{"id": <the caller's pid>, "roles":
  [...]}``; S5's authenticate hook fills in who it is), ``call_id``, ``idempotency_key`` (the
  caller's, or the call id), ``deadline`` (a ``time.time()``) and ``progress(fraction, message)``.
* ``roles=`` is checked before the function runs: a caller with none of them gets ``forbidden``.
* ``raise CallError(code, message, detail=...)`` reaches the caller with those; any other exception
  is ``internal`` to it, its traceback logged here.
* The call is cancelled at ``timeout`` (the export's, or the caller's if shorter; 30 s when neither
  says), and the caller gets ``deadline_exceeded``. A result over ``--call-result-max`` is
  ``too_large``.
* The values are the DSL's own, converted by pycvc (``pycvc.value_from_capsule``): an int arrives as
  an int, a float as a float, and the result goes back the same way. So the functions need a pycvc
  beside arisrvx; without one, calls are answered ``unavailable``.
* An ``async def`` runs on the loop; a plain function runs inline on it, and one that takes longer
  than ``--script-slow-ms`` (50 ms) is logged by name, since it held up every other caller.
  ``is_async=True`` runs a plain function with ``asyncio.to_thread`` instead.
* A server document's ``python:`` block runs on this thread too, as ARIADNE_SCRIPTING_HOSTS.md 4.2
  describes for the client hosts, with this ``export`` predefined in its source.
* Calls are limited per principal: ``--call-concurrency`` in flight (8) and ``--call-rate`` a second
  (no limit by default); past either, a call is answered ``rate_limited``.

``@host.authenticate`` decides who joins (6.5.4): it gets each connection's credential (``bearer``,
``transport``, ``peer``) and returns its principal, a dict with a str ``id`` (and ``roles``,
``name``, whatever the service keeps), or None to refuse it::

    @host.authenticate
    async def auth(cred):
        user = await verify_oidc(cred.bearer)
        return {"id": user.sub, "roles": ["staff"]} if user else None

It replaces the room token. It runs on this loop, within ``--auth-timeout`` (5 s); one that raises or
runs out refuses the connection. The principal keys the connection's bound writes (no other
principal can take its participant over), is its calls' ``ctx.principal``, and keys their limits.
``host.disconnect(principal_id)`` closes that principal's connections. Declare the hook before the
program serves (before ``host.run()``).

``@host.read_scope`` bounds what each principal reads (6.5.6): a plain function of the principal that
returns the path prefixes its connections are sent (``""`` is the whole tree)::

    @host.read_scope
    def scope(principal):
        if "staff" in principal["roles"]:
            return ["cyprov"]
        return ["cyprov.public"] + [f"cyprov.projects.{p}" for p in projects_of(principal["id"])]

The relay sends a connection only the tree under them, its bootstrap and its live changes alike,
plus its own participant subtree, where its calls' replies land. It is asked as each connection
authenticates (one that raises refuses the connection) and on ``host.refresh_scope(principal_id)``,
after which that principal's connections are sent what they can newly read and a delete of what
they no longer can. It needs ``host.authenticate``. Conference media and avatar poses are not tree
state and are not scoped.

``@host.stream_admit`` decides each byte stream one participant opens to another through the relay
(RELAY_STREAMS.md §3; ARIADNE.md 9.8.8), after the relay has checked that both are in its room, and
``@host.stream_closed`` hears each one end::

    @host.stream_admit
    def admit(principal, from_pid, to_pid, tag):     # tag: the opener's plain admission tag
        offer = offers.get(tag)
        if offer is None or (offer.holder, offer.downloader) != (from_pid, to_pid):
            return False                             # refused
        return {"allow": True, "rate": 8 << 20}      # admitted, at most 8 MiB a second

    @host.stream_closed
    def closed(stream_id, from_pid, to_pid, nbytes, code):
        bytes_relayed[from_pid] += nbytes

The open waits for the verdict, within ``--auth-timeout``, while the relay's other work goes on. A
dict admits only with ``"allow": True``; anything that raises or answers otherwise refuses.
``nbytes`` is what the relay passed on to the receiver. Their events are lists of str, so they need
no pycvc.

Bridged users put another chat system's users (an NMDC hub's, say) in the relay's room, where
Ariadne clients see them in the roster and chat with them both ways (ARIADNE_CHAT.md, "Bridged
users"; ARIADNE.md 9.8.7)::

    room = host.room                                      # the relay's --room
    pid = host.room_presence(room, "Zed.Z", {"name": "Zed", "detail": "DC++"}, via="nmdc")
    host.room_chat_post(room, "hi all", sender_id="Zed.Z", via="nmdc")
    host.room_chat_post(room, "psst", sender_id="Zed.Z", via="nmdc", to=participant_pid)
    host.room_absent(room, "Zed.Z", via="nmdc")

    @host.on_room_chat(room)
    async def heard(msg):                                 # a participant's room post
        await hub.say(f"<{msg.name}> {msg.text}")

    @host.on_room_dm(room)
    def dm(msg):                                          # a participant to a bridged user
        hub.private(msg.to, msg.name, msg.text)

* A bridged user is an id on a system (``via``, a lowercase name); its pid is
  ``bridged_pid(user_id, via=)``, ``"_nmdc_Zed_2eZ"``. ``room_presence`` lists it in the roster
  (``(room-roster ROOM "all")``, the Users window) with no camera, microphone or avatar; a repeat
  updates its name and detail; ``room_absent`` takes it out. ``room_bridged`` lists those present.
* ``room_chat_post`` posts as one: to the room (stamped, kept and pushed by the relay like any post,
  marked ``"via"``; the sender need not be present), or ``to`` a participant's pid, a direct message
  from a present user. Same 2000-byte limit as a participant's post, no rate limit.
* ``on_room_chat`` and ``on_room_dm`` hooks (sync or async, on the loop) get a ``RoomChatMessage``
  (``room``, ``seq``, ``pid``, ``name``, ``text``, ``t``; a DM's ``to``, the bridged user's id,
  ``to_pid`` and ``via``) for each participant's message, never the program's own. Without an
  ``on_room_dm`` hook the relay refuses a DM to a bridged user.
* In arisrvx the room is the relay's, the calls are applied on its next room step in order, and what
  the relay would refuse raises ValueError here. The events are JSON: they need no pycvc.

``host.net`` is the host's connection engine (ARIADNE_NET_ENGINE.md 2.7): pycvc's ``net_engine``,
cvc::net's C++ API as it is, for TCP protocols that are not Ariadne's (an NMDC hub). Its listeners'
callbacks run on ``host.loop``; ``pycvc.ariadne.net`` holds the same names as pycvc::

    from pycvc.ariadne.net import framing

    hub = host.net.listen(address="0.0.0.0", port=411, frames=framing.delimited(b"|"),
                          name="nmdc")

    @hub.on_accept                     # may return a reason, which refuses the connection
    def accepted(conn, info):
        host.net.join(conn, "all")
        host.net.send(conn, b"$Lock ...|")

    @hub.on_frames                     # one call a batch: [(conn, [memoryview, ...]), ...]
    def frames(batch): ...

    @hub.on_close
    def closed(conn, reason): ...      # "peer_closed", "slow_reader", ...

    host.net.broadcast("all", line)    # one call, any group size; every call only queues

TLS (N3) is a listener's ``tls``: a certificate and key file. With ``detect_tls`` (ms) one port
takes both TLS and plain clients; ``on_accept`` runs once the layer is decided, so a greeting goes
out on it, and ``info.tls_version``, ``tls_cipher``, ``tls_sni`` and ``tls_peer_sha256`` say what
was negotiated. ``hubs.keyprint`` is the certificate's [ADC-EXT] KEYP, to publish beside an
``nmdcs://`` address; ``reload_tls()`` (or the files' ``watch``) serves new files to new
connections and keeps the open ones::

    from pycvc.ariadne.net import framing, tls_options

    hubs = host.net.listen(address="0.0.0.0", port=411, frames=framing.delimited(b"|"),
                           name="nmdc", detect_tls=500,
                           tls=tls_options(certificate_file="hub.pem", key_file="hub.key",
                                           watch=60000))

    @hubs.on_tls_reload
    def renewed(keyprint): ...        # publish the new KEYP

In arisrvx the engine is the relay's (``--net-threads``, 2 by default) and outlives the program;
under plain ``python`` the Host starts one (``Host(net_threads=2)``) and stops it at shutdown.

``host.clients`` puts the connections the program serves (an NMDC hub's users) in the relay's
client list (ARISRV_IDENTITY.md 2.8), beside its own clients: ``server.clients`` lists them, and an
admin's ``server.kick`` and ``server.ban`` reach them through the program's closer::

    @hub.on_accept
    async def accepted(conn, info):    # runs as a task: the registry answers on a later step
        try:
            cid = await host.clients.open_engine(f"nmdc:{conn}", transport="nmdc",
                                                 address=info.peer_address, kind="nmdc")
        except ClientRefused:          # "forbidden": a banned client
            host.net.close(conn)

    await host.clients.name_engine(f"nmdc:{conn}", nick)      # at $ValidateNick; refused if taken
    await host.clients.update_engine(key, kind="nmdc", version=tag, capabilities=caps)
    await host.clients.close_engine(key)                      # from on_close, as any close

    @host.clients.set_closer
    async def close(key, reason, kind):   # kind: "kick" or "ban"; then close it, as on_close does
        ...

Each call is applied on the relay's next step and raises ``ClientRefused(code, message)`` for
what the registry refuses. Under plain ``python`` there is no registry: ``open_engine`` returns
None and the rest do nothing.

``host.clients`` is also the list, read-only: ``host.clients[client_id]`` is a client's record (its
``username``, ``kind``, ``capabilities``, ``active``, ``admin``, ``banned``, ``connections``, ...),
``host.clients.active()`` the active ones, and a client's function gets its caller's as
``ctx.client`` (``client_id``, ``username``, ``kind``, ``capabilities``, ``admin``). Two hooks
belong with them::

    @host.geolocate                    # once for each new native connection, off the room loop
    def where(address):                # its public address; cached per address
        city = geoip.city(address)     # an operator's own GeoIP database
        return {"country": city.country.iso_code, "city": city.city.name} if city else None

    @host.authenticate
    async def auth(cred):              # OIDC, or the relay's --guest-password
        if host.guest_password_ok(cred):   # compared by the relay: the program never holds it
            return {"id": f"guest-{cred.peer}", "roles": ["guest"]}
        ...

``serve_asgi(app, host=, port=, **config)`` serves an ASGI app with uvicorn on ``host.loop``; several
are allowed. Their startup (an app's lifespan startup, the bind) runs before the relay accepts
clients, and one that fails stops arisrvx, non-zero, before it listens. ``arisrvx --python main.py
--http-listen ADDR:PORT`` serves ``main.app`` for a program that does not call it. A host of ``::``
(``--http-listen [::]:PORT``) is IPv4 and IPv6 on one port, a socket each; any other IPv6 address
is IPv6 only.

Under plain ``python`` (no relay) the same program runs: Host keeps a tree of its own (pycvc's),
a write lands at once, and ``run()`` takes SIGINT and SIGTERM itself.

``pycvc.ariadne.testing.ServerHarness`` tests a service there without arisrvx (6.5.8): its clients
connect through the authenticate hook, call the exports as ``room-call`` would (role gates,
``ctx``, timeouts, ``CallError``, the per-principal limits; values typed as the wire carries
them), and read what the relay would send them::

    harness = ServerHarness(host, publish=["svc"])
    alice = harness.connect(bearer="test-token")
    assert alice.call("whoami")["id"] == "alice"

It models the room's chat too (``ServerHarness(room=...)``): a client is a participant
(``connect(name=...)``), its ``chat_post`` reaches the program's ``on_room_chat`` / ``on_room_dm``
hooks, and ``chat_messages`` and ``roster`` read what the program posted and bridged in.

Threads: a sync handler runs on the loop's thread and holds up every other caller, HTTP and the
relay's events alike, so keep it quick and move blocking work to ``await asyncio.to_thread(...)``.

This file is built into arisrvx (src/ariadne_python/ariadne_server.py) and shipped with pycvc as
_pycvc_ariadne.py; pycvc imports it as pycvc.ariadne.
"""

from __future__ import annotations

import asyncio
import contextlib
import inspect
import itertools
import logging
import math
import os
import signal
import socket
import sys
import threading
import time
import traceback
from typing import Any, Mapping

log = logging.getLogger("pycvc.ariadne")

_current = None  # the program's Host (current_host)
_program = None  # arisrvx's run of this program (_serve_program), else None
_server_class = None  # uvicorn.Server without its signal handlers, made on first use


def _arihost():
    """The server host (arisrvx) this interpreter runs in, once it has lent its relay; else None."""
    try:
        import _arihost
    except ImportError:
        return None
    return _arihost if _arihost.attached() and _arihost.mode() == "server" else None


def current_host():
    """The program's Host. In arisrvx it is made on first use; under plain ``python``, None until
    the program makes one."""
    if _current is None and _arihost() is not None:
        Host()
    return _current


# -- values, as pycvc.ari writes them --------------------------------------------------------------


def _format(value) -> str:
    """The text a scalar is kept as in the state tree (what a document's widgets read)."""
    if isinstance(value, str):
        return value
    if isinstance(value, bool):
        return "1" if value else "0"
    if hasattr(value, "item") and not isinstance(value, (list, tuple, dict)):
        value = value.item()  # a numpy scalar
        if isinstance(value, bool):
            return "1" if value else "0"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, float):
        return repr(value) if math.isfinite(value) else str(value)
    if value is None:
        return ""
    raise TypeError(f"pycvc.ariadne: a {type(value).__name__} is not a state value")


def _node_name(key) -> str:
    k = str(key)
    if not k or "." in k or k != k.strip():
        raise ValueError(f"pycvc.ariadne: the key {k!r} can't name a node (empty, '.', or space at "
                         "an end)")
    return k


def _tree(value, depth=0):
    """``value`` as a tree for the relay: a scalar's text, or (text, [(name, tree), ...]) for a list
    (its text its length, its children 0..n-1) or a dict."""
    if depth > 64:
        raise ValueError("Host.set_tree: nested deeper than 64")
    if hasattr(value, "tolist") and not isinstance(value, (str, bytes)):
        value = value.tolist()
    if isinstance(value, dict):
        return ("", [(_node_name(k), _tree(v, depth + 1)) for k, v in value.items()])
    if isinstance(value, (list, tuple)):
        return (str(len(value)), [(str(i), _tree(v, depth + 1)) for i, v in enumerate(value)])
    return _format(value)


# -- a chart's plot subtree (set_plot) -------------------------------------------------------------

MARKER_KINDS = ("best", "elbow", "plateau", "note")


def _floats(values, what):
    """Numbers as floats; None is a gap (NaN)."""
    if hasattr(values, "tolist"):
        values = values.tolist()
    out = []
    for v in values:
        try:
            out.append(math.nan if v is None else float(v))
        except (TypeError, ValueError):
            raise ValueError(f"set_plot: {what} holds {v!r}, not a number") from None
    return out


def _is_numbers(value):
    """A sequence of numbers (one series' values), not a sequence of series."""
    if hasattr(value, "ndim"):
        return value.ndim == 1
    if isinstance(value, (list, tuple)) and value:
        first = value[0]
        return (first is None or isinstance(first, (int, float))
                or (hasattr(first, "item") and getattr(first, "ndim", 1) == 0))  # numpy scalar
    return False


def _exact(v):
    """An x as text that reads back the same (a step past a million keeps its digits)."""
    if not math.isfinite(v):
        return "nan"
    return str(int(v)) if v.is_integer() and abs(v) < 2**53 else repr(v)


def _decimate(x, y, lo, hi, max_points):
    """Keep at most ``max_points`` points: the two ends, then each bucket's lowest and highest y
    (in their order) and its first gap, so peaks, troughs and gaps survive. A kept point's band
    spans its bucket's."""
    n = len(y)
    if n <= max_points:
        return x, y, lo, hi
    buckets = max(1, (max_points - 2) // 3)
    size = (n - 2 + buckets - 1) // buckets
    keep = [0]
    band = {}
    for a in range(1, n - 1, size):
        b = min(a + size, n - 1)
        fin = [k for k in range(a, b) if math.isfinite(y[k])]
        gap = next((k for k in range(a, b) if not math.isfinite(y[k])), None)
        picks = set() if gap is None else {gap}
        if fin:
            picks.add(min(fin, key=y.__getitem__))
            picks.add(max(fin, key=y.__getitem__))
        for k in sorted(picks):
            keep.append(k)
            if lo is not None:
                los = [lo[j] for j in range(a, b) if math.isfinite(lo[j])]
                his = [hi[j] for j in range(a, b) if math.isfinite(hi[j])]
                band[k] = (min(los) if los else math.nan, max(his) if his else math.nan)
    keep.append(n - 1)
    xs, ys = [x[k] for k in keep], [y[k] for k in keep]
    if lo is None:
        return xs, ys, None, None
    spans = [band.get(k, (lo[k], hi[k])) for k in keep]
    return xs, ys, [a for a, _ in spans], [b for _, b in spans]


def _plot_series(s, x, label, max_points, fmt):
    """One series as its node: values (x from ``x``, else 0, 1, 2, ...), an (x, y) pair, or a dict
    with x, y, lo, hi, label and style."""
    style = ""
    lo = hi = None
    if isinstance(s, dict):
        unknown = set(s) - {"x", "y", "lo", "hi", "label", "style"}
        if unknown:
            raise ValueError(f"set_plot: a series has keys {sorted(unknown)} (x, y, lo, hi, label, "
                             "style)")
        if "y" not in s:
            raise ValueError("set_plot: a series dict needs y")
        y = _floats(s["y"], "y")
        sx = s.get("x", x)
        label = str(s.get("label", label) or "")
        style = str(s.get("style", "") or "")
        if ("lo" in s) != ("hi" in s):
            raise ValueError("set_plot: a band needs both lo and hi")
        if "lo" in s:
            lo, hi = _floats(s["lo"], "lo"), _floats(s["hi"], "hi")
    elif isinstance(s, tuple) and len(s) == 2 and not _is_numbers(s):
        sx, y = s[0], _floats(s[1], "y")
    else:
        sx, y = x, _floats(s, "y")
    xs = [float(i) for i in range(len(y))] if sx is None else _floats(sx, "x")
    if len(xs) != len(y):
        raise ValueError(f"set_plot: series {label or '?'!r} has {len(xs)} x for {len(y)} y")
    if lo is not None and not (len(lo) == len(hi) == len(y)):
        raise ValueError(f"set_plot: series {label or '?'!r} has a band of {len(lo)} lo and "
                         f"{len(hi)} hi for {len(y)} y")
    xs, y, lo, hi = _decimate(xs, y, lo, hi, max(int(max_points), 8))

    def num(vs):
        return ",".join(format(v, fmt) if math.isfinite(v) else "nan" for v in vs)

    node = {"label": label, "x": ",".join(_exact(v) for v in xs), "y": num(y)}
    if lo is not None:
        node["lo"], node["hi"] = num(lo), num(hi)
    if style:
        node["style"] = style
    return node


def _plot_marker(m):
    if isinstance(m, dict):
        x, label, kind = m.get("x"), m.get("label", ""), m.get("kind", "note")
    else:
        m = tuple(m)[:3]
        x, label, kind = m + (None, "", "note")[len(m):]
    if x is None:
        raise ValueError("set_plot: a marker needs an x")
    if kind not in MARKER_KINDS:
        raise ValueError(f"set_plot: marker kind {kind!r} is not one of {', '.join(MARKER_KINDS)}")
    return {"x": _exact(float(x)), "label": str(label or ""), "kind": kind}


def _plot_tree(series, x=None, markers=(), max_points=2000, fmt=".6g"):
    """The subtree a ``chart:`` with ``bind: key`` reads: ``s.<i>.{label,x,y,lo,hi,style}`` and
    ``m.<j>.{x,label,kind}``. ``series`` is one series, a list of them, or a dict of them by
    label. A tuple of two number sequences is one (x, y) series; a list holds several."""
    if (isinstance(series, tuple) and len(series) == 2 and not _is_numbers(series)
            and all(_is_numbers(v) for v in series)):
        series = [series]
    if isinstance(series, dict) and "y" not in series:
        items = [(s, str(name)) for name, s in series.items()]
    elif _is_numbers(series) or isinstance(series, dict):
        items = [(series, "")]
    else:
        items = [(s, "") for s in series]
    if x is not None:
        x = _floats(x, "x")
    return {"s": [_plot_series(s, x, label, max_points, fmt) for s, label in items],
            "m": [_plot_marker(m) for m in markers]}


# -- bridged users: the relay's rules, so a mistake raises here (room_chat.h, room_intrinsics.h) ---

_CHAT_TEXT_MAX = 2000  # bytes of a post, once cleaned (chat_limits::text_max)
_BRIDGE_UID_MAX = 128  # bridge_limits
_BRIDGE_NAME_MAX = 128
_BRIDGE_DETAIL_MAX = 256
_BRIDGE_PRESENT_MAX = 10000


def _clean_chat_text(text, text_max=_CHAT_TEXT_MAX, what="the message") -> str:
    """``text`` cleaned as the relay cleans a post (clean_chat_text): carriage returns and every
    ASCII control character but newline and tab dropped, trailing blanks and leading blank lines
    trimmed. ValueError (the relay's reason) when what is left is empty or longer than
    ``text_max`` bytes."""
    if not isinstance(text, str):
        raise TypeError(f"{what} is a str, not {type(text).__name__}")
    try:
        text.encode("utf-8")
    except UnicodeEncodeError:
        raise ValueError(f"{what} is not UTF-8 text") from None
    out = "".join(c for c in text
                  if ord(c) >= 0x80 or c in "\n\t" or 0x20 <= ord(c) < 0x7F)
    out = out.rstrip(" \n\t").lstrip("\n")
    if not out.strip(" \t\n"):
        raise ValueError(f"{what} is empty")
    if len(out.encode("utf-8")) > text_max:
        raise ValueError(f"{what} is longer than {text_max} bytes")
    return out


def _one_line(text, limit, what) -> str:
    """A name or detail as the relay keeps it: one line, cleaned, at most ``limit`` bytes ("" for
    none)."""
    if text is None:
        return ""
    if not isinstance(text, str):
        raise TypeError(f"{what} is a str, not {type(text).__name__}")
    text = text.replace("\r", " ").replace("\n", " ").replace("\t", " ")
    if not text.strip(" "):
        return ""
    return _clean_chat_text(text, limit, what).lstrip(" ")


def _check_via(via) -> str:
    if not isinstance(via, str) or not (1 <= len(via) <= 16) or not ("a" <= via[0] <= "z") or \
            not all("a" <= c <= "z" or "0" <= c <= "9" for c in via):
        raise ValueError(f"via={via!r} is not a system's name: a lowercase letter, then up to 15 "
                         "lowercase letters and digits")
    return via


def _check_uid(user_id) -> str:
    if not isinstance(user_id, str):
        raise TypeError(f"a bridged user's id is a str, not {type(user_id).__name__}")
    try:
        n = len(user_id.encode("utf-8"))
    except UnicodeEncodeError:
        raise ValueError("a bridged user's id is not UTF-8 text") from None
    if not user_id.strip() or n > _BRIDGE_UID_MAX:
        raise ValueError(f"a bridged user's id is blank or longer than {_BRIDGE_UID_MAX} bytes: "
                         f"{user_id!r}")
    return user_id


def bridged_pid(user_id: str, *, via: str = "bridge") -> str:
    """The pid the room knows bridged user ``user_id`` of system ``via`` by: what its roster entry,
    its messages' ``from`` and a direct message to it name. ``"_<via>_"``, then the id with every
    byte that is not an ASCII letter or digit written ``_xx`` (its hex)."""
    _check_via(via)
    _check_uid(user_id)
    out = [f"_{via}_"]
    for b in user_id.encode("utf-8"):
        c = chr(b)
        out.append(c if c.isascii() and c.isalnum() else f"_{b:02x}")
    return "".join(out)


class RoomChatMessage:
    """A participant's message the relay hands the program (``host.on_room_chat``,
    ``host.on_room_dm``): ``room``; ``seq``, its place in its channel; ``pid``, the sender's;
    ``name``, the sender's name as it posted; ``text``; ``t``, the relay's clock (a
    ``time.time()``); and for a direct message to a bridged user, ``to`` (that user's id),
    ``to_pid`` and ``via`` (its system). ``to`` is None for a room post."""

    __slots__ = ("room", "seq", "pid", "name", "text", "t", "to", "to_pid", "via")

    def __init__(self, room, seq, pid, name, text, t, to=None, to_pid=None, via=None):
        self.room, self.seq, self.pid, self.name, self.text, self.t = room, seq, pid, name, text, t
        self.to, self.to_pid, self.via = to, to_pid, via

    @classmethod
    def _of(cls, e: dict) -> "RoomChatMessage":
        to_pid = e.get("to") or None
        return cls(str(e.get("room", "")), int(e.get("seq", 0)), str(e.get("from", "")),
                   str(e.get("name", "")), str(e.get("text", "")), float(e.get("t", 0.0)),
                   to=(e.get("to_uid") or None) if to_pid else None, to_pid=to_pid,
                   via=(e.get("to_via") or None) if to_pid else None)

    def __repr__(self) -> str:
        to = f" to={self.to!r}" if self.to is not None else ""
        return f"RoomChatMessage({self.room!r} #{self.seq} {self.name!r}{to}: {self.text!r})"


def _exit_code(e: SystemExit) -> int:
    code = e.code
    if code is None:
        return 0
    if isinstance(code, int):
        return code
    print(code, file=sys.stderr)
    return 1


# -- Host ------------------------------------------------------------------------------------------


class _Served:
    """One serve_asgi(): its uvicorn server, the task serving it, and how it ended."""

    def __init__(self, app, server, address):
        self.app = app
        self.server = server
        self.address = address  # (host, port) as asked
        self.task = None
        self.error = None  # why it stopped, if it failed
        self.asked_to_stop = False


class ClientRefused(Exception):
    """What the relay's client registry refused (``host.clients``): its ``code`` (``"invalid"``,
    ``"forbidden"`` for a banned client, ``"unavailable"`` for a connection it doesn't have open)
    and ``message``."""

    def __init__(self, code: str, message: str = ""):
        super().__init__(f"{code}: {message}" if message else code)
        self.code = code
        self.message = message


_STREAM_RATE_MAX = 1 << 40  # bytes a second: a cap past it is a mistake (a wrapped 2**64 is 0)


def _stream_verdict(verdict) -> tuple[bool, int, str]:
    """host.stream_admit's answer as (admit, rate, reason). True admits; False and None refuse;
    a dict admits only with ``"allow": True`` (``rate``, bytes a second, caps it), and refuses
    otherwise, with its ``reason``. Raises TypeError or ValueError for anything else, which also
    refuses."""
    if verdict is True:
        return True, 0, ""
    if verdict is False or verdict is None:
        return False, 0, ""
    if not isinstance(verdict, Mapping):
        raise TypeError(f"host.stream_admit returned {type(verdict).__name__}: True, False, None "
                        "or a dict")
    unknown = [k for k in verdict if k not in ("allow", "rate", "reason")]
    if unknown:
        raise ValueError(f"host.stream_admit's dict: no key {unknown[0]!r} (allow, rate, reason)")
    allow = verdict.get("allow", False)
    rate = verdict.get("rate", 0)
    reason = verdict.get("reason", "")
    if not isinstance(allow, bool):
        raise TypeError("host.stream_admit's allow is a bool")
    if isinstance(rate, bool) or not isinstance(rate, int) or not 0 <= rate <= _STREAM_RATE_MAX:
        raise ValueError(f"host.stream_admit's rate is a count of bytes a second from 0 (no cap) "
                         f"to 2**40, not {rate!r}")
    if not isinstance(reason, str):
        raise TypeError("host.stream_admit's reason is a str")
    return allow, (rate if allow else 0), reason


def _strs(values, what) -> list[str]:
    if isinstance(values, (str, bytes)) or not all(isinstance(v, str) for v in values):
        raise TypeError(f"host.clients: {what} must be a list of str")
    return list(values)


_CLIENTS_ROOT = "arisrv.clients"  # client_registry::kRoot
_GEO_KEYS = ("country", "region", "city", "asn")
_GEO_CACHE_MAX = 4096


def _geo_of(node) -> dict:
    node = node if isinstance(node, dict) else {}
    return {k: (node.get(k) or None) for k in _GEO_KEYS}


def _caps_of(text) -> list[str]:
    return [c for c in (text or "").split(",") if c]


def _client_record(client_id: str, tree):
    """A record of the relay's mirror (client_registry::mirror) as Python data."""
    if not isinstance(tree, dict):
        return None
    rec = {"client_id": client_id, "username": "", "kind": "unknown", "capabilities": [],
           "active": False, "admin": False, "banned": False, "verified": False}
    for k, v in tree.items():
        if k in ("verified", "active", "admin", "banned"):
            rec[k] = v == "1"
        elif k == "capabilities":
            rec[k] = _caps_of(v)
        elif k == "rcon_failures":
            rec[k] = int(v) if isinstance(v, str) and v.isdigit() else 0
        elif k == "limits":
            rec[k] = dict(v) if isinstance(v, dict) else {}
        elif k != "connections":
            rec[k] = v if isinstance(v, str) else ""
    log_ = []
    conns = tree.get("connections")
    for name, c in (conns.items() if isinstance(conns, dict) else ()):
        if not (name[:1] == "n" and name[1:].isdigit() and isinstance(c, dict)):
            continue
        e = {"seq": int(name[1:])}
        for k, v in c.items():
            if k in ("active", "engine"):
                e[k] = v == "1"
            elif k == "capabilities":
                e[k] = _caps_of(v)
            elif k == "geo":
                e[k] = _geo_of(v)
            else:
                e[k] = v if isinstance(v, str) else ""
        e.setdefault("geo", _geo_of(None))
        log_.append(e)
    rec["connections"] = sorted(log_, key=lambda e: e["seq"])
    return rec


class _Clients:
    """``host.clients``: the relay's client list (ARISRV_IDENTITY.md 2.2, 2.8), read-only, and the
    connections the program serves in it. Every call is the loop's: from the program's hooks and
    tasks."""

    def __init__(self, host: "Host"):
        self._host = host
        self._ids = itertools.count(1)
        self._pending: dict[int, asyncio.Future] = {}  # the registry's answers, by op id
        self._closer = None

    async def _ask(self, send, *args) -> list[str]:
        ident = next(self._ids)
        future = self._host.loop.create_future()
        self._pending[ident] = future
        try:
            send(ident, *args)
            return await future
        finally:
            self._pending.pop(ident, None)

    def _answer(self, ident: int, value) -> None:
        future = self._pending.get(ident)
        if future is not None and not future.done():
            future.set_result(list(value or ()))

    @staticmethod
    def _check(answer: list[str]) -> list[str]:
        if not answer or answer[0] != "ok":
            code = answer[1] if len(answer) > 1 else "internal"
            raise ClientRefused(code, answer[2] if len(answer) > 2 else "")
        return answer

    async def open_engine(self, key: str, *, transport: str, address: str, local: str = "",
                          kind: str = "unknown", version: str = "", capabilities=(),
                          geo: Mapping | None = None) -> str | None:
        """Open the program's connection ``key`` (1-128 bytes of ``[A-Za-z0-9._:-]``, such as
        ``"nmdc:41"``, not reused while it is open), accepted on its listener ``transport``
        (``"nmdc"``) from ``address`` (its peer, ``"198.51.100.9:41234"``), in the record of that
        address's client. ``kind``, ``version`` and ``capabilities`` are what it says it is (2.7);
        ``geo`` where the address is, when the program looked it up: ``{"country", "region",
        "city", "asn"}``, any of them missing. Returns the client id. Raises ClientRefused
        ``forbidden`` for a banned client (refuse it at accept) and ``invalid`` for a bad key or
        transport, or one already open."""
        caps = _strs(capabilities, "capabilities")
        where = {k: str((geo or {}).get(k) or "") for k in ("country", "region", "city", "asn")}
        unknown = set(geo or {}) - set(where)
        if unknown:
            raise ValueError(f"host.clients.open_engine: geo takes country, region, city and asn, "
                             f"not {', '.join(sorted(unknown))}")
        link = self._host._link
        if link is None:
            return None
        answer = self._check(await self._ask(
            link.client_open, str(key), str(transport), str(address), str(local), str(kind),
            str(version), caps, where["country"], where["region"], where["city"], where["asn"]))
        return answer[1] if len(answer) > 1 else ""

    async def name_engine(self, key: str, nick: str) -> None:
        """Connection ``key``'s nick from its protocol (an NMDC ``$ValidateNick``), as its client's
        username: up to 64 bytes, unique among the active clients, never suffixed. Raises
        ClientRefused ``invalid`` for a taken or bad nick (refuse the login) and ``unavailable``
        for a key that isn't open."""
        link = self._host._link
        if link is not None:
            self._check(await self._ask(link.client_name, str(key), str(nick)))

    async def update_engine(self, key: str, *, kind: str = "unknown", version: str = "",
                            capabilities=()) -> None:
        """What connection ``key`` says it is now (an NMDC ``$MyINFO``, a share that went to 0).
        Raises ClientRefused ``unavailable`` for a key that isn't open."""
        caps = _strs(capabilities, "capabilities")
        link = self._host._link
        if link is not None:
            self._check(await self._ask(link.client_update, str(key), str(kind), str(version),
                                        caps))

    async def close_engine(self, key: str) -> bool:
        """Connection ``key`` closed: call it from the listener's ``on_close``, whatever closed it.
        False when it wasn't open (closed already)."""
        link = self._host._link
        if link is None:
            return False
        try:
            self._check(await self._ask(link.client_close, str(key)))
        except ClientRefused as e:
            if e.code == "unavailable":
                return False
            raise
        return True

    def set_closer(self, fn):
        """Decorator: ``fn(key, reason, kind)`` (sync or async) closes the program's connection
        ``key`` for an admin's ``server.kick`` (``kind`` ``"kick"``) or ``server.ban``
        (``"ban"``), after sending it ``reason`` (``""`` when the admin gave none) as its protocol
        does; its close then reaches ``close_engine`` as any close does. Without one, kicks and
        bans don't reach the program's connections (a ban still refuses the client at its next
        ``open_engine``). ``None`` removes it."""
        if fn is not None and not callable(fn):
            raise TypeError(f"host.clients.set_closer: {fn!r} is not callable")
        self._closer = fn
        if self._host._link is not None:
            self._host._link.set_client_closer(fn is not None)
        return fn

    # -- the list, read-only (ARISRV_IDENTITY.md 2.2) -----------------------------------------

    def __getitem__(self, client_id: str) -> dict:
        """Client ``client_id``'s record, as the relay keeps it under ``arisrv.clients``:
        ``client_id``, ``username``, ``device``, ``verified``, ``first_seen``, ``last_seen``,
        ``active``, ``admin``, ``banned``, ``rcon_failures``, ``kind``, ``capabilities`` (a list),
        ``limits`` (the ones an admin set, as text) and ``connections`` (its log, oldest first:
        ``seq``, ``pid``, ``transport``, ``public``, ``local``, ``opened``, ``closed``, ``active``,
        ``engine``, ``key``, ``kind``, ``version``, ``capabilities``, ``geo``). KeyError when there
        is no such client (and always under plain python)."""
        rec = self.get(client_id)
        if rec is None:
            raise KeyError(client_id)
        return rec

    def __contains__(self, client_id) -> bool:
        return self.get(client_id) is not None

    def get(self, client_id: str, default=None):
        """``self[client_id]``, or ``default``."""
        if not isinstance(client_id, str) or not client_id.isalnum():
            return default
        rec = _client_record(client_id, self._host._read_tree(f"{_CLIENTS_ROOT}.{client_id}"))
        return default if rec is None else rec

    def active(self) -> list[dict]:
        """The records of the clients with a connection open, by client id."""
        ids = self._host._children(_CLIENTS_ROOT) or []
        recs = (self.get(i) for i in sorted(ids))
        return [r for r in recs if r is not None and r["active"]]

    def _close(self, value) -> None:
        parts = list(value or ())
        if len(parts) != 3 or self._closer is None:
            return
        key, reason, kind = parts
        try:
            result = self._closer(key, reason, kind)
        except Exception:  # noqa: BLE001 - logged, not raised into the loop
            log.exception("host.clients closer: closing %s raised", key)
            return
        if inspect.isawaitable(result):
            task = self._host.loop.create_task(self._closing(key, result))
            self._host._chat_tasks.add(task)
            task.add_done_callback(self._host._chat_tasks.discard)

    @staticmethod
    async def _closing(key, awaitable) -> None:
        try:
            await awaitable
        except Exception:  # noqa: BLE001
            log.exception("host.clients closer: closing %s raised", key)


class Host:
    """The relay's tree and the script thread's loop, for a service's Python. See the module
    docstring."""

    def __init__(self, *, app=None, net_threads: int = 2):
        """Adopt the server host this program runs in (arisrvx), or, under plain ``python``, keep a
        tree of its own (``app``: a pycvc app to use instead of a new one) and, once ``host.net``
        is asked for, a connection engine of its own with ``net_threads`` I/O threads (arisrvx's
        is ``--net-threads``)."""
        global _current
        if _current is not None and not _current._closed:
            raise RuntimeError("Host(): this program already has its Host; use "
                               "pycvc.ariadne.current_host()")
        self._link = _arihost()
        self.mode = "server" if self._link is not None else "standalone"
        self._program = _program if self._link is not None else None
        if self._program is not None:
            self.loop = self._program.loop
            self.shutdown_timeout = self._program.shutdown_timeout
        else:
            try:
                self.loop = asyncio.get_running_loop()
            except RuntimeError:
                self.loop = asyncio.new_event_loop()
                asyncio.set_event_loop(self.loop)
            self.shutdown_timeout = 10.0
        if self._link is None:
            try:
                import pycvc
            except ImportError as exc:
                raise ImportError("pycvc.ariadne.Host under plain python keeps its tree in pycvc: "
                                  "install pycvc-cp312") from exc
            self._pycvc = pycvc
            self.app = app if app is not None else pycvc.make_app()
        self._served: list[_Served] = []
        self._net = None  # host.net, once asked for
        self._net_threads = int(net_threads)
        self._authenticate = None  # host.authenticate's hook
        self._read_scope = None  # host.read_scope's hook
        self._principals: dict[str, dict] = {}  # the latest principal of each id authenticate gave
        self._harness = None  # the ServerHarness testing this program under plain python, if any
        self._entities = None  # host.entities, made at first use
        # Bridged users (room chat): by room, {(via, user_id): {"pid", "name", "detail"}}, as the
        # program said; and the hooks that hear the room's posts, by room.
        self._bridged: dict[str, dict[tuple[str, str], dict]] = {}
        self._chat_hooks: dict[str, list] = {}
        self._dm_hooks: dict[str, list] = {}
        self._chat_tasks: set = set()  # async hooks running
        self.clients = _Clients(self)  # the relay's client list, and the program's connections
        self._geolocate = None  # @host.geolocate's hook
        self._geo_cache: dict[str, dict] = {}  # its answers, by address (the newest 4096)
        self._stream_admit = None  # @host.stream_admit's hook
        self._stream_closed = None  # @host.stream_closed's hook
        self._stop_code = None  # stop()'s, once asked
        self._stop_event = None  # made on the loop by main()
        self._exit_code = 0
        self._ran = False
        self._closed = False
        _current = self

    # -- data in -----------------------------------------------------------------------------------

    @staticmethod
    def _path(key: str) -> str:
        path = key[1:] if isinstance(key, str) and key.startswith("/") else key
        if not isinstance(path, str) or not path.strip("."):
            raise ValueError(f"pycvc.ariadne: {key!r} is not a state path")
        return path

    def set(self, key: str, value) -> None:
        """Write ``value`` at ``key``: a number, bool, str or None as its text; a dict or list as a
        subtree (``set_tree``); a 1-D numpy array as a series (``set_series``)."""
        if isinstance(value, (dict, list, tuple)):
            self.set_tree(key, value)
            return
        if hasattr(value, "ndim") and getattr(value, "ndim", 0) >= 1:
            if value.ndim != 1:
                raise TypeError("Host.set: a numpy array with ndim > 1 is not a value")
            self.set_series(key, value)
            return
        path, text = self._path(key), _format(value)
        if self._link is not None:
            self._link.queue_set(path, text)
        else:
            self._pycvc.state_set(self.app, path, text)

    def __setitem__(self, key: str, value) -> None:
        self.set(key, value)

    def set_many(self, values: Mapping[str, Any], prefix: str = "") -> None:
        """``set()`` each ``key: value`` (under ``prefix.``, if given)."""
        for k, v in values.items():
            self.set(f"{prefix}.{k}" if prefix else k, v)

    def set_tree(self, key: str, value) -> None:
        """Replace the subtree at ``key`` with ``value``, as the DSL's ``(state-set-tree)`` does: a
        dict's keys and a list's indices name child nodes, a list's node holds its length, a scalar
        is a node's text, and the children ``value`` doesn't name are removed."""
        path, tree = self._path(key), _tree(value)
        if self._link is not None:
            self._link.queue_tree(path, tree)
        else:
            self._write_tree(path, tree)

    def _write_tree(self, path, tree):
        p = self._pycvc
        text, kids = (tree, []) if isinstance(tree, str) else tree
        if not p.state_has(self.app, path) or p.state_get(self.app, path) != text:
            p.state_set(self.app, path, text)
        names = {name for name, _ in kids}
        for old in list(p.state_children(self.app, path)):
            if old not in names:
                p.state_remove(self.app, f"{path}.{old}")
        for name, child in kids:
            self._write_tree(f"{path}.{name}", child)

    def set_series(self, key: str, values, *, fmt: str = ".6g", limit: int | None = None) -> None:
        """Write numbers at ``key`` as the comma-separated text a ``plot:`` draws (oldest first).
        ``limit`` keeps the last ``limit`` of them."""
        vals = values.tolist() if hasattr(values, "tolist") else list(values)
        if limit is not None:
            vals = vals[-int(limit):]
        self.set(key, ",".join(format(float(v), fmt) for v in vals))

    # -- data out ----------------------------------------------------------------------------------


    def set_plot(self, key: str, series, *, x=None, markers=(), max_points: int = 2000,
                 fmt: str = ".6g") -> None:
        """Write curves at ``key`` for a ``chart:`` with ``bind: key``: ``key.s.<i>.{label, x, y,
        lo, hi, style}`` for each series and ``key.m.<j>.{x, label, kind}`` for each marker,
        replacing what was there.

        ``series`` is a list of series, or a dict of them by label (one series alone works too).
        A series is its values (x from ``x``, else 0, 1, 2, ...), an ``(x, y)`` pair, or a dict
        with ``y`` and any of ``x``, ``lo`` and ``hi`` (a band), ``label`` and ``style`` (the
        chart's: ``"c1 dashed"``, ``"#ff8000"``...). Each series has its own x. NaN or None is a
        gap. ``markers`` are dicts or ``(x, label, kind)`` tuples, kind ``best``, ``elbow``,
        ``plateau`` or ``note`` (the default). A series longer than ``max_points`` is decimated:
        its ends, and each bucket's lowest and highest y and first gap, so its extremes and gaps
        survive (a kept point's band spans its bucket's). ``fmt`` formats y, lo and hi; x is
        written exactly."""
        self.set_tree(key, _plot_tree(series, x, markers, max_points, fmt))

    def get(self, key: str, default: str | None = None) -> str | None:
        """The text at ``key``, or ``default`` when there is no such node. In arisrvx it is the tree
        as the relay holds it: a write of this program's shows once the relay has applied it."""
        path = self._path(key)
        if self._link is not None:
            v = self._link.get(path)
            return default if v is None else v
        if not self._pycvc.state_has(self.app, path):
            return default
        return self._pycvc.state_get(self.app, path)

    def __getitem__(self, key: str) -> str:
        v = self.get(key)
        if v is None:
            raise KeyError(key)
        return v

    def __contains__(self, key: str) -> bool:
        return self.get(key) is not None

    def get_float(self, key: str, default: float = math.nan) -> float:
        v = self.get(key)
        try:
            return float(v) if v not in (None, "") else default
        except ValueError:
            return default

    def get_int(self, key: str, default: int = 0) -> int:
        v = self.get(key)
        try:
            return int(float(v)) if v not in (None, "") else default
        except ValueError:
            return default

    def get_bool(self, key: str, default: bool = False) -> bool:
        v = (self.get(key) or "").strip().lower()
        if v in ("1", "true", "yes", "on", "y", "t"):
            return True
        if v in ("0", "false", "no", "off", "n", "f"):
            return False
        try:
            return float(v) != 0.0
        except ValueError:
            return default

    def get_series(self, key: str) -> list[float]:
        """The comma-separated numbers at ``key``, as floats."""
        return [float(x) for x in (self.get(key) or "").split(",") if x.strip()]

    def _children(self, path):
        if self._link is not None:
            return self._link.children(path)
        if not self._pycvc.state_has(self.app, path):
            return None
        return list(self._pycvc.state_children(self.app, path))

    def get_tree(self, key: str):
        """The subtree at ``key`` as Python data, the inverse of ``set_tree``: a node whose
        children are 0..n-1 is a list, other parents dicts, and leaves their text (``None`` when
        there is no such node)."""
        return self._read_tree(self._path(key))

    def _read_tree(self, path):
        kids = self._children(path)
        if kids is None:
            return None
        if not kids:
            return self.get("/" + path)
        if all(k.isdigit() for k in kids) and sorted(int(k) for k in kids) == list(range(len(kids))):
            return [self._read_tree(f"{path}.{i}") for i in range(len(kids))]
        return {k: self._read_tree(f"{path}.{k}") for k in kids}

    # -- serving -----------------------------------------------------------------------------------

    @property
    def servers(self) -> list:
        """The uvicorn servers serve_asgi() made, in order."""
        return [s.server for s in self._served]

    def listening(self) -> list[tuple[str, int]]:
        """Where the ASGI servers listen now, as (host, port): a port 0 asked for reads as the one
        bound."""
        out = []
        for s in self._served:
            for srv in getattr(s.server, "servers", None) or []:
                for sock in srv.sockets or []:
                    name = sock.getsockname()
                    out.append((name[0], name[1]))
        return out

    def _add_served(self, served: _Served) -> None:
        self._served.append(served)
        if self.checking:
            return
        coro = self._serve_one(served)
        if self._on_loop_thread() or not self.loop.is_running():
            served.task = self.loop.create_task(coro)
        else:
            def start():
                served.task = self.loop.create_task(coro)

            self.loop.call_soon_threadsafe(start)

    async def _serve_one(self, served: _Served) -> None:
        # uvicorn ends a failed startup (a lifespan startup that raised, a port it could not bind)
        # with sys.exit(3). Out of a task of its own, asyncio re-raises a SystemExit out of the
        # loop and so stops every task on it (risk 16), so it is caught here, inside the task.
        try:
            await served.server.serve(sockets=_any_family_sockets(served.server.config))
        except SystemExit as e:
            served.error = f"its startup failed (uvicorn exit {e.code})"
        except asyncio.CancelledError:
            raise
        except Exception as e:  # noqa: BLE001 - logged, and the host stops on it
            served.error = f"{type(e).__name__}: {e}"
            log.exception("serve_asgi: the server on %s:%s failed", *served.address)
        if not served.server.started and not served.asked_to_stop:
            log.error("serve_asgi on %s:%s: %s", *served.address,
                      served.error or "it stopped before it started")
        elif not served.asked_to_stop:
            # A server that ends on its own after it started stops the host too, so a supervisor
            # sees the service go (Restart=on-failure).
            log.warning("serve_asgi: the server on %s:%s stopped by itself%s", *served.address,
                        f" ({served.error})" if served.error else "")
            self.stop(1 if served.error else 0)

    # -- connections (ARIADNE_NET_ENGINE.md 2.7) ---------------------------------------------------

    @property
    def net(self):
        """The host's connection engine, a ``pycvc.net_engine`` (``pycvc.ariadne.net``): arisrvx's
        own (``--net-threads``), or under plain ``python`` one this Host starts and, at shutdown,
        stops. Its listeners' callbacks run on ``host.loop``. Needs pycvc."""
        if self._net is None:
            try:
                import pycvc
                engine_type = pycvc.net_engine
            except (ImportError, AttributeError) as exc:
                where = "beside arisrvx" if self._link is not None else "under this python"
                raise ImportError(f"host.net needs pycvc {where}, one with its net_engine "
                                  "(pycvc-cp312, libcvc ARIADNE_NET_ENGINE N2)") from exc
            if self._link is not None:
                engine = engine_type.from_capsule(self._link.net())
            else:
                engine = engine_type(pycvc.engine_options(io_threads=self._net_threads))
            engine.attach_loop(self.loop)
            self._net = engine
        return self._net

    # -- the server document's world (ARIADNE_WORLDS.md section 18.11, OW7) -----------------------

    @property
    def entities(self):
        """The server document's world's entities (its ``world: vehicles:``), a
        ``pycvc.WorldEntities``: ``list()``, ``spawn(archetype, ...)``, ``despawn(id)``,
        ``set_goal(id, x, y)``, ``set_intent(id, steer=, accel=, force=(fx, fy))`` and the rest,
        as a drawn host's ``pycvc.ari.Host.entities``. The relay steps that world on its own thread
        (its holon, the room's clock) and sends its entities to every client; each call here holds
        it between two steps, so a vehicle spawned or pushed here is the room's at its next step.

        In arisrvx it is the ``--doc`` document's; under plain ``python``, the one
        ``ServerHarness(document=)`` runs (``harness.step_world`` steps it). Without a server
        document, a RuntimeError; with one that runs no world with vehicles, ``available()`` is
        False. A Python function the document calls and waits for (not one it parks on) must not
        reach it: the document's step holds the world while it waits. Needs pycvc."""
        if self._entities is None:
            try:
                import pycvc
                make = pycvc.world_entities
            except (ImportError, AttributeError) as exc:
                raise ImportError("host.entities needs pycvc with WorldEntities "
                                  "(pycvc-cp312, libcvc OW7h)") from exc
            if self._link is not None:
                try:
                    runtime = self._link.runtime()
                except (ValueError, RuntimeError):
                    runtime = None  # arisrvx lends no runtime without --doc
                if runtime is None:
                    raise RuntimeError("host.entities: arisrvx runs no server document (--doc)")
                app = pycvc.app_from_capsule(self._link.app())
            elif self._harness is not None and self._harness.document is not None:
                runtime = self._harness.document.runtime_capsule()
                app = self.app
            else:
                raise RuntimeError("host.entities: no server document: run it in arisrvx --doc, or "
                                   "under plain python with ServerHarness(document=)")
            self._entities = make(app, runtime)
        return self._entities

    async def _stop_net(self) -> None:
        """At shutdown: an engine of this Host's own stops (its connections' closes reach their
        on_close first); arisrvx's stays the relay's, and only its waker ends."""
        engine, self._net = self._net, None
        if engine is None:
            return
        if self._link is None:
            await asyncio.to_thread(engine.stop)
            waker = _net_waker(engine)
            if waker is not None and waker.thread is not None:
                await asyncio.to_thread(waker.thread.join, 2.0)
        await asyncio.to_thread(engine.detach_loop, 2.0)

    @property
    def checking(self) -> bool:
        """True under ``arisrvx check``: nothing is served, and run() returns at once."""
        return self._program is not None and self._program.check

    # -- who connects (6.5.4) ------------------------------------------------------------------

    def authenticate(self, fn):
        """Decorator: ``fn(cred)`` (sync or async) judges each connection the relay accepts, and
        returns its principal (a dict with a str ``id``) or None to refuse it. One per program,
        declared before it serves."""
        if not callable(fn):
            raise TypeError(f"Host.authenticate: {fn!r} is not callable")
        self._authenticate = fn
        if self._link is not None:
            if self._program is not None and self._program.ready_sent:
                log.warning("host.authenticate after the relay listens: connections it already "
                            "admitted keep their principals, and new ones are judged by it")
            self._link.set_authenticates(True)
        return fn

    def disconnect(self, principal_id) -> None:
        """Close every connection of the principal ``principal_id`` (on the relay's next step). Its
        participants leave the room as any closed connection's do. Under plain python, nothing,
        unless a ServerHarness is testing the program: its clients of that principal close."""
        if self._link is not None:
            self._link.disconnect(str(principal_id))
        elif self._harness is not None:
            self._harness._disconnect(str(principal_id))

    def guest_password_ok(self, cred) -> bool:
        """Whether ``cred`` (a Credential, or its bearer) carries the relay's guest password
        (``--guest-password``): for an authenticate hook that takes it beside OIDC, since with a
        hook the hook decides. The relay compares it, in constant time; the program never holds
        the password. False when the relay has none, and under plain python."""
        bearer = cred.bearer if isinstance(cred, Credential) else cred
        if not isinstance(bearer, str):
            raise TypeError("Host.guest_password_ok: a Credential or its bearer (a str)")
        return bool(self._link is not None and self._link.guest_password_ok(bearer))

    # -- where clients are (ARISRV_IDENTITY.md 2.2) --------------------------------------------

    def geolocate(self, fn):
        """Decorator: ``fn(address)`` (sync or async) says where a native client's public address
        is, as a dict with any of ``country``, ``region``, ``city`` and ``asn`` (str), or None. The
        relay asks it once for each new connection, off its loop, and keeps the answer in that
        connection's log entry (``host.clients[id]["connections"][i]["geo"]``). Answers are cached
        per address (the newest 4096). One that raises, or returns anything else, is logged and
        leaves the entry empty. A program's own connections bring theirs (``open_engine``'s
        ``geo``). One per program."""
        if not callable(fn):
            raise TypeError(f"Host.geolocate: {fn!r} is not callable")
        self._geolocate = fn
        self._geo_cache.clear()
        if self._link is not None:
            self._link.set_geolocates(True)
        return fn

    def _locate(self, value) -> None:
        parts = list(value or ())
        if len(parts) != 3 or self._geolocate is None:
            return
        client_id, seq, address = parts
        if address in self._geo_cache:
            self._located(client_id, seq, address, self._geo_cache[address])
            return
        try:
            where = self._geolocate(address)
        except Exception:  # noqa: BLE001 - logged, not raised into the loop
            log.exception("host.geolocate(%r) raised", address)
            return
        if inspect.isawaitable(where):
            task = self.loop.create_task(self._locating(client_id, seq, address, where))
            self._chat_tasks.add(task)
            task.add_done_callback(self._chat_tasks.discard)
            return
        self._located(client_id, seq, address, where)

    async def _locating(self, client_id, seq, address, awaitable) -> None:
        try:
            where = await awaitable
        except Exception:  # noqa: BLE001
            log.exception("host.geolocate(%r) raised", address)
            return
        self._located(client_id, seq, address, where)

    def _located(self, client_id, seq, address, where) -> None:
        if where is not None and not isinstance(where, Mapping):
            log.error("host.geolocate(%r) returned %s: a dict or None", address,
                      type(where).__name__)
            return
        geo = {k: str((where or {}).get(k) or "") for k in _GEO_KEYS}
        if address not in self._geo_cache:
            while len(self._geo_cache) >= _GEO_CACHE_MAX:
                self._geo_cache.pop(next(iter(self._geo_cache)))
            self._geo_cache[address] = geo
        if any(geo.values()) and self._link is not None:
            self._link.client_geo(client_id, int(seq), geo["country"], geo["region"], geo["city"],
                                  geo["asn"])

    # -- relay byte streams (RELAY_STREAMS.md §3) --------------------------------------------------

    def stream_admit(self, fn):
        """Decorator: ``fn(principal, from_pid, to_pid, tag)`` (sync or async) decides each byte
        stream a participant opens to another through the relay, once the relay has checked that
        both are in its room. ``principal`` is the opener's, as a call's ``ctx.principal`` is;
        ``tag`` is the plain admission tag the opener gave (``room-stream-open``'s ``tag``), ""
        without one. It returns True to admit the stream, ``{"allow": True, "rate": n}`` to admit
        it at most ``n`` bytes a second (up to 2**40; 0 is no cap), and False, None or
        ``{"allow": False, "reason": why}`` to refuse it (``refused``). A dict admits only with
        ``"allow": True``. One that raises, answers anything else, or answers nothing in
        ``--auth-timeout`` seconds refuses it. The open waits meanwhile; the relay's other work
        does not. One per program, declared before it serves."""
        if not callable(fn):
            raise TypeError(f"Host.stream_admit: {fn!r} is not callable")
        self._stream_admit = fn
        self._stream_hooks()
        return fn

    def stream_closed(self, fn):
        """Decorator: ``fn(stream_id, from_pid, to_pid, nbytes, code)`` (sync or async) hears each
        stream the relay carried as it closes: its handle (``rs:`` and its id in hex, as both ends
        name it), its ends, the bytes the relay passed on to the receiver (as they crossed the
        relay: encrypted, with their overhead; what was still queued for the receiver when the
        stream ended any way but the opener's own close was dropped and is not counted) and how it
        ended (``done``, ``refused``, ``flow``, ``gone``, ``limit`` or ``error``). One that raises
        is logged. One per program, declared before it serves."""
        if not callable(fn):
            raise TypeError(f"Host.stream_closed: {fn!r} is not callable")
        self._stream_closed = fn
        self._stream_hooks()
        return fn

    def _stream_hooks(self) -> None:
        if self._link is not None:
            self._link.set_stream_hooks(self._stream_admit is not None,
                                        self._stream_closed is not None)

    def _principal_of(self, principal_id: str, pid: str) -> dict:
        """The principal a connection was admitted as, as a call's ctx.principal has it: the one
        authenticate gave, or, without that hook, ``{"id": pid, "roles": []}``."""
        principal = self._principals.get(principal_id) if principal_id else None
        if principal is None:
            return {"id": principal_id or pid, "roles": []}
        return dict(principal)

    def _stream_ended(self, value) -> None:
        parts = list(value or ())
        if len(parts) != 5 or self._stream_closed is None:
            return
        handle, from_pid, to_pid, nbytes, code = parts
        try:
            done = self._stream_closed(handle, from_pid, to_pid, int(nbytes), code)
        except Exception:  # noqa: BLE001 - logged, not raised into the loop
            log.exception("host.stream_closed(%r) raised", handle)
            return
        if inspect.isawaitable(done):
            task = self.loop.create_task(self._stream_ending(handle, done))
            self._chat_tasks.add(task)
            task.add_done_callback(self._chat_tasks.discard)

    async def _stream_ending(self, handle, awaitable) -> None:
        try:
            await awaitable
        except Exception:  # noqa: BLE001
            log.exception("host.stream_closed(%r) raised", handle)

    # -- what each principal reads (6.5.6) ---------------------------------------------------------

    def read_scope(self, fn):
        """Decorator: ``fn(principal)`` (sync, and quick) returns the path prefixes that
        principal's connections are sent, a list of str (``""`` is the whole tree). It is asked as
        each connection authenticates and on ``refresh_scope``. A connection always reads its own
        participant subtree, where its calls' replies land. Needs ``host.authenticate``; one per
        program, declared before it serves."""
        if not callable(fn):
            raise TypeError(f"Host.read_scope: {fn!r} is not callable")
        self._read_scope = fn
        if self._link is not None:
            if self._program is not None and self._program.ready_sent:
                log.warning("host.read_scope after the relay listens: connections it already "
                            "admitted read everything until they reconnect")
            self._link.set_read_scopes(True)
        return fn

    def scope_of(self, principal) -> list[str]:
        """``read_scope``'s answer for ``principal`` (a dict with a str ``id``), checked: a list of
        str. Raises what the hook raises, and TypeError for anything else it returns."""
        if self._read_scope is None:
            raise RuntimeError("Host.scope_of: no host.read_scope hook")
        prefixes = self._read_scope(principal)
        if inspect.isawaitable(prefixes):
            if inspect.iscoroutine(prefixes):
                prefixes.close()
            raise TypeError("host.read_scope's hook must be a plain function: it runs as a "
                            "connection is admitted")
        if not isinstance(prefixes, (list, tuple)) or \
                not all(isinstance(p, str) for p in prefixes):
            raise TypeError(f"host.read_scope returned {type(prefixes).__name__}: a list of str "
                            "path prefixes")
        return [str(p) for p in prefixes]

    def refresh_scope(self, principal_id) -> None:
        """Ask ``read_scope`` again for the principal ``principal_id``, whose connections then get,
        on the relay's next step, what they can newly read and a retraction of what they no longer
        can. Raises what the hook raises (the scope is left as it was). A principal that has not
        connected, or a program without the hook, or plain python without a ServerHarness:
        nothing."""
        principal = self._principals.get(str(principal_id))
        if self._read_scope is None or principal is None:
            return
        prefixes = self.scope_of(principal)
        if self._link is not None:
            self._link.set_scope(str(principal_id), prefixes)
        elif self._harness is not None:
            self._harness._link.set_scope(str(principal_id), prefixes)

    # -- bridged users: another chat system's users in the room (ARIADNE_CHAT.md) -----------------

    @property
    def room(self) -> str | None:
        """The relay's room, the one the room_* methods below name. Under plain python, the room a
        ServerHarness models (``ServerHarness(room=...)``), else None (any room is taken)."""
        if self._link is not None:
            return self._link.room()
        return self._harness.room if self._harness is not None else None

    def _room_of(self, room) -> str:
        here = self.room
        if room is None:
            if here is None:
                raise ValueError("pycvc.ariadne: name the room (no relay or ServerHarness says "
                                 "which)")
            return here
        if not isinstance(room, str) or not room:
            raise ValueError(f"pycvc.ariadne: {room!r} is not a room")
        if here is not None and room != here:
            raise ValueError(f"pycvc.ariadne: this relay's room is {here!r}, not {room!r} "
                             "(arisrvx --room)")
        return room

    def room_presence(self, room, user_id: str, info: Mapping | None = None, *,
                      via: str = "bridge") -> str:
        """Bridged user ``user_id`` of system ``via`` (``"nmdc"``) is in ``room``: listed in its
        roster (``(room-roster ROOM "all")``, the Users window) as ``info["name"]`` (else the id),
        with ``info["detail"]`` (a line about them, optional), and marked bridged: no camera,
        microphone or avatar. A repeat updates the name and detail. Returns the user's pid
        (``bridged_pid``). In arisrvx the relay applies it on its next room step."""
        room = self._room_of(room)
        _check_via(via)
        _check_uid(user_id)
        info = dict(info or {})
        unknown = set(info) - {"name", "detail"}
        if unknown:
            raise ValueError(f"Host.room_presence: info takes name and detail, not "
                             f"{', '.join(sorted(unknown))}")
        name = _one_line(info.get("name"), _BRIDGE_NAME_MAX, "the name")
        detail = _one_line(info.get("detail"), _BRIDGE_DETAIL_MAX, "the detail")
        users = self._bridged.setdefault(room, {})
        if (via, user_id) not in users and len(users) >= _BRIDGE_PRESENT_MAX:
            raise ValueError(f"Host.room_presence: the room has {_BRIDGE_PRESENT_MAX} bridged "
                             "users already")
        pid = bridged_pid(user_id, via=via)
        users[(via, user_id)] = {"pid": pid, "user_id": user_id, "via": via,
                                 "name": name or user_id, "detail": detail}
        if self._link is not None:
            self._link.bridge_presence(via, user_id, name, detail)
        return pid

    def room_absent(self, room, user_id: str, *, via: str = "bridge") -> None:
        """Bridged user ``user_id`` of ``via`` left ``room``: gone from its roster (the relay keeps
        the node, marked absent, as it does a participant's). Nothing when it was not present."""
        room = self._room_of(room)
        _check_via(via)
        _check_uid(user_id)
        if self._bridged.get(room, {}).pop((via, user_id), None) is None:
            return
        if self._link is not None:
            self._link.bridge_absent(via, user_id)
        elif self._harness is not None:
            self._harness._room.bridged_left(bridged_pid(user_id, via=via))

    def room_bridged(self, room=None) -> list[dict]:
        """The bridged users the program has said are in ``room``, each ``{"pid", "user_id",
        "via", "name", "detail"}``, in pid order."""
        room = self._room_of(room)
        return sorted((dict(u) for u in self._bridged.get(room, {}).values()),
                      key=lambda u: u["pid"])

    def room_chat_post(self, room, text: str, *, sender_id: str, name: str | None = None,
                       via: str = "bridge", to: str | None = None) -> None:
        """Post ``text`` to ``room``'s chat as bridged user ``sender_id`` of ``via``: stamped and
        kept by the relay and pushed to every participant like any post, marked ``"via"`` in its
        JSON, under the same size limit (2000 bytes, once cleaned). ``name`` is what it shows (by
        default the name ``room_presence`` gave, else the id); a sender need not be present to post
        to the room (a hub's own messages). With ``to`` (a participant's pid) it is a direct
        message, from a present bridged user only. Raises ValueError for what the relay would
        refuse; the program does not hear its own posts. In arisrvx the relay applies it on its
        next room step, after any room_presence before it."""
        room = self._room_of(room)
        _check_via(via)
        _check_uid(sender_id)
        text = _clean_chat_text(text)
        shown = _one_line(name, _BRIDGE_NAME_MAX, "the name")
        if to is not None:
            if not isinstance(to, str) or not to:
                raise ValueError(f"Host.room_chat_post: to={to!r} is not a participant's pid")
            if (via, sender_id) not in self._bridged.get(room, {}):
                raise ValueError(f"Host.room_chat_post: {sender_id!r} sends a direct message "
                                 "only while present (room_presence)")
            if self._link is not None and \
                    self._link.get(f"conf.rooms.{room}.participants.{to}.presence.joined") != "1":
                raise ValueError(f"Host.room_chat_post: participant {to!r} is not in the room")
        if self._link is not None:
            self._link.bridge_post(via, sender_id, shown, text, to or "")
        elif self._harness is not None:
            self._harness._room.post_bridged(self, room, via, sender_id, shown, text, to)

    def on_room_chat(self, room=None):
        """Decorator: ``fn(msg)`` (sync or async; a ``RoomChatMessage``) hears every message a
        participant posts to ``room`` (the relay's, by default), on the loop, in order. Not the
        program's own posts. Several are allowed."""
        return self._hook(self._chat_hooks, room, "on_room_chat")

    def on_room_dm(self, room=None):
        """Decorator: ``fn(msg)`` hears every direct message a participant sends a bridged user in
        ``room``: ``msg.to`` is that user's id, ``msg.via`` its system. While a program has none,
        the relay refuses a direct message to a bridged user (no one would read it)."""
        return self._hook(self._dm_hooks, room, "on_room_dm")

    def _hook(self, hooks, room, what):
        room = self._room_of(room)

        def mark(fn):
            if not callable(fn):
                raise TypeError(f"Host.{what}: {fn!r} is not callable")
            hooks.setdefault(room, []).append(fn)
            if self._link is not None:
                self._link.listen_chat(bool(self._chat_hooks), bool(self._dm_hooks))
            return fn

        return mark

    def _hear(self, event: dict) -> None:
        """A participant's message, from the relay (or a ServerHarness): to the room's hooks."""
        msg = RoomChatMessage._of(event)
        hooks = (self._dm_hooks if msg.to_pid else self._chat_hooks).get(msg.room, ())
        for fn in list(hooks):
            try:
                r = fn(msg)
            except Exception:  # noqa: BLE001 - the program's error, logged; the others still hear
                log.exception("%s: %s raised on %r", "on_room_dm" if msg.to_pid else "on_room_chat",
                              getattr(fn, "__name__", fn), msg)
                continue
            if inspect.isawaitable(r):
                task = asyncio.ensure_future(r, loop=self.loop)
                self._chat_tasks.add(task)
                task.add_done_callback(self._chat_done)

    def _chat_done(self, task) -> None:
        self._chat_tasks.discard(task)
        if not task.cancelled() and task.exception() is not None:
            log.error("a room chat hook raised", exc_info=task.exception())

    def _on_loop_thread(self) -> bool:
        try:
            return asyncio.get_running_loop() is self.loop
        except RuntimeError:
            return False

    def stop(self, code: int = 0) -> None:
        """Stop the host: its loop shuts down as for SIGTERM, and run() returns ``code``. From any
        thread."""
        if self._stop_code is None:
            self._stop_code = int(code)
        if self._stop_event is not None:
            if self._on_loop_thread():
                self._stop_event.set()
            else:
                try:
                    self.loop.call_soon_threadsafe(self._stop_event.set)
                except RuntimeError:  # the loop is closed
                    pass

    def run(self) -> int:
        """Run the loop until the host is stopped (SIGTERM, SIGINT, ``stop()``), then shut down;
        returns the exit status. Under ``arisrvx check`` it returns 0 at once."""
        if self._ran:
            raise RuntimeError("Host.run: the host has already run")
        self._ran = True
        if self.checking:
            return 0
        if self.loop.is_running():
            raise RuntimeError("Host.run: the loop is already running; `await host.main()` instead")
        restore = self._take_signals() if self._link is None else {}
        try:
            self._exit_code = self.loop.run_until_complete(self.main())
        finally:
            for sig, handler in restore.items():
                signal.signal(sig, handler)
        return self._exit_code

    def _take_signals(self) -> dict:
        """Plain python on its main thread: SIGINT and SIGTERM stop the host, as arisrvx's do."""
        if threading.current_thread() is not threading.main_thread():
            return {}
        old = {}
        for sig in (signal.SIGINT, signal.SIGTERM):
            old[sig] = signal.signal(sig, lambda *_: self.loop.call_soon_threadsafe(self.stop, 0))
        return old

    async def main(self) -> int:
        """What run() runs, for a program that runs the loop itself: serve until stopped, then
        shut down. Returns the exit status."""
        self._ran = True
        self._stop_event = asyncio.Event()
        if self._stop_code is not None:
            self._stop_event.set()
        if self._program is not None and self._program.shutdown_asked:
            self.stop(0)
        self._serve_flag_app()
        await self._started()
        await self._stop_event.wait()
        await self._shutdown()
        self._closed = True
        return self._stop_code or 0

    def _serve_flag_app(self) -> None:
        """--http-listen: serve the program's ``app`` there."""
        prog = self._program
        if prog is None or not prog.http_listen or prog.http_served:
            return
        prog.http_served = True
        main = sys.modules.get("__main__")
        app = getattr(main, "app", None) if prog.namespace is None else prog.namespace.get("app")
        if app is None:
            raise RuntimeError(f"--http-listen {prog.http_listen}: {prog.path} defines no `app` "
                               "to serve")
        h, p = _split_address(prog.http_listen)
        serve_asgi(app, host=h, port=p)

    async def _started(self) -> None:
        """Wait for every server to start (or fail, or the host to stop); then tell the relay it
        may listen, or that the program failed."""
        while not self._stop_event.is_set():
            waiting = [s for s in self._served
                       if s.task is not None and not s.server.started and not s.task.done()]
            if not waiting:
                break
            await asyncio.sleep(0.01)
        failed = [s for s in self._served if s.task is not None and s.task.done()
                  and not s.server.started]
        why = ""
        if failed:
            why = "; ".join(f"serve_asgi on {s.address[0]}:{s.address[1]}: "
                            f"{s.error or 'it stopped before it started'}" for s in failed)
            self.stop(1)
        elif self._stop_event.is_set():
            why = "it was stopped before it served"
        if not why and self._read_scope is not None and self._authenticate is None:
            # Without principals there is no one to scope: every client would read everything.
            why = "host.read_scope needs host.authenticate (a scope is a principal's)"
            self.stop(1)
        if self._link is not None:
            self._link.ready(not why, why)
            self._program.ready_sent = True
        if not why:
            for addr in self.listening():
                log.info("serving ASGI on %s:%d", *addr)

    async def _shutdown(self) -> None:
        """Every server stops accepting and finishes (within shutdown_timeout), its app's shutdown
        included; then the loop's other tasks are cancelled."""
        tasks = []
        for s in self._served:
            s.asked_to_stop = True
            s.server.should_exit = True
            if s.task is not None and not s.task.done():
                tasks.append(s.task)
        if tasks:
            # uvicorn bounds the drain by the timeout, then runs the app's shutdown: 2 s more for
            # that, inside the 5 s arisrvx allows past the timeout before it gives up on the program.
            done, pending = await asyncio.wait(tasks, timeout=self.shutdown_timeout + 2.0)
            if pending:
                log.warning("shutdown: %d ASGI server(s) still running after %.1f s; forcing them",
                            len(pending), self.shutdown_timeout + 2.0)
                for s in self._served:
                    s.server.force_exit = True
                done, pending = await asyncio.wait(pending, timeout=1.0)
                for t in pending:
                    t.cancel()
        await self._stop_net()
        me = asyncio.current_task()
        rest = [t for t in asyncio.all_tasks(self.loop) if t is not me and not t.done()]
        for t in rest:
            t.cancel()
        if rest:
            await asyncio.wait(rest, timeout=1.0)


def _split_address(address: str) -> tuple[str, int]:
    host, sep, port = address.rpartition(":")
    if not sep or not port.isdigit():
        raise ValueError(f"{address!r} is not ADDR:PORT")
    return host.strip("[]") or "0.0.0.0", int(port)


def _any_family_sockets(config) -> list[socket.socket] | None:
    """For a server on ``::`` (``[::]:PORT``), a listening socket for each family on one port:
    uvicorn binds through asyncio, which makes a socket on ``::`` IPv6 only, so ``::`` alone would
    take no IPv4 client. Port 0 is one free port for both. On a kernel without IPv6, the IPv4
    socket alone. None (uvicorn binds as usual) for any other host, a ``uds`` or an ``fd``. Raises
    OSError when the port can't be bound."""
    if config.host != "::" or config.uds or config.fd is not None:
        return None
    reuse = sys.platform != "win32"  # as asyncio's create_server: SO_REUSEADDR off Windows
    try:
        socket.socket(socket.AF_INET6, socket.SOCK_STREAM).close()
    except OSError:  # a kernel without IPv6: "::" is IPv4 alone
        log.warning("serve_asgi on [::]:%s: no IPv6 here, listening on IPv4 only", config.port)
        v4 = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            if reuse:
                v4.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            v4.bind(("0.0.0.0", config.port))
        except OSError:
            v4.close()
            raise
        return [v4]
    for _ in range(20):
        v6 = socket.socket(socket.AF_INET6, socket.SOCK_STREAM)
        try:
            v6.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 1)
            if reuse:
                v6.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            v6.bind(("::", config.port))
        except OSError:
            v6.close()
            if config.port:
                raise
            continue
        port = v6.getsockname()[1]
        v4 = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            if reuse:
                v4.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            v4.bind(("0.0.0.0", port))
        except OSError:
            v4.close()
            v6.close()
            if config.port:
                raise
            continue  # port 0: that port is taken on IPv4; another
        return [v6, v4]
    raise OSError(f"no port free on both IPv4 and IPv6 for [::]:{config.port}")


def serve_asgi(app, *, host: str = "127.0.0.1", port: int = 8000, **config):
    """Serve the ASGI ``app`` with uvicorn on the program's Host's loop (made when there is none),
    at ``host``:``port``; ``config`` is the rest of ``uvicorn.Config``'s arguments. Returns the
    ``uvicorn.Server``. uvicorn's logging goes to the host's (``log_config=None``), and its graceful
    shutdown is bounded by the host's shutdown timeout unless ``timeout_graceful_shutdown`` says
    otherwise. The server's signal handlers are left out: the host owns signals."""
    h = current_host() or Host()
    config.setdefault("log_config", None)
    config.setdefault("timeout_graceful_shutdown", h.shutdown_timeout)
    import uvicorn

    server = _uvicorn_server()(uvicorn.Config(app, host=host, port=int(port), **config))
    h._add_served(_Served(app, server, (host, int(port))))
    return server


def _uvicorn_server():
    global _server_class
    if _server_class is None:
        import uvicorn

        class Server(uvicorn.Server):
            """uvicorn's Server with no signal handlers of its own: the host stops it."""

            @contextlib.contextmanager
            def capture_signals(self):
                yield

        _server_class = Server
    return _server_class


# -- functions: room-call and the server document's (S2) -------------------------------------------

DEFAULT_TIMEOUT = 30.0  # seconds a client's call may run when neither it nor its export says


class CallError(Exception):
    """An error a function raises for its caller: ``code`` (a short word: ``not_found``,
    ``conflict``, ...), ``message`` and ``detail`` (a DSL value: numbers, strings, lists, dicts).
    The caller's ``try`` catches it with them as fields. Any other exception reaches a client only
    as ``internal``."""

    def __init__(self, code: str, message: str = "", *, detail=None):
        super().__init__(f"{code}: {message}" if message else str(code))
        self.code = str(code)
        self.message = str(message)
        self.detail = detail


class CallContext:
    """``ctx``: what a client's call carries, passed first to a function exported with
    ``clients=True``."""

    def __init__(self, principal, call_id, idempotency_key, deadline, progress=None, client=None):
        self.principal = principal  # {"id": ..., "roles": [...]}
        # The caller's client record (ID4c): {"client_id", "username", "verified", "device",
        # "admin", "kind", "capabilities"}, as server.whoami has it; None when the relay has none.
        self.client = client
        self.call_id = call_id
        self.idempotency_key = idempotency_key  # the caller's, or the call id
        self.deadline = deadline  # the time.time() at which the call is cancelled
        self._progress = progress

    def progress(self, fraction: float, message: str = "") -> None:
        """Tell the caller how far along the call is (0 to 1): it lands in the caller's tree."""
        if self._progress is not None:
            self._progress(float(fraction), str(message))

    @property
    def time_left(self) -> float:
        """Seconds until the deadline."""
        return max(0.0, self.deadline - time.time())


class Credential:
    """What a connection presents to ``host.authenticate``: its ``bearer`` token (gRPC's
    authorization header, WS's ``cvc-token.<t>``; "" when it presented none), its ``transport``
    ("grpc" or "ws") and its ``peer`` address."""

    __slots__ = ("bearer", "transport", "peer")

    def __init__(self, bearer: str = "", transport: str = "", peer: str = ""):
        self.bearer = bearer
        self.transport = transport
        self.peer = peer

    def __repr__(self) -> str:  # never the token
        return (f"Credential(transport={self.transport!r}, peer={self.peer!r}, "
                f"bearer={'<set>' if self.bearer else '<none>'})")


# The server's own calls (the server document's programs): trusted, so no role gate applies.
SERVER_PRINCIPAL = {"id": "server", "roles": []}


class _Export:
    def __init__(self, fn, name, options, origin):
        self.fn = fn
        self.name = name
        self.clients = bool(options.get("clients"))
        roles = options.get("roles") or ()
        self.roles = [roles] if isinstance(roles, str) else [str(r) for r in roles]
        timeout = options.get("timeout")
        self.timeout = float(timeout) if timeout else None
        self.coroutine = inspect.iscoroutinefunction(fn)
        self.threaded = bool(options.get("is_async")) and not self.coroutine
        self.origin = origin  # "program", or "block" (the server document's, replaced on reload)


_exports: dict[str, _Export] = {}
_in_block = False  # the server document's block is loading: its load registers what it exports
# The relay's built-in calls (docs/roadmap/ARISRV_IDENTITY.md): arisrv answers these itself.
_RESERVED_PREFIX = "server."


def export(fn=None, *, name=None, clients=False, roles=None, timeout=None, is_async=False):
    """Export ``fn`` as ``name`` (its own name by default): the server document's programs call it
    as ``(name a b ...)``, and with ``clients=True`` a client may call it with ``(room-call "name"
    ...)``, ``ctx`` first. ``roles``: the caller needs one of them. ``timeout``: seconds before the
    call is cancelled. ``is_async``: a plain function runs on a thread (``asyncio.to_thread``)."""

    def mark(f):
        if not callable(f):
            raise TypeError(f"export: {f!r} is not callable")
        named = name or f.__name__
        if named.startswith(_RESERVED_PREFIX):
            raise ValueError(f"export: {named!r}: names under {_RESERVED_PREFIX!r} are the "
                             "relay's own calls (server.whoami, server.set, ...), which it "
                             "answers before a call reaches Python, so this one could never run")
        options = {"name": name or f.__name__, "is_async": is_async, "with_call": False,
                   "done_channel": "", "clients": clients, "roles": roles, "timeout": timeout}
        f.__ari_export__ = options
        if not _in_block:
            _exports[options["name"]] = _Export(f, options["name"], options, "program")
        return f

    return mark(fn) if fn is not None else mark


def exports() -> dict:
    """The functions exported now, by name: ``{"name": {"clients": bool, "roles": [...]}}``."""
    return {n: {"clients": e.clients, "roles": list(e.roles)} for n, e in sorted(_exports.items())}


class _Deadline(Exception):
    """The call ran past its timeout."""


def _codec():
    """pycvc's conversion of DSL values, as (from a capsule, to a capsule), or None without one."""
    try:
        import pycvc

        return pycvc.value_from_capsule, pycvc.value_capsule
    except (ImportError, AttributeError):
        return None


# -- arisrvx's runner ------------------------------------------------------------------------------


class _Program:
    """arisrvx's run of the program: its loop, its options and the relay's events."""

    def __init__(self, link, path, options):
        self.link = link
        self.path = path
        self.loop = options.get("loop") or asyncio.new_event_loop()  # a ServerHarness lends its own
        self.http_listen = options.get("http_listen") or ""
        self.http_served = False
        self.shutdown_timeout = float(options.get("shutdown_timeout", 10.0))
        self.check = bool(options.get("check"))
        self.ports = [tuple(p) for p in options.get("ports", ())]
        self.namespace = None  # the program's globals, once it has run
        self.slow_ms = float(options.get("slow_ms", 50.0))
        self.call_concurrency = int(options.get("call_concurrency", 8))
        self.call_rate = float(options.get("call_rate", 0.0))
        self.auth_timeout = float(options.get("auth_timeout", 5.0))
        self.in_flight = {}  # principal id -> calls running
        self.buckets = {}  # principal id -> (tokens, at): --call-rate's token buckets
        self.shutdown_asked = False
        self.check_done = None  # arisrvx check: set when the relay has loaded the document
        self.check_problems = []  # arisrvx check: the document's, which the relay sent (_check)
        self.ready_sent = False
        self.waker = None
        self.codec = None  # pycvc's value conversion (_codec), once the program starts
        self.tasks = set()  # the calls running

    def start_waker(self) -> None:
        """A thread that waits on the relay's events without the GIL and hands each to the loop,
        so the relay never takes the GIL to post one."""

        def wake():
            while True:
                event = self.link.next_event()  # (kind, id, value capsule or None)
                if event is None:
                    return
                try:
                    self.loop.call_soon_threadsafe(self.on_event, *event)
                except RuntimeError:  # the loop is closed: nothing is left to tell
                    return

        self.waker = threading.Thread(target=wake, name="arisrvx-events", daemon=True)
        self.waker.start()

    def on_event(self, kind: str, ident: int = 0, value=None) -> None:
        if kind == "shutdown":
            self.shutdown_asked = True
            if isinstance(value, str) and value:  # arisrvx check: the document failed (an init:)
                self.check_problems.append(value)
            if self.check_done is not None:
                self.check_done.set()
            if _current is not None:
                _current.stop(0)
            return
        if kind in ("clients_answer", "client_close", "geolocate"):  # lists of str: no pycvc
            if _current is not None:
                if kind == "clients_answer":
                    _current.clients._answer(ident, value)
                elif kind == "client_close":
                    _current.clients._close(value)
                else:
                    _current._locate(value)
            return
        if kind == "stream_admit":  # lists of str too
            self.spawn(self.stream_admit(ident, value))
            return
        if kind == "stream_closed":
            if _current is not None:
                _current._stream_ended(value)
            return
        if kind == "room_chat":  # JSON, not a DSL value: no pycvc needed
            if _current is not None:
                import json
                try:
                    event = json.loads(value)
                except (TypeError, ValueError):
                    log.error("room chat: an event the relay sent could not be read: %r", value)
                    return
                _current._hear(event)
            return
        try:
            if self.codec is None:
                raise RuntimeError("no pycvc to convert the values (install pycvc-cp312)")
            value = self.codec[0](value) if value is not None else None
        except Exception as e:  # noqa: BLE001 - answered, not raised into the loop
            if ident:
                self.link.answer_error(ident, f"{type(e).__name__}: {e}")
            else:
                log.error("room-call: a call's values could not be read: %s", e)
            return
        if kind == "call":
            self.spawn(self.client_call(value))
        elif kind == "authenticate":
            self.spawn(self.authenticate(ident, value or {}))
        elif kind == "load_block":
            self.load_block(ident, value)
        elif kind == "doc_call":
            self.doc_call(ident, value)
        elif ident:
            self.link.answer_error(ident, f"pycvc.ariadne: no event {kind!r}")

    def spawn(self, coro) -> None:
        task = self.loop.create_task(coro)
        self.tasks.add(task)
        task.add_done_callback(self.tasks.discard)

    # -- running a function --------------------------------------------------------------------

    async def run(self, exp: _Export, args, kwargs, timeout):
        """Run an export: an async def on the loop, a plain one inline (warned past
        --script-slow-ms) or on a thread (is_async). _Deadline past ``timeout`` seconds."""
        if exp.coroutine:
            work = exp.fn(*args, **kwargs)
        elif exp.threaded:
            work = asyncio.to_thread(exp.fn, *args, **kwargs)
        else:
            t0 = time.perf_counter()
            result = exp.fn(*args, **kwargs)
            took = time.perf_counter() - t0
            if self.slow_ms and took * 1000.0 > self.slow_ms:
                log.warning("%s: a sync function ran %.0f ms, over --script-slow-ms %g, and held up "
                            "every other caller: make it async, or move its work to "
                            "asyncio.to_thread", exp.name, took * 1000.0, self.slow_ms)
            if timeout and took > timeout:
                raise _Deadline()
            if not inspect.isawaitable(result):
                return result
            work = result
            timeout = max(0.001, timeout - took) if timeout else None
        scope = None
        try:
            async with asyncio.timeout(timeout) as scope:
                return await work
        except TimeoutError:
            if scope is not None and scope.expired():
                raise _Deadline() from None
            raise

    # -- a client's call -----------------------------------------------------------------------

    def reply(self, pid, call_id, value) -> None:
        try:
            capsule = self.codec[1](value)
        except Exception as e:  # noqa: BLE001
            log.error("room-call %s: the function's value is not a DSL value: %s", call_id, e)
            self.link.reply_error(pid, call_id, "internal", "the function's value is not a DSL "
                                  f"value ({type(e).__name__}: {e})")
            return
        self.link.reply(pid, call_id, capsule)

    def reply_error(self, pid, call_id, code, message, detail=None) -> None:
        capsule = None
        if detail is not None:
            try:
                capsule = self.codec[1](detail)
            except Exception as e:  # noqa: BLE001 - the error goes without it
                log.warning("room-call %s: CallError's detail is not a DSL value: %s", call_id, e)
        self.link.reply_error(pid, call_id, str(code), str(message), capsule)

    async def authenticate(self, ident: int, cred: dict) -> None:
        """The relay asks who a connection is: host.authenticate's verdict, a principal or None."""
        host = _current
        fn = host._authenticate if host is not None else None
        if fn is None:
            self.link.answer(ident, None)
            return
        c = Credential(str(cred.get("bearer") or ""), str(cred.get("transport") or ""),
                       str(cred.get("peer") or ""))
        try:
            verdict = fn(c)
            if inspect.isawaitable(verdict):
                verdict = await asyncio.wait_for(verdict, self.auth_timeout)
        except asyncio.CancelledError:
            raise
        except Exception as e:  # noqa: BLE001 - refused; the traceback stays here
            log.exception("authenticate raised for %r", c)
            self.link.answer_error(ident, f"{type(e).__name__}: {e}")
            return
        if verdict is None:
            self.link.answer(ident, None)
            return
        if not isinstance(verdict, dict) or not isinstance(verdict.get("id"), str) \
                or not verdict["id"]:
            log.error("authenticate returned %r: a principal is a dict with a str id, or None to "
                      "refuse", type(verdict).__name__)
            self.link.answer_error(ident, "authenticate returned no principal")
            return
        principal = dict(verdict)
        roles = principal.get("roles")
        principal["roles"] = [str(r) for r in roles] if isinstance(roles, (list, tuple)) else []
        if host._read_scope is not None:
            # What it reads (6.5.6), given before the verdict so the relay has it as it admits the
            # connection. A hook that raises, or answers wrong, refuses it, as authenticate's would.
            try:
                prefixes = host.scope_of(principal)
            except Exception as e:  # noqa: BLE001 - refused; the traceback stays here
                log.exception("read_scope failed for principal %r", principal["id"])
                self.link.answer_error(ident, f"read_scope: {type(e).__name__}: {e}")
                return
            self.link.set_scope(principal["id"], prefixes)
        host._principals[principal["id"]] = principal
        try:
            self.link.answer(ident, self.codec[1](principal))
        except Exception as e:  # noqa: BLE001 - a principal that is not a DSL value
            log.error("authenticate's principal is not a DSL value: %s", e)
            self.link.answer_error(ident, "authenticate's principal is not a DSL value")

    async def stream_admit(self, ident: int, value) -> None:
        """The relay asks whether a stream may open: host.stream_admit's verdict."""
        host = _current
        fn = host._stream_admit if host is not None else None
        if fn is None:
            self.link.stream_verdict(ident, True, 0, "")
            return
        parts = [str(v) for v in (value or ())] + [""] * 4
        principal_id, from_pid, to_pid, tag = parts[:4]
        try:
            verdict = fn(host._principal_of(principal_id, from_pid), from_pid, to_pid, tag)
            if inspect.isawaitable(verdict):
                verdict = await asyncio.wait_for(verdict, self.auth_timeout)
            admit, rate, reason = _stream_verdict(verdict)
            # Inside the try: an answer the link will not take (a reason that is not UTF-8, say)
            # refuses at once, not when the relay stops waiting.
            self.link.stream_verdict(ident, admit, rate, reason)
        except asyncio.CancelledError:
            raise
        except Exception:  # noqa: BLE001 - refused; the traceback stays here
            log.exception("stream_admit failed for a stream from %s to %s (tag %r)", from_pid,
                          to_pid, tag)
            self.link.stream_verdict(ident, False, 0, "the relay's program could not judge it")

    def limited(self, who: str) -> str:
        """Why the principal ``who`` may not make another call now ("" when it may)."""
        if self.call_concurrency and self.in_flight.get(who, 0) >= self.call_concurrency:
            return f"{self.call_concurrency} calls are in flight already (--call-concurrency)"
        if self.call_rate > 0:
            now = time.monotonic()
            tokens, at = self.buckets.get(who, (self.call_rate, now))
            tokens = min(self.call_rate, tokens + (now - at) * self.call_rate)
            if tokens < 1.0:
                self.buckets[who] = (tokens, now)
                return f"over {self.call_rate:g} calls a second (--call-rate)"
            self.buckets[who] = (tokens - 1.0, now)
        return ""

    async def client_call(self, call: dict) -> None:
        pid = str(call.get("pid") or "")
        call_id = str(call.get("id") or "")
        name = str(call.get("fn") or "")
        exp = _exports.get(name)
        if exp is None or not exp.clients:
            self.reply_error(pid, call_id, "not_found", f"no function {name!r} clients may call")
            return
        principal = call.get("principal") or {"id": pid, "roles": []}
        if exp.roles and not set(exp.roles) & set(principal.get("roles") or ()):
            self.reply_error(pid, call_id, "forbidden",
                             f"{name} needs the role {' or '.join(exp.roles)}")
            return
        who = str(principal.get("id") or pid)
        why = self.limited(who)
        if why:
            self.reply_error(pid, call_id, "rate_limited", why)
            return
        self.in_flight[who] = self.in_flight.get(who, 0) + 1
        try:
            await self.client_call_run(call, exp, principal, pid, call_id, name)
        finally:
            left = self.in_flight.get(who, 1) - 1
            if left > 0:
                self.in_flight[who] = left
            else:
                self.in_flight.pop(who, None)

    async def client_call_run(self, call, exp, principal, pid, call_id, name) -> None:
        asked = float(call.get("timeout") or 0) or None
        limits = [t for t in (exp.timeout, asked) if t]
        timeout = min(limits) if limits else DEFAULT_TIMEOUT
        ctx = CallContext(principal, call_id, str(call.get("key") or call_id), time.time() + timeout,
                          lambda f, m: self.link.progress(pid, call_id, f, m),
                          call.get("client"))
        try:
            result = await self.run(exp, [ctx, *(call.get("args") or [])],
                                    dict(call.get("kwargs") or {}), timeout)
        except CallError as e:
            self.reply_error(pid, call_id, e.code, e.message, e.detail)
        except _Deadline:
            self.reply_error(pid, call_id, "deadline_exceeded",
                             f"{name} ran past its {timeout:g} s")
        except asyncio.CancelledError:
            self.reply_error(pid, call_id, "unavailable", "the relay's Python program stopped")
            raise
        except Exception:  # noqa: BLE001 - logged here; the client hears only that it failed
            log.exception("room-call %s from %s raised", name, pid)
            self.reply_error(pid, call_id, "internal",
                             f"{name} failed; its traceback is in the relay's log")
        else:
            self.reply(pid, call_id, result)

    # -- the server document -------------------------------------------------------------------

    def load_block(self, ident: int, value: dict) -> None:
        """The server document loads: run its python: block (if it has one), and answer with what
        it may call, every function exported now, and the block's warnings."""
        global _in_block
        import _ariadne_python as doc

        for name in [n for n, e in _exports.items() if e.origin == "block"]:
            del _exports[name]  # a reload runs the block again, in a fresh module
        warnings = []
        block = value.get("block") if value else None
        if block is not None:
            def register(name, fn, is_async, with_call, done_channel):
                options = dict(getattr(fn, "__ari_export__", None) or {})
                options["is_async"] = is_async
                _exports[name] = _Export(fn, name, options, "block")

            _in_block = True
            try:
                warnings = doc.load_document(block, value.get("document") or "", register,
                                             export_fn=export)
            except BaseException as e:  # noqa: BLE001 - the load fails with it
                self.link.answer_error(ident, doc.describe(e))
                return
            finally:
                _in_block = False
            if isinstance(block, dict) and "console" in block:  # a key the client hosts read
                warnings.append("python: console: ignored: a server document has no console "
                                "(arix, ariglx and ariglx-web have one)")
        self.link.answer(ident, self.codec[1]({"exports": sorted(_exports),
                                               "warnings": list(warnings)}))

    def doc_call(self, ident: int, value: dict) -> None:
        name = str(value.get("fn") or "")
        exp = _exports.get(name)
        if exp is None:
            self.link.answer_error(ident, f"no exported function {name!r}")
            return
        args = list(value.get("args") or [])
        if exp.clients:  # it takes ctx first: the server's own call
            call_id = f"server-{ident}"
            args.insert(0, CallContext(dict(SERVER_PRINCIPAL), call_id, call_id,
                                       time.time() + (exp.timeout or DEFAULT_TIMEOUT)))
        self.spawn(self._doc_call(ident, exp, args))

    async def _doc_call(self, ident: int, exp: _Export, args) -> None:
        import _ariadne_python as doc

        try:
            result = await self.run(exp, args, {}, exp.timeout)
            capsule = self.codec[1](result)
        except _Deadline:
            self.link.answer_error(ident, f"{exp.name} ran past its {exp.timeout:g} s")
        except asyncio.CancelledError:
            self.link.answer_error(ident, "the relay's Python program stopped")
            raise
        except BaseException as e:  # noqa: BLE001 - a PythonError in the DSL
            self.link.answer_error(ident, doc.describe(e))
        else:
            self.link.answer(ident, capsule)


# -- testing without a server (S7, ARIADNE_SCRIPTING_HOSTS.md 6.5.8) --------------------------------


def _under(prefix: str, path: str) -> bool:
    """``path`` is at or below ``prefix`` (whole segments; "" is every path)."""
    return not prefix or path == prefix or path.startswith(prefix + ".")


class Refused(Exception):
    """``ServerHarness.connect``: the authenticate hook turned the connection away. ``str(e)`` is
    what the relay would tell the client (``unauthenticated: ...``)."""


class _HarnessLink:
    """The relay's half of a harness: the program's answers and replies, kept here. Values cross as
    capsules, as arisrvx's do, and are read back with pycvc's conversion."""

    def __init__(self, codec):
        self.codec = codec
        self.answers = {}  # event id -> (ok, the principal or None | why)
        self.replies = {}  # call id -> ("result", value) or ("error", code, message, detail)
        self.on_progress = {}  # call id -> the caller's progress callback
        self.scopes = {}  # principal id -> the read_scope hook's prefixes (6.5.6)

    def set_scope(self, principal, prefixes) -> None:
        self.scopes[str(principal)] = [str(p) for p in prefixes]

    def _value(self, capsule):
        return None if capsule is None else self.codec[0](capsule)

    def answer(self, ident, capsule) -> None:
        self.answers[ident] = (True, self._value(capsule))

    def answer_error(self, ident, message) -> None:
        self.answers[ident] = (False, str(message))

    def reply(self, pid, call_id, capsule) -> None:
        self.replies[call_id] = ("result", self._value(capsule))

    def reply_error(self, pid, call_id, code, message, capsule=None) -> None:
        self.replies[call_id] = ("error", str(code), str(message), self._value(capsule))

    def progress(self, pid, call_id, fraction, message) -> None:
        fn = self.on_progress.get(call_id)
        if fn is not None:
            fn(float(fraction), str(message))


class ChatRefused(Exception):
    """``HarnessClient.chat_post``: the relay refused the post. ``str(e)`` is what it would tell the
    client (its chat.error)."""


class _HarnessRoom:
    """The relay's room chat, as a ServerHarness models it: the room's history, the conversations,
    and who is in the room (the harness's connected clients and the program's bridged users). A
    write lands at once, where arisrvx applies it a room step later."""

    def __init__(self, harness, room):
        self.harness = harness
        self.room = room
        self.messages: list[dict] = []  # the room's, by seq
        self.dms: dict[frozenset, list[dict]] = {}  # by the pair of pids

    def _stamp(self, log, pid, name, text, via=""):
        m = {"seq": len(log), "from": pid, "name": name, "t": time.time(), "text": text}
        if via:
            m["via"] = via
        log.append(m)
        return m

    def participant(self, pid):
        for c in self.harness._clients:
            if c.connected and c.pid == pid:
                return c
        return None

    def bridged(self, pid):
        for u in self.harness.host._bridged.get(self.room, {}).values():
            if u["pid"] == pid:
                return u
        return None

    def bridged_left(self, pid):
        """A bridged user left: a conversation with no participant still in the room ends."""
        for pair in [p for p in self.dms if pid in p]:
            if not any(self.participant(q) for q in pair if q != pid):
                del self.dms[pair]

    def post_bridged(self, host, room, via, uid, name, text, to):
        u = host._bridged.get(room, {}).get((via, uid))
        pid = bridged_pid(uid, via=via)
        shown = name or (u["name"] if u else uid)
        if to is None:
            self._stamp(self.messages, pid, shown, text, via)
            return
        if self.participant(to) is None:
            raise ValueError(f"Host.room_chat_post: participant {to!r} is not in the room")
        self._stamp(self.dms.setdefault(frozenset((pid, to)), []), pid, shown, text, via)

    async def post(self, client, text, to):
        """A participant's post, as the relay takes it: refused (ChatRefused) or kept, and handed
        to the program's hooks, which are awaited."""
        try:
            text = _clean_chat_text(text)
        except ValueError as e:
            raise ChatRefused(str(e)) from None
        host = self.harness.host
        if to:
            if to == client.pid:
                raise ChatRefused("you cannot send a direct message to yourself")
            u = self.bridged(to)
            if u is None and self.participant(to) is None:
                raise ChatRefused("they are not in the room")
            if u is not None and not host._dm_hooks.get(self.room):
                raise ChatRefused("they cannot get direct messages here")
            m = self._stamp(self.dms.setdefault(frozenset((client.pid, to)), []), client.pid,
                            client.name, text)
        else:
            u = None
            m = self._stamp(self.messages, client.pid, client.name, text)
        if to and u is None:
            return dict(m)  # between two participants: the program does not hear it
        if not to and not host._chat_hooks.get(self.room):
            return dict(m)
        event = dict(m, room=self.room, to=to or "", to_uid=u["user_id"] if u else "",
                     to_via=u["via"] if u else "")
        before = set(host._chat_tasks)
        host._hear(event)
        running = [t for t in host._chat_tasks if t not in before]
        if running:
            await asyncio.gather(*running, return_exceptions=True)
        return dict(m)


class ServerHarness:
    """arisrvx's side of a service, in-process, for the service's tests under plain ``python``
    (``pytest``, or FastAPI's ``TestClient`` beside it): no arisrvx and no network::

        import myservice                                  # its Host, hooks and exports
        from pycvc.ariadne.testing import ServerHarness

        harness = ServerHarness(myservice.host, publish=["svc"])
        alice = harness.connect(bearer="test-token")      # through host.authenticate
        assert alice.call("instances_list", project="acme") == [...]
        assert alice.progress["instances_list"][-1] == (1.0, "done")
        assert alice.get("svc.status") == "up"            # what the relay would send her

    The program's hooks and exports run as arisrvx runs them, on ``host.loop``: the authenticate
    hook (within ``auth_timeout``), the role gates, ``ctx``, the timeouts, ``CallError`` and the
    per-principal limits (``call_concurrency``, ``call_rate``). The room's chat is modelled too
    (``room``, the relay's ``--room``): each connected client is a participant, named ``name``; its
    ``chat_post`` reaches the program's ``on_room_chat`` / ``on_room_dm`` hooks as the relay hands
    them, and ``chat_messages`` and ``roster`` read what the program posted and who it bridged in
    (``room_chat_post``, ``room_presence``). Arguments and results cross as the
    wire carries them, through pycvc's conversion, so a client sees the types it would (a tuple
    arrives as a list; a function doesn't cross, a TypeError). ``host.disconnect`` closes that
    principal's clients. A client reads what the relay would send it: ``publish`` names the
    namespaces a server document publishes (everything without it), and the read_scope hook, asked
    at each connect and on ``host.refresh_scope``, bounds each principal within them. With
    ``document`` (the server document's path, arisrvx's ``--doc``) the harness runs it as the relay
    does (``pycvc.ServerDocumentRuntime``): its init:, its programs and its world, whose entities
    the program reaches through ``host.entities``; ``publish`` defaults to its ``server: publish:``,
    and :meth:`step_world` steps it. Not modeled: the relay's result cap (``--call-result-max``),
    the room's own tree (``conf``, where a participant's own subtree is), and sending the world's
    entities to the clients."""

    def __init__(self, host=None, *, publish=None, call_concurrency=8, call_rate=0.0,
                 auth_timeout=5.0, slow_ms=50.0, room="standup", document=None):
        host = host if host is not None else current_host()
        if host is None or host is not _current:
            raise RuntimeError("ServerHarness: make (or import) the program's Host first; it tests "
                               "the current one")
        if host._link is not None:
            raise RuntimeError("ServerHarness runs under plain python; in arisrvx the relay is real")
        if host._read_scope is not None and host._authenticate is None:
            raise RuntimeError("host.read_scope needs host.authenticate (a scope is a principal's), "
                               "as arisrvx's start says")
        codec = _codec()
        if codec is None:
            raise RuntimeError("ServerHarness converts values with pycvc: install pycvc-cp312")
        self.host = host
        self.document = None  # the server document's runtime (document=)
        self.document_warnings: list[str] = []
        if document is not None:
            import pycvc

            self.document = pycvc.ServerDocumentRuntime(host.app, room)
            error = self.document.read(str(document))
            if error:
                raise ValueError(f"ServerHarness: {error}")
            self.document_warnings = list(self.document.load(str(document)))
            if publish is None:
                publish = list(self.document.publish())
        self.publish = [str(p) for p in publish] if publish is not None else None
        self._link = _HarnessLink(codec)
        self._program = _Program(self._link, "harness", {
            "loop": host.loop, "call_concurrency": call_concurrency, "call_rate": call_rate,
            "auth_timeout": auth_timeout, "slow_ms": slow_ms})
        self._program.codec = codec
        self._ids = itertools.count(1)
        self._clients: list[HarnessClient] = []
        if not isinstance(room, str) or not room:
            raise ValueError(f"ServerHarness: {room!r} is not a room")
        others = [r for r in set(host._bridged) | set(host._chat_hooks) | set(host._dm_hooks)
                  if r != room]
        if others:
            raise ValueError(f"ServerHarness: the program uses room {others[0]!r}; model it with "
                             f"ServerHarness(room={others[0]!r})")
        self.room = room
        self._room = _HarnessRoom(self, room)
        host._harness = self

    def step_world(self, n: int = 1) -> int:
        """Run the server document's world ``n`` quanta (its clock paused, so only these), then one
        relay step of the document (its programs), as the relay's room step runs it. Returns the
        world clock's tick. Needs ``document``."""
        if self.document is None:
            raise RuntimeError("ServerHarness.step_world: no server document (document=)")
        self.document.step_world(int(n))
        return int(self.document.tick())

    def _run(self, coro):
        if self.host.loop.is_running():
            coro.close()
            raise RuntimeError("ServerHarness: a blocking call from inside host.loop; await the "
                               "a-prefixed one (aconnect, acall) instead")
        return self.host.loop.run_until_complete(coro)

    def connect(self, bearer: str = "", *, transport: str = "grpc", peer: str = "127.0.0.1:0",
                pid: str | None = None, name: str | None = None,
                client: Mapping | None = None) -> HarnessClient:
        """A client that connects with ``bearer``, judged by the program's authenticate hook as the
        relay would ask it. Refused (and why) when the hook refuses it, raises or runs out of time.
        Without a hook, the client's principal is its pid, as arisrvx's is. ``name`` is its name in
        the room (its pid by default); ``client`` what it says it is (``kind``, ``capabilities``),
        which its calls' ``ctx.client`` carries."""
        return self._run(self.aconnect(bearer, transport=transport, peer=peer, pid=pid, name=name,
                                       client=client))

    async def aconnect(self, bearer: str = "", *, transport: str = "grpc",
                       peer: str = "127.0.0.1:0", pid: str | None = None,
                       name: str | None = None, client: Mapping | None = None) -> HarnessClient:
        pid = pid or f"harness-{next(self._ids)}"
        if self.host._authenticate is None:
            return self.client({"id": pid, "roles": []}, pid=pid, name=name, client=client)
        ident = next(self._ids)
        await self._program.authenticate(ident, {"bearer": str(bearer), "transport": transport,
                                                 "peer": peer})
        ok, verdict = self._link.answers.pop(ident)
        if not ok:
            raise Refused(f"unauthenticated: the relay could not judge this connection ({verdict})")
        if verdict is None:
            raise Refused("unauthenticated: the relay refused this connection")
        return self.client(verdict, pid=pid, name=name, client=client)

    def client(self, principal: dict, *, pid: str | None = None, name: str | None = None,
               client: Mapping | None = None) -> HarnessClient:
        """A client connected as ``principal`` (a dict with a str ``id``), as though the
        authenticate hook had admitted it so; ``client`` as ``connect``'s."""
        if not isinstance(principal, dict) or not isinstance(principal.get("id"), str) \
                or not principal["id"]:
            raise TypeError("ServerHarness.client: a principal is a dict with a str id")
        principal = dict(principal)
        roles = principal.get("roles")
        principal["roles"] = [str(r) for r in roles] if isinstance(roles, (list, tuple)) else []
        if self.host._read_scope is not None:  # what it reads, asked as an authentication asks it
            self._link.set_scope(principal["id"], self.host.scope_of(principal))
            self.host._principals[principal["id"]] = principal
        pid = pid or f"harness-{next(self._ids)}"
        said = dict(client or {})
        unknown = set(said) - {"kind", "capabilities"}
        if unknown:
            raise ValueError(f"ServerHarness: client takes kind and capabilities, not "
                             f"{', '.join(sorted(unknown))}")
        c = HarnessClient(self, principal, pid, name if name is not None else pid)
        # Its record as the relay's ctx.client has it: one client per connection here.
        c.client = {"client_id": f"c{pid.replace('-', '')}", "username": c.name, "verified": False,
                    "device": "", "admin": False, "kind": str(said.get("kind") or "unknown"),
                    "capabilities": _strs(said.get("capabilities") or (), "capabilities")}
        self._clients.append(c)
        return c

    def _disconnect(self, principal_id: str) -> None:
        for c in self._clients:
            if c.principal["id"] == principal_id:
                c.leave()

    def room_messages(self) -> list[dict]:
        """The room's chat history as the relay keeps it, oldest first: each ``{"seq", "from",
        "name", "t", "text"}``, with ``"via"`` for a bridged user's."""
        return [dict(m) for m in self._room.messages]

    def close(self) -> None:
        """Stop testing the program: host.disconnect does nothing again."""
        if self.host._harness is self:
            self.host._harness = None


class HarnessClient:
    """One client of a ServerHarness: its ``principal``, its participant id ``pid``, whether it is
    still ``connected`` (``host.disconnect`` closes it), its calls and what it reads."""

    def __init__(self, harness: ServerHarness, principal: dict, pid: str, name: str = ""):
        self.harness = harness
        self.principal = principal
        self.pid = pid
        self.name = name or pid  # in the room
        self.connected = True
        self.client: dict = {}  # its record, as its calls' ctx.client (set by ServerHarness.client)
        # By function: the (fraction, message) of its latest call's ctx.progress, as the client's
        # tree holds the latest at calls.<fn>.progress.
        self.progress: dict[str, list[tuple[float, str]]] = {}
        self._calls = itertools.count(1)

    def call(self, name: str, *args, **kwargs):
        """``(room-call name ...)``: the function's value, or its error raised as a CallError with
        the code the client would get (forbidden, deadline_exceeded, rate_limited, internal, ...)."""
        return self.harness._run(self.acall_with(name, args, kwargs))

    def call_with(self, name: str, args=(), kwargs=None, *, key: str = "", timeout: float = 0):
        """``(room-call-opts (dict "key" K "timeout" S) name ...)``: ``call`` with the call's
        idempotency key and its timeout in seconds."""
        return self.harness._run(self.acall_with(name, args, kwargs, key=key, timeout=timeout))

    async def acall(self, name: str, *args, **kwargs):
        return await self.acall_with(name, args, kwargs)

    async def acall_with(self, name: str, args=(), kwargs=None, *, key: str = "",
                         timeout: float = 0):
        if not self.connected:
            raise CallError("unavailable", "the relay closed this connection (host.disconnect)")
        h = self.harness
        to_wire, from_wire = h._link.codec[1], h._link.codec[0]
        sent = from_wire(to_wire({"args": list(args), "kwargs": dict(kwargs or {})}))
        call_id = f"{self.pid}-{next(self._calls)}"
        steps = self.progress[name] = []
        h._link.on_progress[call_id] = lambda f, m: steps.append((f, m))
        try:
            await h._program.client_call({
                "pid": self.pid, "id": call_id, "fn": name, "args": sent["args"],
                "kwargs": sent["kwargs"], "key": key, "timeout": timeout,
                "principal": self.principal, "client": dict(self.client)})
        finally:
            h._link.on_progress.pop(call_id, None)
        reply = h._link.replies.pop(call_id)
        if reply[0] == "error":
            raise CallError(reply[1], reply[2], detail=reply[3])
        return reply[1]

    # -- the room's chat ---------------------------------------------------------------------------

    def leave(self) -> None:
        """The client closes: it leaves the room, and a conversation with no one left in it ends."""
        self.connected = False
        for pair in [p for p in self.harness._room.dms if self.pid in p]:
            if not any(self.harness._room.participant(q) for q in pair if q != self.pid):
                del self.harness._room.dms[pair]

    def chat_post(self, text: str, to: str | None = None) -> dict:
        """``(chat-post ROOM TEXT [TO])``: post to the room, or a direct message to ``to`` (a
        participant's or a bridged user's pid). The program's hooks hear it as the relay would hand
        it them, and are run to the end. Returns the message as kept; ChatRefused for what the relay
        would refuse."""
        return self.harness._run(self.achat_post(text, to))

    async def achat_post(self, text: str, to: str | None = None) -> dict:
        if not self.connected:
            raise ChatRefused("you are not in the room")
        return await self.harness._room.post(self, text, to)

    def chat_messages(self, channel: str = "") -> list[dict]:
        """``(chat-messages ROOM [CHANNEL])``: the room's messages (``channel`` "") or this
        client's conversation with ``channel`` (a pid), oldest first, each ``{"seq", "from",
        "name", "t", "text", "via", "mine"}`` (``via`` "" for a participant's)."""
        room = self.harness._room
        log = room.messages if not channel else room.dms.get(frozenset((self.pid, channel)), [])
        return [dict(m, via=m.get("via", ""), mine=m["from"] == self.pid) for m in log]

    def roster(self, kind: str = "participants") -> list[dict]:
        """``(room-roster ROOM [KIND])``: ``"participants"`` (the connected clients), ``"bridged"``
        (the program's bridged users) or ``"all"`` (the participants, then the bridged), each with
        ``pid``, ``name`` and ``bridged`` ("0" or "1"), and a bridged user's ``via``, ``uid`` and
        ``detail``; each in pid order."""
        if kind not in ("participants", "bridged", "all"):
            raise ValueError('HarnessClient.roster: kind is "participants", "bridged" or "all"')
        out = []
        if kind != "bridged":
            out += sorted(({"pid": c.pid, "name": c.name, "bridged": "0"}
                           for c in self.harness._clients if c.connected), key=lambda e: e["pid"])
        if kind != "participants":
            out += [{"pid": u["pid"], "name": u["name"], "bridged": "1", "via": u["via"],
                     "uid": u["user_id"], "detail": u["detail"]}
                    for u in self.harness.host.room_bridged(self.harness.room)]
        return out

    # -- what it reads -----------------------------------------------------------------------------

    def _limits(self):
        """The prefix sets the client's reads lie in: the published namespaces, and its principal's
        read scope (an empty list when the hook has not answered for it). None: no limit."""
        limits = []
        if self.harness.publish is not None:
            limits.append(self.harness.publish)
        if self.harness.host._read_scope is not None:
            limits.append(self.harness._link.scopes.get(self.principal["id"], []))
        return limits

    def reads(self, key: str) -> bool:
        """Whether the relay would send this client the node at ``key``: inside the published
        namespaces and its principal's read scope (6.5.6), as it stands now."""
        path = Host._path(key)
        return all(any(_under(p, path) for p in prefixes) for prefixes in self._limits())

    def _reaches(self, path: str) -> bool:
        """Whether it reads ``path`` or may read something below it."""
        return all(any(_under(p, path) or _under(path, p) for p in prefixes)
                   for prefixes in self._limits())

    def get(self, key: str, default: str | None = None) -> str | None:
        """The text at ``key`` as this client's tree would hold it (``default`` when it would not
        have the node)."""
        return self.harness.host.get(key, default) if self.reads(key) else default

    def get_tree(self, key: str):
        """``Host.get_tree`` as this client's tree would hold it: only what it reads."""
        return self._read(Host._path(key))

    def _read(self, path: str):
        host = self.harness.host
        if self.reads(path):
            return host.get_tree(path)
        if not self._reaches(path):
            return None
        kids = host._children(path)
        if not kids:
            return None
        return {k: self._read(f"{path}.{k}") for k in kids if self._reaches(f"{path}.{k}")}


def _install_testing():
    """pycvc.ariadne.testing: this file is one module, so its submodule is made here."""
    import types

    me = sys.modules[__name__]
    testing = types.ModuleType("pycvc.ariadne.testing",
                               "ServerHarness: a service's tests without arisrvx "
                               "(ARIADNE_SCRIPTING_HOSTS.md 6.5.8).")
    for name in ("ServerHarness", "HarnessClient", "Refused", "ChatRefused", "CallError",
                 "CallContext"):
        setattr(testing, name, getattr(me, name))
    sys.modules.setdefault("pycvc.ariadne.testing", testing)
    me.testing = sys.modules["pycvc.ariadne.testing"]


_install_testing()


def _net_waker(engine):
    """pycvc's asyncio waker for ``engine``, or None."""
    import pycvc

    return pycvc._net_wakers.get(engine._address())


# What pycvc.ariadne.net is: pycvc's own cvc::net names (bindings/pycvc/pycvc_net.i).
_NET_NAMES = ("net_engine", "engine_options", "listener_options", "framing", "inbound_limits",
              "conn_info", "net_event", "net_batch", "net_counters", "net_stats", "listener_stats",
              "thread_stats", "net_listener", "close_reason_name", "tls_options")


def _install_net():
    """pycvc.ariadne.net: the connection engine's names, which are pycvc's (net_engine, framing,
    listener_options, ...; ARIADNE_NET_ENGINE.md 2.7), looked up when first used, so this module
    imports with no pycvc beside it."""
    import types

    me = sys.modules[__name__]
    net = types.ModuleType("pycvc.ariadne.net",
                           "cvc::net, the connection engine: pycvc's net_engine and its types, "
                           "the same objects (host.net is the host's engine).")
    net.__all__ = list(_NET_NAMES)

    def __getattr__(name):
        if name in _NET_NAMES or name.startswith(("close_reason_", "tls_protocol_")):
            try:
                import pycvc
                return getattr(pycvc, name)
            except (ImportError, AttributeError):
                raise AttributeError(f"pycvc.ariadne.net.{name}: needs a pycvc with the connection "
                                     "engine (pycvc-cp312, libcvc ARIADNE_NET_ENGINE N2)") from None
        raise AttributeError(f"module 'pycvc.ariadne.net' has no attribute {name!r}")

    net.__getattr__ = __getattr__
    sys.modules.setdefault("pycvc.ariadne.net", net)
    me.net = sys.modules["pycvc.ariadne.net"]


_install_net()


def _install_parent():
    """At arisrvx's boot: `import pycvc.ariadne` binds `pycvc`, so without a pycvc installed beside
    the host a stand-in holds this module. With one, pycvc's own import keeps this module."""
    import importlib.util
    import types

    me = sys.modules[__name__]
    if importlib.util.find_spec("pycvc") is None:
        parent = types.ModuleType("pycvc", "A stand-in: pycvc is not installed beside this host, so "
                                  "only pycvc.ariadne (built into arisrvx) is here.")
        parent.ariadne = me
        sys.modules["pycvc"] = parent


def _setup_logging() -> None:
    """Python's logging to stderr in the relay's manner, unless the program configures its own."""
    root = logging.getLogger()
    if not root.handlers:
        handler = logging.StreamHandler(sys.stderr)
        handler.setFormatter(logging.Formatter("[arisrvx] %(name)s: %(levelname)s: %(message)s"))
        root.addHandler(handler)
        root.setLevel(logging.INFO)


def _print_error(path: str) -> None:
    """The exception being handled, with its traceback from the program's own frames on."""
    exc = sys.exc_info()[1]
    tb = exc.__traceback__
    here = os.path.normcase(__file__) if "__file__" in globals() else ""
    while tb is not None and tb.tb_next is not None:
        name = tb.tb_frame.f_code.co_filename
        if name.endswith("runpy.py") or name.startswith("<frozen") or "(built in)" in name or (
                here and os.path.normcase(name) == here):
            tb = tb.tb_next
            continue
        break
    traceback.print_exception(type(exc), exc, tb, file=sys.stderr)


def _close_loop(loop) -> None:
    try:
        rest = [t for t in asyncio.all_tasks(loop) if not t.done()]
        for t in rest:
            t.cancel()
        if rest:
            loop.run_until_complete(asyncio.wait(rest, timeout=1.0))
        loop.run_until_complete(loop.shutdown_asyncgens())
        if sys.version_info >= (3, 12):
            loop.run_until_complete(loop.shutdown_default_executor(timeout=5.0))
        else:  # 3.11's takes no timeout
            loop.run_until_complete(loop.shutdown_default_executor())
    finally:
        loop.close()


def _serve_program(path, args, options) -> int:
    """Run the program at ``path`` on this thread, arisrvx's script thread (Engine::serve): as
    ``__main__``, with its loop as this thread's current one; then run that loop until the host is
    stopped, unless the program ran it. Returns the exit status."""
    import _arihost
    import runpy

    global _program
    prog = _Program(_arihost, path, options)
    _program = prog
    asyncio.set_event_loop(prog.loop)
    _setup_logging()
    # Before the program runs, so the relay knows from the start whether calls can be posted.
    prog.codec = _codec()
    _arihost.set_converts(prog.codec is not None)
    prog.start_waker()
    sys.argv = [path or "arisrvx"] + list(args)
    if path:
        sys.path.insert(0, os.path.dirname(os.path.abspath(path)))
    try:
        if path:  # else the server document's python: block alone: the loop runs for it
            try:
                prog.namespace = runpy.run_path(path, run_name="__main__")
            except SystemExit as e:
                return _exit_code(e)
            except BaseException:  # noqa: BLE001 - the program's own error, as python reports it
                _print_error(path)
                return 1
        host = current_host()
        if prog.codec is None and any(e.clients for e in _exports.values()):
            log.warning("room-call: %d function(s) are exported for clients, but there is no "
                        "pycvc beside arisrvx to convert their values (install pycvc-cp312): "
                        "their calls are answered unavailable",
                        sum(1 for e in _exports.values() if e.clients))
        if prog.check:
            # The relay loads the server document now (its python: block runs on this loop),
            # then posts shutdown; the report comes after.
            prog.check_done = asyncio.Event()
            if prog.shutdown_asked:
                prog.check_done.set()
            prog.link.ready(True, "")
            prog.loop.run_until_complete(prog.check_done.wait())
            return _check(prog, host)
        if not host._ran:
            return host.run()
        return host._exit_code
    except SystemExit as e:
        return _exit_code(e)
    except BaseException:  # noqa: BLE001
        _print_error(path)
        return 1
    finally:
        _close_loop(prog.loop)
        if _current is not None and _current._net is not None:  # a program that never shut down
            _current._net.detach_loop(1.0)
        prog.link.close_events()
        prog.waker.join(timeout=5.0)


# -- arisrvx check ---------------------------------------------------------------------------------


def _port_free(host: str, port: int) -> str:
    """'' when ``host``:``port`` can be bound now, else why not."""
    family = socket.AF_INET6 if ":" in host else socket.AF_INET
    with socket.socket(family, socket.SOCK_STREAM) as s:
        if sys.platform == "win32":
            s.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        else:
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            s.bind((host, port))
        except OSError as e:
            return e.strerror or str(e)
    return ""


def _check(prog: _Program, host: Host) -> int:
    """arisrvx check: the program ran without serving; report what it would serve and whether the
    ports are free. 0 when all is well."""
    problems = list(prog.check_problems)  # the server document's, as the relay found them
    if host is not None and host._read_scope is not None and host._authenticate is None:
        problems.append("host.read_scope needs host.authenticate (a scope is a principal's)")
    listeners = list(prog.ports)
    if prog.http_listen:
        main = prog.namespace or {}
        if main.get("app") is None:
            problems.append(f"--http-listen {prog.http_listen}: {prog.path} defines no `app` to "
                            "serve")
        listeners.append(("--http-listen", prog.http_listen))
    for s in host._served:
        listeners.append(("serve_asgi", f"{s.address[0]}:{s.address[1]}"))
    seen = {}
    free = []
    for what, address in listeners:
        try:
            h, p = _split_address(address)
        except ValueError as e:
            problems.append(f"{what}: {e}")
            continue
        if p == 0:
            continue
        if (h, p) in seen:
            problems.append(f"{what} {address}: {seen[(h, p)]} asks for that port too")
            continue
        seen[(h, p)] = what
        why = _port_free(h, p)
        if why:
            problems.append(f"{what} {address}: the port is taken ({why})")
        else:
            free.append(f"{what} {address}")
    for p in problems:
        print(f"arisrvx check: {p}", file=sys.stderr)
    if problems:
        return 1
    n = len(host._served) + (1 if prog.http_listen else 0)
    clients = sorted(name for name, e in _exports.items() if e.clients)
    calls = f"; clients may call {', '.join(clients)}" if clients else ""
    if host is not None and host._authenticate is not None:
        calls += "; an authenticate hook decides who joins"
    if host is not None and host._read_scope is not None:
        calls += "; a read_scope hook bounds what each principal reads"
    print(f"arisrvx check: {prog.path or 'the server document'}: ok: {n} ASGI app(s) to serve"
          f"{calls}; free: {', '.join(free) if free else 'no fixed ports'}")
    return 0
