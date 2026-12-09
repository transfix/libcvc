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
# With --ari, the run-time links' (CR2): an ari document opens call links itself.
EXPECT_ARI = [
    r"call cr2call1: 77 joined as call_",
    r"call cr2call1: 79 refused \(expired\) over ws",
    r"call cr2call2: 78 joined as call_",
]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--relay", required=True)
    ap.add_argument("--client", required=True)
    ap.add_argument("--ari", help="ari, to run --ari-doc against the relay (CR2's run-time links)")
    ap.add_argument("--ari-doc")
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
                if a.ari and status == 0:
                    status = run_ari(a, d, port)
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
        missing = [e for e in EXPECT + (EXPECT_ARI if a.ari else []) if not re.search(e, out)]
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


def run_ari(a, d, port) -> int:
    """The ari document's tests, as a device whose seed this picks: its call tokens name that
    device's key for the URL it dials (relay-device-key), so they are minted now the port is known."""
    seed = os.urandom(32).hex()
    url = f"ws://127.0.0.1:{port['ws']}"

    def tool(*args) -> str:
        return subprocess.run([a.client, *args], capture_output=True, text=True,
                              check=True).stdout.strip()

    sets = {
        "calls.url": url,
        "calls.dk": tool("device-key", seed, url),
        "calls.token": tool("mint", d, seed, url, "cr2call1", "77"),
        "calls.token2": tool("mint", d, seed, url, "cr2call2", "78"),
        "calls.late": tool("mint", d, seed, url, "cr2call1", "79", "-60"),
        "calls.room": "ctest",
    }
    args = [a.ari, "test", "--tap", "--relay", f"grpc://127.0.0.1:{port['grpc']}", "--relay-room",
            "ctest"]
    for k, v in sets.items():
        args += ["--set", f"{k}={v}"]
    args.append(a.ari_doc)
    env = dict(os.environ, CVC_DEVICE_KEY=seed)
    print("calls_e2e: ari " + a.ari_doc)
    sys.stdout.flush()
    done = subprocess.run(args, env=env, timeout=120)
    if done.returncode != 0:
        print(f"calls_e2e: ari exited {done.returncode}")
    return done.returncode


if __name__ == "__main__":
    sys.exit(main())
