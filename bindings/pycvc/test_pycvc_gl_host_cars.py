"""pycvc_gl.cars.HostCars: the template's cars in the world the host's own document runs.

A headless host loads a world document with vehicles; HostCars spawns its cars there, drives them
with a controller's (steer, accel) as their intents and with nav@1, gives each a goal, and reads
them back as a CarsState with the world's grid as its World (rays cast on it). The same calls run
the cars in a drawn host, which shows the world and its vehicles as the document draws them.

OW7h: the host's world is in its local holon, stepped in each frame (the default) or on a thread of
its own between frames (Host(world_thread=True)); the cars run the same either way, bit for bit.

Script-style, like the other pycvc tests; self-skips (exit 0) when the running pycvc predates the
bindings it needs, has no yaml-cpp, or has no Jolt.
"""

import os
import sys
import tempfile

import numpy as np

from pycvc_gl import cars as C

if not C.has_cars():
    print("SKIP test_pycvc_gl_host_cars: pycvc lacks the cars bindings")
    raise SystemExit(0)

import pycvc  # noqa: E402

if not hasattr(pycvc, "WorldEntities") or not hasattr(pycvc.WorldEntities, "set_goal"):
    print("SKIP test_pycvc_gl_host_cars: this pycvc's WorldEntities has no set_goal")
    raise SystemExit(0)
if "jolt" not in pycvc.physics_backends() or not pycvc.physics_backend_info("jolt")["available"]:
    print("SKIP test_pycvc_gl_host_cars: no Jolt in this build")
    raise SystemExit(0)

from pycvc_gl.ariadne import Host  # noqa: E402

checks = 0


def check(cond, what):
    global checks
    if not cond:
        raise AssertionError(what)
    checks += 1


DOC = """meta: { name: host cars test, min_libcvc: 3.7.0 }
requires: [scene.physics]
world:
  vehicles:
    archetypes:
      car: { plant: kinematic, vehicle: { preset: humvee, max_speed: 6 },
             controllers: [nav@1, external] }
scene:
  clock: { paused: true }
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [120, 120, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
    - { node: block, source: { box: { size: [10, 10, 6] } }, transform: { position: [20, 0, 3] },
        body: static }
"""

tmp = tempfile.mkdtemp(prefix="pycvc_gl_host_cars_")
path = os.path.join(tmp, "world.ari")
with open(path, "w", encoding="utf-8") as f:
    f.write(DOC)

host = Host(mode="headless", name="host_cars")
host.load(path)
frames_before = host.step(1.0 / 60.0)  # the world's grid
if not host.entities.available():
    print("SKIP test_pycvc_gl_host_cars: the document's world did not start (no Jolt?)")
    host.close()
    raise SystemExit(0)
check(host.world_holon == "frame", f"the world in the host's holon, each frame: {host.world_holon}")


def frames(n):
    """n frames of world time (1/60 s each): the paused clock's quanta (1/120 s), then a frame. A
    drawn host's world runs on its clock instead; lockstep keeps the test from depending on pace."""
    for _ in range(n):
        host.runtime.step_world(2)
        host.step(1.0 / 60.0)


cars = C.HostCars(host, 4, seed=3)
check(cars.n == 4 and len(cars.ids) == 4, "four cars spawned in the host's world")
t0 = host.world_tick
frames(3)
check(host.world_tick == t0 + 6, f"the holon ran the frames' quanta: {t0} -> {host.world_tick}")
check(cars.archetype == "car" and cars.driving == "kinematic", f"{cars.archetype} {cars.driving}")
check(cars.world.kind == "host" and cars.world.occ.any(), "the world is its grid, the block in it")
s = cars.state()
check(s.n == 4 and s.ranges.shape == (4, 16), f"a CarsState with rays: {s.ranges.shape}")
check(np.all(np.isfinite(s.goal)) and np.all(s.goal_dist > 0.0), "each has a goal")

# nav@1 drives them toward their goals.
d0 = s.goal_dist.copy()
for _ in range(240):
    cars.step_navigator()
    frames(1)
s = cars.state()
check(np.mean(s.goal_dist) < np.mean(d0) - 5.0, f"nav@1 drove them closer: {d0} -> {s.goal_dist}")

# A controller's command drives them instead of nav@1: a hard brake stops them, then (a negative
# acceleration from rest) backs them up.
for _ in range(180):
    cars.step(np.zeros(cars.n), np.full(cars.n, -5.0))
    frames(1)
s2 = cars.state()
check(np.all(s2.speed < 0.0), f"the command, not nav@1, drives them: backing up at {s2.speed}")
check(np.allclose(cars.last_command[1], -5.0), "the last command is the controller's")
# NaN hands them back to nav@1, as step_navigator does.
for _ in range(120):
    cars.step(np.full(cars.n, np.nan), np.full(cars.n, np.nan))
    frames(1)
check(np.all(cars.state().speed > 0.0), f"nav@1 drives them forward again: {cars.state().speed}")

# New goals, and a reset that spawns them again.
before = cars.goals
cars.new_goals()
check(not np.allclose(before, cars.goals), "new goals")
cars.reset(seed=5)
check(len(cars.ids) == 4 and len(host.entities.list()) == 4, "reset: four again, the old ones gone")

host.close()


# OW7h: the same cars, the world stepped in each frame or on the holon's own thread between them:
# HostCars waits for the world at each call, so a command lands at the same tick and a state is that
# tick's either way.
def run_cars(world_thread):
    h = Host(mode="headless", name="host_cars_holon", world_thread=world_thread)
    h.load(path)
    h.step(1.0 / 60.0)

    def go(n):
        for _ in range(n):
            h.runtime.step_world(2)
            h.step(1.0 / 60.0)

    c = C.HostCars(h, 4, seed=3)
    for _ in range(90):
        c.step_navigator()
        go(1)
    for _ in range(60):
        c.step(np.full(c.n, 0.1), np.full(c.n, -3.0))
        go(1)
    c.new_goals()
    for _ in range(30):
        c.step(np.full(c.n, np.nan), np.full(c.n, np.nan))
        go(1)
    s = c.state()
    got = (s, c.goals, h.world_holon, h.world_tick, len(h.entities.list()))
    h.close()
    return got


fs, fgoals, fwhere, ftick, fn = run_cars(False)
ts, tgoals, twhere, ttick, tn = run_cars(True)
check(fwhere == "frame" and twhere == "thread", f"each frame, then a thread: {fwhere} {twhere}")
check(ftick == ttick and fn == tn == 4, f"the same ticks run, the same cars: {ftick} {ttick}")
for k in ("x", "y", "heading", "speed", "steer", "vx", "vy"):
    a, b = getattr(fs, k), getattr(ts, k)
    check(np.array_equal(a, b), f"{k} bit for bit on the holon's thread: {a} vs {b}")
check(np.array_equal(fgoals, tgoals), "the same goals")
check(np.all(fs.speed > 0.0), f"nav@1 drives them at the end: {fs.speed}")

# The template on a world document: --world-doc loads it as the host's document and drives its cars
# with HostCars, headless here; a drawn run shows the document's world and vehicles.
from pycvc_gl import cars_template as T  # noqa: E402

out = os.path.join(tmp, "world_run.npz")
rc = C.run(T.controller, T.PARAMS,
           argv=["--headless", "--frames", "30", "--world-doc", path, "--cars", "3", "--log", out])
check(rc == 0 and os.path.exists(out), f"--world-doc runs the template headless ({rc})")
z = np.load(out)
meta = __import__("json").loads(str(z["meta"]))
check(z["x"].shape[1] == 3 and meta["world"]["source"] == "host", f"and logs it: {meta['world']}")
moved = float(np.max(np.hypot(z["x"][-1] - z["x"][0], z["y"][-1] - z["y"][0])))
check(moved > 1.0, f"headless, the world steps lockstep with the template's ticks: {moved:.2f} m")
rc = C.run(T.controller, T.PARAMS, argv=["--headless", "--frames", "2", "--world-doc", path,
                                         "--gym", path])  # fmt: skip
check(rc == 2, "--world-doc and --gym together: refused")
print(f"test_pycvc_gl_host_cars: {checks} checks OK")
