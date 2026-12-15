"""End-to-end tests: the find wizard, the update workflow and the integrated command line.

FindWizardE2E launches one test target and runs the find wizard twice against it, the way a team
member would use it, but without prompts:

  * treasury (f64) through the Python API; a hook plays the part of the player (tick the game,
    look at the test value, make the game use the value);
  * population (type "auto") through the real command line, 'find --answers FILE --sync', driven
    by its "ACTION <event>" lines, appending to the same sigs.ini (shared entries are reused).

The produced sigs.ini entries are resolved against target.exe on disk with the trainer's resolver
(sigdsl.resolve_entry) and compared with the target's ground truth, then carried over to the
simulated update target_v2.exe with the 'update' command. UpdateGameE2E runs 'update' on the real
game executable against itself (read only). Only targets launched here are ever opened.
"""
import contextlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import unittest
import uuid

import helpers
from paradox_re import cli, profiles
from paradox_re.pe import PEImage
from paradox_re.sigdsl import STATUS_OK, resolve_entry
from paradox_re.sigsfile import SigsFile
from paradox_re.wizard import WizardError, parse_round, run_wizard, slice_register

WORK = os.path.join(helpers.WORK_DIR, "e2e", "run-%d-%s" % (os.getpid(), uuid.uuid4().hex[:6]))
GAME_V1348_TIMESTAMP = 0x6B09C8BC
SHIPPED_SIGS = os.path.join(helpers.TESTS_DIR, "data", "sr2030_sigs.ini")
NAMES = {"root": "g_game", "links": ["game_off_world", "world_off_countries"]}


def read_text(path: str) -> str:
    with open(path, encoding="utf-8") as f:
        return f.read()


def run_cli(*argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = cli.main(list(argv))
    return rc, out.getvalue(), err.getvalue()


def cli_env() -> dict:
    env = dict(os.environ)
    env["PYTHONPATH"] = helpers.TOOL_ROOT + os.pathsep + env.get("PYTHONPATH", "")
    env.pop("PARADOX_RE_PROFILE", None)
    env.pop("PARADOX_RE_PROCESS", None)
    return env


def resolve(sigs_path: str, exe: str, name: str):
    sf = SigsFile.load(sigs_path)
    e = sf.get(name)
    if e is None:
        raise AssertionError("%s has no [%s] (has %s)" % (sigs_path, name, ", ".join(sf.names())))
    return resolve_entry(e, PEImage.from_file(exe))


def drive_cli_wizard(t, answers_path: str, value_name: str, timeout: float = 120.0):
    """Run 'find --answers ... --sync' in a child process and act in the game when it says so."""
    cmd = [sys.executable, "-P", "-m", "paradox_re", "find", "--answers", answers_path, "--sync", "--no-save"]
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, bufsize=1, env=cli_env(), cwd=helpers.TOOL_ROOT,
                            creationflags=helpers.CREATE_NO_WINDOW)
    killer = threading.Timer(timeout, proc.kill)
    killer.start()
    lines, events = [], []
    try:
        for line in proc.stdout:
            line = line.rstrip("\r\n")
            lines.append(line)
            if not line.startswith("ACTION "):
                continue
            _, event, payload = line.split(" ", 2)
            info = json.loads(payload)
            events.append(event)
            reply = ""
            if event == "change":
                t.tick()
            elif event == "confirm":
                reply = "yes" if str(t.get(value_name)) == str(int(info["value"])) else "no"
            elif event == "use":
                t.auto(20)
            elif event == "used":
                t.auto(0)
            proc.stdin.write(reply + "\n")
            proc.stdin.flush()
        rc = proc.wait(timeout=30)
    finally:
        killer.cancel()
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        for s in (proc.stdin, proc.stdout):
            try:
                s.close()
            except OSError:
                pass
        try:
            t.auto(0)
        except Exception:
            pass
    return rc, "\n".join(lines), events


def tearDownModule():
    shutil.rmtree(WORK, ignore_errors=True)
    try:
        os.rmdir(os.path.dirname(WORK))     # .work/e2e, when no other run uses it
    except OSError:
        pass


# ====================================================================== find wizard
class FindWizardE2E(unittest.TestCase):
    """treasury (API + hook) and population (CLI + sync) into one sigs.ini."""

    @classmethod
    def setUpClass(cls):
        helpers.build_target()
        os.makedirs(WORK, exist_ok=True)
        cls.sigs = os.path.join(WORK, "sigs.ini")
        cls.report = os.path.join(WORK, "population.json")
        cls.events = []
        with helpers.TargetProcess() as t:
            cls.truth = json.loads(json.dumps(t.truth))
            cls.pid = t.pid
            cls.treasury_addr = t.address("treasury")
            cls.treasury_chain = t.chain("treasury")
            cls.population_chain = t.chain("population")

            def hook(event, info):
                cls.events.append(event)
                if event == "change":
                    t.tick()
                elif event == "confirm":
                    return t.get("treasury") == float(info["value"])
                elif event == "use":
                    t.auto(20)
                elif event == "used":
                    t.auto(0)
                return None

            start = t.get("treasury")
            answers = {
                "process": t.pid, "name": "treasury", "object": "country", "type": "f64",
                "value": repr(start), "max_candidates": 1,
                "rounds": [repr(start + 25.0), "increased", "+25"],
                "confirm": {"value": "54321.25", "accept": True, "restore": True},
                "trace": {"duration": 10, "max_hits": 30}, "names": NAMES, "group": "Economy",
                "sigs": cls.sigs,
            }
            out = io.StringIO()
            cls.treasury = run_wizard(answers, hook=hook, out=out)
            cls.treasury_text = out.getvalue()
            cls.treasury_after = t.get("treasury")

            pop = t.get("population")
            answers = {
                "process": t.pid, "name": "population", "object": "country", "type": "auto",
                "value": str(pop), "rounds": ["+3", "increased"],
                "confirm": {"value": str(pop + 1000)},
                "trace": {"duration": 10, "max_hits": 30}, "names": NAMES, "group": "Economy",
                "sigs": cls.sigs, "report": cls.report,
            }
            apath = os.path.join(WORK, "population.answers.json")
            with open(apath, "w", encoding="utf-8") as f:
                json.dump(answers, f)
            cls.pop_rc, cls.pop_text, cls.pop_events = drive_cli_wizard(t, apath, "population")
            cls.population_after = t.get("population")
            cls.population_before = pop

    def test_treasury_wizard_result(self):
        r = self.treasury
        self.assertTrue(r.ok, self.treasury_text)
        self.assertTrue(r.written)
        self.assertEqual(r.address, self.treasury_addr)
        self.assertEqual(r.vtype.short, "f64")
        self.assertEqual(r.location.source, "code")          # global found from the code (rip xref)
        self.assertTrue(r.location.verified)
        mod, base_rva, offsets = self.treasury_chain
        p = r.pointer_path
        self.assertEqual((p.module.lower(), p.base_rva, list(p.offsets)), (mod.lower(), base_rva, offsets))
        self.assertIn("confirm", self.events)
        self.assertIn("use", self.events)
        self.assertEqual([e.state for e in r.entries], ["added"] * 4)
        self.assertNotEqual(self.treasury_after, 54321.25, "the test value was not restored")

    def test_treasury_entries_resolve_to_truth(self):
        exe = helpers.TARGET_EXE
        off = self.truth["offsets"]
        want = {"g_game": self.truth["globals"]["g_game"]["rva"], "game_off_world": off["Game.world"],
                "world_off_countries": off["World.countries"], "country_off_treasury": off["Country.treasury"]}
        for name, value in want.items():
            res = resolve(self.sigs, exe, name)
            self.assertEqual(res.status, STATUS_OK, "%s: %s %s" % (name, res.status, res.error))
            self.assertEqual(res.matches, 1, name)
            self.assertEqual(res.result, value, name)
        sf = SigsFile.load(self.sigs)
        self.assertEqual(sf["country_off_treasury"].kind, "value")
        self.assertEqual(sf["g_game"].kind, "address")
        self.assertEqual(sf["g_game"].rva, 0, "pattern entries must not carry an rva")
        text = read_text(self.sigs)
        self.assertIn("; treasury (f64) - added by paradox-re find", text)
        self.assertTrue(text.isascii())

    def test_population_cli_wizard(self):
        self.assertEqual(self.pop_rc, 0, self.pop_text)
        for event in ("confirm", "use", "used", "done"):
            self.assertIn(event, self.pop_events, self.pop_text)
        self.assertNotIn("Traceback", self.pop_text)
        rep = json.loads(read_text(self.report))
        self.assertTrue(rep["ok"])
        self.assertEqual(rep["type"], "i32")                   # "auto" picked the right type
        states = {e["name"]: e["state"] for e in rep["entries"]}
        self.assertEqual(states, {"g_game": "reused", "game_off_world": "reused",
                                  "world_off_countries": "reused", "country_off_population": "added"})
        mod, base_rva, offsets = self.population_chain
        self.assertEqual(rep["pointer_path"], "%s+0x%X -> %s" % (mod, base_rva, " -> ".join(
            "+0x%X" % o for o in offsets)))
        self.assertGreaterEqual(self.population_after, self.population_before, "test value not restored")

    def test_population_entry_resolves_and_no_duplicates(self):
        res = resolve(self.sigs, helpers.TARGET_EXE, "country_off_population")
        self.assertEqual((res.status, res.matches), (STATUS_OK, 1), res.error)
        self.assertEqual(res.result, self.truth["offsets"]["Country.population"])
        sf = SigsFile.load(self.sigs)
        self.assertEqual(sorted(n.lower() for n in sf.names()),
                         sorted(["g_game", "game_off_world", "world_off_countries", "country_off_treasury",
                                 "country_off_population"]))
        text = read_text(self.sigs)
        self.assertEqual(len(re.findall(r"(?m)^\[g_game\]$", text)), 1)
        self.assertIn("; population (i32) - added by paradox-re find", text)

    def test_cli_verify_and_update_to_v2(self):
        rc, text, _ = run_cli("sig", "verify", self.sigs, "-i", helpers.TARGET_EXE)
        self.assertEqual(rc, 0, text)
        self.assertIn("5 entries, 5 ok, 0 failed", text)
        # the game update workflow on the wizard's own entries: target.exe -> target_v2.exe
        out = os.path.join(WORK, "sigs.v2.ini")
        rc, text, _ = run_cli("update", helpers.TARGET_EXE, helpers.TARGET_V2_EXE, self.sigs, "-o", out,
                              "--build", "v2")
        self.assertEqual(rc, 0, text)
        self.assertTrue(os.path.isfile(os.path.splitext(out)[0] + ".report.txt"))
        with helpers.TargetProcess(variant=2) as t2:
            truth2 = t2.truth
        off = truth2["offsets"]
        want = {"g_game": truth2["globals"]["g_game"]["rva"], "game_off_world": off["Game.world"],
                "world_off_countries": off["World.countries"], "country_off_treasury": off["Country.treasury"],
                "country_off_population": off["Country.population"]}
        self.assertEqual(off["Country.treasury"], 32)
        for name, value in want.items():
            res = resolve(out, helpers.TARGET_V2_EXE, name)
            self.assertEqual((res.status, res.result), (STATUS_OK, value), "%s: %s" % (name, res.error))


# ====================================================================== pointer-scan fallback
class PointerFallbackE2E(unittest.TestCase):
    def test_gold_via_pointer_scan(self):
        """method 'pointers': the object is found by a pointer scan filtered by the live base register,
        pointer links by tracing their reads; every entry still verifies and the path is live."""
        os.makedirs(WORK, exist_ok=True)
        sigs = os.path.join(WORK, "fallback.ini")
        with helpers.TargetProcess() as t:
            def hook(event, info):
                if event == "change":
                    t.tick()
                elif event == "use":
                    t.auto(20)
                elif event == "used":
                    t.auto(0)
            answers = {"process": t.pid, "name": "gold", "object": "inventory", "type": "i32",
                       "value": str(t.get("gold")), "rounds": ["+1", "+1"], "method": "pointers",
                       "trace": {"duration": 10, "max_hits": 30, "link_duration": 2},
                       "pointers": {"max_depth": 4, "max_offset": "0x400"}, "sigs": sigs}
            out = io.StringIO()
            r = run_wizard(answers, hook=hook, out=out)
            text = out.getvalue()
            self.assertTrue(r.ok, text)
            self.assertEqual(r.location.source, "pointer scan")
            self.assertEqual(r.location.field_offset, t.truth["offsets"]["Inventory.gold"])
            from paradox_re.process import Process
            with Process.open(t.pid) as p:
                self.assertEqual(r.pointer_path.resolve(p), t.address("gold"))
            field = r.entry("field")
            self.assertIsNotNone(field)
            res = resolve(sigs, helpers.TARGET_EXE, field.entry.name)
            self.assertEqual((res.status, res.result), (STATUS_OK, t.truth["offsets"]["Inventory.gold"]))
            self.assertIn("ptr rescan", text)
        for name in ("find-gold.ptrs.json",):
            path = os.path.join(helpers.TOOL_ROOT, "sessions", name)
            if os.path.isfile(path):
                os.remove(path)


# ====================================================================== wizard -> cheat file -> live check
class CheatFileE2E(unittest.TestCase):
    """The find wizard adds the value it found to the test target's cheat file (tests/data/target),
    with the suggested cheats; 'cheats check -p' then evaluates every value in the running target
    (read only) and must print the target's own values."""

    def test_wizard_adds_value_and_live_check(self):
        d = os.path.join(WORK, "cheats-" + uuid.uuid4().hex[:6])
        os.makedirs(d)
        for n in ("trainer.json", "sigs.ini"):
            shutil.copyfile(os.path.join(helpers.TESTS_DIR, "data", "target", n), os.path.join(d, n))
        cheats, sigs = os.path.join(d, "trainer.json"), os.path.join(d, "sigs.ini")
        with open(cheats, "rb") as f:
            original = f.read()
        with helpers.TargetProcess() as t:
            def hook(event, info):
                if event == "change":
                    t.tick()
                elif event == "use":
                    t.auto(20)
                elif event == "used":
                    t.auto(0)
            def answers(**extra):
                a = {"process": t.pid, "name": "approval", "object": "country", "type": "f32",
                     "value": repr(t.get("approval")), "rounds": ["increased", "increased"], "confirm": False,
                     "trace": {"duration": 10, "max_hits": 30}, "names": NAMES, "sigs": sigs}
                a.update(extra)
                return a
            # dry run: nothing is written, the cheat file stays byte for byte
            out = io.StringIO()
            r = run_wizard(answers(dry_run=True, cheats=True), hook=hook, out=out)
            self.assertTrue(r.ok, out.getvalue())
            self.assertEqual(r.cheat_value, "dry-run")
            with open(cheats, "rb") as f:
                self.assertEqual(f.read(), original)
            # real run: trainer.json next to the sigs.ini is found and extended
            out = io.StringIO()
            r = run_wizard(answers(cheats=True), hook=hook, out=out)
            text = out.getvalue()
            self.assertTrue(r.ok, text)
            self.assertEqual(os.path.normcase(r.cheat_file), os.path.normcase(cheats))
            self.assertEqual(r.cheat_value, "added")
            self.assertEqual(r.cheats_added, ["approval", "freeze_approval"])
            self.assertIn("Suggested cheats", text)
            from paradox_re.cheatfile import CheatFile
            cf = CheatFile.load(cheats)
            v = cf.values["approval"]
            self.assertEqual((v["type"], v["address"]), ("f32", r.expression))
            self.assertEqual(v["x_found"]["by"], "paradox-re find")
            self.assertEqual(v["x_found"]["path"], r.pointer_path.text())
            self.assertEqual(list(cf.values)[:5], ["player_index", "treasury", "population", "gold", "score"])
            # 'suggest': the value stays, the cheats are only printed
            out = io.StringIO()
            r2 = run_wizard(answers(cheats="suggest"), hook=hook, out=out)
            self.assertEqual((r2.cheat_value, r2.cheats_added), ("unchanged", []))
            # the live check reads every value through the signatures
            t.tick(2)
            rc, text, _ = run_cli("cheats", "check", "-f", cheats, "-p", str(t.pid))
            self.assertEqual(rc, 0, text)
            self.assertIn("0 errors", text)
            rows = {}
            for line in text.splitlines():
                parts = line.split()
                if len(parts) >= 4 and parts[0] in ("player_index", "treasury", "population", "gold", "score",
                                                    "approval") and parts[2].startswith("0x"):
                    rows[parts[0]] = (int(parts[2], 16), parts[-1])
            t.reload_truth()
            self.assertEqual(rows["player_index"][1], str(t.truth["player_index"]))
            for name in ("treasury", "population", "gold", "score", "approval"):
                self.assertEqual(rows[name][0], t.address(name), name)
                want = t.get(name)
                self.assertAlmostEqual(float(rows[name][1]), float(want), places=3, msg=name)
            # a wrong expression is an error that names the value
            cf.values["gold"]["address"] = "[[g_session] + 0x7FFFFFF0] + inventory_off_gold"
            cf.save()
            rc, text, _ = run_cli("cheats", "check", "-f", cheats, "-p", str(t.pid))
            self.assertEqual(rc, 1, text)
            self.assertRegex(text, r"(?m)^error: value gold: cannot evaluate in target.exe: cannot read the pointer")
            self.assertRegex(text, r"(?m)^gold\s+i32\s+-\s+unavailable")


# ====================================================================== interactive prompts
class InteractiveWizardE2E(unittest.TestCase):
    def test_prompts(self):
        """The console flow: answers typed line by line (stdin), the game acted on by the hook."""
        os.makedirs(WORK, exist_ok=True)
        sigs = os.path.join(WORK, "interactive.ini")
        with helpers.TargetProcess() as t:
            def hook(event, info):
                if event == "change":
                    t.tick()
                elif event == "confirm":
                    return abs(t.get("approval") - float(info["value"])) < 1e-3
                elif event == "use":
                    t.auto(20)
                elif event == "used":
                    t.auto(0)
            typed = ["approval",        # name
                     "f32",             # type
                     repr(t.get("approval")),
                     "y",               # write a test value?
                     "",                # test value: default (current + 100)
                     "y",               # restore the original?
                     "country",         # object name
                     "", "", "", "",    # entry names: defaults
                     "y"]               # create the sigs.ini?
            out = io.StringIO()
            r = run_wizard({"process": t.pid, "sigs": sigs, "rounds": ["increased", "increased"],
                            "trace": {"duration": 10, "max_hits": 30}},
                           interactive=True, hook=hook, out=out, inp=io.StringIO("\n".join(typed) + "\n"))
            text = out.getvalue()
            self.assertTrue(r.ok, text)
            self.assertEqual(r.address, t.address("approval"))
            names = [e.entry.name for e in r.entries]
            self.assertEqual(names, ["g_country", "country_link1", "country_link2", "country_off_approval"])
            res = resolve(sigs, helpers.TARGET_EXE, "country_off_approval")
            self.assertEqual((res.status, res.result), (STATUS_OK, t.truth["offsets"]["Country.approval"]))


# ====================================================================== update on the real game exe
class UpdateGameE2E(unittest.TestCase):
    def test_update_game_exe_against_itself(self):
        """'update' with old = new = the installed game exe (read only): every entry is ok."""
        if not os.path.isfile(helpers.GAME_EXE):
            self.skipTest("game not installed")
        if PEImage.from_file(helpers.GAME_EXE).timestamp != GAME_V1348_TIMESTAMP:
            self.skipTest("installed game build differs from the shipped sigs.ini")
        os.makedirs(WORK, exist_ok=True)
        out = os.path.join(WORK, "game.updated.ini")
        before = os.path.getmtime(helpers.GAME_EXE)
        r = subprocess.run([sys.executable, "-P", "-m", "paradox_re", "update", helpers.GAME_EXE, helpers.GAME_EXE,
                            SHIPPED_SIGS, "-o", out], capture_output=True, text=True, env=cli_env(),
                           cwd=helpers.TOOL_ROOT, timeout=600, creationflags=helpers.CREATE_NO_WINDOW)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("0 moved, 0 repaired, 0 FAILED", r.stdout)
        with open(out, "rb") as a, open(SHIPPED_SIGS, "rb") as b:
            self.assertEqual(a.read(), b.read(), "an all-ok update must not change the file")
        report = read_text(os.path.splitext(out)[0] + ".report.txt")
        self.assertIn("140 entries", report)
        self.assertEqual(os.path.getmtime(helpers.GAME_EXE), before)


# ====================================================================== CLI integration (no processes)
class CliIntegrationTests(unittest.TestCase):
    def test_profile_is_found_and_paths_resolve(self):
        p = profiles.load_profile("supremeruler2030")
        self.assertEqual(profiles.load_profile("SR2030").name, p.name)
        self.assertEqual(p.process, "SupremeRuler2030.exe")
        repo = os.path.dirname(os.path.dirname(helpers.TOOL_ROOT))
        self.assertEqual(os.path.normcase(p.sigs),
                         os.path.normcase(os.path.join(repo, "supremeruler2030", "data", "sigs.ini")))
        self.assertTrue(p.exe.lower().endswith("supremeruler2030.exe"))
        self.assertGreaterEqual(int(p.setting("pointers", "max_depth")), 1)
        with self.assertRaises(profiles.ProfileError):
            profiles.load_profile("no-such-game")

    def test_profile_option_anywhere(self):
        env_before = os.environ.get("PARADOX_RE_PROCESS")
        self.assertEqual(cli.split_profile(["--profile", "x", "ps"]), (["ps"], "x"))
        self.assertEqual(cli.split_profile(["sig", "verify", "--profile=y"]), (["sig", "verify"], "y"))
        rc, text, _ = run_cli("profiles", "--profile", "sr2030")
        self.assertEqual(rc, 0)
        self.assertIn("supremeruler2030", text)
        rc, text, _ = run_cli("doctor", "--profile", "sr2030")
        self.assertIn("active profile", text)
        self.assertIsNone(profiles.active(), "the profile must only be active during the command")
        self.assertEqual(os.environ.get("PARADOX_RE_PROCESS"), env_before, "the profile leaked into the environment")

    def test_command_names_and_aliases(self):
        ap = cli.build_parser()
        for argv in (["pointers", "resolve", "-p", "1", "x+0"], ["ptr", "resolve", "-p", "1", "x+0"],
                     ["scan", "write", "5"], ["scan", "set", "5"], ["scan", "save", "other"],
                     ["scan", "load", "other"], ["sig", "make", "0x10"], ["sig", "global", "0x10"],
                     ["sig", "function", "0x10"], ["sig", "string", "abc"], ["sig", "verify", "a.ini"],
                     ["update", "old.exe"], ["find", "--answers", "a.json"], ["access", "-p", "1", "0x10"],
                     ["ps"], ["profiles"], ["profiles", "new", "x", "--process", "x.exe"],
                     ["access", "-p", "1", "clear"], ["scan", "first", "-p", "1", "--include-stacks", "i32", "5"],
                     ["find", "--cheats", "suggest", "--cheat-file", "t.json"], ["cheats", "init", "-p", "x.exe"],
                     ["cheats", "add-value", "v", "-t", "i32", "-a", "0x10"],
                     ["cheats", "add", "c", "-c", "game", "--control", "toggle", "--action", "freeze"],
                     ["cheats", "remove", "c"], ["cheats", "list"], ["cheats", "check", "-p", "1"],
                     ["cheats", "suggest", "v", "--apply"], ["cheats", "schema"]):
            args = ap.parse_args(argv)
            self.assertTrue(callable(args.func), argv)

    def test_parse_round(self):
        self.assertEqual(parse_round("12370.5"), ("exact", ["12370.5"]))
        self.assertEqual(parse_round("increased"), ("increased", []))
        self.assertEqual(parse_round("+25"), ("inc_by", ["25"]))
        self.assertEqual(parse_round("-= 3"), ("dec_by", ["3"]))
        self.assertEqual(parse_round("-5"), ("exact", ["-5"]))
        self.assertEqual(parse_round("range 1 9"), ("range", ["1", "9"]))
        with self.assertRaises(WizardError):
            parse_round("range 1")

    def test_static_slice_of_simtick(self):
        """The backward slice finds g_game -> +8 -> +0x10 from the treasury write in SimTick."""
        helpers.build_target()
        img = PEImage.from_file(helpers.TARGET_EXE)
        # the treasury store "movsd qword ptr [rdx + rcx + 0x18], xmm0" (F2 0F 11 44 0A 18) in SimTick
        tb, te = img.text()
        pos = bytes(img.img[tb:te]).find(bytes.fromhex("F20F11440A18"))
        rva = tb + pos if pos >= 0 else None
        base = "rdx"
        self.assertIsNotNone(rva)
        sl = slice_register(img, rva, base)
        self.assertIsNotNone(sl)
        self.assertTrue(sl.root_deref)
        self.assertEqual([ln.offset for ln in sl.links], [8, 0x10])
        with helpers.TargetProcess() as t:
            self.assertEqual(sl.root_rva, t.truth["globals"]["g_game"]["rva"])


if __name__ == "__main__":
    unittest.main()
