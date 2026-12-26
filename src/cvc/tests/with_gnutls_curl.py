"""Run a test binary with the system's GnuTLS libcurl in place of the build's (Linux):

    python with_gnutls_curl.py [--require] BINARY [ARG ...]

A TLS backend that can't take a CA from memory refuses CURLOPT_CAINFO_BLOB, as the GnuTLS libcurl
of Ubuntu 24.04 (8.5; git's, libcurl3t64-gnutls) does. A dial or a request with a CA of its own
must then fail, saying why, and never verify against the default roots instead
(transfix/libcvc#2098). The ctests state_transport_ws_gnutls_ca and net_http_client_gnutls_ca run
the cases that check it (src/cvc/tests/CMakeLists.txt).

This finds that libcurl, links it under the name BINARY loads libcurl by (as `ldd` resolves it) in
a temporary directory, puts the directory first on LD_LIBRARY_PATH, checks with `ldd` that BINARY
now loads it, and runs BINARY with CVC_TEST_CURL_CANT_TAKE_CA=1 (the cases skip without it). Its
exit status is BINARY's. A machine with no GnuTLS libcurl prints "no GnuTLS libcurl on this
machine" and exits 0, which the ctests take as a skip; with --require (a build with
CVC_REQUIRE_WSS) it exits 1.
"""

import glob
import os
import re
import subprocess
import sys
import tempfile


def elf_kind(path: str) -> bytes:
    """An ELF file's class and machine (bytes 4 and 18-19), b"" when it is not one."""
    try:
        with open(path, "rb") as f:
            head = f.read(20)
    except OSError:
        return b""
    return head[4:5] + head[18:20] if head[:4] == b"\x7fELF" else b""


def gnutls_curl(binary: str) -> str:
    """The system's GnuTLS libcurl for BINARY's architecture, or "" when there is none."""
    kind = elf_kind(binary)
    for pattern in ("/usr/lib/*-linux-gnu/libcurl-gnutls.so.4", "/lib/*-linux-gnu/libcurl-gnutls.so.4",
                    "/usr/lib64/libcurl-gnutls.so.4", "/usr/lib/libcurl-gnutls.so.4"):
        for path in sorted(glob.glob(pattern)):
            real = os.path.realpath(path)
            if kind and elf_kind(real) == kind:
                return real
    return ""


def curl_name(binary: str, env: dict) -> tuple:
    """The libcurl BINARY loads, as (the name it is asked for, the file it resolves to)."""
    out = subprocess.run(["ldd", binary], capture_output=True, text=True, env=env).stdout
    for line in out.splitlines():
        m = re.match(r"\s*(libcurl[^\s]*)\s+=>\s+(\S+)", line)
        if m:
            return m.group(1), m.group(2)
    return "", ""


def main() -> int:
    argv = sys.argv[1:]
    require = bool(argv) and argv[0] == "--require"
    if require:
        argv = argv[1:]
    if not argv:
        print(__doc__, file=sys.stderr)
        return 2
    binary, args = argv[0], argv[1:]
    gnutls = gnutls_curl(binary)
    if not gnutls:
        if require:
            print("with_gnutls_curl: this run is required (CVC_REQUIRE_WSS) and finds no GnuTLS "
                  "libcurl (Debian and Ubuntu: libcurl3t64-gnutls)", file=sys.stderr)
            return 1
        print("with_gnutls_curl: no GnuTLS libcurl on this machine (Debian and Ubuntu: "
              "libcurl3t64-gnutls)")
        return 0
    name, was = curl_name(binary, os.environ)
    if not name:
        print(f"with_gnutls_curl: {binary} loads no libcurl", file=sys.stderr)
        return 1
    here = tempfile.mkdtemp(prefix="gnutls-curl-")
    os.symlink(gnutls, os.path.join(here, name))
    env = dict(os.environ)
    env["LD_LIBRARY_PATH"] = here + (":" + env["LD_LIBRARY_PATH"]
                                     if env.get("LD_LIBRARY_PATH") else "")
    env["CVC_TEST_CURL_CANT_TAKE_CA"] = "1"
    _, now = curl_name(binary, env)
    if os.path.realpath(now) != gnutls:
        print(f"with_gnutls_curl: {binary} still loads {now} (an RPATH over LD_LIBRARY_PATH?), "
              f"not {gnutls}", file=sys.stderr)
        return 1
    print(f"with_gnutls_curl: {name} is {gnutls} (was {was})", flush=True)
    return subprocess.run([binary, *args], env=env).returncode


if __name__ == "__main__":
    sys.exit(main())
