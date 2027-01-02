"""Run a relay and a client against it, as the room-call ctests do (src/arisrv/CMakeLists.txt):

    python relay_pair.py --relay ARISRVX --client ARI --scheme grpc|grpcs|ws|wss
                         [--wss-cert PEM --wss-key PEM [--wss-path PATH]]
                         [--client-doc TEMPLATE]
                         [--client-command test|snapshot|...]
                         [--relay-arg A ...] [--client-arg A ...] [--expect REGEX ...]
                         [--client-only [--client-status N] [--client-expect REGEX]]
                         [--client-env NAME=VALUE ...] [--client-credential NAME=TOKEN]
                         [--client-net-asgi]
                         [--peer-arg A ... [--peer-env NAME=VALUE ...] [--peer-expect REGEX ...]
                          [--same REGEX ...]] [--timeout SECONDS]

The relay listens on ephemeral loopback ports; this reads the one the scheme dials from its
output, waits for it to say it serves its room (after its --doc has loaded), then runs the
client's --client-command (test, the default; arigl, which has none, runs snapshot) with
--relay URL and its own args, and waits for the relay to stop
(the client's last call stops it). It passes when both exit 0 and the relay's output matches each
--expect. With --client-only the relay is stopped after the client, which must exit with
--client-status (0) and match --client-expect, and the relay's output still each --expect. --client-env sets the client's environment (its
CVC_ARIADNE_ROOM_TOKEN, say; {url} in a value is the relay's URL, for arigl's CVC_ARIADNE_RELAY, and in a --client-arg or --peer-arg too). --client-credential has the client present the host credential NAME
holding TOKEN (--relay-credential), bound to the relay's origin by a policy file written here,
as an OIDC sign-in's would be. --client-net-asgi lets the client reach the ASGI app the relay's
program serves (--net-allow the origin its "serving ASGI on" line names). --peer-arg runs a second
client beside the first, with the same command, URL and environment (and --peer-env over it) and its
own args; with --client-only it too must exit 0 and match each --peer-expect, and each --same
REGEX's first group must capture the same text in both outputs (what two ends both print).
--timeout (120) is how long the clients may run, from the client's start: one still running then
is stopped, which fails the run (keep it under the ctest's TIMEOUT, so what each wrote is
printed). Every output is printed either way.

--scheme wss puts a TLS proxy in front of the relay's WebSocket port, as a site's reverse proxy
publishes a relay behind its 443 (the relay serves ws:// alone): it listens on 127.0.0.1 with
--wss-cert and --wss-key, takes an upgrade of --wss-path (/relay-ws) and hands its bytes to the
relay, answers any other path 404, and offers ALPN h2 and http/1.1 and refuses a client that picks
h2. The client dials wss://HOST:PORT/relay-ws (--host localhost, for the test certificate).

--client-doc TEMPLATE gives the client, last, a copy of TEMPLATE written to a temporary directory
with {url} the relay's URL and {dir} TEMPLATE's own directory (with / separators), and no --relay:
the document's relay: block names the relay itself.
"""

import asyncio
import ssl

import argparse
import os
import re
import subprocess
import sys
import tempfile
import threading
import time


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--relay", required=True)
    ap.add_argument("--client", required=True)
    ap.add_argument("--scheme", choices=("grpc", "grpcs", "ws", "wss"), default="grpc")
    ap.add_argument("--wss-cert", default="", help="--scheme wss: the proxy's certificate (PEM)")
    ap.add_argument("--wss-key", default="", help="--scheme wss: its key (PEM)")
    ap.add_argument("--wss-path", default="/relay-ws",
                    help="--scheme wss: the path the proxy upgrades")
    ap.add_argument("--client-doc", default="",
                    help="a document template ({url}, {dir}) the client runs with no --relay")
    ap.add_argument("--host", default="127.0.0.1", help="the host the client dials")
    ap.add_argument("--client-command", default="test",
                    help="the client's command: test (ari, arix), or snapshot (arigl)")
    ap.add_argument("--relay-arg", action="append", default=[])
    ap.add_argument("--client-arg", action="append", default=[])
    ap.add_argument("--expect", action="append", default=[])
    ap.add_argument("--client-only", action="store_true")
    ap.add_argument("--client-status", type=int, default=0)
    ap.add_argument("--client-expect", action="append", default=[])
    ap.add_argument("--client-env", action="append", default=[])
    ap.add_argument("--client-credential", default="")
    ap.add_argument("--peer-arg", action="append", default=[],
                    help="run a second client with these args beside the first")
    ap.add_argument("--peer-env", action="append", default=[])
    ap.add_argument("--peer-expect", action="append", default=[])
    ap.add_argument("--same", action="append", default=[],
                    help="a regex whose first group must capture the same text from both clients")
    ap.add_argument("--client-net-asgi", action="store_true",
                    help="allow the client to reach the relay's ASGI server (--net-allow its origin)")
    ap.add_argument("--timeout", type=float, default=120,
                    help="seconds the clients may run before they are stopped (a failure)")
    a = ap.parse_args()

    relay = subprocess.Popen([a.relay, *a.relay_arg], stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True, encoding="utf-8",
                             errors="replace")
    lines = []
    port = {}
    ready = threading.Event()
    serving = threading.Event()

    def read():
        for line in relay.stdout:
            lines.append(line)
            if "serving room '" in line:
                serving.set()
            m = re.search(r"relay up .*\| state=\S+?:(\d+) ", line)
            if m:
                port["grpc"] = port["grpcs"] = m.group(1)
            m = re.search(r"serving ASGI on (\S+):(\d+)", line)
            if m and "asgi" not in port:
                port["asgi"] = f"http://{m.group(1)}:{m.group(2)}"
            m = re.search(r"websocket \(browser\) clients: ws=\S+?:(\d+)", line)
            if m:
                port["ws"] = m.group(1)
                ready.set()
            if "relay up" in line and a.scheme not in ("ws", "wss"):
                ready.set()
        ready.set()
        serving.set()

    reader = threading.Thread(target=read, daemon=True)
    reader.start()
    status = 1
    try:
        if a.scheme == "wss":
            if not ready.wait(60) or "ws" not in port:
                print("relay_pair: the relay never listened", file=sys.stderr)
                return 1
            port["wss"] = str(start_wss_proxy(a.wss_cert, a.wss_key, a.wss_path, int(port["ws"])))
        if not ready.wait(60) or a.scheme not in port:
            print("relay_pair: the relay never listened", file=sys.stderr)
            return 1
        # The relay listens before it loads its --doc, and its room steps only after: a generated
        # world's load takes seconds, and over 10 s in a Debug build with coverage, longer than a
        # client's join waits for the room. So the client starts once the relay says it serves its
        # room (or has stopped, so the client meets that).
        if not serving.wait(90):
            print("relay_pair: the relay listened but never served its room", file=sys.stderr)
            return 1
        url = f"{a.scheme}://{a.host}:{port[a.scheme]}"
        if a.scheme == "wss":
            url += a.wss_path
        relay_args = ["--relay", url]
        doc_args = []
        if a.client_doc:
            with open(a.client_doc, encoding="utf-8") as f:
                text = f.read()
            here = os.path.dirname(os.path.abspath(a.client_doc)).replace(os.sep, "/")
            name = os.path.basename(a.client_doc)
            if name.endswith(".in"):
                name = name[:-3]
            doc = os.path.join(tempfile.mkdtemp(prefix="relay-pair-"), name)
            with open(doc, "w", encoding="utf-8") as f:
                f.write(text.replace("{url}", url).replace("{dir}", here))
            relay_args = []
            doc_args = [doc]
        env = dict(os.environ)
        for kv in a.client_env:
            name, _, value = kv.partition("=")
            env[name] = value.replace("{url}", url)
        cred_args = []
        if a.client_credential:
            name, _, token = a.client_credential.partition("=")
            origin = ("https" if a.scheme in ("grpcs", "wss") else "http") + \
                f"://{a.host}:{port[a.scheme]}"
            policy = os.path.join(tempfile.mkdtemp(prefix="relay-pair-"), "relay.policy")
            with open(policy, "w", encoding="utf-8") as f:
                f.write(f"allow {origin}\ncredential {name} {origin}\n")
            env["RELAY_PAIR_CREDENTIAL"] = token
            cred_args = ["--net-policy", policy, "--credential-env",
                         f"{name}=RELAY_PAIR_CREDENTIAL", "--relay-credential", name]
        if a.client_net_asgi:
            # The program logs where it serves just after it lets the relay listen.
            deadline = time.monotonic() + 30
            while "asgi" not in port and time.monotonic() < deadline and relay.poll() is None:
                time.sleep(0.05)
            if "asgi" not in port:
                print("relay_pair: the relay's program served no ASGI app", file=sys.stderr)
                return 1
            cred_args += ["--net-allow", port["asgi"]]
        peer = None
        peer_lines = []
        peer_reader = None
        if a.peer_arg:
            peer_env = dict(env)
            for kv in a.peer_env:
                name, _, value = kv.partition("=")
                peer_env[name] = value.replace("{url}", url)
            peer = subprocess.Popen([a.client, a.client_command, "--relay", url, *cred_args,
                                     *[x.replace("{url}", url) for x in a.peer_arg]],
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                    encoding="utf-8", errors="replace", env=peer_env)
            # Read as it writes: a full pipe would stop the peer while the client runs.
            peer_reader = threading.Thread(target=lambda: peer_lines.extend(peer.stdout),
                                           daemon=True)
            peer_reader.start()
        deadline = time.monotonic() + a.timeout
        overran = []  # the clients stopped at --timeout
        try:
            client = subprocess.run([a.client, a.client_command, *relay_args, *cred_args,
                                     *[x.replace("{url}", url) for x in a.client_arg], *doc_args],
                                    capture_output=True, text=True, encoding="utf-8",
                                    errors="replace", timeout=a.timeout, env=env)
        except subprocess.TimeoutExpired as e:
            # run() has stopped it; what it wrote is on the exception (as bytes, on POSIX).
            def text(b):
                return b.decode("utf-8", "replace") if isinstance(b, bytes) else (b or "")
            client = subprocess.CompletedProcess(e.cmd, None, text(e.stdout), text(e.stderr))
            overran.append("client")
        print(f"--- client ({url}): exit {client.returncode}")
        print(client.stdout + client.stderr)
        peer_out = ""
        if peer is not None:
            try:
                peer.wait(timeout=max(0.0, deadline - time.monotonic()))
            except subprocess.TimeoutExpired:
                peer.kill()
                peer.wait()
                overran.append("peer")
            peer_reader.join(10)
            peer_out = "".join(peer_lines)
            print(f"--- peer ({url}): exit {peer.returncode}")
            print(peer_out)
        for who in overran:
            print(f"relay_pair: the {who} still ran after {a.timeout:g} s; it was stopped",
                  file=sys.stderr)
        if overran:
            relay.kill()  # a stopped client never said its bye
        if a.client_only:
            relay.kill()
            relay.wait(30)
            reader.join(5)
            print("--- relay")
            print("".join(lines))
            status = 0 if client.returncode == a.client_status else 1
            if status and "client" not in overran:
                print(f"relay_pair: the client exited {client.returncode}, expected "
                      f"{a.client_status}", file=sys.stderr)
            for regex in a.client_expect:
                if not re.search(regex, client.stdout + client.stderr):
                    print(f"relay_pair: the client's output does not match: {regex}",
                          file=sys.stderr)
                    status = 1
            if peer is not None:
                if peer.returncode != 0:
                    if "peer" not in overran:
                        print(f"relay_pair: the peer exited {peer.returncode}", file=sys.stderr)
                    status = 1
                for regex in a.peer_expect:
                    if not re.search(regex, peer_out):
                        print(f"relay_pair: the peer's output does not match: {regex}",
                              file=sys.stderr)
                        status = 1
                for regex in a.same:
                    mine = re.search(regex, client.stdout + client.stderr)
                    theirs = re.search(regex, peer_out)
                    if not mine or not theirs or mine.group(1) != theirs.group(1):
                        print(f"relay_pair: the two clients differ on {regex}: "
                              f"{mine and mine.group(1)!r} and {theirs and theirs.group(1)!r}",
                              file=sys.stderr)
                        status = 1
            for regex in a.expect:
                if not re.search(regex, "".join(lines)):
                    print(f"relay_pair: the relay's output does not match: {regex}",
                          file=sys.stderr)
                    status = 1
            if status == 0:
                print("relay_pair: ok")
            return status
        try:
            relay.wait(30)
        except subprocess.TimeoutExpired:
            print("relay_pair: the relay did not stop after the client's bye", file=sys.stderr)
            return 1
        reader.join(5)
        out = "".join(lines)
        print(f"--- relay: exit {relay.returncode}")
        print(out)
        status = 0 if client.returncode == 0 and relay.returncode == 0 else 1
        if peer is not None and peer.returncode != 0:
            status = 1
        for regex in a.expect:
            if not re.search(regex, out):
                print(f"relay_pair: the relay's output does not match: {regex}", file=sys.stderr)
                status = 1
        if status == 0:
            print("relay_pair: ok")
        return status
    finally:
        if relay.poll() is None:
            relay.kill()
            time.sleep(0.2)
        if "peer" in locals() and peer is not None and peer.poll() is None:
            peer.kill()


def start_wss_proxy(cert: str, key: str, path: str, backend: int) -> int:
    """Start the --scheme wss proxy on its own thread; its port."""
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, key)
    ctx.set_alpn_protocols(["h2", "http/1.1"])
    started = threading.Event()
    bound = {}

    async def pump(reader, writer):
        try:
            while True:
                data = await reader.read(65536)
                if not data:
                    break
                writer.write(data)
                await writer.drain()
        except (ConnectionError, OSError):
            pass
        finally:
            writer.close()

    async def serve(reader, writer):
        try:
            if writer.get_extra_info("ssl_object").selected_alpn_protocol() == "h2":
                print("relay_pair: wss proxy: the client chose h2, not http/1.1", flush=True)
                writer.close()
                return
            head = await reader.readuntil(b"\r\n\r\n")
            first = head.split(b"\r\n", 1)[0].decode("latin-1")
            print(f"relay_pair: wss proxy: {first}", flush=True)
            parts = first.split(" ")
            if len(parts) != 3 or parts[1] != path:
                writer.write(b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n"
                             b"Connection: close\r\n\r\n")
                await writer.drain()
                writer.close()
                return
            up_reader, up_writer = await asyncio.open_connection("127.0.0.1", backend)
            up_writer.write(head)
            await up_writer.drain()
            await asyncio.gather(pump(reader, up_writer), pump(up_reader, writer))
        except (asyncio.IncompleteReadError, ConnectionError, OSError, ssl.SSLError):
            writer.close()

    async def main():
        server = await asyncio.start_server(serve, "127.0.0.1", 0, ssl=ctx)
        bound["port"] = server.sockets[0].getsockname()[1]
        started.set()
        async with server:
            await server.serve_forever()

    threading.Thread(target=lambda: asyncio.run(main()), daemon=True).start()
    if not started.wait(30):
        raise RuntimeError("relay_pair: the wss proxy did not start")
    return bound["port"]


if __name__ == "__main__":
    sys.exit(main())
