"""Call rooms end to end through stock arisrv (docs/roadmap/ARIADNE_CALLS.md §2, CR1), the
arisrv_calls ctest (src/arisrv/CMakeLists.txt):

    python calls_e2e.py --relay ARISRV --client ARISRV_CALLS_E2E

The client writes a test TX.WTF key set (`keys DIR`); the relay starts on ephemeral loopback ports
with --call-keys, a one-second --call-grace-s and an rcon password; once it serves its room the
client runs its checks against it (`run DIR GRPC WS RCON`), minting each member's token. Then the
relay is sent SIGHUP, which reloads the keys, and stopped. It passes when the client exits 0, the
relay stops cleanly, its log has each line below, and it never logged a token. Exit 77 skips (a
build without device keys).

    python calls_e2e.py --relay ARISRVX --client ARISRV_CALLS_E2E --program call_stream_hooks.py

runs arisrvx with that program, and the client's byte streams (`streams DIR GRPC WS`) in place of
its checks: the program's hooks must hear of the main room's streams and never of a call room's
(the arisrvx_calls_stream_hooks ctest).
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
# With --arigl, two arigl members of call cr2bcall (CR2b's media on a call link).
EXPECT_ARIGL = [
    r"call cr2bcall: 81 joined as call_",
    r"call cr2bcall: 82 joined as call_",
]
EXPECT_ARI = [
    r"call cr2call1: 77 joined as call_",
    r"call cr2call1: 79 refused \(expired\) over ws",
    r"call cr2call2: 78 joined as call_",
]
# With --program call_stream_hooks.py: its hooks hear the main room's streams, and nothing of the
# call room's (A1 to A2).
EXPECT_PROGRAM = [
    r"call e2e3: 71 joined as A1",
    r"call e2e3: 72 joined as A2",
    r"call_stream_hooks: asked M1 -> M2 'deny-me'",
    r"call_stream_hooks: asked M1 -> M2 'main-ok'",
    r"call_stream_hooks: closed M1 -> M2 done",
]
REJECT_PROGRAM = r"call_stream_hooks: (asked|closed) A[12] "


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--relay", required=True)
    ap.add_argument("--client", required=True)
    ap.add_argument("--ari", help="ari, to run --ari-doc against the relay (CR2's run-time links)")
    ap.add_argument("--ari-doc")
    ap.add_argument("--arigl", help="arigl, to run --arigl-doc as two call members (CR2b)")
    ap.add_argument("--arigl-doc")
    ap.add_argument("--program", help="arisrvx's Python program: the streams run")
    a = ap.parse_args()
    expect = EXPECT_PROGRAM if a.program else EXPECT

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
             "--rcon-password-file", os.path.join(d, "rcon.txt")]
            + (["--python", a.program] if a.program else []),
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
            elif a.program:
                client = subprocess.run(
                    [a.client, "streams", d, f"127.0.0.1:{port['grpc']}",
                     f"127.0.0.1:{port['ws']}"],
                    timeout=100)
                status = client.returncode
                # The program hears a close after the client has seen it: wait for its line.
                deadline = time.time() + 5
                while time.time() < deadline and not any(
                        re.search(EXPECT_PROGRAM[-1], x) for x in lines):
                    time.sleep(0.05)
            else:
                client = subprocess.run(
                    [a.client, "run", d, f"127.0.0.1:{port['grpc']}",
                     f"127.0.0.1:{port['ws']}", rcon],
                    timeout=100)
                status = client.returncode
                if a.ari and status == 0:
                    status = run_ari(a, d, port)
                if a.arigl and status == 0:
                    status = run_arigl(a, d, port)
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
        extra = (EXPECT_ARI if a.ari else []) + (EXPECT_ARIGL if a.arigl else [])
        missing = [e for e in expect + extra if not re.search(e, out)]
        if not a.program and hasattr(signal, "SIGHUP") and not re.search(EXPECT_HUP, out):
            missing.append(EXPECT_HUP)
        for e in missing:
            print(f"calls_e2e: the relay's log has no line matching {e!r}")
        heard = re.findall(REJECT_PROGRAM + ".*", out) if a.program else []
        for h in heard:
            print(f"calls_e2e: the program heard of a call room's stream: {h}")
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
        ok = status == 0 and not missing and not heard and not leaked and relay_status == 0
        return 0 if ok else 1


def run_arigl(a, d, port) -> int:
    """Two arigl members of one call, each with a token minted for its own device's key for the
    URL it dials: n81 on gRPC, in arigl's conference mode on the main room as well, and n82 on the
    WebSocket. Both must print their ok line and exit 0. A third member (calls_e2e.cpp's `third`,
    n83) joins once it can open both members' media, holds, and leaves: it finds every frame the
    relay delivered SFrame-shaped and none in the clear, and the two must print the same safety
    code after it has gone, another than the one they had with it."""
    def tool(*args) -> str:
        return subprocess.run([a.client, *args], capture_output=True, text=True,
                              check=True).stdout.strip()

    members = [
        ("n81", "81", f"grpc://127.0.0.1:{port['grpc']}", "n82", True),
        ("n82", "82", f"ws://127.0.0.1:{port['ws']}", "n81", False),
    ]
    procs = []
    for name, sub, url, peer, conference in members:
        seed = os.urandom(32).hex()
        token = tool("mint", d, seed, url, "cr2bcall", sub)
        # The call component captures the test pattern and a tone where CVC_ARIADNE_SYNTHETIC_CAM
        # is set (call.ari's cam_synthetic): no camera or mic is needed. It is this tree's
        # (cvc://components/call.ari from src/cvc/ariadne), not an installed one.
        components = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                   "..", "..", "cvc", "ariadne"))
        env = dict(os.environ, CVC_DEVICE_KEY=seed, CVC_DEVICE_ID=f"{name}-device",
                   SDL_AUDIODRIVER="dummy", CVC_ARIADNE_SYNTHETIC_CAM="1",
                   CVC_ARIADNE_PATH=components)
        if conference:
            env.update(CVC_ARIADNE_RELAY=url, CVC_ARIADNE_ROOM="ctest", CVC_ARIADNE_NAME=name)
        # The document's own budget and linger end it (call_media_arigl.ari: 200 s and 20 s, in
        # seconds); the frames (4800, 240 s at snapshot's 20 a second) only outlast them.
        args = [a.arigl, "snapshot", "--frames", "4800", "--png", os.path.join(d, name + ".png"),
                a.arigl_doc, "--url", url, "--token", token, "--name", name, "--peer", peer,
                "--keys", keys_json(d), "--issuer", "https://txwtf.test", "--third", "yes"]
        print(f"calls_e2e: arigl {name} on {url}" + (" and the conference" if conference else ""))
        sys.stdout.flush()
        procs.append((name, peer, subprocess.Popen(args, env=env, stdout=subprocess.PIPE,
                                                   stderr=subprocess.STDOUT, text=True,
                                                   encoding="utf-8", errors="replace")))
    third = subprocess.Popen([a.client, "third", d, f"127.0.0.1:{port['grpc']}", "cr2bcall", "6"],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                             encoding="utf-8", errors="replace")
    status = 0
    codes = {}
    for name, peer, p in procs:
        try:
            out, _ = p.communicate(timeout=240)
        except subprocess.TimeoutExpired:
            p.kill()
            out, _ = p.communicate()
            print(f"calls_e2e: arigl {name} still ran after 240 s")
            status = 1
        print(f"---- arigl {name} ----")
        print(out)
        want = f"call_media_arigl {name}: ok, camera and mic from {peer}"
        if p.returncode != 0 or want not in out:
            print(f"calls_e2e: arigl {name} exited {p.returncode}" +
                  ("" if want in out else f", without {want!r}"))
            status = 1
        m = re.search(rf"call_media_arigl {name}: safety ([0-9 ]{{23}}) after a third member came "
                      r"and went \(with it ([0-9 ]{23})\)", out)
        if not m:
            print(f"calls_e2e: arigl {name} printed no safety code after the third member")
            status = 1
        else:
            codes[name] = m.groups()
    try:
        tout, _ = third.communicate(timeout=60)
    except subprocess.TimeoutExpired:
        third.kill()
        tout, _ = third.communicate()
    print("---- third member ----")
    print(tout)
    if third.returncode != 0 or "calls_e2e third: PASSED" not in tout:
        print(f"calls_e2e: the third member exited {third.returncode}")
        status = 1
    if len(codes) == 2:
        (a1, a3), (b1, b3) = codes["n81"], codes["n82"]
        if a1 != b1 or a3 != b3:
            print(f"calls_e2e: the members' safety codes differ: n81 {a1} / {a3}, n82 {b1} / {b3}")
            status = 1
        elif a1 == a3:
            print("calls_e2e: the safety code did not change with a third device")
            status = 1
        else:
            print(f"calls_e2e: both members show safety {a1} (and {a3} with the third)")
    return status


def keys_json(d) -> str:
    """The test TX.WTF key set (calls_e2e.cpp wrote it), as a member's app has it from TX.WTF: a
    call's link needs it for its end-to-end encryption (CR3)."""
    with open(os.path.join(d, "keys.json"), encoding="utf-8") as f:
        return f.read().strip()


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
        "calls.keys": keys_json(d),
        "calls.issuer": "https://txwtf.test",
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
