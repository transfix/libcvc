"""host.entities on a server program (ARIADNE_WORLDS.md section 18.11, OW7): the server document's
world, which the relay steps on its own thread, reached from the program's Python as arisrvx lends
it, here through pycvc.ariadne.testing.ServerHarness(document=) under plain python:
  * without a server document host.entities says so;
  * the harness runs the document (its init:, its published namespaces as publish's default) and
    its world in a holon, which step_world runs exactly n quanta at a time;
  * a client's call spawns a vehicle through host.entities, gives it a goal, and the world drives
    it there; a force intent (the comm force's path) pushes it off its line;
  * another thread lists the entities while the world steps, each call holding the world between
    two steps (the lock arisrv's relay thread holds while it steps).
"""

import os
import sys
import tempfile
import threading

import pycvc

checks = 0


def check(cond, what):
    global checks
    if not cond:
        raise AssertionError(what)
    checks += 1


if not hasattr(pycvc, "ariadne") or not hasattr(pycvc, "ServerDocumentRuntime"):
    print("SKIP test_pycvc_ariadne_harness_world: this pycvc has no ServerDocumentRuntime")
    sys.exit(0)

from pycvc.ariadne import CallError, Host, export  # noqa: E402
from pycvc.ariadne.testing import ServerHarness  # noqa: E402

DOC = """\
meta: { name: harness world, min_libcvc: 4.0.0 }
requires: [relay, scene.physics]
server:
  publish: [svc]
world:
  vehicles:
    archetypes:
      rover: { plant: kinematic, vehicle: roboracer, controllers: [nav@1, none] }
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [200, 200, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
init: |
  (state-set "svc.ready" "1")
"""

host = Host()
try:
    host.entities
    check(False, "host.entities without a server document raises")
except RuntimeError as e:
    check("no server document" in str(e), f"host.entities without a document: {e}")


@export(clients=True)
def spawn_rover(ctx, x, y, gx, gy):
    ents = host.entities
    i = ents.spawn("rover", controller="nav@1", at=(float(x), float(y), 0.0))
    if not i:
        raise CallError("invalid", ents.why())
    ents.set_goal(i, float(gx), float(gy))
    return int(i)


@export(clients=True)
def push(ctx, i, fx, fy):
    return bool(host.entities.set_intent(int(i), force=(float(fx), float(fy))))


def where(i):
    for d in host.entities.list():
        if d["id"] == i:
            return d
    return None


with tempfile.TemporaryDirectory() as tmp:
    path = os.path.join(tmp, "server.ari")
    with open(path, "w", encoding="utf-8") as f:
        f.write(DOC)
    harness = ServerHarness(host, document=path)
    check(harness.publish == ["svc"], f"publish defaults to the document's: {harness.publish}")
    t0 = harness.step_world(1)
    check(host.entities.available(), "the server document runs a world with vehicles")
    t1 = harness.step_world(10)
    check(t1 - t0 == 10, f"step_world(10) runs ten quanta: {t0} -> {t1}")
    client = harness.connect(pid="p-1")
    check(client.get("svc.ready") == "1", "the document's init: ran, its namespace published")

    i = client.call("spawn_rover", -60.0, 0.0, 60.0, 0.0)
    check(isinstance(i, int) and i > 0, f"a client's call spawns a vehicle: {i}")
    harness.step_world(1)
    start = where(i)
    check(start is not None and abs(start["x"] + 60.0) < 5.0, f"it starts where asked: {start}")
    harness.step_world(240)
    moved = where(i)
    check(moved["x"] > start["x"] + 5.0,
          f"nav@1 drives it toward its goal: {start['x']} -> {moved['x']}")
    check(abs(moved["y"]) < 3.0, f"on its line, unpushed: y {moved['y']}")

    check(client.call("push", i, 0.0, 4.0) is True, "a force intent through host.entities")
    harness.step_world(120)
    pushed = where(i)
    check(pushed["y"] > moved["y"] + 0.5,
          f"the force pushes it off its line: y {moved['y']} -> {pushed['y']}")

    errors, seen = [], []
    stop = threading.Event()

    def reader():
        try:
            while not stop.is_set():
                seen.append(len(host.entities.list()))
        except Exception as e:  # noqa: BLE001 - reported below
            errors.append(e)

    th = threading.Thread(target=reader)
    th.start()
    for _ in range(200):
        harness.step_world(1)
    stop.set()
    th.join()
    check(not errors, f"another thread lists the entities while the world steps: {errors}")
    check(seen and all(n == 1 for n in seen), f"each list is one step's: {sorted(set(seen))}")

    harness.close()
print(f"ok test_pycvc_ariadne_harness_world ({checks} checks)")
