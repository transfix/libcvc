#!/usr/bin/env python3
# Copyright 2026 The University of Texas at Austin
#
# This file is part of libcvc.
#
# libcvc is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License version 2.1 as published by the Free Software Foundation.
"""convert_policy.py against torch: numpy alone (no torch needed to run it).

The fixtures (make_fixtures.py) are small rsl_rl-style policies, exported as TorchScript, ONNX and
a training checkpoint, with the actions torch computed over a sequence of observations. Each file
converts, and the converted network computes torch's actions (float32 weights, float64 sums); the
three formats agree; the committed JSONs are what the converter writes now; the presets add up;
and a policy whose spec does not fit its network is refused.

  python tools/legged_policies/test_convert_policy.py
"""

from __future__ import annotations

import json
import sys
import tempfile
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import convert_policy as cp  # noqa: E402

DATA = HERE.parents[1] / "src" / "cvc" / "tests" / "data" / "legged_policies"
FAILED = []


def check(ok, what):
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        FAILED.append(what)


def main() -> int:
    expected = json.loads((DATA / "expected.json").read_text())
    xs = np.array(expected["inputs"])
    for name in ("mlp", "lstm", "gru"):
        want = np.array(expected[name])
        files = [f"{name}.pt", f"{name}.onnx"] + ([f"{name}_ckpt.pt"] if (DATA / f"{name}_ckpt.pt").exists() else [])
        nets = {}
        for f in files:
            act = "leaky_relu" if name == "gru" else "elu"
            net, kind = cp.read_network(DATA / f, activation=act)
            nets[f] = net
            got = cp.forward(net, xs)
            err = float(np.max(np.abs(got - want)))
            check(got.shape == want.shape and err < 2e-5, f"{f} ({kind}): torch's actions, max error {err:.2e}")
        layer_types = {f: [l["type"] for l in n["layers"]] for f, n in nets.items()}
        first = layer_types[files[0]]
        check(all(t == first for t in layer_types.values()), f"{name}: every format has the layers {first}")
        spec = cp.build_spec("go2-legged_gym", overrides={"name": f"fixture {name}"})
        text = cp.to_json(spec, nets[f"{name}.pt"], None, f"{name}.pt")
        check(text == (DATA / f"{name}.json").read_text(), f"{name}.json is what the converter writes")

    # The presets' observations add up to their networks' inputs.
    sizes = {k: sum(cp.term_size(t, len(v[0]["joints"])) for t in v[0]["observation"]["terms"])
             for k, v in cp.PRESETS.items()}
    check(sizes == {"go2-legged_gym": 48, "go2-isaaclab-flat": 48, "go2-isaaclab-rough": 235},
          f"the presets' observation sizes {sizes}")
    check(cp.PRESETS["go2-isaaclab-flat"][0]["joints"][:4] ==
          ["FL_hip_joint", "FR_hip_joint", "RL_hip_joint", "RR_hip_joint"], "IsaacLab's joints, breadth-first")

    # A spec that does not fit is refused.
    net, _ = cp.read_network(DATA / "mlp.pt")
    try:
        cp.check(cp.build_spec("go2-isaaclab-rough"), net)
        check(False, "a 48-input network under the rough preset (235) is refused")
    except ValueError as e:
        check("235" in str(e), f"a 48-input network under the rough preset is refused: {e}")

    # The CLI writes the same file.
    with tempfile.TemporaryDirectory() as d:
        out = Path(d) / "mlp.json"
        rc = cp.main([str(DATA / "mlp.pt"), "--preset", "go2-legged_gym", "--name", "fixture mlp", "-o", str(out)])
        check(rc == 0 and out.read_text() == (DATA / "mlp.json").read_text(), "the CLI writes mlp.json")

    print(f"{len(FAILED)} failed" if FAILED else "all passed")
    return 1 if FAILED else 0


if __name__ == "__main__":
    sys.exit(main())
