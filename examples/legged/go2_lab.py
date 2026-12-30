#!/usr/bin/env python3
"""The C-PHAST Go2 lab from Python (docs/MUJOCO.md, "The Go2 lab"): the Unitree Go2 in MuJoCo on
libcvc, under the stand-in trot or a converted checkpoint (docs/LEGGED_POLICY.md).

Three experiments:

  walk   walk a velocity command and report tracking, power and the cost of transport
  push   push the standing Go2 with N newtons for T ms and report whether it recovers
  table  the push-recovery table: the largest push it recovers from, by direction and duration

  python examples/legged/go2_lab.py walk --command 0.4 0 0.3 --seconds 6
  python examples/legged/go2_lab.py push --newtons 150 --ms 100 --direction left
  python examples/legged/go2_lab.py table --csv pushes.csv
  python examples/legged/go2_lab.py walk --policy go2_flat.json     # a trained policy instead

A checkpoint is converted once with tools/legged_policies/convert_policy.py; the lab then runs it
with libcvc's own evaluator (no torch). --menagerie (or CVC_MUJOCO_MENAGERIE) names cvcpkg's
mujoco-menagerie (<prefix>/share/mujoco-menagerie). Needs a pycvc built with CVC_WITH_MUJOCO and
Python 3.11 or newer.
"""

from __future__ import annotations

import argparse
import csv
import os
import sys
import time

if sys.version_info < (3, 11):
    sys.exit("go2_lab.py needs Python 3.11 or newer")

if sys.platform == "win32":
    for _d in os.environ.get("CVC_DLL_DIRS", "").split(os.pathsep):
        if _d and os.path.isdir(_d):
            os.add_dll_directory(_d)

import pycvc  # noqa: E402

DIRECTIONS = {"left": (0.0, 1.0, 0.0), "right": (0.0, -1.0, 0.0), "forward": (1.0, 0.0, 0.0),
              "backward": (-1.0, 0.0, 0.0)}


def robot(args, **kw):
    return pycvc.legged_robot(args.model, policy=args.policy or "", **kw)


def walk(args) -> int:
    go2 = robot(args)
    go2.step(25)  # settle standing
    kept = go2.set_command(*args.command)
    print(f"{go2.controller_name()}: command {kept} (range {go2.command_range()})")
    periods = round(args.seconds / go2.control_period())
    t0, e0, d0 = time.perf_counter(), go2.energy(), go2.distance()
    print(f"{'t':>6} {'vx':>7} {'vy':>7} {'wz':>7} {'height':>7} {'up_z':>6} {'W':>7} feet")
    for k in range(periods):
        go2.step()
        if (k + 1) % round(0.5 / go2.control_period()) == 0:
            s = go2.state()
            v = s["heading_velocity"]
            feet = "".join("x" if f["down"] else "." for f in go2.feet())
            print(f"{s['time']:6.2f} {v[0]:7.3f} {v[1]:7.3f} {v[2]:7.3f} {s['height']:7.3f} "
                  f"{s['up_z']:6.3f} {go2.power():7.1f} {feet}")
    wall = time.perf_counter() - t0
    e1, d = go2.energy(), go2.distance() - d0
    drawn = e1["total"] - e0["total"]
    span = e1["time"] - e0["time"]
    print(f"drew {drawn:.0f} J in {span:.1f} s ({drawn / span:.1f} W: motors "
          f"{(e1['motors'] - e0['motors']) / span:.1f}, copper {(e1['copper'] - e0['copper']) / span:.1f}, "
          f"idle {(e1['idle'] - e0['idle']) / span:.1f}), went {d:.2f} m")
    if d > 0.1:
        print(f"cost of transport {drawn / (go2.mass() * 9.80665 * d):.2f}")
    print(f"{span / wall:.0f}x real time")
    return 1 if go2.fallen() else 0


def push_once(args, newtons, ms, direction):
    go2 = robot(args)
    go2.step(50)
    u = DIRECTIONS[direction]
    go2.push(go2.base_body(), tuple(newtons * c for c in u), duration=ms / 1000.0)
    fell, min_up = False, 1.0
    for _ in range(150):
        go2.step()
        s = go2.state()
        min_up = min(min_up, s["up_z"])
        fell = fell or s["fallen"]
    s = go2.state()
    ok = not fell and s["up_z"] > 0.9 and s["height"] > 0.2
    return ok, min_up, s


def push(args) -> int:
    ok, min_up, s = push_once(args, args.newtons, args.ms, args.direction)
    print(f"{args.newtons:.0f} N {args.direction} for {args.ms:.0f} ms: "
          f"{'recovered' if ok else 'fell'} (min up_z {min_up:.3f}, height {s['height']:.3f} m)")
    return 0 if ok else 1


def table(args) -> int:
    rows = []
    durations = [50, 100, 200, 400]
    print(f"{'direction':>10} " + " ".join(f"{d:>6} ms" for d in durations))
    for direction in ("left", "forward", "backward"):
        best = []
        for ms in durations:
            n_ok = 0
            for n in range(25, 801, 25):
                if not push_once(args, n, ms, direction)[0]:
                    break
                n_ok = n
            best.append(n_ok)
            rows.append({"direction": direction, "ms": ms, "newtons": n_ok, "impulse_Ns": n_ok * ms / 1000.0})
        print(f"{direction:>10} " + " ".join(f"{b:>6} N " for b in best))
    if args.csv:
        with open(args.csv, "w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=list(rows[0]))
            w.writeheader()
            w.writerows(rows)
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--menagerie", default=os.environ.get("CVC_MUJOCO_MENAGERIE", ""))
    ap.add_argument("--policy", help="a converted checkpoint (cvc-legged-policy/1 JSON)")
    # The same two after the experiment's name (walk --policy f.json); given there, they win.
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--menagerie", default=argparse.SUPPRESS)
    common.add_argument("--policy", default=argparse.SUPPRESS,
                        help="a converted checkpoint (cvc-legged-policy/1 JSON)")
    sub = ap.add_subparsers(dest="what", required=True)
    w = sub.add_parser("walk", parents=[common])
    w.add_argument("--command", nargs=3, type=float, default=[0.4, 0.0, 0.0], metavar=("VX", "VY", "WZ"))
    w.add_argument("--seconds", type=float, default=6.0)
    p = sub.add_parser("push", parents=[common])
    p.add_argument("--newtons", type=float, default=150.0)
    p.add_argument("--ms", type=float, default=100.0)
    p.add_argument("--direction", choices=sorted(DIRECTIONS), default="left")
    t = sub.add_parser("table", parents=[common])
    t.add_argument("--csv")
    args = ap.parse_args(argv)
    if not pycvc.mujoco_available():
        sys.exit("this pycvc has no MuJoCo (CVC_WITH_MUJOCO)")
    args.model = os.path.join(args.menagerie, "unitree_go2", "scene.xml")
    if not os.path.isfile(args.model):
        sys.exit(f"no Go2 at {args.model}: give --menagerie <prefix>/share/mujoco-menagerie")
    return {"walk": walk, "push": push, "table": table}[args.what](args)


if __name__ == "__main__":
    sys.exit(main())
