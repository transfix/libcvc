"""pycvc_gl.cars: N Ackermann cars that a controller of yours drives, shown in an Ariadne document.

    python -m pycvc_gl.cars                        # Austin, 6 Humvees, the template's controller
    python -m pycvc_gl.cars --copy my_cars         # cars.py and cars.ari, to make your own
    python my_cars/cars.py --headless --frames 600 --log run.npz

The template (``cars_template.py``, copied as ``cars.py``) is a controller and its parameters;
this module is everything under it:

- :class:`World`, where the cars drive: a city from the document's ``data:`` block (the
  ``scene-austin-south-small`` package by default, or any package or local bundle), a world from
  libcvc's terrain generator (:func:`generate`), or a flat walled square. Each gives the cars the
  same things: an occupancy grid, a terrain height, and the geometry the physics collides with.
- :class:`Cars`: libcvc's ``sim_world`` over that grid, its agents on a plant that
  ``pycvc.plant_host`` picks by name (nav's kinematic bicycle, Jolt vehicles, the dynamic single
  track), and your ``(steer, accel)`` in its navigator's place (``nav_sim_world_override``). With
  ``navigator=True`` the navigator drives instead, as a baseline; with ``coph=`` libcvc's CoPH
  fleet drives every car natively (``pycvc.NavCophDriver``, ``--controller coph``).
- :class:`GymCars`: the same cars in a world document (``pycvc.WorldGym``, ARIADNE_WORLDS.md
  §14, L4): the document's world, its vehicles as Jolt vehicles in its own physics world, its
  spawn points. Your controller runs on it unchanged; ``--gym DOC`` runs the template on it.
- :class:`HostCars`: the same cars in the world a host's own document runs, so a drawn host shows
  them as the document draws its world: your ``(steer, accel)`` as each car's intent, nav@1
  otherwise (``pycvc.WorldEntities``). The template runs on it (OW7k, ARIADNE_WORLDS.md §18.11):
  ``cars.ari`` carries its worlds as its scene's and its cars as its ``world: vehicles:``, and
  ``--world-doc DOC`` runs the template on another document's world (headless, the world steps a
  tick per frame, lockstep).
- :class:`CophControl`: CoPH's fleet as a controller for any of these cars, from their state
  (``--controller coph``).
- :class:`CarsState`: what a controller reads each tick, as numpy arrays (SI units).
- :func:`rollout`: a controller's own predicted paths, on nav's bicycle.
- :func:`local_raster`: the occupancy and signed distance around a car, heading up.
- :class:`CarsLog`: every tick's state and command, the rasters and the settings, to .npz or .csv.
- :func:`run`: the Ariadne host the template calls (panels, sliders, callbacks, headless), its
  cars a :class:`HostCars` in its document's world (or a :class:`GymCars` with ``--gym``).

A host of your own reuses the rest: the panels as units (``cars_panels.ari``, imported by
``cvc://`` with :data:`COMPONENTS` as a component path), the flags and settings
(:func:`add_args`, :func:`apply_settings`), the worlds (:func:`make_world`, :func:`show_world`),
a state from cars stepped some other way (:func:`state_from`), the pictures and plots
(:func:`raster_arrays`, :func:`raster_pictures`, :func:`plot_coefficients`) and the end of a run
(:func:`save_log`, :func:`exit_code`). docs/CARS.md, "Your own host".

Every navigator and vehicle setting is a state-tree node the document can set in its ``init:``,
bind to a slider, or that Python sets: libcvc's own keys, ``<prefix>.nav.*`` and
``<prefix>.nav.vehicle.*`` (``sim_world::pull``, which the world's navigators run before each
tick), and ``<prefix>.nav_plant.*`` for :class:`Cars`' plants (``plant_host``);
``nav_plant.vehicle`` names the cars' plant. :func:`settings` lists them with their units and
ranges.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import os
import shutil
import sys
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np

try:
    import pycvc
except Exception:  # pragma: no cover - pycvc is what drives the cars
    pycvc = None

from pycvc_gl.meshes import box as _box
from pycvc_gl.meshes import car_mesh as _car_mesh
from pycvc_gl.meshes import merge as _merge

#: The plants a world document runs its vehicles on (GymCars' ``vehicle``).
GYM_PLANTS = ("jolt", "kinematic", "dynamic", "dynamic4w", "dynamicboat")
#: The tick (s): the controller runs once per tick, and the world steps once. libcvc's one
#: simulation tick (``pycvc.SIM_TICK``, cvc/core/sim_tick.h), 7 quanta of 1/120 s (0.0583 s).
DT = float(getattr(pycvc, "SIM_TICK", 7.0 / 120.0)) if pycvc is not None else 7.0 / 120.0
#: The live clock's quantum and its catch-up per frame at 1x (``pycvc.SIM_QUANTUM``, ``SIM_CATCHUP``).
QUANTUM = float(getattr(pycvc, "SIM_QUANTUM", 1.0 / 120.0)) if pycvc is not None else 1.0 / 120.0
CATCHUP = float(getattr(pycvc, "SIM_CATCHUP", 0.25)) if pycvc is not None else 0.25
#: The navigator's normalized units per metre (its trained metric, as libcvc's nav demos).
SCALE = 0.05
#: nav's bicycle substeps per tick.
NSUB = 5
#: The default world: the document's data.city (Austin), the generator, or a flat square.
WORLDS = ("data", "generated", "flat")
#: The package the template's data: block names.
AUSTIN = "cvcpkg://cy-pca/scene-austin-south-small"
AUSTIN_PATH = "share/cvc-scenes/austin_south"
#: The generator's settings the template reads (the generated_world node's world.* keys).
WORLD_KEYS = ("seed", "half", "trees", "rocks", "buildings", "tree_gen", "amp", "water_level",
              "preset", "ontology", "terrain", "city", "terrain_file", "edge")  # fmt: skip


def has_cars() -> bool:
    """This pycvc has what the cars need: nav_sim_world_override and plant_host (libcvc 3.7.12+)."""
    return pycvc is not None and all(
        hasattr(pycvc, k)
        for k in ("nav_sim_world_override", "nav_sim_world_set_pose", "plant_host")
    )


def _require():
    if not has_cars():
        raise RuntimeError(
            "pycvc_gl.cars needs pycvc with nav_sim_world_override and plant_host (libcvc 3.7.12+): "
            "cvcpkg install pycvc-gl-cp312 (or your Python's column)"
        )


# ── the world ──────────────────────────────────────────────────────────────────────────────────


@dataclass
class World:
    """Where the cars drive.

    ``occ`` is the occupancy grid (rows, cols; row 0 at ``min_y``, cell centres on the grid points)
    over ``bounds`` (min_x, min_y, max_x, max_y, m): buildings, hard ground, deep water. ``height``
    samples the terrain (None: flat at 0). ``geometry`` is the ``pycvc.world_geometry`` the physics
    collides with (None: a flat ground). ``kind`` is ``data``, ``generated`` or ``flat``; ``info``
    says where it came from (a URI, the generator's params). ``boxes`` are the flat square's walls,
    for drawing. ``building_height`` is how tall an occupied cell stands in a physics box."""

    kind: str
    occ: np.ndarray
    bounds: tuple
    height: object = None
    geometry: object = None
    info: dict = field(default_factory=dict)
    boxes: list = field(default_factory=list)
    _sdf: np.ndarray | None = None

    @property
    def cell(self) -> float:
        return (self.bounds[2] - self.bounds[0]) / (self.occ.shape[1] - 1)

    @property
    def center(self) -> tuple:
        return 0.5 * (self.bounds[0] + self.bounds[2]), 0.5 * (self.bounds[1] + self.bounds[3])

    @property
    def span(self) -> float:
        return min(self.bounds[2] - self.bounds[0], self.bounds[3] - self.bounds[1])

    def cells(self, x, y):
        """Grid (row, col) of world points (arrays), clamped to the grid."""
        rows, cols = self.occ.shape
        c = np.clip(np.rint((np.asarray(x) - self.bounds[0]) / self.cell), 0, cols - 1).astype(int)
        r = np.clip(np.rint((np.asarray(y) - self.bounds[1]) / self.cell), 0, rows - 1).astype(int)
        return r, c

    def occupied(self, x, y):
        """Whether world points (arrays) are blocked or off the grid."""
        x, y = np.asarray(x, float), np.asarray(y, float)
        mnx, mny, mxx, mxy = self.bounds
        out = (x < mnx) | (x > mxx) | (y < mny) | (y > mxy)
        r, c = self.cells(x, y)
        return out | (self.occ[r, c] > 0)

    @property
    def sdf(self) -> np.ndarray:
        """The signed distance to the nearest blocked cell (m): positive in the free cells,
        negative inside the blocked ones."""
        if self._sdf is None:
            free = np.ascontiguousarray(self.occ > 0, np.uint8)
            out = np.sqrt(np.asarray(pycvc.nav_edt2_squared(free), float))
            inside = np.sqrt(np.asarray(pycvc.nav_edt2_squared((1 - free).astype(np.uint8)), float))
            self._sdf = (np.where(free > 0, -inside, out)) * self.cell
        return self._sdf

    def z(self, x, y) -> float:
        if self.height is None:
            return 0.0
        h = self.height(float(x), float(y))
        return 0.0 if h is None or math.isnan(h) else float(h)

    def free_points(self, rng, n, clearance, min_sep, avoid=None, avoid_dist=0.0, near=None):
        """``n`` random points at least ``clearance`` m from anything blocked, ``min_sep`` m apart,
        ``avoid_dist`` m from the matching row of ``avoid`` and, with ``near`` ((x, y), r), within
        r of a point."""
        sdf = self.sdf
        rr, cc = np.nonzero(sdf >= clearance)
        if len(rr) == 0:
            rr, cc = np.nonzero(sdf > 0)
        if len(rr) == 0:
            raise RuntimeError(f"the {self.kind} world has no free ground for the cars")
        xs = self.bounds[0] + cc * self.cell
        ys = self.bounds[1] + rr * self.cell
        if near is not None:
            (nx, ny), nr = near
            keep = np.hypot(xs - nx, ys - ny) <= nr
            if keep.sum() >= n:
                xs, ys = xs[keep], ys[keep]
        pts = []
        for i in range(n):
            best = None
            for _ in range(400):
                k = int(rng.integers(len(xs)))
                p = (float(xs[k]), float(ys[k]))
                if any(math.hypot(p[0] - q[0], p[1] - q[1]) < min_sep for q in pts):
                    continue
                if (
                    avoid is not None
                    and math.hypot(p[0] - avoid[i][0], p[1] - avoid[i][1]) < avoid_dist
                ):
                    best = best or p
                    continue
                best = p
                break
            pts.append(best or (float(xs[0]), float(ys[0])))
        return np.array(pts, float)


def _border(occ):
    occ[0, :] = occ[-1, :] = 1
    occ[:, 0] = occ[:, -1] = 1


def _rasterize(geometry, bounds, cell):
    n = int(round((bounds[2] - bounds[0]) / cell)) + 1
    m = int(round((bounds[3] - bounds[1]) / cell)) + 1
    planes = pycvc.nav_world_rasterize(geometry, m, n, *bounds)
    occ = np.ascontiguousarray(planes["occupancy"], np.uint8)
    _border(occ)
    return occ


def world_from_data(app, path, *, half=None, cell=2.0) -> World:
    """The city a data store dataset holds (a ``city_bundle``: the document's ``data.city``, by
    its path ``<prefix>.data.city``), waiting for it to load. ``half`` crops it to a square that
    many metres around its centre."""
    _require()
    if not pycvc.data_wait(app, path, timeout=900.0):
        why = pycvc.data_status(app, path) or "not bound"
        try:
            why = (
                pycvc.state_get(
                    app, (pycvc.State.instance(app).child(path).linkTarget() or path) + ".error"
                )
                or why
            )
        except Exception:  # noqa: BLE001 - the error key is a nicety
            pass
        raise RuntimeError(f"the world at {path} did not load: {why}")
    geometry = pycvc.data_world(app, path)
    terrain = pycvc.data_height_field(app, path)
    mnx, mny, mxx, mxy = terrain.bounds2d()
    if half:
        cx, cy = 0.5 * (mnx + mxx), 0.5 * (mny + mxy)
        h = min(half, 0.5 * (mxx - mnx), 0.5 * (mxy - mny))
        mnx, mny, mxx, mxy = cx - h, cy - h, cx + h, cy + h
    bounds = (mnx, mny, mxx, mxy)
    uri = pycvc.state_get(app, path + ".uri") if pycvc.state_has(app, path + ".uri") else ""
    canonical = (
        pycvc.state_get(app, path + ".canonical")
        if pycvc.state_has(app, path + ".canonical")
        else ""
    )
    return World("data", _rasterize(geometry, bounds, cell), bounds, terrain.height, geometry,
                 {"source": "data", "uri": uri, "canonical": canonical, "path": path})  # fmt: skip


def building_library(app=None) -> str:
    """The building archetypes the generator uses, where every host looks
    (``pycvc.find_building_library``: ``$CVC_NAV_BUNDLE``, a buildings.glb or a directory holding
    one, then the wasm mount), else none (procedural massing). Python, the generated_world node and
    the terrain lab then make the same world. Without an ``app`` (it reads the library with its
    model handlers), ``$CVC_NAV_BUNDLE``'s glb, which ``pycvc.generate_world`` refuses without one,
    so a library never goes missing quietly."""
    if app is not None:
        return pycvc.find_building_library(app)
    env = os.environ.get("CVC_NAV_BUNDLE", "")
    if not env:
        return ""
    p = Path(env)
    p = p / "buildings.glb" if p.is_dir() else p
    return str(p) if p.is_file() else ""


def generate(params: dict, app=None) -> object:
    """libcvc's terrain generator (``pycvc.generate_world``) on ``params``: the generated_world
    node's world.* keys (seed, half, amp, water_level, buildings, trees, rocks, terrain, city, ...).
    ``app`` reads the building library when there is one (:func:`building_library`).
    """
    _require()
    clean = {k: v for k, v in params.items() if v not in (None, "")}
    for k in ("terrain", "city", "terrain_file"):
        if k in clean:
            clean[k] = str(clean[k])
    return pycvc.generate_world(clean, building_library(app), app=app)


def world_from_generated(gen, *, cell=None) -> World:
    """A generated world (:func:`generate`): its terrain, buildings, hard ground and water. Its info
    has its id (``world_id``: the world by its spec, docs/roadmap/WORLD_IDENTITY.md)."""
    terrain = gen.terrain()
    bounds = terrain.bounds2d()
    info = dict(gen.info())
    info["world_id"] = gen.world_id()
    cell = cell or max(2.0, (bounds[2] - bounds[0]) / 600.0)
    occ = _rasterize(gen.world(), bounds, cell)
    return World("generated", occ, bounds, gen.height, gen.world(), {"source": "generated", **info})


def flat_world(unit: float) -> World:
    """An open square 40 car lengths (``unit``) across, walled at its edge."""
    half, cell = 20.0 * unit, 0.5 * unit
    n = int(round(2 * half / cell)) + 1
    occ = np.zeros((n, n), np.uint8)
    _border(occ)
    h, m = 1.2 * unit, half
    boxes = [(-m, -m, m, -m + cell, h), (-m, m - cell, m, m, h), (-m, -m, -m + cell, m, h),
             (m - cell, -m, m, m, h)]  # fmt: skip
    return World("flat", occ, (-half, -half, half, half), None, None, {"source": "flat"}, boxes)


def world_from_gym(gym) -> World:
    """The world a ``pycvc.WorldGym`` runs, as its navigator sees it: the grid of the document's
    world on (its occupancy and terrain height). Its physics is the gym's own, so ``geometry`` is
    None."""
    g = gym.grid()
    if g is None:
        raise RuntimeError("the gym's world has no grid yet")
    occ = np.ascontiguousarray(g["occupancy"], np.uint8)
    hgt = np.asarray(g["height"], float)
    w = World("gym", occ, tuple(g["bounds"]), None, None, {"source": "gym"})
    if np.any(hgt != 0.0):
        def height(x, y, _w=w, _h=hgt):  # the grid's sample nearest (x, y)
            r, c = _w.cells(x, y)
            return float(_h[r, c])

        w.height = height
    return w


# ── what the controller reads ──────────────────────────────────────────────────────────────────


@dataclass
class CarsState:
    """Every car at one tick, as (n,) arrays unless noted (SI: m, rad, m/s, m/s^2).

    ``x``, ``y`` (the rear axle's midpoint, the point the bicycle turns about), ``heading`` (0 along
    +x, counter-clockwise), ``speed`` (along the heading; negative backing up), ``steer`` (the front
    wheels' angle now; on a vehicle it lags the command at the steering's rate), ``vx``, ``vy`` (the
    velocity in the world), ``goal`` (n, 2), ``goal_dist``, ``reached`` (within ``reach`` m),
    ``ranges`` (n, R): the distance to anything blocked along each ray, at ``ray_angles`` (R,) off
    the heading, up to ``range_max``; ``collided``: touching something blocked or another car;
    the limits ``max_steer``, ``max_accel``, ``max_decel``, ``max_speed`` and the sizes ``length``,
    ``width``, ``wheelbase``, per car. ``t`` is the time (s), ``tick`` the ticks stepped, ``dt`` the
    tick, ``driving`` the plant, ``world`` the world's kind. ``nav`` holds the navigator's
    per-agent telemetry when it drives (alpha, beta, gamma, lam_soft, lam_hard, potential,
    clearance, ...)."""

    t: float
    tick: int
    dt: float
    x: np.ndarray
    y: np.ndarray
    heading: np.ndarray
    speed: np.ndarray
    steer: np.ndarray
    vx: np.ndarray
    vy: np.ndarray
    goal: np.ndarray
    goal_dist: np.ndarray
    reached: np.ndarray
    ranges: np.ndarray
    ray_angles: np.ndarray
    range_max: float
    collided: np.ndarray
    length: np.ndarray
    width: np.ndarray
    wheelbase: np.ndarray
    max_steer: np.ndarray
    max_accel: np.ndarray
    max_decel: np.ndarray
    max_speed: np.ndarray
    reach: float
    driving: str
    world: str
    nav: dict = field(default_factory=dict)

    @property
    def n(self) -> int:
        return int(self.x.shape[0])

    @property
    def pos(self) -> np.ndarray:
        """(n, 2) positions."""
        return np.stack([self.x, self.y], axis=1)

    @property
    def center(self) -> np.ndarray:
        """(n, 2) the bodies' centres (half a wheelbase ahead of the rear axle)."""
        h = 0.5 * self.wheelbase
        return np.stack([self.x + h * np.cos(self.heading), self.y + h * np.sin(self.heading)], 1)

    def copy(self) -> CarsState:
        out = CarsState(**{k: getattr(self, k) for k in self.__dataclass_fields__})
        for k, v in vars(out).items():
            if isinstance(v, np.ndarray):
                setattr(out, k, v.copy())
        return out


def ranges(world: World, x, y, heading, angles, range_max, offset=0.0):
    """(n, R) the distance along each ray (``angles`` off each heading) from ``offset`` m ahead of
    each (x, y) to the nearest blocked cell, ray-marched at half a cell, up to ``range_max``."""
    x, y, heading = (np.atleast_1d(np.asarray(a, float)) for a in (x, y, heading))
    cx, cy = x + offset * np.cos(heading), y + offset * np.sin(heading)
    step = 0.5 * world.cell
    d = np.arange(step, range_max + 1e-9, step)
    ang = heading[:, None] + angles[None, :]
    px = cx[:, None, None] + np.cos(ang)[:, :, None] * d[None, None, :]
    py = cy[:, None, None] + np.sin(ang)[:, :, None] * d[None, None, :]
    hit = world.occupied(px, py)
    first = np.where(hit.any(axis=2), hit.argmax(axis=2), len(d))
    return np.where(first < len(d), d[np.minimum(first, len(d) - 1)], range_max)


def _boxes_overlap(a, b):
    """Two oriented rectangles (cx, cy, cos, sin, half length, half width) overlap."""
    dx, dy = b[0] - a[0], b[1] - a[1]
    for ax, ay in ((a[2], a[3]), (-a[3], a[2]), (b[2], b[3]), (-b[3], b[2])):
        ra = a[4] * abs(a[2] * ax + a[3] * ay) + a[5] * abs(-a[3] * ax + a[2] * ay)
        rb = b[4] * abs(b[2] * ax + b[3] * ay) + b[5] * abs(-b[3] * ax + b[2] * ay)
        if abs(dx * ax + dy * ay) > ra + rb:
            return False
    return True


def collisions(world: World, x, y, heading, length, width, wheelbase):
    """Each car touching something blocked (a point of its outline on a blocked cell) or another car
    (their boxes overlap)."""
    c, s = np.cos(heading), np.sin(heading)
    cx, cy = x + 0.5 * wheelbase * c, y + 0.5 * wheelbase * s
    hl, hw = 0.5 * length, 0.5 * width
    u = np.array([-1.0, -0.5, 0.0, 0.5, 1.0])
    px = np.concatenate([cx[:, None] + u * hl[:, None] * c[:, None] + sg * hw[:, None] * s[:, None]
                         for sg in (-1.0, 1.0)], 1)  # fmt: skip
    py = np.concatenate([cy[:, None] + u * hl[:, None] * s[:, None] - sg * hw[:, None] * c[:, None]
                         for sg in (-1.0, 1.0)], 1)  # fmt: skip
    out = world.occupied(px, py).any(axis=1)
    n = len(x)
    for i in range(n):
        for j in range(i + 1, n):
            if math.hypot(cx[i] - cx[j], cy[i] - cy[j]) > hl[i] + hl[j] + hw[i] + hw[j]:
                continue
            if _boxes_overlap((cx[i], cy[i], c[i], s[i], hl[i], hw[i]),
                              (cx[j], cy[j], c[j], s[j], hl[j], hw[j])):  # fmt: skip
                out[i] = out[j] = True
    return out


def state_from(world: World, x, y, heading, speed, goal, *, t=0.0, tick=0, dt=DT, steer=None,
               vx=None, vy=None, reach=7.0, driving="", length=None, width=None, wheelbase=None,
               max_steer=None, max_accel=None, max_decel=None, max_speed=None, rays=16,
               range_m=60.0, nav=None) -> CarsState:  # fmt: skip
    """A :class:`CarsState` for cars a host steps some other way (its own navigator, its own
    simulator), so :class:`CarsLog`, :func:`raster_arrays` and the panels take them as they take
    :class:`Cars`'. ``x``, ``y`` (the rear axle), ``heading``, ``speed`` are (n,) arrays and ``goal``
    is (n, 2), in metres and radians; the ranges and contacts are worked out on ``world`` as
    :class:`Cars` works them out. ``vx``, ``vy`` default to the speed along the heading, ``steer``
    to 0. A size or limit is one number for every car or an (n,) array (default: nav's bicycle, the
    Humvee preset's). ``nav`` is per-car telemetry, name -> (n,) array."""
    x, y, heading, speed = (np.atleast_1d(np.asarray(a, float)).copy() for a in (x, y, heading, speed))
    n = x.shape[0]
    goal = np.asarray(goal, float).reshape(n, 2).copy()

    def per_car(v, default):
        return np.broadcast_to(np.asarray(default if v is None else v, float), (n,)).copy()

    length = per_car(length, _BICYCLE["length"])
    width = per_car(width, _BICYCLE["width"])
    wheelbase = per_car(wheelbase, _BICYCLE["wheelbase"])
    angles = np.linspace(-math.pi, math.pi, int(rays), endpoint=False)
    d = goal - np.stack([x, y], 1)
    dist = np.hypot(d[:, 0], d[:, 1])
    return CarsState(
        t=float(t), tick=int(tick), dt=float(dt), x=x, y=y, heading=heading, speed=speed,
        steer=per_car(steer, 0.0),
        vx=per_car(vx, speed * np.cos(heading)), vy=per_car(vy, speed * np.sin(heading)),
        goal=goal, goal_dist=dist, reached=dist < reach,
        ranges=ranges(world, x, y, heading, angles, range_m, 0.5 * float(np.mean(wheelbase))),
        ray_angles=angles, range_max=float(range_m),
        collided=collisions(world, x, y, heading, length, width, wheelbase),
        length=length, width=width, wheelbase=wheelbase,
        max_steer=per_car(max_steer, _BICYCLE["max_steer"]),
        max_accel=per_car(max_accel, _BICYCLE["max_accel"]),
        max_decel=per_car(max_decel, _BICYCLE["max_decel"]),
        max_speed=per_car(max_speed, _BICYCLE["max_speed"]),
        reach=float(reach), driving=str(driving), world=world.kind,
        nav={k: np.asarray(v, float) for k, v in (nav or {}).items()},
    )  # fmt: skip


# ── the cars ───────────────────────────────────────────────────────────────────────────────────

# nav's bicycle, when no plant gives a size: the Humvee preset's body and limits.
_BICYCLE = {"length": 4.84, "width": 2.18, "wheelbase": 3.30, "rear": 0.77, "max_steer": 0.457,
            "max_accel": 2.5, "max_decel": 7.5, "max_speed": 24.6}  # fmt: skip


class Cars:
    """``n`` cars on ``world``, each with a random start and a goal, on the plant named ``vehicle``
    (``pycvc.plant_host``'s names: ``kinematic``, ``humvee``, ``roboracer``, a comma list cycled
    over the cars, ``dynamic[:presets]``, ``dynamic4w[:presets]``), driven by :meth:`step` (your
    ``(steer, accel)``) or, with ``navigator``, by libcvc's navigator (:meth:`step_navigator`).

    With ``app`` and ``prefix`` the settings live in that app's state tree: :meth:`pull` reads
    ``<prefix>.nav.*``, ``<prefix>.nav.vehicle.*`` and ``<prefix>.nav_plant.*`` (a new
    ``nav_plant.vehicle`` switches the plant, the cars keeping their poses) and :meth:`publish`
    writes them back with what is measured. ``nav_weights`` is a ``.cvcnav`` policy for the
    navigator ("" = libcvc's built-in one), and ``scale`` the frame it was trained in (normalized
    units per metre; nav's demos use 0.05). ``seed`` makes the starts and goals repeatable;
    ``starts`` and ``goals`` ((n, 2) world positions) set them instead, and the cars start facing
    their goals. ``rays`` and ``range_m`` shape the range readings.

    ``coph`` (a dict, or True for the defaults) has libcvc's CoPH fleet drive every car instead,
    natively (``pycvc.NavCophDriver``, C6 of docs/roadmap/NAV-COPH-ROADMAP.md), through
    :meth:`step_coph`. Its keys: ``froude`` (CoPH's lengths in metres, D4; default
    :meth:`coph_froude`), ``config`` and ``communication`` (dicts over the demos' profile),
    ``local_goal`` (m, D12) and ``seed``. A car that reaches its goal brakes until it is given a
    new one (:meth:`new_goals`), then runs again, its learner keeping what it learned."""

    def __init__(self, world: World, n=6, vehicle="humvee", *, seed=0, navigator=False,
                 nav_weights="", scale=SCALE, app=None, prefix="", rays=16, range_m=60.0,
                 starts=None, goals=None, coph=None):  # fmt: skip
        _require()
        self.world, self.n = world, int(max(1, n))
        self.app, self.prefix = app, prefix
        self.navigator, self.nav_weights = bool(navigator), str(nav_weights or "")
        self.coph_options = (dict(coph) if isinstance(coph, dict) else {}) if coph else None
        self.coph = None
        self.scale = float(scale)
        self.rng = np.random.default_rng(seed)
        self.ray_angles = np.linspace(-math.pi, math.pi, int(rays), endpoint=False)
        self.range_max = float(range_m)
        self.vehicle0 = vehicle
        self._sizes(vehicle)
        self.reach = max(3.0, 1.5 * float(np.max(self.length)))
        if starts is not None:
            self.starts = np.asarray(starts, float).reshape(self.n, 2).copy()
        else:
            self.starts = world.free_points(self.rng, self.n, 0.8 * float(np.max(self.length)),
                                            2.5 * float(np.max(self.length)))  # fmt: skip
        if goals is not None:
            self.goals = np.asarray(goals, float).reshape(self.n, 2).copy()
        else:
            self.goals = self._new_goals(self.starts)
        self._build(vehicle)
        self.t, self.tick = 0.0, 0
        self.last_command = (np.zeros(self.n), np.zeros(self.n))
        self.collisions = np.zeros(self.n, int)
        self.arrivals = 0
        self._state = self._read()

    def _sizes(self, vehicle):
        """Each car's body and limits: its preset's, else nav's bicycle's (the Humvee's)."""
        name = str(vehicle).split(":", 1)[-1] if ":" in str(vehicle) else str(vehicle)
        presets = [p.strip() for p in name.split(",") if p.strip() in ("humvee", "roboracer")]
        sizes = []
        for i in range(self.n):
            p = presets[i % len(presets)] if presets else None
            if p and hasattr(pycvc, "vehicle_desc"):
                d = getattr(pycvc.vehicle_desc, p)()
                hx, hy, _ = d.half_extents()
                axles = [d.axle(k) for k in range(d.axle_count())]
                rear = min(a["x"] for a in axles if not a["steered"])
                front = max(a["x"] for a in axles if a["steered"])
                sizes.append({"length": 2 * hx, "width": 2 * hy, "wheelbase": front - rear,
                              "rear": hx + rear, "max_steer": float(d.max_steer),
                              "max_accel": float(d.max_accel), "max_decel": float(d.max_decel),
                              "max_speed": float(d.max_speed), "preset": p})  # fmt: skip
            else:
                sizes.append({**_BICYCLE, "preset": None})
        for k in ("length", "width", "wheelbase", "rear", "max_steer", "max_accel", "max_decel",
                  "max_speed"):  # fmt: skip
            setattr(self, k, np.array([s[k] for s in sizes], float))
        #: Each car's vehicle preset (humvee, roboracer), or None on nav's bicycle (a Humvee's body).
        self.preset = [s["preset"] for s in sizes]

    def _build(self, vehicle):
        w = self.world
        rows, cols = w.occ.shape
        self.cx, self.cy = w.center
        S = self.scale
        on = ((self.starts - [self.cx, self.cy]) * S).astype(np.float32)
        goal = ((self.goals - [self.cx, self.cy]) * S).astype(np.float32)
        L = float(np.mean(self.wheelbase))
        vmax = float(np.max(self.max_speed))
        # Footprint radius and barrier as nav's Humvee demos have them, scaled to the car.
        k = float(np.max(self.length)) / 4.84
        self.sim = pycvc.nav_sim_world_create(
            w.occ, w.occ, self.nav_weights, on, goal, np.ones((self.n, 3), np.float32), rows, cols,
            *w.bounds, self.cx, self.cy, S, 60.0 * k, 120, 2 * math.pi, 1.2 * k * S, 3.0 * k * S, DT,
            vmax * S, L * S, float(np.min(self.max_steer)), 0.8 * float(np.min(self.max_accel)) * S,
            0.5 * 9.80665 * S, 0.8, NSUB, 1, self.reach * S, 4, 1, 2.2, -1.4, 8.0, 1, 0.5, 0.15, 4.0)  # fmt: skip
        d = self.goals - self.starts
        for i, h in enumerate(np.arctan2(d[:, 1], d[:, 0])):
            pycvc.nav_sim_world_set_pose(self.sim, i, float(on[i, 0]), float(on[i, 1]), float(h))
        if self.navigator:
            pycvc.nav_sim_world_set_capture_drive_telemetry(self.sim, 1)
        self.host = pycvc.plant_host(fixed_dt=QUANTUM)
        if w.geometry is not None:
            self.host.set_geometry(w.geometry)
        self.driving = self.host.use(self.sim, vehicle)
        if self.app is not None:  # the tree's settings apply (unset ones are seeded), then publish
            self.pull()
            self.publish()
        if self.coph_options is not None:
            self.coph = self._coph_driver(self.coph_options)

    # ── CoPH ──
    def coph_froude(self) -> float:
        """The Froude scale s for these cars (D3, D4): the longest car over a RoboRacer's length,
        so a RoboRacer runs at s = 1 and a Humvee at about 9."""
        racer = 0.55
        if hasattr(pycvc, "vehicle_desc"):
            racer = 2.0 * float(pycvc.vehicle_desc.roboracer().half_extents()[0])
        return max(1.0, float(np.max(self.length)) / racer)

    def _coph_driver(self, opts):
        if not hasattr(pycvc, "NavCophDriver"):
            raise RuntimeError("CoPH needs pycvc with NavCophDriver (libcvc's C6 bindings)")
        d = pycvc.NavCophDriver(
            self.sim, opts.get("config"), opts.get("communication"),
            froude=float(opts.get("froude") or self.coph_froude()),
            local_goal=float(opts.get("local_goal", 30.0)), seed=int(opts.get("seed", 0)),
        )  # fmt: skip
        for i in range(self.n):
            d.attach(i)
        return d

    def coph_coeffs(self) -> dict:
        """Each car's CoPH account, as the coefficient plots take it: the allocation residual (the
        share of CoPH's force the car could not take), the work, the risk cost and the CoPH steps."""
        acc = [self.coph.account(i) for i in range(self.n)]
        return {"alloc_residual": np.array([a["allocation_residual"] for a in acc]),
                "work": np.array([a["work"] for a in acc]),
                "risk_cost": np.array([a["risk_cost"] for a in acc]),
                "coph_steps": np.array([a["steps"] for a in acc], float)}  # fmt: skip

    # ── the state tree ──
    def pull(self):
        """Read the settings from the app's state tree (between ticks). A new nav_plant.vehicle
        switches the plant: the cars keep their poses and start at rest."""
        if self.app is None:
            return
        pycvc.nav_sim_world_pull(self.sim, self.app, self.prefix)
        before = self.host.vehicle()
        self.host.pull(self.app, self.prefix, self.sim)
        if self.host.vehicle() != before:
            self._sizes(self.host.vehicle())
        self.driving = self.host.driving()

    def publish(self):
        if self.app is None:
            return
        pycvc.nav_sim_world_publish(self.sim, self.app, self.prefix)
        p = f"{self.prefix}.nav_plant" if self.prefix else "nav_plant"
        if not pycvc.state_has(self.app, f"{p}.vehicle"):
            pycvc.state_set(self.app, f"{p}.vehicle", self.host.vehicle())
        self.host.pull(self.app, self.prefix, self.sim)

    # ── goals ──
    def _new_goals(self, near):
        return self.world.free_points(self.rng, self.n, 0.8 * float(np.max(self.length)),
                                      4.0 * float(np.max(self.length)), avoid=near,
                                      avoid_dist=0.3 * self.world.span)  # fmt: skip

    def new_goals(self, which=None):
        """Give every car (or those in ``which``, a bool mask or indices) a new goal. A car at its
        goal that gets a new one counts in :attr:`arrivals`."""
        fresh = self._new_goals(self._state.pos)
        mask = np.ones(self.n, bool) if which is None else np.zeros(self.n, bool)
        if which is not None:
            mask[which] = True
        self.arrivals += int((mask & self._state.reached).sum())
        self.goals = np.where(mask[:, None], fresh, self.goals)
        for i in np.flatnonzero(mask):
            gx, gy = self.goals[i]
            pycvc.nav_sim_world_retarget(
                self.sim, int(i), (gx - self.cx) * self.scale, (gy - self.cy) * self.scale
            )
        self._state = self._read()
        return self._state

    # ── stepping ──
    def step(self, steer, accel) -> CarsState:
        """One tick: each car's plant takes ``steer`` (rad, + left; held to its lock) and ``accel``
        (m/s^2 along the heading; held to [-max_decel, max_accel], and the speed to its top speed).
        A NaN leaves that car to the navigator for the tick. Returns the new state."""
        steer = np.asarray(steer, float).reshape(self.n)
        accel = np.asarray(accel, float).reshape(self.n)
        steer = np.where(np.isnan(steer), np.nan, np.clip(steer, -self.max_steer, self.max_steer))
        accel = np.where(np.isnan(accel), np.nan, np.clip(accel, -self.max_decel, self.max_accel))
        pycvc.nav_sim_world_override(self.sim, steer, accel * self.scale)
        pycvc.nav_sim_world_step(self.sim)
        self.last_command = (steer, accel)
        self._steer_cmd = np.where(np.isnan(steer), 0.0, steer)
        return self._advance()

    def step_navigator(self) -> CarsState:
        """One tick of libcvc's navigator driving every car to its goal."""
        pycvc.nav_sim_world_step(self.sim)
        self.last_command = (np.full(self.n, np.nan), np.full(self.n, np.nan))
        return self._advance()

    def step_coph(self) -> CarsState:
        """One tick of CoPH driving every car (``coph=``): a CoPH step on its own cadence, each
        car's allocated command every tick (``pycvc.NavCophDriver.apply``), then the world's step."""
        if self.coph is None:
            raise RuntimeError("these cars were not made with coph=")
        self.coph.apply()
        pycvc.nav_sim_world_step(self.sim)
        self.last_command = (np.full(self.n, np.nan), np.full(self.n, np.nan))
        return self._advance()

    def stepped(self) -> CarsState:
        """After the world was stepped elsewhere, one tick (an arms run steps its worlds itself,
        pycvc.nav_arms_step): advance the clock and read the cars back, as
        :meth:`step_navigator` does after its own step."""
        self.last_command = (np.full(self.n, np.nan), np.full(self.n, np.nan))
        return self._advance()

    def _advance(self):
        self.t += DT
        self.tick += 1
        self._state = self._read()
        self.collisions += self._state.collided
        return self._state

    def state(self) -> CarsState:
        return self._state

    # ── reading ──
    def _read(self) -> CarsState:
        pos, head, speed = pycvc.nav_sim_world_snapshot(self.sim)[:3]
        x, y = pos[:, 0].astype(float), pos[:, 1].astype(float)
        th, sp = head.astype(float), speed.astype(float)
        steer = getattr(self, "_steer_cmd", np.zeros(self.n)).copy()
        vx, vy = sp * np.cos(th), sp * np.sin(th)
        kind = self.host.kind()
        if kind != "kinematic":
            for i in range(self.n):
                st = self.host.state(i)
                if st and "steer" in st:
                    steer[i] = float(st["steer"])
                vs = self.host.vehicle_state(i) if kind == "jolt" else None
                if vs:
                    vx[i], vy[i] = vs["linear_velocity"][0], vs["linear_velocity"][1]
                b = self.host.body(i) if kind == "dynamic" else None
                if b:
                    c, s = math.cos(b["psi"]), math.sin(b["psi"])
                    vx[i], vy[i] = b["vx"] * c - b["vy"] * s, b["vx"] * s + b["vy"] * c
                    steer[i] = float(b["delta"])
        d = self.goals - np.stack([x, y], 1)
        dist = np.hypot(d[:, 0], d[:, 1])
        nav = {}
        if self.navigator:
            tel = pycvc.nav_sim_world_drive_telemetry(self.sim)
            if tel:
                nav = {k: np.asarray(v, float) for k, v in tel.items()
                       if k in ("alpha", "beta", "gamma", "lam_soft", "lam_hard", "potential",
                                "clearance", "curvature", "v_risk", "mu")}  # fmt: skip
        return CarsState(
            t=self.t, tick=self.tick, dt=DT, x=x, y=y, heading=th, speed=sp, steer=steer, vx=vx,
            vy=vy, goal=self.goals.copy(), goal_dist=dist, reached=dist < self.reach,
            ranges=ranges(self.world, x, y, th, self.ray_angles, self.range_max,
                          0.5 * float(np.mean(self.wheelbase))),
            ray_angles=self.ray_angles.copy(), range_max=self.range_max,
            collided=collisions(self.world, x, y, th, self.length, self.width, self.wheelbase),
            length=self.length, width=self.width, wheelbase=self.wheelbase,
            max_steer=self.max_steer, max_accel=self.max_accel, max_decel=self.max_decel,
            max_speed=self.max_speed, reach=self.reach, driving=self.driving, world=self.world.kind,
            nav=nav,
        )  # fmt: skip


class CophControl:
    """CoPH's fleet as a controller for any of the template's cars, from their state alone: each
    tick ``steer, accel, info = ctl(s)``, as ``controller(s, p)`` returns, for :meth:`Cars.step`,
    :meth:`GymCars.step` or :meth:`HostCars.step`. It is the template's ``--controller coph`` for
    :class:`GymCars` and :class:`HostCars`, whose worlds are not a ``sim_world``; on :class:`Cars`
    the template drives natively (``Cars(coph=...)``), which senses the world's own grid and
    material. The twin of libcvc's ``coph_driver`` (C5 part 2b) over ``pycvc.NavCophFleet``:

    - a CoPH step every ``round(0.12 sqrt(s) / dt)`` ticks, in Froude-scaled frames about the cars'
      first centre (D4, D6), with ``s`` = ``froude`` or the car's length over a RoboRacer's;
    - each car's goal, or the point ``local_goal`` m along the straight line to it (D12);
    - what each car senses: CoPH's 21 lattice points of ``risk(x, y)`` (default: the constant
      ``base_risk``), and its rays' hits within the scaled sensor radius as disks (the rays start
      half a wheelbase ahead of the rear axle, as :class:`Cars` casts them);
    - each tick, the held force allocated to a steer and an acceleration (``nav_coph_allocate``);
    - a car whose state says it reached its goal is done and brakes, and a new goal runs it again
      (``NavCophFleet.resume``), its learner keeping what it learned.

    ``info["coeffs"]`` holds each car's account, as :meth:`Cars.coph_coeffs` gives it."""

    def __init__(self, froude=None, *, config=None, communication=None, local_goal=30.0, seed=0,
                 base_risk=0.02, risk=None):  # fmt: skip
        if pycvc is None or not hasattr(pycvc, "NavCophFleet"):
            raise RuntimeError("CoPH needs pycvc with NavCophFleet (libcvc's C6 bindings)")
        self.froude, self.config, self.communication = froude, config, communication
        self.local_goal, self.seed, self.base_risk = float(local_goal), int(seed), float(base_risk)
        self.risk = risk
        self.fleet = None

    # ── frames ──
    def _q(self, p):
        return [float((p[0] - self.origin[0]) / self.s), float((p[1] - self.origin[1]) / self.s)]

    def _state(self, s, i):
        q, r = self._q((s.x[i], s.y[i])), math.sqrt(self.s)
        h, v = float(s.heading[i]), float(s.speed[i])
        return [q[0], q[1], v * math.cos(h) / r, v * math.sin(h) / r]

    def _local(self, p, goal):
        d = np.asarray(goal, float) - np.asarray(p, float)
        dist = float(np.hypot(d[0], d[1]))
        if dist <= self.local_goal:
            return np.asarray(goal, float).copy()
        return np.asarray(p, float) + d * (self.local_goal / dist)

    def _risk(self, x, y):
        return float(self.risk(x, y)) if self.risk is not None else self.base_risk

    def _start(self, s):
        racer = 0.55
        if hasattr(pycvc, "vehicle_desc"):
            racer = 2.0 * float(pycvc.vehicle_desc.roboracer().half_extents()[0])
        self.s = float(self.froude or max(1.0, float(np.max(s.length)) / racer))
        self.origin = np.array([float(np.mean(s.x)), float(np.mean(s.y))])
        cfg = {"steps": 1000000, **(self.config or {})}
        self.cfg = pycvc.nav_coph_config(cfg)
        self.k = max(1, int(round(self.cfg["dt"] * math.sqrt(self.s) / float(s.dt))))
        n = int(s.n)
        pos = np.stack([np.asarray(s.x, float), np.asarray(s.y, float)], 1)
        self.goal = np.asarray(s.goal, float).copy()
        self.local = np.array([self._local(pos[i], self.goal[i]) for i in range(n)])
        agents = [{"initial": self._state(s, i), "goal": self._q(self.local[i])} for i in range(n)]
        self.fleet = pycvc.NavCophFleet(cfg, self.communication or {}, agents, network="none",
                                        senders=list(range(n)), seed=self.seed)  # fmt: skip
        self.n, self.ticks, self.steps = n, 0, 0
        self.u = np.zeros((n, 2))
        self.used, self.e = np.zeros((n, 2)), np.zeros((n, 2))
        self.held = np.zeros(n, int)
        self.done = np.zeros(n, bool)
        self.x_prev = [None] * n
        self.work, self.risk_cost = np.zeros(n), np.zeros(n)
        self.e2, self.u2, self.coph_steps = np.zeros(n), np.zeros(n), np.zeros(n)

    # ── a CoPH step ──
    def _obstacles(self, s, i):
        r = np.asarray(s.ranges[i], float)
        hit = r < float(s.range_max) - 1e-6
        if not hit.any():
            return []
        h = float(s.heading[i])
        ox = float(s.x[i]) + 0.5 * float(s.wheelbase[i]) * math.cos(h)
        oy = float(s.y[i]) + 0.5 * float(s.wheelbase[i]) * math.sin(h)
        a = h + np.asarray(s.ray_angles, float)[hit]
        d = r[hit]
        px, py = ox + d * np.cos(a), oy + d * np.sin(a)
        spacing = 2.0 * math.pi / max(1, len(s.ray_angles))
        rad = np.maximum(0.1, 0.5 * d * spacing)
        sensor = float(self.cfg["sensor_radius"]) * self.s
        near = np.hypot(px - float(s.x[i]), py - float(s.y[i])) - rad <= sensor
        out = [[*self._q((x, y)), float(rr) / self.s] for x, y, rr in zip(px[near], py[near], rad[near])]
        return out[: int(self.cfg["obstacle_cap"])]

    def _observation(self, s, i, now):
        x = self._state(s, i)
        R = float(self.cfg["sensor_radius"])
        readings, j = [], 0
        for a in (-1.0, -0.5, 0.0, 0.5, 1.0):
            for b in (-1.0, -0.5, 0.0, 0.5, 1.0):
                if a * a + b * b > 1.0:
                    continue
                q = (x[0] + a * R, x[1] + b * R)
                wx, wy = q[0] * self.s + self.origin[0], q[1] * self.s + self.origin[1]
                readings.append({"uid": f"{self.seed}:{self.steps}:{j}", "time": now, "q": list(q),
                                 "value": max(0.001, self._risk(wx, wy))})  # fmt: skip
                j += 1
        return {"time": now, "readings": readings, "sensor_center": x[:2], "sensor_radius": R}

    def _coph_step(self, s):
        dt_us = round(float(self.cfg["dt"]) * 1e6)
        now = self.steps * dt_us / 1e6
        inputs = []
        for i in range(self.n):
            x = self._state(s, i)
            g = np.asarray(s.goal[i], float)
            moved = not np.allclose(g, self.goal[i])
            if self.done[i]:
                if not moved or not self.fleet.resume(i):
                    inputs.append({"x": x})
                    continue
                self.done[i], self.x_prev[i] = False, None
                self.used[i], self.e[i], self.held[i] = 0.0, 0.0, 0
            p = np.array([float(s.x[i]), float(s.y[i])])
            inp = {"x": x, "observation": self._observation(s, i, now),
                   "obstacles": self._obstacles(s, i), "arrived": bool(s.reached[i])}  # fmt: skip
            near = np.hypot(*(p - self.local[i])) < 0.5 * self.local_goal and not np.allclose(
                self.local[i], g
            )
            if moved or near:
                self.goal[i] = g
                self.local[i] = self._local(p, g)
                inp["goal"] = self._q(self.local[i])
            if self.x_prev[i] is not None and self.held[i] > 0:
                u_used = self.used[i] / self.held[i]
                inp["u_used"] = [float(u_used[0]), float(u_used[1])]
                self.work[i] += float(u_used @ (np.array(x[:2]) - np.array(self.x_prev[i][:2])))
                self.risk_cost[i] += float(self.cfg["dt"]) * 4.0 * self._risk(p[0], p[1])
                self.coph_steps[i] += 1
            self.used[i], self.e[i], self.held[i] = 0.0, 0.0, 0
            inputs.append(inp)
        held = self.fleet.boundary(self.steps, now, inputs)
        for i, h in enumerate(held):
            if self.done[i]:
                continue
            if h is None:
                self.done[i], self.u[i], self.x_prev[i] = True, 0.0, None
            else:
                self.u[i], self.x_prev[i] = h, inputs[i]["x"]
        self.steps += 1

    def __call__(self, s, p=None):
        if self.fleet is None:
            self._start(s)
        if self.ticks % self.k == 0:
            self._coph_step(s)
        steer, accel = np.zeros(self.n), np.zeros(self.n)
        dt = float(s.dt)
        dt_coph = dt / math.sqrt(self.s)
        for i in range(self.n):
            v = float(s.speed[i])
            if self.done[i]:
                accel[i] = -float(np.clip(v / max(dt, 0.25), -s.max_accel[i], s.max_accel[i]))
                continue
            a = pycvc.nav_coph_allocate(list(self.u[i]), float(s.heading[i]), v, float(s.wheelbase[i]),
                                        float(s.max_steer[i]), float(s.max_accel[i]))  # fmt: skip
            steer[i], accel[i] = a["steer"], a["accel"]
            self.used[i] += a["used"]
            self.e[i] += a["unallocated"]
            self.held[i] += 1
            self.e2[i] += (a["unallocated"][0] ** 2 + a["unallocated"][1] ** 2) * dt_coph
            self.u2[i] += float(self.u[i] @ self.u[i]) * dt_coph
        self.ticks += 1
        return steer, accel, {"coeffs": self.coeffs()}

    def coeffs(self) -> dict:
        """Each car's account: the allocation residual, the work, the risk cost, the CoPH steps."""
        res = np.where(self.u2 > 0, np.sqrt(self.e2 / np.where(self.u2 > 0, self.u2, 1.0)), 0.0)
        return {"alloc_residual": res, "work": self.work.copy(), "risk_cost": self.risk_cost.copy(),
                "coph_steps": self.coph_steps.copy()}  # fmt: skip


class GymCars:
    """``n`` cars in a world document, run by ``pycvc.WorldGym`` (headless): the document's world,
    its ``world: vehicles:`` archetypes as Jolt vehicles in its own physics world, and its
    ``spawns:`` (or a free point of its grid) for the starts. The same interface as :class:`Cars`
    for a controller and the template's loop: :meth:`state`, :meth:`step`, :meth:`step_navigator`,
    :meth:`new_goals`, ``world`` (:func:`world_from_gym`, for :func:`rollout` and the rasters).

    ``vehicle`` names the archetype (None: the document's first), or the plant as :class:`Cars`
    names it: ``kinematic``, ``jolt``, ``dynamic`` or ``dynamic4w``, with ``:<archetype>`` after
    it to name the archetype too (``dynamic:roboracer``). The archetype must allow ``nav@1`` for
    :meth:`step_navigator` to drive. ``seed`` makes the starts and goals repeatable. ``gym_args``
    go to ``pycvc.WorldGym`` (``prefix``, ``world``, ``set``, ``ready_timeout``, and ``people``:
    avatars in the gym's world beside the cars, each a dict of ``x``, ``y``, ``yaw`` and ``walk``
    (m/s), which the navigators steer around and a car can hit, as on a relay;
    ``self.gym.observe()`` has their ``person_x`` and ``person_y``, and each car's
    ``hit_person``).

    What differs from :class:`Cars`: the plant runs in the document's world (a Jolt vehicle in
    its physics world, the dynamic models' chassis boxes in it too, nav's bicycle a kinematic box
    there), the navigator's telemetry (``CarsState.nav``) is empty, and
    ``collided`` is the gym's: a contact with the world's bodies other than its ground, or with
    another vehicle, over the tick."""

    def __init__(self, document, n=6, vehicle=None, *, seed=0, navigator=False, rays=16,
                 range_m=60.0, **gym_args):  # fmt: skip
        _require()
        self.n = int(max(1, n))
        agent = {"controller": "nav@1"}
        name = str(vehicle or "")
        plant, _, rest = name.partition(":")
        if plant in GYM_PLANTS:
            agent["plant"] = plant
            if rest:
                agent["archetype"] = rest.split(",")[0]
        elif name:
            agent["archetype"] = name
        self.gym = pycvc.WorldGym(str(document), agents=[dict(agent) for _ in range(self.n)],
                                  wander=False, max_steps=0, rays=int(rays),
                                  range_m=float(range_m), **gym_args)  # fmt: skip
        self.navigator = bool(navigator)
        self.rng = np.random.default_rng(seed)
        self.world = world_from_gym(self.gym)
        self.driving = agent.get("plant", "")
        self.arrivals = 0
        self._reset(seed)

    def _reset(self, seed):
        o = self.gym.reset(seed=int(seed))
        if not self.driving:  # the archetype's own plant
            self.driving = (o["plant"][0] if o["plant"] else "") or "jolt"
        for k in ("length", "width", "wheelbase", "max_steer", "max_accel", "max_decel",
                  "max_speed"):  # fmt: skip
            setattr(self, k, np.asarray(o[k], float).copy())
        self.preset = [None] * self.n
        self.reach = max(3.0, 1.5 * float(np.max(self.length)))
        self.t, self.tick = 0.0, 0
        self.last_command = (np.zeros(self.n), np.zeros(self.n))
        self.collisions = np.zeros(self.n, int)
        self._state = self._read(o)

    def reset(self, seed=0) -> CarsState:
        """A new episode: the document's world as it built it, the cars spawned again."""
        self.rng = np.random.default_rng(seed)
        self.arrivals = 0
        self._reset(seed)
        return self._state

    # The template's loop calls these; the gym's settings are its document's.
    def pull(self):
        pass

    def publish(self):
        pass

    @property
    def goals(self) -> np.ndarray:
        return self._state.goal.copy()

    def new_goals(self, which=None):
        """Every car (or those in ``which``, a bool mask or indices) gets a new goal, a free point
        of the grid away from where it is. A car at its goal that gets one counts in
        :attr:`arrivals`."""
        s = self._state
        fresh = self.world.free_points(self.rng, self.n, 0.8 * float(np.max(self.length)),
                                       4.0 * float(np.max(self.length)), avoid=s.pos,
                                       avoid_dist=0.3 * self.world.span)  # fmt: skip
        mask = np.ones(self.n, bool) if which is None else np.zeros(self.n, bool)
        if which is not None:
            mask[which] = True
        self.arrivals += int((mask & s.reached).sum())
        ids = self.gym.observe()["id"]
        for i in np.flatnonzero(mask):
            self.gym.set_goal(int(ids[i]), float(fresh[i, 0]), float(fresh[i, 1]))
        self._state = self._read(self.gym.observe())
        return self._state

    def step(self, steer, accel) -> CarsState:
        """One tick: each car's ``steer`` (rad, + left) and ``accel`` (m/s^2), held to its lock and
        envelope; a NaN leaves that car to its controller (nav@1) for the tick."""
        steer = np.asarray(steer, float).reshape(self.n)
        accel = np.asarray(accel, float).reshape(self.n)
        steer = np.where(np.isnan(steer), np.nan, np.clip(steer, -self.max_steer, self.max_steer))
        accel = np.where(np.isnan(accel), np.nan, np.clip(accel, -self.max_decel, self.max_accel))
        o = self.gym.step(steer, accel)[0]
        self.last_command = (steer, accel)
        return self._advance(o)

    def step_navigator(self) -> CarsState:
        """One tick of the document's controllers (nav@1) driving every car to its goal."""
        nan = np.full(self.n, np.nan)
        o = self.gym.step(nan, nan)[0]
        self.last_command = (nan, nan.copy())
        return self._advance(o)

    def _advance(self, o):
        self.t = float(o["time"])
        self.tick = int(o["step"])
        self._state = self._read(o)
        self.collisions += self._state.collided
        return self._state

    def state(self) -> CarsState:
        return self._state

    def _read(self, o) -> CarsState:
        th = np.asarray(o["yaw"], float)
        wb = self.wheelbase
        # The gym gives the chassis's centre; a CarsState's (x, y) is the rear axle.
        x = np.asarray(o["x"], float) - 0.5 * wb * np.cos(th)
        y = np.asarray(o["y"], float) - 0.5 * wb * np.sin(th)
        goal = np.stack([np.asarray(o["goal_x"], float), np.asarray(o["goal_y"], float)], 1)
        dist = np.hypot(goal[:, 0] - x, goal[:, 1] - y)
        return CarsState(
            t=float(o["time"]), tick=int(o["step"]), dt=float(self.gym.dt()), x=x, y=y,
            heading=th, speed=np.asarray(o["speed"], float), steer=np.asarray(o["steer"], float),
            vx=np.asarray(o["vx"], float), vy=np.asarray(o["vy"], float), goal=goal,
            goal_dist=dist, reached=dist < self.reach,
            ranges=np.asarray(o["ranges"], float), ray_angles=np.asarray(o["ray_angles"], float),
            range_max=float(o["range_m"]), collided=np.asarray(o["collided"], bool).copy(),
            length=self.length, width=self.width, wheelbase=self.wheelbase,
            max_steer=self.max_steer, max_accel=self.max_accel, max_decel=self.max_decel,
            max_speed=self.max_speed, reach=self.reach, driving=self.driving,
            world=self.world.kind, nav={},
        )  # fmt: skip


def _grid_height(g):
    """A sampler of a world grid's height ((rows, cols), row 0 at min_y) at its nearest cell, as
    :attr:`World.height` takes one; None without heights."""
    h = g.get("height")
    if h is None or np.asarray(h).size == 0:
        return None
    h = np.asarray(h, float)
    rows, cols = h.shape
    mnx, mny, mxx, mxy = g["bounds"]
    cx = (mxx - mnx) / max(1, cols - 1)
    cy = (mxy - mny) / max(1, rows - 1)

    def height(x, y):
        c = min(max(int(round((x - mnx) / cx)), 0), cols - 1)
        r = min(max(int(round((y - mny) / cy)), 0), rows - 1)
        return float(h[r, c])

    return height


def host_world(host) -> World:
    """The world the host's document runs, as a :class:`World` over its grid (the navigators'
    occupancy, bounds and heights; ``kind`` its ``scene.world.source``), for free points, goals and
    heights. Raises RuntimeError while it has none (no world with vehicles, or not made yet)."""
    g = host.entities.grid() if host.entities.available() else None
    if g is None:
        raise RuntimeError("the host's world has no grid yet (a world: vehicles: block, made)")
    occ = np.ascontiguousarray(g["occupancy"], np.uint8)
    kind = host.get("scene.world.source") or "host"
    return World(kind, occ, tuple(g["bounds"]), _grid_height(g), None, {"source": kind})


def world_ready(host, rev0=None) -> bool:
    """The host's document's world is up (its grid made), and not the one at ``rev0`` (a switch:
    ``scene.world.rev`` before it)."""
    return (host.get("scene.world.ready") == "1"
            and (rev0 is None or (host.get("scene.world.rev") or "") != rev0)
            and host.entities.available() and host.entities.grid() is not None)  # fmt: skip


def bring_up_world(host, kind=None, *, regenerate=False, timeout=180.0):
    """Switch the host's document's world to ``kind`` (``scene.world.source``: data, generated,
    flat; None keeps the one on) and run frames until it is up, ``regenerate`` asking a generated
    world for a new one from the ``world.*`` keys as they are now (its node read the document's at
    load). Austin comes from cvcpkg.org on its first run. Raises RuntimeError when it is not up in
    ``timeout`` s."""
    import time

    rev0 = None
    if (kind is not None and host.get("scene.world.source") != kind) or regenerate:
        rev0 = host.get("scene.world.rev") or ""
    if kind is not None:
        host.set("scene.world.source", kind)
    if regenerate:
        host.set("world.request", "regenerate")
    t0 = time.monotonic()
    while not world_ready(host, rev0) and time.monotonic() - t0 < timeout:
        host.step(1.0 / 60.0)
    if not world_ready(host, rev0):
        why = host.get("scene.world.status") or "no status"
        raise RuntimeError(f"the document's world did not come up in {timeout:g} s ({why})")


def host_vehicles(spec, n, archetypes) -> list[tuple[str, str]]:
    """Each of ``n`` cars' (archetype, plant) in a world document whose archetypes are
    ``archetypes`` (names), from ``spec``: an archetype's name (its own plant), or one of
    ``pycvc.plant_host``'s names as :class:`Cars` takes them, over the archetypes of the same
    names: ``kinematic`` (nav's bicycle, a Humvee's body), ``humvee``, ``roboracer`` or a comma
    list of them (Jolt vehicles, cycled over the cars), ``dynamic[:presets]`` and
    ``dynamic4w[:presets]`` (the dynamic plants; a Humvee without presets). None or "": the
    document's first archetype, its own plant. ("", "") for a car with no such archetype."""
    names = [a for a in archetypes if a]
    spec = str(spec or "").strip()
    if not spec:
        return [(names[0] if names else "", "")] * n
    if spec in names:
        return [(spec, "")] * n
    plant, _, presets = spec.partition(":")
    if plant in ("dynamic", "dynamic4w", "kinematic"):
        wanted = [p.strip() for p in presets.split(",") if p.strip()] or ["humvee"]
    else:
        plant, wanted = "jolt", [p.strip() for p in spec.split(",") if p.strip()]
    out = []
    for k in range(n):
        a = wanted[k % len(wanted)]
        out.append((a, plant) if a in names else ("", ""))
    return out


class HostCars:
    """``n`` cars in the world the host's own document runs (its ``world: vehicles:``), so a drawn
    host shows them as it shows that world: the same interface as :class:`Cars` and
    :class:`GymCars` (:meth:`state`, :meth:`step`, :meth:`step_navigator`, :meth:`new_goals`,
    ``world``). The world steps on the host's clock with each frame, not with :meth:`step`:
    :meth:`step` hands each car's ``steer`` and ``accel`` to the world as its intent (a replace
    command, kept until the next call; a NaN leaves that car to nav@1), and
    :meth:`step_navigator` clears them.

    ``vehicle`` names an archetype, or a plant as :class:`Cars` names them (:func:`host_vehicles`:
    ``kinematic``, ``humvee,roboracer``, ``dynamic:roboracer``, ... over the archetypes of those
    names); None, the document's first that allows nav@1. ``starts`` and ``goals`` ((n, 2) world
    positions, the rear axle) place the cars and their goals, facing their goals; else free points
    of the world's grid (``seed``). ``nav_weights`` is a ``.cvcnav`` policy for every car's nav@1
    (held to ``sha256`` when given; "" the built-in net), ``collision_group`` puts them in one
    (OW7i: arms in one world that do not meet), ``color`` ((r, g, b) in [0, 1]) tints a box look.
    With ``prefix`` (the host's document prefix) the world's navigators read the settings under
    ``<prefix>.nav`` before each tick (``WorldEntities.set_nav_keys``), so the template's Settings
    apply live. ``scale`` (nav's normalized units per metre) is the frame the world's navigators
    plan in (``WorldEntities.set_nav_scale``, set before the cars spawn): a policy drives as it was
    trained only in the frame it was trained in (GRL-SNAM's at 1/300); None keeps the world's
    (0.05 by default). :attr:`scale` is the one they plan in. The rays are the world's (``WorldEntities.rays``, from each chassis's centre);
    with ``navigator`` each tick's drive telemetry is :attr:`CarsState.nav`.

    The world runs in the host's local holon (OW7h, ARIADNE_WORLDS.md §18.11): each frame there,
    or between frames on a thread of its own (``Host(world_thread=True)``). Each call waits for it
    to reach the host's tick first, so a command lands at the tick the host has reached and a state
    is one tick's, whichever runs it."""

    #: The drive telemetry :attr:`CarsState.nav` carries under the navigator, as :class:`Cars`'.
    NAV_KEYS = ("alpha", "beta", "gamma", "lam_soft", "lam_hard", "potential", "clearance",
                "curvature", "v_risk", "mu")  # fmt: skip

    def __init__(self, host, n=6, vehicle=None, *, seed=0, navigator=False, rays=16,
                 range_m=60.0, starts=None, goals=None, nav_weights="", sha256="",
                 collision_group=0, prefix=None, color=None, scale=None):  # fmt: skip
        self.host = host
        self.ents = host.entities
        if not self.ents.available():
            raise RuntimeError("the host's document runs no world with vehicles")
        self.n = int(max(1, n))
        self.navigator = bool(navigator)
        self.rng = np.random.default_rng(seed)
        self.rays = int(rays)
        self.range_m = float(range_m)
        self.ray_angles = np.linspace(-np.pi, np.pi, self.rays, endpoint=False)
        self.vehicle = vehicle
        self.nav_weights, self.sha256 = str(nav_weights or ""), str(sha256 or "")
        self.collision_group = int(collision_group)
        self.color = None if color is None else tuple(float(c) for c in color)
        self.scale_asked = None if scale is None else float(scale)
        if self.scale_asked is not None and not hasattr(self.ents, "set_nav_scale"):
            raise RuntimeError("HostCars(scale=) needs pycvc with WorldEntities.set_nav_scale "
                               "(libcvc after 4.0.17)")  # fmt: skip
        self.starts = None if starts is None else np.asarray(starts, float).reshape(self.n, 2)
        self.goals0 = None if goals is None else np.asarray(goals, float).reshape(self.n, 2)
        self.ents.set_wander(False)
        self.world = host_world(host)
        if prefix is not None:
            self.ents.set_nav_keys(True, str(prefix))
        self.ents.set_drive_telemetry(self.navigator)
        self.arrivals = 0
        self.ids = []
        self._spawn()

    def _sync(self):
        """The world at the host's tick: a holon's thread steps it after each frame."""
        wait = getattr(self.host, "wait_world", None)
        if wait is not None and not wait():
            raise RuntimeError("the host's world did not reach the host's tick in 10 s")

    def _archetypes(self):
        return [a for a in (self.host.get("vehicles.archetypes.names") or "").split("\n") if a]

    def _spawn(self):
        self._sync()
        for i in self.ids:
            self.ents.despawn(int(i))
        self.ids = []
        if self.scale_asked is not None:
            self.ents.set_nav_scale(self.scale_asked)
        #: nav's normalized units per metre the world's navigators plan in.
        self.scale = float(self.ents.nav_scale()) if hasattr(self.ents, "nav_scale") else SCALE
        names = self._archetypes()
        plan = host_vehicles(self.vehicle, self.n, names)
        if self.starts is not None:
            gx = self.goals0 if self.goals0 is not None else self.starts + [1.0, 0.0]
            yaw = np.degrees(np.arctan2(gx[:, 1] - self.starts[:, 1], gx[:, 0] - self.starts[:, 0]))
        for k in range(self.n):
            archetype, plant = plan[k]
            if not archetype:
                raise RuntimeError(f"car {k}: the document has no archetype for '{self.vehicle}' "
                                   f"(it has {', '.join(names) or 'none'})")  # fmt: skip
            at = None
            if self.starts is not None:
                at = (float(self.starts[k, 0]), float(self.starts[k, 1]), float(yaw[k]))
            i = self.ents.spawn(archetype, controller="nav@1", at=at, policy=self.nav_weights,
                                sha256=self.sha256, collision_group=self.collision_group,
                                plant=plant, color=self.color)  # fmt: skip
            if not i:
                raise RuntimeError(f"car {k}: {self.ents.why()}")
            self.ids.append(int(i))
        e = self._entries()
        for k in ("length", "width", "wheelbase", "max_steer", "max_accel", "max_decel",
                  "max_speed"):  # fmt: skip
            setattr(self, k, np.array([d[k] for d in e], float))
        #: Each car's archetype (its look: humvee, roboracer, ...).
        self.preset = [d["archetype"] for d in e]
        self.archetype = self.preset[0] if self.preset else ""
        self.plants = [d["plant"] for d in e]
        self.driving = ",".join(dict.fromkeys(self.plants))
        self.reach = max(3.0, 1.5 * float(np.max(self.length)))
        self.t, self.tick = 0.0, 0
        self.last_command = (np.zeros(self.n), np.zeros(self.n))
        self.collisions = np.zeros(self.n, int)
        if self.goals0 is not None:
            for k, i in enumerate(self.ids):
                self.ents.set_goal(i, float(self.goals0[k, 0]), float(self.goals0[k, 1]))
        else:
            self.new_goals()

    def reset(self, seed=0) -> CarsState:
        """The cars spawned again, where they started (``starts``) or at new free points, with new
        goals (or ``goals``)."""
        self.rng = np.random.default_rng(seed)
        self.arrivals = 0
        self._spawn()
        return self.state()

    def pull(self):
        """Nothing: the world's navigators read ``<prefix>.nav`` themselves (``prefix``)."""

    def publish(self):
        """Nothing: the world publishes its vehicles (``vehicles.*``, ``entities.*``)."""

    def belief(self):
        """The occupancy the first car's navigator plans on now ((rows, cols) uint8, the grid
        under known, its belief under fog), or None."""
        return self.ents.belief(self.plants[0]) if self.plants else None

    def _entries(self):
        by = {d["id"]: d for d in self.ents.list()}
        return [by[i] for i in self.ids if i in by]

    @property
    def goals(self) -> np.ndarray:
        return self.state().goal.copy()

    def new_goals(self, which=None):
        """Every car (or those in ``which``, a bool mask or indices) gets a new goal, a free point
        of the grid away from where it is. A car at its goal that gets one counts in
        :attr:`arrivals`."""
        s = self.state()
        fresh = self.world.free_points(self.rng, self.n, 0.8 * float(np.max(self.length)),
                                       4.0 * float(np.max(self.length)), avoid=s.pos,
                                       avoid_dist=0.3 * self.world.span)  # fmt: skip
        mask = np.ones(self.n, bool) if which is None else np.zeros(self.n, bool)
        if which is not None:
            mask[which] = True
        self.arrivals += int((mask & s.reached).sum())
        for k in np.flatnonzero(mask):
            self.ents.set_goal(self.ids[k], float(fresh[k, 0]), float(fresh[k, 1]))
        return self.state()

    def step(self, steer, accel) -> CarsState:
        """Each car's ``steer`` (rad, + left) and ``accel`` (m/s^2), held to its lock and envelope,
        as its intent from the world's next tick; a NaN leaves that car to nav@1."""
        self._sync()
        steer = np.asarray(steer, float).reshape(self.n)
        accel = np.asarray(accel, float).reshape(self.n)
        steer = np.where(np.isnan(steer), np.nan, np.clip(steer, -self.max_steer, self.max_steer))
        accel = np.where(np.isnan(accel), np.nan, np.clip(accel, -self.max_decel, self.max_accel))
        for k, i in enumerate(self.ids):
            if np.isnan(steer[k]) or np.isnan(accel[k]):
                self.ents.clear_intent(i)
            else:
                self.ents.set_intent(i, steer=float(steer[k]), accel=float(accel[k]),
                                     mode="replace")  # fmt: skip
        self.last_command = (steer, accel)
        return self._advance()

    def step_navigator(self) -> CarsState:
        """nav@1 drives every car to its goal (their intents cleared)."""
        self._sync()
        for i in self.ids:
            self.ents.clear_intent(i)
        nan = np.full(self.n, np.nan)
        self.last_command = (nan, nan.copy())
        return self._advance()

    def _advance(self):
        s = self.state()
        self.collisions += s.collided
        self.tick += 1
        return s

    def _ranges(self):
        r = self.ents.rays(count=self.rays, range=self.range_m, ids=self.ids)
        out = np.full((self.n, self.rays), self.range_m, float)
        if r is not None:
            at = {int(i): j for j, i in enumerate(np.asarray(r["id"]))}
            for k, i in enumerate(self.ids):
                if i in at:
                    out[k] = np.asarray(r["ranges"][at[i]], float)
        return out

    def _nav(self):
        if not self.navigator:
            return {}
        tel = self.ents.drive_telemetry()
        if not tel or "id" not in tel:
            return {}
        at = {int(i): j for j, i in enumerate(np.asarray(tel["id"]))}
        rows = [at.get(i, -1) for i in self.ids]
        out = {}
        for k in self.NAV_KEYS:
            if k in tel:
                v = np.asarray(tel[k], float)
                out[k] = np.array([v[j] if j >= 0 else np.nan for j in rows], float)
        return out

    def state(self) -> CarsState:
        self._sync()
        e = self._entries()
        th = np.array([d["yaw"] for d in e], float)
        wb = self.wheelbase
        # The world gives the chassis's centre; a CarsState's (x, y) is the rear axle.
        x = np.array([d["x"] for d in e], float) - 0.5 * wb * np.cos(th)
        y = np.array([d["y"] for d in e], float) - 0.5 * wb * np.sin(th)
        goal = np.array([[d["goal_x"], d["goal_y"]] for d in e], float).reshape(-1, 2)
        dist = np.hypot(goal[:, 0] - x, goal[:, 1] - y)
        self.t = float(self.host.get_float("sim.time", self.t) or self.t)
        return CarsState(
            t=self.t, tick=self.tick, dt=DT, x=x, y=y, heading=th,
            speed=np.array([d["speed"] for d in e], float),
            steer=np.array([d["steer"] for d in e], float),
            vx=np.array([d["vx"] for d in e], float), vy=np.array([d["vy"] for d in e], float),
            goal=goal, goal_dist=dist, reached=dist < self.reach, ranges=self._ranges(),
            ray_angles=self.ray_angles, range_max=self.range_m,
            collided=np.array([d["collided"] for d in e], bool),
            length=self.length, width=self.width, wheelbase=self.wheelbase,
            max_steer=self.max_steer, max_accel=self.max_accel, max_decel=self.max_decel,
            max_speed=self.max_speed, reach=self.reach, driving=self.driving,
            world=self.world.kind, nav=self._nav(),
        )  # fmt: skip


# ── a controller's own prediction ──────────────────────────────────────────────────────────────


def rollout(controller, s: CarsState, p: dict, world: World, steps=40, every=1):
    """Each car's path over the next ``steps`` ticks if ``controller`` kept driving it on nav's
    bicycle (no slip, instant steering, no collisions), the cars moving together: (n, steps // every
    + 1, 2). What a controller plans, drawn and logged; not what the plant will do."""
    q = s.copy()
    out = [q.pos.copy()]
    h = DT / NSUB
    for k in range(steps):
        r = controller(q, p)
        steer = np.clip(np.nan_to_num(np.asarray(r[0], float)), -q.max_steer, q.max_steer)
        accel = np.clip(np.nan_to_num(np.asarray(r[1], float)), -q.max_decel, q.max_accel)
        t = np.tan(steer)
        for _ in range(NSUB):
            q.speed = np.clip(q.speed + h * accel, -0.25 * q.max_speed, q.max_speed)
            q.heading = q.heading + h * (q.speed / q.wheelbase) * t
            q.x = q.x + h * q.speed * np.cos(q.heading)
            q.y = q.y + h * q.speed * np.sin(q.heading)
        q.steer = steer
        q.vx, q.vy = q.speed * np.cos(q.heading), q.speed * np.sin(q.heading)
        d = q.goal - q.pos
        q.goal_dist = np.hypot(d[:, 0], d[:, 1])
        q.reached = q.goal_dist < q.reach
        q.ranges = ranges(
            world, q.x, q.y, q.heading, q.ray_angles, q.range_max, 0.5 * float(np.mean(q.wheelbase))
        )
        q.t += DT
        if (k + 1) % every == 0:
            out.append(q.pos.copy())
    return np.stack(out, axis=1)


# ── rasters ────────────────────────────────────────────────────────────────────────────────────


def local_grid(x, y, heading, size_m, n):
    """World (X, Y) of an n x n grid ``size_m`` across centred on (x, y), heading up: row 0 is the
    far edge ahead, column 0 the left."""
    u = (np.arange(n) + 0.5) / n - 0.5
    fwd, left = np.meshgrid(-u * size_m, -u * size_m, indexing="ij")  # row: ahead -> behind
    c, s = math.cos(heading), math.sin(heading)
    X = x + fwd * c - left * s
    Y = y + fwd * s + left * c
    return X, Y


def local_raster(world: World, x, y, heading, size_m=60.0, n=96):
    """The occupancy (bool) and signed distance (m) around (x, y), heading up (:func:`local_grid`)."""
    X, Y = local_grid(x, y, heading, size_m, n)
    r, c = world.cells(X, Y)
    return {"occ": world.occupied(X, Y), "sdf": world.sdf[r, c]}


def colorize(values, lo=None, hi=None, occ=None):
    """A field as an RGB picture: dark blue (low) through pale (high), blocked cells charcoal."""
    v = np.asarray(values, float)
    lo = np.nanmin(v) if lo is None else lo
    hi = np.nanmax(v) if hi is None else hi
    t = np.clip((v - lo) / max(hi - lo, 1e-9), 0.0, 1.0)
    rgb = np.stack([40 + 200 * t, 70 + 170 * t, 140 + 90 * t], axis=-1)
    if occ is not None:
        rgb[np.asarray(occ, bool)] = (52, 54, 60)
    return np.nan_to_num(rgb).astype(np.uint8)


def draw_path(img, pts, x, y, heading, size_m, color):
    """Mark world points ``pts`` (k, 2) on a :func:`local_grid` picture."""
    n = img.shape[0]
    c, s = math.cos(heading), math.sin(heading)
    for px, py in pts:
        dx, dy = px - x, py - y
        fwd, left = dx * c + dy * s, -dx * s + dy * c
        r = int((0.5 - fwd / size_m) * n)
        k = int((0.5 - left / size_m) * n)
        if 0 <= r < n and 0 <= k < n:
            img[max(r - 1, 0) : r + 2, max(k - 1, 0) : k + 2] = color
    return img


def raster_arrays(world: World, s: CarsState, k: int, size_m: float, n=96, *, belief=None,
                  cost=None) -> dict:  # fmt: skip
    """Car ``k``'s surroundings, heading up (:func:`local_grid`), as the log keeps them: ``sdf``
    (float32, m) and ``occ`` (uint8); with ``belief`` (an occupancy grid on ``world``'s cells, as an
    agent believes it: nonzero blocked, or a float probability of blocked for an agent that has
    not seen everything) also ``belief`` sampled there (uint8, or float32 for a probability); with
    ``cost`` (``cost(X, Y) ->
    array``, world coordinates) also ``cost`` (float32)."""
    loc = local_raster(world, s.x[k], s.y[k], s.heading[k], size_m, n)
    out = {"sdf": loc["sdf"].astype(np.float32), "occ": loc["occ"].astype(np.uint8)}
    X, Y = local_grid(s.x[k], s.y[k], s.heading[k], size_m, n)
    if belief is not None:
        r, c = world.cells(X, Y)
        b = np.asarray(belief)[r, c]
        out["belief"] = b.astype(np.float32) if b.dtype.kind == "f" else (b != 0).astype(np.uint8)
    if cost is not None:
        out["cost"] = np.asarray(cost(X, Y), np.float32)
    return out


def raster_pictures(r: dict, s: CarsState, k: int, size_m: float, *, path=None) -> dict:
    """:func:`raster_arrays`' rasters as the cars_rasters panel's pictures: ``raster.sdf``, the
    signed distance with car ``k``'s ``path`` ((m, 2) world points, yellow), its goal (green) and
    the other cars (red), and ``raster.cost``, the cost (or else the belief) when there is one."""
    img = colorize(np.clip(r["sdf"], -2.0, 0.25 * size_m), occ=r["occ"])
    if path is not None:
        draw_path(img, path, s.x[k], s.y[k], s.heading[k], size_m, (250, 200, 40))
    for j in range(s.n):
        if j != k:
            draw_path(img, [s.pos[j]], s.x[k], s.y[k], s.heading[k], size_m, (230, 90, 70))
    draw_path(img, [s.goal[k]], s.x[k], s.y[k], s.heading[k], size_m, (90, 230, 120))
    out = {"raster.sdf": img}
    if "cost" in r:
        out["raster.cost"] = colorize(r["cost"], occ=r["occ"])
    elif "belief" in r:
        out["raster.cost"] = colorize(r["belief"].astype(float), 0, 1)
    return out


def chosen(host, n: int) -> int:
    """The chosen car (``view.car``), held to the cars there are."""
    return min(max(0, host.get_int("view.car", 0)), int(n) - 1)


def raster_size(host, length: float) -> float:
    """The pictures' width (m): ``view.raster_m``, else twelve car lengths."""
    return host.get_float("view.raster_m", 0.0) or 12.0 * float(length)


# ── settings ───────────────────────────────────────────────────────────────────────────────────


def settings(app, prefix, roots=("nav", "nav_plant")) -> list[dict]:
    """Every setting under ``<prefix>.<root>`` with what its key says it is: path, value, comment,
    access (knob / telemetry / build), unit, min, max."""
    out = []

    def walk(path):
        for child in pycvc.state_children(app, path) or []:
            p = f"{path}.{child}"
            kids = pycvc.state_children(app, p) or []
            if kids:
                walk(p)
            prop = {}
            for key in pycvc.state_property_keys(app, p) or []:
                prop[key] = pycvc.state_property(app, p, key)
            if not kids or prop:
                out.append({"path": p[len(prefix) + 1 :] if prefix else p,
                            "value": pycvc.state_get(app, p), "comment": pycvc.state_comment(app, p),
                            **prop})  # fmt: skip

    for root in roots:
        base = f"{prefix}.{root}" if prefix else root
        if pycvc.state_has(app, base):
            walk(base)
    return out


# ── logging ────────────────────────────────────────────────────────────────────────────────────

#: What :class:`CarsLog` records each tick, per car.
LOG_FIELDS = ("x", "y", "heading", "speed", "steer", "vx", "vy", "goal_x", "goal_y", "goal_dist",
              "reached", "collided", "cmd_steer", "cmd_accel")  # fmt: skip


class CarsLog:
    """Every tick's state and command per car (:meth:`record`), the rasters and coefficients the
    panels show (:meth:`raster`, :meth:`coeffs`), and the run's settings and world (:attr:`meta`).
    :meth:`save` writes ``.npz`` (arrays (ticks, cars) named as :data:`LOG_FIELDS`, ``t``,
    ``raster_<name>`` (k, h, w) with ``raster_t``, ``coef_<name>`` (ticks, cars), and ``meta``, a
    JSON string) or ``.csv`` (one row per car per tick; the rasters and meta beside it in
    ``<name>.npz`` when there are any)."""

    def __init__(self):
        self.t, self.rows = [], {k: [] for k in LOG_FIELDS}
        self.rasters, self.raster_t = {}, []
        self.coef = {}
        self.meta = {}

    def record(self, s: CarsState, command=None):
        steer, accel = command if command is not None else (np.full(s.n, np.nan),) * 2
        vals = {"x": s.x, "y": s.y, "heading": s.heading, "speed": s.speed, "steer": s.steer,
                "vx": s.vx, "vy": s.vy, "goal_x": s.goal[:, 0], "goal_y": s.goal[:, 1],
                "goal_dist": s.goal_dist, "reached": s.reached, "collided": s.collided,
                "cmd_steer": steer, "cmd_accel": accel}  # fmt: skip
        self.t.append(s.t)
        for k in LOG_FIELDS:
            self.rows[k].append(np.asarray(vals[k], float).copy())

    def coeffs(self, values: dict, n: int):
        """A tick's coefficients: name -> (n,) array (a missing name this tick is NaN)."""
        k = len(self.t)
        for name, v in values.items():
            col = self.coef.setdefault(name, [])
            while len(col) < k - 1:
                col.append(np.full(n, np.nan))
            col.append(np.asarray(v, float).reshape(-1)[:n].copy())

    def raster(self, t, **images):
        self.raster_t.append(t)
        for name, img in images.items():
            self.rasters.setdefault(name, []).append(np.asarray(img).copy())

    def __len__(self):
        return len(self.t)

    def arrays(self) -> dict:
        out = {k: np.array(v) for k, v in self.rows.items()}
        out["t"] = np.array(self.t)
        n = out["x"].shape[1] if len(self.t) else 0
        for name, col in self.coef.items():
            col = col + [np.full(n, np.nan)] * (len(self.t) - len(col))
            out[f"coef_{name}"] = np.array(col)
        for name, imgs in self.rasters.items():
            out[f"raster_{name}"] = np.array(imgs)
        if self.raster_t:
            out["raster_t"] = np.array(self.raster_t)
        out["meta"] = np.array(json.dumps(self.meta, default=str))
        return out

    def save(self, path) -> str:
        path = str(path)
        if path.lower().endswith(".csv"):
            with open(path, "w", newline="") as f:
                w = csv.writer(f)
                w.writerow(["tick", "t", "car", *LOG_FIELDS])
                for k, t in enumerate(self.t):
                    for i in range(len(self.rows["x"][k])):
                        w.writerow(
                            [k, f"{t:.4f}", i, *(f"{self.rows[f][k][i]:.6g}" for f in LOG_FIELDS)]
                        )
            extra = {
                k: v
                for k, v in self.arrays().items()
                if k.startswith(("raster_", "coef_")) or k == "meta"
            }
            np.savez_compressed(path[:-4] + ".npz", **extra)
        else:
            np.savez_compressed(path, **self.arrays())
        return path


# ── the host: the document, its panels and the loop ───────────────────────────────────────────

COLORS = [(0.90, 0.33, 0.20), (0.18, 0.55, 0.90), (0.95, 0.75, 0.15), (0.35, 0.75, 0.35),
          (0.70, 0.40, 0.85), (0.20, 0.80, 0.80), (0.95, 0.55, 0.70), (0.55, 0.55, 0.55)]  # fmt: skip

HERE = Path(__file__).resolve().parent

#: The directory holding cars_panels.ari, the template's panels as units: a host passes it as a
#: component path (``Host(component_paths=[COMPONENTS])``) and its document imports
#: ``cvc://cars_panels.ari`` and includes them (cars_settings, cars_world, cars_world_choice,
#: cars_coefficients, cars_rasters).
COMPONENTS = str(HERE)


def template_files() -> tuple[Path, Path]:
    """The template's two files in this package: cars_template.py and cars.ari."""
    return HERE / "cars_template.py", HERE / "cars.ari"


def copy_template(dest, force=False) -> int:
    """Write the template (cars.py and cars.ari) into ``dest`` to edit."""
    dest = Path(dest)
    dest.mkdir(parents=True, exist_ok=True)
    src_py, src_ari = template_files()
    for src, name in ((src_py, "cars.py"), (src_ari, "cars.ari")):
        out = dest / name
        if out.exists() and not force:
            print(f"cars: {out} exists (--force replaces it)", file=sys.stderr)
            return 1
        shutil.copyfile(src, out)
    print(f"cars: wrote {dest / 'cars.py'} and {dest / 'cars.ari'}\n"
          f"  edit controller() in cars.py, then:  python {dest / 'cars.py'}")  # fmt: skip
    return 0


def add_args(p):
    """Add the flags :func:`run` shares with any host built on these pieces to the
    ``argparse`` parser ``p``: ``--world``, ``--uri``, ``--data-path`` (the world), ``--set``,
    ``--params`` (settings, :func:`apply_settings`), ``--log``, ``--raster-every`` and
    ``--min-arrivals`` (the headless run, :func:`save_log` and :func:`exit_code`)."""
    p.add_argument(
        "--world", choices=WORLDS, default=None, help="data (default), generated or flat"
    )
    p.add_argument("--uri", default=None,
                   help="the data world: a cvcpkg://ORG/NAME package, an https archive or a local "
                        "bundle directory (default: the document's data: block)")  # fmt: skip
    p.add_argument(
        "--data-path", default=None, help="the part of the package to keep (a cvcpkg uri)"
    )
    p.add_argument("--set", action="append", default=[], metavar="KEY=VALUE",
                   help="a state-tree setting, relative to the document (nav.vehicle.vmax=12, "
                        "world.seed=3, ctl.gain=2); repeatable")  # fmt: skip
    p.add_argument("--params", default=None, help="a JSON file of settings, {key: value}")
    p.add_argument("--log", default=None, help="write every tick (.npz, or .csv + .npz)")
    p.add_argument("--raster-every", type=int, default=10, help="log the rasters every N ticks")
    p.add_argument("--min-arrivals", type=int, default=None,
                   help="exit 3 when fewer goals were reached (for scripted experiments)")  # fmt: skip
    return p


def _parse(argv, doc_default):
    from pycvc_gl.ariadne import main_args

    host_ns = main_args(argv)
    p = argparse.ArgumentParser(
        prog="cars.py", description="N Ackermann cars driven by your controller"
    )
    p.add_argument("--cars", type=int, default=None, help="how many cars (default: the document's)")
    p.add_argument("--vehicle", default=None,
                   help="the plant: kinematic, humvee, roboracer, a comma list, dynamic[:presets] "
                        "(sets nav_plant.vehicle)")  # fmt: skip
    add_args(p)
    p.add_argument("--controller", choices=("yours", "navigator", "coph"), default=None,
                   help="yours (cars.py), libcvc's navigator, or CoPH's fleet natively")  # fmt: skip
    p.add_argument("--coph-scale", type=float, default=None,
                   help="--controller coph: the Froude scale s, CoPH's lengths in metres "
                        "(default: the car's length over a RoboRacer's)")  # fmt: skip
    p.add_argument("--nav-weights", default="", help="a .cvcnav policy for the navigator")
    p.add_argument("--nav-scale", type=float, default=None,
                   help="the frame the world's navigators plan in, nav's normalized units per "
                        "metre (default the world's, 0.05): a --nav-weights policy drives as it "
                        "was trained only in the frame it was trained in")  # fmt: skip
    p.add_argument("--seed", type=int, default=0, help="the starts and goals")
    p.add_argument("--gym", default=None, metavar="DOC",
                   help="drive the cars in a world document (pycvc.WorldGym, headless): its world, "
                        "its vehicles (--vehicle names an archetype) and its spawn points")  # fmt: skip
    p.add_argument("--world-doc", default=None, metavar="DOC",
                   help="drive the cars in this world document's own world (HostCars), loaded as "
                        "the host's document: drawn as it draws its world and vehicles "
                        "(--vehicle names an archetype)")  # fmt: skip
    p.add_argument("--doc", default=doc_default, help=argparse.SUPPRESS)
    ns = p.parse_args(host_ns.rest)
    for k, v in vars(host_ns).items():
        if k != "rest":
            setattr(ns, k, v)
    return ns


def apply_settings(host, args, flags=None) -> dict:
    """Set what :func:`add_args`' flags ask for over the document's ``init:``: the ``--params``
    file's keys, then each ``--set``, then ``flags`` ({key: value}; a None value is skipped), and
    ``--world`` (``run.world``). Then ``--uri`` points the document's ``data.city`` at that world
    (``--data-path`` the part of it to keep). Keys are relative to the document. Returns the keys
    set."""
    overrides = {}
    if getattr(args, "params", None):
        overrides.update(json.loads(Path(args.params).read_text()))
    for kv in getattr(args, "set", None) or []:
        k, _, v = kv.partition("=")
        overrides[k.strip()] = v.strip()
    for key, value in (flags or {}).items():
        if value is not None:
            overrides[key] = value
    if getattr(args, "world", None) is not None:
        overrides["run.world"] = args.world
    for k, v in overrides.items():
        host.set(k, v)
    if getattr(args, "uri", None):
        host.set("run.data_path", args.data_path or "")
        load_data_world(host, args.uri, args.data_path)
    return overrides


def save_log(log, host, path, **meta) -> str:
    """Save ``log`` to ``path`` with every setting (:func:`settings`: ``nav.*``, ``nav_plant.*``)
    and the generator's ``world.*`` keys in its meta, and ``meta`` besides. Returns the path."""
    log.meta["settings"] = {d["path"]: d["value"] for d in settings(host.app, host.prefix)}
    log.meta["world_keys"] = {k: host.get(f"world.{k}") for k in WORLD_KEYS}
    log.meta["world_id"] = host.get("world.id") or ""  # the world by its id (WORLD_IDENTITY.md)
    log.meta.update(meta)
    return log.save(path)


def exit_code(code=0, *, error=None, arrivals=0, min_arrivals=None, who="cars") -> int:
    """The run's exit code: 1 when it stopped on an ``error`` (a controller or world that failed),
    3 when ``min_arrivals`` was asked for and fewer goals were reached, else ``code`` (the
    document's)."""
    if error:
        print(f"{who}: stopped: {error}", file=sys.stderr)
        return 1
    if min_arrivals is not None and arrivals < min_arrivals:
        print(f"{who}: {arrivals} arrivals, fewer than --min-arrivals {min_arrivals}",
              file=sys.stderr)  # fmt: skip
        return 3
    return code


def run(controller, params: dict, *, cost=None, doc=None, argv=None) -> int:
    """Run the template: ``controller(s, p) -> (steer, accel)`` or ``(steer, accel, info)`` (info:
    ``{"coeffs": {name: (n,) array}}`` to plot and log), ``params`` its parameters (``ctl.<name>``
    in the document), ``cost(s, p, i, X, Y) -> array`` (optional) a field to draw around the chosen
    car, ``doc`` the .ari. Returns the exit code: 0, 1 when the controller or the world failed, 3
    when ``--min-arrivals`` was not met."""
    argv = list(sys.argv[1:] if argv is None else argv)
    if "--copy" in argv:
        k = argv.index("--copy")
        if k + 1 >= len(argv):
            print("cars: --copy DIR", file=sys.stderr)
            return 2
        return copy_template(argv[k + 1], force="--force" in argv)
    if pycvc is None or not hasattr(getattr(pycvc, "WorldEntities", None), "set_nav_keys"):
        raise RuntimeError("pycvc_gl.cars needs pycvc with WorldEntities.set_nav_keys (libcvc "
                           "after 4.0.16)")  # fmt: skip
    doc = doc or str(template_files()[1])
    args = _parse(argv, doc)
    from pycvc_gl.ariadne import Host

    host = Host(mode=args.mode, name="cars", width=args.width, height=args.height,
                component_paths=[COMPONENTS])
    pycvc.data_allow_network(host.app, ["https://cvcpkg.org"])
    if args.world_doc and args.gym:
        print("cars: --world-doc and --gym each name the world; give one", file=sys.stderr)
        host.close()
        return 2
    if args.gym and args.nav_scale is not None:
        print("cars: --nav-scale sets the document's own world's navigators; --gym's plan at the "
              "gym's", file=sys.stderr)  # fmt: skip
        host.close()
        return 2
    host.load(args.world_doc or args.doc)
    pre = host.prefix
    # The settings: the document's init:, then a params file, then --set, then the flags.
    for k, v in PARAMS_DEFAULTS(params).items():
        if host.get(f"ctl.{k}") in (None, ""):
            host.set(f"ctl.{k}", v)
    overrides = apply_settings(host, args, {"run.cars": args.cars,
                                            "nav_plant.vehicle": args.vehicle,
                                            "run.controller": args.controller})  # fmt: skip

    drawn = host.mode != "headless"
    if args.gym and drawn:
        print("cars: --gym runs headless (open the world document in arigl to watch it)",
              file=sys.stderr)  # fmt: skip
        host.close()
        return 2
    log = CarsLog() if args.log else None
    st = {"cars": None, "speed": [], "gap": [], "coef": {}, "camera": None, "nodes": [], "error": None,
          "paths": None, "world": None, "frame": 0}  # fmt: skip

    def build(seed=None):
        n = max(1, host.get_int("run.cars", 6))
        ctl = host.get("run.controller", "yours") or "yours"
        seed = args.seed if seed is None else seed
        # CoPH's fleet from the cars' state (CophControl), on either world.
        st["coph"] = CophControl(args.coph_scale, seed=seed) if ctl == "coph" else None
        nav = ctl == "navigator"
        if args.gym:
            cars = GymCars(args.gym, n, args.vehicle, seed=seed, navigator=nav)
            st.update(cars=cars, speed=[], gap=[], coef={}, world=cars.world)
            if log is not None:
                log.meta.update(world={"source": "gym", "document": str(args.gym)}, cars=n,
                                seed=seed, controller=ctl)  # fmt: skip
            return
        # The document's own world (the template's, or --world-doc's): its vehicles, drawn as it
        # draws them, its navigators reading the Settings (nav.*) before each tick.
        if isinstance(st.get("cars"), HostCars):  # a rebuild: the old cars go first
            for i in st["cars"].ids:
                host.entities.despawn(int(i))
        vehicle = args.vehicle if args.world_doc else host.get("nav_plant.vehicle") or None
        cars = HostCars(host, n, vehicle, seed=seed, navigator=nav, nav_weights=args.nav_weights,
                        prefix=pre, scale=args.nav_scale)  # fmt: skip
        st.update(cars=cars, speed=[], gap=[], coef={}, world=cars.world, camera=None,
                  tracks=[], own=True)  # fmt: skip
        if log is not None:
            world = {"source": cars.world.kind, "document": str(args.world_doc or args.doc),
                     "bounds": [float(v) for v in cars.world.bounds]}
            if cars.world.kind == "generated":  # the generator's settings it was made from
                world["params"] = {k: host.get(f"world.{k}") for k in WORLD_KEYS
                                   if host.get(f"world.{k}") not in (None, "")}  # fmt: skip
            if cars.world.kind == "data":
                world["uri"] = host.get("run.uri") or ""
            log.meta.update(world=world, cars=n, seed=seed, controller=ctl,
                            nav_weights=args.nav_weights, nav_scale=cars.scale,
                            vehicle=vehicle or "", plant=cars.driving)  # fmt: skip
            if st["coph"] is not None:
                log.meta["coph_froude"] = args.coph_scale

    def world_rev():
        return host.get("scene.world.rev") or ""

    def world_up(rev0=None):
        return world_ready(host, rev0)

    def switch_world(kind=None, request=None):
        """Switch the template's world to ``kind`` (run.world: data, generated, flat) or ask its
        generated world for ``request``; the cars are spawned again once it is up."""
        if args.world_doc or args.gym:
            return
        rev0 = world_rev()
        if kind is not None and host.get("scene.world.source") != kind:
            host.set("scene.world.source", kind)
        elif request is None and kind is not None:
            return  # already on it
        if request is not None:
            host.set("world.request", request)  # the scene's generated_world node makes it anew
        st["pending"] = rev0

    def regenerate():
        if (host.get("run.world") or "data") != "generated":
            host.set("run.world", "generated")  # the watch switches to it
        else:
            switch_world(request="regenerate")

    def load_world():
        load_data_world(host, host.get("run.uri", AUSTIN), host.get("run.data_path", ""))
        if host.get("run.world") != "data":
            host.set("run.world", "data")
        else:
            st["pending"] = world_rev()

    host.on("new_goals", lambda: st["cars"].new_goals())
    host.on("reset", lambda: build(int(np.random.default_rng().integers(1 << 30))))
    host.on("regenerate_world", regenerate)
    host.on("load_world", load_world)

    @host.watch("run.world")
    def _world(v):
        if st["cars"] is not None:
            switch_world(str(v or "data"))

    @host.watch("run.cars")
    @host.watch("run.controller")
    @host.watch("nav_plant.vehicle")
    def _rebuild(_v):
        if st["cars"] is not None and st.get("pending") is None:
            build()

    try:
        if not args.world_doc and not args.gym:
            # The template's world: run.world's, made from the world.* keys as the run set them
            # (the generated_world node read the document's at load; an edit waits for a request).
            want = host.get("run.world") or "data"
            bring_up_world(host, want, regenerate=want == "generated"
                           and any(k.startswith("world.") for k in overrides))  # fmt: skip
        elif not args.gym:
            bring_up_world(host)  # --world-doc: whichever world it has on
        build()
    except Exception as e:  # noqa: BLE001
        print(f"cars: {e}", file=sys.stderr)
        host.close()
        return 1

    # A drawn live run ticks against world time: a clock at the simulation quantum advances by the
    # frame's wall time (run.ticks is then the speed), and the cars step the ticks it has passed,
    # catching up at most CATCHUP s of world time a frame. Headless and captured runs (--frames)
    # step lockstep, run.ticks ticks a frame, so their logs do not depend on the machine's pace.
    clock = follower = None
    if args.gym and drawn and not args.frames and hasattr(pycvc, "clock_follower"):
        clock = pycvc.world_clock(QUANTUM, 1.0, int(round(CATCHUP / QUANTUM)), 1, True)
        follower = pycvc.clock_follower.for_step(clock, DT)

    def ticks_due(dt) -> int:
        if clock is None:
            return max(1, host.get_int("run.ticks", 1))
        clock.set_scale(max(0.0, float(host.get_int("run.ticks", 1))))
        clock.advance(dt)
        return int(follower.take(clock))

    @host.on_frame
    def tick(dt):
        if st.get("pending") is not None:  # the world is switching: the cars wait for it
            if not world_up(st["pending"]):
                return
            st["pending"] = None
            build()  # the old cars go, new ones spawn on it
        cars = st["cars"]
        try:
            cars.pull()
            if not host.get_bool("run.paused"):
                p = {k: host.get_float(f"ctl.{k}", v) for k, v in PARAMS_DEFAULTS(params).items()}
                # The document's world steps on its own clock with the frame: one command a frame.
                # Headless, it steps a tick of world time for each (run.ticks a frame), lockstep.
                if args.gym:
                    due = ticks_due(dt)
                else:
                    due = 1 if drawn else max(1, host.get_int("run.ticks", 1))
                for _ in range(due):
                    if not args.gym and not drawn and hasattr(host.runtime, "step_world"):
                        host.runtime.step_world(max(1, int(round(DT / QUANTUM))))
                    s = cars.state()
                    info = {}
                    if cars.navigator:
                        s = cars.step_navigator()
                        coeffs = s.nav
                    elif st.get("coph") is not None:
                        r = st["coph"](s)
                        s = cars.step(r[0], r[1])
                        coeffs = r[2]["coeffs"]
                    else:
                        r = controller(s, p)
                        info = r[2] if len(r) > 2 and r[2] else {}
                        s = cars.step(r[0], r[1])
                        coeffs = info.get("coeffs", {})
                    st["coef_now"] = coeffs
                    if log is not None:
                        log.record(s, cars.last_command)
                        log.coeffs(coeffs, s.n)
                        if cars.tick % max(1, args.raster_every) == 1 or args.raster_every == 1:
                            log.raster(
                                s.t, **rasters(cars, s, p, controller, cost, host, st, for_log=True)
                            )
                    if host.get_bool("run.regoal", True) and s.reached.any():
                        cars.new_goals(s.reached)
            cars.publish()
            publish(host, cars, st)
            st["frame"] += 1
            if drawn or st["frame"] % 3 == 0:
                show_rasters(host, cars, controller, cost, st, params)
            if drawn and not args.gym:  # the world draws its vehicles; the goals, paths here
                update_scene(host, cars, st)
        except Exception as e:  # noqa: BLE001 - a broken controller ends the run with its reason
            import traceback

            traceback.print_exc()
            st["error"] = str(e)
            host.request_close()

    host.run(fps=30, frames=args.frames or None)
    if args.png and drawn:
        host.snapshot(args.png)
    cars = st["cars"]
    s = cars.state()
    if log is not None:
        path = save_log(
            log, host, args.log,
            ctl={k: host.get(f"ctl.{k}") for k in PARAMS_DEFAULTS(params)},
            run={k: host.get(f"run.{k}") for k in ("cars", "world", "controller", "ticks", "regoal")},
            arrivals=cars.arrivals, collisions=int(cars.collisions.sum()), error=st["error"],
        )  # fmt: skip
        print(f"cars: {len(log)} ticks to {path}")
    print(f"cars: {s.driving} on {s.world}, {s.n} cars, {s.t:.1f} s: {cars.arrivals} arrivals, "
          f"{int(cars.collisions.sum())} car-ticks touching")  # fmt: skip
    code = host.exit_code()
    host.close()
    return exit_code(code, error=st["error"], arrivals=cars.arrivals, min_arrivals=args.min_arrivals)


def PARAMS_DEFAULTS(params):  # noqa: N802 - reads as the constant it returns
    return {k: float(v) for k, v in params.items()}


def load_data_world(host, uri, path=None):
    """Point the document's data.city at ``uri`` (a cvcpkg package, an https archive, a local bundle
    directory), loaded from now on as a city_bundle. ``path`` is the part of an archive to keep (a
    local directory is the bundle itself)."""
    if os.path.isdir(str(uri)):
        path = ""
    elif (
        not path
        and str(uri).startswith("cvcpkg://")
        and str(uri).split("@")[0].endswith("scene-austin-south-small")
    ):
        path = AUSTIN_PATH
    pycvc.data_load(
        host.app, str(uri), path=path or "", decoder="city_bundle", name="city", prefix=host.prefix
    )
    host.set("run.uri", str(uri))


def make_world(host, kind, cell=None) -> World:
    """The world ``kind`` names, from the document: its data.city, its world.* keys, or flat.
    ``cell`` is the grid's cell (m; default: 2 m for a city, the generator's world over 600)."""
    if kind == "data":
        load_data_world(host, host.get("run.uri") or AUSTIN, host.get("run.data_path") or None)
        return world_from_data(
            host.app, f"{host.prefix}.data.city", half=host.get_float("run.crop", 600.0) or None,
            cell=cell or 2.0,
        )
    if kind == "generated":
        params = {}
        for k in WORLD_KEYS:
            v = host.get(f"world.{k}")
            if v in (None, ""):
                continue
            # The seed as its text, exactly (a float holds every seed only below 2^53).
            params[k] = v if k in ("seed", "terrain", "city", "terrain_file") else float(v)
        return world_from_generated(generate(params, app=host.app), cell=cell)
    return flat_world(4.84)


# ── drawing and panels ─────────────────────────────────────────────────────────────────────────

#: The generated_world node's parts: the node is the terrain, its meshes and water are top-level
#: nodes beside it (cvc/gl/ariadne/world_nodes.h).
GEN_NODES = (
    "gen",
    "gen_props",
    "gen_buildings",
    "gen_roads",
    "gen_foliage",
    "gen_needles",
    "gen_water",
)


def show_world(host, kind, doc, city=True):
    """Show only the world in use. A scene node's `visible:` hides that node alone (cvcGL keeps
    what it drew as children, or as nodes beside it, on screen), so: the generated world's nodes
    are hidden by name, and the document's city is cleared by pointing data.city at a dataset with
    nothing to draw (the document itself, as text), which a `source: { data }` node then empties.
    make_world points it back at run.uri."""
    host.set("view.city", int(kind == "data"))
    host.set("view.generated", int(kind == "generated"))
    if city and kind != "data":
        pycvc.data_load(host.app, str(doc), decoder="text", name="city", prefix=host.prefix)
    if host.mode == "headless":
        return
    for name in GEN_NODES:
        if host.scene.hasGraphics(name):
            host.scene.getGraphics(name).setVisible(kind == "generated")


def draw_world(host, st):
    w = st["world"]
    for name in ("ground", "walls"):
        if host.scene.hasGraphics(name):
            host.scene.removeGraphics(name)
    if w.kind == "flat":
        mnx, mny, mxx, mxy = w.bounds
        host.lab.add_mesh("ground", [mnx, mny, 0, mxx, mny, 0, mxx, mxy, 0, mnx, mxy, 0],
                          [0, 1, 2, 0, 2, 3], color=(0.45, 0.50, 0.40))  # fmt: skip
        host.lab.add_mesh("walls", *_merge([_box(*b[:4], 0.0, b[4]) for b in w.boxes]),
                          color=(0.80, 0.78, 0.74))  # fmt: skip
    st["camera"] = None


_HUMVEE = {"path": None, "dir": None, "models": {}}


def humvee_model_path(host):
    """A local path to the Humvee's glTF model (``Humvee.glb``), or None while there is none:
    an installed ``vehicle-humvee`` package's, else the document's city package's (the Austin
    package carries it). With another world in use, the Austin package's copy is asked for once
    as the document's ``data.vehicles`` (from the data cache after the first download); it is
    read from there when it has loaded. Written once to a temporary directory."""
    if _HUMVEE["path"]:
        return _HUMVEE["path"]
    try:
        from pycvc_gl.scenes import find_vehicle_model

        _HUMVEE["path"] = find_vehicle_model()
    except Exception:  # noqa: BLE001 - none installed: the packages', or boxes
        pass
    if _HUMVEE["path"] or not hasattr(pycvc, "data_file"):
        return _HUMVEE["path"]
    for name in ("city", "vehicles"):
        path = f"{host.prefix}.data.{name}"
        if pycvc.data_status(host.app, path) != "ready":
            continue
        data = pycvc.data_file(host.app, path, "Humvee.glb")
        if data:
            import tempfile

            _HUMVEE["dir"] = _HUMVEE["dir"] or tempfile.TemporaryDirectory(prefix="pycvc-gl-cars-")
            out = os.path.join(_HUMVEE["dir"].name, "Humvee.glb")
            with open(out, "wb") as f:
                f.write(data)
            _HUMVEE["path"] = out
            return out
    if not pycvc.data_status(host.app, f"{host.prefix}.data.vehicles"):
        pycvc.data_load(host.app, AUSTIN, path=AUSTIN_PATH, decoder="files", name="vehicles",
                        prefix=host.prefix)  # fmt: skip
    return None


def humvee_model(host, length):
    """The Humvee's model at ``length`` m (a ``pycvc_gl.vehicle.VehicleModel``), or None."""
    path = humvee_model_path(host)
    if not path:
        return None
    key = round(float(length), 3)
    if key not in _HUMVEE["models"]:
        try:
            from pycvc_gl.vehicle import VehicleModel

            _HUMVEE["models"][key] = VehicleModel(host.app, path, float(length))
        except Exception as e:  # noqa: BLE001 - say why once, then draw boxes
            print(f"cars: the Humvee model did not load ({e}); boxes instead", file=sys.stderr)
            _HUMVEE["models"][key] = None
    return _HUMVEE["models"][key]


def draw_cars(host, st, own=True):
    """Each car: the Humvee's model for a Humvee (or nav's bicycle, which has a Humvee's body),
    with a tag in the car's colour above it; a box its size for another preset. Its goal post.
    Not ``own`` (a :class:`HostCars`' cars, which the document's world draws): the goal posts
    alone."""
    cars = st["cars"]
    for name in st["nodes"]:
        if host.scene.hasGraphics(name):
            host.scene.removeGraphics(name)
    st["nodes"], st["tracks"] = [], [[] for _ in range(cars.n)]
    u = float(np.max(cars.length))
    modeled = []
    for i in range(cars.n):
        col = COLORS[i % len(COLORS)]
        preset = cars.preset[i] if i < len(getattr(cars, "preset", [])) else None
        model = humvee_model(host, cars.length[i]) if own and preset in (None, "humvee") else None
        if not own:
            pass
        elif model is not None:
            model.add(host.scene, f"car_{i}", col)
            host.lab.add_mesh(f"tag_{i}", *_box(-0.35, -0.35, 0.35, 0.35, 0.0, 0.5), color=col)
            st["nodes"].append(f"tag_{i}")
        else:  # noqa: PLR5501 - a box its size
            host.lab.add_mesh(
                f"car_{i}", *_car_mesh(cars.length[i], cars.width[i], 0.4 * cars.length[i]),
                color=col,
            )  # fmt: skip
        modeled.append(model is not None)
        host.lab.add_mesh(
            f"goal_{i}", *_box(-0.08 * u, -0.08 * u, 0.08 * u, 0.08 * u, 0, 2 * u), color=col
        )
        st["nodes"] += [f"car_{i}", f"goal_{i}"] if own else [f"goal_{i}"]
    st["modeled"] = modeled
    st["own"] = own


def update_scene(host, cars, st):
    import pycvc_gl
    from pycvc_gl.vehicle import seat_transform

    s, w = cars.state(), cars.world
    sampler = None if w.height is None else w.z
    own = not isinstance(cars, HostCars)  # a HostCars' cars are drawn by the document's world
    if not own:
        if len(st.get("tracks", [])) != s.n or st.get("own", True):
            draw_cars(host, st, own=False)
    elif (
        len(st.get("modeled", [])) != s.n
        or len(st.get("sized", [])) != s.n
        or st.get("sized") != list(cars.length)
        or (not all(st["modeled"]) and host.frame_count % 30 == 0 and humvee_model_path(host)
            and any(p in (None, "humvee") for p in cars.preset))  # the model has come since
    ):  # fmt: skip
        draw_cars(host, st)
        st["sized"] = list(cars.length)
    c = s.center
    for i in range(s.n):
        if own:
            host.scene.getGraphics(f"car_{i}").setTransform(
                seat_transform(c[i, 0], c[i, 1], s.heading[i], sampler)
            )
        if own and st["modeled"][i]:
            host.scene.getGraphics(f"tag_{i}").setTransform(
                seat_transform(c[i, 0], c[i, 1], s.heading[i], sampler, lift=2.3)
            )
        gx, gy = s.goal[i]
        host.scene.getGraphics(f"goal_{i}").setTransform(
            [1, 0, 0, gx, 0, 1, 0, gy, 0, 0, 1, w.z(gx, gy), 0, 0, 0, 1]
        )
    if host.frame_count % 3 == 0:
        for i in range(s.n):
            st["tracks"][i] = (st["tracks"][i] + [(s.x[i], s.y[i])])[-300:]
    lift = 0.3
    if host.frame_count % 6 == 0:
        for i in range(s.n):
            for name, pts in ((f"track_{i}", st["tracks"][i]),
                              (f"plan_{i}", [] if st["paths"] is None else st["paths"][i])):  # fmt: skip
                if host.scene.hasGraphics(name):
                    host.scene.removeGraphics(name)
                if len(pts) >= 2 and (
                    name.startswith("track") or host.get_bool("show.plans", True)
                ):
                    host.lab.add_path(
                        name, [(x, y, w.z(x, y) + lift) for x, y in pts], COLORS[i % len(COLORS)]
                    )
                    g = host.scene.geometry_node(name)
                    g.setRenderMode(pycvc_gl.GeometryRenderMode_LINES)
                    g.setLineWidth(3.0 if name.startswith("plan") else 1.5)
    mode = host.get("view.camera", "follow")
    k = min(max(0, host.get_int("view.car", 0)), s.n - 1)
    if mode == "follow":
        if st["camera"] != "follow":
            u = float(np.max(cars.length))
            host.set_many({"back": 4.0 * u, "height": 2.0 * u, "look_ahead": 1.5 * u, "look_up": 0.4 * u,
                           "cam_tau": 0.15, "pos_tau": 0.1}, prefix="viewers.main.camera.track")  # fmt: skip
        host.camera.setMode(pycvc_gl.CameraController.Mode_Track)
        host.camera.feedTrackTarget(float(c[k, 0]), float(c[k, 1]), w.z(c[k, 0], c[k, 1]))
    elif st["camera"] != "overview":
        mnx, mny, mxx, mxy = w.bounds
        host.camera.setMode(pycvc_gl.CameraController.Mode_Orbit)
        host.frame_bounds((mnx, mny, 0.0), (mxx, mxy, 40.0))
    st["camera"] = mode


def rasters(cars, s, p, controller, cost, host, st, for_log=False):
    """The chosen car's pictures: its surroundings' signed distance with the controller's predicted
    path, and the controller's cost (or, under the navigator, its belief) there. As arrays for the
    log, and as pictures for the panels."""
    k = chosen(host, s.n)
    size = raster_size(host, np.max(cars.length))
    sim = getattr(cars, "sim", None)  # a GymCars has no navigator of its own to read
    belief = None
    if cars.navigator and sim:
        belief = np.asarray(pycvc.nav_sim_world_belief_occ(sim, 0))
    elif cars.navigator and hasattr(cars, "belief"):  # HostCars: its world's navigator
        b = cars.belief()
        belief = None if b is None else np.asarray(b)
    field = None
    if not cars.navigator and cost is not None:
        def field(X, Y):  # noqa: E306 - the controller's cost around car k
            return cost(s, p, k, X, Y)
    out = raster_arrays(cars.world, s, k, size, belief=belief, cost=field)
    if for_log and not cars.navigator:  # every car's predicted path: (n, k, 2)
        horizon = max(2, int((host.get_float("view.horizon", 3.0) or 3.0) / DT))
        out["plan"] = rollout(controller, s, p, cars.world, steps=horizon, every=2).astype(
            np.float32
        )
    return out


def show_rasters(host, cars, controller, cost, st, params):
    s = cars.state()
    p = {k: host.get_float(f"ctl.{k}", v) for k, v in PARAMS_DEFAULTS(params).items()}
    if not cars.navigator and (host.frame_count % 6 == 0 or st["paths"] is None):
        horizon = max(2, int(host.get_float("view.horizon", 3.0) / DT))
        st["paths"] = rollout(controller, s, p, cars.world, steps=horizon, every=2)
    elif cars.navigator:
        st["paths"] = None
    if host.mode == "headless" or host.frame_count % 4 != 0:
        return
    k = chosen(host, s.n)
    r = rasters(cars, s, p, controller, cost, host, st)
    path = None if st["paths"] is None else st["paths"][k]
    for name, img in raster_pictures(r, s, k, raster_size(host, np.max(cars.length)), path=path).items():
        host.publish_image(name, img)


def plot_coefficients(host, history: dict, coeffs: dict, k: int):
    """Car ``k``'s first four ``coeffs`` (name -> (n,) array) as the cars_coefficients panel's
    plots: each name's last 240 values, kept in ``history`` (a dict the caller holds), at
    ``plot.coef<j>`` with the name at ``plot.coef<j>_name``; unused plots get an empty name."""
    names = list(coeffs)[:4]
    for j in range(4):
        if j < len(names):
            series = history.setdefault(names[j], [])
            series.append(float(np.asarray(coeffs[names[j]], float).reshape(-1)[k]))
            del series[:-240]
            host.set(f"plot.coef{j}_name", names[j])
            host.set_series(f"plot.coef{j}", series)
        else:
            host.set(f"plot.coef{j}_name", "")


def publish(host, cars, st):
    """The readouts: the run's numbers, a row per car, and the plots."""
    s = cars.state()
    k = chosen(host, s.n)
    st["speed"] = (st["speed"] + [float(s.speed[k])])[-240:]
    if s.n > 1:
        d = np.hypot(s.x[:, None] - s.x[None, :], s.y[:, None] - s.y[None, :]) + np.eye(s.n) * 1e9
        st["gap"] = (st["gap"] + [float(d.min())])[-240:]
    host.set_series("plot.speed", st["speed"])
    host.set_series("plot.gap", st["gap"])
    plot_coefficients(host, st["coef"], st.get("coef_now") or {}, k)
    host.set_many({"time": f"{s.t:.1f}", "plant": s.driving, "world": s.world,
                   "arrived": f"{int(s.reached.sum())} / {s.n}", "arrivals": cars.arrivals,
                   "touching": int(cars.collisions.sum()),
                   "controller": "libcvc navigator" if cars.navigator else "yours"}, prefix="stats")  # fmt: skip
    cmd_s, cmd_a = cars.last_command
    host.set_table("carrows", [
        {"car": str(i), "speed": f"{s.speed[i]:.2f}", "steer": f"{math.degrees(s.steer[i]):.0f}",
         "accel": "" if np.isnan(cmd_a[i]) else f"{cmd_a[i]:.2f}", "goal": f"{s.goal_dist[i]:.0f}",
         "status": "touching" if s.collided[i] else ("arrived" if s.reached[i] else "")}
        for i in range(s.n)])  # fmt: skip


def main(argv=None) -> int:
    """``python -m pycvc_gl.cars``: the template's controller in the package's document."""
    from pycvc_gl import cars_template

    return run(cars_template.controller, cars_template.PARAMS, cost=cars_template.cost, argv=argv)


if __name__ == "__main__":
    sys.exit(main())
