"""Call rooms end to end through stock arisrv (docs/roadmap/ARIADNE_CALLS.md §2, CR1), the
arisrv_calls ctest (src/arisrv/CMakeLists.txt):

    python calls_e2e.py --relay ARISRV --client ARISRV_CALLS_E2E

The client writes a test TX.WTF key set (`keys DIR`); the relay starts on ephemeral loopback ports
with --call-keys, a one-second --call-grace-s and an rcon password; once it serves its room the
client runs its checks against it (`run DIR GRPC WS RCON`), minting each member's token. Then the
relay is sent SIGHUP, which reloads the keys, and stopped. It passes when the client exits 0, the
relay stops cleanly, its log has each line below, and it never logged a token. Exit 77 skips (a
build without device keys).
"""

import argparse
import os
import re
import signal
import subprocess
import sys
import tempfile
import threading
import time

EXPECT = [
    r"calls: on \| 1 key\(s\) from \S+keys\.json \| issuer https://txwtf\.test",
    r"call e2e1: 41 joined as A1",
    r"call e2e1: guest:42 joined as A2 \(a guest\)",
    r"call e2e2: 51 joined as B1: 1 of 8, the room made",
    r"call e2e1: 60 refused \(expired\) over ws",
    r"call e2e1: 61 \(unverified\) refused \(refused\) over grpc .*signature",
    r"call e2e1: guest:42 \(A2\) left",
    r"call room call-e2e2 dropped",
]
# The driver empties the key file before SIGHUP: an empty set is taken, refusing every token.
EXPECT_HUP = r"calls: SIGHUP: 0 key\(s\) from"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--relay", required=True)
    ap.add_argument("--client", required=True)
    a = ap.parse_args()

    with tempfile.TemporaryDirectory() as d:
        made = subprocess.run([a.client, "keys", d])
        if made.returncode == 77:
            print("calls_e2e: skipped: no device keys in this build")
            return 77
        if made.returncode != 0:
            print(f"calls_e2e: the client could not write the keys ({made.returncode})")
            return 1
        rcon = "e2e-rcon-password"
        with open(os.path.join(d, "rcon.txt"), "w") as f:
            f.write(rcon + "\n")
        relay = subprocess.Popen(
            [a.relay, "--room", "ctest", "--state-listen", "127.0.0.1:0",
             "--media-listen", "127.0.0.1:0", "--ws-listen", "127.0.0.1:0",
             "--call-keys", os.path.join(d, "keys.json"),
             "--call-issuer", "https://txwtf.test",
             "--call-audience", "wss://relay.test/e2e",
             "--call-grace-s", "1",
             "--rcon-password-file", os.path.join(d, "rcon.txt")],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8",
            errors="replace")
        lines = []
        port = {}
        serving = threading.Event()

        def read():
            for line in relay.stdout:
                lines.append(line)
                m = re.search(r"relay up .*\| state=\S+?:(\d+) ", line)
                if m:
                    port["grpc"] = m.group(1)
                m = re.search(r"websocket \(browser\) clients: ws=\S+?:(\d+)", line)
                if m:
                    port["ws"] = m.group(1)
                if "serving room '" in line:
                    serving.set()
            serving.set()

        reader = threading.Thread(target=read, daemon=True)
        reader.start()
        status = 1
        try:
            if not serving.wait(60) or "grpc" not in port or "ws" not in port:
                print("calls_e2e: the relay did not come up")
            else:
                client = subprocess.run(
                    [a.client, "run", d, f"127.0.0.1:{port['grpc']}",
                     f"127.0.0.1:{port['ws']}", rcon],
                    timeout=100)
                status = client.returncode
                if hasattr(signal, "SIGHUP"):
                    with open(os.path.join(d, "keys.json"), "w") as f:
                        f.write('{"keys":[]}\n')
                    relay.send_signal(signal.SIGHUP)
                    deadline = time.time() + 5
                    while time.time() < deadline and not any(
                            re.search(EXPECT_HUP, x) for x in lines):
                        time.sleep(0.05)
        finally:
            relay.send_signal(signal.SIGTERM if hasattr(signal, "SIGTERM") else signal.SIGINT)
            try:
                relay_status = relay.wait(timeout=30)
            except subprocess.TimeoutExpired:
                relay.kill()
                relay_status = relay.wait()
            reader.join(timeout=5)

        out = "".join(lines)
        print("---- relay ----")
        print(out)
        missing = [e for e in EXPECT if not re.search(e, out)]
        if hasattr(signal, "SIGHUP") and not re.search(EXPECT_HUP, out):
            missing.append(EXPECT_HUP)
        for e in missing:
            print(f"calls_e2e: the relay's log has no line matching {e!r}")
        # Every JWT starts with a base64url JSON object's '{"': the relay must never log one.
        leaked = "eyJ" in out
        if leaked:
            print("calls_e2e: the relay logged a token")
        # Windows has no SIGTERM to send: send_signal terminates the process, which exits 1.
        if os.name == "nt":
            relay_status = 0
        if relay_status != 0:
            print(f"calls_e2e: the relay exited {relay_status}")
        if status != 0:
            print(f"calls_e2e: the client exited {status}")
        return 0 if status == 0 and not missing and not leaked and relay_status == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
