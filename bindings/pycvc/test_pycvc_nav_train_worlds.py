"""pycvc: the coef trainer on many worlds (docs/roadmap/WORLD_IDENTITY.md section 8, WI5).

  1. a split's train role (two members of a small family) trains, the history names the family, the
     split, the role and both worlds, every checkpoint the split and its held-out pass on the
     validation role, and fitness="heldout" ends on the checkpoint with the least held-out loss;
  2. world ids from a registry file: the same seed draws the same worlds in the same order;
  3. a world the registry does not know fails by name;
  4. on a plain occupancy scene, a callable fitness picks the checkpoint and gets each one's .cvcnav.
"""

from __future__ import annotations

import json
import os
import sys
import tempfile

import numpy as np
import pycvc

if not hasattr(pycvc, "nav_train_coef_mlp") or not hasattr(pycvc, "world_family_id"):
    print("pycvc lacks nav_train_coef_mlp or world families - skipping")
    sys.exit(0)

FAMILY = json.dumps({
    "format": "cvc.world_family/1",
    "generator": {"name": "generated_world", "version": 2},
    "base": {"half_m": 60, "trees": 6, "rocks": 4, "amp_m": 8},
    "ranges": {"buildings": {"int": [3, 9]}},
    "seeds": [1, 100],
})
FAMILY_ID = pycvc.world_family_id(FAMILY)
SPLIT = json.dumps({
    "format": "cvc.world_split/1", "family": FAMILY_ID,
    "roles": {"train": [[1, 2]], "validation": [[50, 50]]},
})
SPLIT_ID = pycvc.world_split_id(SPLIT)
MISSING = "0123456789abcdef" * 4

# The frame and vehicle, normalized at 0.05 units a metre: nav_scrub's Humvee (1.2 m, 3 m, 8 m/s).
FRAME = dict(scale=0.05, rr=0.06, d_hat=0.15, dt=0.05, vmax=0.4)


def train(out, occ=None, extent=(0.0, 0.0, 0.0, 0.0), steps=4, seed=3, **kw):
    """A short run: small batches and a small net."""
    return pycvc.nav_train_coef_mlp(
        occ, *extent, FRAME["scale"], FRAME["rr"], FRAME["d_hat"], FRAME["dt"], FRAME["vmax"],
        steps, 8, 12, 4, 16, 1e-3, 3.0, 5.0, seed, 0, 0, out, **kw)


def history(path):
    with open(path) as f:
        return [json.loads(line) for line in f if line.strip()]


def test_split_trains_and_names_its_worlds(tmp):
    hist = os.path.join(tmp, "split.jsonl")
    backend = train(os.path.join(tmp, "split.cvcnav"), history_path=hist, checkpoint_every=2,
                    checkpoint_prefix=os.path.join(tmp, "coef"), fitness="heldout", split=SPLIT,
                    family=FAMILY, cell_m=3.0)
    assert backend == 0.0, "a world list trains on the CPU"
    assert os.path.getsize(os.path.join(tmp, "split.cvcnav")) > 0
    m1, m2 = pycvc.world_family_member_ids(FAMILY, 1, 2)
    (m50,) = pycvc.world_family_member_ids(FAMILY, 50, 50)
    h = history(hist)
    head = h[0]
    assert head["kind"] == "header" and head["schema"] == "cvc.nav.coef_train_history/v1"
    assert (head["family"], head["split"], head["role"]) == (FAMILY_ID, SPLIT_ID, "train")
    assert sorted(head["worlds"]) == sorted([m1, m2])
    assert head["heldout_role"] == "validation" and head["heldout_worlds"] == [m50]
    assert head["world_scene"]["cell_m"] == 3.0 and head["world_scene"]["scale"] == 0.05
    steps = [r for r in h if r["kind"] == "step"]
    assert sorted(r["world"] for r in steps) == sorted([m1, m1, m2, m2]), "each once a pass"
    checks = [r for r in h if r["kind"] == "checkpoint"]
    assert [r["step"] for r in checks] == [0, 2, 4]
    for r in checks:
        assert r["split"] == SPLIT_ID
        assert r["heldout"]["role"] == "validation"
        assert [w["id"] for w in r["heldout"]["worlds"]] == [m50]
        assert r["fitness"] == -r["heldout"]["loss"], "selected on the held-out loss"
        assert os.path.exists(r["blob"])
    end = h[-1]
    best = min(checks, key=lambda r: r["heldout"]["loss"])
    assert end["selected_step"] == best["step"]
    assert sorted(end["worlds"]) == sorted([m1, m2])


def test_ids_from_a_registry_draw_in_the_seeds_order(tmp):
    registry = os.path.join(tmp, "worlds.jsonl")
    with open(registry, "w") as f:
        for i in (3, 4, 5):
            f.write(pycvc.world_family_member(FAMILY, i) + "\n")
    ids = pycvc.world_family_member_ids(FAMILY, 3, 5)
    orders = []
    for run in range(2):
        hist = os.path.join(tmp, f"ids{run}.jsonl")
        train(os.path.join(tmp, f"ids{run}.cvcnav"), steps=6, seed=5, history_path=hist,
              worlds=ids, registry=registry)
        h = history(hist)
        assert h[0]["split"] is None and h[0]["role"] is None and h[0]["family"] is None
        orders.append([r["world"] for r in h if r["kind"] == "step"])
    assert orders[0] == orders[1], "the same seed, the same worlds in the same order"
    assert sorted(orders[0]) == sorted(ids * 2), "every world once a pass"


def test_a_missing_world_fails_by_name(tmp):
    try:
        train(os.path.join(tmp, "missing.cvcnav"), worlds=[MISSING])
    except RuntimeError as e:
        assert MISSING in str(e), str(e)
    else:
        raise AssertionError("trained on a world the registry does not know")


def test_a_callable_fitness_picks_on_a_plain_scene(tmp):
    occ = np.zeros((41, 41), dtype=np.uint8)
    occ[0, :] = occ[-1, :] = occ[:, 0] = occ[:, -1] = 1
    occ[15:25, 15:25] = 1
    seen = []

    def fitness(step, path):
        assert os.path.getsize(path) > 0, "the checkpoint is on disk"
        seen.append(step)
        return -abs(step - 2)  # step 2 is the best

    hist = os.path.join(tmp, "plain.jsonl")
    train(os.path.join(tmp, "plain.cvcnav"), occ=occ, extent=(-40.0, -40.0, 40.0, 40.0),
          history_path=hist, checkpoint_every=2, fitness=fitness)
    assert seen == [0, 2, 4]
    h = history(hist)
    assert "worlds" not in h[0], "one scene: no world fields"
    assert h[-1]["selected_step"] == 2
    try:
        train(os.path.join(tmp, "bad.cvcnav"), occ=occ, extent=(-40.0, -40.0, 40.0, 40.0),
              fitness=lambda step, path: 1 / 0)
    except RuntimeError as e:
        assert "division" in str(e), str(e)
    else:
        raise AssertionError("a fitness that raises ends training")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as d:
        for name, fn in list(globals().items()):
            if name.startswith("test_") and callable(fn):
                fn(d)
                print("ok", name)
