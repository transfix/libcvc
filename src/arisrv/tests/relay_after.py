"""Run a client before its relay, as the optional relay: ctest does (src/arisrv/CMakeLists.txt,
transfix/libcvc#2031):

    python relay_after.py --relay ARISRV --client ARI --after REGEX
                          [--relay-arg A ...] [--client-arg A ...] [--client-expect REGEX ...]
                          [--timeout SECONDS]

A free loopback port is picked first, and {port} in a --relay-arg is it. The client
(`ARI test --relay grpc://127.0.0.1:PORT ARGS`) starts at once, with nothing listening there.
Once a line of its output matches --after, the relay starts with its args. The run passes when
the client exits 0 after the relay started, and its output matches each --client-expect. The
relay is stopped after the client. --timeout (120) is how long the client may run: one still
running then is stopped, which fails the run. Every output is printed either way.
"""

import argparse
import re
import socket
import subprocess
import sys
import threading


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--relay", required=True)
    ap.add_argument("--client", required=True)
    ap.add_argument("--after", required=True,
                    help="start the relay once a line of the client's output matches this")
    ap.add_argument("--relay-arg", action="append", default=[])
    ap.add_argument("--client-arg", action="append", default=[])
    ap.add_argument("--client-expect", action="append", default=[])
    ap.add_argument("--timeout", type=float, default=120)
    a = ap.parse_args()

    port = free_port()
    url = f"grpc://127.0.0.1:{port}"
    client = subprocess.Popen([a.client, "test", "--relay", url, *a.client_arg],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                              encoding="utf-8", errors="replace")
    client_lines = []
    said = threading.Event()

    def read_client():
        for line in client.stdout:
            client_lines.append(line)
            if re.search(a.after, line):
                said.set()
        said.set()  # it ended: stop waiting

    reader = threading.Thread(target=read_client, daemon=True)
    reader.start()
    relay = None
    relay_lines = []
    status = 1
    try:
        if not said.wait(a.timeout) or client.poll() is not None:
            print(f"relay_after: the client never said {a.after!r} while it ran", file=sys.stderr)
        else:
            relay = subprocess.Popen([a.relay, *[x.replace("{port}", str(port))
                                                 for x in a.relay_arg]],
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                     encoding="utf-8", errors="replace")
            relay_reader = threading.Thread(target=lambda: relay_lines.extend(relay.stdout),
                                            daemon=True)
            relay_reader.start()
            status = 0
        try:
            client.wait(timeout=a.timeout)
        except subprocess.TimeoutExpired:
            client.kill()
            client.wait()
            print(f"relay_after: the client still ran after {a.timeout:g} s; it was stopped",
                  file=sys.stderr)
            status = 1
        reader.join(10)
        out = "".join(client_lines)
        print(f"--- client ({url}): exit {client.returncode}")
        print(out)
        if client.returncode != 0:
            print(f"relay_after: the client exited {client.returncode}", file=sys.stderr)
            status = 1
        for regex in a.client_expect:
            if not re.search(regex, out):
                print(f"relay_after: the client's output does not match: {regex}",
                      file=sys.stderr)
                status = 1
    finally:
        if client.poll() is None:
            client.kill()
        if relay is not None:
            if relay.poll() is None:
                relay.kill()
            relay.wait(30)
            relay_reader.join(5)
            print("--- relay")
            print("".join(relay_lines))
    if status == 0:
        print("relay_after: ok")
    return status


if __name__ == "__main__":
    sys.exit(main())
