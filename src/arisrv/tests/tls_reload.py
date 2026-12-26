"""arisrv replaces its gRPC planes' certificate and key while it serves (--tls-cert, --tls-key), the
arisrv_tls_reload ctest (src/arisrv/CMakeLists.txt):

    python tls_reload.py --relay ARISRV --client ARISRV_TLS_RELOAD_CLIENT --tls TESTS/tls
                         --call-keys TESTS/call_keys.json [--ws]

The relay starts on ephemeral loopback ports with a copy of tests/tls' first pair (localhost.pem,
CA ca.pem) and --call-keys. Two native clients join over grpcs:// trusting ca.pem alone and stay
joined throughout (the client's `hold`). Then, in turn:

  1. SIGHUP after the files are replaced with the second pair (localhost2.pem, CA ca2.pem): the
     relay says so, naming its expiry, and reloads --call-keys too. A new handshake on the state
     and the media plane gets the new certificate, a new client trusting ca2.pem joins and one
     trusting ca.pem is refused;
  2. the first pair written back with no signal: the relay takes it at its next check of the
     files (each 10 s);
  3. SIGHUP after a key that is not the certificate's is written: the relay says why and keeps
     the pair it serves;
  4. the certificate cut short, with no signal: the same, at the next check;
  5. the certificate written whole: that pair (the second) is taken at the next check.

After each one the two joined clients still reach each other, and every new handshake gets the
certificate expected. SIGHUP's steps are left out where there is no SIGHUP (Windows). It passes
when every check holds and the relay stops cleanly. Exit 77 skips (a build that does not check a
pair, which has no OpenSSL).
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
CHECK_WAIT = 25  # s: the relay checks the files each 10 s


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

    if subprocess.run([a.client, "available"]).returncode == 77:
        print("tls_reload: skipped: this build does not check a certificate and key (no OpenSSL)")
        return 77
    tls = lambda name: os.path.join(a.tls, name)  # noqa: E731
    first = (read(tls("localhost.pem")), read(tls("localhost.key")))
    second = (read(tls("localhost2.pem")), read(tls("localhost2.key")))
    first_der, second_der = pem_der(tls("localhost.pem")), pem_der(tls("localhost2.pem"))
    hup = hasattr(signal, "SIGHUP")
    failures = []

    def check(ok: bool, what: str) -> None:
        print(f"tls_reload: {'ok' if ok else 'FAILED'}: {what}")
        sys.stdout.flush()
        if not ok:
            failures.append(what)

    with tempfile.TemporaryDirectory() as d:
        cert, key, keys = (os.path.join(d, n) for n in ("cert.pem", "key.pem", "keys.json"))
        replace(cert, first[0])
        replace(key, first[1])
        shutil.copyfile(a.call_keys, keys)
        relay = Relay(
            [a.relay, "--room", "ctest", "--state-listen", "127.0.0.1:0",
             "--media-listen", "127.0.0.1:0", "--tls-cert", cert, "--tls-key", key,
             "--call-keys", keys, "--call-issuer", "https://txwtf.test",
             "--call-audience", "wss://relay.test/tls"]
            + (["--ws-listen", "127.0.0.1:0"] if a.ws else []))
        hold = None
        relay_status = 1
        try:
            if not relay.serving.wait(60) or "state" not in relay.ports:
                check(False, "the relay comes up")
                return 1
            state, media = relay.ports["state"], relay.ports["media"]
            addr = f"localhost:{state}"
            check(bool(relay.wait_for(rf"gRPC planes over TLS \(--tls-cert \S+, notAfter "
                                      rf"{FIRST_EXPIRY}\)", 0, 1)),
                  "the relay names the certificate's expiry as it starts")

            def serves(der: bytes, what: str) -> None:
                check(served_der(state) == der and served_der(media) == der,
                      f"a new handshake on both planes gets {what}")

            serves(first_der, "the first certificate")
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

            def joins(ca: str) -> bool:
                return subprocess.run([a.client, "join", addr, tls(ca)],
                                      timeout=30).returncode == 0

            # 1. SIGHUP after the files are replaced.
            if hup:
                since = relay.mark()
                replace(cert, second[0])
                replace(key, second[1])
                relay.proc.send_signal(signal.SIGHUP)
                check(bool(relay.wait_for(rf"\[arisrv\] tls: SIGHUP: --tls-cert reloaded "
                                          rf"\(notAfter {SECOND_EXPIRY}\)", since, 10)),
                      "SIGHUP reloads the pair and names its expiry")
                check(bool(relay.wait_for(r"\[arisrv\] calls: SIGHUP: 1 key\(s\) from", since, 10)),
                      "the same SIGHUP reloads --call-keys")
                serves(second_der, "the second certificate")
                check(joins("ca2.pem"), "a new client trusting ca2.pem joins")
                check(not joins("ca.pem"), "a new client trusting ca.pem alone is refused")
                links_kept()

            # 2. A file change, no signal: the first pair back.
            since = relay.mark()
            replace(cert, first[0])
            replace(key, first[1])
            check(bool(relay.wait_for(rf"\[arisrv\] tls: the file changed: --tls-cert reloaded "
                                      rf"\(notAfter {FIRST_EXPIRY}\)", since, CHECK_WAIT)),
                  "a change to the files reloads the pair with no signal")
            serves(first_der, "the first certificate again")
            links_kept()

            # 3. SIGHUP with a key that is not the certificate's.
            if hup:
                since = relay.mark()
                replace(key, second[1])
                relay.proc.send_signal(signal.SIGHUP)
                check(bool(relay.wait_for(
                    r"\[arisrv\] tls: SIGHUP: --tls-cert and --tls-key not taken \(the key is not "
                    rf"the certificate's.*\); the pair in use stays \(notAfter {FIRST_EXPIRY}\)",
                    since, 10)), "a key that is not the certificate's is refused, saying why")
                serves(first_der, "the certificate in use still")
                links_kept()
            else:
                replace(key, second[1])  # step 4 needs it

            # 4. The certificate cut short, no signal.
            since = relay.mark()
            replace(cert, second[0][:len(second[0]) // 2])
            check(bool(relay.wait_for(
                r"\[arisrv\] tls: the file changed: --tls-cert and --tls-key not taken \(the "
                rf"certificate does not parse.*\); the pair in use stays \(notAfter {FIRST_EXPIRY}\)",
                since, CHECK_WAIT)), "a certificate cut short is refused, saying why")
            serves(first_der, "the certificate in use still")
            links_kept()

            # 5. The certificate written whole: the pair now loads.
            since = relay.mark()
            replace(cert, second[0])
            check(bool(relay.wait_for(rf"\[arisrv\] tls: the file changed: --tls-cert reloaded "
                                      rf"\(notAfter {SECOND_EXPIRY}\)", since, CHECK_WAIT)),
                  "the certificate written whole is taken at the next check")
            serves(second_der, "the second certificate")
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
            relay_status = relay.stop()
            print("---- relay ----")
            print("".join(relay.lines))

    # Windows has no SIGTERM to send: send_signal terminates the process, which exits 1.
    if os.name == "nt":
        relay_status = 0
    check(relay_status == 0, f"the relay stops cleanly (it exited {relay_status})")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
