"""pycvc.ariadne under plain python: the server program's API with no relay (ARIADNE_SCRIPTING_HOSTS.md
§6.5.2). arisrvx runs the same module built in; here Host keeps a tree of its own, so a service's
code runs and is tested without arisrvx:
  * pycvc imports it as pycvc.ariadne, and current_host() is None until a Host is made;
  * set / set_tree / set_series / set_plot / get_tree on Host's own tree, set_tree as
    (state-set-tree) writes;
  * host.clients with no registry: open_engine returns None, its arguments checked, the closer;
    the read-only view, a mirrored record's conversion, @host.geolocate's cache, and
    guest_password_ok;
  * serve_asgi + run(): a FastAPI app served on host.loop, a request (with a full garbage
    collection while it is in flight), and stop() from the loop, with the app's shutdown run;
    serve_asgi on "::" listening on IPv4 and IPv6, one port (where the host has IPv6);
    skipped where fastapi or uvicorn is not installed.
"""

import asyncio
import contextlib
import gc
import json
import socket
import sys

import pycvc

checks = 0


def check(cond, what):
    global checks
    if not cond:
        raise AssertionError(what)
    checks += 1


if not hasattr(pycvc, "ariadne"):
    print("SKIP test_pycvc_ariadne_server: this pycvc ships no pycvc.ariadne")
    sys.exit(0)

from pycvc.ariadne import Host, current_host, serve_asgi  # noqa: E402

# The capsules arisrvx's calls ride on (value_capsule / value_from_capsule): a value converts as
# every pycvc value does, so it keeps its type both ways.
sent = {"i": 3, "f": 3.0, "s": "x", "sym": pycvc.symbol("a"), "b": b"\x00\x01", "n": None,
        "t": True, "l": [1, [2.5, "y"]]}
back = pycvc.value_from_capsule(pycvc.value_capsule(sent))
check(back == sent, f"a value round-trips through a capsule: {back!r}")
check(type(back["i"]) is int and type(back["f"]) is float, "an int stays an int, a float a float")
check(isinstance(back["sym"], pycvc.symbol) and type(back["b"]) is bytes, "symbols and bytes stay")
try:
    pycvc.value_capsule(object())
    check(False, "a value no DSL value is raises")
except TypeError:
    check(True, "a value no DSL value is raises")
try:
    pycvc.value_from_capsule("not a capsule")
    check(False, "value_from_capsule wants a capsule")
except (RuntimeError, ValueError, TypeError):
    check(True, "value_from_capsule wants a capsule")

check(sys.modules["pycvc.ariadne"] is pycvc.ariadne, "pycvc.ariadne is pycvc's attribute")
check(current_host() is None, "no Host until the program makes one")

host = Host()
check(current_host() is host, "current_host() is the program's Host")

# host.authenticate (S5) keeps the hook; under plain python nothing calls it, and disconnect does
# nothing.
def hook(cred):
    return {"id": "x"}


check(host.authenticate(hook) is hook and host._authenticate is hook, "authenticate keeps its hook")

# A name under "server." is one of the relay's own calls, which it answers before a call reaches
# Python, so export refuses it; a name that only starts the same way is a name like any other.
try:
    pycvc.ariadne.export(lambda: 1, name="server.whoami")
    check(False, "export refuses a server. name")
except ValueError as e:
    check("server." in str(e), f"export refuses a server. name: {e}")
check(callable(pycvc.ariadne.export(lambda: 1, name="serverless")), "serverless is a name")
pycvc.ariadne._exports.pop("serverless", None)
host.disconnect("x")
check("bearer=<set>" in repr(pycvc.ariadne.Credential("secret", "grpc", "p")) and
      "secret" not in repr(pycvc.ariadne.Credential("secret", "grpc", "p")),
      "a credential's repr never shows its token")

# host.clients (ARISRV_IDENTITY.md 2.8): under plain python there is no client registry, so
# open_engine returns None and the rest do nothing; what it is given is checked all the same. The
# closer is kept, and a "client_close" event (arisrvx's) calls it.
clients = host.clients
check(host.loop.run_until_complete(clients.open_engine("nmdc:1", transport="nmdc",
                                                       address="198.51.100.9:4000")) is None,
      "open_engine: no registry under plain python")
check(host.loop.run_until_complete(clients.close_engine("nmdc:1")) is False, "close: none open")
for bad, err in ((dict(capabilities="chat"), TypeError), (dict(capabilities=[1]), TypeError),
                 (dict(geo={"planet": "earth"}), ValueError)):
    try:
        host.loop.run_until_complete(clients.open_engine("nmdc:2", transport="nmdc",
                                                         address="x", **bad))
        check(False, f"open_engine refuses {bad}")
    except err:
        check(True, f"open_engine refuses {bad}")
told = []
check(clients.set_closer(lambda *a: told.append(list(a))) is not None, "set_closer keeps it")
clients._close(["nmdc:1", "spam", "kick"])
check(told == [["nmdc:1", "spam", "kick"]], f"the closer is told key, reason, kind: {told}")
try:
    clients.set_closer(42)
    check(False, "set_closer wants a callable")
except TypeError:
    check(True, "set_closer wants a callable")
clients.set_closer(None)
# The list, read-only: empty without a relay.
check(clients.get("c0123") is None and "c0123" not in clients and clients.active() == [],
      "no records under plain python")
try:
    clients["c0123"]
    check(False, "host.clients[id] raises KeyError for no such client")
except KeyError:
    check(True, "host.clients[id] raises KeyError for no such client")
check(clients.get("../x") is None, "a client id is a name, not a path")
# The registry's mirror read as Python data (what host.clients[id] returns in arisrvx).
rec = pycvc.ariadne._client_record("c1", {
    "username": "bob", "active": "1", "admin": "0", "kind": "nmdc", "capabilities": "chat,chat.dm",
    "rcon_failures": "2", "limits": {"steps": "100"},
    "connections": {"n10": {"active": "0", "engine": "1", "key": "nmdc:1", "geo": ""},
                    "n9": {"active": "1", "engine": "0", "geo": {"city": "Austin"}}}})
check(rec["active"] is True and rec["admin"] is False and rec["capabilities"] == ["chat", "chat.dm"]
      and rec["rcon_failures"] == 2 and rec["limits"] == {"steps": "100"}, f"a record: {rec}")
check([c["seq"] for c in rec["connections"]] == [9, 10] and rec["connections"][0]["geo"]["city"] ==
      "Austin" and rec["connections"][1]["geo"]["city"] is None and rec["connections"][1]["engine"],
      f"its log, oldest first: {rec['connections']}")
# @host.geolocate keeps its hook and caches its answers by address.
asked = []


def where(address):
    asked.append(address)
    return {"country": "US", "city": "Austin"}


check(host.geolocate(where) is where, "geolocate keeps its hook")
host._locate(["c1", "3", "203.0.113.7"])
host._locate(["c2", "4", "203.0.113.7"])
check(asked == ["203.0.113.7"] and host._geo_cache["203.0.113.7"]["city"] == "Austin",
      f"asked once an address: {asked}")
host.geolocate(lambda a: "nowhere")
host._locate(["c3", "5", "198.51.100.1"])  # logged: not a dict
check("198.51.100.1" not in host._geo_cache, "an answer that isn't a dict isn't kept")
host._geolocate = None
# host.guest_password_ok: the relay compares; without one, nothing is a guest password.
check(host.guest_password_ok("anything") is False and
      host.guest_password_ok(pycvc.ariadne.Credential("b", "grpc", "p")) is False,
      "no guest password under plain python")
try:
    host.guest_password_ok(42)
    check(False, "guest_password_ok wants a Credential or a str")
except TypeError:
    check(True, "guest_password_ok wants a Credential or a str")
check(issubclass(pycvc.ariadne.ClientRefused, Exception) and
      pycvc.ariadne.ClientRefused("forbidden", "banned").code == "forbidden",
      "ClientRefused carries its code")

# The per-principal call limits: calls in flight (--call-concurrency) and a second (--call-rate).
prog = pycvc.ariadne._Program.__new__(pycvc.ariadne._Program)
prog.call_concurrency, prog.call_rate, prog.in_flight, prog.buckets = 2, 0.0, {"alice": 2}, {}
check("in flight" in prog.limited("alice"), "alice has 2 in flight already")
check(prog.limited("bob") == "", "bob has none")
prog.call_concurrency, prog.call_rate = 0, 2.0
check(prog.limited("carol") == "" and prog.limited("carol") == "", "a burst of 2 a second")
check("a second" in prog.limited("carol"), "a third at once is over the rate")
check(host.mode == "standalone", f"plain python is standalone, not {host.mode!r}")
try:
    Host()
    check(False, "a second Host raises")
except RuntimeError:
    check(True, "a second Host raises")

host.set("svc.status", "up")
host.set("/svc.count", 3)
host.set("svc.flag", True)
check(host.get("svc.status") == "up", "set then get")
check(host.get_int("svc.count") == 3 and host.get("svc.flag") == "1", "numbers and bools as text")
check(host.get("svc.none", "dflt") == "dflt", "a missing key's default")

host.set_tree("svc.jobs", {"a": 1, "b": {"x": 2}, "ring": [10, 20, 30]})
check(host.get_tree("svc.jobs") == {"a": "1", "b": {"x": "2"}, "ring": ["10", "20", "30"]},
      f"set_tree round trip: {host.get_tree('svc.jobs')}")
host.set_tree("svc.jobs", {"b": "done", "ring": [5]})
check(host.get_tree("svc.jobs") == {"b": "done", "ring": ["5"]},
      f"set_tree removes what it does not name: {host.get_tree('svc.jobs')}")
host.set_series("svc.s", [1.5, 2, 3], limit=2)
check(host.get_series("svc.s") == [2.0, 3.0], f"set_series keeps the last: {host.get('svc.s')}")
host.set_plot("svc.plot", {"train": ([0, 10, 20], [3, 2, 1]),
                           "held-out": {"x": [0, 20], "y": [3.5, None], "lo": [3, 0],
                                        "hi": [4, 0], "style": "c0"}},
              markers=[(10, "best step", "best")])
check(host.get_tree("svc.plot") == {
    "s": [{"label": "train", "x": "0,10,20", "y": "3,2,1"},
          {"label": "held-out", "x": "0,20", "y": "3.5,nan", "lo": "3,0", "hi": "4,0",
           "style": "c0"}],
    "m": [{"x": "10", "label": "best step", "kind": "best"}]},
      f"set_plot: a chart's subtree ({host.get_tree('svc.plot')})")
host.set_plot("svc.plot", [list(range(10000))], max_points=100)
check(len(host.get_series("svc.plot.s.0.y")) <= 100 and host.get("svc.plot.m") == "0",
      "set_plot decimates, and replaces the markers")
try:
    host.set_plot("svc.plot", [[1]], markers=[(1, "", "peak")])
    check(False, "set_plot refuses an unknown marker kind")
except ValueError:
    check(True, "set_plot refuses an unknown marker kind")

try:
    import fastapi
    import uvicorn  # noqa: F401
except ImportError as e:
    print(f"  skip: the ASGI part ({e})")
    print(f"ok test_pycvc_ariadne_server ({checks} checks)")
    sys.exit(0)

events = []


@contextlib.asynccontextmanager
async def lifespan(app):
    events.append("startup")
    yield
    events.append("shutdown")
    host.set("svc.status", "down")


app = fastapi.FastAPI(lifespan=lifespan)


@app.get("/ping")
async def ping():
    # A full collection while the request is in flight, as one may happen there in a service. Every
    # task on the loop, the host's and this test's, has to be held by a reference to outlive it.
    gc.collect()
    return {"pong": True}


def has_ipv6():
    try:
        with socket.socket(socket.AF_INET6) as s:
            s.bind(("::1", 0))
        return True
    except OSError:
        return False


def check_no_ipv6_fallback():
    """On a kernel without IPv6, "::" is IPv4 alone (socket.socket refuses AF_INET6 there)."""
    import types

    from pycvc import ariadne

    real = socket.socket

    def no_v6(family=socket.AF_INET, *args, **kwargs):
        if family == socket.AF_INET6:
            raise OSError(97, "Address family not supported by protocol")
        return real(family, *args, **kwargs)

    socket.socket = no_v6
    try:
        socks = ariadne._any_family_sockets(
            types.SimpleNamespace(host="::", port=0, uds=None, fd=None))
    finally:
        socket.socket = real
    try:
        check([s.family for s in socks] == [socket.AF_INET],
              f'"::" without IPv6 is IPv4 alone: {socks}')
    finally:
        for s in socks:
            s.close()


check_no_ipv6_fallback()
dual_clients = []


async def dual_app(scope, receive, send):
    """A bare ASGI app for the "::" server: it notes each client's address."""
    dual_clients.append(scope["client"][0])
    await send({"type": "http.response.start", "status": 200,
                "headers": [(b"content-length", b"4")]})
    await send({"type": "http.response.body", "body": b"dual"})


async def get(address, port):
    reader, writer = await asyncio.open_connection(address, port)
    writer.write(b"GET /ping HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n")
    await writer.drain()
    head, _, body = (await reader.read()).partition(b"\r\n\r\n")
    writer.close()
    return int(head.split()[1]), body


client_failed = []


async def client():
    # A failed check in here ends this task, not run(): it is kept and the host stopped, so the test
    # fails instead of hanging.
    try:
        await client_requests()
    except BaseException as e:  # noqa: BLE001
        client_failed.append(e)
    host.stop(7)


async def client_requests():
    while not all(s.started for s in host.servers):
        await asyncio.sleep(0.01)
    status, body = await get("127.0.0.1", server.servers[0].sockets[0].getsockname()[1])
    events.append((status, json.loads(body)))
    if dual is not None:
        # "::" is both families on one port: a socket each, so an IPv4 client is plain IPv4.
        socks = [s for srv in dual.servers for s in srv.sockets]
        check(sorted(s.family for s in socks) == sorted([socket.AF_INET, socket.AF_INET6]),
              f'serve_asgi on "::" listens on IPv4 and IPv6: {socks}')
        port = socks[0].getsockname()[1]
        check(all(s.getsockname()[1] == port for s in socks), "on one port")
        for address in ("127.0.0.1", "::1"):
            check(await get(address, port) == (200, b"dual"), f'"::" answers over {address}')
        check(dual_clients == ["127.0.0.1", "::1"], f"the clients' addresses: {dual_clients}")


server = serve_asgi(app, host="127.0.0.1", port=0)
check(host.servers == [server], "serve_asgi returns its uvicorn server")
dual = serve_asgi(dual_app, host="::", port=0, lifespan="off") if has_ipv6() else None
# Kept: the loop holds a task only weakly, and client() then waits on a stream that nothing else
# references, so a collection during the wait would free the task, stop(7) would never run, and
# run() would never return.
client_task = host.loop.create_task(client())
status = host.run()
check(not client_failed, f"the client's requests: {client_failed}")
check(status == 7, f"run() returns stop()'s code, not {status}")
check(events == ["startup", (200, {"pong": True}), "shutdown"], f"served and shut down: {events}")
check(host.get("svc.status") == "down", "the app's shutdown wrote the tree")
print(f"ok test_pycvc_ariadne_server ({checks} checks)")
