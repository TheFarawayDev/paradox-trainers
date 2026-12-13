"""Regression tests for defects found in the QA review (one test class per defect area).

Every process opened here is a test target launched by this module (helpers.TargetProcess) or a
Paradox RE command line started by it; nothing else is touched.
"""
import contextlib
import io
import os
import shutil
import subprocess
import sys
import time
import unittest
import uuid

import helpers
from paradox_re import cli, pointers, scan
from paradox_re.pe import PEImage
from paradox_re.pointers import PointerPath
from paradox_re.process import Process, ProcessError
from paradox_re.sigmaker import SigMakerError, make_for_function, verify_file
from paradox_re.sigsfile import SigEntry, SigsFile
from paradox_re.types import ValueType, ValueTypeError
from paradox_re.updater import UpdaterError, refind_file
from paradox_re.util import ParadoxError
from paradox_re.wizard import WizardError, run_wizard

WORK = os.path.join(helpers.WORK_DIR, "qa", "run-%d-%s" % (os.getpid(), uuid.uuid4().hex[:6]))
CREATE_NEW_CONSOLE = 0x00000010
CREATE_NO_WINDOW = 0x08000000


def setUpModule():
    os.makedirs(WORK, exist_ok=True)


def tearDownModule():
    shutil.rmtree(WORK, ignore_errors=True)


def run_cli(*argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        try:
            rc = cli.main(list(argv))
        except ParadoxError as e:
            err.write("error: %s\n" % e)
            rc = 1
    return rc, out.getvalue(), err.getvalue()


def _read(path: str) -> bytes:
    with open(path, "rb") as f:
        return f.read()


def cli_env() -> dict:
    env = dict(os.environ)
    env["PYTHONPATH"] = helpers.TOOL_ROOT + os.pathsep + env.get("PYTHONPATH", "")
    for k in ("PARADOX_RE_PROFILE", "PARADOX_RE_PROCESS", "PYTHONIOENCODING", "PYTHONUTF8"):
        env.pop(k, None)
    return env


# ------------------------------------------------------------------ value parsing
class ValueParsingTests(unittest.TestCase):
    def test_float_overflow_is_rejected(self):
        # float("1e400") silently becomes inf; writing that to a game value is never intended
        with self.assertRaises(ValueTypeError):
            ValueType.F64.parse("1e400")
        with self.assertRaises(ValueTypeError):
            ValueType.F32.parse("-1e400")
        self.assertEqual(ValueType.F64.parse("inf"), float("inf"))
        self.assertEqual(ValueType.F64.parse("1e300"), 1e300)


# ------------------------------------------------------------------ sigs.ini handling
class SigsFileTests(unittest.TestCase):
    def test_entry_problems_are_warnings(self):
        sf = SigsFile.parse("[a]\npattern = 90\nkind = bogus\nrva = 12abc\nrequired = maybe\n")
        joined = "\n".join(sf.warnings)
        for word in ("unknown kind", "bad rva", "bad boolean"):
            self.assertIn(word, joined)

    def test_empty_value_layout_matches_the_trainer(self):
        sf = SigsFile.create([])
        sf.add(SigEntry("x", pattern="90 90"))
        self.assertIn("resolve  =", sf.lines())          # SaveFile in sigs.cpp: no trailing space
        self.assertNotIn("resolve  = ", sf.lines())

    def test_verify_rejects_unknown_names(self):
        sf = SigsFile.parse("[a]\npattern = 48 8B 05 ? ? ? ?\nresolve = +3 rip4\n")
        img = PEImage.from_file(helpers.TARGET_EXE)
        with self.assertRaises(SigMakerError):
            verify_file(sf, img, ["a", "typo"])
        with self.assertRaises(UpdaterError):
            refind_file(sf, img, img, ["typo"])


# ------------------------------------------------------------------ update: removed functions
class RemovedFunctionUpdateTests(unittest.TestCase):
    """A function removed by a patch must not be 'repaired' onto its most similar sibling."""

    def test_repair_onto_another_entry_is_rejected(self):
        helpers.build_target()
        old = PEImage.from_file(helpers.TARGET_EXE)
        funcs = dict(old.functions())
        truth_rva = {"apply_add": 0x1590, "apply_set": 0x16D0}
        for name, rva in truth_rva.items():
            self.assertIn(rva, funcs, "target layout changed: %s" % name)
        sf = SigsFile.create([])
        for name, rva in truth_rva.items():
            cand = next(c for c in make_for_function(old, rva) if c.target == "code")
            sf.add(SigEntry(name, pattern=cand.pattern, resolve=cand.resolve))
        kept_pattern = sf["apply_add"].pattern
        # the "new build": apply_add is gone (its bytes become int3 padding)
        with open(helpers.TARGET_EXE, "rb") as f:
            raw = bytearray(f.read())
        b = truth_rva["apply_add"]
        off = old.rva_to_offset(b)
        raw[off:off + (funcs[b] - b)] = b"\xCC" * (funcs[b] - b)
        new_path = os.path.join(WORK, "target_removed.exe")
        with open(new_path, "wb") as f:
            f.write(raw)
        results = {r.name: r for r in refind_file(sf, old, PEImage.from_file(new_path))}
        self.assertEqual(results["apply_set"].label, "ok")
        self.assertEqual(results["apply_add"].label, "FAILED", results["apply_add"].notes)
        self.assertEqual(sf["apply_add"].pattern, kept_pattern)


# ------------------------------------------------------------------ address expressions
class DashedModuleNameTests(unittest.TestCase):
    """Unreal Engine games are named like 'Game-Win64-Shipping.exe'."""

    def test_pointer_path_round_trip(self):
        for text in ("[[[Game-Win64-Shipping.exe+0x34E30]+0x8]+0x10]+0x88",
                     "Game-Win64-Shipping.exe+0x34E30 -> +0x8 -> -0x10",
                     "[[target.exe+0x34E30]+0x8]-0x10"):
            p = PointerPath.parse(text)
            self.assertEqual(PointerPath.parse(p.expression()), p)
            self.assertEqual(PointerPath.parse(p.text()), p)
        p = PointerPath.parse("[[Game-Win64-Shipping.exe+0x10]+0x8]-0x4")
        self.assertEqual((p.module, p.base_rva, p.offsets), ("Game-Win64-Shipping.exe", 0x10, (8, -4)))

    def test_eval_address_with_dashed_module(self):
        with helpers.TargetProcess(exe_name="My-Game-Win64-Shipping.exe") as t:
            mod, rva, offs = t.chain("treasury")
            with Process(t.pid) as p:
                base = p.main_module.base
                self.assertEqual(p.eval_address("My-Game-Win64-Shipping.exe+0x%X" % rva), base + rva)
                self.assertEqual(p.eval_address("my-game-win64-shipping + 0x%X" % rva), base + rva)
                expr = "[[[My-Game-Win64-Shipping.exe+0x%X]+0x%X]+0x%X]+0x%X" % (rva, *offs)
                self.assertEqual(p.eval_address(expr), t.address("treasury"))
                self.assertEqual(p.eval_address("0x10 - 0x8"), 8)
                with self.assertRaises(ProcessError):
                    p.eval_address("My-Game+1")


# ------------------------------------------------------------------ target exits / other runs
class TargetExitTests(unittest.TestCase):
    def test_pointer_map_detects_exit(self):
        for native in (True, False):
            with helpers.TargetProcess(unique_name=True) as t, Process(t.pid) as p:
                def progress(*_a):
                    if t.running:
                        t.popen.kill()
                        t.popen.wait()
                with self.assertRaises(ProcessError):
                    pointers.build_pointer_map(p, progress, use_native=native, chunk_size=4096)

    def test_rescan_never_writes_an_empty_path_list(self):
        with helpers.TargetProcess() as t:
            mod, rva, offs = t.chain("gold")
            path = os.path.join(WORK, "gold.ptrs.json")
            pointers.save_paths(path, [PointerPath(mod, rva, tuple(offs))], {"type": "i32"})
            before = _read(path)
            rc, out, err = run_cli("pointers", "rescan", "-p", str(t.pid), path, "-v", "123456789",
                                   "-o", path)
            self.assertIn("was not written", err)
            self.assertEqual(_read(path), before)

    def test_next_scan_refuses_another_process_run(self):
        sess = os.path.join(WORK, "sess-other-run")
        with helpers.TargetProcess() as t1, helpers.TargetProcess() as t2:
            rc, out, err = run_cli("scan", "first", "-p", str(t1.pid), "-s", sess, "f64", "12345.5")
            self.assertEqual(rc, 0, err)
            rc, out, err = run_cli("scan", "next", "-p", str(t2.pid), "-s", sess, "12345.5")
            self.assertEqual(rc, 1)
            self.assertIn("not in", err)
            rc, out, err = run_cli("scan", "set", "-p", str(t2.pid), "-s", sess, "1", "--all")
            self.assertEqual(rc, 1)
            self.assertEqual(t2.get("treasury"), 12345.5)


# ------------------------------------------------------------------ the find wizard
class WizardSafetyTests(unittest.TestCase):
    def test_interrupted_confirm_restores_the_value(self):
        with helpers.TargetProcess() as t:
            seen = {}

            def hook(event, info):
                if event == "change":
                    t.tick()
                elif event == "confirm":
                    seen["test"] = t.get("treasury")
                    raise KeyboardInterrupt
                seen["before"] = t.get("treasury")
                return None
            start = seen["before"] = t.get("treasury")
            answers = {"process": t.pid, "name": "treasury", "type": "f64", "value": repr(start),
                       "rounds": [repr(start + 25.0), "increased", "+25"], "max_candidates": 1,
                       "confirm": {"value": "54321.25"}, "sigs": os.path.join(WORK, "wiz.ini")}
            with self.assertRaises(KeyboardInterrupt):
                run_wizard(answers, hook=hook, out=io.StringIO())
            self.assertEqual(seen.get("test"), 54321.25)
            self.assertEqual(t.get("treasury"), seen["before"])

    def test_scripted_run_does_not_guess_among_candidates(self):
        with helpers.TargetProcess() as t:
            answers = {"process": t.pid, "name": "n", "type": "i32", "value": "0",
                       "rounds": [], "max_candidates": 1, "confirm": False,
                       "sigs": os.path.join(WORK, "wiz2.ini")}
            with self.assertRaises(WizardError) as cm:
                run_wizard(answers, out=io.StringIO())
            self.assertIn("candidates are left", str(cm.exception))


# ------------------------------------------------------------------ command line plumbing
class CommandLineTests(unittest.TestCase):
    def test_unencodable_paths_do_not_crash_redirected_output(self):
        d = os.path.join(WORK, "uni Ω 日本")
        os.makedirs(d, exist_ok=True)
        exe = os.path.join(d, "tΩ.exe")
        shutil.copyfile(helpers.TARGET_EXE, exe)
        r = subprocess.run([sys.executable, "-P", "-m", "paradox_re", "pe", exe], cwd=helpers.TOOL_ROOT,
                           env=cli_env(), capture_output=True, creationflags=CREATE_NO_WINDOW)
        self.assertEqual(r.returncode, 0, r.stderr.decode("ascii", "replace"))
        self.assertIn(b"\\u03a9", r.stdout)
        self.assertNotIn(b"Traceback", r.stderr)

    def test_file_errors_are_one_line(self):
        r = subprocess.run([sys.executable, "-P", "-m", "paradox_re", "sig", "make", "0x1FF3", "-i",
                            helpers.TARGET_EXE, "--add", os.path.join(WORK, "no", "such", "dir", "x.ini")],
                           cwd=helpers.TOOL_ROOT, env=cli_env(), capture_output=True, text=True,
                           creationflags=CREATE_NO_WINDOW)
        self.assertEqual(r.returncode, 1)
        self.assertNotIn("Traceback", r.stderr)
        self.assertIn("error:", r.stderr)


# ------------------------------------------------------------------ access: console events
class AccessConsoleEventTests(unittest.TestCase):
    """Ctrl+Break and closing the console used to end Python at once, leaving the hardware
    breakpoints in the target, which then crashed at its next write of the value."""

    def _trace_and_send(self, event: str) -> tuple:
        with helpers.TargetProcess(unique_name=True) as t:
            t.auto(5)
            out_path = os.path.join(WORK, "access-%s.txt" % event)
            si = subprocess.STARTUPINFO()
            si.dwFlags |= subprocess.STARTF_USESHOWWINDOW
            si.wShowWindow = 0
            with open(out_path, "w") as out:
                p = subprocess.Popen([sys.executable, "-P", "-m", "paradox_re", "access", "-p", str(t.pid),
                                      "0x%X" % t.address("treasury"), "-t", "f64", "-d", "0", "-n", "100000000",
                                      "--limit", "1", "--no-save"],
                                     cwd=helpers.TOOL_ROOT, env=cli_env(), stdout=out, stderr=subprocess.STDOUT,
                                     creationflags=CREATE_NEW_CONSOLE, startupinfo=si)
                try:
                    deadline = time.time() + 20
                    while time.time() < deadline and b"found" not in _read(out_path):
                        time.sleep(0.2)
                    if event == "break":
                        action = "k.SetConsoleCtrlHandler(None,True);r=k.GenerateConsoleCtrlEvent(1,0)"
                    else:
                        action = "r=ctypes.windll.user32.PostMessageW(k.GetConsoleWindow(),0x10,0,0)"
                    sender = ("import ctypes,sys;k=ctypes.windll.kernel32;k.FreeConsole();"
                              "ok=k.AttachConsole(%d);%s;sys.exit(0 if ok and r else 3)" % (p.pid, action))
                    subprocess.run([sys.executable, "-c", sender], creationflags=CREATE_NO_WINDOW, timeout=30)
                    p.wait(timeout=30)
                finally:
                    if p.poll() is None:
                        p.kill()
                        p.wait()
            time.sleep(1.5)          # the target keeps writing the value: a stale breakpoint kills it
            alive = t.running
            ticks = t.get("ticks") if alive else None
            return alive, ticks, _read(out_path).decode("ascii", "replace")

    def test_ctrl_break_leaves_target_running(self):
        alive, ticks, text = self._trace_and_send("break")
        self.assertTrue(alive, text)
        self.assertIn("stopped: interrupted", text)
        self.assertGreater(ticks, 0)

    def test_console_close_leaves_target_running(self):
        alive, ticks, text = self._trace_and_send("close")
        self.assertTrue(alive, text)


if __name__ == "__main__":
    unittest.main()
