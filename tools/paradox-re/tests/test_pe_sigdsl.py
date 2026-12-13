"""Tests of paradox_re.pe (PE mapping) and paradox_re.sigdsl (patterns + resolve DSL).

Static tests read executables on disk only: the test target and, when installed, the Supreme Ruler
2030 executable (read-only; the running game is never touched).
"""
import os
import struct
import unittest

import helpers
from paradox_re.pe import PEError, PEImage
from paradox_re.process import Process
from paradox_re.sigdsl import (STATUS_AMBIGUOUS, STATUS_MANUAL, STATUS_NOT_FOUND, STATUS_OK, Pattern,
                               PatternError, ResolveError, check_resolve, resolve_at, resolve_entry)
from paradox_re.sigsfile import SigEntry, SigsFile

GAME_V1348_TIMESTAMP = 0x6B09C8BC   # build the shipped sigs.ini was verified against


class PETests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        helpers.build_target()
        cls.img = PEImage.from_file(helpers.TARGET_EXE)

    def test_headers(self):
        img = self.img
        self.assertEqual(img.machine, 0x8664)
        self.assertEqual(img.image_base, img.base)
        self.assertEqual(len(img.img), img.size_of_image)
        self.assertEqual(img.read(0, 2), b"MZ")
        names = [s.name for s in img.sections]
        self.assertIn(".text", names)
        self.assertIn(".data", names)
        b, e = img.text()
        self.assertEqual(b, img.section(".text").va)
        self.assertGreater(e, b)
        self.assertTrue(img.functions())

    def test_matches_pefile(self):
        try:
            import pefile
        except ImportError:
            self.skipTest("pefile not installed")
        pf = pefile.PE(helpers.TARGET_EXE, fast_load=True)
        try:
            self.assertEqual(pf.OPTIONAL_HEADER.ImageBase, self.img.image_base)
            self.assertEqual(pf.OPTIONAL_HEADER.SizeOfImage, self.img.size_of_image)
            self.assertEqual(pf.FILE_HEADER.TimeDateStamp, self.img.timestamp)
            for ps, s in zip(pf.sections, self.img.sections):
                self.assertEqual(ps.VirtualAddress, s.va)
                self.assertEqual(ps.PointerToRawData, s.raw_ptr)
                rva = s.va + min(s.rsize, s.vsize) // 2
                self.assertEqual(pf.get_offset_from_rva(rva), self.img.rva_to_offset(rva))
        finally:
            pf.close()

    def test_rva_offset_round_trip(self):
        with open(helpers.TARGET_EXE, "rb") as f:
            raw = f.read()
        for s in self.img.sections:
            for rva in (s.va, s.va + min(s.rsize, s.vsize) - 1):
                off = self.img.rva_to_offset(rva)
                self.assertIsNotNone(off, s.name)
                self.assertEqual(self.img.offset_to_rva(off), rva)
                self.assertEqual(raw[off], self.img.u8(rva))
        self.assertEqual(self.img.rva_to_offset(0x10), 0x10)
        self.assertEqual(self.img.section_name(0x10), "headers")
        self.assertEqual(self.img.rva_to_va(0x1000), self.img.image_base + 0x1000)

    def test_from_process_matches_file(self):
        with helpers.TargetProcess(unique_name=True) as t, Process.open(t.pid) as p:
            live = PEImage.from_process(p, p.main_module)
            self.assertEqual(live.base, t.module_base)
            b, e = live.text()
            self.assertEqual((b, e), self.img.text())
            self.assertEqual(live.read(b, 256), self.img.read(b, 256))

    def test_rejects_non_pe(self):
        with self.assertRaises(PEError):
            PEImage(b"not a pe file" * 10)


class PatternTests(unittest.TestCase):
    def test_parse(self):
        self.assertEqual(Pattern("48 8B 05 ? ?? ? ?").tokens, [0x48, 0x8B, 0x05, -1, -1, -1, -1])
        self.assertEqual(Pattern("488B05 0x90 ????").tokens, [0x48, 0x8B, 0x05, 0x90, -1, -1])
        self.assertEqual(str(Pattern("48 8b ? 05")), "48 8B ? 05")
        for bad in ("", "? ?", "4", "GG", "48 8B 0"):
            with self.assertRaises(PatternError, msg=bad):
                Pattern(bad)

    def test_find_all_native_and_python_agree(self):
        data = bytes(range(256)) * 8 + b"\x48\x8B\x05\x01\x02\x03\x04\x48\x8B\x05" + b"\x00" * 7
        for text in ("48 8B 05", "48 8B 05 ? ? ? ? 48", "? 8B ? 01", "00 00", "FE FF 00", "05 ? ? ? ? 48 8B"):
            pat = Pattern(text)
            expect = [i for i in range(len(data) - len(pat) + 1) if pat.matches_at(data, i)]
            self.assertEqual(pat._find_all_py(data, 0, len(data), None), expect, text)
            self.assertEqual(pat.find_all(data), expect, text)
            self.assertEqual(pat.find_all(data, limit=1), expect[:1], text)
            self.assertEqual(pat.find_all(data, 10, 300), [i for i in expect if 10 <= i <= 300 - len(pat)])


class ResolveDslTests(unittest.TestCase):
    # memory image: base 0x1000
    #   0x1000: 48 8B 05 <disp32 -> 0x1100>      mov rax,[rip+X]
    #   0x1007: E8 <rel32 -> 0x1200>             call
    #   0x100C: C7 05 <disp32> <imm32>           mov dword [rip+X], imm  (rip4+4 -> 0x1110)
    #   0x1100: qword 0x1180 ; 0x1180: FF FF FF FF (i32 -1)
    def setUp(self):
        mem = bytearray(0x300)
        mem[0x000:0x003] = b"\x48\x8B\x05"
        struct.pack_into("<i", mem, 0x003, 0x1100 - 0x1007)
        mem[0x007] = 0xE8
        struct.pack_into("<i", mem, 0x008, 0x1200 - 0x100C)
        mem[0x00C:0x00E] = b"\xC7\x05"
        struct.pack_into("<i", mem, 0x00E, 0x1110 - (0x1012 + 4))
        struct.pack_into("<I", mem, 0x012, 7)
        struct.pack_into("<Q", mem, 0x100, 0x1180)
        struct.pack_into("<i", mem, 0x180, -1)
        self.mem = bytes(mem)

    def read(self, addr, n):
        o = addr - 0x1000
        return self.mem[o:o + n] if 0 <= o and o + n <= len(self.mem) else None

    def run_dsl(self, resolve, match=0x1000, is_value=False, manual_rva=0):
        return resolve_at(resolve, match, self.read, 0x1000, manual_rva, is_value)

    def test_steps(self):
        self.assertEqual(self.run_dsl("+3 rip4"), 0x1100)
        self.assertEqual(self.run_dsl("+3 RIP4 deref"), 0x1180)
        self.assertEqual(self.run_dsl("+7 call"), 0x1200)
        self.assertEqual(self.run_dsl("+0xE rip4+4"), 0x1110)
        self.assertEqual(self.run_dsl("+0x12 u32", is_value=True), 7)
        self.assertEqual(self.run_dsl("+3 rip4 deref i32", is_value=True), -1)
        self.assertEqual(self.run_dsl("+3 rip4 deref u16", is_value=True), 0xFFFF)
        self.assertEqual(self.run_dsl("+3 rip4 deref i8", is_value=True), -1)
        self.assertEqual(self.run_dsl("+8 -8 +3 rip4"), 0x1100)
        self.assertEqual(self.run_dsl("rva", manual_rva=0x180), 0x1180)

    def test_errors(self):
        for resolve, is_value, why in (("+3 rip4 i32", False, "requires kind = value"),
                                       ("+3", True, "needs an i8"),
                                       ("+0x12 u32 +1", True, "after a value read"),
                                       ("+3 call", False, "expected E8/E9"),
                                       ("rip4+17", False, "bad step"),
                                       ("+0x1000 deref", False, "cannot read"),
                                       ("bogus", False, "unknown step"),
                                       ("rva", False, "no 'rva' key"),
                                       ("-0x1000", False, "resolved to null")):
            with self.assertRaises(ResolveError, msg=resolve) as cm:
                self.run_dsl(resolve, is_value=is_value)
            self.assertIn(why, str(cm.exception), resolve)

    def test_check_resolve(self):
        self.assertEqual(check_resolve("+3 rip4", False), [])
        self.assertEqual(check_resolve("+2 i32", True), [])
        self.assertTrue(check_resolve("+2 i32 +1", True))
        self.assertTrue(check_resolve("+2 i32", False))
        self.assertTrue(check_resolve("rip4+99", False))
        self.assertTrue(check_resolve("rva", False, 0))
        self.assertEqual(check_resolve("rva", True, 5), ["kind = value needs an i8/u8/i16/u16/i32/u32 step"])


class ResolveEntryTests(unittest.TestCase):
    def test_static_against_target_exe(self):
        helpers.build_target()
        img = PEImage.from_file(helpers.TARGET_EXE)
        b, _ = img.text()
        head = img.read(b, 12)
        pat = " ".join("%02X" % x for x in head)
        r = resolve_entry(SigEntry("t", pattern=pat, resolve="+2"), img)
        self.assertIn(r.status, (STATUS_OK, STATUS_AMBIGUOUS))
        if r.status == STATUS_OK:
            self.assertEqual(r.result, b + 2)
        missing = "0F 0B " * 7 + "0F 0B"   # eight ud2 in a row: never emitted by the compiler
        r = resolve_entry(SigEntry("t", pattern=missing, resolve=""), img)
        self.assertEqual(r.status, STATUS_NOT_FOUND)
        r = resolve_entry(SigEntry("t", pattern=missing, resolve="", rva=0x1234), img)
        self.assertEqual((r.status, r.result), (STATUS_MANUAL, 0x1234))

    def test_live_against_target(self):
        with helpers.TargetProcess(unique_name=True) as t, Process.open(t.pid) as p:
            img = PEImage.from_process(p, p.main_module)
            g_game = t.truth["globals"]["g_game"]["rva"]
            e = SigEntry("world_ptr", resolve="rva deref +8 deref", rva=g_game)
            r = resolve_entry(e, img, read=p.try_read, base=t.module_base)
            self.assertEqual((r.status, r.result), (STATUS_MANUAL, t.truth["objects"]["world"]))
            e = SigEntry("world_magic", resolve="rva deref +8 deref +0 u32", kind="value", rva=g_game)
            r = resolve_entry(e, img, read=p.try_read, base=t.module_base)
            self.assertEqual(r.result, 0x444C5257)

    def test_shipped_sigs_against_game_exe(self):
        """Static resolution of the shipped sigs.ini against the game executable on disk."""
        if not os.path.isfile(helpers.GAME_EXE):
            self.skipTest("game executable not installed")
        img = PEImage.from_file(helpers.GAME_EXE)
        if img.timestamp != GAME_V1348_TIMESTAMP:
            self.skipTest("game build differs from the one sr2030_sigs.ini was verified against")
        sf = SigsFile.load(os.path.join(helpers.TESTS_DIR, "data", "sr2030_sigs.ini"))
        results = {e.name: resolve_entry(e, img) for e in sf}
        bad = [(n, r.status, r.error) for n, r in results.items() if r.status not in (STATUS_OK, STATUS_MANUAL)]
        self.assertEqual(bad, [])
        self.assertEqual(results["world"].result, 0x17C9020)
        self.assertEqual(results["ui_mode"].result, 0xE9BE70)


if __name__ == "__main__":
    unittest.main()
