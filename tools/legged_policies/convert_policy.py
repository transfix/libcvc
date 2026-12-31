#!/usr/bin/env python3
# Copyright 2026 The University of Texas at Austin
#
# This file is part of libcvc.
#
# libcvc is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License version 2.1 as published by the Free Software Foundation.
"""Convert a trained legged-robot policy to libcvc's checkpoint format (cvc-legged-policy/1).

libcvc runs policies with its own small evaluator (cvc::physics::legged_policy_controller), so a
checkpoint becomes one JSON file: the network's weights, and the conventions the policy was
trained with (the observation's terms and scales, the joint order, the default pose, the PD
gains, the action scale, the control period). docs/LEGGED_POLICY.md describes the format.

The network is read with numpy alone (no torch, no onnxruntime):

  - TorchScript, as rsl_rl's export_policy_as_jit writes it (exported/policy.pt): the actor, its
    observation normalizer, and its recurrent memory (LSTM or GRU) when it has one. A scripted
    bare nn.Sequential works too.
  - ONNX, as export_policy_as_onnx writes it (exported/policy.onnx): Gemm or MatMul + Add layers,
    the activations, Sub / Div normalization, LSTM and GRU nodes.
  - An rsl_rl training checkpoint (model_<iteration>.pt, torch.save of a dict holding
    model_state_dict): the actor's Linear layers, its normalizer (obs_norm_state_dict, or
    actor_obs_normalizer in the state dict), its memory (memory_a.rnn). A checkpoint does not
    record its activation: --activation (rsl_rl's default, elu).

Pickled files are read with a restricted unpickler: tensors and plain containers only, every
other class is refused (a TorchScript module's classes become empty stand-ins named as theirs).

The conventions come from a preset (--preset; --list-presets), a spec file (--spec, the output's
keys without "network", merged over the preset), or both. The presets are what the public
training setups use; a policy trained otherwise needs its own spec.

  python tools/legged_policies/convert_policy.py exported/policy.pt --preset go2-isaaclab-flat \\
      --name "go2 flat v1" -o go2_flat.json
"""

from __future__ import annotations

import argparse
import base64
import collections
import copy
import io
import json
import math
import pickle
import re
import sys
import zipfile
from pathlib import Path

import numpy as np

FORMAT = "cvc-legged-policy/1"

# --------------------------------------------------------------------------- presets

_GO2_DFS = [f"{leg}_{part}_joint" for leg in ("FL", "FR", "RL", "RR") for part in ("hip", "thigh", "calf")]
_GO2_BFS = [f"{leg}_{part}_joint" for part in ("hip", "thigh", "calf") for leg in ("FL", "FR", "RL", "RR")]

# Both trainers' Go2s, like Unitree's URDF, give the joints no viscous damping, so the presets set
# none (the Menagerie's MJCF has 2 N m s/rad); its armature and dry friction stay.


def _go2_pose(joints):
    pose = []
    for j in joints:
        leg, part = j.split("_")[0], j.split("_")[1]
        if part == "hip":
            pose.append(0.1 if leg[1] == "L" else -0.1)
        elif part == "thigh":
            pose.append(0.8 if leg[0] == "F" else 1.0)
        else:
            pose.append(-1.5)
    return pose


# unitree_rl_gym's Go2 (legged_gym): obs 48, scaled; DOFs depth-first from the URDF; kp 20,
# kd 0.5; action scale 0.25; dt 0.005 x decimation 4; obs and actions clipped to 100.
_LEGGED_GYM = {
    "robot": "go2",
    "joints": _GO2_DFS,
    "default_pose": _go2_pose(_GO2_DFS),
    "action": {"type": "position", "scale": [0.25], "clip": 100.0},
    "servo": {"kp": [20.0], "kd": [0.5], "damping": [0.0], "clamp_targets": False},
    "control_period": 0.02,
    "physics_step": 0.005,
    "commands": {"min": [-1.0, -1.0, -1.0], "max": [1.0, 1.0, 1.0]},
    "observation": {
        "clip": 100.0,
        "terms": [
            {"name": "base_lin_vel", "scale": [2.0]},
            {"name": "base_ang_vel", "scale": [0.25]},
            {"name": "projected_gravity"},
            {"name": "command", "scale": [2.0, 2.0, 0.25]},
            {"name": "joint_pos_rel", "scale": [1.0]},
            {"name": "joint_vel", "scale": [0.05]},
            {"name": "last_action"},
        ],
    },
}

# IsaacLab's Isaac-Velocity-{Flat,Rough}-Unitree-Go2-v0 (rsl_rl): unscaled terms; joints
# breadth-first (all hips, all thighs, all calves); kp 25, kd 0.5; action scale 0.25; dt 0.005 x
# decimation 4. Rough adds the height scan: 1.6 x 1.0 m at 0.1 m (17 x 11 = 187 rays, x
# fastest), base height - ground - 0.5, clipped to +-1.
_ISAACLAB_FLAT = {
    "robot": "go2",
    "joints": _GO2_BFS,
    "default_pose": _go2_pose(_GO2_BFS),
    "action": {"type": "position", "scale": [0.25]},
    "servo": {"kp": [25.0], "kd": [0.5], "damping": [0.0], "clamp_targets": False},
    "control_period": 0.02,
    "physics_step": 0.005,
    "commands": {"min": [-1.0, -1.0, -1.0], "max": [1.0, 1.0, 1.0]},
    "observation": {
        "terms": [
            {"name": "base_lin_vel"},
            {"name": "base_ang_vel"},
            {"name": "projected_gravity"},
            {"name": "command"},
            {"name": "joint_pos_rel"},
            {"name": "joint_vel"},
            {"name": "last_action"},
        ],
    },
}
_ISAACLAB_ROUGH = copy.deepcopy(_ISAACLAB_FLAT)
_ISAACLAB_ROUGH["observation"]["terms"].append(
    {"name": "height_scan", "clip": 1.0, "size_x": 1.6, "size_y": 1.0, "resolution": 0.1, "offset": 0.5})

PRESETS = {
    "go2-legged_gym": (_LEGGED_GYM, "unitree_rl_gym's Go2 (legged_gym): 48 scaled terms, DFS joints, kp 20"),
    "go2-isaaclab-flat": (_ISAACLAB_FLAT, "IsaacLab Isaac-Velocity-Flat-Unitree-Go2-v0: 48 terms, BFS joints, kp 25"),
    "go2-isaaclab-rough": (_ISAACLAB_ROUGH, "IsaacLab Isaac-Velocity-Rough-Unitree-Go2-v0: flat + 187-ray height scan"),
}

# --------------------------------------------------------------------------- pickles (TorchScript, torch.save)


class _Stub:
    """A pickled class this reader does not run: its attributes, and its class's name."""

    def __init__(self, *a, **k):
        pass

    def __setstate__(self, st):
        if isinstance(st, tuple) and len(st) == 2 and isinstance(st[1], dict):
            st = {**(st[0] or {}), **st[1]}
        self.__dict__.update(st if isinstance(st, dict) else {"state": st})

    @property
    def cls(self):
        return type(self).__name__


_STORAGE = {
    "FloatStorage": np.float32,
    "DoubleStorage": np.float64,
    "HalfStorage": np.float16,
    "LongStorage": np.int64,
    "IntStorage": np.int32,
    "BoolStorage": np.bool_,
    "ByteStorage": np.uint8,
}


def _rebuild_tensor(storage, offset, size, stride, *rest):
    if not size:
        return storage[offset:offset + 1].reshape(()).copy()
    it = storage.itemsize
    return np.lib.stride_tricks.as_strided(storage[offset:], shape=size,
                                           strides=[s * it for s in stride]).copy()


def _load_pickle_zip(path):
    """The object a torch zip archive (TorchScript or torch.save) pickled, tensors as ndarrays."""
    z = zipfile.ZipFile(path)
    names = z.namelist()
    pkl = next((n for n in names if n.endswith("/data.pkl") or n == "data.pkl"), None)
    if pkl is None:
        raise ValueError(f"{path}: not a torch zip archive (no data.pkl)")
    root = pkl[: -len("data.pkl")]

    class Unpickler(pickle.Unpickler):
        def find_class(self, mod, name):
            if mod == "torch._utils" and name in ("_rebuild_tensor_v2", "_rebuild_tensor"):
                return _rebuild_tensor
            if (mod, name) == ("torch._utils", "_rebuild_parameter"):
                return lambda data, requires_grad, hooks: data
            if mod == "torch" and name in _STORAGE:
                return name
            if (mod, name) == ("collections", "OrderedDict"):
                return collections.OrderedDict
            if mod == "torch.jit._pickle":
                return (lambda v, tag=None: v) if name == "restore_type_tag" else (lambda v: v)
            if mod.startswith("__torch__"):
                return type(name, (_Stub,), {})
            if (mod, name) == ("builtins", "set"):
                return set
            raise pickle.UnpicklingError(f"refusing to load {mod}.{name}")

        def persistent_load(self, pid):
            kind, key = pid[1], pid[2]
            if not isinstance(kind, str):
                kind = getattr(kind, "__name__", str(kind))
            return np.frombuffer(z.read(f"{root}data/{key}"), _STORAGE[kind]).copy()

    return Unpickler(io.BytesIO(z.read(pkl))).load()


# --------------------------------------------------------------------------- ONNX


def _varint(b, i):
    r = s = 0
    while True:
        c = b[i]
        i += 1
        r |= (c & 0x7F) << s
        s += 7
        if c < 0x80:
            return r, i


def _fields(b):
    i, n = 0, len(b)
    while i < n:
        key, i = _varint(b, i)
        f, w = key >> 3, key & 7
        if w == 0:
            v, i = _varint(b, i)
        elif w == 1:
            v, i = b[i:i + 8], i + 8
        elif w == 2:
            ln, i = _varint(b, i)
            v, i = b[i:i + ln], i + ln
        elif w == 5:
            v, i = b[i:i + 4], i + 4
        else:
            raise ValueError(f"protobuf wire type {w}")
        yield f, w, v


def _packed(v, w, signed=True):
    if w != 2:
        vals = [v]
    else:
        vals, j = [], 0
        while j < len(v):
            d, j = _varint(v, j)
            vals.append(d)
    return [x - (1 << 64) if signed and x >= 1 << 63 else x for x in vals]


_ONNX_DTYPES = {1: np.float32, 6: np.int32, 7: np.int64, 10: np.float16, 11: np.float64}


def _tensor(b):
    dims, dt, name, raw, fdata, idata, ddata = [], 1, "", None, [], [], []
    for f, w, v in _fields(b):
        if f == 1:
            dims += _packed(v, w)
        elif f == 2:
            dt = v
        elif f == 8:
            name = bytes(v).decode()
        elif f == 9:
            raw = bytes(v)
        elif f == 4:
            fdata.append(np.frombuffer(bytes(v), np.float32))
        elif f == 7:
            idata += _packed(v, w)
        elif f == 10:
            ddata.append(np.frombuffer(bytes(v), np.float64))
    if dt not in _ONNX_DTYPES:
        raise ValueError(f"ONNX tensor {name}: data type {dt} is not supported")
    if raw is not None:
        a = np.frombuffer(raw, _ONNX_DTYPES[dt]).copy()
    elif fdata:
        a = np.concatenate(fdata)
    elif ddata:
        a = np.concatenate(ddata)
    else:
        a = np.array(idata, _ONNX_DTYPES[dt])
    return name, a.reshape(dims)


def _attribute(b):
    name, val, floats, ints, strings = None, None, [], [], []
    for f, w, v in _fields(b):
        if f == 1:
            name = bytes(v).decode()
        elif f == 2:
            val = float(np.frombuffer(bytes(v), np.float32)[0])
        elif f == 3:
            val = v - (1 << 64) if v >= 1 << 63 else v
        elif f == 4:
            val = bytes(v).decode()
        elif f == 5:
            val = _tensor(v)[1]
        elif f == 7:
            floats += list(np.frombuffer(bytes(v), np.float32)) if w == 2 else [float(np.frombuffer(bytes(v), np.float32)[0])]
        elif f == 8:
            ints += _packed(v, w)
        elif f == 9:
            strings.append(bytes(v).decode())
    if val is None:
        val = floats or ints or strings or None
    return name, val


def _node(b):
    ins, outs, op, attrs = [], [], "", {}
    for f, w, v in _fields(b):
        if f == 1:
            ins.append(bytes(v).decode())
        elif f == 2:
            outs.append(bytes(v).decode())
        elif f == 4:
            op = bytes(v).decode()
        elif f == 5:
            k, val = _attribute(v)
            attrs[k] = val
    return {"op": op, "inputs": ins, "outputs": outs, "attrs": attrs}


def _value_name(b):
    for f, _, v in _fields(b):
        if f == 1:
            return bytes(v).decode()
    return ""


def load_onnx(path):
    """(nodes, initializers, graph input names, graph output names) of an ONNX model's graph."""
    data = Path(path).read_bytes()
    graph = next((v for f, _, v in _fields(data) if f == 7), None)
    if graph is None:
        raise ValueError(f"{path}: not an ONNX model (no graph)")
    nodes, inits, ins, outs = [], {}, [], []
    for f, _, v in _fields(graph):
        if f == 1:
            nodes.append(_node(v))
        elif f == 5:
            k, a = _tensor(v)
            inits[k] = a
        elif f == 11:
            ins.append(_value_name(v))
        elif f == 12:
            outs.append(_value_name(v))
    for n in nodes:  # Constant nodes are initializers too
        if n["op"] == "Constant" and "value" in n["attrs"]:
            inits[n["outputs"][0]] = np.asarray(n["attrs"]["value"])
    # Fold arithmetic on constants (a normalizer's std + eps that the export left unfolded).
    fold = {"Add": np.add, "Sub": np.subtract, "Mul": np.multiply, "Div": np.divide}
    for n in nodes:
        if all(i in inits for i in n["inputs"] if i):
            if n["op"] in fold and len(n["inputs"]) == 2:
                inits[n["outputs"][0]] = fold[n["op"]](inits[n["inputs"][0]], inits[n["inputs"][1]])
            elif n["op"] in ("Identity", "Cast") and n["inputs"]:
                inits[n["outputs"][0]] = inits[n["inputs"][0]]
            elif n["op"] == "Sqrt":
                inits[n["outputs"][0]] = np.sqrt(inits[n["inputs"][0]])
            elif n["op"] == "Reciprocal":
                inits[n["outputs"][0]] = 1.0 / inits[n["inputs"][0]]
    return nodes, inits, [i for i in ins if i not in inits], outs


# --------------------------------------------------------------------------- the network

_ACTIVATIONS = {
    "ELU": ("elu", 1.0), "ReLU": ("relu", None), "LeakyReLU": ("leaky_relu", 0.01),
    "SELU": ("selu", None), "Tanh": ("tanh", None), "Sigmoid": ("sigmoid", None),
    "Softplus": ("softplus", 1.0), "Identity": ("identity", None),
}


def _f32(a):
    return np.ascontiguousarray(np.asarray(a, np.float32))


def _linear(w, b):
    w = _f32(w)
    return {"type": "linear", "in": int(w.shape[1]), "out": int(w.shape[0]), "weight": w,
            "bias": _f32(b) if b is not None else None}


def _activation(kind, alpha=None):
    layer = {"type": kind}
    if alpha is not None:
        layer["alpha"] = float(alpha)
    return layer


def _recurrent(kind, w_ih, w_hh, b_ih, b_hh):
    """A torch-layout LSTM / GRU from per-layer lists (torch gate order: ifgo, rzn)."""
    hidden = int(w_hh[0].shape[1])
    gates = 4 if kind == "lstm" else 3
    for k, (a, b) in enumerate(zip(w_ih, w_hh)):
        if a.shape[0] != gates * hidden or b.shape != (gates * hidden, hidden):
            raise ValueError(f"{kind} layer {k}: weights of shapes {a.shape}, {b.shape} for hidden {hidden}")
    return {"type": kind, "in": int(w_ih[0].shape[1]), "hidden": hidden, "layers": len(w_ih),
            "weight_ih": [_f32(a) for a in w_ih], "weight_hh": [_f32(a) for a in w_hh],
            "bias_ih": [_f32(a) for a in b_ih], "bias_hh": [_f32(a) for a in b_hh]}


def _network(layers, mean=None, denominator=None):
    first = layers[0]
    inputs = first["in"]
    outs = [l["out"] if l["type"] == "linear" else l["hidden"] for l in layers if l["type"] in ("linear", "lstm", "gru")]
    net = {"inputs": int(inputs), "outputs": int(outs[-1]), "layers": layers}
    if mean is not None:
        net["mean"] = _f32(np.reshape(mean, -1))
        net["denominator"] = _f32(np.reshape(denominator, -1))
        if net["mean"].size != inputs or net["denominator"].size != inputs:
            raise ValueError(f"the normalizer has {net['mean'].size} entries for {inputs} inputs")
    return net


def _sequential(stub, activation_alpha=None):
    """The layers of a pickled nn.Sequential (or rsl_rl's MLP), in order, flattening nesting."""
    layers = []
    kids = sorted(((k, v) for k, v in vars(stub).items() if isinstance(v, _Stub) and k.isdigit()),
                  key=lambda kv: int(kv[0]))
    for _, m in kids:
        c = m.cls
        if c == "Linear":
            layers.append(_linear(m.weight, getattr(m, "bias", None)))
        elif c in _ACTIVATIONS:
            kind, alpha = _ACTIVATIONS[c]
            if activation_alpha is not None and alpha is not None:
                alpha = activation_alpha
            if kind != "identity":
                layers.append(_activation(kind, alpha))
        elif any(k.isdigit() for k in vars(m)):
            layers += _sequential(m, activation_alpha)
        else:
            raise ValueError(f"the actor holds a {c}, which libcvc's evaluator does not run")
    return layers


def _rnn_tensors(get, prefix, kind=None):
    """(kind, weight_ih, weight_hh, bias_ih, bias_hh) of a torch LSTM / GRU's tensors."""
    w_ih, w_hh, b_ih, b_hh = [], [], [], []
    k = 0
    while get(f"{prefix}weight_ih_l{k}") is not None:
        w_ih.append(get(f"{prefix}weight_ih_l{k}"))
        w_hh.append(get(f"{prefix}weight_hh_l{k}"))
        for out, name in ((b_ih, "bias_ih"), (b_hh, "bias_hh")):
            b = get(f"{prefix}{name}_l{k}")
            out.append(b if b is not None else np.zeros(w_ih[-1].shape[0]))
        k += 1
    if not w_ih:
        return None
    if kind is None:
        g = w_ih[0].shape[0] // w_hh[0].shape[1]
        kind = {4: "lstm", 3: "gru"}.get(g)
        if kind is None:
            raise ValueError(f"a recurrent layer with {g} gates is neither an LSTM nor a GRU")
    return kind, w_ih, w_hh, b_ih, b_hh


def network_from_torchscript(obj, alpha=None):
    """The network of an exported TorchScript policy (rsl_rl's exporter, or a bare Sequential)."""
    if not isinstance(obj, _Stub):
        raise ValueError("the archive's root is not a module")
    actor = obj if any(k.isdigit() for k in vars(obj)) else getattr(obj, "actor", None)
    if actor is None:
        raise ValueError(f"no actor in the module (a {obj.cls} holding {sorted(vars(obj))})")
    layers = _sequential(actor, alpha)
    rnn = getattr(obj, "rnn", None)
    if isinstance(rnn, _Stub):
        kind = {"LSTM": "lstm", "GRU": "gru"}.get(rnn.cls)
        r = _rnn_tensors(lambda n: getattr(rnn, n, None), "", kind)
        if r is None:
            raise ValueError(f"the memory ({rnn.cls}) has no weights")
        layers = [_recurrent(*r)] + layers
    mean = den = None
    norm = getattr(obj, "normalizer", None)
    if isinstance(norm, _Stub) and norm.cls != "Identity":
        mean, std = getattr(norm, "_mean", None), getattr(norm, "_std", None)
        if mean is None or std is None:
            raise ValueError(f"the normalizer ({norm.cls}) has no _mean / _std")
        eps = float(getattr(norm, "eps", 1e-2))
        den = np.asarray(std, np.float64) + eps
    return _network(layers, mean, den)


def network_from_checkpoint(ckpt, activation="elu", alpha=None, norm_eps=1e-2):
    """The actor of an rsl_rl training checkpoint (torch.save of a dict with model_state_dict)."""
    sd = ckpt.get("model_state_dict") if isinstance(ckpt, dict) else None
    if sd is None:
        raise ValueError("not an rsl_rl checkpoint (no model_state_dict)")
    idx = sorted({int(m.group(1)) for k in sd for m in [re.match(r"^actor\.(\d+)\.weight$", k)] if m})
    if not idx:
        raise ValueError("the checkpoint has no actor.<i>.weight")
    act = _ACTIVATIONS.get({"elu": "ELU", "relu": "ReLU", "leaky_relu": "LeakyReLU", "selu": "SELU",
                            "tanh": "Tanh", "sigmoid": "Sigmoid", "softplus": "Softplus"}.get(activation, ""))
    if act is None:
        raise ValueError(f"unknown activation {activation}")
    layers = []
    for j, i in enumerate(idx):
        layers.append(_linear(sd[f"actor.{i}.weight"], sd.get(f"actor.{i}.bias")))
        if j + 1 < len(idx):
            layers.append(_activation(act[0], alpha if alpha is not None else act[1]))
    r = _rnn_tensors(lambda n: sd.get(n), "memory_a.rnn.")
    if r is not None:
        layers = [_recurrent(*r)] + layers
    mean = den = None
    norm = ckpt.get("obs_norm_state_dict")
    if not norm:
        pre = next((k[: -len("_mean")] for k in sd if k.endswith("normalizer._mean") and "critic" not in k), None)
        if pre is not None:
            norm = {"_mean": sd[pre + "_mean"], "_std": sd[pre + "_std"]}
    if norm:
        mean = norm["_mean"]
        den = np.asarray(norm["_std"], np.float64) + norm_eps
    return _network(layers, mean, den)


def _reorder(a, gates, order):
    h = a.shape[0] // gates
    return np.concatenate([a[i * h:(i + 1) * h] for i in order], axis=0)


def network_from_onnx(path):
    """The network of an exported ONNX policy: its first input's path to its first output."""
    nodes, inits, ins, outs = load_onnx(path)
    if not ins or not outs:
        raise ValueError(f"{path}: the graph has no input or output")
    consumers = collections.defaultdict(list)
    for n in nodes:
        for k, name in enumerate(n["inputs"]):
            consumers[name].append((k, n))

    def const(name):
        return name in inits

    def const_value(name):
        return np.asarray(inits[name], np.float64)

    x, target = ins[0], outs[0]
    layers, mean, den, pending = [], None, None, None
    rnn = None  # the recurrent layers met so far, merged while consecutive
    shape_ops = {"Unsqueeze", "Squeeze", "Reshape", "Flatten", "Identity", "Transpose", "Cast"}
    visited = 0
    while x != target:
        visited += 1
        if visited > 10 * len(nodes) + 10:
            raise ValueError("the graph loops")
        data_users = [(k, n) for k, n in consumers.get(x, [])
                      if n["op"] not in ("Shape", "Size") and n["outputs"][0] not in inits]
        if not data_users:
            raise ValueError(f"the data path ends at {x} before the output {target}")
        k, n = data_users[0]
        op, a = n["op"], n["attrs"]
        other = [i for i in n["inputs"] if i and i != x]
        if op in shape_ops:
            pass
        elif op == "Sub" and k == 0 and const(other[0]) and not layers and pending is None:
            mean = const_value(other[0])
        elif op == "Div" and k == 0 and const(other[0]) and not layers and pending is None:
            den = const_value(other[0])
            if mean is None:
                mean = np.zeros_like(den)
        elif op == "Mul" and const(other[0]) and not layers and pending is None:
            den = 1.0 / const_value(other[0])
            if mean is None:
                mean = np.zeros_like(den)
        elif op == "Gemm":
            if not const(n["inputs"][1]):
                raise ValueError("a Gemm with a weight that is not a constant")
            w = const_value(n["inputs"][1])
            if a.get("transA", 0):
                raise ValueError("a Gemm with transA")
            w = w if a.get("transB", 0) else w.T
            w = w * a.get("alpha", 1.0)
            b = const_value(n["inputs"][2]) * a.get("beta", 1.0) if len(n["inputs"]) > 2 and n["inputs"][2] else None
            layers.append(_linear(w, b))
        elif op == "MatMul" and k == 0 and const(other[0]):
            pending = _linear(const_value(other[0]).T, None)
            layers.append(pending)
        elif op == "Add" and pending is not None and pending["bias"] is None and const(other[0]):
            pending["bias"] = _f32(np.reshape(const_value(other[0]), -1))
        elif op in ("Elu", "Relu", "LeakyRelu", "Selu", "Tanh", "Sigmoid", "Softplus"):
            kind = {"Elu": "elu", "Relu": "relu", "LeakyRelu": "leaky_relu", "Selu": "selu",
                    "Tanh": "tanh", "Sigmoid": "sigmoid", "Softplus": "softplus"}[op]
            alpha = {"elu": a.get("alpha", 1.0), "leaky_relu": a.get("alpha", 0.01),
                     "softplus": 1.0}.get(kind)
            if op == "Selu" and (abs(a.get("alpha", 1.6732632) - 1.6732632) > 1e-5 or
                                 abs(a.get("gamma", 1.050701) - 1.050701) > 1e-5):
                raise ValueError("a Selu with other than torch's constants")
            layers.append(_activation(kind, alpha))
        elif op == "Clip":
            lo = const_value(n["inputs"][1]).item() if len(n["inputs"]) > 1 and n["inputs"][1] else a.get("min")
            hi = const_value(n["inputs"][2]).item() if len(n["inputs"]) > 2 and n["inputs"][2] else a.get("max")
            layer = {"type": "clip"}
            if lo is not None:
                layer["lo"] = float(lo)
            if hi is not None:
                layer["hi"] = float(hi)
            layers.append(layer)
        elif op in ("LSTM", "GRU"):
            if a.get("direction", "forward") != "forward":
                raise ValueError(f"a {op} that is not forward")
            if a.get("clip") is not None or a.get("input_forget", 0):
                raise ValueError(f"a {op} with clip or input_forget")
            kind = op.lower()
            gates = 4 if kind == "lstm" else 3
            if kind == "gru" and a.get("linear_before_reset", 0) != 1:
                raise ValueError("a GRU without linear_before_reset (torch's GRU has it)")
            W, R = const_value(n["inputs"][1])[0], const_value(n["inputs"][2])[0]
            hidden = R.shape[1]
            B = const_value(n["inputs"][3])[0] if len(n["inputs"]) > 3 and n["inputs"][3] else np.zeros(2 * gates * hidden)
            order = [0, 2, 3, 1] if kind == "lstm" else [1, 0, 2]  # iofc -> ifgo, zrh -> rzn
            parts = (_reorder(W, gates, order), _reorder(R, gates, order),
                     _reorder(B[:gates * hidden], gates, order), _reorder(B[gates * hidden:], gates, order))
            if rnn is not None and layers and layers[-1] is rnn and rnn["type"] == kind and rnn["hidden"] == hidden:
                rnn["weight_ih"].append(_f32(parts[0]))
                rnn["weight_hh"].append(_f32(parts[1]))
                rnn["bias_ih"].append(_f32(parts[2]))
                rnn["bias_hh"].append(_f32(parts[3]))
                rnn["layers"] += 1
            else:
                rnn = _recurrent(kind, [parts[0]], [parts[1]], [parts[2]], [parts[3]])
                layers.append(rnn)
            x = n["outputs"][0]  # Y: the sequence's outputs
            continue
        else:
            raise ValueError(f"an ONNX {op} on the data path, which libcvc's evaluator does not run")
        if op not in shape_ops and op != "MatMul":
            pending = None  # a MatMul's bias is the Add right after it
        x = n["outputs"][0]
    if not layers:
        raise ValueError("the graph has no layers")
    return _network(layers, mean, den)


def read_network(path, activation="elu", alpha=None, norm_eps=1e-2):
    """(network, what it was) from a .pt / .jit (TorchScript or a checkpoint) or a .onnx file."""
    p = Path(path)
    head = p.read_bytes()[:4]
    if head[:2] == b"PK":
        obj = _load_pickle_zip(p)
        if isinstance(obj, dict):
            return network_from_checkpoint(obj, activation, alpha, norm_eps), "rsl_rl checkpoint"
        return network_from_torchscript(obj, alpha), "TorchScript"
    return network_from_onnx(p), "ONNX"


# --------------------------------------------------------------------------- the spec

_TERM_SIZES = {"base_lin_vel": 3, "base_ang_vel": 3, "projected_gravity": 3, "command": 3,
               "gait_phase": 2, "base_height": 1}


def term_size(t, joints):
    name = t["name"]
    if name in _TERM_SIZES:
        return _TERM_SIZES[name]
    if name in ("joint_pos_rel", "joint_pos", "joint_vel", "last_action"):
        return joints
    if name == "height_scan":
        nx = int(math.floor(t["size_x"] / t["resolution"] + 1e-9)) + 1
        ny = int(math.floor(t["size_y"] / t["resolution"] + 1e-9)) + 1
        return nx * ny
    raise ValueError(f"unknown observation term {name}")


def _merge(base, over):
    out = copy.deepcopy(base)
    for k, v in over.items():
        if isinstance(v, dict) and isinstance(out.get(k), dict) and k != "observation":
            out[k] = _merge(out[k], v)
        else:
            out[k] = copy.deepcopy(v)
    return out


def build_spec(preset=None, spec_file=None, overrides=None):
    spec = copy.deepcopy(PRESETS[preset][0]) if preset else {}
    if spec_file:
        spec = _merge(spec, json.loads(Path(spec_file).read_text()))
    if overrides:
        spec = _merge(spec, overrides)
    spec.pop("network", None)
    spec.pop("format", None)
    for key in ("joints", "default_pose", "action", "servo", "observation"):
        if key not in spec:
            raise ValueError(f"the spec has no {key} (give --preset or --spec)")
    return spec


def check(spec, net):
    joints = len(spec["joints"])
    size = sum(term_size(t, joints) for t in spec["observation"]["terms"])
    if size != net["inputs"]:
        raise ValueError(f"the observation's terms add up to {size} inputs; the network takes "
                         f"{net['inputs']} (a different preset, or a spec of its terms?)")
    if net["outputs"] != joints:
        raise ValueError(f"the network has {net['outputs']} outputs for {joints} joints")


# --------------------------------------------------------------------------- writing


def _blob(a):
    a = np.ascontiguousarray(np.asarray(a, "<f4"))
    return {"dtype": "float32", "shape": list(a.shape), "base64": base64.b64encode(a.tobytes()).decode()}


def to_json(spec, net, name=None, source=None):
    doc = {"format": FORMAT}
    spec = copy.deepcopy(spec)
    doc["name"] = name or spec.pop("name", "") or ""
    spec.pop("name", None)
    doc["robot"] = spec.pop("robot", "")
    doc["source"] = source if source is not None else spec.pop("source", "")
    spec.pop("source", None)
    doc.update(spec)
    layers = []
    for l in net["layers"]:
        o = {k: v for k, v in l.items() if v is not None}
        for k in ("weight", "bias"):
            if k in o:
                o[k] = _blob(o[k])
        for k in ("weight_ih", "weight_hh", "bias_ih", "bias_hh"):
            if k in o:
                o[k] = [_blob(a) for a in o[k]]
        layers.append(o)
    n = {"inputs": net["inputs"], "outputs": net["outputs"]}
    if "mean" in net:
        n["normalizer"] = {"mean": _blob(net["mean"]), "denominator": _blob(net["denominator"])}
    n["layers"] = layers
    doc["network"] = n
    return json.dumps(doc, indent=1) + "\n"


# --------------------------------------------------------------------------- a reference forward


def _act(kind, x, alpha):
    if kind == "elu":
        return np.where(x > 0, x, alpha * np.expm1(x))
    if kind == "relu":
        return np.maximum(x, 0)
    if kind == "leaky_relu":
        return np.where(x > 0, x, alpha * x)
    if kind == "selu":
        return 1.0507009873554805 * np.where(x > 0, x, 1.6732632423543772 * np.expm1(x))
    if kind == "tanh":
        return np.tanh(x)
    if kind == "sigmoid":
        return 1.0 / (1.0 + np.exp(-x))
    if kind == "softplus":
        b = alpha
        return np.where(b * x > 20, x, np.log1p(np.exp(b * x)) / b)
    return x


def forward(net, xs):
    """The network over a sequence of observations (recurrent state carried), in float64: what
    libcvc's evaluator computes."""
    state = {}
    out = []
    for x in xs:
        x = np.asarray(x, np.float64)
        if "mean" in net:
            x = (x - net["mean"].astype(np.float64)) / net["denominator"].astype(np.float64)
        for i, l in enumerate(net["layers"]):
            t = l["type"]
            if t == "linear":
                x = l["weight"].astype(np.float64) @ x + (l["bias"].astype(np.float64) if l.get("bias") is not None else 0)
            elif t in ("lstm", "gru"):
                H = l["hidden"]
                hs = state.setdefault(i, [np.zeros(H) for _ in range(l["layers"])])
                cs = state.setdefault((i, "c"), [np.zeros(H) for _ in range(l["layers"])])
                for k in range(l["layers"]):
                    gi = l["weight_ih"][k].astype(np.float64) @ x + l["bias_ih"][k]
                    gh = l["weight_hh"][k].astype(np.float64) @ hs[k] + l["bias_hh"][k]
                    sig = lambda v: 1.0 / (1.0 + np.exp(-v))  # noqa: E731
                    if t == "lstm":
                        g = gi + gh
                        ig, fg, cg, og = sig(g[:H]), sig(g[H:2 * H]), np.tanh(g[2 * H:3 * H]), sig(g[3 * H:])
                        cs[k] = fg * cs[k] + ig * cg
                        hs[k] = og * np.tanh(cs[k])
                    else:
                        r = sig(gi[:H] + gh[:H])
                        z = sig(gi[H:2 * H] + gh[H:2 * H])
                        nn_ = np.tanh(gi[2 * H:] + r * gh[2 * H:])
                        hs[k] = (1 - z) * nn_ + z * hs[k]
                    x = hs[k]
            elif t == "clip":
                x = np.clip(x, l.get("lo", -np.inf), l.get("hi", np.inf))
            else:
                x = _act(t, x, l.get("alpha"))
        out.append(x)
    return np.array(out)


# --------------------------------------------------------------------------- main


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("policy", nargs="?", help="policy.pt (TorchScript), policy.onnx, or model_<i>.pt")
    ap.add_argument("-o", "--output", help="the JSON to write (default: stdout)")
    ap.add_argument("--preset", choices=sorted(PRESETS), help="the training setup's conventions")
    ap.add_argument("--spec", help="a JSON of the conventions (the output's keys but network)")
    ap.add_argument("--name", help="what the policy is (free text)")
    ap.add_argument("--activation", default="elu", help="a checkpoint's activation (default elu)")
    ap.add_argument("--alpha", type=float, help="the activation's alpha (ELU 1.0 / LeakyReLU 0.01 if not)")
    ap.add_argument("--norm-eps", type=float, default=1e-2, help="a checkpoint normalizer's eps (rsl_rl: 0.01)")
    ap.add_argument("--list-presets", action="store_true")
    a = ap.parse_args(argv)
    if a.list_presets:
        for k, (_, what) in sorted(PRESETS.items()):
            print(f"{k:20s} {what}")
        return 0
    if not a.policy:
        ap.error("a policy file is needed")
    net, kind = read_network(a.policy, a.activation, a.alpha, a.norm_eps)
    spec = build_spec(a.preset, a.spec)
    check(spec, net)
    text = to_json(spec, net, a.name, Path(a.policy).name)
    if a.output:
        Path(a.output).write_text(text, newline="\n")
        print(f"{a.output}: {kind}, {net['inputs']} inputs -> {net['outputs']} outputs, "
              f"{len(net['layers'])} layers", file=sys.stderr)
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
