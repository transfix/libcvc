#!/usr/bin/env python3
"""Write tests/data/g1_rlgym_walk_trace.json: mjchar's numpy G1 walker, step by step.

The reference for physics_g1_walk_test's parity check (cvc::physics::g1_walk_controller against
mjchar.locomotion.Walker). The Menagerie G1 walks under mjchar's g1-rlgym policy (unitree_rl_gym's
LSTM, BSD-3-Clause) for 300 control periods (6 s at 50 Hz) through a schedule of commands, the
integral term on. Each period records what the controller read and what it wrote:

  in:  target   the command asked for, after Walker.set_command's clipping (vx, vy, wz)
       R        the pelvis's rotation, world from pelvis, row-major (MuJoCo's xmat, as read)
       v, w     the free joint's velocity: linear (world axes), angular (pelvis axes)
       q, dq    the 12 leg joints' angles and speeds (Menagerie order)
  out: measured the pelvis's heading-frame velocity the integral term read
       command  what the policy was given (the ramped target plus the integral term, clipped)
       targets  the 12 leg joints' position targets the servos got

Every number is the float64 Python held, written as repr (the shortest string that reads back to
the same double). Generated once, outside CI:

  PYTHONPATH=<mujoco-characters>/src python gen_g1_walk_trace.py [--scene <menagerie>/unitree_g1/scene.xml]

with mujoco-characters 0.2.0 (cvcpkg: `cvcpkg install mujoco-characters`, which brings the mujoco
Python package and the Menagerie). The walk itself is MuJoCo's and differs from build to build;
the parity test replays the recorded inputs, so only the controller's arithmetic is compared.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path

import mujoco
import numpy as np
from mjchar import locomotion as L

STEPS = 300
# (control period, command asked for). Two of them are past the policy's range and get clipped.
SCHEDULE = [(0, (0.0, 0.0, 0.0)), (50, (0.8, 0.0, 0.0)), (125, (0.4, 0.7, 0.6)),
            (200, (-0.4, 0.0, -0.5)), (250, (0.0, 0.0, 0.0))]


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scene", type=Path, default=None, help="the Menagerie's unitree_g1/scene.xml")
    ap.add_argument("--mjchar-commit", default="356369f2", help="the mujoco-characters commit used")
    ap.add_argument("--out", type=Path,
                    default=Path(__file__).resolve().parent / "data" / "g1_rlgym_walk_trace.json")
    a = ap.parse_args()
    if a.scene is None:
        from mjchar.robots import menagerie_root

        a.scene = menagerie_root() / "unitree_g1" / "scene.xml"

    m = mujoco.MjModel.from_xml_path(str(a.scene))
    w = L.Walker(m, "g1-rlgym")  # the integral term on, the policy's default
    d = mujoco.MjData(m)
    w.reset(d)
    legs = np.arange(12)  # LEG_JOINTS are G1_JOINTS[:12]

    seen = {}
    act, measured = w.policy.act, w.measured

    def act_spy(s, cmd):
        seen["command"] = np.array(cmd, float)
        return act(s, cmd)

    def measured_spy(data):
        seen["measured"] = measured(data)
        return seen["measured"]

    w.policy.act, w.measured = act_spy, measured_spy

    schedule = dict(SCHEDULE)
    rows = []
    for k in range(STEPS):
        if k in schedule:
            w.set_command(*schedule[k])
        v = d.qvel[w.root_v:w.root_v + 6]
        row = {
            "k": k,
            "target": w.target.tolist(),
            "R": d.xmat[w.pelvis].tolist(),
            "v": v[0:3].tolist(),
            "w": v[3:6].tolist(),
            "q": d.qpos[w.qadr[legs]].tolist(),
            "dq": d.qvel[w.vadr[legs]].tolist(),
        }
        w.control(d)
        row["measured"] = seen["measured"].tolist()
        row["command"] = seen["command"].tolist()
        row["targets"] = d.ctrl[w.act[legs]].tolist()
        rows.append(row)
        for _ in range(w.nsub):
            mujoco.mj_step(m, d)
        w.steps += 1
        if w.fallen(d):
            raise SystemExit(f"the walker fell at period {k}; the trace would not be a walk")

    import importlib.metadata as md

    try:
        mjchar_version = md.version("mujoco-characters")
    except md.PackageNotFoundError:
        mjchar_version = "source"
    out = {
        "about": "mjchar.locomotion.Walker (g1-rlgym, integral term on) on the Menagerie G1, one "
                 "row per 20 ms control period; see src/cvc/tests/gen_g1_walk_trace.py",
        "policy": "g1-rlgym",
        "policy_source": "unitreerobotics/unitree_rl_gym @ 276801e4, deploy/pre_train/g1/motion.pt "
                         "(BSD-3-Clause)",
        "mjchar": f"{mjchar_version} ({a.mjchar_commit})",
        "mujoco": mujoco.__version__,
        "numpy": np.__version__,
        "scene": "mujoco-menagerie/unitree_g1/scene.xml",
        "ctrl_dt": w.policy.ctrl_dt,
        "schedule": [[k, list(c)] for k, c in SCHEDULE],
        "end": {"pelvis_xy": d.qpos[w.root_q:w.root_q + 2].tolist(), "heading": w.heading(d)},
    }
    # The header as JSON, then one period per line, so a regenerated trace diffs by period.
    head = ",\n".join(f" {json.dumps(k)}: {json.dumps(v)}" for k, v in out.items())
    body = ",\n".join(json.dumps(r, separators=(",", ":")) for r in rows)
    a.out.parent.mkdir(parents=True, exist_ok=True)
    a.out.write_text(f'{{\n{head},\n "steps": [\n{body}\n ]\n}}\n', encoding="utf-8",
                     newline="\n")
    json.loads(a.out.read_text(encoding="utf-8"))  # it still parses
    print(f"wrote {a.out}: {len(rows)} periods, ended at {out['end']}")


if __name__ == "__main__":
    main()
