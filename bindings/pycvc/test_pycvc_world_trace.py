"""pycvc world traces (OW7j): a Python host records its world's entities and replays the run.

Headless (pycvc.AriApp, no GL), on a document whose world offers a Humvee nav@1 drives:
  * AriApp.world_trace_header() describes the world after the first frame, and refuses one that
    has stepped;
  * WorldEntities.record(rec) records spawn, set_goal, set_intent and set_wander as events;
  * pycvc.world_trace_replay() in a fresh app reproduces every hash the host checked, from the
    trace in memory and from its text, and keeps the poses when asked;
  * a goal moved in the trace's text makes the replay depart after it.
"""

import os
import sys
import tempfile

import pycvc

if not hasattr(pycvc, "world_trace_replay"):
    print("SKIP test_pycvc_world_trace: this pycvc has no world traces")
    sys.exit(0)
if not pycvc.AriApp.have_yaml():
    print("SKIP test_pycvc_world_trace: libcvc built without yaml-cpp")
    sys.exit(0)
if "jolt" not in pycvc.physics_backends() or not pycvc.physics_backend_info("jolt")["available"]:
    print("SKIP test_pycvc_world_trace: no Jolt in this build")
    sys.exit(0)

checks = 0


def check(cond, what):
    global checks
    if not cond:
        raise AssertionError(what)
    checks += 1


def raises(fn, what, kinds=(RuntimeError, ValueError)):
    try:
        fn()
    except kinds:
        check(True, what)
        return
    raise AssertionError(f"no error: {what}")


DOC = """meta: { name: world trace test, min_libcvc: 3.7.0 }
requires: [scene.physics]
world:
  vehicles:
    archetypes:
      humvee: { plant: kinematic, vehicle: humvee, controllers: [nav@1, external] }
scene:
  clock: { paused: true }
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [160, 160, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
"""

tmp = tempfile.mkdtemp(prefix="pycvc_world_trace_")
path = os.path.join(tmp, "trace.ari")
with open(path, "w", encoding="utf-8") as f:
    f.write(DOC)


def frames(rt, n):
    """n frames of world time (1/60 s each): the paused clock's quanta, then a drain."""
    rt.step_world(2 * n)
    rt.step(1.0 / 60.0)


app = pycvc.make_app()
rt = pycvc.AriApp(app, "tr")
warnings = rt.load(path)
check(not [w for w in warnings if "world:" in w], f"the document loads: {warnings}")
rt.step(1.0 / 60.0)  # the first frame anchors the world at tick 0
ents = rt.entities()

rec = pycvc.input_trace_recorder(app, app.world_clock(), [], [], True, False)
h = rt.world_trace_header(world_id="py", seed=3, meta='{"host": "test"}')
check(h.world_id == "py" and h.seed == 3, "the header holds the host's names")
check("cvc.ariadne.world/v1" in h.world and "trace.ari" in h.world, f"its world: {h.world}")
rec.start(h)
ents.record(rec)
check(ents.recording(), "recording")

a = ents.spawn("humvee", name="lead", at=(-40.0, 0.0, 0.0))
check(a != 0, f"spawned ({ents.why()})")
check(ents.spawn("tank") == 0, "a refused spawn")
frames(rt, 3)
check(ents.set_goal(a, 40.0, 0.0), "a goal")
check(not ents.set_goal(999999, 0.0, 0.0), "no such entity")
for _ in range(10):
    frames(rt, 10)
    rec.check(rt.world_state_hash())
check(ents.set_intent(a, force=(0.0, 2.0)), "a push")
goal_tick = None
for k in range(10):
    frames(rt, 10)
    # A check is the state the frame's steps left, so it goes before this tick's verbs: a replay
    # compares it before it applies them.
    rec.check(rt.world_state_hash())
    if k == 4:
        goal_tick = app.world_clock().tick()
        check(ents.set_goal(a, 0.0, 30.0), "another goal")
        check(ents.set_wander(False), "wander off")
rec.finish(rt.world_state_hash())
ents.record(None)
check(not ents.recording(), "stopped")
raises(lambda: rt.world_trace_header(), "a world that has stepped")

trace = rec.trace()
events = [r for r in trace.records if r.kind_name() == "event"]
names = [r.name for r in events]
check(names == ["world.spawn", "entity.goal", "entity.intent", "entity.goal", "world.wander"],
      f"the verbs that took, in order: {names}")
lead = next(e for e in ents.list() if e["id"] == a)
check(lead["x"] > -30.0, f"it drove: {lead['x']}")

r = pycvc.world_trace_replay(pycvc.make_app(), trace, keep_poses=True)
check(r["matched"], r["report"])
check(r["compared"] >= 20, f"every check (the last at the end's tick): {r['compared']}")
check(r["hash"] == trace.end.hash, "the same final state")
check(len(r["poses"]) == len(r["pose_ticks"]) == r["ticks"], "a pose row per quantum")
check(r["poses"][-1].shape[1] == 5, "id, x, y, yaw, speed")

text = pycvc.world_trace_replay(pycvc.make_app(), pycvc.input_trace.parse(trace.str()))
check(text["matched"], "through its text: " + text["report"])

moved = trace.str().replace('"goal":[0,30]', '"goal":[0.5,30]')
check(moved != trace.str(), "the second goal is in the text")
m = pycvc.world_trace_replay(pycvc.make_app(), pycvc.input_trace.parse(moved))
check(not m["matched"] and m["diverged"], m["report"])
check(m["first_divergence"] > goal_tick, f"after the change ({m['first_divergence']})")

raises(lambda: pycvc.world_trace_replay(pycvc.make_app(), trace, document=os.path.join(tmp, "x")),
       "a document that isn't there")

print(f"test_pycvc_world_trace: {checks} checks passed")
