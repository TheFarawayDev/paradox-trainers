"""Smoke test of the test target and its controller (tests/helpers.py)."""
import os
import unittest

import helpers
from paradox_re.process import Process, find_pids
from paradox_re.types import ValueType


class TargetSmokeTests(unittest.TestCase):
    def test_launch_read_and_terminate(self):
        with helpers.TargetProcess() as t:
            pid = t.pid
            self.assertTrue(t.running)
            self.assertEqual(t.truth["pid"], pid)
            self.assertEqual(t.truth["variant"], 1)
            self.assertEqual(t.module_name, "target.exe")
            with Process.open(pid) as p:
                self.assertEqual(p.read_value(t.address("treasury"), ValueType.F64), 12345.5)
                self.assertEqual(p.read_value(t.address("population"), ValueType.I32), 4812345)
                self.assertEqual(p.read_value(t.address("morale"), ValueType.I8), -5)
            self.assertEqual(t.command("ping"), "pong")
        self.assertFalse(t.running)
        self.assertNotIn(pid, find_pids("target.exe"))
        self.assertFalse(os.path.exists(t.run_dir))

    def test_commands_and_tick(self):
        with helpers.TargetProcess(unique_name=True) as t:
            self.assertEqual(t.set("treasury", 123.5), 123.5)
            self.assertEqual(t.add("treasury", 10), 133.5)
            self.assertEqual(t.tick(), 1)
            self.assertEqual(t.get("treasury"), 158.5)           # SimTick adds 25.0
            self.assertEqual(t.get("ticks"), 1)
            self.assertEqual(t.tick(3), 4)
            self.assertEqual(t.get("population"), 4812345 + 12)
            self.assertEqual(t.get("ammo"), 321 - 4)
            self.assertEqual(t.set("morale", -7), -7)
            with self.assertRaises(helpers.TargetError):
                t.command("set nosuchvalue 1")
            with self.assertRaises(helpers.TargetError):
                t.command("bogus")

    def test_realloc_moves_values_but_chains_hold(self):
        with helpers.TargetProcess(unique_name=True) as t, Process.open(t.pid) as p:
            old = {n: t.address(n) for n in ("treasury", "gold")}
            t.set("treasury", 777.25)
            truth = t.realloc()
            self.assertNotEqual(truth["values"]["treasury"]["address"], old["treasury"])
            self.assertNotEqual(truth["values"]["gold"]["address"], old["gold"])
            self.assertEqual(p.read_value(t.address("treasury"), ValueType.F64), 777.25)
            for name in ("treasury", "gold"):
                mod, rva, offs = t.chain(name)
                self.assertEqual(p.follow_chain(p.module(mod).base + rva, offs), t.address(name))

    def test_heap_addresses_differ_per_run(self):
        with helpers.TargetProcess(unique_name=True) as a, helpers.TargetProcess(unique_name=True) as b:
            self.assertNotEqual(a.pid, b.pid)
            self.assertNotEqual(a.address("treasury") - a.module_base, b.address("treasury") - b.module_base)
            self.assertEqual(a.chain("treasury")[1:], b.chain("treasury")[1:])   # stable path

    def test_variant_2_layout_differs(self):
        with helpers.TargetProcess(variant=2, unique_name=True) as t:
            self.assertEqual(t.truth["variant"], 2)
            self.assertEqual(t.get("treasury"), 12345.5)
            self.assertEqual(t.truth["offsets"]["Country.treasury"], 32)
            with Process.open(t.pid) as p:
                self.assertEqual(p.read_value(t.address("treasury"), ValueType.F64), 12345.5)


if __name__ == "__main__":
    unittest.main()
