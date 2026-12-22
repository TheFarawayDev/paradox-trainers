"""Capture signatures (kind = capture): sigs.ini round trip and rules (sigsfile.capture_problems),
the static site check with capstone (capture.check_site) against the test target's exe on disk,
and what 'sigs --exe' and 'cheats check --exe' report. Nothing here starts a process.
"""
import contextlib
import io
import json
import os
import shutil
import unittest
import uuid

import helpers
from paradox_re import capture, cli
from paradox_re.cheatfile import dumps
from paradox_re.pe import PEImage
from paradox_re.sigsfile import CaptureSpec, SigsFile, capture_problems
from paradox_re.util import ParadoxError

REPO = os.path.dirname(os.path.dirname(helpers.TOOL_ROOT))
SHIPPED = os.path.join(REPO, "games", "test-target")
WORK = os.path.join(helpers.WORK_DIR, "capture", "run-%d-%s" % (os.getpid(), uuid.uuid4().hex[:6]))

WALLET = ("[wallet]\n"
          "pattern  = F2 0F 10 41 38 48 FF 41 30 F2 0F 11 41 48 C3\n"
          "resolve  =\n"
          "kind     = capture\n"
          "required = 0\n"
          "register = rcx\n"
          "steal    = 9\n"
          "live     = 1000\n")


def run_cli(*argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        try:
            rc = cli.main(list(argv))
        except ParadoxError as e:
            err.write("error: %s\n" % e)
            rc = 1
    return rc, out.getvalue(), err.getvalue()


def tearDownModule():
    shutil.rmtree(WORK, ignore_errors=True)
    try:
        os.rmdir(os.path.dirname(WORK))
    except OSError:
        pass


class SigsFileCaptureTests(unittest.TestCase):
    def test_parse_and_spec(self):
        sf = SigsFile.parse(WALLET)
        self.assertEqual(sf.warnings, [])
        e = sf["wallet"]
        self.assertTrue(e.is_capture)
        self.assertFalse(e.is_value)
        self.assertEqual(e.field_text("kind"), "capture")
        probs, spec = capture_problems(e)
        self.assertEqual(probs, [])
        self.assertEqual((spec.register, spec.reg, spec.steal, spec.live_ms, spec.site_offset), ("rcx", 1, 9, 1000, 0))
        self.assertEqual(spec.original, bytes.fromhex("F20F10413848FF4130"))

    def test_round_trip_keeps_capture_keys(self):
        sf = SigsFile.parse(WALLET)
        self.assertEqual(sf.dumps(), WALLET)
        sf["wallet"].set_extra("live", "2000")
        text = sf.dumps()
        self.assertIn("live     = 2000\n", text)
        self.assertIn("kind     = capture\n", text)
        self.assertIn("register = rcx\n", text)
        again = SigsFile.parse(text)
        self.assertEqual(capture_problems(again["wallet"])[1].live_ms, 2000)

    def test_registers(self):
        names = "rax rcx rdx rbx rsp rbp rsi rdi r8 r9 r10 r11 r12 r13 r14 r15".split()
        for i, name in enumerate(names):
            for spelled in (name, name.upper()):
                sf = SigsFile.parse(WALLET.replace("register = rcx", "register = " + spelled))
                probs, spec = capture_problems(sf["wallet"])
                self.assertEqual(probs, [], spelled)
                self.assertEqual(spec.reg, i)
        for i, name in enumerate("eax ecx edx ebx esp ebp esi edi".split()):     # a 32-bit game
            probs, spec = capture_problems(SigsFile.parse(WALLET.replace("register = rcx", "register = " + name))["wallet"])
            self.assertEqual(probs, [], name)
            self.assertEqual((spec.reg, spec.register), (i, name))
        for bad in ("cx", "r8d", "r16", "xmm0", "rip"):
            sf = SigsFile.parse(WALLET.replace("register = rcx", "register = " + bad))
            probs, spec = capture_problems(sf["wallet"])
            self.assertIsNone(spec)
            self.assertIn("is not a general register", probs[0])

    def test_rules(self):
        cases = [
            (lambda t: t.replace("register = rcx\n", ""), "needs register ="),
            (lambda t: t.replace("steal    = 9\n", ""), "needs steal = N"),
            (lambda t: t.replace("steal    = 9", "steal    = 4"), "steal '4' is not a number from 5 to 32"),
            (lambda t: t.replace("steal    = 9", "steal    = 33"), "steal '33' is not a number from 5 to 32"),
            (lambda t: t.replace("live     = 1000", "live     = 99"), "live '99' is not a number of milliseconds"),
            (lambda t: t.replace("live     = 1000", "live     = 600001"), "live '600001' is not a number"),
            (lambda t: t + "rva      = 0x2790\n", "cannot have an rva fallback"),
            (lambda t: t.replace("resolve  =", "resolve  = +3 rip"), "resolve must be empty or a single +N"),
            (lambda t: t.replace("F2 0F 10 41 38", "F2 0F ? 41 38"), "must spell the 9 stolen bytes without wildcards"),
            (lambda t: t.replace("resolve  =", "resolve  = +7"), "pattern bytes 7..15"),
            (lambda t: t.replace("pattern  = F2", "pattern  = ZZ"), "invalid pattern"),
        ]
        for fn, part in cases:
            with self.subTest(part):
                probs, spec = capture_problems(SigsFile.parse(fn(WALLET))["wallet"])
                self.assertIsNone(spec)
                self.assertTrue(any(part in p for p in probs), probs)
        # live is optional; resolve +N moves the site inside the pattern
        probs, spec = capture_problems(SigsFile.parse(WALLET.replace("live     = 1000\n", ""))["wallet"])
        self.assertEqual((probs, spec.live_ms), ([], 0))
        probs, spec = capture_problems(SigsFile.parse(
            WALLET.replace("resolve  =", "resolve  = +5").replace("steal    = 9", "steal    = 9"))["wallet"])
        self.assertEqual(probs, [])
        self.assertEqual((spec.site_offset, spec.original), (5, bytes.fromhex("48FF4130F20F114148")))


class CheckSiteTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        helpers.build_target()
        cls.img = PEImage.from_file(helpers.TARGET_EXE)
        text = cls.img.section(".text")
        data = cls.img.read(text.va, text.vsize)
        at = data.find(bytes.fromhex("F20F10413848FF4130F20F114148C3"))
        assert at >= 0 and data.find(bytes.fromhex("F20F10413848FF4130F20F114148C3"), at + 1) < 0
        cls.site = text.va + at

    def spec(self, rva, steal, reg="rcx"):
        return CaptureSpec(register=reg, reg=1, steal=steal, live_ms=0, site_offset=0, original=self.img.read(rva, steal))

    def test_wallet_site(self):
        errors, _warnings, listing = capture.check_site(self.img, self.site, self.spec(self.site, 9))
        self.assertEqual(errors, [])
        self.assertEqual(listing, ["+0  movsd xmm0, qword ptr [rcx + 0x38]", "+5  inc qword ptr [rcx + 0x30]"])
        errors, _w, listing = capture.check_site(self.img, self.site, self.spec(self.site, 5))
        self.assertEqual((errors, len(listing)), ([], 1))

    def test_steal_inside_an_instruction(self):
        for steal in (6, 7, 8):
            errors, _w, _l = capture.check_site(self.img, self.site, self.spec(self.site, steal))
            self.assertEqual(len(errors), 1)
            self.assertIn("steal = %d ends inside an instruction" % steal, errors[0])
            self.assertIn("use steal = 5 or 9", errors[0])

    def test_return_cannot_be_moved(self):
        errors, _w, _l = capture.check_site(self.img, self.site, self.spec(self.site, 15))
        self.assertTrue(any("(ret) is a branch, call, return or interrupt" in e for e in errors), errors)

    def test_bytes_must_match_the_pattern(self):
        spec = self.spec(self.site, 9)
        spec.original = b"\x90" * 9
        errors, _w, listing = capture.check_site(self.img, self.site, spec)
        self.assertEqual(listing, [])
        self.assertIn("not the 90 90 90 90 90 90 90 90 90 the pattern spells", errors[0])
        errors, _w, _l = capture.check_site(self.img, self.img.size_of_image + 0x1000, spec)
        self.assertIn("outside the module", errors[0])

    def _instructions(self, begin, end):
        import capstone
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        md.detail = True
        return list(md.disasm(self.img.read(begin, end - begin), begin))

    def test_rip_relative_and_call(self):
        from capstone import x86
        rip = call = None
        for begin, end in self.img.functions():
            for ins in self._instructions(begin, end):
                if rip is None and any(o.type == x86.X86_OP_MEM and o.mem.base == x86.X86_REG_RIP for o in ins.operands) \
                        and ins.size >= 5 and not ins.mnemonic.startswith(("j", "call")):
                    rip = ins
                if call is None and ins.mnemonic == "call" and ins.size == 5:
                    call = ins
            if rip is not None and call is not None:
                break
        self.assertIsNotNone(rip)
        self.assertIsNotNone(call)
        errors, _w, _l = capture.check_site(self.img, rip.address, self.spec(rip.address, rip.size))
        self.assertTrue(any("has a rip-relative operand" in e for e in errors), errors)
        errors, _w, _l = capture.check_site(self.img, call.address, self.spec(call.address, 5))
        self.assertTrue(any("is a branch, call, return or interrupt" in e for e in errors), errors)

    def test_branch_into_the_stolen_bytes(self):
        from capstone import x86
        found = None
        for begin, end in self.img.functions():
            ins = self._instructions(begin, end)
            starts = [i.address for i in ins]
            if not ins or ins[-1].address + ins[-1].size != end:
                continue
            for j in ins:
                if not j.mnemonic.startswith("j") or j.operands[0].type != x86.X86_OP_IMM:
                    continue
                target = j.operands[0].imm
                if target in starts and starts.index(target) > 0:
                    k = starts.index(target) - 1          # the instruction before the branch target
                    size, m = 0, k
                    while size < 5 and m < len(ins):
                        size += ins[m].size
                        m += 1
                    if 5 <= size <= 32 and ins[k].address < target < ins[k].address + size:
                        found = (ins[k].address, size, target, j.address)
                        break
            if found:
                break
        self.assertIsNotNone(found, "no branch target in the middle of a function of the target")
        site, size, target, branch = found
        errors, _w, _l = capture.check_site(self.img, site, self.spec(site, size))
        self.assertTrue(any("lands inside the stolen bytes (+%d)" % (target - site) in e for e in errors), errors)

    def test_patch_overlaps(self):
        caps = [("wallet", 0x2790, 9)]
        self.assertEqual(capture.patch_overlaps(caps, [("a", 0x2798, 3)]), [("wallet", "a")])
        self.assertEqual(capture.patch_overlaps(caps, [("a", 0x278D, 4)]), [("wallet", "a")])
        self.assertEqual(capture.patch_overlaps(caps, [("a", 0x2799, 3), ("b", 0x278D, 3)]), [])


class CliCaptureTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        helpers.build_target()

    def setUp(self):
        self.dir = os.path.join(WORK, uuid.uuid4().hex[:6])
        os.makedirs(self.dir)
        for n in ("trainer.json", "sigs.ini"):
            shutil.copyfile(os.path.join(SHIPPED, n), os.path.join(self.dir, n))
        self.file = os.path.join(self.dir, "trainer.json")
        self.sigs = os.path.join(self.dir, "sigs.ini")

    def doc(self):
        with open(self.file, encoding="utf-8") as f:
            return json.load(f)

    def write(self, doc):
        with open(self.file, "w", encoding="ascii") as f:
            f.write(dumps(doc) + "\n")

    def test_shipped_test_target_trainer(self):
        rc, out, err = run_cli("cheats", "check", "-f", self.file, "--exe", helpers.TARGET_EXE)
        self.assertEqual(rc, 0, out + err)
        self.assertIn("0 errors", out)
        self.assertRegex(out, r"(?m)^wallet\s+capture\s+Ok\s+rva 0x[0-9A-F]+, rcx, steal 9: movsd xmm0, qword ptr \[rcx \+ 0x38\]; "
                              r"inc qword ptr \[rcx \+ 0x30\]\s+value wallet_money, value wallet_gems")
        self.assertNotIn("no cheat has a number control", out)
        rc, out, err = run_cli("sigs", self.sigs, "--exe", helpers.TARGET_EXE)
        self.assertEqual(rc, 0, out + err)
        self.assertRegex(out, r"(?m)^wallet\s+capture\s+Ok\s+1\s")
        self.assertIn("rcx, steal 9: movsd", out)
        self.assertIn("14 signatures, 0 failed", out)
        # without an exe only the rules of the file are checked
        rc, out, err = run_cli("cheats", "check", "-f", self.file)
        self.assertEqual(rc, 0, out + err)

    def test_bad_steal_is_an_error_against_the_exe(self):
        sf = SigsFile.load(self.sigs)
        sf["wallet"].set_extra("steal", "7")
        sf.save()
        rc, out, err = run_cli("cheats", "check", "-f", self.file)        # the file alone looks fine
        self.assertEqual(rc, 0, out + err)
        rc, out, err = run_cli("cheats", "check", "-f", self.file, "--exe", helpers.TARGET_EXE)
        self.assertEqual(rc, 1, out + err)
        self.assertIn("error: signature wallet: steal = 7 ends inside an instruction", out)
        rc, out, err = run_cli("sigs", self.sigs, "--exe", helpers.TARGET_EXE)
        self.assertEqual(rc, 1, out + err)
        self.assertIn("14 signatures, 1 failed", out)

    def test_rule_errors_without_an_exe(self):
        sf = SigsFile.load(self.sigs)
        sf["wallet"].set_extra("register", "cx")
        sf.save()
        rc, out, err = run_cli("cheats", "check", "-f", self.file)
        self.assertEqual(rc, 1, out + err)
        self.assertIn("error: signature wallet: register 'cx' is not a general register", out)

    def test_patch_on_capture_bytes(self):
        # a patch whose site is the capture signature itself: an error of the file
        doc = self.doc()
        patch = next(c for c in doc["cheats"] if c["action"] == "patch")
        saved = dict(patch)
        patch.update(site="wallet", bytes="90 90 90 90 90", original="F2 0F 10 41 38")
        self.write(doc)
        rc, out, err = run_cli("cheats", "check", "-f", self.file)
        self.assertEqual(rc, 1, out + err)
        self.assertIn("site wallet is a kind = capture signature; a patch site needs kind = address", out)
        # a patch at another signature whose bytes lie inside the stolen bytes: found against the exe
        with open(self.sigs, "a", encoding="utf-8", newline="") as f:
            f.write("\n[wallet_inc]\npattern  = 48 FF 41 30 F2 0F 11 41 48 C3\nresolve  =\nkind     = address\nrequired = 0\n")
        patch.clear()
        patch.update(saved)
        patch.update(site="wallet_inc", bytes="90 90 90 90", original="48 FF 41 30")
        self.write(doc)
        rc, out, err = run_cli("cheats", "check", "-f", self.file)
        self.assertEqual(rc, 0, out + err)
        rc, out, err = run_cli("cheats", "check", "-f", self.file, "--exe", helpers.TARGET_EXE)
        self.assertEqual(rc, 1, out + err)
        self.assertIn("its patch bytes overlap the stolen bytes of capture wallet; a patch and a capture cannot share bytes", out)

    def test_warning_without_a_number_control(self):
        doc = self.doc()
        doc["cheats"] = [c for c in doc["cheats"] if c["control"] != "number"]
        used = {c["category"] for c in doc["cheats"]}
        doc["categories"] = [c for c in doc["categories"] if c["id"] in used]
        ids = {c["id"] for c in doc["cheats"]}
        for c in doc["cheats"]:
            if "requires" in c:
                c["requires"] = [r for r in c["requires"] if r in ids] or None
                if c["requires"] is None:
                    del c["requires"]
        self.write(doc)
        rc, out, err = run_cli("cheats", "check", "-f", self.file)
        self.assertEqual(rc, 0, out + err)                                # a warning, not an error
        self.assertIn("warning: cheats: no cheat has a number control", out)
        self.assertIn("0 errors", out)


if __name__ == "__main__":
    unittest.main()
