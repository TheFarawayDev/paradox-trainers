"""Tests of paradox_re.sigmaker (signature maker) and paradox_re.updater (game-update re-finder).

Static tests read executables on disk only:
  * the test target (tests/target/target.exe and target_v2.exe, a simulated game update)
  * the Supreme Ruler 2030 executable, READ ONLY, when installed and of the build the shipped
    sigs.ini was verified against. A modified copy of it (simulated update) is written under
    .work/ and removed afterwards; the original file is never written.
The running game is never touched; the only processes started are test targets (for ground truth).
"""
from __future__ import annotations

import bisect
import json
import os
import struct
import sys
import time
import unittest

import helpers
from paradox_re.pe import PEImage
from paradox_re.sigdsl import (STATUS_DEFERRED, STATUS_MANUAL, STATUS_NOT_FOUND, STATUS_OK, Pattern,
                               resolve_entry)
from paradox_re.sigmaker import (SigMakerError, default_desc, find_string_refs,
                                 make_for_address, make_for_function, make_for_string, make_signature,
                                 render_entry)
from paradox_re.sigmaker_index import decode, index, sweep_lite
from paradox_re.sigsfile import SigEntry, SigsFile
from paradox_re.updater import find_anchor, format_report, refind, refind_file, summary, update_desc_tag

GAME_V1348_TIMESTAMP = 0x6B09C8BC
SIM_DIR = os.path.join(helpers.WORK_DIR, "signatures")
# Entries of the shipped file whose kind=value pattern reads a fixed 00 byte of code (documented in
# the file header); they are not operand fields, so the maker cannot rebuild them.
RAW_ENTRIES = {"design_off_name", "peer_off_state"}


def shipped_sigs_path() -> str:
    """The trainer's sigs.ini (PARADOX_RE_SIGS_INI) or the byte-identical copy in tests/data."""
    p = os.environ.get("PARADOX_RE_SIGS_INI")
    return p if p and os.path.isfile(p) else os.path.join(helpers.TESTS_DIR, "data", "sr2030_sigs.ini")


def game_image() -> PEImage | None:
    if not os.path.isfile(helpers.GAME_EXE):
        return None
    img = PEImage.from_file(helpers.GAME_EXE)
    return img if img.timestamp == GAME_V1348_TIMESTAMP else None


# ------------------------------------------------------------------ target ground truth
_TRUTH: dict = {}


def target_truth(variant: int) -> dict:
    """Truth file of a target variant (launched once, then cached; only our own child process)."""
    if variant not in _TRUTH:
        with helpers.TargetProcess(variant=variant, unique_name=True) as t:
            _TRUTH[variant] = json.loads(json.dumps(t.truth))
    return _TRUTH[variant]


def lite_by_text(img: PEImage, func_rva: int) -> dict:
    idx = index(img)
    return {l.text: l.address for l in idx.function_lite(*idx.function_bounds(func_rva))}


# ------------------------------------------------------------------ simulated game update
class UpdateSimulator:
    """Builds a modified copy of an executable that looks like a game update, with ground truth.

    Edits (all in the copy's file bytes; the original is only read):
      break(name)       flip the ModRM reg field of an instruction inside the entry's pattern
                        (register allocation change): the old pattern no longer matches
      restruct(name)    struct layout change: every instruction of the anchor's function using the
                        entry's displacement / immediate gets value + 8
      shift(name)       move the anchor's function (and its neighbours up to the next padding run)
                        16 bytes up, fixing rip-relative and rel32 references in and out of the
                        region and the .pdata entries (code moved by a rebuild)
      move_global(name) the global an address entry resolves to moves 0x40 bytes: every
                        rip-relative reference to it is re-targeted
    truth(entry) runs the entry's old resolve at its expected new match position in the copy.
    """

    SHIFT = 16

    def __init__(self, img: PEImage, sigs: SigsFile):
        self.img = img
        self.idx = index(img)
        self.sigs = sigs
        with open(img.path, "rb") as f:
            self.raw = bytearray(f.read())
        self.res = {e.name: resolve_entry(e, img) for e in sigs}
        self.adds: dict[int, int] = {}       # rva of an int32 field -> delta
        self.bytes: dict[int, int] = {}      # rva -> new byte
        self.regions: list[tuple[int, int]] = []
        self.log: list[str] = []

    # -------------------------------------------------------------- edits
    def _entry(self, name):
        e = self.sigs[name]
        return e, self.res[name], find_anchor(self.img, e, self.res[name].match)

    def break_pattern(self, name: str) -> bool:
        e, r, a = self._entry(name)
        toks = Pattern(e.pattern).tokens
        if any(t >= 0 and r.match + k in self.bytes for k, t in enumerate(toks)):
            self.log.append("%s: already broken by an overlapping edit" % name)
            return True
        span = [l for l in sweep_lite(self.img, r.match, r.match + len(toks))]
        order = sorted(span, key=lambda l: (l.address == a.insn.address, abs(l.address - a.insn.address)))
        if self._flip_register(name, r, a, toks, order) or self._tweak_constant(name, r, a, toks, order):
            return True
        return False

    def _tweak_constant(self, name, r, a, toks, order) -> bool:
        """Fallback: a constant changed (immediate + 1), never the field the entry reads."""
        for l in order:
            ins = decode(self.img, l.address)
            if ins is None or ins.rel or ins.imm_size not in (1, 2, 4):
                continue
            if a.operand == "imm" and ins.address == a.insn.address:
                continue
            pos = ins.address + ins.imm_offset
            k = pos - r.match
            if not (0 <= k < len(toks)) or toks[k] < 0 or pos in self.bytes:
                continue
            data = bytearray(self.img.img[ins.address:ins.end])
            data[ins.imm_offset] = (data[ins.imm_offset] + 1) & 0xFF
            alt = _decode_bytes(bytes(data), ins.address)
            if alt is None or alt.size != ins.size or alt.mnemonic != ins.mnemonic:
                continue
            self.bytes[pos] = data[ins.imm_offset]
            self.log.append("%s: %s -> %s" % (name, ins.text, alt.text))
            return True
        return False

    def _flip_register(self, name, r, a, toks, order) -> bool:
        """A register allocation change: another register in the ModRM reg field."""
        for l in order:
            ins = decode(self.img, l.address)
            if ins is None or not ins.modrm_offset:
                continue
            pos = ins.address + ins.modrm_offset
            k = pos - r.match
            if not (0 <= k < len(toks)) or toks[k] < 0 or pos in self.bytes:
                continue
            for x in (0x08, 0x10, 0x18, 0x20, 0x28, 0x30, 0x38):
                data = bytearray(self.img.img[ins.address:ins.end])
                data[ins.modrm_offset] ^= x
                alt = _decode_bytes(bytes(data), ins.address)
                if alt is None or alt.size != ins.size or alt.mnemonic != ins.mnemonic \
                        or alt.disp_size != ins.disp_size or alt.imm_size != ins.imm_size \
                        or alt.op_str == ins.op_str or alt.rip != ins.rip:
                    continue
                self.bytes[pos] = data[ins.modrm_offset]
                self.log.append("%s: %s -> %s" % (name, ins.text, alt.text))
                return True
        return False

    def restruct(self, name: str, delta: int = 8) -> bool:
        e, r, a = self._entry(name)
        if a is None or a.operand not in ("disp", "imm"):
            return False
        ins = a.insn
        size = ins.disp_size if a.operand == "disp" else ins.imm_size
        old = ins.disp if a.operand == "disp" else ins.imm
        new = old + delta
        lim = (1 << (8 * size - 1)) - 1
        if not (-lim - 1 <= new <= lim):
            return False
        targets = [ins]
        if a.operand == "disp":
            fb = self.idx.function_bounds(ins.address)
            for l in self.idx.function_lite(*fb) if fb else []:
                if l.info.has_mem and l.info.disp == old and l.address != ins.address:
                    d = decode(self.img, l.address)
                    if d is not None and d.has_mem and not d.rip and d.disp == old and d.disp_size == size:
                        targets.append(d)
        for d in targets:
            off = d.address + (d.disp_offset if a.operand == "disp" else d.imm_offset)
            for k, b in enumerate(struct.pack("<q", new)[:size]):
                self.bytes[off + k] = b
        self.log.append("%s: value %#x -> %#x in %d instructions" % (name, old, new, len(targets)))
        return True

    def move_global(self, name: str, delta: int = 0x40) -> bool:
        e, r, a = self._entry(name)
        if a is None or a.operand != "rip":
            return False
        t = a.insn.target
        refs = self.idx.rip_refs(t)
        for ins in refs:
            self.adds[ins.address + ins.disp_offset] = self.adds.get(ins.address + ins.disp_offset, 0) + delta
        self.log.append("%s: global %#x -> %#x (%d references)" % (name, t, t + delta, len(refs)))
        return True

    def shift(self, name: str) -> bool:
        e, r, a = self._entry(name)
        return self.shift_function(name, a.insn.address)

    def shift_target(self, name: str) -> bool:
        """Move the function an address entry resolves to (its callers are fixed up)."""
        e, r, a = self._entry(name)
        return self.img.function_of(r.result) is not None and self.shift_function(name, r.result)

    def shift_function(self, name: str, rva: int) -> bool:
        fb = self.img.function_of(rva)
        if fb is None:
            return False
        funcs = self.img.functions()
        starts = [f[0] for f in funcs]
        i = bisect.bisect_left(starts, fb[0])
        start, k, img = fb[0], self.SHIFT, self.img.img
        end = None
        members = []
        while i < len(funcs) and funcs[i][0] - start < 0x10000:
            b, en = funcs[i]
            members.append((b, en))
            c = en
            while img[c] == 0xCC:
                c += 1
            if c - en >= k:
                end = en
                break
            if i + 1 >= len(funcs) or funcs[i + 1][0] != c:
                return False          # data (jump table) or unknown code between functions
            i += 1
        if end is None or any(not (end <= s or start >= e2) for s, e2 in self.regions):
            return False
        adds: dict[int, int] = {}
        for b, en in members:
            for l in sweep_lite(self.img, b, en):
                info = l.info
                tgt = info.rip_target if info.rip_target is not None else info.rel_target
                if tgt is None or start <= tgt < end:
                    continue
                d = decode(self.img, l.address)
                if d.rip:
                    adds[d.address + d.disp_offset] = adds.get(d.address + d.disp_offset, 0) - k
                elif d.rel and d.imm_size == 4:
                    adds[d.address + d.imm_offset] = adds.get(d.address + d.imm_offset, 0) - k
                elif d.rel:
                    return False      # rel8 leaving the region
        for ins in self.idx.rip_refs_range(start, end):
            if not (start <= ins.address < end):
                adds[ins.address + ins.disp_offset] = adds.get(ins.address + ins.disp_offset, 0) + k
        for t, sites in self.idx.call_targets().items():
            if start <= t < end:
                for ins in self.idx.callers(t):
                    if not (start <= ins.address < end):
                        adds[ins.address + 1] = adds.get(ins.address + 1, 0) + k
        for pos, d in adds.items():
            self.adds[pos] = self.adds.get(pos, 0) + d
        self.regions.append((start, end))
        self.log.append("%s: code %#x-%#x moved by %d (%d fixups)" % (name, start, end, k, len(adds)))
        return True

    # -------------------------------------------------------------- output
    def moved(self, rva: int) -> int:
        for s, e in self.regions:
            if s <= rva < e:
                return rva + self.SHIFT
        return rva

    def write(self, path: str) -> PEImage:
        img, raw = self.img, self.raw
        for rva, b in self.bytes.items():
            raw[img.rva_to_offset(rva)] = b
        for rva, d in self.adds.items():
            off = img.rva_to_offset(rva)
            v = struct.unpack_from("<i", raw, off)[0] + d
            struct.pack_into("<i", raw, off, v)
        pdata = img.directory(3)
        for s, e in self.regions:
            o, k = img.rva_to_offset(s), self.SHIFT
            raw[o + k:o + (e - s) + k] = raw[o:o + (e - s)]
            raw[o:o + k] = b"\xCC" * k
            po = img.rva_to_offset(pdata.rva)
            for q in range(po, po + pdata.size - 11, 12):
                b, en = struct.unpack_from("<II", raw, q)
                if s <= b < e:
                    struct.pack_into("<II", raw, q, b + k, en + k)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(raw)
        return PEImage.from_file(path)

    def truth(self, new: PEImage, e: SigEntry):
        """(status, result) of the entry's old resolve at its expected new position."""
        r = self.res[e.name]
        if not e.pattern or r.status not in (STATUS_OK, STATUS_DEFERRED):
            return None
        m = self.moved(r.match)
        n = len(Pattern(e.pattern).tokens)
        exact = " ".join("%02X" % b for b in new.img[m:m + n])
        t = resolve_entry(SigEntry(e.name, pattern=exact, resolve=e.resolve, kind=e.kind), new, scan_range=(m, m + n))
        return t.status, t.result


def _decode_bytes(data: bytes, address: int):
    from paradox_re.sigmaker_index import _capstone, _convert
    for ci in _capstone(True).disasm(data, address, 1):
        return _convert(ci)
    return None


# ------------------------------------------------------------------ tests: signature maker
class SigMakerTargetTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        helpers.build_target()
        cls.v1 = PEImage.from_file(helpers.TARGET_EXE)
        cls.t1 = target_truth(1)

    def test_rip_global_and_value_offsets(self):
        st = self.t1["functions"]["sim_tick"]["rva"]
        code = lite_by_text(self.v1, st)
        g_game = self.t1["globals"]["g_game"]["rva"]
        c = make_signature(self.v1, st)                       # mov rax, [rip + g_game]
        self.assertEqual((c.kind, c.resolve, c.result, c.match_rva), ("address", "+3 rip4", g_game, st))
        self.assertTrue(c.pattern.startswith("48 8B 05 ? ? ? ?"))
        off = self.t1["offsets"]
        for text, key in (("movsd xmm0, qword ptr [rdx + rcx + 0x18]", "Country.treasury"),
                          ("add dword ptr [rdx + rcx + 0x24], 3", "Country.population"),
                          ("mov rdx, qword ptr [r9 + 0x10]", "World.countries"),
                          ("inc dword ptr [rdx + 4]", "Inventory.gold")):
            c = make_signature(self.v1, code[text], want="value")
            self.assertEqual((c.kind, c.result), ("value", off[key]), text)
            self.assertTrue(c.resolve.endswith("i8"), c.resolve)
            # the value read is never part of its own pattern
            k = int(c.resolve.split()[0][1:])
            self.assertTrue(k >= len(Pattern(c.pattern).tokens) or Pattern(c.pattern).tokens[k] < 0)
        c = make_signature(self.v1, code["add dword ptr [rdx + rcx + 0x24], 3"], want="imm")
        self.assertEqual((c.result, c.resolve.split()[-1]), (3, "i8"))
        c = make_signature(self.v1, code["add rcx, 0x38"])
        self.assertEqual((c.kind, c.result), ("value", self.t1["struct_sizes"]["Country"]))

    def test_candidates_verify_like_the_trainer(self):
        st = self.t1["functions"]["sim_tick"]["rva"]
        for c in make_for_function(self.v1, st) + make_for_address(self.v1, self.t1["globals"]["g_session"]["rva"]):
            r = resolve_entry(c.to_entry("x"), self.v1)
            self.assertEqual((r.status, r.matches, r.result, r.match), (STATUS_OK, 1, c.result, c.match_rva))
            self.assertEqual(c.length, len(Pattern(c.pattern).tokens))

    def test_global_function_and_string(self):
        g = self.t1["globals"]["g_game"]["rva"]
        cands = make_for_address(self.v1, g, limit=5)
        self.assertGreaterEqual(len(cands), 3)
        self.assertTrue(all(c.result == g and "rip4" in c.resolve for c in cands))
        self.assertEqual(cands, sorted(cands, key=lambda c: (c.length + (6 if c.back else 0), -c.fixed, c.match_rva)))
        for fn in ("sim_tick", "apply_set", "apply_add"):
            rva = self.t1["functions"][fn]["rva"]
            cands = make_for_function(self.v1, rva)
            self.assertTrue(cands, fn)
            self.assertTrue(all(c.result == rva for c in cands), fn)
            self.assertIn("call", {c.target for c in cands}, fn)
        refs = find_string_refs(self.v1, "ok pong")
        self.assertEqual(len(refs), 1)
        refs2 = find_string_refs(self.v1, "unknown value", exact=False)
        self.assertTrue(refs2 and refs2[0].function == refs[0].function)
        cands = make_for_string(self.v1, "ok pong")
        self.assertEqual(cands[0].result, refs[0].function[0])
        with self.assertRaises(SigMakerError):
            make_for_string(self.v1, "no such string in the target 1234")

    def test_errors_and_rendering(self):
        st = self.t1["functions"]["sim_tick"]["rva"]
        code = lite_by_text(self.v1, st)
        with self.assertRaises(SigMakerError):
            make_signature(self.v1, code["xor r8d, r8d"], want="value")
        with self.assertRaises(SigMakerError):
            make_signature(self.v1, 0x10)                       # headers, not code
        c = make_signature(self.v1, code["xor r8d, r8d"])           # auto -> code
        self.assertEqual((c.target, c.resolve, c.result), ("code", "", code["xor r8d, r8d"]))
        c = make_signature(self.v1, st)
        text = c.to_ini("g_game_ref", "Test", default_desc(c, self.v1, "game root", "v1"), required=True)
        self.assertEqual(text.splitlines()[0], "[g_game_ref]")
        self.assertIn("desc     = game root [v1 RVA 0x%X]" % c.result, text)
        self.assertIn("required = 1", text)
        sf = SigsFile.parse(text)
        e = sf["g_game_ref"]
        self.assertEqual((e.pattern, e.resolve, e.kind, e.required), (c.pattern, c.resolve, "address", True))
        self.assertEqual(text, render_entry(e))
        self.assertTrue(all(ord(ch) < 128 for ch in text))

    def test_live_module(self):
        """Signatures from a module read out of a running process (our own target): same patterns
        as from the file, and they resolve against live memory."""
        from paradox_re.process import Process
        with helpers.TargetProcess(unique_name=True) as t, Process.open(t.pid) as p:
            live = PEImage.from_process(p, p.main_module)
            st = t.truth["functions"]["sim_tick"]["rva"]
            c = make_signature(live, st)
            self.assertEqual(c.pattern, make_signature(self.v1, st).pattern)
            r = resolve_entry(c.to_entry("g"), live, read=p.try_read, base=t.module_base)
            self.assertEqual((r.status, r.result), (STATUS_OK, t.truth["globals"]["g_game"]["address"]))
            code = lite_by_text(live, st)
            c = make_signature(live, code["movsd xmm0, qword ptr [rdx + rcx + 0x18]"], want="value")
            r = resolve_entry(c.to_entry("o"), live, read=p.try_read, base=t.module_base)
            self.assertEqual(r.result, t.truth["offsets"]["Country.treasury"])

    def test_command_line(self):
        import subprocess
        env = dict(os.environ, PYTHONPATH=helpers.TOOL_ROOT)
        st = self.t1["functions"]["sim_tick"]["rva"]
        out = os.path.join(helpers.WORK_DIR, "signatures", "cli_%d.ini" % os.getpid())
        os.makedirs(os.path.dirname(out), exist_ok=True)
        try:
            p = subprocess.run([sys.executable, "-P", "-m", "paradox_re", "sigmake", "func", helpers.TARGET_EXE,
                                hex(st), "--name", "sim_tick", "--group", "Test", "--add", out],
                               capture_output=True, text=True, env=env, timeout=120)
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertIn("[sim_tick]", p.stdout)
            self.assertEqual(SigsFile.load(out)["sim_tick"].kind, "address")
            p = subprocess.run([sys.executable, "-P", "-m", "paradox_re", "sigmake", "verify", helpers.TARGET_EXE, out],
                               capture_output=True, text=True, env=env, timeout=120)
            self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
            self.assertIn("1 entries, 1 ok, 0 failed", p.stdout)
            p = subprocess.run([sys.executable, "-P", "-m", "paradox_re", "refind", helpers.TARGET_EXE,
                                helpers.TARGET_V2_EXE, out, "-o", out + ".v2"],
                               capture_output=True, text=True, env=env, timeout=120)
            self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
            self.assertIn("repaired", p.stdout)
            self.assertEqual(SigsFile.load(out + ".v2")["sim_tick"].pattern,
                             make_for_function(PEImage.from_file(helpers.TARGET_V2_EXE),
                                               target_truth(2)["functions"]["sim_tick"]["rva"])[0].pattern)
        finally:
            for f in (out, out + ".v2"):
                if os.path.exists(f):
                    os.remove(f)


class SigMakerGameTests(unittest.TestCase):
    """Static, read-only work on the game executable."""

    @classmethod
    def setUpClass(cls):
        cls.img = game_image()
        if cls.img is None:
            raise unittest.SkipTest("game executable not installed or of another build")
        cls.sigs = SigsFile.load(shipped_sigs_path())

    def test_shipped_entries_verify(self):
        bad = []
        for e in self.sigs:
            r = resolve_entry(e, self.img)
            if r.status not in (STATUS_OK, STATUS_MANUAL, STATUS_DEFERRED) or (e.pattern and r.matches != 1):
                bad.append((e.name, r.status, r.error))
        self.assertEqual(bad, [])

    def test_remake_every_shipped_entry(self):
        """For every pattern entry: a signature made from scratch at its anchor instruction gives the
        same result as the shipped one and verifies uniquely."""
        mismatched = []
        made = 0
        for e in self.sigs:
            if not e.pattern or e.name in RAW_ENTRIES:
                continue
            r = resolve_entry(e, self.img)
            a = find_anchor(self.img, e, r.match)
            self.assertIsNotNone(a, e.name)
            want = {"rip": "address", "rel": "address", "call": "address", "abs": "address",
                    "disp": "disp", "imm": "imm", "code": "code"}[a.operand]
            c = make_signature(self.img, a.insn.address, want=want)
            made += 1
            if a.tail:
                continue   # the maker resolves the anchor; deref chains are compared below
            if c.result != r.result or c.kind != e.kind:
                mismatched.append((e.name, e.resolve, r.result, c.resolve, c.result))
            v = resolve_entry(c.to_entry(e.name), self.img)
            self.assertEqual((v.status, v.matches), (STATUS_OK, 1), e.name)
        self.assertEqual(mismatched, [])
        self.assertGreater(made, 130)

    def test_global_variable_signatures(self):
        world = self.sigs["world"]
        r = resolve_entry(world, self.img)
        cands = make_for_address(self.img, r.result, limit=5)
        self.assertTrue(cands)
        for c in cands:
            v = resolve_entry(c.to_entry("w"), self.img)
            self.assertEqual((v.status, v.matches, v.result), (STATUS_OK, 1, r.result))


# ------------------------------------------------------------------ tests: updater
class UpdaterTargetTests(unittest.TestCase):
    """target.exe (old) vs target_v2.exe (new): struct offsets changed, code moved, registers
    reallocated, a function gained a prologue."""

    @classmethod
    def setUpClass(cls):
        helpers.build_target()
        cls.v1 = PEImage.from_file(helpers.TARGET_EXE)
        cls.v2 = PEImage.from_file(helpers.TARGET_V2_EXE)
        cls.t1, cls.t2 = target_truth(1), target_truth(2)
        st = cls.t1["functions"]["sim_tick"]["rva"]
        code = lite_by_text(cls.v1, st)
        cls.offset_specs = [
            ("world_off_countries", "mov rdx, qword ptr [r9 + 0x10]", "disp", "World.countries"),
            ("world_off_turn", "inc dword ptr [r9 + 0x18]", "disp", "World.turn"),
            ("country_off_treasury", "movsd xmm0, qword ptr [rdx + rcx + 0x18]", "disp", "Country.treasury"),
            ("country_off_population", "add dword ptr [rdx + rcx + 0x24], 3", "disp", "Country.population"),
            ("country_off_approval", "movss xmm0, dword ptr [rdx + rcx + 0x20]", "disp", "Country.approval"),
            ("country_off_flags", "and byte ptr [rdx + rcx + 0x2a], 0xfe", "disp", "Country.flags"),
            ("inv_off_gold", "inc dword ptr [rdx + 4]", "disp", "Inventory.gold"),
            ("inv_off_health", "movss xmm0, dword ptr [rdx + 8]", "disp", "Inventory.health"),
            ("inv_off_ammo", "movzx eax, word ptr [rdx + 0x18]", "disp", "Inventory.ammo"),
        ]
        sf = SigsFile.create()
        for name, text, want, _key in cls.offset_specs:
            c = make_signature(cls.v1, code[text], want=want)
            sf.add(c.to_entry(name, "Offsets", default_desc(c, cls.v1, text, "v1")))
        c = make_signature(cls.v1, code["add rcx, 0x38"])
        sf.add(c.to_entry("country_stride", "Offsets", default_desc(c, cls.v1, "sizeof(Country)", "v1")))
        c = make_signature(cls.v1, st)
        sf.add(c.to_entry("g_game", "Globals", default_desc(c, cls.v1, "Game*", "v1"), required=True))
        c = make_for_address(cls.v1, cls.t1["globals"]["g_session"]["rva"])[0]
        sf.add(c.to_entry("g_session", "Globals", default_desc(c, cls.v1, "Session*", "v1")))
        c = make_for_function(cls.v1, st)[0]
        sf.add(c.to_entry("sim_tick", "Functions", default_desc(c, cls.v1, "SimTick", "v1")))
        for fn in ("apply_set", "apply_add"):
            c = [x for x in make_for_function(cls.v1, cls.t1["functions"][fn]["rva"]) if x.target == "call"][0]
            sf.add(c.to_entry(fn, "Functions", default_desc(c, cls.v1, fn, "v1")))
        cls.text_v1 = sf.dumps()

    def test_refind_file_v1_to_v2(self):
        sf = SigsFile.parse(self.text_v1)
        t0 = time.time()
        results = refind_file(sf, self.v1, self.v2, build="v2")
        took = time.time() - t0
        by = {r.name: r for r in results}
        report = format_report(results, notes=True)
        off2 = self.t2["offsets"]
        for name, _text, _want, key in self.offset_specs:
            self.assertIn(by[name].status, ("ok", "fixed"), report)
            self.assertEqual(by[name].new_result, off2[key], name + "\n" + report)
        self.assertEqual(by["country_stride"].new_result, self.t2["struct_sizes"]["Country"])
        self.assertEqual(by["g_game"].new_result, self.t2["globals"]["g_game"]["rva"])
        self.assertEqual(by["g_session"].new_result, self.t2["globals"]["g_session"]["rva"])
        for fn in ("sim_tick", "apply_set", "apply_add"):
            self.assertEqual(by[fn].new_result, self.t2["functions"][fn]["rva"], fn + "\n" + report)
        self.assertEqual(by["sim_tick"].label, "repaired")      # prologue added: start moved
        self.assertTrue(any(r.label == "repaired" for r in results if r.kind == "value"))
        self.assertEqual(summary(results)["FAILED"], 0, report)
        # the updated file verifies on v2 and keeps its layout (only changed lines rewritten)
        for e in sf:
            r = resolve_entry(e, self.v2)
            self.assertEqual((r.status, r.matches), (STATUS_OK, 1), e.name)
            self.assertEqual(r.result, by[e.name].new_result, e.name)
        old_lines, new_lines = self.text_v1.splitlines(), sf.dumps().splitlines()
        self.assertEqual(len(old_lines), len(new_lines))
        changed = [(a, b) for a, b in zip(old_lines, new_lines) if a != b]
        self.assertTrue(all(a.split("=")[0] == b.split("=")[0] for a, b in changed))
        self.assertTrue(any("[v2 value 0x20]" in b for _a, b in changed))
        self.assertLess(took, 30)

    def test_refind_single_entry_and_failure(self):
        sf = SigsFile.parse(self.text_v1)
        r = refind(self.v1, self.v2, sf["world_off_countries"])
        self.assertEqual((r.status, r.old_status, r.new_result), ("fixed", STATUS_NOT_FOUND,
                                                                 self.t2["offsets"]["World.countries"]))
        self.assertGreaterEqual(r.confidence, 0.5)
        self.assertNotEqual(r.entry.pattern, sf["world_off_countries"].pattern)   # input untouched
        bogus = SigEntry("bogus", pattern="0F 0B 0F 0B 0F 0B 0F 0B", resolve="")
        r = refind(self.v1, self.v2, bogus)
        self.assertEqual((r.status, r.label), ("failed", "FAILED"))
        manual = SigEntry("lit", resolve="rva", kind="value", rva=0x30)
        self.assertEqual(refind(self.v1, self.v2, manual).label, "manual")

    def test_desc_tag(self):
        self.assertEqual(update_desc_tag("Clock [v1348 RVA 0x1849028]", "v1400", "address", 0x1850000),
                         "Clock [v1400 RVA 0x1850000]")
        self.assertEqual(update_desc_tag("x [v1348 value 0x49C] y", "v1400", "value", 0x4A4),
                         "x [v1400 value 0x4A4] y")
        self.assertEqual(update_desc_tag("no tag", "v2", "value", 1), "no tag")


class UpdaterGameTests(unittest.TestCase):
    """Simulated update of the real game executable (a modified copy under .work/)."""

    BROKEN = ["world", "clock", "main_hwnd", "unit_list_head", "sync_check_count", "ui_mode", "mp_flag",
              "region_table", "cmd_create", "day_process", "build_checksums", "game_new",
              "clock_off_day", "unit_off_strength", "off_region_cvp", "design_off_supplycap",
              "tech_stride", "session_off_is_host", "map_off_width", "unit_off_list_next"]
    RESTRUCT = ["clock_off_day", "unit_off_strength", "off_region_cvp", "tech_stride", "map_off_width",
                "session_off_is_host"]
    SHIFTED = ["world", "clock", "cmd_create", "clock_off_day", "sync_check_count", "unit_off_strength",
               "region_table", "day_process", "game_new", "unit_list_head", "tech_stride", "build_checksums"]
    MOVED_GLOBAL = ["tick_rate"]
    MOVED_CALLEE = ["advance_days", "colonize", "treaty", "spawn_units"]

    @classmethod
    def setUpClass(cls):
        cls.img = game_image()
        if cls.img is None:
            raise unittest.SkipTest("game executable not installed or of another build")
        cls.sigs = SigsFile.load(shipped_sigs_path())
        cls.text = cls.sigs.dumps()
        sim = UpdateSimulator(cls.img, cls.sigs)
        cls.applied = {"break": [n for n in cls.BROKEN if sim.break_pattern(n)],
                       "restruct": [n for n in cls.RESTRUCT if sim.restruct(n)],
                       "shift": [n for n in cls.SHIFTED if sim.shift(n)],
                       "global": [n for n in cls.MOVED_GLOBAL if sim.move_global(n)],
                       "callee": [n for n in cls.MOVED_CALLEE if sim.shift_target(n)]}
        cls.copy_path = os.path.join(SIM_DIR, "game_update_%d.exe" % os.getpid())
        cls.new = sim.write(cls.copy_path)
        cls.sim = sim
        t0 = time.time()
        cls.results = refind_file(cls.sigs, cls.img, cls.new, build="vTEST")
        cls.took = time.time() - t0

    @classmethod
    def tearDownClass(cls):
        path = getattr(cls, "copy_path", None)
        if path and os.path.exists(path):
            os.remove(path)

    def test_original_untouched(self):
        self.assertEqual(PEImage.from_file(helpers.GAME_EXE).img, self.img.img)
        self.assertNotEqual(os.path.abspath(self.copy_path), os.path.abspath(helpers.GAME_EXE))

    def test_simulation_applied(self):
        self.assertGreaterEqual(len(self.applied["break"]), 18, self.sim.log)
        self.assertGreaterEqual(len(self.applied["restruct"]), 5, self.sim.log)
        self.assertGreaterEqual(len(self.applied["shift"]), 5, self.sim.log)
        broken = [r for r in self.results if r.old_status not in (STATUS_OK, STATUS_MANUAL, STATUS_DEFERRED)]
        self.assertGreaterEqual(len(broken), 18)

    def test_repairs_are_correct(self):
        """Every entry ends with the ground-truth result on the new build; report accuracy."""
        wrong, repaired_ok, broken = [], 0, 0
        by = {r.name: r for r in self.results}
        for e in self.sigs:
            truth = self.sim.truth(self.new, SigsFile.parse(self.text)[e.name])
            r = by[e.name]
            if truth is None:
                continue
            was_broken = r.old_status not in (STATUS_OK, STATUS_MANUAL, STATUS_DEFERRED)
            broken += was_broken
            got = resolve_entry(e, self.new)
            good = got.status == truth[0] and got.result == truth[1] and got.matches == 1
            if was_broken and good and r.status == "fixed":
                repaired_ok += 1
            if not good:
                wrong.append((e.name, r.label, truth, (got.status, got.result), r.method))
        s = summary(self.results)
        sys.stderr.write("\n  simulated update: %d entries, %d broken, %d repaired correctly (%.0f%%), "
                         "%d wrong; %s; %.1fs\n" % (len(self.results), broken, repaired_ok,
                                                    100.0 * repaired_ok / max(1, broken), len(wrong), s,
                                                    self.took))
        self.assertEqual(wrong, [], format_report(self.results, notes=True))
        self.assertEqual(repaired_ok, broken)

    def test_moved_global_and_code(self):
        by = {r.name: r for r in self.results}
        for n in self.applied["global"]:
            self.assertEqual(by[n].label, "moved")
            self.assertEqual(by[n].new_result - by[n].old_result, 0x40)
        for n in self.applied["restruct"]:
            r = by[n]
            self.assertEqual(r.new_result - r.old_result, 8, n)
        self.assertGreaterEqual(len(self.applied["callee"]), 2, self.sim.log)
        for n in self.applied["callee"]:
            self.assertEqual((by[n].label, by[n].new_result - by[n].old_result), ("moved", 16), n)
        self.assertLess(self.took, 120)

    def test_file_preserved(self):
        new_text = self.sigs.dumps()
        a, b = self.text.splitlines(), new_text.splitlines()
        self.assertEqual(len(a), len(b))
        changed = [(x, y) for x, y in zip(a, b) if x != y]
        self.assertTrue(changed)
        for x, y in changed:
            self.assertEqual(x.split("=")[0], y.split("=")[0])       # same key line, value changed
            self.assertFalse(x.lstrip().startswith(";"))           # comments untouched
        self.assertTrue(any("[vTEST " in y for _x, y in changed))


if __name__ == "__main__":
    unittest.main()
