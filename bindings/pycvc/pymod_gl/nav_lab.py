"""pycvc_gl.nav_lab: libcvc's navigation policies side by side, and recorded runs played back.

    python -m pycvc_gl.nav_lab arms --arms default,trained=run/coef.step000200.cvcnav
    python -m pycvc_gl.nav_lab arms --arms default,a=A.cvcnav,b=B.cvcnav --world flat --cars 3 \\
        --headless --frames 600 --log run.cvcrun
    python -m pycvc_gl.nav_lab replay run.cvcrun
    python -m pycvc_gl.nav_lab replay run.cvcrun --at 12 --offscreen --frames 1 --png at12.png
    python -m pycvc_gl.nav_lab scrub run/history.jsonl --agents 8 --ticks 900

**arms** runs several policies side by side in one world, the document's (OW7k (b),
ARIADNE_WORLDS.md §18.11: "Training arms share one world"): each arm's cars are the world's own
vehicles on the plant ``nav_plant.vehicle`` names (``--plant``: kinematic, humvee, roboracer,
dynamic:humvee, ...), all from the same starts to the same goals with the same seed, a collision
group per arm, so the arms drive through one another, each on a navigator of its own. The world
records every arm's navigator each tick it steps (``WorldEntities.begin_arms``, as
``cvc::nav::arms_run`` records sim_worlds). Each arm's cars are boxes in its own colour. A
Retarget (the button, or ``--retarget-at``) moves every arm's goals on the same tick and starts a
leg. The Stats and Ledger windows (libcvc's ``nav_lab_stats`` and ``nav_lab_ledger`` components)
show what each arm did, from the run's log at its last tick; ``--log`` writes that log
(``cvc.nav.run_log/v1``) as the run goes. Headless, the world runs a navigator tick a frame on a
paused clock; drawn, on its clock (Paused, Speed; Step runs one tick).

An arm is ``default`` (libcvc's built-in policy: constant coefficients, alpha 1, beta 3, gamma 4) or
``NAME=PATH.cvcnav`` (a policy coef_trainer saved, a checkpoint, or GRL-SNAM's exported one).
``--scale`` is the frame the policies were trained in (normalized units per metre; GRL-SNAM's at
1/300): the world's navigators plan in it (``WorldEntities.set_nav_scale``), and the log's header
keeps it.

**replay** plays a run log back: it turns on the recorded world from the log's world keys, draws
each arm's ghost and track where it was at the play head, and writes the Stats and Ledger windows as
the live run showed them at that tick, through the same library code, so they are the same cells.
The transport is libcvc's sim_transport (Paused, Speed, Step, Restart), with a Position slider that
scrubs; a click on a chart seeks there. A log with events or pair columns (a host's, under its own
prefix) also gets the Timeline window (libcvc's ``nav_lab_events``): the events on a timeline, a
circle at each showing event's place, and a pair column (``--links``, default the log's first) as
a line between the Ledger arm's agents, coloured by ``--ramp``. Headless, nothing is drawn and no
world is built.

**scrub** watches a policy learn: every checkpoint a training history names (cvc::nav's coef_trainer
``history_path``, or GRL-SNAM's) deployed on one scenario (the built-in blocks, or ``--scenario
TRACE``), cached beside the history; the view shows checkpoint k beside step 0 (cvc::nav's
``scrub_view``): the deployed metric against the step, the training curve, the table, the two
runs' Stats and Ledger at the play head, and their ghosts on the scenario's grid. Each checkpoint is
deployed on each ``--plant`` (default the Jolt Humvee, which stops against the buildings, and nav's
kinematic bicycle, which drives through them; the Humvee alone, or the bicycle without Jolt), and
the Scrub window's Plant combo switches between them.

The windows and the replay's play head are cvc::nav's (cvc/nav/nav_panels.h): this module builds the
worlds, draws the ghosts and wires the events. docs/NAV_LAB.md has the whole model. The shipped
component resolves through ``cvc://``: from an installed libcvc's share, or with
``CVC_ARIADNE_PATH`` pointing at a checkout's ``src/cvc/ariadne``.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import sys
from pathlib import Path

import numpy as np
import pycvc

from pycvc_gl import cars as C
from pycvc_gl.meshes import box, car_mesh, merge

HERE = Path(__file__).resolve().parent
ARMS_DOC = HERE / "nav_lab_arms.ari"
REPLAY_DOC = HERE / "nav_lab_replay.ari"
SCRUB_DOC = HERE / "nav_lab_scrub.ari"
#: Ariadne chart:'s palette (light), slots c0..c7: arm j draws in slot j everywhere.
SLOTS = (0x2A78D6, 0xEB6834, 0x1BAF7A, 0xEDA100, 0xE87BA4, 0x008300, 0x6250D6, 0xE34948)
#: How often a live run's charts are rewritten (frames).
CHART_EVERY = 6
#: A Humvee's length (m): how far apart the starts and goals are drawn.
LENGTH = 4.84


def slot_rgb(j: int) -> tuple[float, float, float]:
    """Arm ``j``'s colour as (r, g, b) in [0, 1]."""
    c = SLOTS[j % len(SLOTS)]
    return ((c >> 16) / 255.0, ((c >> 8) & 0xFF) / 255.0, (c & 0xFF) / 255.0)


def _refuse(who, msg) -> int:
    print(f"nav_lab {who}: {msg}", file=sys.stderr)
    return 2


def sha256(path) -> str:
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


# ── arms ───────────────────────────────────────────────────────────────────────────────────────


def parse_arms(text: str | None, extra=()) -> list[dict]:
    """The arms ``--arms`` (a comma list) and each ``--arm NAME=PATH`` name, in order: each a dict
    ``{name, uri, sha256}``. ``default`` is libcvc's built-in policy. Raises ValueError for an
    unknown bare name, a file that is not there, a repeated name or more arms than colours."""
    items = [t.strip() for t in (text or "").split(",") if t.strip()]
    items += [a.strip() for a in extra if a.strip()]
    out: list[dict] = []
    for item in items:
        name, sep, path = item.partition("=")
        name = name.strip()
        if not sep:
            if name != "default":
                raise ValueError(f"no arm {item!r}: an arm is 'default' or NAME=PATH.cvcnav")
            arm = {"name": "default", "uri": "", "sha256": ""}
        else:
            p = Path(path.strip()).expanduser()
            if not p.is_file():
                raise ValueError(f"the arm {name!r}: no policy at {p}")
            arm = {"name": name, "uri": str(p.resolve()), "sha256": sha256(p)}
        if any(o["name"] == arm["name"] for o in out):
            raise ValueError(f"the arm {arm['name']!r} is named twice")
        out.append(arm)
    if not out:
        raise ValueError("--arms names no arm")
    if len(out) > len(SLOTS):
        raise ValueError(f"at most {len(SLOTS)} arms (one colour each), not {len(out)}")
    return out


def make_fleet(host, plant, arms, starts, goals, *, seed=0, prefix=None, scale=None):
    """One :class:`pycvc_gl.cars.HostCars` per arm in the host's document's world: ``len(starts)``
    cars on ``plant`` (``nav_plant.vehicle``'s names over the document's archetypes) from
    ``starts`` to ``goals`` ((n, 2) world metres), each driven by its arm's policy. Arm j's are in
    collision group j + 1 (the arms drive through one another, each on a navigator of its own) and
    drawn in its colour. With ``prefix`` the world's navigators read the settings under
    ``<prefix>.nav``, as the template's cars do. ``scale`` is the frame every arm's navigator
    plans in (one for the world: :class:`pycvc_gl.cars.HostCars`'s ``scale``); None keeps the
    world's."""
    return [C.HostCars(host, len(starts), plant, seed=seed, navigator=True, starts=starts,
                       goals=goals, nav_weights=a["uri"], sha256=a["sha256"],
                       collision_group=j + 1, prefix=prefix, color=slot_rgb(j), scale=scale)
            for j, a in enumerate(arms)]  # fmt: skip


def starts_and_goals(world, n, seed):
    """``n`` free starts, and goals at least 0.3 of the world's span away, from ``seed``."""
    rng = np.random.default_rng(seed)
    clear = 0.8 * LENGTH
    starts = world.free_points(rng, n, clear, 2.5 * LENGTH)
    goals = world.free_points(rng, n, clear, 4.0 * LENGTH, avoid=starts,
                              avoid_dist=0.3 * world.span)  # fmt: skip
    return np.asarray(starts, float), np.asarray(goals, float)


def open_world(host, kind, overrides=()):
    """Turn on the host's document's world ``kind`` (run.world: data, generated, flat) as the
    ``run.*`` and ``world.*`` keys say (a city of another ``run.uri``; a generated world from the
    ``world.*`` keys, made again when ``overrides`` or the keys set any), and return it as a
    :class:`pycvc_gl.cars.World` over its grid."""
    uri = host.get("run.uri") or ""
    if kind == "data" and uri and uri != C.AUSTIN:
        C.load_data_world(host, uri, host.get("run.data_path") or "")
    regen = kind == "generated" and any(str(k).startswith("world.") for k in overrides)
    C.bring_up_world(host, kind, regenerate=regen)
    return C.host_world(host)


def world_keys(host) -> dict:
    """What rebuilds the world: ``run`` (the world's kind, its uri, the part kept, the crop) and,
    for a generated world, ``world`` (the generator's keys)."""
    run = {k: host.get(f"run.{k}") for k in ("world", "uri", "data_path", "crop")}
    out = {"run": {k: v for k, v in run.items() if v not in (None, "")}}
    if run.get("world") == "generated":
        out["world"] = {k: host.get(f"world.{k}") for k in C.WORLD_KEYS
                        if host.get(f"world.{k}") not in (None, "")}  # fmt: skip
    return out


def world_identity(host) -> dict:
    """The world on by its identity (docs/roadmap/WORLD_IDENTITY.md), for the top of a log header's
    ``world`` object (docs/NAV_LAB.md, "The run log"): a generated world's ``id`` (64 hex),
    ``digest`` and ``spec`` as its node shows them (``world.id``, ``world.digest``,
    ``world.spec``); {} for a world without one."""
    if host.get("run.world") != "generated":
        return {}
    wid = host.get("world.id") or ""
    if len(wid) != 64 or any(c not in "0123456789abcdef" for c in wid):
        return {}
    out = {"id": wid}
    if host.get("world.digest"):
        out["digest"] = host.get("world.digest")
    try:
        out["spec"] = json.loads(host.get("world.spec") or "")
    except ValueError:
        pass
    return out


def settings_of(host) -> dict:
    return {d["path"]: d["value"] for d in C.settings(host.app, host.prefix)}


def parse_point(text):
    """``"x, y"`` -> (x, y), or None for an empty or malformed one."""
    parts = [p for p in (text or "").replace(";", ",").split(",") if p.strip()]
    if len(parts) != 2:
        return None
    try:
        return float(parts[0]), float(parts[1])
    except ValueError:
        return None


def check_goal(world, x: float, y: float, radius: float) -> str:
    """Why ``(x, y)`` is not a goal on ``world`` for a footprint of ``radius`` (m), or "": off the
    world, inside a building, or too tight."""
    mnx, mny, mxx, mxy = world.bounds
    if not (mnx <= x <= mxx and mny <= y <= mxy):
        return "off the world"
    r, c = world.cells(x, y)
    d = float(world.sdf[r, c])
    if d <= 0.0:
        return "inside a building"
    if d < radius:
        return f"too tight ({d:.1f} m clear, the footprint needs {radius:.1f} m)"
    return ""


# ── the ghosts ─────────────────────────────────────────────────────────────────────────────────


class Ghosts:
    """Each arm's agents drawn where they are: a box their size in the arm's colour, see-through,
    a tag above, a track, and each goal's post. Replay and scrub draw with it; a live run without
    ``bodies``, its cars being the world's own vehicles in their arm's colour."""

    def __init__(self, host, world, arms: int, agents: int, bodies: bool = True):
        self.host, self.world = host, world
        self.bodies = bool(bodies)
        self.arms, self.agents = arms, agents
        self.nodes: list[str] = []
        self.tracks = [[[] for _ in range(agents)] for _ in range(arms)]
        self.sized = None
        self.camera = None

    def _draw(self, sizes):
        host = self.host
        for name in self.nodes:
            if host.scene.hasGraphics(name):
                host.scene.removeGraphics(name)
        self.nodes = []
        for j in range(self.arms):
            col = slot_rgb(j)
            for i in range(self.agents):
                length, width, _ = sizes[j][i]
                name = f"arm{j}_{i}"
                if self.bodies:
                    host.lab.add_mesh(name, *car_mesh(length, width, 0.4 * length), color=col)
                    host.scene.geometry_node(name).setOpacity(0.6)
                    self.nodes.append(name)
                host.lab.add_mesh(f"{name}_tag", *box(-0.35, -0.35, 0.35, 0.35, 0, 0.5), color=col)
                self.nodes.append(f"{name}_tag")
        u = float(max(s[0] for arm in sizes for s in arm))
        for i in range(self.agents):
            host.lab.add_mesh(f"goal_{i}", *box(-0.08 * u, -0.08 * u, 0.08 * u, 0.08 * u, 0, 2 * u),
                              color=(0.95, 0.80, 0.10))  # fmt: skip
            self.nodes.append(f"goal_{i}")
        self.sized = sizes

    def update(self, poses, goals, follow=0, track_upto=None):
        """``poses`` (A, N, 6): x, y, heading, length, width, wheelbase; ``goals`` (N, 2);
        ``track_upto`` replaces the tracks with recorded ones ((A, N) lists of (x, y))."""
        import pycvc_gl
        from pycvc_gl.vehicle import seat_transform

        host, w = self.host, self.world
        sampler = None if w.height is None else w.z
        sizes = [[(round(float(p[3]), 3), round(float(p[4]), 3), float(p[5])) for p in arm]
                 for arm in poses]  # fmt: skip
        if self.sized is None or [[s[:2] for s in a] for a in sizes] != [
            [s[:2] for s in a] for a in self.sized
        ]:
            self._draw(sizes)
        centers = []
        for j in range(self.arms):
            for i in range(self.agents):
                x, y, h, _, _, wb = (float(v) for v in poses[j][i])
                cx, cy = x + 0.5 * wb * math.cos(h), y + 0.5 * wb * math.sin(h)
                centers.append((cx, cy))
                if self.bodies:
                    host.scene.getGraphics(f"arm{j}_{i}").setTransform(
                        seat_transform(cx, cy, h, sampler)
                    )
                host.scene.getGraphics(f"arm{j}_{i}_tag").setTransform(
                    seat_transform(cx, cy, h, sampler, lift=2.3 + 0.6 * j)
                )
                if track_upto is None and host.frame_count % 3 == 0:
                    self.tracks[j][i] = (self.tracks[j][i] + [(x, y)])[-600:]
        if track_upto is not None:
            self.tracks = track_upto
        for i, (gx, gy) in enumerate(goals):
            host.scene.getGraphics(f"goal_{i}").setTransform(
                [1, 0, 0, gx, 0, 1, 0, gy, 0, 0, 1, w.z(gx, gy), 0, 0, 0, 1]
            )
        if host.frame_count % 6 == 0 or track_upto is not None:
            for j in range(self.arms):
                for i in range(self.agents):
                    name, pts = f"arm{j}_{i}_track", self.tracks[j][i]
                    if host.scene.hasGraphics(name):
                        host.scene.removeGraphics(name)
                    if len(pts) >= 2:
                        host.lab.add_path(name, [(x, y, w.z(x, y) + 0.3) for x, y in pts],
                                          slot_rgb(j))  # fmt: skip
                        g = host.scene.geometry_node(name)
                        g.setRenderMode(pycvc_gl.GeometryRenderMode_LINES)
                        g.setLineWidth(2.5)
        cx, cy = centers[min(max(follow, 0), self.arms - 1) * self.agents]
        mode = host.get("view.camera", "follow")
        if mode == "follow":
            if self.camera != "follow":
                u = float(max(s[0] for a in sizes for s in a))
                # high behind the arm, looking down at it: over the buildings of a city street
                host.set_many({"back": 5.0 * u, "height": 7.0 * u, "look_ahead": 1.0 * u,
                               "look_up": 0.0, "cam_tau": 0.15, "pos_tau": 0.1},
                              prefix="viewers.main.camera.track")  # fmt: skip
            host.camera.setMode(pycvc_gl.CameraController.Mode_Track)
            host.camera.feedTrackTarget(cx, cy, w.z(cx, cy))
        elif self.camera != mode:
            mnx, mny, mxx, mxy = w.bounds
            host.camera.setMode(pycvc_gl.CameraController.Mode_Orbit)
            host.frame_bounds((mnx, mny, 0.0), (mxx, mxy, 40.0))
        self.camera = mode


class Overlays:
    """What a replay draws from a log's pairs and events (cvc::nav's replay_view frame): each link
    as a line from its first agent half way to the other, in its ramp colour (a line of each
    colour one node), and a circle at each showing event's place in its kind's colour."""

    def __init__(self, host, world):
        self.host, self.world = host, world
        self.nodes: list[str] = []
        self.shown = None

    def update(self, f):
        """Redraw for frame ``f`` (nav_replay_view_update's) when its tick, links or zones change."""
        import pycvc_gl

        links, zones = f.get("links") or [], f.get("zones") or []
        key = (f["k"], f.get("pair_column"), f.get("pair_tick"), len(links),
               tuple(z["event"] for z in zones))  # fmt: skip
        if key == self.shown:
            return
        self.shown = key
        host, w = self.host, self.world
        for name in self.nodes:
            if host.scene.hasGraphics(name):
                host.scene.removeGraphics(name)
        self.nodes = []
        by_colour: dict[str, list] = {}
        for ln in links:
            a = (ln["x0"], ln["y0"], w.z(ln["x0"], ln["y0"]) + 0.6)
            b = (ln["x1"], ln["y1"], w.z(ln["x1"], ln["y1"]) + 0.6)
            by_colour.setdefault(ln["colour"], [ln["rgb"]]).append((a, b))
        for j, (rgb, *segs) in enumerate(by_colour.values()):
            name = f"links_{j}"
            host.lab.add_segments(name, segs, tuple(rgb))
            g = host.scene.geometry_node(name)
            g.setRenderMode(pycvc_gl.GeometryRenderMode_LINES)
            g.setLineWidth(3.0)
            self.nodes.append(name)
        for j, z in enumerate(zones):
            r = z["r"] if z["r"] > 0 else 0.6 * LENGTH
            pts = [(z["x"] + r * math.cos(2 * math.pi * s / 48),
                    z["y"] + r * math.sin(2 * math.pi * s / 48)) for s in range(49)]  # fmt: skip
            name = f"zone_{j}"
            host.lab.add_path(name, [(x, y, w.z(x, y) + 0.5) for x, y in pts], slot_rgb(z["slot"]))
            g = host.scene.geometry_node(name)
            g.setRenderMode(pycvc_gl.GeometryRenderMode_LINES)
            g.setLineWidth(2.5)
            self.nodes.append(name)


def _follow(host, names) -> int:
    v = host.get("view.arm", "")
    return names.index(v) if v in names else 0


# ── the commands ───────────────────────────────────────────────────────────────────────────────


def _host(args, doc, name):
    from pycvc_gl.ariadne import Host

    host = Host(mode=args.mode, name=name, width=args.width, height=args.height,
                component_paths=[C.COMPONENTS])  # fmt: skip
    pycvc.data_allow_network(host.app, ["https://cvcpkg.org"])
    host.load(str(doc))
    return host


def run_arms(argv) -> int:
    from pycvc_gl.ariadne import main_args

    ns = main_args(argv)
    p = argparse.ArgumentParser(prog="python -m pycvc_gl.nav_lab arms")
    p.add_argument("--arms", default="default", help="a comma list: default, NAME=PATH.cvcnav")
    p.add_argument("--arm", action="append", default=[], help="one more arm, NAME=PATH.cvcnav")
    p.add_argument("--plant", default=None, help="nav_plant.vehicle (default the document's)")
    p.add_argument("--cars", type=int, default=1, help="agents per arm (default 1)")
    p.add_argument("--seed", type=int, default=0, help="the starts and goals")
    p.add_argument("--scale", type=float, default=C.SCALE,
                   help="the policies' frame, normalized units per metre (default 0.05, "
                        "GRL-SNAM's 0.00333): the world's navigators plan in it")  # fmt: skip
    p.add_argument("--retarget-at", type=float, action="append", default=[],
                   help="retarget every arm at this time (s; to arms.goal, else a drawn point)")
    C.add_args(p)
    args = p.parse_args(ns.rest)
    for k, v in vars(ns).items():
        if k != "rest":
            setattr(args, k, v)
    try:
        arms = parse_arms(args.arms, args.arm)
    except ValueError as e:
        return _refuse("arms", e)
    if not (np.isfinite(args.scale) and args.scale > 0.0):
        return _refuse("arms", f"--scale {args.scale:g}: a scale is finite and > 0")
    if not hasattr(getattr(pycvc, "WorldEntities", None), "begin_arms"):
        return _refuse("arms", "this pycvc has no WorldEntities.begin_arms (libcvc after 4.0.16)")
    host = _host(args, ARMS_DOC, "nav_lab")
    overrides = C.apply_settings(host, args, {"nav_plant.vehicle": args.plant})
    plant = host.get("nav_plant.vehicle", "kinematic") or "kinematic"
    kind = host.get("run.world", "flat") or "flat"
    keys = world_keys(host)
    drawn = host.mode != "headless"
    ents = host.entities
    quanta = max(1, int(round(C.DT / C.QUANTUM)))  # a navigator tick of the world's clock
    if not drawn:  # lockstep: the world runs the ticks asked for, a tick a frame, none on real time
        host.set("sim.paused", "1")
    try:
        world = open_world(host, kind, overrides)
        keys.update(world_identity(host))  # a generated world by its id, once it is up
        starts, goals = starts_and_goals(world, max(1, args.cars), args.seed)
        fleet = make_fleet(host, plant, arms, starts, goals, seed=args.seed, prefix=host.prefix,
                           scale=args.scale)  # fmt: skip
        # The run begins once every arm's cars are placed (the world's next tick places them),
        # its log keeping the settings they drive with (the navigators seed nav.* first).
        for _ in range(60):
            ents.pull_nav_keys()
            if ents.begin_arms([c.ids for c in fleet], arms, seed=args.seed, scene=world.kind,
                               plant=fleet[0].driving, world=json.dumps(keys),
                               settings=json.dumps(settings_of(host)),
                               meta=json.dumps({"scale": fleet[0].scale,
                                                "host": "pycvc_gl.nav_lab"}),
                               log_path=args.log or ""):  # fmt: skip
                break
            if "not placed" not in ents.why():
                break
            if host.get_bool("sim.paused"):
                host.runtime.step_world(quanta)
            host.step(1.0 / 30.0)
        if not ents.arms_on():
            raise RuntimeError(f"the arms did not begin: {ents.why()}")
    except Exception as e:  # noqa: BLE001 - the world or the arms: the run ends with its reason
        host.close()
        return _refuse("arms", e)
    log = ents.arms_log()
    names = [a["name"] for a in arms]
    host.set_many({"on": "1", "live": "1", "status": "", "names": "\n".join(names)},
                  prefix="arms")  # fmt: skip
    for key in ("view.arm", "ledger.agent"):
        if host.get(key, "") not in names:
            host.set(key, names[0])
    host.set("demo.title", f"{len(arms)} arms on {plant}: {', '.join(names)}")
    rng = np.random.default_rng(args.seed + 1)
    radius = 0.5 * float(fleet[0].width[0])
    st = {"pending": None, "due": sorted(args.retarget_at), "error": None, "frame": 0}
    ghosts = Ghosts(host, world, len(arms), len(starts), bodies=False) if drawn else None

    def retarget(to=None):
        """Every arm's goals move before the next tick: agent 0's to ``to``, else fresh ones."""
        n = len(starts)
        g = np.asarray(fleet[0].goals, float).copy()
        if to is not None:
            why = check_goal(world, to[0], to[1], radius)
            if why:
                host.set("arms.status", f"not there: {why}")
                return
            g[0] = to
        else:
            g = world.free_points(rng, n, 0.8 * LENGTH, 4.0 * LENGTH, avoid=fleet[0].state().pos,
                                  avoid_dist=0.3 * world.span)  # fmt: skip
        if not ents.arms_retarget(np.asarray(g, float).tolist()):
            host.set("arms.status", "the run has ended (the world changed under it)")
            return
        legs = len(pycvc.nav_run_log_legs(log))
        host.set("arms.status", f"leg {legs}: every arm to new goals from tick "
                                f"{pycvc.nav_run_log_ticks(log)}")  # fmt: skip

    def step():  # a navigator tick of the world, run by the next frame
        host.runtime.step_world(quanta)

    host.on("arms.retarget", lambda: st.update(pending=parse_point(host.get("arms.goal")) or "draw"))
    host.on("arms.seek", lambda: None)  # a live run has no play head to move
    host.on("sim.step", step)  # paused: Step runs one navigator tick
    host.on("sim.restart", lambda: host.set("arms.status", "a live run does not restart"))

    @host.on_frame
    def tick(dt):
        # The world steps itself before this: on its clock drawn (Paused, Speed), else the tick
        # the last frame asked for. Between its ticks the goals may move.
        try:
            k = pycvc.nav_run_log_ticks(log)
            if st["pending"] is not None:
                to, st["pending"] = st["pending"], None
                retarget(None if to == "draw" else to)
            if st["due"] and k * C.DT >= st["due"][0] - 1e-9:
                st["due"].pop(0)
                retarget(parse_point(host.get("arms.goal")))
            if not drawn and ents.arms_on():
                step()
            charts = hasattr(host, "set_plot") and (st["frame"] % CHART_EVERY == 0)
            pycvc.nav_run_log_publish(host.app, host.prefix, log, -1, charts=charts)
            legs = len(pycvc.nav_run_log_legs(log))
            host.set("arms.time", f"t = {k * C.DT:.1f} s, tick {k}, leg {legs}")
            st["frame"] += 1
            if ghosts is not None and k:
                poses = pycvc.nav_run_log_poses(log, k * C.DT)
                ghosts.update(poses, fleet[0].goals, _follow(host, names))
        except Exception as e:  # noqa: BLE001 - a failure ends the run with its reason
            import traceback

            traceback.print_exc()
            st["error"] = str(e)
            host.request_close()

    if not drawn:
        step()  # the first frame's tick
    host.run(fps=30, frames=args.frames or None)
    ents.end_arms()
    if args.png and drawn:
        host.snapshot(args.png)
    if args.log:
        print(f"nav_lab arms: {pycvc.nav_run_log_ticks(log)} ticks of {len(arms)} arms to "
              f"{args.log}")  # fmt: skip
    rows = pycvc.nav_run_log_tables(log)["arms.stats"]
    arrivals = 0
    for r in rows:
        print(f"nav_lab arms: {r['arm']:>12}: clearance {r['clear_min']} / {r['clear_mean']} m, "
              f"{r['pen']} penetrating, {r['path']} m in {r['elapsed']} s, {r['ms']} ms/tick, "
              f"reached {r['reached']}")  # fmt: skip
        arrivals += r["reached"] == "yes" or (r["reached"].split("/")[0].isdigit()
                                              and int(r["reached"].split("/")[0]) > 0)
    code = host.exit_code()
    host.close()
    return C.exit_code(code, error=st["error"], arrivals=arrivals,
                       min_arrivals=args.min_arrivals, who="nav_lab arms")  # fmt: skip


def run_replay(argv) -> int:
    from pycvc_gl.ariadne import main_args

    ns = main_args(argv)
    p = argparse.ArgumentParser(prog="python -m pycvc_gl.nav_lab replay")
    p.add_argument("log", help="a run log (cvc.nav.run_log/v1)")
    p.add_argument("--at", type=float, default=0.0, help="start the play head here (s)")
    p.add_argument("--loop", action="store_true", help="play it again from the start at the end")
    p.add_argument("--paused", action="store_true", help="start paused (at --at)")
    p.add_argument("--camera", choices=("follow", "orbit"), default=None)
    p.add_argument("--links", default=None,
                   help="the pair column drawn between the agents (default the log's first; "
                        "none for none)")  # fmt: skip
    p.add_argument("--ramp", default=None,
                   help='the links\' colours, "v colour, ..." (#rrggbb, #rgb or c0..c7; default '
                        "red to green over the column's range)")  # fmt: skip
    p.add_argument("--hold", type=float, default=None,
                   help="how long a marker shows after its tick (s, default 2)")
    args = p.parse_args(ns.rest)
    for k, v in vars(ns).items():
        if k != "rest":
            setattr(args, k, v)
    try:
        log = pycvc.nav_run_log_read(args.log)
    except RuntimeError as e:
        return _refuse("replay", e)
    head = json.loads(pycvc.nav_run_log_header(log))
    if not pycvc.nav_run_log_ticks(log) or not head.get("arms"):
        return _refuse("replay", f"{args.log}: the run has no ticks")
    host = _host(args, REPLAY_DOC, "nav_lab")
    keys = head.get("world") or {}
    host.set_many({k: v for k, v in (keys.get("run") or {}).items() if v not in (None, "")},
                  prefix="run")  # fmt: skip
    host.set_many({k: v for k, v in (keys.get("world") or {}).items() if v not in (None, "")},
                  prefix="world")  # fmt: skip
    names = [a["name"] for a in head["arms"]]
    host.set_many({"names": "\n".join(names), "status": "", "on": "1", "live": "0"}, prefix="arms")
    host.set("view.arm", names[0])
    host.set("ledger.agent", names[0])
    if args.loop:
        host.set("play.loop", "1")
    if args.paused:
        host.set("sim.paused", "1")
    if args.camera:
        host.set("view.camera", args.camera)
    pair_columns = (head.get("columns") or {}).get("pair") or []
    host.set("replay.pair.column", args.links or (pair_columns[0] if pair_columns else "none"))
    if args.ramp is not None:
        host.set("replay.pair.ramp", args.ramp)
    if args.hold is not None:
        host.set("replay.hold", f"{args.hold:g}")
    host.set("replay.title", f"{head.get('scene', '?')} on {head.get('plant', '?')}: "
                             f"{len(names)} arms, {', '.join(names)}; seed {head.get('seed')}")  # fmt: skip
    ticks = pycvc.nav_run_log_ticks(log)
    host.set("replay.made", f"libcvc {head.get('libcvc') or '?'}; {ticks} ticks of "
                            f"{head.get('dt', 0):g} s, {len(pycvc.nav_run_log_legs(log))} legs")  # fmt: skip
    view = pycvc.nav_replay_view_create(log, args.at)
    host.on("sim.step", lambda: pycvc.nav_replay_view_step(view))
    host.on("sim.restart", lambda: pycvc.nav_replay_view_restart(view, host.app, host.prefix))
    host.on("arms.seek", lambda: pycvc.nav_replay_view_seek(view, host.app, host.prefix))
    host.on("arms.retarget", lambda: None)
    drawn = host.mode != "headless"
    ghosts, overlays = None, None
    a = pycvc.nav_run_log_arrays(log) if drawn else None
    if drawn:
        kind = (keys.get("run") or {}).get("world", "flat")
        try:
            world = open_world(host, kind, [f"world.{k}" for k in keys.get("world") or {}])
        except Exception as e:  # noqa: BLE001 - the recorded world is not to be had here
            host.close()
            return _refuse("replay", e)
        ghosts = Ghosts(host, world, len(names), int(head.get("agents", 1)))
        overlays = Overlays(host, world)
    charts = hasattr(host, "set_plot")
    every = max(1, ticks // 600)

    @host.on_frame
    def frame(dt):
        f = pycvc.nav_replay_view_update(view, host.app, host.prefix, dt, charts=charts)
        if ghosts is not None:
            k = f["k"]
            tracks = [[list(zip(a["x"][: k + 1 : every, j, i].tolist(),
                                a["y"][: k + 1 : every, j, i].tolist(), strict=True))
                       for i in range(a["x"].shape[2])] for j in range(a["x"].shape[1])]  # fmt: skip
            goals = np.stack([a["goal_x"][k, 0], a["goal_y"][k, 0]], 1)
            ghosts.update(f["poses"], goals, _follow(host, names), track_upto=tracks)
            if overlays is not None:
                overlays.update(f)

    host.run(fps=30, frames=args.frames or None)
    if args.png and drawn:
        host.snapshot(args.png)
    code = host.exit_code()
    host.close()
    return code


def draw_grid(host, world):
    """A grid world (:func:`grid_world`) drawn: flat ground over its bounds and its blocked cells'
    boxes (its ``info["boxes"]``)."""
    for name in ("ground", "walls"):
        if host.scene.hasGraphics(name):
            host.scene.removeGraphics(name)
    mnx, mny, mxx, mxy = world.bounds
    host.lab.add_mesh("ground", [mnx, mny, 0, mxx, mny, 0, mxx, mxy, 0, mnx, mxy, 0],
                      [0, 1, 2, 0, 2, 3], color=(0.45, 0.50, 0.40))  # fmt: skip
    boxes = world.info.get("boxes") or []
    if boxes:
        host.lab.add_mesh("walls", *merge([box(*b[:4], 0.0, b[4]) for b in boxes]),
                          color=(0.80, 0.78, 0.74))  # fmt: skip


def grid_world(occ, bounds, kind="grid", height=1.5) -> C.World:
    """A ``pycvc_gl.cars.World`` from an occupancy grid over ``bounds``, its blocked cells drawn
    as boxes ``height`` m tall (each row's runs merged, in its ``info["boxes"]``), on flat
    ground."""
    occ = np.ascontiguousarray(np.asarray(occ, np.uint8))
    rows, cols = occ.shape
    mnx, mny, mxx, mxy = bounds
    cx, cy = (mxx - mnx) / (cols - 1), (mxy - mny) / (rows - 1)
    boxes = []
    for r in range(rows):
        c = 0
        while c < cols:
            if not occ[r, c]:
                c += 1
                continue
            c0 = c
            while c < cols and occ[r, c]:
                c += 1
            boxes.append((mnx + (c0 - 0.5) * cx, mny + (r - 0.5) * cy, mnx + (c - 0.5) * cx,
                          mny + (r + 0.5) * cy, height))  # fmt: skip
    w = C.World("flat", occ, tuple(float(b) for b in bounds), None,
                {"source": kind, "boxes": boxes})
    return w


def run_scrub(argv) -> int:
    from pycvc_gl.ariadne import main_args

    ns = main_args(argv)
    p = argparse.ArgumentParser(prog="python -m pycvc_gl.nav_lab scrub")
    p.add_argument("history", help="a training history (JSON lines) whose checkpoints name a "
                                   ".cvcnav blob: coef_trainer's history_path, or GRL-SNAM's")  # fmt: skip
    p.add_argument("--run", type=int, default=-1, help="which run in the file (default the last)")
    p.add_argument("--scenario", default="", help="an input trace whose world to deploy on "
                                                  "(default: the built-in blocks)")  # fmt: skip
    p.add_argument("--agents", type=int, default=4, help="the built-in scenario's agents")
    p.add_argument("--seed", type=int, default=0, help="the built-in scenario's seed")
    p.add_argument("--ticks", type=int, default=600, help="each checkpoint's ticks (0.05 s each)")
    p.add_argument("--no-cache", action="store_true", help="deploy every checkpoint again")
    p.add_argument("--report", default=None, help="write every checkpoint's metrics (JSON)")
    p.add_argument("--at", type=int, default=None, help="start at checkpoint k (default the pick)")
    p.add_argument("--plant", action="append", default=None,
                   help="what the agents drive, more than once for several (pycvc.plant_host's "
                        "names; default humvee and kinematic, or kinematic without Jolt)")  # fmt: skip
    args = p.parse_args(ns.rest)
    for k, v in vars(ns).items():
        if k != "rest":
            setattr(args, k, v)
    plants = list(dict.fromkeys(args.plant or (["humvee", "kinematic"]
                                               if pycvc.plant_host.available() else ["kinematic"])))  # fmt: skip
    try:
        s = pycvc.nav_scrub_create(args.history, run=args.run, scenario=args.scenario,
                                   agents=args.agents, seed=args.seed, ticks=args.ticks,
                                   use_cache=not args.no_cache,
                                   k=-1 if args.at is None else args.at, plants=plants)  # fmt: skip
    except RuntimeError as e:
        return _refuse("scrub", e)
    info = pycvc.nav_scrub_info(s)
    for line in info["lines"]:
        print(line)
    if info["missing"]:
        print(f"scrub: {len(info['missing'])} saved policies are not there (first: "
              f"{info['missing'][0]})", file=sys.stderr)  # fmt: skip
    if args.report:
        Path(args.report).write_text(pycvc.nav_scrub_report(s))
        print(f"scrub: {len(info['checkpoints'])} checkpoints on {info['plant']} to {args.report}")
    host = _host(args, SCRUB_DOC, "nav_lab")
    host.on("scrub.prev", lambda: pycvc.nav_scrub_prev(s))
    host.on("scrub.next", lambda: pycvc.nav_scrub_next(s))
    host.on("scrub.pick_step", lambda: pycvc.nav_scrub_pick_step(s, host.app, host.prefix))
    host.on("sim.step", lambda: pycvc.nav_scrub_step(s))
    host.on("sim.restart", lambda: pycvc.nav_scrub_restart(s, host.app, host.prefix))
    host.on("arms.seek", lambda: pycvc.nav_scrub_seek(s, host.app, host.prefix))
    host.on("arms.retarget", lambda: None)
    drawn = host.mode != "headless"
    ghosts, world = None, None
    if drawn:
        occ, bounds = pycvc.nav_scrub_world(s)
        world = grid_world(occ, bounds)
        draw_grid(host, world)
    charts = hasattr(host, "set_plot")
    st = {"shown": None, "log": None, "a": None}

    @host.on_frame
    def frame(dt):
        f = pycvc.nav_scrub_view_update(s, host.app, host.prefix, dt, charts=charts)
        if world is None:
            return
        nonlocal ghosts
        if st["shown"] != (f["checkpoint"], f["plant"]):  # the pair's recorded tracks
            st["shown"] = (f["checkpoint"], f["plant"])
            a0 = pycvc.nav_run_log_arrays(pycvc.nav_scrub_log(s, 0))
            ak = pycvc.nav_run_log_arrays(pycvc.nav_scrub_log(s, f["checkpoint"]))
            st["a"] = (a0, ak)
            if ghosts is None:
                ghosts = Ghosts(host, world, 2, a0["x"].shape[2])
        k = f["k"]
        every = max(1, len(st["a"][0]["t"]) // 600)
        tracks = [[list(zip(a["x"][: k + 1 : every, 0, i].tolist(),
                            a["y"][: k + 1 : every, 0, i].tolist(), strict=True))
                   for i in range(a["x"].shape[2])] for a in st["a"]]  # fmt: skip
        a0 = st["a"][0]
        goals = np.stack([a0["goal_x"][k, 0], a0["goal_y"][k, 0]], 1)
        ghosts.update(f["poses"], goals, 1, track_upto=tracks)

    host.run(fps=30, frames=args.frames or None)
    if args.png and drawn:
        host.snapshot(args.png)
    code = host.exit_code()
    host.close()
    return code


COMMANDS = {"arms": run_arms, "replay": run_replay, "scrub": run_scrub}


def main(argv=None) -> int:
    argv = list(sys.argv[1:] if argv is None else argv)
    if not argv or argv[0] not in COMMANDS:
        print("usage: python -m pycvc_gl.nav_lab {arms|replay|scrub} ...  (docs/NAV_LAB.md)",
              file=sys.stderr)  # fmt: skip
        return 2
    return COMMANDS[argv[0]](argv[1:])


if __name__ == "__main__":
    sys.exit(main())
