"""pycvc: world families, splits and sealed sets (docs/roadmap/WORLD_IDENTITY.md section 7, WI4).

  1. a family's id and its members' ids are what an independent computation gives (hashlib over
     the canonical bytes world_family.h documents, the draw in Python integers);
  2. a member's spec reads back as itself, keeps its ranges and has the member's id;
  3. a split's roles never share a world;
  4. a sealed manifest opens once per campaign: a second open raises, and the log lists both.
"""

from __future__ import annotations

import hashlib
import json
import os
import sys
import tempfile

import pycvc

if not hasattr(pycvc, "world_family_id"):
    print("pycvc lacks world_family_id - skipping")
    sys.exit(0)

LIB = hashlib.sha256(b"family test library").hexdigest()
FAMILY = json.dumps({
    "format": "cvc.world_family/1",
    "generator": {"name": "generated_world", "version": 1},
    "base": {"half_m": 160, "trees": 40, "rocks": 12},
    "ranges": {"amp_m": {"step": [10, 60, 2.5]},
               "buildings": {"int": [0, 48]},
               "preset": {"choice": ["standard", "urban", "forest"]},
               "water_level_m": {"choice": [-4, 0, 1.25]}},
    "seeds": [1, 1000],
    "inputs": {"building_library": {"sha256": LIB, "uri": "libs/test.glb"}},
}, indent=1)

# ── the reference: everything below is computed here, not by libcvc ──

BASE = {"cell_m": "5", "city": '"districts"', "edge": '"wall"', "half_m": "160",
        "max_terrain_n": "2049", "ontology": '"merged_default"', "raster_n": "385",
        "rocks": "12", "terrain": '"fbm"', "theme": '""', "tree_gen": "5", "trees": "40",
        "waterline_sliver_m": "0.5"}


def decimal(q: int) -> str:
    """Millionths as the spec writes a real."""
    sign, u = ("-", -q) if q < 0 else ("", q)
    s = sign + str(u // 1000000)
    if u % 1000000:
        s += "." + ("%06d" % (u % 1000000)).rstrip("0")
    return s


RANGES = {
    "amp_m": ('{"step":[10,60,2.5]}', [decimal(q) for q in range(10_000000, 60_000001, 2_500000)]),
    "buildings": ('{"int":[0,48]}', [str(v) for v in range(0, 49)]),
    "preset": ('{"choice":["standard","urban","forest"]}', ['"standard"', '"urban"', '"forest"']),
    "water_level_m": ('{"choice":[-4,0,1.25]}', ["-4", "0", "1.25"]),
}


def obj(kv: dict) -> str:
    return "{" + ",".join('"%s":%s' % (k, kv[k]) for k in sorted(kv)) + "}"


INPUTS = obj({"building_library": '{"sha256":"%s"}' % LIB})
GENERATOR = '{"name":"generated_world","version":1}'
CANONICAL = obj({"base": obj(BASE), "format": '"cvc.world_family/1"', "generator": GENERATOR,
                 "inputs": INPUTS, "ranges": obj({k: v[0] for k, v in RANGES.items()}),
                 "seeds": "[1,1000]"})
FAMILY_ID = hashlib.sha256(CANONICAL.encode()).hexdigest()
M64 = (1 << 64) - 1


def draw(i: int, param: str, n: int) -> int:
    h = hashlib.sha256(("%s/%d/%s" % (FAMILY_ID, i, param)).encode()).digest()
    state = int.from_bytes(h[:8], "little")
    threshold = ((1 << 64) - n) % n
    while True:
        state = (state + 0x9E3779B97F4A7C15) & M64
        z = state
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & M64
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & M64
        r = z ^ (z >> 31)
        if r >= threshold:
            return r % n


def member_id(i: int) -> str:
    params = dict(BASE)
    for name, (_, values) in RANGES.items():
        params[name] = values[draw(i, name, len(values))]
    spec = obj({"format": '"cvc.world_spec/1"', "generator": GENERATOR, "inputs": INPUTS,
                "params": obj(params), "seed": str(i)})
    return hashlib.sha256(spec.encode()).hexdigest()


# ── the tests ──

def test_family_and_member_ids_match_the_reference():
    assert pycvc.world_family_canonical(FAMILY) == CANONICAL, pycvc.world_family_canonical(FAMILY)
    assert pycvc.world_family_id(FAMILY) == FAMILY_ID
    assert tuple(pycvc.world_family_seeds(FAMILY)) == (1, 1000)
    ids = pycvc.world_family_member_ids(FAMILY, 1, 60)
    assert ids == [member_id(i) for i in range(1, 61)]
    assert pycvc.world_family_member_ids(FAMILY, 1000, 1000) == [member_id(1000)]
    assert len(set(ids)) == 60, "every member is its own world"


def test_a_member_round_trips_and_keeps_its_ranges():
    for i in (1, 7, 999):
        spec = pycvc.world_family_member(FAMILY, i)
        assert pycvc.world_id(spec) == member_id(i)
        assert pycvc.world_id(pycvc.world_spec_canonical(spec)) == member_id(i)
        s = json.loads(spec)
        assert s["seed"] == i
        assert s["inputs"]["building_library"] == {"sha256": LIB, "uri": "libs/test.glb"}
        p = s["params"]
        assert 10 <= p["amp_m"] <= 60 and round((p["amp_m"] - 10) * 2) == (p["amp_m"] - 10) * 2
        assert 0 <= p["buildings"] <= 48
        assert p["preset"] in ("standard", "urban", "forest")
        assert p["water_level_m"] in (-4, 0, 1.25)
        assert (p["half_m"], p["trees"], p["rocks"]) == (160, 40, 12)
    try:
        pycvc.world_family_member(FAMILY, 1001)
    except Exception:  # noqa: BLE001 - SWIG raises the C++ out_of_range
        pass
    else:
        raise AssertionError("a member past the seeds")


def test_a_split_never_shares_a_world():
    split = json.dumps({"format": "cvc.world_split/1", "family": FAMILY_ID,
                        "roles": {"train": [[1, 40]], "validation": [[41, 50]],
                                  "test": "sealed:" + "2" * 64}})
    train = pycvc.world_split_members(split, "train", FAMILY)
    validation = pycvc.world_split_members(split, "validation", family=FAMILY)
    assert train == [member_id(i) for i in range(1, 41)]
    assert validation == [member_id(i) for i in range(41, 51)]
    assert not set(train) & set(validation)
    pycvc.world_split_check(split, FAMILY)
    assert pycvc.world_split_id(split) == hashlib.sha256(
        pycvc.world_split_canonical(split).encode()).hexdigest()
    for bad, why in (
            ({"train": [[1, 40]], "validation": [[40, 50]]}, "index 40 in two roles"),
            ({"train": [[1, 40], member_id(60)], "validation": [member_id(60)]}, "an id in two"),
    ):
        try:
            pycvc.world_split_id(json.dumps({"format": "cvc.world_split/1", "family": FAMILY_ID,
                                             "roles": bad}))
        except Exception:  # noqa: BLE001
            pass
        else:
            raise AssertionError(why)
    try:
        pycvc.world_split_members(split, "test", FAMILY)
    except Exception as e:  # noqa: BLE001
        assert "sealed" in str(e), e
    else:
        raise AssertionError("a sealed role listed its worlds")


def test_a_sealed_manifest_opens_once_per_campaign():
    manifest = json.dumps({"format": "cvc.world_manifest/1", "worlds": [
        {"id": member_id(3), "spec": json.loads(pycvc.world_family_member(FAMILY, 3)),
         "payload": {"pairs": [[[0, 0], [10.5, -3]]]}},
        {"id": member_id(4), "payload": "anything"}]})
    assert pycvc.world_manifest_ids(manifest) == [member_id(3), member_id(4)]
    with tempfile.TemporaryDirectory() as store:
        digest = pycvc.sealed_store_seal(store, manifest)
        assert digest == hashlib.sha256(manifest.encode()).hexdigest()
        assert pycvc.sealed_store_open(store, digest, "campaign-a") == manifest
        try:
            pycvc.sealed_store_open(store, digest, "campaign-a")
        except Exception as e:  # noqa: BLE001 - SWIG raises the C++ sealed_open_refused
            assert "already" in str(e), e
        else:
            raise AssertionError("a second open for campaign-a")
        log = pycvc.sealed_store_log(store)
        assert [(e["campaign"], e["outcome"]) for e in log] == [
            ("campaign-a", "opened"), ("campaign-a", "refused")], log
        assert all(e["digest"] == digest and e["time"] for e in log)
        assert pycvc.sealed_store_open(store, digest, "campaign-a", again=True) == manifest
        assert pycvc.sealed_store_log(store)[-1]["outcome"] == "again"
        for root, dirs, files in os.walk(store):  # read-only files: let the directory go
            for name in files:
                os.chmod(os.path.join(root, name), 0o644)


if __name__ == "__main__":
    for name, fn in list(globals().items()):
        if name.startswith("test_") and callable(fn):
            print(name)
            fn()
    print("test_pycvc_world_family: OK")
    sys.exit(0)
