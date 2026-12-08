"""pycvc: a generated world's identity (docs/roadmap/WORLD_IDENTITY.md, WI1 and WI3).

  1. world_spec turns generate_world's params dict into a spec; world_id is its SHA-256, the same
     text C++ gives (world_spec_test's golden);
  2. a world made from a spec carries the spec's id and a digest of eight layers, the same for the
     same spec; one made from the dict is that spec's world, with its id;
  3. a building library is an input by content: a file whose bytes are not the spec's is refused;
  4. the dict takes its preset first, as the generated_world node does (F5), and its seed exactly
     (F2); find_building_library looks where every host looks (F4).
"""

from __future__ import annotations

import json
import os
import sys
import tempfile

import pycvc

if not hasattr(pycvc, "world_spec"):
    print("pycvc lacks world_spec - skipping")
    sys.exit(0)

SMALL = {"seed": 7, "half_m": 160, "trees": 40, "rocks": 12, "buildings": 24, "amp_m": 25,
         "water_level_m": -4}
SMALL_ID = "5af27285e3dce1c251a367e059e5633914edfbcc42e6e82d22c462299400f175"


def test_spec_and_id():
    spec = pycvc.world_spec(SMALL)
    assert json.loads(spec)["format"] == "cvc.world_spec/1"
    assert pycvc.world_id(spec) == SMALL_ID, pycvc.world_id(spec)
    canon = pycvc.world_spec_canonical(spec)
    assert '"seed":7}' in canon and '"amp_m":25,' in canon, canon


def test_world_from_spec_has_id_and_digest():
    p = dict(SMALL, half_m=100, trees=8, rocks=2, buildings=6)
    spec = pycvc.world_spec(p)
    a = pycvc.generate_world_from_spec(spec)
    b = pycvc.generate_world_from_spec(spec)
    assert a.world_id() == pycvc.world_id(spec)
    da, db = a.digest(), b.digest()
    assert da["digest"] == db["digest"]
    assert [n for n, _ in da["layers"]] == ["terrain", "raster", "streets", "buildings", "roads",
                                            "props", "models", "water"]
    c = pycvc.generate_world(p)
    assert c.world_id() == pycvc.world_id(spec), "the dict's world is its spec's"
    assert c.digest()["digest"] == da["digest"]


def test_an_input_is_checked_by_content():
    with tempfile.TemporaryDirectory() as d:
        lib, other = os.path.join(d, "lib.glb"), os.path.join(d, "other.glb")
        open(lib, "wb").write(b"the spec's library")
        open(other, "wb").write(b"another library")
        spec = pycvc.world_spec(dict(SMALL, half_m=80), {"building_library": lib})
        try:
            pycvc.generate_world_from_spec(spec, {"building_library": other})
        except Exception as e:  # noqa: BLE001 - SWIG raises the C++ invalid_argument
            assert "not the spec's" in str(e), e
        else:
            raise AssertionError("another library made a world")


def test_the_dict_takes_its_preset_first_and_its_seed_exactly():
    p = {"preset": "urban", "trees": 7, "half": 100, "rocks": 2, "seed": 2**63 + 5}
    w = pycvc.generate_world(p)
    info = w.info()
    assert info["trees"] == 7, info
    assert info["buildings"] == 340, "the urban preset's, as the node takes it"
    assert info["preset"] == 2
    assert info["seed"] == 2**63 + 5, info["seed"]
    assert w.world_id() == pycvc.world_id(pycvc.world_spec(p))
    assert pycvc.world_id(pycvc.world_spec(dict(p, preset=2))) == w.world_id(), "index or name"
    top = json.loads(pycvc.world_spec({"seed": 2**64 - 1}))
    assert top["seed"] == 2**64 - 1
    assert pycvc.world_spec({"seed": "18446744073709551615"}) == pycvc.world_spec({"seed": 2**64 - 1})
    try:
        pycvc.world_spec({"seed": 2**64})
    except Exception:  # noqa: BLE001 - SWIG raises the C++ invalid_argument
        pass
    else:
        raise AssertionError("a seed past 2^64 made a spec")


def test_find_building_library_looks_where_every_host_looks():
    app = pycvc.make_app()
    had = os.environ.pop("CVC_NAV_BUNDLE", None)
    try:
        with tempfile.TemporaryDirectory() as d:
            nolib = os.path.join(d, "buildings.glb")
            open(nolib, "wb").write(b"not a glb")
            assert pycvc.find_building_library(app, nolib) == "", "none holds buildings"
    finally:
        if had is not None:
            os.environ["CVC_NAV_BUNDLE"] = had


if __name__ == "__main__":
    for name, fn in list(globals().items()):
        if name.startswith("test_") and callable(fn):
            print(name)
            fn()
    print("test_pycvc_world_spec: OK")
    sys.exit(0)
