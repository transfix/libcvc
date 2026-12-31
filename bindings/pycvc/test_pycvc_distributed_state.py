"""pycvc's replication: cvc::distributed_state_session (inc/cvc/state/distributed_state_session.h),
the shard under it, its write policy and authority map, and the in-process transport:
  * the C++ API as pycvc wraps it: distributed_state_config and the mount and delegation structs
    (keywords, values, strict enums), join / status / sync_path / delegate / wait_for_data / stop,
    the context manager, the mounts a join applies, a join that fails;
  * two apps in one process over inproc (two shards on one state_transport_inproc, as in C++): a
    write and a delete crossing, pumped from another Python thread under a state_observer, a write
    the write policy refuses, and a delete that loses to a later write (recent_conflicts);
  * two Python processes over ipc and over gRPC (with TLS from a test CA and a bearer token, where
    the build has gRPC): snapshot_on_join, writes both ways, a delete, a write the collector's write
    policy refuses, a wrong token refused, stop() while remote writes reach a state_observer (the
    GIL), and the peer_count that tells the other side its peer went.
Run as `--child SPEC` it is the other process.
"""

import faulthandler
import gc
import json
import os
import queue
import shutil
import socket
import subprocess
import sys
import tempfile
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


def get(app, path):
    return pycvc.state_get(app, path) if pycvc.state_has(app, path) else None


def wait_for(pred, timeout=10.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if pred():
            return True
        time.sleep(0.01)
    return pred()


class Recorder(pycvc.state_observer):
    """Every path a write touched, from whichever thread wrote (a transport's, here)."""

    def __init__(self):
        super().__init__()
        self.paths = []
        self.threads = set()

    def on_changed(self, path):
        self.paths.append(path)
        self.threads.add(threading.get_ident())


# ── the other process ──────────────────────────────────────────────────────────────────────────
def child_main(spec):
    faulthandler.dump_traceback_later(120, exit=True)
    app = pycvc.make_app()
    rec = Recorder()
    rec.watch(app)
    cfg = pycvc.distributed_state_config(
        cluster_id="kti", node_id=spec["node"], transport=pycvc.transport_kind[spec["kind"]],
        listen_address=spec["listen"], seeds=[spec["seed"]], snapshot_on_join=spec["snapshot"],
        pump_interval_ms=5)
    if spec.get("ca"):
        cfg.tls_root_ca_pem = Path(spec["ca"]).read_text()
    if spec.get("token"):
        # Its own listener (a transport dials only once it listens) takes the same token.
        cfg.auth_outbound_token = cfg.auth_expected_token = spec["token"]

    def say(**reply):
        print(json.dumps(reply), flush=True)

    s = pycvc.distributed_state_session.join(app, cfg)
    say(joined=True, model=get(app, "cluster.sw1.model"), status=get(app, "cluster.sw1.status"),
        seen=len(rec.paths))
    for line in sys.stdin:
        cmd = json.loads(line)
        op = cmd["op"]
        if op == "wait":
            ok = wait_for(lambda: get(app, cmd["path"]) == cmd["value"])
            say(ok=ok, value=get(app, cmd["path"]))
        elif op == "wait_gone":
            ok = wait_for(lambda: not pycvc.state_has(app, cmd["path"]))
            say(ok=ok)
        elif op == "absent_for":
            time.sleep(cmd["seconds"])
            say(value=get(app, cmd["path"]))
        elif op == "set":
            for path, value in cmd["values"].items():
                pycvc.state_set(app, path, value)
            say(ok=True)
        elif op == "burst":
            for i in range(cmd["n"]):
                pycvc.state_set(app, f"burst.k{i}", str(i))
            say(ok=True)
        elif op == "wait_peers":
            ok = wait_for(lambda: s.status().peer_count == cmd["n"])
            say(ok=ok, peers=s.status().peer_count)
        elif op == "status":
            st = s.status()
            say(running=st.running, peers=st.peer_count, local_sequence=st.local_sequence)
        elif op == "quit":
            s.stop()
            say(stopped=not s.is_running())
            return 0
    return 1


if len(sys.argv) == 3 and sys.argv[1] == "--child":
    sys.exit(child_main(json.loads(sys.argv[2])))


faulthandler.dump_traceback_later(600, exit=True)

# ── the API: structs, enums, a session alone ───────────────────────────────────────────────────
import enum  # noqa: E402

check(issubclass(pycvc.sync_mode, enum.IntEnum) and issubclass(pycvc.transport_kind, enum.IntEnum)
      and issubclass(pycvc.hydration_status, enum.IntEnum), "the enums are IntEnums")
check([m.name for m in pycvc.sync_mode] == ["read_only", "read_write", "authoritative", "delegated"]
      and [m.name for m in pycvc.transport_kind] == ["inproc", "ipc", "grpc"],
      "with the C++ names, in order")

cfg = pycvc.distributed_state_config()
check(cfg.transport is pycvc.transport_kind.inproc and cfg.pump_interval_ms == 10
      and cfg.max_inline_payload_bytes == 65536 and cfg.seeds == () and cfg.mounts == ()
      and not cfg.snapshot_on_join and not cfg.enforce_write_policy and cfg.root_path == "",
      "distributed_state_config's defaults are C++'s")
cfg.seeds = ["/tmp/a.sock", "/tmp/b.sock"]
cfg.mounts = [pycvc.distributed_state_mount(path="cluster", mode=pycvc.sync_mode.authoritative),
              pycvc.distributed_state_mount(path="ops")]
check(cfg.seeds == ("/tmp/a.sock", "/tmp/b.sock"), "seeds: a tuple of copies")
check(len(cfg.mounts) == 2 and cfg.mounts[0].path == "cluster"
      and cfg.mounts[0].mode is pycvc.sync_mode.authoritative
      and cfg.mounts[1].mode is pycvc.sync_mode.read_write, "mounts: copies, read_write by default")
try:
    cfg.transport = 1
    check(False, "a transport must be a pycvc.transport_kind")
except TypeError:
    check(True, "an int is not a transport_kind")
try:
    pycvc.distributed_state_config(clusterid="x")
    check(False, "an unknown keyword is refused")
except TypeError:
    check(True, "an unknown keyword is refused")

app = pycvc.make_app()
cfg = pycvc.distributed_state_config(
    cluster_id="kti", node_id="solo", pump_interval_ms=0,
    mounts=[pycvc.distributed_state_mount(path="cluster", mode=pycvc.sync_mode.authoritative)])
with pycvc.distributed_state_session.join(app, cfg) as s:
    check(s.is_running() and s.cluster_id() == "kti" and s.node_id() == "solo", "joined")
    st = s.status()
    check(st.running and st.peer_count == 0 and st.local_sequence == 0, f"status: {st!r}")
    shard = s.shard()
    check(shard.cluster_id() == "kti" and shard.local_node_id() == "solo" and shard.is_attached(),
          "shard(): the session's shard, attached")
    check(shard.interests() == ("cluster",) and shard.write_policy().size() == 1,
          "an authoritative mount: an interest and a write policy entry")
    d = shard.write_policy().authorize("cluster.sw1.model", "operator")
    check(isinstance(d, pycvc.state_write_policy.decision) and not d.allowed and d.had_policy
          and d.matched_prefix == "cluster" and d.reject_reason,
          f"only the authority writes under an authoritative mount: {d.reject_reason!r}")
    check(shard.write_policy().authorize("cluster.sw1.model", "solo").allowed
          and not shard.write_policy().authorize("ops.x", "operator").had_policy,
          "the authority may; outside the mount there is no policy")
    s.sync_path("ops", pycvc.sync_mode.authoritative)
    check(not shard.write_policy().authorize("ops.x", "operator").allowed
          and set(shard.interests()) == {"cluster", "ops"}, "sync_path adds a mount at run time")

    pycvc.state_set(app, "ops.note", "one")
    pycvc.state_set(app, "ops.note", "two")
    check(s.transport().pump_all() >= 1 and s.status().local_sequence > 0,
          "transport().pump_all() drains the journal by hand (pump_interval_ms 0)")

    s.delegate("far", pycvc.delegation_target(cluster_id="other", endpoint="grpc://far:1"))
    a = shard.authority().resolve("far.sub")
    check(isinstance(a, pycvc.state_authority_map.authority) and a.valid
          and a.cluster_id == "other" and a.endpoint == "grpc://far:1", "delegate(): the authority")
    check([p for p, _ in shard.authority().snapshot()] == ["far"], "the authority map's snapshot")
    s.undelegate("far")
    check(not shard.authority().resolve("far.sub").valid, "undelegate()")
    check(s.wait_for_data("nothing.here", 5) is pycvc.hydration_status.unknown,
          "wait_for_data: a hydration_status")
    del shard, d, a
check(not s.is_running() and not s.status().running, "the with block stopped it")
s.stop()  # idempotent
del s

# Dropped while its pump thread runs: the session stops (its destructor), the app lives on.
cfg = pycvc.distributed_state_config(cluster_id="kti", node_id="dropped", pump_interval_ms=1)
s = pycvc.distributed_state_session.join(app, cfg)
check(len(pycvc._dstate_sessions) == 1 and wait_for(lambda: s.pump_cycles() > 0),
      "a pumping session")
del s
gc.collect()
check(len(pycvc._dstate_sessions) == 0, "dropped, it is gone")
pycvc.state_set(app, "after.drop", "1")
check(get(app, "after.drop") == "1", "and its app lives on")

if sys.platform != "win32":
    try:
        pycvc.distributed_state_session.join(app, pycvc.distributed_state_config(
            cluster_id="kti", node_id="x", transport=pycvc.transport_kind.ipc,
            listen_address="/nonexistent-dir/x.sock"))
        check(False, "a listen address that cannot bind")
    except RuntimeError as e:
        check("nonexistent" in str(e) or "bind" in str(e).lower(), f"join raises: {e}")
try:
    pycvc.distributed_state_session.join(app, pycvc.distributed_state_config(
        cluster_id="kti", node_id="x", transport=pycvc.transport_kind.grpc, seeds=["h:1"]))
    check(False, "seeds without a listen address")
except RuntimeError as e:
    check("listen_address" in str(e), f"a node that dials needs a listen address: {e}")
del app

# ── two apps in one process over inproc ────────────────────────────────────────────────────────
a1, a2, a3 = pycvc.make_app(), pycvc.make_app(), pycvc.make_app()
t = pycvc.state_transport_inproc()
s1 = pycvc.state_cluster_shard(a1, "kti", "collector")
s2 = pycvc.state_cluster_shard(a2, "kti", "operator")
for s in (s1, s2):
    s.attach()
    t.register_shard(s)
del s
check(t.shard_count() == 2, "two shards on one transport")

rec = Recorder()
rec.watch(a2)
pycvc.state_set(a1, "cluster.sw1.model", "7060X")
pycvc.state_set(a1, "cluster.sw1.status", "up")
pumper = threading.Thread(target=t.pump_all)
pumper.start()
pumper.join(10)
check(not pumper.is_alive(), "pump_all from another thread returns")
check(get(a2, "cluster.sw1.model") == "7060X" and get(a2, "cluster.sw1.status") == "up",
      "a write in one app appears in the other")
check("cluster.sw1.model" in rec.paths and rec.threads == {pumper.ident},
      "a state_observer on the receiver ran on the pumping thread")
check(s2.total_remote_applied() >= 2, "counted as applied")

pycvc.state_remove(a1, "cluster.sw1.status")
t.pump_all()
check(not pycvc.state_has(a2, "cluster.sw1.status") and get(a2, "cluster.sw1.model") == "7060X",
      "a delete propagates")
pycvc.state_set(a2, "ops.note", "from operator")
t.pump_all()
check(get(a1, "ops.note") == "from operator", "and the other way")

# The collector is the authority for cluster.*: it refuses the operator's write there.
s1.set_enforce_write_policy(True)
s1.write_policy().allow("cluster", ["collector"])
check(s1.enforce_write_policy() and s1.write_policy().size() == 1, "a write policy")
pycvc.state_set(a2, "cluster.sw1.model", "forged")
pycvc.state_set(a2, "ops.other", "fine")
t.pump_all()
check(get(a1, "cluster.sw1.model") == "7060X" and s1.total_remote_rejected() == 1,
      "a write the write policy refuses")
check(get(a1, "ops.other") == "fine", "a write outside it lands")
check(get(a2, "cluster.sw1.model") == "forged",
      "the writer keeps its own write (sync_mode read_only does not refuse local writes)")
s1.write_policy().revoke("cluster")
s1.set_enforce_write_policy(False)

# A delete that loses to a later write. The delete is timed when it is made, a write when it is
# pumped: the operator deletes, the collector writes after it, and the collector's write is
# pumped first. The third node, resolving conflicts, keeps the write and records the delete as
# the loser; the operator (no resolution) applies the newer write over its delete.
s3 = pycvc.state_cluster_shard(a3, "kti", "viewer")
s3.attach()
s3.set_resolve_conflicts(True)
t.register_shard(s3)
pycvc.state_set(a1, "cluster.sw2.status", "up")
t.pump_all()
check(get(a3, "cluster.sw2.status") == "up" and get(a2, "cluster.sw2.status") == "up",
      "three nodes hold it")
pycvc.state_remove(a2, "cluster.sw2.status")
time.sleep(0.05)
pycvc.state_set(a1, "cluster.sw2.status", "down")
t.pump_shard(s1)
t.pump_shard(s2)
conflicts = s3.recent_conflicts()
check(len(conflicts) == 1 and s3.total_conflicts_detected() == 1 and s3.total_conflicts_lost() == 1,
      f"recent_conflicts: {conflicts!r}")
c = conflicts[0]
check(isinstance(c, pycvc.state_cluster_shard.conflict_entry) and c.path == "cluster.sw2.status"
      and c.winner_node_id == "collector" and c.loser_node_id == "operator",
      f"the later write won: {c!r}")
check(get(a3, "cluster.sw2.status") == "down", "the viewer keeps the write")
check(get(a2, "cluster.sw2.status") == "down",
      "the operator applied the newer write over its delete")
check(s1.recent_conflicts() == () and s3.recent_conflicts(0) == (),
      "nothing recorded where conflicts are not resolved")

rec.unwatch()
for s in (s1, s2, s3):
    t.unregister_shard(s)
check(t.shard_count() == 0 and getattr(t, "_pycvc_shards", ()) == (), "unregistered")
del t, s, s1, s2, s3, c, conflicts, rec
gc.collect()
del a1, a2, a3


# ── two processes ──────────────────────────────────────────────────────────────────────────────
class Child:
    """The other process: one JSON command a line in, one JSON reply a line out."""

    def __init__(self, spec):
        self.proc = subprocess.Popen([sys.executable, __file__, "--child", json.dumps(spec)],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.lines = queue.Queue()
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.proc.stdout:
            self.lines.put(line)
        self.lines.put(None)

    def reply(self, timeout=60):
        try:
            line = self.lines.get(timeout=timeout)
        except queue.Empty:
            self.proc.kill()
            raise AssertionError("the child did not answer")
        if line is None:
            raise AssertionError(f"the child exited ({self.proc.wait()})")
        return json.loads(line)

    def ask(self, **cmd):
        self.proc.stdin.write(json.dumps(cmd) + "\n")
        self.proc.stdin.flush()
        return self.reply()

    def finish(self):
        r = self.ask(op="quit")
        check(r.get("stopped") and self.proc.wait(30) == 0, f"the child stopped: {r}")


def two_processes(kind, listen, seed, child_listen, server_tls=None, token=None, ca=None):
    """The collector here, an operator workstation in a child process. `child_listen` makes a
    listen address of the child's own: a node that dials listens too."""
    app = pycvc.make_app()
    # Written before the join, so never journaled: only a snapshot carries it.
    pycvc.state_set(app, "cluster.sw1.model", "7060X")
    cfg = pycvc.distributed_state_config(
        cluster_id="kti", node_id="collector", transport=kind, listen_address=listen,
        mounts=[pycvc.distributed_state_mount(path="cluster", mode=pycvc.sync_mode.authoritative)],
        enforce_write_policy=True, pump_interval_ms=5)
    if server_tls:
        cfg.tls_server_cert_pem, cfg.tls_server_key_pem = server_tls
    if token:
        cfg.auth_expected_token = token
    session = pycvc.distributed_state_session.join(app, cfg)
    shard = session.shard()
    pycvc.state_set(app, "cluster.sw1.status", "up")
    name = kind.name

    spec = {"node": "operator", "kind": name, "listen": child_listen("operator"), "seed": seed,
            "snapshot": True, "ca": ca, "token": token}
    op = Child(spec)
    r = op.reply()
    check(r["joined"] and r["model"] == "7060X" and r["seen"] > 0,
          f"{name}: snapshot_on_join carried what was written before the collector joined: {r}")
    check(op.ask(op="wait", path="cluster.sw1.status", value="up")["ok"], f"{name}: and since")
    check(wait_for(lambda: session.status().peer_count >= 1), f"{name}: a peer")

    pycvc.state_set(app, "cluster.sw1.status", "down")
    check(op.ask(op="wait", path="cluster.sw1.status", value="down")["ok"],
          f"{name}: a live write reaches the operator")

    check(op.ask(op="set", values={"ops.note": "from operator",
                                   "cluster.sw1.model": "forged"})["ok"], f"{name}: written")
    check(wait_for(lambda: get(app, "ops.note") == "from operator"),
          f"{name}: the operator's write reaches the collector")
    check(wait_for(lambda: shard.total_remote_rejected() >= 1)
          and get(app, "cluster.sw1.model") == "7060X",
          f"{name}: the collector's write policy refuses the operator's write under cluster")

    pycvc.state_remove(app, "cluster.sw1.status")
    check(op.ask(op="wait_gone", path="cluster.sw1.status")["ok"], f"{name}: a delete propagates")

    if token:
        intruder = Child(dict(spec, node="intruder", listen=child_listen("intruder"),
                              snapshot=False, token="not-" + token))
        check(intruder.reply()["joined"], f"{name}: a client with the wrong token joins its side")
        pycvc.state_set(app, "cluster.probe", "1")
        check(op.ask(op="wait", path="cluster.probe", value="1")["ok"],
              f"{name}: the probe reaches the operator")
        check(intruder.ask(op="absent_for", path="cluster.probe", seconds=1.0)["value"] is None,
              f"{name}: but not the client with the wrong token")
        intruder.finish()

    st = op.ask(op="status")
    check(st["running"] and st["peers"] >= 1, f"{name}: the operator's status: {st}")

    # stop() while the operator's writes land on a transport thread in a Python state_observer:
    # stop joins that thread, which needs the GIL for its call.
    rec = Recorder()
    rec.watch(app)
    op.proc.stdin.write(json.dumps({"op": "burst", "n": 3000}) + "\n")
    op.proc.stdin.flush()
    check(wait_for(lambda: sum(p.startswith("burst.") for p in rec.paths) >= 20),
          f"{name}: the burst arrives through the observer")
    t0 = time.monotonic()
    session.stop()
    check(not session.is_running() and time.monotonic() - t0 < 30,
          f"{name}: stop() returned while writes arrived ({time.monotonic() - t0:.2f} s)")
    check(threading.get_ident() not in rec.threads, f"{name}: they came on a transport thread")
    rec.unwatch()
    check(op.reply()["ok"], f"{name}: the burst ended")
    # Nothing redials: the operator sees its peer go (peer_count 0), and would join again.
    check(op.ask(op="wait_peers", n=0)["ok"], f"{name}: the operator sees the collector go")
    op.finish()
    del shard, session


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


if sys.platform == "win32":
    print("SKIP ipc: no Unix domain sockets on Windows")
else:
    d = tempfile.mkdtemp(prefix="cvcds", dir="/tmp" if os.path.isdir("/tmp") else None)
    try:
        sock = os.path.join(d, "collector.sock")
        two_processes(pycvc.transport_kind.ipc, sock, sock,
                      lambda node: os.path.join(d, node + ".sock"))
    finally:
        shutil.rmtree(d, ignore_errors=True)

try:
    pycvc.distributed_state_session.join(pycvc.make_app(), pycvc.distributed_state_config(
        cluster_id="kti", node_id="probe", transport=pycvc.transport_kind.grpc)).stop()
    have_grpc = True
except RuntimeError as e:
    have_grpc = False
    print(f"SKIP grpc: {e}")
if have_grpc:
    tls_dir = Path(os.environ.get("CVC_TEST_TLS_DIR",
                                  Path(__file__).resolve().parents[2] / "src/arisrv/tests/tls"))
    token = os.urandom(16).hex()
    port = free_port()
    if (tls_dir / "ca.pem").is_file():
        # The test CA and its localhost / 127.0.0.1 certificate (src/arisrv/tests/tls/README.md).
        two_processes(pycvc.transport_kind.grpc, f"127.0.0.1:{port}", f"127.0.0.1:{port}",
                      lambda node: "127.0.0.1:0",
                      server_tls=((tls_dir / "localhost.pem").read_text(),
                                  (tls_dir / "localhost.key").read_text()),
                      token=token, ca=str(tls_dir / "ca.pem"))
    else:
        print(f"SKIP grpc TLS: no test certificates at {tls_dir}; plaintext with a bearer token")
        two_processes(pycvc.transport_kind.grpc, f"127.0.0.1:{port}", f"127.0.0.1:{port}",
                      lambda node: "127.0.0.1:0", token=token)

print(f"ok test_pycvc_distributed_state ({checks} checks)")
