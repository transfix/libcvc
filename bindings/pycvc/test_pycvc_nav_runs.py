"""pycvc: run collections (docs/roadmap/NAV_RUN_COLLECTIONS.md, RC1).

  1. an index's episodes come back as dicts with their world's parameters, from a family's members;
  2. where() filters;
  3. aggregate and contrast return their JSON as dicts, the contrast pairing on the index's keys.
"""

from __future__ import annotations

import json
import math
import os
import sys
import tempfile

import pycvc

if not hasattr(pycvc, "nav_runs_episodes"):
    print("pycvc lacks nav_runs_episodes - skipping")
    sys.exit(0)

FAMILY = json.dumps({
    "format": "cvc.world_family/1",
    "generator": {"name": "generated_world", "version": 2},
    "base": {"half_m": 300, "city": "districts", "trees": 300, "rocks": 60},
    "ranges": {"amp_m": {"step": [15, 25, 5]}, "buildings": {"int": [80, 160]}},
    "seeds": [1, 99999],
})

with tempfile.TemporaryDirectory() as d:
    with open(os.path.join(d, "town.family.json"), "w") as f:
        f.write(FAMILY)
    fam = pycvc.world_family_id(FAMILY)
    lines = [json.dumps({"schema": "cvc.nav.runs/1", "metrics": {"reach": {"better": "higher"}},
                         "keys": ["world", "seed", "pair"],
                         "worlds": {"families": ["town.family.json"]}})]
    for m in range(1, 21):
        for policy, reach in (("const", 0.5), ("state", 0.75)):
            lines.append(json.dumps({"episode": {"family": fam, "member": m, "policy": policy, "seed": 0,
                                                 "pair": 0, "role": "test", "metrics": {"reach": reach}}}))
    with open(os.path.join(d, "index.jsonl"), "w") as f:
        f.write("\n".join(lines) + "\n")

    rows = pycvc.nav_runs_episodes([d])
    assert len(rows) == 40, len(rows)
    assert rows[0]["world"] == list(pycvc.world_family_member_ids(FAMILY, 1, 1))[0]
    assert rows[0]["world.half_m"] == 300.0
    assert rows[0]["world.amp_m"] in (15.0, 20.0, 25.0)
    assert rows[0]["world.resolved"] == 1.0
    assert rows[0]["metrics.reach"] == 0.5

    assert len(pycvc.nav_runs_episodes([d], "policy == 'state'")) == 20
    assert len(pycvc.nav_runs_notes([d])) == 0

    agg = pycvc.nav_runs_aggregate([d], "metrics.reach", group=["policy"], resamples=200)
    assert agg["schema"] == "cvc.nav.runs.aggregate/1"
    means = {c["group"][0]: c["mean"] for c in agg["cells"]}
    assert means == {"const": 0.5, "state": 0.75}, means

    k = pycvc.nav_runs_contrast([d], "metrics.reach", "const", "state", bin="world.amp_m", each=True,
                                trend="world.amp_m", resamples=200)
    assert k["schema"] == "cvc.nav.runs.contrast/1"
    assert sum(c["n"] for c in k["cells"]) == 20
    for c in k["cells"]:
        assert math.isclose(c["mean"], 0.25), c
    assert k["unpaired_a"] == 0 and k["unpaired_b"] == 0

    text = pycvc.nav_runs_index(d)
    assert text.splitlines()[0].startswith('{"schema":"cvc.nav.runs/1"')

print("test_pycvc_nav_runs: ok")
