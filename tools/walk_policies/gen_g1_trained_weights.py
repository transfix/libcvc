#!/usr/bin/env python3
"""Write src/cvc/physics/g1_<name>_weights.{h,cpp} from a G1 network trained in mujoco-characters.

cy-pca/mujoco-characters' training/g1train trains G1 networks of unitree_rl_gym's kind (an LSTM,
then Linear, ELU, Linear) in MuJoCo: walking ones of unitree_rl_gym's shape (47 inputs, 64 units,
32 hidden, 12 outputs) on from unitree_rl_gym's weights, and others (getting up: 75 inputs, 23
outputs) from scratch. Its g1train.export ships a chosen one as src/mjchar/policies/g1_<name>.npz,
in g1_rlgym.npz's layout (float32, matrices (in, out), the LSTM's two biases summed), and
src/mjchar/policies/README.md says which run and iteration it is. This writes one as C++ arrays for
cvc::physics::g1_network_<name>() (inc/cvc/physics/walk_policy.h, getup_policy.h), each float as the
shortest decimal that reads back to it, and a private header with its sizes. Networks trained on
from unitree_rl_gym's weights carry its licence notice.

  python gen_g1_trained_weights.py <mujoco-characters>/src/mjchar/policies/g1_rough.npz --name rough

numpy is the only dependency. The .npz is checked against the sha256 in NETWORKS below, so a
different file is refused rather than vendored by accident: a new network adds its line there.
"""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path

import numpy as np

from gen_g1_rlgym_weights import LICENSE, literal

# name -> (sha256 of its .npz, what it is, where it came from, (inputs, units, hidden, outputs),
# whether it was trained on from unitree_rl_gym's weights)
NETWORKS = {
    "rough": (
        "8ad0431e63c52b9bf94ba7cd2f5fd5b078e52069dd5b67075f0ed4ae26027491",
        "a G1 walking network trained over rough and sloped ground",
        "run rough-v1, iteration 1200",
        (47, 64, 32, 12),
        True,
    ),
    "arms": (
        "a0e98b327425c0f934100b418ac087654f4c2f803bdef43da1a5f12e4ecde662",
        "a G1 walking network that swings its arms, trained over rough and sloped ground",
        "run arms-v1, iteration 350, from rough-v1's iteration 1200",
        (65, 64, 32, 18),
        True,
    ),
    "getup": (
        "3f7b2e9b372c083671021141a4cda094b5eff87e7f801e8c23feb788ab80a0a7",
        "a G1 get-up network (from a fall to standing)",
        "run getup-v1, iteration 1700",
        (75, 128, 64, 23),
        False,
    ),
}

HEADER = """\
/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/
"""


def wrap_comment(text: str, width: int = 100) -> str:
    lines, cur = [], "//"
    for w in text.split():
        if len(cur) + 1 + len(w) > width:
            lines.append(cur)
            cur = "//"
        cur += " " + w
    lines.append(cur)
    return "\n".join(lines)


def string_literal(text: str, indent: str = "    ", width: int = 88) -> str:
    pieces, cur = [], ""
    for w in text.split(" "):
        if cur and len(cur) + 1 + len(w) > width:
            pieces.append(cur + " ")
            cur = w
        else:
            cur = f"{cur} {w}" if cur else w
    pieces.append(cur)
    return "\n".join(f'{indent}"{p}"' for p in pieces)





def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("npz", type=Path, help="mujoco-characters' src/mjchar/policies/g1_<name>.npz")
    ap.add_argument("--name", required=True, choices=sorted(NETWORKS))
    ap.add_argument("--out", type=Path, default=Path(__file__).resolve().parents[2] / "src" / "cvc" / "physics",
                    help="the directory for g1_<name>_weights.h and .cpp")
    a = ap.parse_args()
    name = a.name
    raw = a.npz.read_bytes()
    sha = hashlib.sha256(raw).hexdigest()
    want, what, made, (n_in, n_units, n_hidden, n_out), from_rlgym = NETWORKS[name]
    if sha != want:
        raise SystemExit(f"{a.npz}: sha256 {sha}, expected {want} (g1_{name}.npz)")
    with np.load(a.npz, allow_pickle=False) as z:
        arrays = {k: z[k] for k in z.files}
    shapes = [("lstm.wi", "lstm_wi", (n_in, 4 * n_units)), ("lstm.wh", "lstm_wh", (n_units, 4 * n_units)),
              ("lstm.b", "lstm_b", (4 * n_units,)), ("layer0.w", "mlp0_w", (n_units, n_hidden)),
              ("layer0.b", "mlp0_b", (n_hidden,)), ("layer1.w", "mlp1_w", (n_hidden, n_out)),
              ("layer1.b", "mlp1_b", (n_out,))]
    origin = ("trained on from unitree_rl_gym's G1 weights" if from_rlgym else "trained from scratch")
    source = f"cy-pca/mujoco-characters training/g1train, {made}, {origin}; g1_{name}.npz sha256 {sha}"
    G = f"g1_{name}"
    guard = f"__CVC_PHYSICS_G1_{name.upper()}_WEIGHTS_H__"
    about = wrap_comment(
        f"The weights of {what}, for cvc::physics::g1_network_{name}(): an LSTM ({n_in} inputs, "
        f"{n_units} units, gates i, f, g, o, its bias the sum of PyTorch's two), then "
        f"Linear({n_units}, {n_hidden}), ELU, Linear({n_hidden}, {n_out}). cy-pca/mujoco-characters' "
        f"training/g1train trained it in MuJoCo ({made}"
        + (", on from unitreerobotics/unitree_rl_gym's pretrained G1 policy, "
           "deploy/pre_train/g1/motion.pt at commit 276801e4" if from_rlgym else "")
        + f"), and it is taken from that repository's src/mjchar/policies/g1_{name}.npz (sha256 "
        f"{sha[:8]}...{sha[-5:]}). Each matrix is flat, row-major, (in, out).")

    h = [HEADER, f"""
// Generated by tools/walk_policies/gen_g1_trained_weights.py; do not edit.
//
{about}
// Private: not installed. The arrays are defined only with CVC_WITH_MUJOCO.

#ifndef {guard}
#define {guard}

namespace cvc {{
namespace physics {{
namespace detail {{

constexpr int {G}_inputs = {n_in};
constexpr int {G}_units = {n_units};
constexpr int {G}_hidden = {n_hidden};
constexpr int {G}_outputs = {n_out};
// Where the weights came from: the training run, its iteration and the .npz's sha256.
extern const char {G}_source[];

"""]
    for _, cname, shape in shapes:
        h.append(f"extern const float {G}_{cname}[{' * '.join(str(d) for d in shape)}];\n")
    h.append(f"""
}} // namespace detail
}} // namespace physics
}} // namespace cvc

#endif // {guard}
""")
    (a.out / f"{G}_weights.h").write_text("".join(h), encoding="utf-8", newline="\n")

    notice = ""
    if from_rlgym:
        notice = ("//\n// unitree_rl_gym, from whose weights these were trained, carries this notice:\n//\n"
                  + "\n".join(("// " + line).rstrip() for line in LICENSE.splitlines()) + "\n")
    out = [HEADER, f"""
// Generated by tools/walk_policies/gen_g1_trained_weights.py; do not edit.
//
{about}
{notice}
#include "{G}_weights.h"

namespace cvc {{
namespace physics {{
namespace detail {{

// clang-format off
const char {G}_source[] =
{string_literal(source)};
// clang-format on

}} // namespace detail
}} // namespace physics
}} // namespace cvc

#ifdef CVC_WITH_MUJOCO

namespace cvc {{
namespace physics {{
namespace detail {{

// clang-format off
"""]
    for key, cname, shape in shapes:
        x = arrays[key]
        if x.shape != shape or x.dtype != np.float32:
            raise SystemExit(f"{key}: {x.shape} {x.dtype}, expected {shape} float32")
        if not np.all(np.isfinite(x)):
            raise SystemExit(f"{key}: not all finite")
        flat = [literal(v) for v in x.reshape(-1)]
        out.append(f"const float {G}_{cname}[{' * '.join(str(d) for d in shape)}] = {{\n")
        line = "    "
        for v in flat:
            piece = v + ","
            if len(line) + len(piece) + 1 > 100:
                out.append(line.rstrip() + "\n")
                line = "    "
            line += piece + " "
        out.append(line.rstrip() + "\n};\n\n")
    out.append("""\
// clang-format on

} // namespace detail
} // namespace physics
} // namespace cvc

#endif // CVC_WITH_MUJOCO
""")
    cpp = a.out / f"{G}_weights.cpp"
    cpp.write_text("".join(out), encoding="utf-8", newline="\n")
    print(f"wrote {cpp} and its header ({sum(arrays[k].size for k, _, _ in shapes)} floats)")


if __name__ == "__main__":
    main()
