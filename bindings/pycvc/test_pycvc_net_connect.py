"""pycvc's net_engine client connections (inc/cvc/net/net_engine.h, N4) against net_engine.listen:
  * client_options and client_tls_options (keywords, values, the C++ defaults);
  * a TCP echo through wait() batches: connected (its conn_info), frames both ways, a send issued
    before the connect is done, the close each side sees;
  * a connect nobody takes (connect_failed), and OSError for what is wrong before any I/O;
  * TLS: verified against a CA file (the test CA, src/arisrv/tests/tls), with a pin (and one that
    does not match), and refused against the system's roots;
  * the asyncio callbacks of a net_client (on_connect, on_frames, on_close) beside a listener's.
"""

import asyncio
import base64
import hashlib
import os
import socket
import ssl
import sys
import time

import pycvc

checks = 0


def check(cond, what):
    global checks
    if not cond:
        raise AssertionError(what)
    checks += 1


if not hasattr(pycvc, "net_engine") or not pycvc.net_engine.available():
    print("SKIP test_pycvc_net_connect: this pycvc cannot listen or connect")
    sys.exit(0)

from pycvc import (client_options, client_tls_options, engine_options, framing,  # noqa: E402
                   net_batch, net_engine, net_event, tls_options)


def collect(engine, want, timeout=10.0):
    """Events from wait() until want(events) holds; the batches stay alive for their frames."""
    events, batches = [], []
    deadline = time.monotonic() + timeout
    while not want(events) and time.monotonic() < deadline:
        b = net_batch()
        if engine.wait(b, 100):
            events.extend(b.events)
            batches.append(b)
    check(want(events), f"the events came: {[(e.kind, e.conn) for e in events]}")
    return events


def of(events, kind, conn=None):
    return [e for e in events if e.kind == kind and (conn is None or e.conn == conn)]


def frames_of(events, conn):
    return b"".join(bytes(f) for e in of(events, net_event.type_frames, conn) for f in e.frames)


def echo_until(engine, server_conns, want, timeout=10.0):
    """wait() batches, echoing each frame a server connection gets, until want(events) holds."""
    events, batches = [], []
    deadline = time.monotonic() + timeout
    while not want(events) and time.monotonic() < deadline:
        b = net_batch()
        if engine.wait(b, 100):
            for e in b.events:
                if e.kind == net_event.type_accepted:
                    server_conns.add(e.conn)
                elif e.kind == net_event.type_frames and e.conn in server_conns:
                    for f in e.frames:
                        engine.send(e.conn, bytes(f))
            events.extend(b.events)
            batches.append(b)
    check(want(events), f"the events came: {[(e.kind, e.conn) for e in events]}")
    return events


# ── the structs ────────────────────────────────────────────────────────────────────────────────
co = client_options()
check(co.connect_timeout == 10000 and co.max_frame == 65536 and co.no_delay
      and co.flush_timeout == 10000 and not co.tls.enabled
      and co.tls.verify == pycvc.tls_verify_system and co.tls.handshake_timeout == 10000,
      "client_options' defaults are C++'s")
co = client_options(name="sw1", frames=framing.delimited(b"\n"), connect_timeout=500,
                    tls=client_tls_options(enabled=True, sni="localhost",
                                           verify=pycvc.tls_verify_ca_file, ca_file="ca.pem"))
check(co.name == "sw1" and co.frames.delimiter == 10 and co.connect_timeout == 500
      and co.tls.enabled and co.tls.sni == "localhost" and co.tls.ca_file == "ca.pem",
      "keywords and nested values")
try:
    client_options(timeout=1)
    check(False, "an unknown member is refused")
except TypeError:
    check(True, "an unknown member is refused")

# ── a TCP echo ─────────────────────────────────────────────────────────────────────────────────
e = net_engine(engine_options(io_threads=2))
lst = e.listen(address="127.0.0.1", port=0, frames=framing.delimited(b"\n"))
port = lst.port
c = e.connect("127.0.0.1", port, frames=framing.delimited(b"\n"), name="probe")
check(isinstance(c, pycvc.net_client) and int(c) > 0, "connect returns the connection at once")
c.send(b"ping\n")  # before connected: it goes out once the connect is done
servers = set()
ev = echo_until(e, servers, lambda evs: frames_of(evs, c) == b"ping\n")
conn_ev = of(ev, net_event.type_connected, c)
check(len(conn_ev) == 1 and conn_ev[0].listener == 0, "connected, once, on no listener")
info = conn_ev[0].info
check(info.peer_address == "127.0.0.1" and info.peer_port == port and info.name == "probe"
      and info.listener == 0 and not info.tls(),
      f"its conn_info: {info.peer_address}:{info.peer_port}")
check(len(servers) == 1, "the listener accepted it")
e.send(c, "pong\n")
ev = echo_until(e, servers, lambda evs: frames_of(evs, c) == b"pong\n")
c.close()
ev = collect(e, lambda evs: of(evs, net_event.type_closed))
closed = {x.conn: pycvc.close_reason_name(x.reason) for x in of(ev, net_event.type_closed)}
check(closed.get(int(c)) == "program" or closed.get(next(iter(servers))) == "peer_closed",
      f"each side sees the close: {closed}")

# A port nobody listens on: bound, never listening, so a connect there is refused.
dead = socket.socket()
dead.bind(("127.0.0.1", 0))
c2 = e.connect("127.0.0.1", dead.getsockname()[1], connect_timeout=2000)
ev = collect(e, lambda evs: of(evs, net_event.type_closed, c2))
x = of(ev, net_event.type_closed, c2)[0]
check(pycvc.close_reason_name(x.reason) == "connect_failed" and x.message
      and not of(ev, net_event.type_connected, c2),
      f"nobody takes it: {pycvc.close_reason_name(x.reason)} {x.message!r}")
dead.close()
try:
    e.connect("127.0.0.1", port, client_options(), name="both")
    check(False, "options and fields together are refused")
except TypeError:
    check(True, "options and fields together are refused")
if net_engine.tls_available():
    try:
        e.connect("127.0.0.1", port, tls=client_tls_options(enabled=True, pin="not-a-keyprint"))
        check(False, "a pin that is not a keyprint")
    except OSError as err:
        check("pin" in str(err).lower() or "keyprint" in str(err).lower(), f"OSError: {err}")

# ── TLS ────────────────────────────────────────────────────────────────────────────────────────
TLS_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "src", "arisrv",
                       "tests", "tls")
CA, CERT, KEY = (os.path.join(TLS_DIR, n) for n in ("ca.pem", "localhost.pem", "localhost.key"))
if not net_engine.tls_available() or not os.path.isfile(CA):
    print("note test_pycvc_net_connect: no TLS here; its TLS checks are skipped")
else:
    with open(CERT) as f:
        der = ssl.PEM_cert_to_DER_cert(f.read())
    keyprint = "SHA256/" + base64.b32encode(hashlib.sha256(der).digest()).decode().rstrip("=")
    lt = e.listen(address="127.0.0.1", port=0, frames=framing.delimited(b"\n"),
                  tls=tls_options(certificate_file=CERT, key_file=KEY))
    check(lt.keyprint == keyprint, "the listener's keyprint")

    def tls(**fields):
        return client_tls_options(enabled=True, sni="localhost", **fields)

    ct = e.connect("127.0.0.1", lt.port, frames=framing.delimited(b"\n"),
                   tls=tls(verify=pycvc.tls_verify_ca_file, ca_file=CA, pin=keyprint))
    ct.send(b"secret\n")
    ev = echo_until(e, servers, lambda evs: frames_of(evs, ct) == b"secret\n")
    info = of(ev, net_event.type_connected, ct)[0].info
    check(info.tls() and info.tls_version.startswith("TLSv1.")
          and info.tls_peer_keyprint == keyprint,
          f"TLS verified against the CA file, pinned: {info.tls_version} {info.tls_cipher}")
    ct.close()

    for fields, reason in ((dict(verify=pycvc.tls_verify_system), "tls_verify"),
                           (dict(verify=pycvc.tls_verify_none, pin="SHA256/" + "A" * 52),
                            "pin_mismatch")):
        cx = e.connect("127.0.0.1", lt.port, tls=tls(**fields))
        ev = collect(e, lambda evs, cx=cx: of(evs, net_event.type_closed, cx))
        x = of(ev, net_event.type_closed, cx)[0]
        check(pycvc.close_reason_name(x.reason) == reason
              and not of(ev, net_event.type_connected, cx),
              f"{reason}: {pycvc.close_reason_name(x.reason)} {x.message!r}")
e.stop()

# ── asyncio: a net_client's callbacks ─────────────────────────────────────────────────────────
async def main():
    eng = net_engine(engine_options(io_threads=1))
    eng.attach_loop(asyncio.get_running_loop())
    waker = pycvc._net_waker_of(eng)
    srv = eng.listen(address="127.0.0.1", port=0, frames=framing.delimited(b"\n"))

    @srv.on_frames
    def echo(batch):
        for conn, fs in batch:
            for f in fs:
                eng.send(conn, bytes(f))

    got, connected, closes = [], [], []
    done = asyncio.Event()
    cl = eng.connect("127.0.0.1", srv.port, frames=framing.delimited(b"\n"))

    @cl.on_connect
    def on_connect(conn, info):
        connected.append((conn, info.peer_port))
        eng.send(conn, b"via asyncio\n")

    @cl.on_frames
    def on_frames(batch):
        got.extend((conn, bytes(f)) for conn, fs in batch for f in fs)
        cl.close()

    @cl.on_close
    def on_close(conn, reason):
        closes.append((conn, reason))
        done.set()

    await asyncio.wait_for(done.wait(), 10)
    check(connected == [(cl, srv.port)], f"on_connect: {connected}")
    check(got == [(cl, b"via asyncio\n")], f"on_frames: this connection's frames: {got}")
    check(closes == [(cl, "program")], f"on_close: {closes}")
    check(int(cl) not in waker.clients, "its callbacks went with it")
    eng.stop()


asyncio.run(main())

print(f"ok test_pycvc_net_connect ({checks} checks)")
