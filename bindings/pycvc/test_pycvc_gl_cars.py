#!/usr/bin/env python3
"""pycvc_gl.cars: N Ackermann cars that a controller of yours drives, and its Ariadne template.

Headless, in this process (no GL):
  1. the worlds: a flat square, a generated world (pycvc.generate_world) and a city from the data
     store (a city bundle in a temp directory) each give an occupancy grid, a signed distance and a
     terrain height;
  2. Cars on nav's bicycle: a straight run is the bicycle's, commands are held to the limits, a NaN
     leaves a car to the navigator, ranges see the wall, a car in another counts as touching;
  3. the settings live in the state tree: settings() lists libcvc's keys with their units and
     ranges, nav.vehicle.vmax set there caps the speed, and (with Jolt) nav_plant.vehicle switches
     the plant live, the cars keeping their poses;
  4. the navigator baseline drives and reports its coefficients;
  5. rollout, local_raster and CarsLog (npz and csv);
  6. the template, run headless: it logs states, commands, coefficients, rasters and the effective
     settings; it drives on a generated world and on a city loaded by --uri; --min-arrivals and a
     controller that raises set the exit code; --copy writes cars.py and cars.ari; CoPH's fleet
     (Cars(coph=...), --controller coph) drives the cars natively and logs each car's account;
  7. the pieces another host reuses: cars.ari's panels come from cars_panels.ari by cvc://, a
     state from a host's own arrays (state_from) goes in a CarsLog, the rasters and pictures, the
     coefficient plots, Cars at given starts and goals, add_args and apply_settings, save_log's
     meta and exit_code;
  8. GymCars: the template's controller in a world document (pycvc.WorldGym): the gym's world as a
     World, the state a CarsState, the navigator's baseline, new goals, a rollout, and --gym
     headless.
Script-style, like the other pycvc tests; self-skips (exit 0) when the running pycvc predates the
bindings pycvc_gl.cars needs.
"""

import json
import math
import os
import shutil
import sys
import tempfile

import numpy as np

from pycvc_gl import cars as C

if not C.has_cars():
    print("pycvc lacks nav_sim_world_override / plant_host — skipping")
    raise SystemExit(0)

import pycvc  # noqa: E402

from pycvc_gl import cars_template as T  # noqa: E402

checks = 0


def check(cond, what):
    global checks
    if not cond:
        raise AssertionError(what)
    checks += 1


TMP = tempfile.mkdtemp(prefix="pycvc_gl_cars_")


def city_bundle(path, half=100.0, n=41):
    """A city bundle with a gentle slope and no buildings: terrain.json alone."""
    os.makedirs(path, exist_ok=True)
    grid = [[0.02 * (r - n // 2) for _ in range(n)] for r in range(n)]
    with open(os.path.join(path, "terrain.json"), "w") as f:
        json.dump({"bounds": {"min_x": -half, "min_y": -half, "max_x": half, "max_y": half},
                   "rows": n, "cols": n, "grid": grid}, f)  # fmt: skip
    return path


try:
    # 1. the worlds
    flat = C.flat_world(4.84)
    check(
        flat.occ[0].all() and not flat.occ[flat.occ.shape[0] // 2, flat.occ.shape[1] // 2],
        "the flat square: walled, open inside",
    )
    check(flat.sdf.max() > 50.0 and flat.sdf[0, 0] <= 0.0, "its signed distance")
    gen = C.world_from_generated(C.generate({"seed": 3, "half": 150, "buildings": 10, "trees": 0,
                                             "rocks": 0, "amp": 10}, app=pycvc.make_app()))  # fmt: skip
    check(
        gen.kind == "generated" and gen.info["seed"] == 3 and gen.geometry is not None,
        "a generated world",
    )
    check(0.0 < gen.occ.mean() < 0.9 and not math.isnan(gen.z(0.0, 0.0)), "its grid and terrain")
    app = pycvc.make_app()
    pycvc.data_load(app, city_bundle(os.path.join(TMP, "town")), decoder="city_bundle", name="city",
                    prefix="doc")  # fmt: skip
    town = C.world_from_data(app, "doc.data.city")
    check(
        town.kind == "data" and town.bounds == (-100.0, -100.0, 100.0, 100.0),
        "a city from the store",
    )
    rise = town.z(0.0, -50.0) - town.z(0.0, 50.0)  # terrain.json's row 0 is the north edge
    check(abs(rise - 0.4) < 0.1, f"its terrain (a {rise:.2f} m rise over 100 m)")

    # 2. Cars on nav's bicycle
    cars = C.Cars(flat, 2, "kinematic", seed=1)
    s = cars.state()
    x0, y0, h0 = s.x.copy(), s.y.copy(), s.heading.copy()
    for _ in range(20):
        s = cars.step([0.0, 0.0], [1.0, 1.0])
    t = 20 * C.DT  # 1.17 s at libcvc's 7/120 s tick
    check(np.allclose(s.speed, t, atol=1e-4), f"1 m/s^2 for {t:.2f} s: {t:.2f} m/s ({s.speed})")
    check(np.allclose(np.hypot(s.x - x0, s.y - y0), 0.5 * t * t, atol=0.03),
          f"{0.5 * t * t:.2f} m covered")
    check(np.allclose(s.heading, h0, atol=1e-6), "straight")
    s = cars.step([5.0, 5.0], [100.0, 100.0])
    check(
        np.allclose(cars.last_command[0], s.max_steer)
        and np.allclose(cars.last_command[1], s.max_accel),
        "held to the lock and the acceleration",
    )
    cars.step([np.nan, 0.0], [np.nan, 0.0])
    check(np.isnan(cars.last_command[0][0]), "a NaN leaves the car to the navigator")
    ahead = s.ranges[:, np.argmin(np.abs(s.ray_angles))]
    check((ahead <= s.range_max).all() and (ahead > 0).all(), "the ranges")
    near = C.collisions(flat, np.array([0.0, 1.0]), np.array([0.0, 0.5]), np.zeros(2),
                        np.full(2, 4.84), np.full(2, 2.18), np.full(2, 3.3))  # fmt: skip
    check(near.all(), "two cars on top of each other touch")

    # 3. the settings, live in the state tree
    app = pycvc.make_app()
    cars = C.Cars(flat, 2, "kinematic", seed=2, app=app, prefix="cars")
    rows = {d["path"]: d for d in C.settings(app, "cars")}
    check(
        rows["nav.vehicle.vmax"].get("unit") == "m/s" and "max" in rows["nav.vehicle.vmax"],
        "settings() lists libcvc's keys with their units and ranges",
    )
    check(rows["nav_plant.vehicle"]["value"] == "kinematic", "the plant is a setting too")
    pycvc.state_set(app, "cars.nav.vehicle.vmax", "3")
    cars.pull()
    s = cars.state()
    for _ in range(100):
        s = cars.step([0.0, 0.0], [2.0, 2.0])
    check(np.allclose(s.speed, 3.0, atol=0.05), f"nav.vehicle.vmax caps the speed ({s.speed})")
    if pycvc.plant_host.available():
        pos = s.pos.copy()
        pycvc.state_set(app, "cars.nav_plant.vehicle", "roboracer")
        cars.pull()
        s = cars.step([0.0, 0.0], [0.0, 0.0])
        check(s.driving == "roboracer" and s.length.max() < 1.0, "switched to RoboRacers, live")
        check(np.allclose(s.pos, pos, atol=0.3), "the cars keep their poses")
        for _ in range(30):
            s = cars.step([0.0, 0.0], [-1.5, -1.5])
        check((s.speed < -0.05).all(), f"a negative acceleration from rest backs up ({s.speed})")
    else:
        print("Jolt is not available — skipping the live plant switch")

    # 4. the navigator baseline
    nav = C.Cars(flat, 3, "kinematic", seed=4, navigator=True)
    d0 = nav.state().goal_dist.copy()
    for _ in range(200):
        s = nav.step_navigator()
    check((s.goal_dist < d0).sum() >= 2, "the navigator drives toward the goals")
    check(
        {"alpha", "beta", "potential"} <= set(s.nav),
        f"and reports its coefficients ({sorted(s.nav)})",
    )

    # 5. rollout, rasters, the log
    cars = C.Cars(flat, 3, "kinematic", seed=5)
    s = cars.state()
    p = dict(T.PARAMS)
    paths = C.rollout(T.controller, s, p, flat, steps=20, every=2)
    check(paths.shape == (3, 11, 2) and np.allclose(paths[:, 0], s.pos), "rollout's paths")
    r = C.local_raster(flat, s.x[0], s.y[0], s.heading[0], 60.0, 32)
    check(r["occ"].shape == (32, 32) and r["sdf"].dtype.kind == "f", "local_raster")
    check(C.colorize(r["sdf"], occ=r["occ"]).shape == (32, 32, 3), "colorize")
    log = C.CarsLog()
    for _ in range(5):
        steer, accel, info = T.controller(s, p)
        s = cars.step(steer, accel)
        log.record(s, cars.last_command)
        log.coeffs(info["coeffs"], s.n)
    log.raster(s.t, sdf=r["sdf"])
    log.meta["note"] = "test"
    z = np.load(log.save(os.path.join(TMP, "log.npz")))
    check(z["x"].shape == (5, 3) and z["coef_target speed"].shape == (5, 3), "the log's arrays")
    check(
        z["raster_sdf"].shape == (1, 32, 32) and json.loads(str(z["meta"]))["note"] == "test",
        "its rasters and meta",
    )
    rows = open(log.save(os.path.join(TMP, "log.csv"))).read().splitlines()
    check(rows[0].startswith("tick,t,car,x,y") and len(rows) == 1 + 5 * 3, "the csv")

    # 6. the template, headless: its cars are its own document's world's vehicles (HostCars, OW7k)
    out = os.path.join(TMP, "run.npz")
    rc = C.run(T.controller, T.PARAMS, cost=T.cost,
               argv=["--headless", "--frames", "40", "--world", "flat", "--log", out,
                     "--raster-every", "10", "--set", "ctl.speed=0.5"])  # fmt: skip
    check(rc == 0, f"a headless run (exit {rc})")
    z = np.load(out)
    meta = json.loads(str(z["meta"]))
    check(z["x"].shape == (40, 6) and z["raster_sdf"].shape[1:] == (96, 96), "states and rasters")
    check(
        z["raster_plan"].shape[1:3] == (6, max(2, int(3.0 / C.DT)) // 2 + 1)  # 3 s, every 2nd tick
        and "coef_heading error" in z.files,
        "predicted paths and coefficients",
    )
    check(
        meta["ctl"]["speed"] == "0.5"
        and "nav.vehicle.vmax" in meta["settings"]
        and meta["run"]["world"] == "flat",
        "the effective settings",
    )
    out = os.path.join(TMP, "gen.npz")
    rc = C.run(T.controller, T.PARAMS, argv=["--headless", "--frames", "10", "--world", "generated",
                                             "--set", "world.half=150", "--set", "world.trees=0",
                                             "--set", "world.seed=9", "--log", out])  # fmt: skip
    meta = json.loads(str(np.load(out)["meta"]))
    w = meta["world"]
    check(
        rc == 0
        and w["source"] == "generated"
        and w["params"]["seed"] == "9"
        and w["params"]["half"] == "150"
        and abs(w["bounds"][2] - w["bounds"][0] - 300.0) < 20.0,
        f"a generated world, its params logged ({w})",
    )
    out = os.path.join(TMP, "town.npz")
    rc = C.run(T.controller, T.PARAMS, argv=["--headless", "--frames", "10", "--uri",
                                             os.path.join(TMP, "town"), "--log", out])  # fmt: skip
    meta = json.loads(str(np.load(out)["meta"]))
    check(rc == 0 and meta["world"]["source"] == "data", "a city loaded by --uri")
    rc = C.run(T.controller, T.PARAMS, argv=["--headless", "--frames", "5", "--world", "flat",
                                             "--min-arrivals", "999"])  # fmt: skip
    check(rc == 3, f"--min-arrivals unmet: exit 3 ({rc})")

    def broken(s, p):
        raise ValueError("a controller bug")

    rc = C.run(broken, T.PARAMS, argv=["--headless", "--frames", "5", "--world", "flat"])
    check(rc == 1, f"a controller that raises: exit 1 ({rc})")
    rc = C.run(T.controller, T.PARAMS, argv=["--headless", "--frames", "20", "--world", "flat",
                                             "--controller", "navigator", "--log", out])  # fmt: skip
    check(rc == 0 and "coef_alpha" in np.load(out).files, "the navigator's coefficients logged")
    if hasattr(pycvc, "NavCophDriver"):
        # CoPH's fleet drives the cars natively: Cars(coph=...) and step_coph, then
        # --controller coph headless, its accounts logged as the coefficients.
        racers = C.Cars(flat, 2, "kinematic", starts=[[-30.0, -3.0], [30.0, 3.0]],
                        goals=[[30.0, -3.0], [-30.0, 3.0]], coph={"seed": 5})  # fmt: skip
        racer = (2.0 * pycvc.vehicle_desc.roboracer().half_extents()[0]
                 if hasattr(pycvc, "vehicle_desc") else 0.55)  # fmt: skip
        check(abs(racers.coph_froude() - max(1.0, float(racers.length.max()) / racer)) < 1e-9,
              "the Froude scale: the car's length over a RoboRacer's")  # fmt: skip
        s = racers.state()
        d0 = s.goal_dist.copy()
        for _ in range(400):
            s = racers.step_coph()
        k = racers.coph_coeffs()
        check(set(k) == {"alloc_residual", "work", "risk_cost", "coph_steps"}
              and (k["coph_steps"] > 10).all(), f"each car's CoPH account ({k})")  # fmt: skip
        check((s.goal_dist < d0 - 5.0).all(), f"CoPH drives both cars toward their goals ({s.goal_dist})")
        check(np.isnan(racers.last_command[0]).all(), "the commands are CoPH's, not a controller's")
        for _ in range(2000):
            if s.reached.all():
                break
            s = racers.step_coph()
        check(s.reached.all(), f"both CoPH cars arrive ({s.goal_dist})")
        s = racers.new_goals([0])
        d1 = s.goal_dist.copy()
        for _ in range(300):
            s = racers.step_coph()
        check(s.goal_dist[0] < d1[0] - 5.0, f"a new goal after arriving runs the car again ({s.goal_dist})")
        # CophControl, the same fleet from the cars' state, drives Cars too.
        cc = C.Cars(flat, 2, "kinematic", starts=[[-30.0, -3.0], [30.0, 3.0]],
                    goals=[[30.0, -3.0], [-30.0, 3.0]])  # fmt: skip
        ctl = C.CophControl(seed=5)
        s = cc.state()
        for _ in range(400):
            r = ctl(s)
            s = cc.step(r[0], r[1])
        check((s.goal_dist < 60.0 - 5.0).all(), f"CophControl drives Cars ({s.goal_dist})")
        rc = C.run(T.controller, T.PARAMS, argv=["--headless", "--frames", "40", "--world", "flat",
                                                 "--cars", "2", "--controller", "coph", "--log",
                                                 out])  # fmt: skip
        z = np.load(out)
        check(rc == 0 and json.loads(str(z["meta"]))["controller"] == "coph"
              and "coef_alloc_residual" in z.files, f"--controller coph runs headless ({rc})")  # fmt: skip
    mine = os.path.join(TMP, "mine")
    check(C.run(T.controller, T.PARAMS, argv=["--copy", mine]) == 0, "--copy")
    check(
        os.path.isfile(os.path.join(mine, "cars.py"))
        and os.path.isfile(os.path.join(mine, "cars.ari")),
        "it writes cars.py and cars.ari",
    )
    check(C.run(T.controller, T.PARAMS, argv=["--copy", mine]) == 1, "and refuses to overwrite")

    # 7. the pieces for another host: the panels as units, a state from its own arrays, the
    #    pictures, the flags and settings, the log and the exit code.
    import argparse

    from pycvc_gl.ariadne import Host

    host = Host(mode="headless", name="pieces", component_paths=[C.COMPONENTS])
    warns = host.load(str(C.template_files()[1]))
    check(not [w for w in warns if "unit" in w or "import" in w],
          f"cars.ari's panels come from cars_panels.ari ({warns})")  # fmt: skip
    flat = C.flat_world(4.84)
    s = C.state_from(flat, [0.0, 2.0], [0.0, 0.0], [0.0, 0.0], [1.0, 2.0], [[50.0, 0.0], [0.0, 0.5]],
                     t=1.5, tick=30, driving="mine", nav={"alpha": [0.1, 0.2]})  # fmt: skip
    check(s.n == 2 and s.ranges.shape == (2, 16) and s.world == "flat" and s.t == 1.5,
          "state_from: a state from a host's own arrays")  # fmt: skip
    check(s.collided.all() and not s.reached[0] and s.reached[1],
          "its contacts and arrivals, worked out on the world")  # fmt: skip
    check(np.allclose(s.vx, [1.0, 2.0]) and np.allclose(s.length, 4.84), "its defaults")
    log = C.CarsLog()
    log.record(s)
    log.coeffs(s.nav, s.n)
    check(len(log) == 1 and log.arrays()["coef_alpha"].shape == (1, 2), "and CarsLog takes it")
    belief = np.zeros_like(flat.occ)
    r = C.raster_arrays(flat, s, 0, 40.0, 32, belief=belief, cost=lambda X, Y: X + Y)
    check(r["sdf"].shape == (32, 32) and r["belief"].max() == 0 and r["cost"].dtype == np.float32,
          "raster_arrays: distance, belief and cost around a car")  # fmt: skip
    rp = C.raster_arrays(flat, s, 0, 40.0, 32, belief=np.full(flat.occ.shape, 0.5, np.float32))
    check(rp["belief"].dtype == np.float32 and np.allclose(rp["belief"], 0.5),
          "a belief as a probability stays one")  # fmt: skip
    pics = C.raster_pictures(r, s, 0, 40.0, path=[(5.0, 0.0), (10.0, 0.0)])
    check(sorted(pics) == ["raster.cost", "raster.sdf"] and pics["raster.sdf"].shape == (32, 32, 3),
          "raster_pictures: the panel's two pictures")  # fmt: skip
    hist = {}
    C.plot_coefficients(host, hist, {"alpha": np.array([0.1, 0.2]), "beta": np.array([1.0, 2.0])}, 1)
    check(host.get("plot.coef0_name") == "alpha" and host.get("plot.coef2_name") == ""
          and hist["beta"] == [2.0], "plot_coefficients: the chosen car's coefficients")  # fmt: skip
    cars = C.Cars(flat, 2, "kinematic", starts=[[0.0, 0.0], [0.0, 20.0]],
                  goals=[[30.0, 0.0], [0.0, 60.0]], app=host.app, prefix=host.prefix)  # fmt: skip
    st = cars.state()
    check(np.allclose(st.pos, [[0.0, 0.0], [0.0, 20.0]], atol=1e-3)
          and np.allclose(st.heading, [0.0, math.pi / 2], atol=1e-3),
          "Cars(starts, goals): placed, facing their goals")  # fmt: skip
    p = C.add_args(argparse.ArgumentParser())
    params = os.path.join(TMP, "params.json")
    with open(params, "w") as f:
        json.dump({"nav.vehicle.vmax": 9, "view.car": 1}, f)
    a = p.parse_args(["--set", "nav.vehicle.vmax=7", "--world", "flat", "--params", params,
                      "--log", "x.npz", "--min-arrivals", "2"])  # fmt: skip
    done = C.apply_settings(host, a, {"run.cars": 3, "nav_plant.vehicle": None})
    check(host.get("nav.vehicle.vmax") == "7" and host.get("view.car") == "1"
          and host.get("run.world") == "flat" and host.get("run.cars") == "3"
          and "nav_plant.vehicle" not in done, "add_args and apply_settings: --set over --params")  # fmt: skip
    out = C.save_log(log, host, os.path.join(TMP, "pieces.npz"), who="pieces")
    meta = json.loads(str(np.load(out)["meta"]))
    check("nav.vehicle.vmax" in meta["settings"] and meta["who"] == "pieces" and "world_keys" in meta,
          "save_log: every setting in the log's meta")  # fmt: skip
    check(C.exit_code(0, error="boom") == 1 and C.exit_code(0, arrivals=1, min_arrivals=2) == 3
          and C.exit_code(4, arrivals=2, min_arrivals=2) == 4, "exit_code: 1, 3 or the document's")  # fmt: skip
    host.close()

    # 8. GymCars: the cars in a world document, run by pycvc.WorldGym.
    if hasattr(pycvc, "WorldGym") and "jolt" in pycvc.physics_backends():
        gym_doc = os.path.join(TMP, "gym.ari")
        with open(gym_doc, "w", encoding="utf-8") as f:
            f.write("""requires: [scene.physics]
world:
  vehicles:
    archetypes:
      humvee: { vehicle: humvee, controllers: [nav@1, none] }
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [160, 160, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
""")
        g = C.GymCars(gym_doc, 3, seed=4)
        check(g.world.kind == "gym" and g.world.occ.ndim == 2 and g.world.occupied(1e6, 0.0),
              "world_from_gym: the gym's grid as a World")  # fmt: skip
        s = g.state()
        check(isinstance(s, C.CarsState) and s.n == 3 and s.ranges.shape == (3, 16)
              and s.driving == "jolt" and s.world == "gym", "GymCars: a CarsState")  # fmt: skip
        check(np.allclose(s.center, s.pos + 0.5 * s.wheelbase[:, None]
                          * np.stack([np.cos(s.heading), np.sin(s.heading)], 1)),
              "its (x, y) is the rear axle")  # fmt: skip
        p = dict(T.PARAMS)
        d0 = s.goal_dist.copy()
        for _ in range(60):
            r = T.controller(g.state(), p)
            s = g.step(r[0], r[1])
        check(s.tick == 60 and abs(s.t - 60 * g.gym.dt()) < 1e-9, "the template's controller steps it")
        check(float(np.max(np.abs(s.speed))) > 0.5, "and drives")
        check(np.allclose(g.last_command[0], np.clip(r[0], -s.max_steer, s.max_steer)),
              "its commands, held to the lock")  # fmt: skip
        for _ in range(80):
            s = g.step_navigator()
        check(np.isnan(g.last_command[0]).all() and float(np.min(s.goal_dist - d0)) < 0.0,
              "the navigator's baseline drives toward the goals")  # fmt: skip
        before = s.goal.copy()
        s = g.new_goals([0])
        check(not np.allclose(s.goal[0], before[0]) and np.allclose(s.goal[1:], before[1:]),
              "new_goals: car 0's alone")  # fmt: skip
        path = C.rollout(T.controller, s, p, g.world, steps=10)
        check(path.shape == (3, 11, 2), "rollout on the gym's world")
        again = C.GymCars(gym_doc, 3, seed=4)
        check(np.array_equal(again.state().x, C.GymCars(gym_doc, 3, seed=4).state().x),
              "one seed, one start")  # fmt: skip
        for plant in ("kinematic", "dynamic:humvee", "dynamic4w"):
            gp = C.GymCars(gym_doc, 2, plant, seed=1)
            for _ in range(40):
                s = gp.step_navigator()
            check(gp.driving == plant.split(":")[0] and float(np.max(np.abs(s.speed))) > 0.5,
                  f"GymCars on {plant} ({gp.driving}, {np.round(s.speed, 2)})")  # fmt: skip
        out = os.path.join(TMP, "gym_run.npz")
        rc = C.run(T.controller, T.PARAMS,
                   argv=["--headless", "--frames", "20", "--gym", gym_doc, "--cars", "2",
                         "--log", out])  # fmt: skip
        check(rc == 0 and os.path.exists(out), f"--gym runs the template headless ({rc})")
        z = np.load(out)
        check(z["x"].shape[1] == 2 and json.loads(str(z["meta"]))["world"]["source"] == "gym",
              "and logs it")  # fmt: skip
        if hasattr(pycvc, "NavCophFleet"):
            # CoPH on the gym's cars, which are not a sim_world: CophControl from their state.
            gc = C.GymCars(gym_doc, 2, seed=6)
            ctl = C.CophControl(seed=6)
            s = gc.state()
            d0 = s.goal_dist.copy()
            for _ in range(200):
                r = ctl(s)
                s = gc.step(r[0], r[1])
            check(set(r[2]["coeffs"]) == {"alloc_residual", "work", "risk_cost", "coph_steps"}
                  and float(np.min(d0 - s.goal_dist)) > 0.0,
                  f"CophControl drives the gym's cars toward their goals ({s.goal_dist})")  # fmt: skip
            rc = C.run(T.controller, T.PARAMS,
                       argv=["--headless", "--frames", "20", "--gym", gym_doc, "--cars", "2",
                             "--controller", "coph", "--log", out])  # fmt: skip
            z = np.load(out)
            check(rc == 0 and json.loads(str(z["meta"]))["controller"] == "coph"
                  and "coef_alloc_residual" in z.files, f"--gym --controller coph ({rc})")  # fmt: skip
finally:
    shutil.rmtree(TMP, ignore_errors=True)

print(f"pycvc_gl.cars: {checks} checks passed")
sys.exit(0)
