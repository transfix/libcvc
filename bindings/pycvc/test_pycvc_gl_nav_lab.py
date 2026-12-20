#!/usr/bin/env python3
"""pycvc_gl.nav_lab: libcvc's navigation policies side by side, and recorded runs played back.

Headless, in this process (no GL):
  1. --arms parses: default and NAME=PATH.cvcnav, with each file's sha256; bad ones say why;
  2. `arms` on the document's flat world, kinematic: three arms (the world's vehicles, a collision
     group each) step together, the log names each policy, the windows' tables are in the
     document's tree, and --retarget-at starts a leg on one tick in every arm;
  3. the arms do not meet: the trained arm drives as it does alone, tick for tick, from the
     seed's starts;
  4. `replay` shows at a tick what the live run showed there, cell for cell, and its transport
     steps, seeks and restarts;
  5. refusals: an arm that is not there, a file that is not a run log;
  6. scrub: a history's checkpoints deployed headless, its report; a grid world's walls as boxes;
  7. a host's pair columns and events in a log: the replay's Timeline and links (docs/NAV_LAB.md).
Offscreen (when GL is there): the ghosts and the windows, to a PNG; a replay's links and zones.
Script-style, like the other pycvc tests; self-skips (exit 0) when the running pycvc predates the
bindings.
"""

import json
import math
import os
import subprocess
import sys
import tempfile

import numpy as np
import pycvc

if not hasattr(pycvc, "nav_arms_create") or not hasattr(getattr(pycvc, "WorldEntities", None),
                                                          "begin_arms"):  # fmt: skip
    print("pycvc lacks nav_arms_create or WorldEntities.begin_arms — skipping")
    raise SystemExit(0)

from pycvc_gl import cars as C  # noqa: E402
from pycvc_gl import nav_lab as L  # noqa: E402

if not C.has_cars():
    print("pycvc lacks plant_host — skipping")
    raise SystemExit(0)

checks = 0


def check(cond, what):
    global checks
    if not cond:
        raise AssertionError(what)
    checks += 1


HERE = os.path.dirname(os.path.abspath(__file__))
TRAINED = os.path.normpath(os.path.join(HERE, "..", "..", "share", "cvc", "nav", "coef_mlp.cvcnav"))
os.environ.setdefault("CVC_ARIADNE_PATH", os.path.normpath(os.path.join(HERE, "..", "..", "src",
                                                                        "cvc", "ariadne")))
tmp = tempfile.mkdtemp(prefix="pycvc_gl_nav_lab_")

# 1. the arms
arms = L.parse_arms(f"default,trained={TRAINED}", [f"twin={TRAINED}"])
check([a["name"] for a in arms] == ["default", "trained", "twin"], "the arms in order")
check(arms[0]["uri"] == "" and len(arms[1]["sha256"]) == 64, "default has no file; trained one")
for bad, why in (("nope", "an arm is"), ("x=/no/such.cvcnav", "no policy"),
                 (f"default,a={TRAINED},a={TRAINED}", "named twice"), ("", "names no arm")):
    try:
        L.parse_arms(bad)
        raise AssertionError(f"{bad!r} was taken")
    except ValueError as e:
        check(why in str(e), f"{bad!r}: {e}")
check(L.parse_point("3, -4") == (3.0, -4.0) and L.parse_point("x") is None, "parse_point")

# 2. a live arms run, headless
log_path = os.path.join(tmp, "run.cvcrun")
code = L.main(["arms", "--headless", "--frames", "120", "--world", "flat", "--plant", "kinematic",
               "--arms", f"default,trained={TRAINED}", "--arm", f"twin={TRAINED}", "--cars", "2",
               "--retarget-at", "3.0", "--log", log_path])  # fmt: skip
check(code in (0, 3), f"arms ran: exit {code}")
log = pycvc.nav_run_log_read(log_path)
head = json.loads(pycvc.nav_run_log_header(log))
check([a["name"] for a in head["arms"]] == ["default", "trained", "twin"], "the log's arms")
check(head["arms"][1]["policy"]["sha256"] == arms[1]["sha256"], "the trained arm's sha256")
check(head["plant"] == "kinematic" and head["agents"] == 2, "kinematic, two agents per arm")
check(head["world"]["run"]["world"] == "flat", "the world's keys")
check("nav.vehicle.vmax" in head["settings"], "the settings")
check(pycvc.nav_run_log_ticks(log) == 120, "a tick a frame, headless")
a = pycvc.nav_run_log_arrays(log)
legs = pycvc.nav_run_log_legs(log)
R = math.ceil(3.0 / C.DT - 1e-9)  # the retarget's tick: the first at or past 3 s on the sim tick
check([g["tick"] for g in legs] == [0, R], f"a leg from 3 s: {[g['tick'] for g in legs]}")
check(np.all(a["goal_x"][R] == a["goal_x"][R, 0]), "every arm's goals moved on the same tick")
check(np.array_equal(a["x"][:, 1], a["x"][:, 2]), "the same policy twice: the same run")
check(np.abs(a["book.residual"]).max() < 1e-5, "the books close")

# 3. the arms do not meet: the trained arm drives as it does alone
from pycvc_gl.ariadne import Host  # noqa: E402

h = Host(mode="headless", name="nav_lab", component_paths=[C.COMPONENTS])
h.load(str(L.ARMS_DOC))
world = L.open_world(h, "flat")
check(world.kind == "flat" and abs(world.span - 193.6) < 8.0, f"the square: {world.span}")
starts, goals = L.starts_and_goals(world, 2, 0)
h.close()
start = np.asarray(head["start"], float)  # each agent's (x, y, heading), every arm's alike
check(np.allclose(start[:, :2], starts, atol=0.5), f"the arms' start is the seed's: {start}")
alone_path = os.path.join(tmp, "alone.cvcrun")
code = L.main(["arms", "--headless", "--frames", str(R), "--world", "flat", "--plant", "kinematic",
               "--arms", f"trained={TRAINED}", "--cars", "2", "--log", alone_path])  # fmt: skip
check(code in (0, 3), f"the trained arm alone: exit {code}")
b = pycvc.nav_run_log_arrays(pycvc.nav_run_log_read(alone_path))
check(np.array_equal(b["x"][:R, 0], a["x"][:R, 1]), "the trained arm, tick for tick, alone")
# --scale: the frame the world's navigators plan in, which the log keeps
framed_path = os.path.join(tmp, "framed.cvcrun")
code = L.main(["arms", "--headless", "--frames", str(R), "--world", "flat", "--plant", "kinematic",
               "--arms", f"trained={TRAINED}", "--cars", "2", "--scale", str(1.0 / 300.0),
               "--log", framed_path])  # fmt: skip
check(code in (0, 3), f"the trained arm at 1/300: exit {code}")
framed = pycvc.nav_run_log_read(framed_path)
fhead = json.loads(pycvc.nav_run_log_header(framed))
check(abs(fhead["scale"] - 1.0 / 300.0) < 1e-12, f"the log's frame: {fhead['scale']}")
check(abs(head["scale"] - C.SCALE) < 1e-12, f"0.05 by default: {head['scale']}")
c = pycvc.nav_run_log_arrays(framed)
check(not np.array_equal(c["x"][:R, 0], b["x"][:R, 0]), "another frame, another drive")
check(L.main(["arms", "--headless", "--scale", "0"]) == 2, "--scale 0: exit 2")

# 4. the replay shows what the live run showed

host = Host(mode="headless", name="nav_lab", component_paths=[C.COMPONENTS])
host.load(str(L.REPLAY_DOC))
host.set("ledger.agent", "trained")
host.set("sim.paused", "1")
view = pycvc.nav_replay_view_create(log, 2.5)
f = pycvc.nav_replay_view_update(view, host.app, host.prefix, 0.0)
want = pycvc.nav_run_log_tables(log, f["k"], 0, 1)
for key in ("arms.stats", "ledger.coef", "ledger.books", "ledger.plant"):
    check(host.get_tree(key) == want[key], f"{key} at tick {f['k']}, cell for cell")
code = L.main(["replay", log_path, "--headless", "--frames", "12", "--at", "1.0"])
check(code == 0, f"replay ran: exit {code}")
check(L.world_identity(host) == {}, "the flat world has no world id")

# 4c. a host's pair columns and events (a value per ordered pair of agents; intervals, markers)
pairs_path = os.path.join(tmp, "pairs.cvcrun")
with open(log_path) as fh:
    lines = [json.loads(line) for line in fh if line.strip()]
lines[0]["columns"]["pair"] = ["test.gap_m"]
out = [lines[0], {"event": {"tick": 10, "end": 60, "kind": "test.zone", "at": [0.0, 0.0, 12.0],
                            "label": "a zone"}},
       {"event": {"tick": 100, "kind": "test.mark", "arm": 1, "at": [5.0, 5.0]}}]  # fmt: skip
for line in lines[1:]:
    if "tick" in line and "agent" in line and line["tick"] % 5 == 1:
        line["pair"] = [[[None, [float(line["tick"])]], [[line["tick"] / 2.0], None]]
                        for _ in line["agent"]]  # fmt: skip
    out.append(line)
with open(pairs_path, "w") as fh:
    fh.write("".join(json.dumps(line, separators=(",", ":")) + "\n" for line in out))
plog = pycvc.nav_run_log_read(pairs_path)
host.set("replay.pair.column", "test.gap_m")
pv = pycvc.nav_replay_view_create(plog, 2.0)
f = pycvc.nav_replay_view_update(pv, host.app, host.prefix, 0.0)
check(host.get("replay.extras") == "1", "the Timeline shows for a log with pairs and events")
check(host.get("replay.pair.choices") == "none\ntest.gap_m", "the Links combo's choices")
check(f["pair_column"] == "test.gap_m" and len(f["links"]) == 2, f"two links: {f['links']}")
check(len(f["zones"]) == 1 and host.get("replay.now.0.kind") == "test.zone", "the zone showing")
check(host.get("replay.timeline.s") == "2", "the timeline's lanes")
code = L.main(["replay", pairs_path, "--headless", "--frames", "8", "--links", "test.gap_m",
               "--ramp", "0 #c0392b, 120 #27ae60", "--hold", "1"])  # fmt: skip
check(code == 0, f"replay of a log with pairs and events: exit {code}")

# 4b. scrub: a history's checkpoints, headless and with a report
if hasattr(pycvc, "nav_scrub_create"):
    import shutil

    hdir = os.path.join(tmp, "train")
    os.makedirs(hdir)
    shutil.copy(TRAINED, os.path.join(hdir, "coef.step000000.cvcnav"))
    with open(os.path.join(hdir, "history.jsonl"), "w") as fh:
        fh.write('{"kind":"header"}\n{"kind":"step","step":1,"loss":1.0}\n'
                 '{"kind":"checkpoint","step":0,"blob":"coef.step000000.cvcnav"}\n')  # fmt: skip
    report = os.path.join(tmp, "scrub.json")
    code = L.main(["scrub", os.path.join(hdir, "history.jsonl"), "--headless", "--frames", "5",
                   "--agents", "2", "--ticks", "40", "--report", report])  # fmt: skip
    check(code == 0, f"scrub ran: exit {code}")
    check(json.load(open(report))["schema"] == "cvc.nav.scrub/v1", "the scrub report")
    check(L.main(["scrub", os.path.join(tmp, "none.jsonl"), "--headless"]) == 2, "no history")
    occ = np.zeros((5, 7), np.uint8)
    occ[2, 1:4] = 1
    w = L.grid_world(occ, (0.0, 0.0, 6.0, 4.0))
    b = w.info["boxes"]
    check(len(b) == 1 and b[0][:4] == (0.5, 1.5, 3.5, 2.5), f"a run, a box: {b}")

# 5. refusals
check(L.main(["arms", "--headless", "--arms", "x=/no/such.cvcnav"]) == 2, "no such arm: exit 2")
bad = os.path.join(tmp, "bad.cvcrun")
with open(bad, "w") as fh:
    fh.write("{}\n")
check(L.main(["replay", bad, "--headless"]) == 2, "not a run log: exit 2")
check(L.main([]) == 2 and L.main(["what"]) == 2, "no command: exit 2")

# offscreen: the ghosts and the windows
png = os.path.join(tmp, "arms.png")
argv = ["arms", "--offscreen", "--frames", "40", "--world", "flat", "--arms",
        f"default,trained={TRAINED}", "--png", png]
r = subprocess.run([sys.executable, "-c", "import sys; from pycvc_gl import nav_lab; "
                    f"sys.exit(nav_lab.main({argv!r}))"],
                   capture_output=True, text=True, timeout=600, cwd=tmp)  # fmt: skip
if r.returncode == 0 and os.path.exists(png):
    check(os.path.getsize(png) > 1000, "the offscreen frame")
    # a replay's links and zones drawn
    png = os.path.join(tmp, "pairs.png")
    argv = ["replay", pairs_path, "--offscreen", "--frames", "20", "--at", "2.0", "--png", png]
    r = subprocess.run([sys.executable, "-c", "import sys; from pycvc_gl import nav_lab; "
                        f"sys.exit(nav_lab.main({argv!r}))"],
                       capture_output=True, text=True, timeout=600, cwd=tmp)  # fmt: skip
    check(r.returncode == 0 and os.path.getsize(png) > 1000,
          f"the replay's links and zones, offscreen: {r.returncode} {r.stderr[-400:]}")  # fmt: skip
else:
    print(f"offscreen skipped (no GL here?): {r.returncode} {r.stderr[-400:]}")

print(f"test_pycvc_gl_nav_lab: {checks} checks passed")
