"""arisrv replaces its gRPC planes' certificate and key while it serves (--tls-cert, --tls-key), the
arisrv_tls_reload and arisrvx_tls_reload ctests (src/arisrv/CMakeLists.txt):

    python tls_reload.py --relay ARISRV --client ARISRV_TLS_RELOAD_CLIENT --tls TESTS/tls
                         --call-keys TESTS/call_keys.json [--ws]

tests/tls has two pairs: localhost.pem (CA ca.pem, to 2126-10-17) and localhost2.pem (CA ca2.pem,
to 2125-07-19). Each step writes the pair the relay does not hold, or breaks it, so every step
changes something on every platform.

First a relay with --tls-cert alone (no --call-keys), the usual deployment: SIGHUP after its
files are replaced reloads them.

Then the relay with --call-keys too, on the first pair. Two native clients join over grpcs://
trusting ca.pem alone and stay joined throughout (the client's `hold`). In turn:

  1. SIGHUP after the files are replaced with the other pair: the relay says so, naming its
     expiry, and reloads --call-keys too. A new handshake on the state and the media plane gets
     the new certificate. A new client trusting the new CA joins, and one trusting the old CA
     alone is refused;
  2. the other pair written with no signal: the relay takes it once two of its checks of the
     files (each 10 s) see them the same;
  3. a key that is not the certificate's written, with no signal, then SIGHUP: each time the
     relay says why and keeps the pair it serves;
  4. the certificate cut short, with no signal: the same;
  5. the certificate written whole: that pair is taken;
  6. the key removed, then written back: the relay cannot read it and keeps its pair, then finds
     the pair it holds again (unchanged).

Where there is no SIGHUP (Windows), the SIGHUP steps are left out, and step 2's checks of who
joins run there instead. After each step the two joined clients still reach each other, and
every new handshake gets the certificate expected. It passes when every check holds and the
relays stop cleanly. Exit 77 skips (a build that does not check a pair, which has no OpenSSL).
"""

import argparse
import os
import re
import shutil
import signal
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time

FIRST_EXPIRY = "2126-10-17"   # tests/tls/localhost.pem
SECOND_EXPIRY = "2125-07-19"  # tests/tls/localhost2.pem
CHECK_WAIT = 40  # s: the relay checks the files each 10 s, and takes a change two checks see


def served_der(port: int) -> bytes:
    """The certificate a new TLS handshake on PORT gets (as a gRPC client's would, offering h2)."""
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    ctx.set_alpn_protocols(["h2"])
    with socket.create_connection(("127.0.0.1", port), timeout=10) as raw:
        with ctx.wrap_socket(raw, server_hostname="localhost") as s:
            return s.getpeercert(binary_form=True)


def pem_der(path: str) -> bytes:
    with open(path, encoding="ascii") as f:
        return ssl.PEM_cert_to_DER_cert(f.read())


def replace(path: str, data: bytes) -> None:
    """Write PATH at once (a new file renamed over it), its time moved on so a check sees it change
    even where file times are coarse."""
    replace.step = getattr(replace, "step", 0) + 1
    tmp = path + ".new"
    with open(tmp, "wb") as f:
        f.write(data)
    t = time.time() + 2 * replace.step
    os.utime(tmp, (t, t))
    for _ in range(100):
        try:
            os.replace(tmp, path)
            return
        except PermissionError:  # Windows, while the relay has it open
            time.sleep(0.05)
    os.replace(tmp, path)


def read(path: str) -> bytes:
    with open(path, "rb") as f:
        return f.read()


class Relay:
    def __init__(self, argv):
        self.proc = subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                     text=True, encoding="utf-8", errors="replace")
        self.lines = []
        self.lock = threading.Lock()
        self.ports = {}
        self.serving = threading.Event()
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self):
        for line in self.proc.stdout:
            with self.lock:
                self.lines.append(line)
            m = re.search(r"relay up .*\| state=\S+?:(\d+) \| media=\S+?:(\d+)", line)
            if m:
                self.ports["state"], self.ports["media"] = int(m.group(1)), int(m.group(2))
            if "serving room '" in line:
                self.serving.set()
        self.serving.set()

    def mark(self) -> int:
        with self.lock:
            return len(self.lines)

    def wait_for(self, pattern: str, since: int, timeout: float) -> str:
        """The first line after SINCE matching PATTERN, waited for; "" if none came."""
        deadline = time.time() + timeout
        while True:
            with self.lock:
                for line in self.lines[since:]:
                    if re.search(pattern, line):
                        return line
            if time.time() >= deadline:
                return ""
            time.sleep(0.05)

    def stop(self) -> int:
        self.proc.send_signal(signal.SIGTERM if hasattr(signal, "SIGTERM") else signal.SIGINT)
        try:
            status = self.proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            status = self.proc.wait()
        self.reader.join(timeout=5)
        return status


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--relay", required=True)
    ap.add_argument("--client", required=True)
    ap.add_argument("--tls", required=True, help="tests/tls: the two pairs and their CAs")
    ap.add_argument("--call-keys", required=True, help="a call key set (tests/call_keys.json)")
    ap.add_argument("--ws", action="store_true", help="the relay has a WebSocket listener")
    a = ap.parse_args()

    for flag, path in (("--relay", a.relay), ("--client", a.client)):
        if not os.path.isfile(path):
            print(f"tls_reload: FAILED: {flag} {path} does not exist (is it built? the "
                  "arisrv_tls_reload_client target)")
            return 1
    if subprocess.run([a.client, "available"]).returncode == 77:
        print("tls_reload: skipped: this build does not check a certificate and key (no OpenSSL)")
        return 77
    tls = lambda name: os.path.join(a.tls, name)  # noqa: E731
    pairs = {
        "first": {"cert": read(tls("localhost.pem")), "key": read(tls("localhost.key")),
                  "der": pem_der(tls("localhost.pem")), "expiry": FIRST_EXPIRY, "ca": "ca.pem"},
        "second": {"cert": read(tls("localhost2.pem")), "key": read(tls("localhost2.key")),
                   "der": pem_der(tls("localhost2.pem")), "expiry": SECOND_EXPIRY,
                   "ca": "ca2.pem"},
    }
    hup = hasattr(signal, "SIGHUP")
    failures = []

    def check(ok: bool, what: str) -> None:
        print(f"tls_reload: {'ok' if ok else 'FAILED'}: {what}")
        sys.stdout.flush()
        if not ok:
            failures.append(what)

    def relay_argv(cert, key, extra):
        return ([a.relay, "--room", "ctest", "--state-listen", "127.0.0.1:0",
                 "--media-listen", "127.0.0.1:0", "--tls-cert", cert, "--tls-key", key]
                + extra + (["--ws-listen", "127.0.0.1:0"] if a.ws else []))

    def stopped(relay, what: str) -> None:
        status = relay.stop()
        print(f"---- relay ({what}) ----")
        print("".join(relay.lines))
        # Windows has no SIGTERM to send: send_signal terminates the process, which exits 1.
        check(os.name == "nt" or status == 0, f"the relay ({what}) stops cleanly (it exited {status})")

    # A relay with --tls-cert alone.
    if hup:
        with tempfile.TemporaryDirectory() as d:
            cert, key = os.path.join(d, "cert.pem"), os.path.join(d, "key.pem")
            replace(cert, pairs["first"]["cert"])
            replace(key, pairs["first"]["key"])
            relay = Relay(relay_argv(cert, key, []))
            try:
                if not relay.serving.wait(60) or "state" not in relay.ports:
                    check(False, "the relay with --tls-cert alone comes up")
                else:
                    since = relay.mark()
                    replace(cert, pairs["second"]["cert"])
                    replace(key, pairs["second"]["key"])
                    relay.proc.send_signal(signal.SIGHUP)
                    check(bool(relay.wait_for(rf"\[arisrv\] tls: SIGHUP: --tls-cert reloaded "
                                              rf"\(notAfter {SECOND_EXPIRY}\)", since, 10)),
                          "a relay with --tls-cert alone takes SIGHUP and reloads")
                    check(served_der(relay.ports["state"]) == pairs["second"]["der"],
                          "its new handshakes get the new certificate")
            finally:
                stopped(relay, "--tls-cert alone")

    with tempfile.TemporaryDirectory() as d:
        cert, key, keys = (os.path.join(d, n) for n in ("cert.pem", "key.pem", "keys.json"))
        held = "first"
        replace(cert, pairs[held]["cert"])
        replace(key, pairs[held]["key"])
        shutil.copyfile(a.call_keys, keys)
        relay = Relay(relay_argv(cert, key, ["--call-keys", keys,
                                             "--call-issuer", "https://txwtf.test",
                                             "--call-audience", "wss://relay.test/tls"]))
        hold = None
        try:
            if not relay.serving.wait(60) or "state" not in relay.ports:
                check(False, "the relay comes up")
                return 1
            state, media = relay.ports["state"], relay.ports["media"]
            addr = f"localhost:{state}"
            check(bool(relay.wait_for(rf"gRPC planes over TLS \(--tls-cert \S+, notAfter "
                                      rf"{FIRST_EXPIRY}\)", 0, 1)),
                  "the relay names the certificate's expiry as it starts")

            def other() -> str:
                return "second" if held == "first" else "first"

            def serves(name: str, what: str) -> None:
                der = pairs[name]["der"]
                check(served_der(state) == der and served_der(media) == der,
                      f"a new handshake on both planes gets {what} ({name})")

            def joins(ca: str) -> bool:
                return subprocess.run([a.client, "join", addr, tls(ca)],
                                      timeout=30).returncode == 0

            def who_joins() -> None:
                check(joins(pairs[held]["ca"]), f"a new client trusting {pairs[held]['ca']} joins")
                check(not joins(pairs[other()]["ca"]),
                      f"a new client trusting {pairs[other()]['ca']} alone is refused")

            def logged(pattern: str, since: int, timeout: float, what: str) -> None:
                check(bool(relay.wait_for(pattern, since, timeout)), what)

            def reloaded(why: str, name: str) -> str:
                return (rf"\[arisrv\] tls: {why}: --tls-cert reloaded "
                        rf"\(notAfter {pairs[name]['expiry']}\)")

            def refused(why: str, reason: str) -> str:
                return (rf"\[arisrv\] tls: {why}: --tls-cert and --tls-key not taken \({reason}"
                        rf".*\); the pair in use stays \(notAfter {pairs[held]['expiry']}\)")

            serves(held, "the certificate it started with")
            hold = subprocess.Popen([a.client, "hold", addr, tls("ca.pem")],
                                    stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, text=True, encoding="utf-8",
                                    errors="replace", bufsize=1)
            joined = hold.stdout.readline()
            check("tls_reload: joined" in joined, "two clients trusting ca.pem join and stay")
            if "joined" not in joined:
                return 1
            step = [0]

            def links_kept() -> None:
                step[0] += 1
                hold.stdin.write(f"v{step[0]}\n")
                hold.stdin.flush()
                answer = hold.stdout.readline()
                check(f"link ok v{step[0]}" in answer,
                      "the clients joined before still reach each other")

            # 1. SIGHUP after the files are replaced.
            if hup:
                since = relay.mark()
                replace(cert, pairs[other()]["cert"])
                replace(key, pairs[other()]["key"])
                relay.proc.send_signal(signal.SIGHUP)
                logged(reloaded("SIGHUP", other()), since, 10,
                       "SIGHUP reloads the pair and names its expiry")
                logged(r"\[arisrv\] calls: SIGHUP: 1 key\(s\) from", since, 10,
                       "the same SIGHUP reloads --call-keys")
                held = other()
                serves(held, "the new certificate")
                who_joins()
                links_kept()

            # 2. A file change, no signal: the pair the relay does not hold.
            since = relay.mark()
            replace(cert, pairs[other()]["cert"])
            replace(key, pairs[other()]["key"])
            logged(reloaded("the file changed", other()), since, CHECK_WAIT,
                   "a change to the files reloads the pair with no signal")
            held = other()
            serves(held, "the new certificate")
            if not hup:
                who_joins()
            links_kept()

            # 3. A key that is not the certificate's: written, then SIGHUP.
            since = relay.mark()
            replace(key, pairs[other()]["key"])
            logged(refused("the file changed", "the key is not the certificate's"), since,
                   CHECK_WAIT, "a key that is not the certificate's is refused, saying why")
            serves(held, "the certificate in use still")
            if hup:
                since = relay.mark()
                relay.proc.send_signal(signal.SIGHUP)
                logged(refused("SIGHUP", "the key is not the certificate's"), since, 10,
                       "SIGHUP refuses it too, saying why")
                serves(held, "the certificate in use still")
            links_kept()

            # 4. The certificate cut short (its key is already the other pair's).
            since = relay.mark()
            replace(cert, pairs[other()]["cert"][:len(pairs[other()]["cert"]) // 2])
            logged(refused("the file changed", "the certificate does not parse"), since,
                   CHECK_WAIT, "a certificate cut short is refused, saying why")
            serves(held, "the certificate in use still")
            links_kept()

            # 5. The certificate written whole: the pair now loads.
            since = relay.mark()
            replace(cert, pairs[other()]["cert"])
            logged(reloaded("the file changed", other()), since, CHECK_WAIT,
                   "the certificate written whole is taken")
            held = other()
            serves(held, "the new certificate")
            links_kept()

            # 6. The key removed, then written back.
            since = relay.mark()
            os.remove(key)
            logged(refused("the file changed", "cannot read '"), since, CHECK_WAIT,
                   "a key that cannot be read is refused, saying why")
            serves(held, "the certificate in use still")
            since = relay.mark()
            replace(key, pairs[held]["key"])
            logged(rf"\[arisrv\] tls: the file changed: --tls-cert unchanged "
                   rf"\(notAfter {pairs[held]['expiry']}\)", since, CHECK_WAIT,
                   "the key written back is read again: the pair held, unchanged")
            serves(held, "the certificate in use still")
            links_kept()
        finally:
            if hold:
                try:
                    rest, _ = hold.communicate(timeout=30)  # ends its stdin: it exits
                except (subprocess.TimeoutExpired, OSError, ValueError):
                    hold.kill()
                    rest, _ = hold.communicate()
                if rest:
                    print(rest, end="")
                check(hold.returncode == 0, "the joined clients end cleanly")
            stopped(relay, "--tls-cert and --call-keys")

    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
