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

if not hasattr(pycvc, "WorldEntities") or not hasattr(pycvc.WorldEntities, "set_nav_keys"):
    print("SKIP test_pycvc_gl_host_cars: this pycvc's WorldEntities has no set_nav_keys")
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
check(cars.world.kind == "square" and cars.world.occ.any(),
      f"the world is its grid, the block in it ({cars.world.kind})")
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

# OW7k: what Cars gave its callers. Starts and goals placed (the rear axle), facing the goals; a
# plant named as Cars names them over the document's archetypes; the world's rays from each
# chassis; the navigator's drive telemetry and belief; its settings read from <prefix>.nav.
for i in cars.ids:
    host.entities.despawn(i)
starts, goals = [[-40.0, -10.0], [-40.0, 10.0]], [[40.0, -10.0], [40.0, 10.0]]
check(C.host_vehicles("kinematic", 2, ["car"]) == [("", "")] * 2,
      "a plant over archetypes the document lacks: none")  # fmt: skip
check(C.host_vehicles("car", 2, ["car"]) == [("car", "")] * 2, "an archetype: its own plant")
check(C.host_vehicles("dynamic:car", 3, ["car"]) == [("car", "dynamic")] * 3,
      "dynamic:<archetype>: that archetype on the dynamic plant")  # fmt: skip
check(C.host_vehicles("humvee,roboracer", 3, ["humvee", "roboracer"])
      == [("humvee", "jolt"), ("roboracer", "jolt"), ("humvee", "jolt")], "a comma list, cycled")
placed = C.HostCars(host, 2, "dynamic:car", starts=starts, goals=goals, navigator=True,
                    prefix=host.prefix)  # fmt: skip
frames(2)
s = placed.state()
check(placed.driving == "dynamic" and placed.plants == ["dynamic", "dynamic"],
      f"spawned on the plant asked for: {placed.plants}")  # fmt: skip
check(np.allclose(s.pos, starts, atol=0.6) and np.allclose(s.goal, goals),
      f"at their starts, to their goals: {s.pos} {s.goal}")  # fmt: skip
check(np.allclose(s.heading, 0.0, atol=0.05), f"facing their goals: {s.heading}")
# The world's rays, from each chassis's centre: as the grid casts them there (the square's wall
# 20 m behind each car), to a cell or two.
grid = C.ranges(placed.world, s.x, s.y, s.heading, s.ray_angles, s.range_max,
                0.5 * float(np.mean(s.wheelbase)))  # fmt: skip
check(s.ranges.shape == (2, 16) and np.abs(s.ranges - grid).max() <= 2.0 * placed.world.cell
      and s.ranges.min() < 30.0, f"the world's rays: {s.ranges[0]} vs {grid[0]}")  # fmt: skip
for _ in range(30):
    placed.step_navigator()
    frames(1)
s = placed.state()
check(set(s.nav) >= {"alpha", "potential"} and s.nav["alpha"].shape == (2,),
      f"the navigator's drive telemetry: {sorted(s.nav)}")  # fmt: skip
b = placed.belief()
check(b is not None and b.shape == placed.world.occ.shape and b.any(),
      "the occupancy its navigator plans on")  # fmt: skip
check(host.get("nav.reach_tol") not in (None, ""),
      "the navigators seed the settings they read (<prefix>.nav)")  # fmt: skip
host.set("nav.reach_tol", "40")  # m: arrived from afar
for _ in range(3):
    placed.step_navigator()
    frames(1)
check(host.get("nav.reach_tol") == "40", "a setting stays as the host set it")
for i in placed.ids:
    host.entities.despawn(i)
host.set("nav.reach_tol", "")

# The frame the world's navigators plan in (scale=, nav's normalized units per metre): a policy's
# training frame (GRL-SNAM's 1/300). They are made again in it before the cars spawn, and in
# metres the cars drive as before.
check(host.entities.nav_scale() == C.SCALE == placed.scale, "0.05 by default")
framed = C.HostCars(host, 2, "car", starts=starts, goals=goals, navigator=True,
                    prefix=host.prefix, scale=1.0 / 300.0)  # fmt: skip
check(framed.scale == host.entities.nav_scale() == 1.0 / 300.0,
      f"scale= sets the world's navigators' frame: {framed.scale}")  # fmt: skip
d0 = framed.state().goal_dist.copy()
for _ in range(240):
    framed.step_navigator()
    frames(1)
s = framed.state()
check(np.all(s.goal_dist < d0 - 5.0) and np.all(np.abs(s.speed) <= framed.max_speed + 0.5),
      f"nav@1 drives them at 1/300 as at 0.05: {d0} -> {s.goal_dist} at {s.speed} m/s")  # fmt: skip
check(abs(float(host.get("nav.vehicle.wheelbase")) - float(np.max(framed.wheelbase))) < 0.05,
      f"the settings stay in metres: {host.get('nav.vehicle.wheelbase')}")  # fmt: skip
kept = C.HostCars(host, 1, "car", prefix=host.prefix)
check(kept.scale == 1.0 / 300.0, "no scale=: the world's, as it was left")
for c in (framed, kept):
    for i in c.ids:
        host.entities.despawn(i)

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
check(z["x"].shape[1] == 3 and meta["world"]["source"] == "square",
      f"and logs it: {meta['world']}")
check(meta["nav_scale"] == C.SCALE, f"and the navigators' frame: {meta.get('nav_scale')}")
moved = float(np.max(np.hypot(z["x"][-1] - z["x"][0], z["y"][-1] - z["y"][0])))
check(moved > 1.0, f"headless, the world steps lockstep with the template's ticks: {moved:.2f} m")
rc = C.run(T.controller, T.PARAMS, argv=["--headless", "--frames", "2", "--world-doc", path,
                                         "--gym", path])  # fmt: skip
check(rc == 2, "--world-doc and --gym together: refused")
# --nav-scale: the navigators plan in a policy's frame (GRL-SNAM's --grl-policy passes its own), and
# the log says which.
out = os.path.join(tmp, "world_scale.npz")
rc = C.run(T.controller, T.PARAMS,
           argv=["--headless", "--frames", "30", "--world-doc", path, "--cars", "2", "--controller",
                 "navigator", "--nav-scale", repr(1.0 / 300.0), "--log", out])  # fmt: skip
check(rc == 0, f"--nav-scale runs ({rc})")
z = np.load(out)
meta = __import__("json").loads(str(z["meta"]))
check(abs(meta["nav_scale"] - 1.0 / 300.0) < 1e-12 and meta["controller"] == "navigator",
      f"and logs it: {meta.get('nav_scale')}")  # fmt: skip
moved = float(np.max(np.hypot(z["x"][-1] - z["x"][0], z["y"][-1] - z["y"][0])))
check(moved > 1.0, f"the navigator drove them at 1/300: {moved:.2f} m")
rc = C.run(T.controller, T.PARAMS, argv=["--headless", "--frames", "2", "--gym", path,
                                         "--nav-scale", "0.01"])  # fmt: skip
check(rc == 2, "--nav-scale with --gym: refused (the gym's navigators plan at its own)")
print(f"test_pycvc_gl_host_cars: {checks} checks OK")
