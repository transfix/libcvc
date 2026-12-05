"""pycvc: a generated world's identity (docs/roadmap/WORLD_IDENTITY.md, WI1).

  1. world_spec turns generate_world's params dict into a spec; world_id is its SHA-256, the same
     text C++ gives (world_spec_test's golden);
  2. a world made from a spec carries the spec's id and a digest of eight layers, the same for the
     same spec;
  3. a building library is an input by content: a file whose bytes are not the spec's is refused.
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
SMALL_ID = "ad2ab8577294d7ffb4bf31ea1db66e53f724e2965f91dfd9ecc44f5d64e2e0fa"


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
    assert pycvc.generate_world(p).world_id() == "", "made from params, not a spec"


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


if __name__ == "__main__":
    for name, fn in list(globals().items()):
        if name.startswith("test_") and callable(fn):
            print(name)
            fn()
    print("test_pycvc_world_spec: OK")
    sys.exit(0)
