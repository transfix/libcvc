#!/usr/bin/env python3
# Copyright 2026 The University of Texas at Austin
#
# This file is part of libcvc.
#
# libcvc is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License version 2.1 as published by the Free Software Foundation.
"""Write the converter's test fixtures: small random policies exported as rsl_rl exports them.

Needs torch (no rsl_rl: its exporter and normalizer are reproduced here, in their shape). For each
of three networks, all taking the Go2 legged_gym preset's 48 inputs to 12 actions:

  mlp   normalizer, 48 -> 32 -> 32 -> 12, ELU
  lstm  normalizer, a 2-layer LSTM of 16, then 16 -> 32 -> 12, ELU
  gru   no normalizer, a GRU of 16, then 16 -> 32 -> 12, LeakyReLU

it writes <name>.pt (TorchScript, rsl_rl's export_policy_as_jit), <name>.onnx (its
export_policy_as_onnx), <name>_ckpt.pt (a training checkpoint, mlp and lstm), and <name>.json
(converted from the TorchScript with convert_policy.py), and expected.json: a sequence of
observations and each network's actions over it as torch computes them, its memory carried.

  <prefix with torch>/python tools/legged_policies/make_fixtures.py [out_dir]

The default out_dir is src/cvc/tests/data/legged_policies.
"""

from __future__ import annotations

import copy
import json
import sys
from pathlib import Path

import torch
from torch import nn

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import convert_policy  # noqa: E402

OBS, ACT = 48, 12


class EmpiricalNormalization(nn.Module):
    """rsl_rl's observation normalizer, as it runs in evaluation."""

    def __init__(self, shape: int, eps: float = 1e-2):
        super().__init__()
        self.eps = eps
        self.register_buffer("_mean", torch.zeros(shape).unsqueeze(0))
        self.register_buffer("_var", torch.ones(shape).unsqueeze(0))
        self.register_buffer("_std", torch.ones(shape).unsqueeze(0))
        self.register_buffer("count", torch.tensor(0, dtype=torch.long))

    def forward(self, x):
        return (x - self._mean) / (self._std + self.eps)


class TorchExporter(nn.Module):
    """rsl_rl's _TorchPolicyExporter for a feed-forward actor."""

    def __init__(self, actor, normalizer=None):
        super().__init__()
        self.actor = copy.deepcopy(actor)
        self.normalizer = copy.deepcopy(normalizer) if normalizer is not None else nn.Identity()

    def forward(self, x):
        return self.actor(self.normalizer(x))


class TorchExporterLSTM(nn.Module):
    def __init__(self, actor, rnn, normalizer=None):
        super().__init__()
        self.actor = copy.deepcopy(actor)
        self.rnn = copy.deepcopy(rnn)
        self.register_buffer("hidden_state", torch.zeros(rnn.num_layers, 1, rnn.hidden_size))
        self.register_buffer("cell_state", torch.zeros(rnn.num_layers, 1, rnn.hidden_size))
        self.normalizer = copy.deepcopy(normalizer) if normalizer is not None else nn.Identity()

    def forward(self, x):
        x = self.normalizer(x)
        x, (h, c) = self.rnn(x.unsqueeze(0), (self.hidden_state, self.cell_state))
        self.hidden_state[:] = h
        self.cell_state[:] = c
        return self.actor(x.squeeze(0))


class TorchExporterGRU(nn.Module):
    def __init__(self, actor, rnn, normalizer=None):
        super().__init__()
        self.actor = copy.deepcopy(actor)
        self.rnn = copy.deepcopy(rnn)
        self.register_buffer("hidden_state", torch.zeros(rnn.num_layers, 1, rnn.hidden_size))
        self.normalizer = copy.deepcopy(normalizer) if normalizer is not None else nn.Identity()

    def forward(self, x):
        x = self.normalizer(x)
        x, h = self.rnn(x.unsqueeze(0), self.hidden_state)
        self.hidden_state[:] = h
        return self.actor(x.squeeze(0))


class OnnxExporter(nn.Module):
    """rsl_rl's _OnnxPolicyExporter: the memory's state in and out."""

    def __init__(self, actor, rnn=None, normalizer=None):
        super().__init__()
        self.actor = copy.deepcopy(actor)
        self.rnn = copy.deepcopy(rnn) if rnn is not None else None
        self.normalizer = copy.deepcopy(normalizer) if normalizer is not None else nn.Identity()

    def forward(self, x, h=None, c=None):
        x = self.normalizer(x)
        if self.rnn is None:
            return self.actor(x)
        if isinstance(self.rnn, nn.LSTM):
            y, (h, c) = self.rnn(x.unsqueeze(0), (h, c))
            return self.actor(y.squeeze(0)), h, c
        y, h = self.rnn(x.unsqueeze(0), h)
        return self.actor(y.squeeze(0)), h


def mlp(sizes, act):
    layers = []
    for i in range(len(sizes) - 1):
        layers.append(nn.Linear(sizes[i], sizes[i + 1]))
        if i + 2 < len(sizes):
            layers.append(act())
    return nn.Sequential(*layers)


def normalizer(gen):
    n = EmpiricalNormalization(OBS)
    n._mean.copy_(torch.randn(1, OBS, generator=gen) * 0.5)
    n._std.copy_(torch.rand(1, OBS, generator=gen) * 1.5 + 0.5)
    n._var.copy_(n._std ** 2)
    n.count.fill_(12345)
    return n


def checkpoint(actor, rnn, norm):
    sd = {}
    for k, v in actor.state_dict().items():
        sd[f"actor.{k}"] = v.clone()
    if rnn is not None:
        for k, v in rnn.state_dict().items():
            sd[f"memory_a.rnn.{k}"] = v.clone()
    sd["std"] = torch.ones(ACT)
    ck = {"model_state_dict": sd, "iter": 100, "infos": None}
    if norm is not None:
        ck["obs_norm_state_dict"] = norm.state_dict()
    return ck


def _without_onnx_package():
    """torch's TorchScript-based ONNX exporter re-reads its bytes with the onnx package only to
    add onnxscript functions, which these graphs have none of: without the package, keep the
    bytes as they are."""
    try:
        import onnx  # noqa: F401
    except ImportError:
        from torch.onnx._internal import onnx_proto_utils

        onnx_proto_utils._add_onnxscript_fn = lambda model_bytes, custom_opsets: model_bytes


def main(argv=None) -> int:
    argv = sys.argv[1:] if argv is None else argv
    _without_onnx_package()
    out = Path(argv[0]) if argv else HERE.parents[1] / "src" / "cvc" / "tests" / "data" / "legged_policies"
    out.mkdir(parents=True, exist_ok=True)
    gen = torch.Generator().manual_seed(20261227)
    torch.manual_seed(20261227)
    xs = torch.randn(6, OBS, generator=gen)
    expected = {"inputs": xs.tolist()}

    nets = {
        "mlp": (mlp([OBS, 32, 32, ACT], nn.ELU), None, normalizer(gen)),
        "lstm": (mlp([16, 32, ACT], nn.ELU), nn.LSTM(OBS, 16, num_layers=2), normalizer(gen)),
        "gru": (mlp([16, 32, ACT], nn.LeakyReLU), nn.GRU(OBS, 16, num_layers=1), None),
    }
    for name, (actor, rnn, norm) in nets.items():
        actor.eval()
        if isinstance(rnn, nn.LSTM):
            jit = TorchExporterLSTM(actor, rnn, norm)
        elif isinstance(rnn, nn.GRU):
            jit = TorchExporterGRU(actor, rnn, norm)
        else:
            jit = TorchExporter(actor, norm)
        jit.eval()
        with torch.no_grad():
            ys = [jit(x.unsqueeze(0)).squeeze(0).tolist() for x in xs]
        expected[name] = ys
        # A fresh copy (its memory at zero) to export.
        if isinstance(rnn, nn.LSTM):
            jit = TorchExporterLSTM(actor, rnn, norm)
        elif isinstance(rnn, nn.GRU):
            jit = TorchExporterGRU(actor, rnn, norm)
        else:
            jit = TorchExporter(actor, norm)
        torch.jit.script(jit.eval()).save(str(out / f"{name}.pt"))

        onnx = OnnxExporter(actor, rnn, norm).eval()
        args = (torch.zeros(1, OBS),)
        ins, outs = ["obs"], ["actions"]
        if rnn is not None:
            args += (torch.zeros(rnn.num_layers, 1, rnn.hidden_size),)
            ins.append("h_in")
            outs.append("h_out")
            if isinstance(rnn, nn.LSTM):
                args += (torch.zeros(rnn.num_layers, 1, rnn.hidden_size),)
                ins.append("c_in")
                outs.append("c_out")
        torch.onnx.export(onnx, args, str(out / f"{name}.onnx"), input_names=ins, output_names=outs,
                          opset_version=11, dynamo=False)
        if name != "gru":
            torch.save(checkpoint(actor, rnn, norm), str(out / f"{name}_ckpt.pt"))

        net, _ = convert_policy.read_network(out / f"{name}.pt")
        spec = convert_policy.build_spec("go2-legged_gym", overrides={"name": f"fixture {name}"})
        convert_policy.check(spec, net)
        (out / f"{name}.json").write_text(convert_policy.to_json(spec, net, None, f"{name}.pt"), newline="\n")

    (out / "expected.json").write_text(json.dumps(expected, indent=1) + "\n", newline="\n")
    print(f"wrote {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
