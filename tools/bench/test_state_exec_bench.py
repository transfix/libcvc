#!/usr/bin/env python3
# Copyright 2026 The University of Texas at Austin
#
# This file is part of libcvc.
#
# libcvc is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License version 2.1 as published by the Free Software Foundation.
"""Self-test of state_exec_bench.py's compare and gate rules, on synthetic records.

The lock phases' and threaded execution's gates (docs/STATE_EXEC_BENCH.md) are decided by these
rules: the implicit defaults that keep old records matching, --pair, the noise rule (INCONCLUSIVE,
exit 2), the change rule (a steps_total drop fails), gate's absolute bounds and its guards against
a pass that judged nothing (GATE_GUARDS: vacuous points, n/a points and the control). The records of
mt_pycvc_threads.py are checked here too, without pycvc. Standard library only; CTest runs it as
state_exec_bench_tool_test.
"""

import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import mt_pycvc_threads as mpt  # noqa: E402
import state_exec_bench as seb  # noqa: E402


def rec(scenario, params, rep=0, ok=True, executor="async", **metrics):
    r = {"scenario": scenario, "executor": executor, "params": params, "rep": rep, "ok": ok}
    r.update(metrics)
    return r


def reps(scenario, params, values, metric="wall_ns", **kw):
    return [rec(scenario, params, rep=i, **{metric: v}, **kw) for i, v in enumerate(values)]


def quiet(fn, *args, **kwargs):
    with redirect_stdout(io.StringIO()):
        return fn(*args, **kwargs)


class Runner:
    """Runs the script as CTest users do, on records written to a temporary directory."""

    def __init__(self, tmp):
        self.tmp = tmp
        self.n = 0

    def write(self, recs):
        self.n += 1
        path = os.path.join(self.tmp, f"run{self.n}.jsonl")
        with open(path, "w", encoding="utf-8") as f:
            for r in recs:
                f.write(json.dumps(r) + "\n")
        return path

    def __call__(self, *argv):
        script = os.path.join(HERE, "state_exec_bench.py")
        p = subprocess.run([sys.executable, "-I", script] + list(argv), capture_output=True,
                           text=True)
        return p.returncode, p.stdout + p.stderr


class KeyOf(unittest.TestCase):
    def test_implicit_defaults_match_records_without_the_keys(self):
        old = rec("sched.single.fib", {"n": 20, "driver": "spin"})
        new = rec("sched.single.fib", {"n": 20, "driver": "spin", "policy": "rr",
                                       "locks": "none"})
        self.assertEqual(seb.key_of(old), seb.key_of(new))

    def test_a_value_off_its_default_is_its_own_point(self):
        a = rec("flood.small", {"n": 100, "policy": "rr"})
        b = rec("flood.small", {"n": 100, "policy": "priority_rr"})
        self.assertNotEqual(seb.key_of(a), seb.key_of(b))
        self.assertIn("policy=priority_rr", seb.key_of(b)[2])

    def test_param_falls_back_to_the_implicit_default(self):
        r = rec("msg.pingpong", {"r": 2000})
        self.assertEqual(seb.param(r, "locks"), "none")
        self.assertEqual(seb.param(r, "r"), "2000")
        self.assertIsNone(seb.param(r, "missing"))

    def test_stage0_keys_match_records_without_them(self):
        # Threaded Stage 0 gave native.state_get/state_set and sched.watch_poll a chroot key, and
        # sched.watch_poll a writes key: a base binary's points match the candidate's at chroot=0
        # and writes=none, so compare doesn't count them "only in base".
        for scenario, old in [("native.state_get", {"n": 20000, "depth": 4, "rounds": 3}),
                              ("native.state_set", {"n": 20000, "depth": 1, "rounds": 3}),
                              ("sched.watch_poll", {"w": 100, "watch": 1, "steps": 50000})]:
            new = dict(old, chroot=0)
            if scenario == "sched.watch_poll":
                new["writes"] = "none"
            self.assertEqual(seb.key_of(rec(scenario, old)), seb.key_of(rec(scenario, new)))
        # lock.uncontended always had chroot: both sides drop chroot=0 and still match.
        a = rec("lock.uncontended", {"n": 10000, "chroot": 0})
        b = rec("lock.uncontended", {"n": 10000, "chroot": 0})
        self.assertEqual(seb.key_of(a), seb.key_of(b))

    def test_stage0_points_off_the_defaults_are_their_own(self):
        base = rec("sched.watch_poll", {"w": 100, "watch": 1, "steps": 50000})
        for extra in [{"chroot": 1}, {"writes": "elsewhere"}, {"chroot": 1, "writes": "elsewhere"}]:
            other = rec("sched.watch_poll", dict(base["params"], **extra))
            self.assertNotEqual(seb.key_of(base), seb.key_of(other), extra)
        self.assertIn("chroot=1", seb.key_of(rec("native.state_get", {"n": 1, "chroot": 1}))[2])
        self.assertEqual(seb.param(base, "writes"), "none")

    def test_stage1_base_key_matches_records_without_it(self):
        # Threaded Stage 1 gave sched.single.*'s async points a base key (own by default) beside
        # their driver key: a base binary's point (no base) matches the candidate's at base=own.
        old = rec("sched.single.fib", {"n": 20, "driver": "spin", "policy": "rr",
                                       "locks": "none"})
        new = rec("sched.single.fib", dict(old["params"], base="own"))
        self.assertEqual(seb.key_of(old), seb.key_of(new))
        self.assertEqual(seb.param(old, "base"), "own")
        frozen = rec("sched.single.fib", dict(old["params"], driver="group", base="frozen"))
        self.assertIn("base=frozen", seb.key_of(frozen)[2])
        self.assertIn("driver=group", seb.key_of(frozen)[2])

    def test_stage_s_slice_steps_matches_records_without_it(self):
        # Stage S gave sched.single.*'s and limits.*'s async points a slice_steps key (1 by
        # default, today's loop): a base binary's point (no slice_steps) matches slice_steps=1.
        old = rec("sched.single.fib", {"n": 20, "driver": "spin", "base": "own"})
        new = rec("sched.single.fib", dict(old["params"], slice_steps=1))
        self.assertEqual(seb.key_of(old), seb.key_of(new))
        self.assertEqual(seb.param(old, "slice_steps"), "1")
        runs = rec("sched.single.fib", dict(old["params"], slice_steps=256))
        self.assertIn("slice_steps=256", seb.key_of(runs)[2])
        self.assertEqual(seb.key_of(rec("limits.ariadne", {"n": 150, "driver": "spin"})),
                         seb.key_of(rec("limits.ariadne", {"n": 150, "driver": "spin",
                                                           "slice_steps": 1})))

    def test_stage2a_pump_and_shape_match_records_without_them(self):
        # Stage 2a gave mt.groups a pump key (fork_join by default, Stage 1's pump_all rounds) and
        # a shape key (even by default): a base binary's point matches pump=fork_join shape=even.
        old = rec("mt.groups", {"t": 8, "groups": 8, "prog": "fib", "runs": 5})
        new = rec("mt.groups", dict(old["params"], pump="fork_join", shape="even"))
        self.assertEqual(seb.key_of(old), seb.key_of(new))
        self.assertEqual(seb.param(old, "pump"), "fork_join")
        self.assertEqual(seb.param(old, "shape"), "even")
        cont = rec("mt.groups", dict(old["params"], pump="continuous", shape="even"))
        self.assertIn("pump=continuous", seb.key_of(cont)[2])
        uneven = rec("mt.groups", dict(old["params"], pump="fork_join", shape="uneven"))
        self.assertIn("shape=uneven", seb.key_of(uneven)[2])
        self.assertNotEqual(seb.key_of(cont), seb.key_of(old))

    def test_s3c_heap_shape_and_force_process_move_match_records_without_them(self):
        # Stage 3's S3c gave mt.groups.move a heap key (0 by default: its group moves) and
        # mt.isolated_spawn shape and force_process_move keys (even and off by default): a base
        # binary's points match the candidate's at those values.
        old = rec("mt.groups.move", {"t": 2, "groups": 16, "prog": "fib", "runs": 5,
                                     "steps": 2000})
        new = rec("mt.groups.move", dict(old["params"], heap=0))
        self.assertEqual(seb.key_of(old), seb.key_of(new))
        self.assertEqual(seb.param(old, "heap"), "0")
        moved = rec("mt.groups.move", dict(old["params"], heap=10000))
        self.assertIn("heap=10000", seb.key_of(moved)[2])
        old = rec("mt.isolated_spawn", {"t": 8, "k": 32, "fib": 18, "spawn": "isolated"})
        new = rec("mt.isolated_spawn", dict(old["params"], shape="even", force_process_move="off"))
        self.assertEqual(seb.key_of(old), seb.key_of(new))
        self.assertEqual(seb.param(old, "force_process_move"), "off")
        for extra in [{"shape": "uneven"}, {"force_process_move": "on"}]:
            other = rec("mt.isolated_spawn", dict(new["params"], **extra))
            self.assertNotEqual(seb.key_of(other), seb.key_of(old), extra)

    def test_s3c_pump_steps_matches_records_without_it(self):
        # mt.isolated_spawn's pump_steps key (slice by default: kGroupSlice, the pumps every point
        # took before it; a number N: pumps of N steps, which forced points need to move anything)
        # leaves a base binary's points matching the candidate's slice points.
        old = rec("mt.isolated_spawn", {"t": 8, "k": 32, "fib": 18, "spawn": "isolated",
                                        "shape": "even", "force_process_move": "off"})
        new = rec("mt.isolated_spawn", dict(old["params"], pump_steps="slice"))
        self.assertEqual(seb.key_of(old), seb.key_of(new))
        self.assertEqual(seb.param(old, "pump_steps"), "slice")
        narrow = rec("mt.isolated_spawn", dict(old["params"], pump_steps="20000"))
        self.assertIn("pump_steps=20000", seb.key_of(narrow)[2])
        self.assertNotEqual(seb.key_of(narrow), seb.key_of(old))
        forced = rec("mt.isolated_spawn", dict(narrow["params"], force_process_move="on"))
        self.assertNotEqual(seb.key_of(forced), seb.key_of(narrow))


class ParsePair(unittest.TestCase):
    def test_parses(self):
        self.assertEqual(seb.parse_pair("op=set:incr"), ("op", "set", "incr"))

    def test_rejects(self):
        for bad in ["op", "op=set", "op=set:", "=a:b", "op=set:set"]:
            with self.assertRaises(ValueError, msg=bad):
                seb.parse_pair(bad)


class Compare(unittest.TestCase):
    def test_pair_compares_two_points_of_one_run(self):
        run = (reps("native.state_atomic", {"op": "set", "n": 100}, [100, 101, 99]) +
               reps("native.state_atomic", {"op": "incr", "n": 100}, [150, 151, 149]) +
               reps("native.state_atomic", {"n": 100}, [1, 1, 1]))  # neither value: left out
        res = quiet(seb.compare, run, run, ["wall_ns"], 10.0, pair=("op", "set", "incr"))
        self.assertEqual(res, {"worse": 1, "changed": 1, "inconclusive": 0, "failed": 0, "unpaired": 0,
                               "pins": 0})
        res = quiet(seb.compare, run, run, ["wall_ns"], 60.0, pair=("op", "set", "incr"))
        self.assertEqual(res["changed"], 0)

    def test_pair_on_an_implicit_default(self):
        run = (reps("flood.small", {"n": 10}, [100, 100]) +  # policy absent: rr
               reps("flood.small", {"n": 10, "policy": "priority_rr"}, [100, 100]))
        res = quiet(seb.compare, run, run, ["wall_ns"], 3.0, pair=("policy", "rr", "priority_rr"))
        self.assertEqual(res, {"worse": 0, "changed": 0, "inconclusive": 0, "failed": 0, "unpaired": 0,
                               "pins": 0})

    def test_one_disturbed_rep_is_inconclusive(self):
        base = reps("sched.single.fib", {"n": 20}, [100, 100, 100, 100, 100])
        cand = reps("sched.single.fib", {"n": 20}, [100, 101, 100, 160, 100])
        res = quiet(seb.compare, base, cand, ["wall_ns"], 3.0, max_noise=3.0)
        self.assertEqual(res["inconclusive"], 1)
        self.assertEqual(res["worse"], 0)

    def test_a_missing_candidate_point_fails(self):
        base = reps("msg.fanout", {"k": 10}, [1, 1])
        res = quiet(seb.compare, base, [], ["wall_ns"], 3.0)
        self.assertEqual(res["failed"], 1)

    def test_a_value_leaving_zero_is_a_change(self):
        base = reps("eval.fib", {"n": 1}, [0, 0], metric="steps_total")
        cand = reps("eval.fib", {"n": 1}, [5, 5], metric="steps_total")
        res = quiet(seb.compare, base, cand, ["steps_total"], 0.0)
        self.assertEqual(res["changed"], 1)

    def test_pair_chroot_in_one_run(self):
        # Stage 0's chroot=1 points are paired with chroot=0 in the candidate's own run.
        run = (reps("native.state_get", {"n": 100, "depth": 4}, [100, 101, 99]) +  # chroot 0
               reps("native.state_get", {"n": 100, "depth": 4, "chroot": 1}, [130, 131, 129]))
        res = quiet(seb.compare, run, run, ["wall_ns"], 3.0, pair=("chroot", "0", "1"))
        self.assertEqual(res, {"worse": 1, "changed": 1, "inconclusive": 0, "failed": 0, "unpaired": 0,
                               "pins": 0})

    def test_pair_driver_and_base_in_one_run(self):
        # Stage 1's paired points: driver=group against today's driver=spin at base=own, and the
        # frozen base against its own on driver=group. A group point with no spin twin
        # (base=frozen) is only in the candidate, which fails nothing.
        p = {"n": 100, "policy": "rr", "locks": "none"}
        run = (reps("sched.single.fib", dict(p, driver="spin", base="own"), [100, 101, 99]) +
               reps("sched.single.fib", dict(p, driver="group", base="own"), [101, 102, 100]) +
               reps("sched.single.fib", dict(p, driver="group", base="frozen"), [110, 111, 109]))
        res = quiet(seb.compare, run, run, ["wall_ns"], 3.0, pair=("driver", "spin", "group"))
        self.assertEqual(res, {"worse": 0, "changed": 0, "inconclusive": 0, "failed": 0, "unpaired": 0,
                               "pins": 0})
        groups = [r for r in run if r["params"]["driver"] == "group"]
        res = quiet(seb.compare, groups, groups, ["wall_ns"], 3.0, pair=("base", "own", "frozen"))
        self.assertEqual(res, {"worse": 1, "changed": 1, "inconclusive": 0, "failed": 0, "unpaired": 0,
                               "pins": 0})
        # A base binary's spin points carry no base, and still pair with the group's base=own.
        old = [dict(r, params={k: v for k, v in r["params"].items() if k != "base"})
               for r in run if r["params"]["driver"] == "spin"]
        res = quiet(seb.compare, old + groups, old + groups, ["wall_ns"], 3.0,
                    pair=("driver", "spin", "group"))
        self.assertEqual(res["failed"], 0)
        self.assertEqual(res["changed"], 0)

    def test_a_pair_matching_nothing_on_one_side_fails(self):
        # Stage 1's review (R1, M4): a --pair value that no record has (driver=bare, where the
        # bench says spin) left the base side empty, every point "only in cand", and passed.
        p = {"n": 100, "policy": "rr", "locks": "none"}
        run = (reps("sched.single.fib", dict(p, driver="spin"), [100, 101, 99]) +
               reps("sched.single.fib", dict(p, driver="group"), [101, 102, 100]))
        res = quiet(seb.compare, run, run, ["wall_ns"], 3.0, pair=("driver", "bare", "group"))
        self.assertEqual(res["unpaired"], 1)
        res = quiet(seb.compare, run, run, ["wall_ns"], 3.0, pair=("base", "own", "frozn"))
        self.assertEqual(res["unpaired"], 1)
        res = quiet(seb.compare, run, run, ["wall_ns"], 3.0, pair=("driver", "bare", "grup"))
        self.assertEqual(res["unpaired"], 1)  # neither value anywhere
        res = quiet(seb.compare, run, run, ["wall_ns"], 3.0, pair=("driver", "spin", "group"))
        self.assertEqual(res["unpaired"], 0)

    def test_differing_driver_cpus_are_counted(self):
        # R1, M2: an A/B whose binaries pinned the driver to different CPUs.
        base = reps("sched.single.fib", {"n": 20}, [100, 100], pin_cpu=10)
        cand = reps("sched.single.fib", {"n": 20}, [100, 100], pin_cpu=18)
        self.assertEqual(quiet(seb.compare, base, cand, ["wall_ns"], 3.0)["pins"], 1)
        same = reps("sched.single.fib", {"n": 20}, [100, 100], pin_cpu=10)
        self.assertEqual(quiet(seb.compare, base, same, ["wall_ns"], 3.0)["pins"], 0)
        unknown = reps("sched.single.fib", {"n": 20}, [100, 100])  # no pin_cpu: not compared
        self.assertEqual(quiet(seb.compare, base, unknown, ["wall_ns"], 3.0)["pins"], 0)

    def test_pair_pump_compares_the_modes_in_one_run(self):
        # Stage 2a: continuous mode takes the same steps as fork-join (a pump's budget changes
        # where a run stops, not how many steps a program takes), compared in one run.
        def point(pump, steps):
            return reps("mt.groups", {"t": 2, "groups": 2, "prog": "fib", "runs": 1,
                                      "pump": pump, "shape": "even"}, [steps], metric="steps_total")
        run = point("fork_join", 1771) + point("continuous", 1771)
        res = quiet(seb.compare, run, run, ["steps_total"], 0.0, pair=("pump", "fork_join",
                                                                        "continuous"))
        self.assertEqual((res["changed"], res["failed"], res["unpaired"]), (0, 0, 0))
        off = point("fork_join", 1771) + point("continuous", 1772)
        res = quiet(seb.compare, off, off, ["steps_total"], 0.0, pair=("pump", "fork_join",
                                                                        "continuous"))
        self.assertEqual(res["changed"], 1)
        # A base binary's records (no pump key) are its fork_join side.
        old = reps("mt.groups", {"t": 2, "groups": 2, "prog": "fib", "runs": 1}, [1771],
                   metric="steps_total")
        res = quiet(seb.compare, old, point("continuous", 1771), ["steps_total"], 0.0,
                    pair=("pump", "fork_join", "continuous"))
        self.assertEqual((res["changed"], res["failed"], res["unpaired"]), (0, 0, 0))

    def test_of_ceiling_is_better_higher(self):
        def point(value):
            recs = reps("mt.multi_exec", {"t": 8, "prog": "fib", "runs": 5}, [1, 1, 1])
            for r in recs:
                r["extra"] = {"of_ceiling": value}
            return recs
        res = quiet(seb.compare, point(0.95), point(0.80), ["extra.of_ceiling"], 3.0)
        self.assertEqual(res["worse"], 1)
        res = quiet(seb.compare, point(0.80), point(0.95), ["extra.of_ceiling"], 3.0)
        self.assertEqual((res["worse"], res["changed"]), (0, 1))


class CompareExit(unittest.TestCase):
    def setUp(self):
        self.tmpdir = tempfile.TemporaryDirectory()
        self.run = Runner(self.tmpdir.name)

    def tearDown(self):
        self.tmpdir.cleanup()

    def test_steps_drop_fails_on_change_but_not_on_worse(self):
        base = self.run.write(reps("eval.fib", {"n": 20}, [1000, 1000], metric="steps_total"))
        cand = self.run.write(reps("eval.fib", {"n": 20}, [990, 990], metric="steps_total"))
        args = ["compare", base, cand, "--metric", "steps_total", "--threshold", "0"]
        self.assertEqual(self.run(*args, "--fail-on-change")[0], 1)
        self.assertEqual(self.run(*args, "--fail-on-worse")[0], 0)
        same = self.run.write(reps("eval.fib", {"n": 20}, [1000, 1000], metric="steps_total"))
        self.assertEqual(self.run("compare", base, same, "--metric", "steps_total",
                                  "--threshold", "0", "--fail-on-change")[0], 0)

    def test_inconclusive_exits_2_and_failure_wins(self):
        base = self.run.write(reps("msg.pingpong", {"r": 10}, [100, 100, 100, 100, 100]))
        noisy = self.run.write(reps("msg.pingpong", {"r": 10}, [100, 100, 170, 100, 100]))
        code, out = self.run("compare", base, noisy, "--metric", "wall_ns", "--max-noise", "3",
                             "--fail-on-worse")
        self.assertEqual(code, 2, out)
        self.assertIn("INCONCLUSIVE", out)
        # A failed point decides the run even when another is inconclusive.
        failed = self.run.write(
            reps("msg.pingpong", {"r": 10}, [100, 100, 170, 100, 100]) +
            [rec("msg.fanout", {"k": 10}, ok=False, wall_ns=1)])
        both = self.run.write(reps("msg.pingpong", {"r": 10}, [100] * 5) +
                              reps("msg.fanout", {"k": 10}, [1, 1]))
        self.assertEqual(self.run("compare", both, failed, "--metric", "wall_ns",
                                  "--max-noise", "3", "--fail-on-worse")[0], 1)

    def test_an_unpaired_pair_exits_1(self):
        run = self.run.write(reps("sched.single.fib", {"n": 1, "driver": "spin"}, [1, 1]) +
                             reps("sched.single.fib", {"n": 1, "driver": "group"}, [1, 1]))
        code, out = self.run("compare", run, run, "--pair", "driver=bare:group")
        self.assertEqual(code, 1, out)
        self.assertIn("has no base record at driver=bare", out)
        self.assertEqual(self.run("compare", run, run, "--pair", "driver=spin:group")[0], 0)

    def test_same_pin_fails_differing_cpus(self):
        base = self.run.write(reps("eval.fib", {"n": 20}, [100, 100], pin_cpu=10))
        cand = self.run.write(reps("eval.fib", {"n": 20}, [100, 100], pin_cpu=18))
        code, out = self.run("compare", base, cand)
        self.assertEqual(code, 0, out)  # warned only
        self.assertIn("the driver ran on CPU 10 in base and 18 in cand", out)
        self.assertEqual(self.run("compare", base, cand, "--same-pin")[0], 1)
        self.assertEqual(self.run("compare", base, base, "--same-pin")[0], 0)

    def test_pair_span_pins_cross_group_steps_to_one_groups(self):
        # Stage 2b (state_exec_bench_gates.cmake): mt.cross_group_msg's programs take the same
        # steps across groups as in one group, point by point; a cross-group point that failed its
        # checks (routing off: S2b.0's stubs) or took another number fails the pin.
        def point(span, steps, pump="fork_join", ok=True):
            return reps("mt.cross_group_msg", {"pattern": "pingpong", "span": span, "t": 2,
                                               "k": 2, "m": 10, "pump": pump},
                        [steps], metric="steps_total", ok=ok)
        pin = ["--pair", "span=one:cross", "--metric", "steps_total", "--threshold", "0",
               "--fail-on-change"]
        run = self.run.write(point("one", 1040) + point("cross", 1040) +
                             point("one", 1040, "continuous") + point("cross", 1040, "continuous"))
        code, out = self.run("compare", run, run, *pin)
        self.assertEqual(code, 0, out)
        off = self.run.write(point("one", 1040) + point("cross", 1041))
        self.assertEqual(self.run("compare", off, off, *pin)[0], 1)
        failed = self.run.write(point("one", 1040) + point("cross", 0, ok=False))
        self.assertEqual(self.run("compare", failed, failed, *pin)[0], 1)
        unpaired = self.run.write(point("one", 1040))
        self.assertEqual(self.run("compare", unpaired, unpaired, *pin)[0], 1)

    def test_bad_pair_is_a_usage_error(self):
        f = self.run.write(reps("eval.fib", {"n": 1}, [1]))
        self.assertEqual(self.run("compare", f, f, "--pair", "op=set:set")[0], 2)


SLICE_POINT = {"n": 100, "driver": "spin", "base": "own"}


def slice_reps(prog, slice_steps, ns, n=100, **kw):
    """A sched.single.* point's reps at `slice_steps` (None: no such param, as a binary from before
    Stage S wrote them), with ns_per_step `ns` and the wall_ns of 1000 steps."""
    params = dict(SLICE_POINT, n=n)
    if slice_steps is not None:
        params["slice_steps"] = slice_steps
    return [rec(f"sched.single.{prog}", params, rep=i, ns_per_step=v, wall_ns=1000 * v, **kw)
            for i, v in enumerate(ns)]


def slice_run(ratios, at1=(200, 201, 199)):
    """A pooled run of three programs at slice_steps 1 and 256, each 256 point at `ratios[i]` of
    its 1 point. The first program's 1 point has no slice_steps param (the implicit default)."""
    out = []
    for i, (prog, ratio) in enumerate(zip(["arith_loop", "fib", "tail_rec"], ratios)):
        out += slice_reps(prog, None if i == 0 else 1, list(at1))
        out += slice_reps(prog, 256, [v * ratio for v in at1])
    return out


class GeomeanBetter(unittest.TestCase):
    """compare --geomean-better PCT (Stage S's gate: compare POOLED POOLED --pair
    slice_steps=1:256 --geomean-better 20): the geomean over the matched pairs of B's median over
    A's must be at most 1 - PCT/100."""

    PAIR = ("slice_steps", "1", "256")

    def geomean(self, recs, pct=20.0, metrics=("ns_per_step",), **kw):
        return quiet(seb.compare, recs, recs, list(metrics), 3.0, pair=self.PAIR,
                     geomean_better=pct, **kw)

    def test_passes_when_the_geomean_improves_enough(self):
        res = self.geomean(slice_run([0.5, 0.6, 0.55]))
        g = res["geomean"]
        self.assertEqual(g["verdict"], "pass")
        self.assertEqual(g["metrics"]["ns_per_step"]["pairs"], 3)
        self.assertAlmostEqual(g["metrics"]["ns_per_step"]["geomean"],
                               (0.5 * 0.6 * 0.55) ** (1 / 3), places=9)

    def test_fails_when_the_geomean_falls_short(self):
        # Every point is better, but by 10-15 %: short of 20 %, enough for 10 %.
        run = slice_run([0.9, 0.85, 0.88])
        self.assertEqual(self.geomean(run)["geomean"]["verdict"], "fail")
        self.assertEqual(self.geomean(run, pct=10.0)["geomean"]["verdict"], "pass")
        # One point much faster carries a geomean the others alone would miss.
        self.assertEqual(self.geomean(slice_run([0.3, 0.95, 0.95]))["geomean"]["verdict"], "pass")

    def test_a_noisy_pair_is_inconclusive(self):
        run = slice_run([0.5, 0.5, 0.5])
        run += slice_reps("exceptions", 1, [500, 500, 500, 500, 500])
        run += slice_reps("exceptions", 256, [250, 250, 250, 400, 250])  # one disturbed rep
        self.assertEqual(self.geomean(run)["geomean"]["verdict"], "pass")
        res = self.geomean(run, max_noise=5.0)
        self.assertEqual(res["geomean"]["verdict"], "inconclusive")
        self.assertEqual(res["geomean"]["metrics"]["ns_per_step"]["inconclusive"], 1)
        # INCONCLUSIVE is never a pass, nor a fail: a short geomean with a noisy pair is
        # inconclusive too (the pair could carry it either way).
        short = slice_run([0.95, 0.95, 0.95]) + run[-10:]
        self.assertEqual(self.geomean(short, max_noise=5.0)["geomean"]["verdict"],
                         "inconclusive")

    def test_a_failed_point_fails_it_on_either_side(self):
        run = slice_run([0.5, 0.5, 0.5])
        cand_failed = run + [rec("sched.single.fib", dict(SLICE_POINT, slice_steps=256), rep=3,
                                 ok=False, error="returned 1, expected 6765")]
        self.assertEqual(self.geomean(cand_failed)["geomean"]["verdict"], "fail")
        base_failed = run + [rec("sched.single.fib", dict(SLICE_POINT, slice_steps=1), rep=3,
                                 ok=False, error="timeout")]
        self.assertEqual(self.geomean(base_failed)["geomean"]["verdict"], "fail")

    def test_a_point_missing_at_b_fails_it(self):
        # tail_rec n=1000 has its 1 point but no 256 one: "only in base".
        run = slice_run([0.5, 0.5, 0.5]) + slice_reps("tail_rec", 1, [200, 200, 200], n=1000)
        res = self.geomean(run)
        self.assertEqual(res["failed"], 1)
        self.assertEqual(res["geomean"]["verdict"], "fail")

    def test_a_pair_matching_nothing_fails_it(self):
        run = slice_run([0.5, 0.5, 0.5])
        res = quiet(seb.compare, run, run, ["ns_per_step"], 3.0, pair=("slice_steps", "1", "265"),
                    geomean_better=20.0)
        self.assertEqual(res["geomean"]["verdict"], "fail")
        self.assertEqual(res["geomean"]["metrics"]["ns_per_step"]["pairs"], 0)

    def test_every_metric_must_pass(self):
        # wall_ns and ns_per_step (compare's defaults) move together on a fixed step count.
        res = self.geomean(slice_run([0.5, 0.6, 0.55]), metrics=("wall_ns", "ns_per_step"))
        self.assertEqual(res["geomean"]["verdict"], "pass")
        self.assertEqual(set(res["geomean"]["metrics"]), {"wall_ns", "ns_per_step"})
        # A metric no record has: no pair to judge, which never passes.
        res = self.geomean(slice_run([0.5, 0.6, 0.55]), metrics=("ns_per_step", "steps_total"))
        self.assertEqual(res["geomean"]["verdict"], "fail")

    def test_higher_is_better_takes_the_inverse(self):
        def point(slice_steps, value):
            recs = reps("sched.single.fib", dict(SLICE_POINT, slice_steps=slice_steps), [1, 1, 1])
            for r in recs:
                r["extra"] = {"steps_per_wall_s": value}
            return recs
        run = point(1, 100.0) + point(256, 200.0)  # twice the steps a second: a ratio of 0.5
        res = self.geomean(run, metrics=("extra.steps_per_wall_s",))
        self.assertAlmostEqual(res["geomean"]["metrics"]["extra.steps_per_wall_s"]["geomean"], 0.5)
        self.assertEqual(res["geomean"]["verdict"], "pass")

    def test_without_the_flag_the_result_is_unchanged(self):
        run = slice_run([0.5, 0.6, 0.55])
        res = quiet(seb.compare, run, run, ["ns_per_step"], 3.0, pair=self.PAIR)
        self.assertNotIn("geomean", res)


class GeomeanBetterExit(unittest.TestCase):
    """The documented gate command on synthetic JSONL: exit 0 (pass), 1 (fail), 2 (INCONCLUSIVE)."""

    def setUp(self):
        self.tmpdir = tempfile.TemporaryDirectory()
        self.run = Runner(self.tmpdir.name)

    def tearDown(self):
        self.tmpdir.cleanup()

    def gate(self, recs, *extra):
        f = self.run.write(recs)
        return self.run("compare", f, f, "--pair", "slice_steps=1:256", "--geomean-better", "20",
                        *extra)

    def test_pass_exits_0(self):
        code, out = self.gate(slice_run([0.5, 0.6, 0.55]))
        self.assertEqual(code, 0, out)
        self.assertIn("geomean of ns_per_step, slice_steps=256 over slice_steps=1, over 3 pair(s): "
                      "0.548 (-45.2%)", out)
        self.assertIn("geomean of wall_ns", out)
        self.assertIn("--geomean-better 20: PASS", out)

    def test_fail_exits_1(self):
        code, out = self.gate(slice_run([0.9, 0.85, 0.88]))
        self.assertEqual(code, 1, out)
        self.assertIn("over 3 pair(s): 0.876 (-12.4%)", out)
        self.assertIn("--geomean-better 20: FAIL", out)

    def test_inconclusive_exits_2(self):
        recs = (slice_run([0.5, 0.5, 0.5]) +
                slice_reps("exceptions", 1, [500, 500, 500, 500, 500]) +
                slice_reps("exceptions", 256, [250, 250, 250, 400, 250]))
        self.assertEqual(self.gate(recs)[0], 0)
        code, out = self.gate(recs, "--max-noise", "5")
        self.assertEqual(code, 2, out)
        self.assertIn("1 pair(s) noisier than 5%", out)
        self.assertIn("--geomean-better 20: INCONCLUSIVE", out)

    def test_a_failed_point_exits_1(self):
        recs = slice_run([0.5, 0.5, 0.5]) + [
            rec("sched.single.fib", dict(SLICE_POINT, slice_steps=256), rep=3, ok=False,
                error="returned 1, expected 6765")]
        code, out = self.gate(recs, "--max-noise", "5")
        self.assertEqual(code, 1, out)
        self.assertIn("CHECK FAILED in cand", out)

    def test_bad_percent_is_a_usage_error(self):
        f = self.run.write(slice_run([0.5, 0.5, 0.5]))
        for bad in ["100", "-5", "x"]:
            self.assertEqual(self.run("compare", f, f, "--pair", "slice_steps=1:256",
                                      "--geomean-better", bad)[0], 2, bad)


class Gate(unittest.TestCase):
    def setUp(self):
        self.tmpdir = tempfile.TemporaryDirectory()
        self.run = Runner(self.tmpdir.name)

    def tearDown(self):
        self.tmpdir.cleanup()

    def gate(self, recs, *extra):
        return self.run("gate", self.run.write(recs), *extra)

    def test_max_and_min(self):
        recs = reps("lock.uncontended", {"owner": "short"}, [40, 50, 55], metric="extra.ns")
        recs = [dict(r, extra={"ns": r.pop("extra.ns")}) for r in recs]
        base = ["--scenario", "lock.*", "--metric", "extra.ns"]
        self.assertEqual(self.gate(recs, *base, "--max", "60")[0], 0)
        self.assertEqual(self.gate(recs, *base, "--max", "45")[0], 1)
        self.assertEqual(self.gate(recs, *base, "--max", "60", "--stat", "max")[0], 0)
        self.assertEqual(self.gate(recs, *base, "--max", "54", "--stat", "max")[0], 1)
        # --min and --max together pin a value.
        steps = reps("lock.uncontended", {"owner": "short"}, [3, 3, 3], metric="steps")
        pin = ["--scenario", "lock.uncontended", "--metric", "steps", "--min", "3", "--max", "3"]
        self.assertEqual(self.gate(steps, *pin)[0], 0)
        steps4 = reps("lock.uncontended", {"owner": "short"}, [4, 4, 4], metric="steps")
        self.assertEqual(self.gate(steps4, *pin)[0], 1)

    def test_where_and_executor_select_points(self):
        recs = (reps("lock.rw", {"readers": 64}, [10, 10], metric="p") +
                reps("lock.rw", {"readers": 1}, [99, 99], metric="p") +
                reps("lock.rw", {"readers": 64}, [99, 99], metric="p", executor="sync"))
        code, out = self.gate(recs, "--scenario", "lock.rw", "--metric", "p", "--max", "20",
                              "--where", "readers=64", "--executor", "async")
        self.assertEqual(code, 0, out)
        # --where takes implicit defaults: these records have no locks param at all.
        self.assertEqual(self.gate(recs, "--scenario", "lock.rw", "--metric", "p", "--max", "20",
                                   "--where", "readers=64", "--where", "locks=none",
                                   "--executor", "async")[0], 0)

    def test_nothing_matching_fails(self):
        recs = reps("eval.fib", {"n": 1}, [1, 1])
        self.assertEqual(self.gate(recs, "--scenario", "lock.*", "--metric", "wall_ns",
                                   "--max", "1")[0], 1)

    def test_a_failed_rep_fails(self):
        recs = reps("lock.x", {"n": 1}, [1, 1]) + [rec("lock.x", {"n": 1}, rep=2, ok=False)]
        self.assertEqual(self.gate(recs, "--scenario", "lock.x", "--metric", "wall_ns",
                                   "--max", "5")[0], 1)

    def test_noise_rule(self):
        recs = reps("lock.x", {"n": 1}, [100, 100, 100, 100, 180])
        args = ["--scenario", "lock.x", "--metric", "wall_ns", "--max", "500"]
        self.assertEqual(self.gate(recs, *args)[0], 0)
        self.assertEqual(self.gate(recs, *args, "--max-noise", "10")[0], 2)

    def test_needs_a_bound(self):
        recs = reps("lock.x", {"n": 1}, [1])
        self.assertEqual(self.gate(recs, "--scenario", "lock.x", "--metric", "wall_ns")[0], 2)

    def test_multi_exec_gate_names_its_prog(self):
        # Stage 0's gate: mt.multi_exec at t=8 at least 0.9 of mt.independent's speedup, per prog.
        # prog=tree has no ceiling, so a gate that didn't name prog would fail on it.
        def point(prog, t, values):
            out = []
            for i, v in enumerate(values):
                r = rec("mt.multi_exec", {"t": t, "prog": prog, "runs": 5}, rep=i, wall_ns=1)
                r["extra"] = {"speedup": 7.0} if v is None else {"speedup": 7.0, "of_ceiling": v}
                out.append(r)
            return out
        recs = (point("fib", 8, [0.95, 0.96, 0.94]) + point("exceptions", 8, [0.85, 0.86, 0.84]) +
                point("tree", 8, [None, None, None]) + point("fib", 4, [0.5, 0.5, 0.5]))
        gate = ["--scenario", "mt.multi_exec", "--where", "t=8", "--metric", "extra.of_ceiling",
                "--min", "0.9", "--max-noise", "10"]
        code, out = self.gate(recs, *gate, "--where", "prog=fib")
        self.assertEqual(code, 0, out)
        self.assertEqual(self.gate(recs, *gate, "--where", "prog=exceptions")[0], 1)
        code, out = self.gate(recs, *gate)
        self.assertEqual(code, 1, out)
        self.assertIn("no extra.of_ceiling", out)


    def test_groups_gate_takes_every_groups_size(self):
        # Stage 1's gate: mt.groups fib at t=8 at least 0.9 of mt.independent's speedup, which
        # holds for every groups size the run has (8 and 16).
        def point(groups, prog, values):
            out = []
            for i, v in enumerate(values):
                r = rec("mt.groups", {"t": 8, "groups": groups, "prog": prog, "runs": 5}, rep=i,
                        wall_ns=1)
                r["extra"] = {"of_ceiling": v, "helper_wakes": 7, "effective_threads": 7}
                out.append(r)
            return out
        gate = ["--scenario", "mt.groups", "--where", "t=8", "--where", "prog=fib", "--metric",
                "extra.of_ceiling", "--min", "0.9", "--max-noise", "10"]
        eight = point(8, "fib", [0.95, 0.94, 0.96])
        code, out = self.gate(eight + point(16, "fib", [0.93, 0.92, 0.93]) +
                              point(8, "cycle", [0.5, 0.5, 0.5]), *gate)
        self.assertEqual(code, 0, out)
        self.assertEqual(self.gate(eight + point(16, "fib", [0.85, 0.85, 0.85]), *gate)[0], 1)

    # Stage 2a's gates (S2.md section 6): mt.groups at pump=continuous, fib at t=8, at least 0.9
    # of mt.independent's speedup; shape=uneven is recorded, never gated (GATE_GUARDS' applies).
    @staticmethod
    def groups_point(pump, values, groups=8, shape=None, prog="fib", t=8):
        params = {"t": t, "groups": groups, "prog": prog, "runs": 5, "pump": pump}
        if shape is not None:
            params["shape"] = shape
        out = []
        for i, v in enumerate(values):
            r = rec("mt.groups", dict(params), rep=i, wall_ns=1)
            r["extra"] = {"of_ceiling": v, "speedup": 7.0 * v, "effective_threads": 8}
            out.append(r)
        return out

    GROUPS_GATE = ["--scenario", "mt.groups", "--where", "pump=continuous", "--where", "t=8",
                   "--where", "prog=fib", "--metric", "extra.of_ceiling", "--min", "0.9",
                   "--max-noise", "10"]

    def test_groups_continuous_gate_judges_even_groups(self):
        p = self.groups_point
        run = (p("continuous", [0.95, 0.94, 0.96]) + p("continuous", [0.92, 0.93, 0.92], 16) +
               p("fork_join", [0.5, 0.5, 0.5]) + p("continuous", [0.3, 0.3, 0.3], prog="cycle"))
        code, out = self.gate(run, *self.GROUPS_GATE)
        self.assertEqual(code, 0, out)
        self.assertEqual(out.count("PASS"), 2, out)
        self.assertEqual(self.gate(run + p("continuous", [0.85, 0.85, 0.85], 32, "even"),
                                   *self.GROUPS_GATE)[0], 1)
        # Uneven groups are n/a, whatever their ratio: the heavy group bounds it.
        code, out = self.gate(run + p("continuous", [0.2, 0.2, 0.2], 8, "uneven"),
                              *self.GROUPS_GATE)
        self.assertEqual(code, 0, out)
        self.assertIn("n/a (shape=uneven: recorded, not gated)", out)
        # A gate on uneven points alone judged nothing: it fails.
        code, out = self.gate(p("continuous", [0.95, 0.95], 8, "uneven"), *self.GROUPS_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("every point is n/a", out)
        # Stage 1's gate, now --where pump=fork_join, still takes a base binary's records.
        old = p("fork_join", [0.95, 0.95, 0.95])
        for r in old:
            del r["params"]["pump"]
        stage1 = ["--scenario", "mt.groups", "--where", "pump=fork_join", "--where", "t=8",
                  "--where", "prog=fib", "--metric", "extra.of_ceiling", "--min", "0.9"]
        code, out = self.gate(old + p("continuous", [0.5, 0.5, 0.5]), *stage1)
        self.assertEqual(code, 0, out)
        self.assertEqual(out.count("PASS"), 1, out)

    # mt.groups.move: under 5 us a move, judged where force_move added moves (extra.moves).
    @staticmethod
    def move_point(t, values, moves=400, heap=None):
        params = {"t": t, "groups": 16, "prog": "fib", "runs": 5, "steps": 2000}
        if heap is not None:
            params["heap"] = heap
        out = []
        for i, v in enumerate(values):
            r = rec("mt.groups.move", dict(params), rep=i, wall_ns=1)
            if heap:
                # A process-move point (S3c) records its own metrics, none of the group moves'.
                r["extra"] = {"ns_per_process_move": v, "process_moves": 20, "heap_nodes": heap}
            else:
                r["extra"] = {"ns_per_move": v, "moves_off": 100, "moves_on": 100 + (moves or 0)}
                if moves is not None:
                    r["extra"]["moves"] = moves
            out.append(r)
        return out

    MOVE_GATE = ["--scenario", "mt.groups.move", "--metric", "extra.ns_per_move", "--max", "5000"]

    def test_groups_move_gate_needs_moves(self):
        p = self.move_point
        run = p(2, [1200, 1300, 1250]) + p(8, [2500, 2600, 2400])
        code, out = self.gate(run, *self.MOVE_GATE)
        self.assertEqual(code, 0, out)
        self.assertEqual(out.count("PASS"), 2, out)
        self.assertEqual(self.gate(run + p(4, [6000, 6100, 5900]), *self.MOVE_GATE)[0], 1)
        # force_move added no move: there is no cost to judge, and the point fails as vacuous.
        code, out = self.gate(run + p(4, [0, 0, 0], moves=0), *self.MOVE_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: extra.moves 0 below 1", out)
        code, out = self.gate(run + p(4, [10, 10], moves=None), *self.MOVE_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: no extra.moves", out)
        # The other metrics of the scenario take no guard.
        recs = p(4, [0, 0], moves=0)
        code, out = self.gate(recs, "--scenario", "mt.groups.move", "--metric", "extra.moves_on",
                              "--min", "1")
        self.assertEqual(code, 0, out)

    def test_groups_move_gate_leaves_process_moves_ungated(self):
        # S3c's process moves (heap above 0) have no ns_per_move and no extra.moves: recorded, not
        # gated, so they are n/a rather than vacuous.
        p = self.move_point
        run = p(2, [1200, 1300, 1250]) + p(2, [900, 950, 920], heap=0)
        procs = p(2, [40000, 41000, 39000], heap=100) + p(2, [9e6, 9.1e6, 8.9e6], heap=100000)
        code, out = self.gate(run + procs, *self.MOVE_GATE)
        self.assertEqual(code, 0, out)
        self.assertEqual(out.count("PASS"), 1, out)  # heap=0 is the record without the key
        self.assertIn("n/a (heap=100: recorded, not gated)", out)
        self.assertIn("n/a (heap=100000: recorded, not gated)", out)
        # A gate on process moves alone judged nothing: it fails.
        code, out = self.gate(procs, *self.MOVE_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("every point is n/a", out)
        # Their own metric takes no guard.
        code, out = self.gate(procs, "--scenario", "mt.groups.move", "--where", "heap=100",
                              "--metric", "extra.ns_per_process_move", "--max", "50000")
        self.assertEqual(code, 0, out)

    # mt.isolated_spawn: extra.of_groups at least 0.8 at t=8 (S3b), judged on spawn=isolated where
    # the children ran on at least two threads (extra.threads_seen) and did at least 1 ms of work
    # each (extra.child_ns).
    @staticmethod
    def isolated_point(values, t=8, spawn="isolated", threads_seen=8, child_ns=12e6, **modes):
        out = []
        for i, v in enumerate(values):
            r = rec("mt.isolated_spawn", dict({"t": t, "k": 32, "fib": 18, "spawn": spawn},
                                              **modes), rep=i, wall_ns=1)
            r["extra"] = {"of_groups": v, "speedup": 6 * v, "baseline_speedup": 6.0}
            if threads_seen is not None:
                r["extra"]["threads_seen"] = threads_seen
            if child_ns is not None:
                r["extra"]["child_ns"] = child_ns
            out.append(r)
        return out

    ISOLATED_GATE = ["--scenario", "mt.isolated_spawn", "--where", "t=8", "--metric",
                     "extra.of_groups", "--min", "0.8"]

    def test_isolated_spawn_gate_needs_two_threads(self):
        p = self.isolated_point
        run = p([0.95, 0.97, 0.96])
        code, out = self.gate(run, *self.ISOLATED_GATE)
        self.assertEqual(code, 0, out)
        self.assertEqual(out.count("PASS"), 1, out)
        self.assertEqual(self.gate(p([0.6, 0.62, 0.61]), *self.ISOLATED_GATE)[0], 1)
        # Children on one thread: no parallelism to compare, so the point fails as vacuous, even
        # with a ratio that would pass.
        code, out = self.gate(p([1.0, 1.0, 1.0], threads_seen=1), *self.ISOLATED_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: extra.threads_seen 1 below 2", out)
        code, out = self.gate(p([1.0, 1.0], threads_seen=None), *self.ISOLATED_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: no extra.threads_seen", out)
        # spawn=plain, the pin's twin, is recorded, not gated, whatever its ratio.
        plain = p([0.1, 0.1, 0.1], spawn="plain", threads_seen=1)
        code, out = self.gate(run + plain, *self.ISOLATED_GATE)
        self.assertEqual(code, 0, out)
        self.assertIn("n/a (spawn=plain: recorded, not gated)", out)
        # A gate on plain points alone judged nothing: it fails.
        code, out = self.gate(plain, *self.ISOLATED_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("every point is n/a", out)
        # A point whose rep failed (the set refused, say) fails the gate.
        bad = p([0.9, 0.9])
        bad[0]["ok"] = False
        self.assertEqual(self.gate(run + bad, *self.ISOLATED_GATE)[0], 1)
        # The scenario's other metrics take no guard.
        code, out = self.gate(p([0.5, 0.5], threads_seen=1), "--scenario", "mt.isolated_spawn",
                              "--metric", "extra.baseline_speedup", "--min", "1")
        self.assertEqual(code, 0, out)

    def test_isolated_spawn_gate_needs_children_of_a_millisecond(self):
        p = self.isolated_point
        # Children of 1 ms of one-thread work each, or more, are what the gate is stated for.
        for ns in (1e6, 2.5e6):
            code, out = self.gate(p([0.95, 0.97, 0.96], child_ns=ns), *self.ISOLATED_GATE)
            self.assertEqual(code, 0, out)
            self.assertEqual(out.count("PASS"), 1, out)
        # Under 1 ms each: the point fails as vacuous, even with a ratio that would pass.
        code, out = self.gate(p([1.0, 1.0, 1.0], child_ns=500000), *self.ISOLATED_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: extra.child_ns 500000 below 1e+06", out)
        code, out = self.gate(p([1.0, 1.0], child_ns=None), *self.ISOLATED_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: no extra.child_ns", out)
        # One short rep among long ones is enough: every rep must hold.
        mixed = p([0.95, 0.95], child_ns=12e6) + p([0.95], child_ns=900000)
        code, out = self.gate(mixed, *self.ISOLATED_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: extra.child_ns 900000 below 1e+06", out)
        # spawn=plain stays n/a, whatever its children's work.
        code, out = self.gate(p([0.95] * 3) + p([0.1] * 3, spawn="plain", child_ns=1000),
                              *self.ISOLATED_GATE)
        self.assertEqual(code, 0, out)
        self.assertIn("n/a (spawn=plain: recorded, not gated)", out)

    def test_isolated_spawn_gate_leaves_uneven_and_forced_points_ungated(self):
        # S3c's uneven children and forced moves (S3-Q9's evidence) are recorded, not gated: n/a,
        # whatever their ratio. The even, unforced points (the keys at their defaults, or left
        # out by a base binary) are judged as before.
        p = self.isolated_point
        run = p([0.95, 0.97, 0.96]) + p([0.94, 0.95, 0.96], shape="even",
                                             force_process_move="off")
        modes = (p([0.3, 0.3, 0.3], shape="uneven") + p([0.5, 0.5, 0.5], force_process_move="on") +
                 p([0.2, 0.2, 0.2], shape="uneven", force_process_move="on"))
        code, out = self.gate(run + modes, *self.ISOLATED_GATE)
        self.assertEqual(code, 0, out)
        self.assertEqual(out.count("PASS"), 1, out)
        self.assertIn("n/a (shape=uneven: recorded, not gated)", out)
        self.assertIn("n/a (force_process_move=on: recorded, not gated)", out)
        code, out = self.gate(modes, *self.ISOLATED_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("every point is n/a", out)

    def test_isolated_spawn_gate_leaves_narrow_pumps_ungated(self):
        # pump_steps=N (pumps of N steps, the forced points' and their unforced twins') is
        # recorded, not gated: its many pump_all rounds are not the slice the gate is stated for.
        # pump_steps=slice, or left out by a base binary, is judged as before.
        p = self.isolated_point
        run = p([0.95, 0.97, 0.96]) + p([0.94, 0.95, 0.96], pump_steps="slice")
        narrow = (p([0.4, 0.4, 0.4], pump_steps="20000") +
                  p([0.3, 0.3, 0.3], pump_steps="20000", force_process_move="on"))
        code, out = self.gate(run + narrow, *self.ISOLATED_GATE)
        self.assertEqual(code, 0, out)
        self.assertEqual(out.count("PASS"), 1, out)
        self.assertIn("n/a (pump_steps=20000: recorded, not gated)", out)
        code, out = self.gate(narrow, *self.ISOLATED_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("every point is n/a", out)

    # mt.cross_group_msg: wake latency p50 under 50 us across groups (S2b), judged on one pair's
    # pingpong across two groups; a point that timed no receipt is vacuous.
    @staticmethod
    def cross_point(values, pattern="pingpong", span="cross", k=1, t=2, pump="continuous",
                    receipts=400):
        out = []
        for i, v in enumerate(values):
            r = rec("mt.cross_group_msg", {"pattern": pattern, "span": span, "t": t, "k": k,
                                           "m": 200, "pump": pump}, rep=i, wall_ns=1)
            r["extra"] = {"wake_p50_ns": v, "wake_p99_ns": 4 * v, "ns_per_msg": 2 * v}
            if receipts is not None:
                r["extra"]["receipts"] = receipts
            out.append(r)
        return out

    WAKE_GATE = ["--scenario", "mt.cross_group_msg", "--metric", "extra.wake_p50_ns", "--max",
                 "50000"]

    def test_cross_group_wake_gate_judges_one_pairs_pingpong_across_groups(self):
        p = self.cross_point
        run = p([9000, 9500, 9100]) + p([30000, 31000, 30500], pump="fork_join", t=4)
        code, out = self.gate(run, *self.WAKE_GATE)
        self.assertEqual(code, 0, out)
        self.assertEqual(out.count("PASS"), 2, out)
        self.assertEqual(self.gate(run + p([60000, 61000, 60500], t=1), *self.WAKE_GATE)[0], 1)
        # One group (the router off), fan-out, broadcast and several pairs are recorded only,
        # whatever their latency.
        others = (p([90000] * 3, span="one") + p([90000] * 3, pattern="fanout", k=4) +
                  p([90000] * 3, pattern="broadcast", k=4) + p([90000] * 3, k=8))
        code, out = self.gate(run + others, *self.WAKE_GATE)
        self.assertEqual(code, 0, out)
        self.assertEqual(out.count("n/a ("), 4, out)
        self.assertIn("n/a (k=4: recorded, not gated)", out)
        self.assertIn("n/a (span=one: recorded, not gated)", out)
        # A gate on those alone judged nothing: it fails.
        code, out = self.gate(others, *self.WAKE_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("every point is n/a", out)
        # No receipt timed: a p50 of 0 would pass, so the point fails as vacuous.
        code, out = self.gate(run + p([0, 0, 0], receipts=0), *self.WAKE_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: extra.receipts 0 below 1", out)
        code, out = self.gate(run + p([10, 10], receipts=None), *self.WAKE_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: no extra.receipts", out)
        # A cross-group point that failed its checks (routing off) fails the gate.
        bad = p([5000, 5000])
        bad[0]["ok"] = False
        self.assertEqual(self.gate(run + bad, *self.WAKE_GATE)[0], 1)
        # The scenario's other metrics take no guard.
        code, out = self.gate(others, "--scenario", "mt.cross_group_msg", "--metric",
                              "extra.ns_per_msg", "--max", "1000000")
        self.assertEqual(code, 0, out)

    # prio.groups_weighted: the 0 groups' share over the 10 groups' within 20% of the CFS ratio
    # (S2c), judged on weights=on where the runnable groups outnumber the threads pumping them
    # (extra.excess_groups at least 1).
    @staticmethod
    def weighted_point(values, t=1, weights="on", excess=1):
        out = []
        for i, v in enumerate(values):
            r = rec("prio.groups_weighted", {"t": t, "weights": weights, "window_ms": 1000},
                    rep=i, wall_ns=1)
            r["extra"] = {"share_over_expected": v, "share_ratio": 9.3 * v, "expected": 9.3}
            if excess is not None:
                r["extra"]["excess_groups"] = excess
            out.append(r)
        return out

    WEIGHTED_GATE = ["--scenario", "prio.groups_weighted", "--metric",
                     "extra.share_over_expected", "--min", "0.8", "--max", "1.2"]

    def test_groups_weighted_gate_needs_more_runnable_groups_than_workers(self):
        p = self.weighted_point
        run = p([0.95, 1.02, 0.98]) + p([1.1, 1.05, 1.08], t=2)
        code, out = self.gate(run, *self.WEIGHTED_GATE)
        self.assertEqual(code, 0, out)
        self.assertEqual(out.count("PASS"), 2, out)
        # Outside 20% either way fails.
        self.assertEqual(self.gate(run + p([0.7, 0.72, 0.71], t=3), *self.WEIGHTED_GATE)[0], 1)
        self.assertEqual(self.gate(run + p([1.3, 1.25, 1.28], t=3), *self.WEIGHTED_GATE)[0], 1)
        # weights=off (the default pool) is recorded, not gated, whatever its share.
        off = p([0.11, 0.1, 0.11], weights="off") + p([0.1, 0.1, 0.1], t=2, weights="off")
        code, out = self.gate(run + off, *self.WEIGHTED_GATE)
        self.assertEqual(code, 0, out)
        self.assertEqual(out.count("n/a (weights=off: recorded, not gated)"), 2, out)
        # A gate on weights=off alone judged nothing: it fails.
        code, out = self.gate(off, *self.WEIGHTED_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("every point is n/a", out)
        # No more runnable groups than pumping threads: the weights cannot order them, so the
        # point fails as vacuous, even with a share that would pass.
        code, out = self.gate(run + p([1.0, 1.0, 1.0], t=3, excess=0), *self.WEIGHTED_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: extra.excess_groups 0 below 1", out)
        code, out = self.gate(run + p([1.0, 1.0], t=3, excess=None), *self.WEIGHTED_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: no extra.excess_groups", out)
        # A point whose rep failed (a group's pump threw, say) fails the gate.
        bad = p([1.0, 1.0], t=3)
        bad[0]["ok"] = False
        self.assertEqual(self.gate(run + bad, *self.WEIGHTED_GATE)[0], 1)
        # extra.share_ratio takes the same guard; the scenario's other metrics take none.
        code, out = self.gate(p([1.0, 1.0], excess=0), "--scenario", "prio.groups_weighted",
                              "--metric", "extra.share_ratio", "--min", "7.4")
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: extra.excess_groups 0 below 1", out)
        code, out = self.gate(p([1.0, 1.0], excess=0), "--scenario", "prio.groups_weighted",
                              "--metric", "extra.expected", "--min", "9")
        self.assertEqual(code, 0, out)

    # Stage 1b's gate: mt.ariadne_docs' small frames wake no helper (GATE_GUARDS). A point's
    # records, as the bench writes them: extra.isolated and extra.any_groups default to every
    # document in an `any` group of its own, extra.wakeable to what exec_pool's wake allows
    # (min(docs - 1, t), group 0 holding nothing), worker pumps to none.
    @staticmethod
    def docs_point(t, docs, frame, wakes, isolated=None, any_groups=None, wakeable=None,
                   worker_pumps=0):
        isolated = docs if isolated is None else isolated
        any_groups = isolated if any_groups is None else any_groups
        wakeable = max(0, min(any_groups - 1, t)) if wakeable is None else wakeable
        out = []
        for i, w in enumerate(wakes):
            r = rec("mt.ariadne_docs", {"t": t, "docs": docs, "frame": frame, "frames": 200},
                    rep=i, wall_ns=1)
            r["extra"] = {"helper_wakes": w, "wakes_per_frame": w / 200.0, "isolated": isolated,
                          "any_groups": any_groups, "wakeable": wakeable,
                          "worker_pumps": worker_pumps}
            out.append(r)
        return out

    DOCS_GATE = ["--scenario", "mt.ariadne_docs", "--where", "frame=small", "--metric",
                 "extra.helper_wakes", "--max", "0"]

    def docs_control(self):
        """A heavy point that can wake a helper and whose workers pumped: the control holds."""
        return self.docs_point(4, 8, "heavy", [40, 41, 39], worker_pumps=150)

    def test_ariadne_docs_gate_judges_points_that_can_wake_a_helper(self):
        p = self.docs_point
        run = p(4, 8, "small", [0, 0, 0]) + p(2, 2, "small", [0, 0, 0]) + self.docs_control()
        code, out = self.gate(run, *self.DOCS_GATE)
        self.assertEqual(code, 0, out)
        self.assertEqual(out.count("PASS"), 3, out)  # two small points and the control
        # Small frames that woke a helper fail: in the median rep, or in any with --stat max.
        self.assertEqual(self.gate(run + p(4, 4, "small", [0, 1, 1]), *self.DOCS_GATE)[0], 1)
        once = run + p(4, 4, "small", [0, 1, 0])
        self.assertEqual(self.gate(once, *self.DOCS_GATE)[0], 0)
        self.assertEqual(self.gate(once, *self.DOCS_GATE, "--stat", "max")[0], 1)
        # The rate reads the same records: a wake in 200 frames is 0.005 a frame.
        rate = ["--scenario", "mt.ariadne_docs", "--where", "frame=small", "--metric",
                "extra.wakes_per_frame", "--max", "0.02"]
        self.assertEqual(self.gate(run + p(4, 4, "small", [1, 1, 1]), *rate)[0], 0)
        self.assertEqual(self.gate(run + p(4, 4, "small", [9, 9, 9]), *rate)[0], 1)

    def test_ariadne_docs_gate_fails_documents_outside_any_groups_as_vacuous(self):
        p, ctl = self.docs_point, self.docs_control()
        # Documents left in group 0 (extra.isolated below docs): the caller pumps them.
        code, out = self.gate(p(2, 2, "small", [0, 0, 0], isolated=0) + ctl, *self.DOCS_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: extra.isolated 0 below docs 2", out)
        # Isolated, but in host-affinity groups (extra.any_groups below docs): the caller too.
        code, out = self.gate(p(4, 4, "small", [0, 0, 0], any_groups=0) + ctl, *self.DOCS_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: extra.any_groups 0 below docs 4", out)
        # One rep with a document short is enough.
        partly = p(4, 4, "small", [0, 0]) + p(4, 4, "small", [0], any_groups=3)
        partly[-1]["rep"] = 2
        self.assertEqual(self.gate(partly + ctl, *self.DOCS_GATE)[0], 1)
        # A record without the extras (a binary before them) cannot pass.
        bare = p(2, 2, "small", [0, 0])
        for r in bare:
            del r["extra"]["any_groups"]
        code, out = self.gate(bare + ctl, *self.DOCS_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("vacuous: no extra.any_groups", out)
        # Other scenarios' gates take no guard: a record without the extras passes there.
        other = reps("mt.groups", {"t": 8, "groups": 8, "prog": "fib", "runs": 5}, [0, 0],
                     metric="extra.helper_wakes")
        other = [dict(r, extra={"helper_wakes": r.pop("extra.helper_wakes")}) for r in other]
        self.assertEqual(self.gate(other, "--scenario", "mt.groups", "--metric",
                                   "extra.helper_wakes", "--max", "0")[0], 0)

    def test_ariadne_docs_points_that_can_wake_no_helper_are_na(self):
        p, ctl = self.docs_point, self.docs_control()
        # t=0 (no worker) and docs=1 (the caller takes the lone group): n/a, whatever they woke,
        # beside a point that judges.
        run = (p(0, 4, "small", [0, 0, 0]) + p(2, 1, "small", [5, 5, 5]) +
               p(2, 2, "small", [0, 0, 0]) + ctl)
        code, out = self.gate(run, *self.DOCS_GATE)
        self.assertEqual(code, 0, out)
        self.assertEqual(out.count("n/a (extra.wakeable 0"), 2, out)
        # A gate where every point is n/a judged nothing: it fails.
        code, out = self.gate(p(0, 4, "small", [0, 0]) + p(4, 1, "small", [0, 0]) + ctl,
                              *self.DOCS_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("every point is n/a", out)
        # A host-affinity group or group 0 in the call lets docs=1's caller hand its group over.
        code, out = self.gate(p(2, 1, "small", [0, 0], wakeable=1) + ctl, *self.DOCS_GATE)
        self.assertEqual(code, 0, out)
        self.assertNotIn("n/a (extra.wakeable", out)

    def test_ariadne_docs_gate_needs_a_positive_control(self):
        p = self.docs_point
        small = p(2, 2, "small", [0, 0, 0])
        # No heavy point that can wake a helper in the run (a --size frame=small run, or only
        # t=0 and docs=1 heavy points): no control, the gate fails.
        code, out = self.gate(small, *self.DOCS_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("the gate has no control", out)
        code, out = self.gate(small + p(0, 2, "heavy", [0, 0]) + p(4, 1, "heavy", [0, 0]),
                              *self.DOCS_GATE)
        self.assertEqual(code, 1, out)
        self.assertIn("the gate has no control", out)
        # Heavy frames that no worker pumped: the adaptive wake is dead, the gate fails.
        code, out = self.gate(small + p(4, 8, "heavy", [40, 40, 40], worker_pumps=0),
                              *self.DOCS_GATE)
        self.assertEqual(code, 1, out)
        # Workers pumped in the median rep: it holds.
        code, out = self.gate(small + p(2, 2, "heavy", [200, 200, 200], worker_pumps=0)[:1] +
                              p(2, 2, "heavy", [200, 200], worker_pumps=180), *self.DOCS_GATE)
        self.assertEqual(code, 0, out)
        # The control alone, as a gate of its own, judges the same points.
        heavy = ["--scenario", "mt.ariadne_docs", "--where", "frame=heavy", "--metric",
                 "extra.worker_pumps", "--min", "1"]
        code, out = self.gate(p(0, 2, "heavy", [0, 0]) + self.docs_control(), *heavy)
        self.assertEqual(code, 0, out)
        self.assertIn("n/a (extra.wakeable 0", out)


class MtPycvcThreads(unittest.TestCase):
    """mt_pycvc_threads.py's programs and records, without pycvc."""

    def test_programs_are_mt_independents(self):
        src, expect, iters = mpt.program("fib", smoke=False)
        self.assertIn("(fib 18)", src)
        self.assertEqual((expect, iters), ("2584", 2 * 4181 - 1))
        src, expect, iters = mpt.program("exceptions", smoke=False)
        self.assertIn("(while (< i 2000)", src)
        self.assertEqual((expect, iters), ("2000", 2000))
        self.assertEqual(mpt.program("fib", smoke=True)[1], "55")
        with self.assertRaises(ValueError):
            mpt.program("tree", smoke=False)

    def test_an_unknown_prog_fails_before_pycvc_loads(self):
        with self.assertRaises(ValueError):
            mpt.main(["--prog", "fib,tree"])
        self.assertNotIn("pycvc", sys.modules)

    def test_records_are_the_runners(self):
        ok = mpt.record(4, "fib", 5, 0, 100, wall=1000, one=2000, spans=[900, 950, 1000, 990],
                        errors=[], smoke=True)
        self.assertEqual(seb.key_of(ok), ("mt.pycvc_threads", "pycvc", "prog=fib runs=5 t=4"))
        self.assertTrue(ok["ok"])
        self.assertEqual(seb.metric(ok, "extra.speedup"), 4 * 2000 / 1000)
        self.assertEqual(seb.metric(ok, "ns_per_iter"), 1000 / (4 * 5 * 100))
        self.assertEqual(seb.metric(ok, "extra.thread_ns_per_iter"), 970 / (5 * 100))
        bad = mpt.record(4, "fib", 5, 1, 100, wall=1000, one=2000, spans=[900, 0, 0, 0],
                         errors=["thread 1: RuntimeError: returned 1, expected 2584"], smoke=True)
        self.assertFalse(bad["ok"])
        self.assertIn("thread 1", bad["error"])
        buf = io.StringIO()
        seb.table([ok, bad], out=buf)
        self.assertIn("mt.pycvc_threads", buf.getvalue())
        self.assertIn("error: thread 1", buf.getvalue())
        self.assertEqual(json.loads(json.dumps(ok)), ok)  # a JSON line


if __name__ == "__main__":
    unittest.main()
