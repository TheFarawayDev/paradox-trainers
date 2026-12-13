"""Tests of the native accelerator loader, util helpers and the command line dispatcher."""
import os
import random
import subprocess
import sys
import unittest

import helpers
from paradox_re import native, util
from paradox_re.sigdsl import Pattern


def run_cli(*args, env_extra=None):
    env = dict(os.environ)
    env["PYTHONPATH"] = helpers.TOOL_ROOT
    env.update(env_extra or {})
    return subprocess.run([sys.executable, "-P", "-m", "paradox_re", *args], capture_output=True, text=True,
                          env=env, cwd=helpers.TOOL_ROOT, timeout=120,
                          creationflags=helpers.CREATE_NO_WINDOW)


class NativeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        helpers.build_native()

    def test_loaded(self):
        if os.environ.get(native.NO_NATIVE_ENV, "").strip() not in ("", "0"):
            self.skipTest("native disabled by %s" % native.NO_NATIVE_ENV)
        self.assertTrue(native.available(), native.error())
        self.assertEqual(native.error(), "")
        self.assertIn("pre_native abi %d" % native.ABI_VERSION, native.info())
        self.assertIsNone(native.bind("pre_no_such_export", None, []))

    def test_find_pattern_matches_python(self):
        if not native.available():
            self.skipTest("native accelerator not available")
        rng = random.Random(1234)
        data = bytes(rng.randrange(4) for _ in range(20000))
        for text in ("01 02", "00 ? 03", "03 03 03", "? 01 ? 02 ? 03"):
            pat = Pattern(text)
            p, m = pat.bytes_and_mask()
            expect = pat._find_all_py(data, 0, len(data), None)
            self.assertEqual(native.find_pattern(data, p, m), expect, text)
            self.assertEqual(native.find_pattern(data, p, m, 100, 5000, 7),
                             [i for i in expect if 100 <= i <= 5000 - len(pat)][:7], text)

    def test_disabled_by_environment(self):
        r = subprocess.run([sys.executable, "-P", "-c",
                            "import sys; sys.path.insert(0, sys.argv[1]); from paradox_re import native; "
                            "print(native.available(), native.error())", helpers.TOOL_ROOT],
                           capture_output=True, text=True, timeout=60,
                           env=dict(os.environ, **{native.NO_NATIVE_ENV: "1"}))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue(r.stdout.startswith("False disabled by"), r.stdout)


class UtilTests(unittest.TestCase):
    def test_numbers(self):
        self.assertEqual(util.parse_int("0x10"), 16)
        self.assertEqual(util.parse_int("-1_000"), -1000)
        self.assertEqual(util.parse_hex("00007ff6`12340000"), 0x7FF612340000)
        self.assertEqual(util.parse_hex("0x1A"), 0x1A)
        with self.assertRaises(ValueError):
            util.parse_hex("xyz")
        self.assertEqual(util.fmt_hex(255), "0xFF")
        self.assertEqual(util.fmt_hex(-16, 4), "-0x0010")
        self.assertEqual(util.fmt_addr(0x1234), "0x000000001234")
        self.assertEqual(util.fmt_size(1536), "1.5 KiB")
        self.assertEqual(util.bytes_to_hex(b"\x48\x8b"), "48 8B")

    def test_table(self):
        out = util.format_table(["NAME", "VALUE"], [("a", 1), ("longer", 12345), ("b", None)], align="lr")
        self.assertEqual(out.split("\n"), ["NAME    VALUE",
                                           "------  -----",
                                           "a           1",
                                           "longer  12345",
                                           "b"])
        with self.assertRaises(ValueError):
            util.format_table(["A", "B"], [("only one",)])

    def test_hexdump(self):
        self.assertEqual(util.hexdump(b"AB\x00", 0x10),
                         "0x000000000010  " + "41 42 00".ljust(47) + "  AB.")


class CliTests(unittest.TestCase):
    def test_version_and_help(self):
        r = run_cli("--version")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue(r.stdout.startswith("paradox-re "))
        r = run_cli("--help")
        self.assertEqual(r.returncode, 0, r.stderr)
        for cmd in ("ps", "modules", "regions", "read", "write", "pe", "sigs", "doctor"):
            self.assertIn(cmd, r.stdout)

    def test_doctor(self):
        r = run_cli("doctor")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("native", r.stdout)
        self.assertTrue(all(ord(c) < 128 for c in r.stdout))

    def test_read_write_against_target(self):
        with helpers.TargetProcess(unique_name=True) as t:
            mod, rva, offs = t.chain("treasury")
            expr = "[[[%s+0x%X]+0x%X]+0x%X]+0x%X" % (mod, rva, *offs)
            r = run_cli("read", "-p", str(t.pid), expr, "f64")
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn("12345.5", r.stdout)
            r = run_cli("write", "-p", str(t.pid), "0x%X" % t.address("gold"), "i32", "4242")
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(t.get("gold"), 4242)
            r = run_cli("modules", "-p", str(t.pid), os.path.basename(t.exe_path))
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn("0x%012X" % t.module_base, r.stdout)

    def test_bad_target_is_an_error(self):
        r = run_cli("modules", "-p", "pre_no_such_process.exe")
        self.assertEqual(r.returncode, 1)
        self.assertTrue(r.stderr.startswith("error: "), r.stderr)


if __name__ == "__main__":
    unittest.main()
