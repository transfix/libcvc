"""pycvc's cvc::net HTTP client (inc/cvc/net/http_client.h) against servers in this process:
  * HttpRequest (keywords, the C++ defaults, a bytes or str body) and HttpResponse (status, a bytes
    body, header lines, header(), canonical_url);
  * http_send(app, req): GET, POST with a binary body and headers, a 404 (a reply, not a failure),
    redirects followed or not, the timeout, max_bytes;
  * the GIL is released during a request: the servers are Python threads of this process;
  * NetPolicy: http_send(app, req, policy) refuses an origin the policy does not allow; parse
    errors are ValueError;
  * TLS with a CA of the test's own (src/arisrv/tests/tls): refused by the default client, which
    trusts the system's roots, and answered through make_http_client(HttpClientOptions(ca_pem)).
"""

import http.server
import os
import ssl
import sys
import threading
import time
from pathlib import Path

import pycvc

checks = 0


def check(cond, what):
    global checks
    if not cond:
        raise AssertionError(what)
    checks += 1


if not pycvc.have_http_backend():
    print("SKIP test_pycvc_http: this build has no HTTP backend")
    sys.exit(0)

BODY = b"hello\x00\xff world"


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def reply(self, status, body, headers=()):
        self.send_response(status)
        for k, v in headers:
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/hello":
            self.reply(200, BODY, [("X-Test", "yes"), ("Content-Type", "application/octet-stream")])
        elif self.path == "/missing":
            self.reply(404, b"no")
        elif self.path == "/redirect":
            self.reply(302, b"", [("Location", "/hello")])
        elif self.path == "/slow":
            time.sleep(3)
            self.reply(200, b"late")
        elif self.path == "/agent":
            self.reply(200, self.headers.get("User-Agent", "").encode())
        else:
            self.reply(400, b"?")

    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0"))
        got = self.rfile.read(n)
        self.reply(200, self.command.encode() + b" " + self.headers.get("X-Kind", "").encode()
                   + b" " + got)


def serve(context=None):
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    if context is not None:
        server.socket = context.wrap_socket(server.socket, server_side=True)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


app = pycvc.make_app()

# ── the structs ────────────────────────────────────────────────────────────────────────────────
req = pycvc.HttpRequest()
check(req.method == "" and req.headers == () and req.body == b"" and req.follow_redirects
      and req.max_bytes == 64 * 1024 * 1024 and req.connect_timeout_secs == 10
      and req.timeout_secs == 30 and req.max_redirects == 5 and req.user_agent == "cvc-net/1",
      "HttpRequest's defaults are C++'s")
req = pycvc.HttpRequest(url="http://x/", method="PUT", headers=["A: 1"], body="text")
check(req.method == "PUT" and req.headers == ("A: 1",) and req.body == b"text",
      "keywords; a str body is UTF-8")
try:
    pycvc.HttpRequest(uri="x")
    check(False, "an unknown keyword is refused")
except TypeError:
    check(True, "an unknown keyword is refused")
check(pycvc.http_client(app).is_real(), "the app's client is a real transport")

# ── plain HTTP ────────────────────────────────────────────────────────────────────────────────
plain = serve()
base = f"http://127.0.0.1:{plain.server_address[1]}"
r = pycvc.http_send(app, pycvc.HttpRequest(url=base + "/hello"))
check(isinstance(r, pycvc.HttpResponse) and r.ok and r.status == 200 and r.body == BODY
      and r.error == "", f"GET: {r!r}")
check(r.header("x-test") == "yes" and any(h.lower().startswith("x-test:") for h in r.headers)
      and r.canonical_url == base + "/hello", f"headers and canonical_url: {r.headers}")
r = pycvc.http_send(app, pycvc.HttpRequest(url=base + "/echo", method="POST",
                                           headers=["X-Kind: probe"], body=b"\x00\x01\xfe"))
check(r.ok and r.status == 200 and r.body == b"POST probe \x00\x01\xfe", f"POST: {r.body!r}")
r = pycvc.http_send(app, pycvc.HttpRequest(url=base + "/missing"))
check(r.ok and r.status == 404 and r.body == b"no", "a 404 is a reply: ok, with its status")
r = pycvc.http_send(app, pycvc.HttpRequest(url=base + "/redirect"))
check(r.ok and r.status == 200 and r.body == BODY and r.canonical_url == base + "/hello",
      "a redirect followed")
r = pycvc.http_send(app, pycvc.HttpRequest(url=base + "/redirect", follow_redirects=False))
check(r.ok and r.status == 302 and r.header("Location") == "/hello", "a redirect not followed")
r = pycvc.http_send(app, pycvc.HttpRequest(url=base + "/agent", user_agent="kti-collector/1"))
check(r.body == b"kti-collector/1", "user_agent")
r = pycvc.http_send(app, pycvc.HttpRequest(url=base + "/hello", max_bytes=3))
check(not r.ok and r.error and r.body == b"", f"past max_bytes: {r.error!r}")

# The GIL: while a request waits on the slow handler, another Python thread keeps running.
ticks = [0]
done = threading.Event()


def ticker():
    while not done.is_set():
        ticks[0] += 1
        time.sleep(0.001)


th = threading.Thread(target=ticker)
th.start()
t0 = time.monotonic()
r = pycvc.http_send(app, pycvc.HttpRequest(url=base + "/slow", timeout_secs=1))
elapsed = time.monotonic() - t0
done.set()
th.join()
check(not r.ok and r.status == 0 and r.error and elapsed < 2.9,
      f"the timeout ends it ({elapsed:.2f} s): {r.error!r}")
check(ticks[0] > 100, f"another thread ran meanwhile ({ticks[0]} ticks)")

# ── NetPolicy ─────────────────────────────────────────────────────────────────────────────────
policy = pycvc.NetPolicy(f"allow {base}\n# a comment\n")
check(policy.allowed() == (base,) and policy.allows_url(base + "/hello")
      and not policy.allows_url("http://127.0.0.2:1/") and not policy.allows_any_https(),
      f"a policy from text: {policy.allowed()}")
r = pycvc.http_send(app, pycvc.HttpRequest(url=base + "/hello"), policy)
check(r.ok and r.body == BODY, "an allowed origin")
r = pycvc.http_send(app, pycvc.HttpRequest(url=base + "/hello"), pycvc.NetPolicy())
check(not r.ok and r.status == 0 and "127.0.0.1" in r.error,
      f"an empty policy allows nothing: {r.error!r}")
p2 = pycvc.NetPolicy()
p2.allow("https://tx.wtf")
check(p2.allowed() == ("https://tx.wtf",) and p2.allows_request("https://tx.wtf/x"), "allow(spec)")
for bad in (lambda: pycvc.NetPolicy("allow nonsense"), lambda: p2.allow("ftp://x")):
    try:
        bad()
        check(False, "a policy that does not parse")
    except ValueError as e:
        check(str(e), f"ValueError: {e}")
plain.shutdown()

# ── TLS with a CA of the test's own ─────────────────────────────────────────────────────────
tls_dir = Path(os.environ.get("CVC_TEST_TLS_DIR",
                              Path(__file__).resolve().parents[2] / "src/arisrv/tests/tls"))
if not (tls_dir / "ca.pem").is_file():
    print(f"SKIP TLS: no test certificates at {tls_dir}")
else:
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(tls_dir / "localhost.pem", tls_dir / "localhost.key")
    secure = serve(ctx)
    url = f"https://127.0.0.1:{secure.server_address[1]}/hello"
    r = pycvc.http_send(app, pycvc.HttpRequest(url=url))
    check(not r.ok and r.status == 0 and r.error,
          f"the default client does not trust the test CA: {r.error!r}")
    try:
        client = pycvc.make_http_client(
            pycvc.HttpClientOptions(ca_pem=(tls_dir / "ca.pem").read_text()))
    except RuntimeError as e:
        client = None
        print(f"SKIP TLS with a custom CA: {e}")
    if client is not None:
        check(client.is_real(), "make_http_client: a real client")
        r = pycvc.http_send(client, pycvc.HttpRequest(url=url))
        check(r.ok and r.status == 200 and r.body == BODY, f"one that trusts it: {r!r}")
        r = client.send(pycvc.HttpRequest(url=url))
        check(r.ok and r.body == BODY, "HttpClient.send")
        r = pycvc.http_send(client, pycvc.HttpRequest(url=url),
                            pycvc.NetPolicy(f"allow https://127.0.0.1:{secure.server_address[1]}"))
        check(r.ok and r.body == BODY, "and checked against a policy")
    secure.shutdown()

print(f"ok test_pycvc_http ({checks} checks)")
