"""Tests of paradox_re.process against the test target (never against any other process)."""
import ctypes
import os
import unittest

import helpers
from paradox_re import winapi as w
from paradox_re.process import MemoryAccessError, Process, ProcessError, find_pids, list_processes
from paradox_re.types import ValueType


class ProcessTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.target = helpers.TargetProcess(unique_name=True).start()
        cls.proc = Process.open(cls.target.pid)

    @classmethod
    def tearDownClass(cls):
        cls.proc.close()
        cls.target.stop()

    def test_open_by_pid_and_unique_name(self):
        name = os.path.basename(self.target.exe_path)
        self.assertEqual(find_pids(name), [self.target.pid])
        self.assertIn(self.target.pid, [p.pid for p in list_processes()])
        with Process.open(name) as p:
            self.assertEqual(p.pid, self.target.pid)
            self.assertEqual(p.name.lower(), name.lower())
        with Process.open(str(self.target.pid)) as p:
            self.assertEqual(p.pid, self.target.pid)

    def test_least_privilege_and_close(self):
        p = Process(self.target.pid)
        self.assertFalse(p.writable)
        with self.assertRaises(ProcessError):
            p.write(self.target.address("gold"), b"\0\0\0\0")
        p.close()
        with self.assertRaises(ProcessError):
            _ = p.handle
        with Process(self.target.pid) as p2:
            self.assertTrue(p2.is_running())
        self.assertIsNone(p2._handle)

    def test_missing_process(self):
        with self.assertRaises(ProcessError):
            Process.open("pre_no_such_process_%d.exe" % os.getpid())

    def test_deny_list(self):
        old = os.environ["PARADOX_RE_DENY"]
        os.environ["PARADOX_RE_DENY"] = old + ";" + os.path.basename(self.target.exe_path)
        try:
            with self.assertRaises(ProcessError):
                Process.open(self.target.pid)
        finally:
            os.environ["PARADOX_RE_DENY"] = old
        self.assertIn("supremeruler2030.exe", old.lower())

    def test_modules(self):
        mods = self.proc.modules()
        self.assertEqual(mods, sorted(mods, key=lambda m: m.base))
        main = self.proc.main_module
        self.assertEqual(main.name, self.target.module_name)
        self.assertEqual(main.base, self.target.module_base)
        self.assertEqual(main.size, self.target.truth["module_size"])
        self.assertTrue(os.path.samefile(main.path, self.target.exe_path))
        self.assertIsNotNone(self.proc.module("kernel32.dll"))
        self.assertIsNotNone(self.proc.module("KERNEL32"))
        self.assertIs(self.proc.module_at(main.base + 0x1000), main)
        self.assertEqual(self.proc.symbolize(main.base + 0x10), "%s+0x10" % main.name)

    def test_regions(self):
        regions = list(self.proc.regions())
        self.assertTrue(regions)
        prev_end = 0
        for r in regions:
            self.assertEqual(r.state, w.MEM_COMMIT)
            self.assertTrue(r.readable)
            self.assertGreaterEqual(r.base, prev_end)
            prev_end = r.end
        heap = self.target.address("treasury")
        hits = [r for r in regions if r.contains(heap)]
        self.assertEqual(len(hits), 1)
        self.assertTrue(hits[0].writable and hits[0].is_private)
        self.assertEqual(hits[0].protection, "rw-")
        main = self.proc.main_module
        code = [r for r in self.proc.regions(main.base, main.end, executable=True)]
        self.assertTrue(code and all(r.is_image and main.contains(r.base) for r in code))
        rw = list(self.proc.regions(writable=True, types=[w.MEM_PRIVATE]))
        self.assertTrue(all(r.writable and r.is_private for r in rw))
        clipped = list(self.proc.regions(main.base + 0x10, main.base + 0x20))
        self.assertEqual([(r.base, r.size) for r in clipped], [(main.base + 0x10, 0x10)])

    def test_read_ground_truth_values(self):
        truth = self.target.reload_truth()
        for name, info in truth["values"].items():
            vt = ValueType.parse_name(info["type"])
            got = self.proc.read_value(info["address"], vt)
            if vt.is_float:
                self.assertAlmostEqual(got, info["value"], places=5, msg=name)
            else:
                self.assertEqual(got, info["value"], name)

    def test_read_helpers_and_failures(self):
        main = self.proc.main_module
        self.assertEqual(self.proc.read(main.base, 2), b"MZ")
        self.assertEqual(self.proc.read_cstring(main.base, 2), "MZ")
        self.assertIsNone(self.proc.try_read(0x10, 8))
        self.assertIsNone(self.proc.try_read_value(0x10, ValueType.U32))
        with self.assertRaises(MemoryAccessError):
            self.proc.read(0x10, 8)
        buf = (ctypes.c_ubyte * 16)()
        self.assertEqual(self.proc.read_into(main.base, buf, 2, offset=4), 2)
        self.assertEqual(bytes(buf[4:6]), b"MZ")
        game = self.target.truth["objects"]["game"]
        g_game = self.target.truth["globals"]["g_game"]["address"]
        self.assertEqual(self.proc.read_ptr(g_game), game)
        self.assertEqual(self.proc.read_u32(game), 0x454D4147)   # Game.magic "GAME"
        vals = self.proc.read_values(self.target.address("gold"), ValueType.I32, 1)
        self.assertEqual(len(vals), 1)

    def test_pointer_chains_and_expressions(self):
        for name in self.target.value_names():
            mod, rva, offs = self.target.chain(name)
            base = self.proc.module(mod).base + rva
            self.assertEqual(self.proc.follow_chain(base, offs), self.target.address(name), name)
        mod, rva, offs = self.target.chain("treasury")
        expr = "[[[%s+0x%X]+0x%X]+0x%X]+0x%X" % (mod, rva, offs[0], offs[1], offs[2])
        self.assertEqual(self.proc.eval_address(expr), self.target.address("treasury"))
        self.assertEqual(self.proc.eval_address("0x%X" % self.target.address("gold")), self.target.address("gold"))
        self.assertEqual(self.proc.eval_address(mod), self.target.module_base)
        self.assertIsNone(self.proc.follow_chain(0x10, [0, 8]))
        with self.assertRaises(ProcessError):
            self.proc.eval_address("[0x10]+4")
        with self.assertRaises(ProcessError):
            self.proc.eval_address("no_such_module.dll+4")

    def test_write_value(self):
        addr = self.target.address("gold")
        with Process.open(self.target.pid, write=True) as p:
            p.write_value(addr, ValueType.I32, 123456)
            self.assertEqual(p.read_value(addr, ValueType.I32), 123456)
        self.assertEqual(self.target.get("gold"), 123456)
        self.target.add("gold", 4)
        self.assertEqual(self.proc.read_i32(addr), 123460)

    def test_threads(self):
        self.assertGreaterEqual(len(self.proc.threads()), 2)   # main + auto ticker


if __name__ == "__main__":
    unittest.main()
