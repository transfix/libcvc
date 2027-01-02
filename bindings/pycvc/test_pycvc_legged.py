#!/usr/bin/env python3
"""pycvc's Go2 lab (docs/MUJOCO.md, "The Go2 lab"; docs/LEGGED_POLICY.md): pycvc.legged_robot,
pycvc.legged_plant and policy files, from Python.

Checks:
  1. a converted policy file reads back (legged_policy_info) and computes torch's actions
     (legged_policy_forward, against src/cvc/tests/data/legged_policies/expected.json);
  2. without MuJoCo in the build the robot raises; with it, the rest:
  3. the Go2 stands under the stand-in: its height, upright, four feet carrying its weight;
  4. it walks the command it is given, and its energy books and cost of transport add up;
  5. a 150 N push for 100 ms on its base: it recovers;
  6. the joints directly (targets, torques), and back to the controller;
  7. a snapshot replays to the bit; a converted policy drives it;
  8. a sim_world's agents on Go2s (legged_plant): they walk toward their goals;
  9. bad input raises: an unknown gait option, a policy and a gait together, the wrong count.
CVC_MUJOCO_MENAGERIE_DIR names the Menagerie (CMake sets it). Script style, like the other pycvc
tests; self-skips (exit 0) when the running pycvc predates the binding or no Menagerie is given.
On Windows, CVC_DLL_DIRS (os.pathsep-separated) names the directories pycvc's DLLs load from.
"""

import json
import os
import sys

if sys.platform == "win32":
    for _d in os.environ.get("CVC_DLL_DIRS", "").split(os.pathsep):
        if _d and os.path.isdir(_d):
            os.add_dll_directory(_d)

import numpy as np
import pycvc

if not hasattr(pycvc, "legged_robot"):
    print("pycvc lacks legged_robot — skipping")
    raise SystemExit(0)

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, "..", "..", "src", "cvc", "tests", "data", "legged_policies")
checks = 0


def check(cond, what):
    global checks
    if not cond:
        raise AssertionError(what)
    checks += 1


def expect_raises(fn, what):
    global checks
    try:
        fn()
    except (RuntimeError, ValueError, TypeError):
        checks += 1
        return
    raise AssertionError(what + ": no error raised")


# 1. Policy files, no MuJoCo needed.
expected = json.load(open(os.path.join(DATA, "expected.json")))
for name in ("mlp", "lstm", "gru"):
    path = os.path.join(DATA, name + ".json")
    info = pycvc.legged_policy_info(path)
    check(info["inputs"] == 48 and info["outputs"] == 12 and info["observation_size"] == 48,
          f"{name}: 48 -> 12 ({info})")
    check(info["recurrent"] == (name != "mlp"), f"{name}: recurrent")
    check(info["joints"][0] == "FL_hip_joint" and info["control_period"] == 0.02, f"{name}: spec")
    got = np.array(pycvc.legged_policy_forward(path, expected["inputs"]))
    err = float(np.max(np.abs(got - np.array(expected[name]))))
    check(err < 2e-5, f"{name}: torch's actions (max error {err:.2e})")
    print(f"  {name}: torch's actions, max error {err:.1e}")
expect_raises(lambda: pycvc.legged_policy_info(os.path.join(DATA, "expected.json")), "not a policy")

menagerie = os.environ.get("CVC_MUJOCO_MENAGERIE_DIR", "")
model = os.path.join(menagerie, "unitree_go2", "scene.xml")

# 2. Without MuJoCo, the robot refuses.
if not pycvc.mujoco_available():
    expect_raises(lambda: pycvc.legged_robot(model), "no MuJoCo: the robot refuses")
    print(f"pycvc legged: {checks} checks passed (no MuJoCo in this build)")
    raise SystemExit(0)
if not menagerie or not os.path.isfile(model):
    print("no CVC_MUJOCO_MENAGERIE_DIR — skipping the robot")
    raise SystemExit(0)

# 3. Standing.
go2 = pycvc.legged_robot(model)
check(go2.controller_name() == "go2-gait" and go2.joints() == 12, "the stand-in on 12 joints")
check(go2.joint_names()[:3] == ["FL_hip_joint", "FL_thigh_joint", "FL_calf_joint"], "joint order")
go2.step(100)
s = go2.state()
feet = go2.feet()
fz = sum(f["force"][2] for f in feet)
check(abs(s["height"] - 0.26) < 0.02 and s["up_z"] > 0.995 and not s["fallen"], f"standing ({s})")
check(all(f["down"] for f in feet), "four feet down")
check(go2.body_contacts() == 0 and go2.trunk_contacts() == 0, "nothing but feet on the ground")
check(abs(fz - go2.mass() * 9.80665) < 0.05 * go2.mass() * 9.80665, f"feet carry its weight ({fz:.1f} N)")
check(go2.joint_angles().shape == (12,) and not go2.joint_angles().flags.writeable, "read-only arrays")
print(f"  standing: height {s['height']:.3f} m, ground force {fz:.1f} N")

# 4. Walking, energy.
kept = go2.set_command(0.4, 0.0, 0.0)
check(kept == (0.4, 0.0, 0.0), f"the command kept ({kept})")
e0, d0 = go2.energy(), go2.distance()
go2.step(250)
s, e1 = go2.state(), go2.energy()
vx = s["heading_velocity"][0]
check(abs(vx - 0.4) < 0.1 and not s["fallen"], f"walks 0.4 m/s ({vx:.3f})")
check(abs(e1["total"] - (e1["motors"] + e1["copper"] + e1["idle"])) < 1e-9, "the books add up")
check(e1["total"] > e0["total"] and go2.distance() - d0 > 1.0, "it drew energy and went")
cot = go2.cost_of_transport()
check(0.2 < cot < 5.0, f"cost of transport ({cot:.2f})")
print(f"  walking: {vx:.3f} m/s, cost of transport {cot:.2f}, {go2.power():.0f} W now")

# 5. A push.
go2 = pycvc.legged_robot(model)
go2.step(50)
go2.push(go2.base_body(), (0.0, 150.0, 0.0), duration=0.1)
check(go2.push_force() == (0.0, 150.0, 0.0), "the push acts")
fell = False
for _ in range(150):
    go2.step()
    fell = fell or go2.fallen()
s = go2.state()
check(not fell and s["up_z"] > 0.9 and s["height"] > 0.2, f"recovers from 150 N for 100 ms ({s})")
check(go2.push_force() == (0.0, 0.0, 0.0), "the push ended")

# 6. The joints directly.
pose = list(go2.joint_angles())
go2.set_joint_targets(pose)
check(go2.driving() == "targets", "driving targets")
go2.step(25)
check(go2.state()["height"] > 0.2, "its targets hold it")
go2.set_joint_torques([0.0] * 12)
go2.step(100)
check(go2.driving() == "torques" and go2.state()["height"] < 0.15, "limp, it folds")
go2.reset()
check(go2.driving() == "controller", "reset: the controller again")
expect_raises(lambda: go2.set_joint_targets([0.0]), "the wrong count")

# 7. Snapshots; a policy.
go2.step(20)
go2.set_command(0.3, 0.0, 0.3)
snap = go2.save()
go2.step(40)
a = go2.digest()
go2.restore(snap)
go2.step(40)
check(go2.digest() == a, "a snapshot replays to the bit")
pol = pycvc.legged_robot(model, policy=os.path.join(DATA, "mlp.json"))
check(pol.controller_name() == "fixture mlp" and pol.observation().shape == (48,), "a policy drives it")
pol.step(10)
check(pol.state()["steps"] == 100, "10 periods of 10 steps")

# 8. nav on Go2s: test_pycvc_physics.py's sim_world (81 x 81 one-metre cells, scale 0.05), one
# agent 3 m west of the centre walking to 6 m east.
S = 0.05
occ = np.zeros((81, 81), np.uint8)
sim = pycvc.nav_sim_world_create(
    occ, occ, "", np.array([[-3 * S, 0.0]], np.float32), np.array([[6 * S, 0.0]], np.float32),
    np.ones((1, 3), np.float32), 81, 81, -40.0, -40.0, 40.0, 40.0, 0.0, 0.0, S,
    60.0, 240, 6.283185307179586, 0.15, 0.35, 0.06, 0.4, 0.165, 0.6, 0.12, 0.12, 0.8, 6, 1,
    0.2, 4, 1, 2.2, -1.4, 8.0, 1, 0.5, 0.15, 4.0)
plant = pycvc.legged_plant(model)
pycvc.nav_sim_world_set_plant(sim, plant)
check(pycvc.nav_sim_world_plant_kind(sim) == "legged" and plant.size() == 1, "a legged plant")
for _ in range(100):
    pycvc.nav_sim_world_step(sim)
east = plant.state(0)["position"][0] + 3.0
check(east > 1.0 and plant.righted(0) == 0, f"the Go2 walked toward its goal ({east:.2f} m)")
check(plant.energy_step(0) > 0.0 and len(plant.feet(0)) == 4, "its energy and feet")
print(f"  nav on a Go2: {east:.2f} m east in 6 s, command {plant.robot_command(0)}")
pycvc.nav_sim_world_set_plant(sim, None)

# 8b. ... in a Jolt world with a wall 1.5 m ahead of it (its face at x -1.5) that nav's grid does
# not have: the Go2 meets the wall's face through its contact slots and stops short of it.
if "jolt" in pycvc.physics_backends() and pycvc.physics_backend_info("jolt")["available"]:
    w = pycvc.physics_world()  # jolt, 0.01 s: six steps a 0.06 s tick
    w.add_box((40.0, 40.0, 0.5), (0.0, 0.0, -0.5), motion="static")
    w.add_box((0.2, 1.5, 0.75), (-1.3, 0.0, 0.75), motion="static")
    sim = pycvc.nav_sim_world_create(
        occ, occ, "", np.array([[-3 * S, 0.0]], np.float32), np.array([[6 * S, 0.0]], np.float32),
        np.ones((1, 3), np.float32), 81, 81, -40.0, -40.0, 40.0, 40.0, 0.0, 0.0, S,
        60.0, 240, 6.283185307179586, 0.15, 0.35, 0.06, 0.4, 0.165, 0.6, 0.12, 0.12, 0.8, 6, 1,
        0.2, 4, 1, 2.2, -1.4, 8.0, 1, 0.5, 0.15, 4.0)
    walled = pycvc.legged_plant(model, world=w, ground_friction=[0.9])
    pycvc.nav_sim_world_set_plant(sim, walled)
    began = 0
    for _ in range(100):
        pycvc.nav_sim_world_step(sim)
        began += walled.static_contacts_step(0)
    x = walled.state(0)["position"][0]
    check(began > 0 and x < -1.6, f"the wall stops the Go2 ({x:.2f} m, {began} touches begun)")
    touched = walled.touches(0)
    check(all(t["static"] and t["robot"] is None for t in touched), "touches name the wall")
    check(walled.ground_friction(0) == [0.9], "the ground's friction, as given")
    expect_raises(lambda: pycvc.legged_plant(model, terrain_surfaces="ice"), "a string for names")
    print(f"  a Go2 at a wall: its base at x {x:.2f}, the face at -1.50")
    pycvc.nav_sim_world_set_plant(sim, None)

# 9. Bad input.
expect_raises(lambda: pycvc.legged_robot(model, gait={"speed": 1.0}), "an unknown gait option")
expect_raises(lambda: pycvc.legged_robot(model, policy=os.path.join(DATA, "mlp.json"), gait={"kp": 90.0}),
              "a policy and a gait")
expect_raises(lambda: pycvc.legged_robot(model).observation(), "the stand-in has no observation")

print(f"pycvc legged: {checks} checks passed")
