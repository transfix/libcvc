"""pycvc.ari.Host.close() writes the document's coverage shard (CVC_ARI_COVERAGE), though something
still holds the Host.

A function the document calls holds the Host (Host.function's wrapper is a closure over it), and the
app's programs hold the function. The shard is written when the app goes, and 4.0.19's close() left
the app with the Host: the app outlived close() for as long as anything held the Host, and a
process's last document lost its shard (found by CVC-Lab/GRL-SNAM#253's document runner, which
cleared the closed Host to get it written; ACV-9). close() now lets the app go, so the shard is
there when close() returns.

Each case runs in a child process with a coverage directory of its own (the variable is read once
per app), which ends with os._exit: no teardown at exit writes what close() did not.
"""

import glob
import os
import subprocess
import sys
import tempfile

DOC = """meta: { name: close writes the shard, min_libcvc: "0.0.0" }
init: |
  (state-set "a" (twice 2))
"""


def child(cov_dir: str, doc: str, own_app: bool) -> None:
    import pycvc
    import pycvc.ari as ari

    app = pycvc.make_app() if own_app else None
    host = ari.Host(mode="headless", name="cov", app=app)

    @host.function("twice")
    def twice(x):
        return 2 * x

    warnings = host.load(doc)
    print(f"WARNINGS {warnings!r}", flush=True)
    print(f"A {host.get('a')}", flush=True)
    host.close()
    del app  # the caller's own app: the shard waits for the caller to let it go
    print(f"SHARDS {len(glob.glob(os.path.join(cov_dir, '*.json')))}", flush=True)
    try:  # the Host is still held (here, and by `twice`): it says it is closed
        host.get("a")
        print("READ AFTER CLOSE", flush=True)
    except RuntimeError as e:
        print(f"CLOSED {e}", flush=True)
    host.close()  # idempotent
    print("DONE", flush=True)
    os._exit(0)


def run(own_app: bool) -> str:
    with tempfile.TemporaryDirectory() as tmp:
        cov_dir = os.path.join(tmp, "shards")
        os.makedirs(cov_dir)
        doc = os.path.join(tmp, "close.ari")
        with open(doc, "w", encoding="utf-8") as f:
            f.write(DOC)
        env = dict(os.environ, CVC_ARI_COVERAGE=cov_dir, _CVC_ARI_COV_CHILD="1")
        p = subprocess.run([sys.executable, os.path.abspath(__file__), cov_dir, doc,
                            "own" if own_app else "made"],
                           env=env, capture_output=True, text=True, timeout=120)
        sys.stdout.write(p.stdout)
        if p.returncode != 0:
            sys.stdout.write(p.stderr)
            if "built without yaml-cpp" in p.stderr:
                return "built without yaml-cpp"
            raise AssertionError(f"the child failed (rc={p.returncode})")
        return p.stdout


def main() -> None:
    if os.environ.get("_CVC_ARI_COV_CHILD") == "1":
        child(sys.argv[1], sys.argv[2], sys.argv[3] == "own")
        return
    import pycvc

    if not hasattr(pycvc, "AriApp") or not hasattr(pycvc, "host_function"):
        print("SKIP test_pycvc_ari_coverage: this pycvc has no AriApp")
        return
    for own_app in (False, True):
        out = run(own_app)
        which = "the caller's app" if own_app else "the Host's own app"
        if "built without yaml-cpp" in out:
            print("SKIP test_pycvc_ari_coverage: libcvc built without yaml-cpp")
            return
        assert "WARNINGS []" in out, f"{which}: the document loads cleanly"
        assert "A 4" in out, f"{which}: init: called the Python function"
        assert "SHARDS 1" in out, f"{which}: close() wrote the shard while the Host is held"
        assert "CLOSED Host: closed" in out, f"{which}: a closed Host says so when read"
        assert "DONE" in out, f"{which}: a second close() is a no-op"
    print("pycvc.ari Host.close() coverage test: OK")


if __name__ == "__main__":
    main()
