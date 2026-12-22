"""Static code analysis shared by the signature maker and the update re-finder.

Everything here works on a paradox_re.pe.PEImage (a file on disk or a module dumped from a process)
and in RVA space:

    idx = index(image)                       # cached per image
    ins = idx.insn_at(rva)                   # detailed instruction (Insn), boundary-checked
    idx.function_bounds(rva)                 # (begin, end) from .pdata, or a heuristic for leaf code
    idx.function_lite(begin, end)            # fast linear sweep: [Lite(address, size, mnemonic, op_str)]
    idx.rip_refs(target)                     # instructions with a rip-relative operand -> target
    idx.callers(target)                      # E8/E9 rel32 call/jmp sites -> target
    idx.imports                              # IAT slot RVA -> "kernel32.dll!Sleep"
    idx.string_at(rva); idx.find_strings("text")
    fingerprint(idx, begin, end); similarity(fp_a, fp_b)

Decoding uses capstone. Detail mode is slow in Python (tens of microseconds per instruction) and
games have functions with tens of thousands of instructions, so whole functions are swept with
disasm_lite and described by text-derived features (TextInfo); only the few instructions a
signature is built from are decoded in detail. Cross references are found with byte scans (every
possible rip-relative ModRM / E8 / E9 position) and verified by decoding only the hits.
"""
from __future__ import annotations

import bisect
import difflib
import re
import struct
import weakref
from collections import Counter, OrderedDict
from dataclasses import dataclass, field

from .pe import DIR_IMPORT, PEImage
from .util import ParadoxError


class AnalysisError(ParadoxError):
    pass


# ------------------------------------------------------------------ capstone
_MD = {}


def _capstone(detail: bool = True, bits: int = 64):
    """Shared capstone decoders (x86-64, or x86 with bits=32); detail=False for disasm_lite sweeps."""
    md = _MD.get((detail, bits))
    if md is None:
        try:
            import capstone
        except ImportError as e:  # pragma: no cover - environment problem
            raise AnalysisError("capstone is required for signature work (%s)" % e)
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64 if bits == 64 else capstone.CS_MODE_32)
        md.detail = detail
        _MD[detail, bits] = md
    return md


# ------------------------------------------------------------------ text features
_MEM_SIZES = {"byte": 1, "word": 2, "dword": 4, "qword": 8, "tbyte": 10, "xmmword": 16,
              "ymmword": 32, "zmmword": 64}
_GPR: dict[str, int] = {}
for _bits, _names in ((64, "rax rbx rcx rdx rsi rdi rbp rsp r8 r9 r10 r11 r12 r13 r14 r15"),
                      (32, "eax ebx ecx edx esi edi ebp esp r8d r9d r10d r11d r12d r13d r14d r15d"),
                      (16, "ax bx cx dx si di bp sp r8w r9w r10w r11w r12w r13w r14w r15w"),
                      (8, "al bl cl dl ah bh ch dh sil dil bpl spl r8b r9b r10b r11b r12b r13b r14b r15b")):
    for _n in _names.split():
        _GPR[_n] = _bits
_BRANCHES = frozenset(("call", "jmp", "loop", "loope", "loopne", "jrcxz", "jecxz", "xbegin"))


def is_branch_mnemonic(mnemonic: str) -> bool:
    return mnemonic in _BRANCHES or mnemonic.startswith("j")


class TextInfo:
    """Build-independent features of one instruction, parsed from capstone's Intel text.

    shape       mnemonic + operand kinds: r8..r64 / x (vector) / s (other register) / i (imm) /
                rel (branch target) / m<size>[rip|b|i|seg]; register names and displacements are
                left out so register allocation and struct layout changes keep the shape
    rip_target  RVA a rip-relative operand points at
    rel_target  branch / call target
    imms        immediate operands (not branch targets)
    """
    __slots__ = ("shape", "rip_target", "rel_target", "imms", "mem_size", "has_mem", "disp")

    def __init__(self, address: int, size: int, mnemonic: str, op_str: str):
        key = (mnemonic, op_str)
        hit = _TEXT_CACHE.get(key)
        if hit is None:
            hit = _parse_text(mnemonic, op_str)
            if len(_TEXT_CACHE) > 400000:
                _TEXT_CACHE.clear()
            _TEXT_CACHE[key] = hit
        self.shape, self.rel_target, self.imms, self.mem_size, self.has_mem, self.disp, rip = hit
        self.rip_target = address + size + self.disp if rip else None


_TEXT_CACHE: dict = {}


def _is_num(t: str) -> bool:
    if not t:
        return False
    c = t[0]
    return c.isdigit() or (c == "-" and len(t) > 1 and t[1].isdigit())


def _parse_text(mnemonic: str, op_str: str):
    """(shape, rel_target, imms, mem_size, has_mem, disp, is_rip) of an instruction's text."""
    rel_target = None
    imms: list[int] = []
    mem_size = disp = 0
    has_mem = rip = False
    shapes = []
    branch = is_branch_mnemonic(mnemonic)
    for op in (op_str.split(", ") if op_str else ()):
        br = op.find("[")
        if br >= 0:
            has_mem = True
            head = op[:br]
            msize = 0
            for w in head.split():
                if w in _MEM_SIZES:
                    msize = _MEM_SIZES[w]
                    break
            mem_size = msize
            terms = op[br + 1:op.rfind("]")].split(" ")
            regs = []
            sign = 1
            for t in terms:
                if t == "+":
                    sign = 1
                elif t == "-":
                    sign = -1
                elif _is_num(t):
                    disp += sign * int(t, 0)
                else:
                    regs.append(t)
            if "rip" in regs:
                rip = True
                shapes.append("m%drip" % msize)
            elif ":" in head:
                shapes.append("m%dseg" % msize)
            else:
                index = len(regs) >= 2 or any("*" in r for r in regs)
                base = any("*" not in r for r in regs)
                shapes.append("m%d%s%s" % (msize, "b" if base else "", "i" if index else ""))
        elif _is_num(op):
            v = int(op, 0)
            if branch:
                rel_target = v
                shapes.append("rel")
            else:
                imms.append(v)
                shapes.append("i")
        else:
            bits = _GPR.get(op)
            if bits is not None:
                shapes.append("r%d" % bits)
            elif op.startswith(("xmm", "ymm", "zmm")):
                shapes.append("x")
            else:
                shapes.append("s")
    shape = mnemonic + (" " + ",".join(shapes) if shapes else "")
    return shape, rel_target, imms, mem_size, has_mem, disp, rip


class Lite:
    """An instruction from a disasm_lite sweep; .info parses its text on first use."""
    __slots__ = ("address", "size", "mnemonic", "op_str", "_info")

    def __init__(self, address: int, size: int, mnemonic: str, op_str: str):
        self.address = address
        self.size = size
        self.mnemonic = mnemonic
        self.op_str = op_str
        self._info = None

    @property
    def end(self) -> int:
        return self.address + self.size

    @property
    def info(self) -> TextInfo:
        if self._info is None:
            self._info = TextInfo(self.address, self.size, self.mnemonic, self.op_str)
        return self._info

    @property
    def shape(self) -> str:
        return self.info.shape

    @property
    def text(self) -> str:
        return ("%s %s" % (self.mnemonic, self.op_str)).strip()

    def __repr__(self) -> str:
        return "Lite(0x%X, %s)" % (self.address, self.text)


# ------------------------------------------------------------------ detailed instructions
@dataclass(frozen=True)
class Insn:
    """One instruction decoded in detail (RVA space). Field offsets are relative to its start."""
    address: int
    size: int
    raw: bytes
    mnemonic: str
    op_str: str
    modrm_offset: int = 0
    disp_offset: int = 0
    disp_size: int = 0
    imm_offset: int = 0
    imm_size: int = 0
    rip: bool = False            # has a rip-relative memory operand
    rel: bool = False            # relative branch/call (the immediate is the displacement)
    target: int | None = None    # rip operand target or branch target (RVA)
    has_mem: bool = False
    mem_size: int = 0
    mem_index: bool = False      # memory operand uses an index register
    mem_base: bool = False       # memory operand uses a base register (not rip)
    disp: int = 0                # displacement of a non-rip memory operand (signed)
    imm: int | None = None       # non-branch immediate
    shape: str = ""              # see TextInfo.shape
    bad: bool = False            # undecodable byte

    @property
    def end(self) -> int:
        return self.address + self.size

    @property
    def text(self) -> str:
        return ("%s %s" % (self.mnemonic, self.op_str)).strip()

    @property
    def is_ret(self) -> bool:
        return self.mnemonic in ("ret", "retf", "iretq")

    @property
    def is_uncond_jump(self) -> bool:
        return self.mnemonic == "jmp"

    @property
    def is_call_rel32(self) -> bool:
        """E8/E9 rel32 (what the 'call' resolve step understands)."""
        return self.rel and self.size == 5 and self.raw[0] in (0xE8, 0xE9)


def _bad_insn(address: int, byte: int) -> Insn:
    return Insn(address, 1, bytes([byte]), "(bad)", "", shape="(bad)", bad=True)


_K: dict = {}


def _convert(ci) -> Insn:
    if not _K:
        import capstone
        from capstone import x86 as X
        _K.update(OP_IMM=X.X86_OP_IMM, OP_MEM=X.X86_OP_MEM, REG_RIP=X.X86_REG_RIP,
                  GRP_REL=capstone.CS_GRP_BRANCH_RELATIVE)
    rel = _K["GRP_REL"] in ci.groups
    rip = has_mem = mem_index = mem_base = False
    target = imm = None
    disp = mem_size = 0
    for op in ci.operands:
        if op.type == _K["OP_IMM"]:
            if rel:
                target = op.imm
            else:
                imm = op.imm
        elif op.type == _K["OP_MEM"]:
            has_mem = True
            mem_size = op.size
            if op.mem.base == _K["REG_RIP"]:
                rip = True
                target = ci.address + ci.size + op.mem.disp
            else:
                disp = op.mem.disp
                mem_base = op.mem.base != 0
                mem_index = op.mem.index != 0
    shape = TextInfo(ci.address, ci.size, ci.mnemonic, ci.op_str).shape
    return Insn(ci.address, ci.size, bytes(ci.bytes), ci.mnemonic, ci.op_str, ci.modrm_offset,
                ci.disp_offset, ci.disp_size, ci.imm_offset, ci.imm_size, rip, rel, target, has_mem,
                mem_size, mem_index, mem_base, disp, imm, shape)


def decode(image: PEImage, rva: int) -> Insn | None:
    """Decode the single instruction at rva in detail (no boundary check); None if undecodable."""
    if not image.in_image(rva, 1):
        return None
    for ci in _capstone(True, image.bits).disasm(image.img[rva:rva + 16], rva, 1):
        return _convert(ci)
    return None


def sweep(image: PEImage, begin: int, end: int) -> list[Insn]:
    """Detailed linear sweep of [begin, end) (short ranges only); undecodable bytes become 1-byte
    '(bad)' entries."""
    md = _capstone(True, image.bits)
    out: list[Insn] = []
    img = image.img
    pos, end = begin, min(end, len(img))
    while pos < end:
        last = pos
        for ci in md.disasm(img[pos:end], pos):
            out.append(_convert(ci))
            last = ci.address + ci.size
        if last == pos:
            out.append(_bad_insn(pos, img[pos]))
            last = pos + 1
        pos = last
    return out


def sweep_lite(image: PEImage, begin: int, end: int) -> list[Lite]:
    """Fast linear sweep of [begin, end) with disasm_lite; undecodable bytes become '(bad)'."""
    md = _capstone(False, image.bits)
    out: list[Lite] = []
    img = image.img
    pos, end = begin, min(end, len(img))
    while pos < end:
        last = pos
        for a, n, m, o in md.disasm_lite(img[pos:end], pos):
            out.append(Lite(a, n, m, o))
            last = a + n
        if last == pos:
            out.append(Lite(pos, 1, "(bad)", ""))
            last = pos + 1
        pos = last
    return out


# ------------------------------------------------------------------ byte masks
def looks_like_va(image: PEImage, v: int) -> bool:
    """True for an absolute address inside the image (a relocated pointer, never stable)."""
    return image.image_base <= v < image.image_base + image.size_of_image


def is_table_rva(image: PEImage, insn: Insn) -> bool:
    """[base + index*scale + disp32] whose disp32 is an RVA of code / read-only data: MSVC jump
    tables and image-relative lookups. Those displacements move with every build."""
    if not (insn.has_mem and not insn.rip and insn.disp_size == 4 and insn.mem_index):
        return False
    s = image.section_of(insn.disp)
    return bool(s and insn.disp >= 0x1000 and not s.writable)


def mask_insn(image: PEImage, insn: Insn, *, robust: bool = False, hide: bytes | None = None) -> list[int]:
    """Pattern tokens of one instruction (-1 = wildcard) with build-dependent fields wildcarded:
    rip displacements, relative branch targets (rel8 and rel32), 64-bit immediates, 32-bit
    immediates holding an absolute address, and jump-table RVAs. In a 32-bit image also displacements
    that hold an absolute address (there is no rip-relative addressing there).

    robust   also wildcard struct displacements of memory operands (survive layout changes)
    hide     wildcard any displacement / immediate field equal to these bytes (the value a
             kind=value signature reads must not be part of its pattern, nor a copy of it nearby)
    """
    toks = list(insn.raw)
    if insn.bad:
        return toks

    def wild(off: int, n: int) -> None:
        for i in range(off, min(off + n, len(toks))):
            toks[i] = -1

    if insn.disp_size and (insn.rip or is_table_rva(image, insn) or robust
                           or (image.bits == 32 and insn.disp_size == 4 and looks_like_va(image, insn.disp & 0xFFFFFFFF))):
        wild(insn.disp_offset, insn.disp_size)
    if insn.imm_size and (insn.rel or insn.imm_size == 8
                          or (insn.imm_size == 4 and insn.imm is not None
                              and looks_like_va(image, insn.imm & 0xFFFFFFFF))):
        wild(insn.imm_offset, insn.imm_size)
    if hide:
        for off, size in ((insn.disp_offset, insn.disp_size), (insn.imm_offset, insn.imm_size)):
            if size == len(hide) and insn.raw[off:off + size] == hide:
                wild(off, size)
    return toks


def tokens_text(toks) -> str:
    return " ".join("?" if t < 0 else "%02X" % t for t in toks)


# ------------------------------------------------------------------ per-image index
_PRINTABLE = frozenset(range(0x20, 0x7F)) | {9, 10, 13}
_RIP_MODRM = re.compile(rb"[\x05\x0D\x15\x1D\x25\x2D\x35\x3D]", re.S)
_E8E9 = re.compile(rb"[\xE8\xE9]", re.S)


class ImageIndex:
    """Lazily built analysis data of one PEImage. Use index(image) for the cached instance."""

    FUNC_CACHE = 256

    def __init__(self, image: PEImage):
        self.image = image
        self.text_begin, self.text_end = image.text()
        self._rip_keys: list[int] | None = None   # sorted 'modrm + 5 + disp32' values
        self._rip_pos: list[int] | None = None    # matching ModRM positions
        self._calls: dict[int, list[int]] | None = None
        self._call_starts: list[int] | None = None
        self._imports: dict[int, str] | None = None
        self._funcs: "OrderedDict[tuple[int, int], list[Lite]]" = OrderedDict()
        self._addrs: dict[tuple[int, int], list[int]] = {}
        self._bounds: dict[int, tuple[int, int] | None] = {}
        self._heur: list[tuple[int, int]] = []    # heuristic (leaf) function ranges found so far
        self._callee_ids: dict[int, str] = {}
        self._pdata = image.functions()
        self._pstarts = [f[0] for f in self._pdata]
        self._pends = sorted(f[1] for f in self._pdata)

    # -------------------------------------------------------------- byte-scan indexes
    def _build_rip(self) -> None:
        img, b, e = self.image.img, self.text_begin, self.text_end
        frm = int.from_bytes
        pairs = sorted((p + 5 + frm(img[p + 1:p + 5], "little", signed=True), p)
                       for p in (m.start() for m in _RIP_MODRM.finditer(img, b, e - 4)))
        self._rip_keys = [k for k, _ in pairs]
        self._rip_pos = [p for _, p in pairs]

    def _build_calls(self) -> None:
        img, b, e = self.image.img, self.text_begin, self.text_end
        calls: dict[int, list[int]] = {}
        frm = int.from_bytes
        for m in _E8E9.finditer(img, b, e - 4):
            p = m.start()
            t = p + 5 + frm(img[p + 1:p + 5], "little", signed=True)
            if b <= t < e:
                calls.setdefault(t, []).append(p)
        self._calls = calls
        # Function starts for the leaf-function heuristic: call targets that are 16-byte aligned
        # (MSVC's function alignment) or reached from several sites (random E8 bytes inside other
        # instructions rarely agree on a target).
        self._call_starts = sorted(t for t, ps in calls.items() if t % 16 == 0 or len(ps) >= 3)

    def rip_candidates(self, lo: int, hi: int) -> list[tuple[int, int]]:
        """Unverified (ModRM position, 'position + 5 + disp32') pairs with lo <= value < hi."""
        if self._rip_keys is None:
            self._build_rip()
        i = bisect.bisect_left(self._rip_keys, lo)
        j = bisect.bisect_left(self._rip_keys, hi)
        return [(self._rip_pos[k], self._rip_keys[k]) for k in range(i, j)]

    def rip_refs(self, target: int, max_delta: int = 0) -> list[Insn]:
        """Instructions whose rip-relative operand points at target, or up to max_delta bytes
        below it (field accesses of a global struct), verified by decoding; sorted by address."""
        return self.rip_refs_range(target - max_delta, target + 1)

    def rip_refs_range(self, lo: int, hi: int, limit: int = 100000) -> list[Insn]:
        """Verified rip-relative references with a target in [lo, hi)."""
        out: dict[int, Insn] = {}
        for p, _key in self.rip_candidates(lo - 4, hi):
            ins = self._insn_with_modrm(p)
            if ins is not None and ins.rip and ins.target is not None and lo <= ins.target < hi:
                out[ins.address] = ins
                if len(out) >= limit:
                    break
        return [out[a] for a in sorted(out)]

    def callers(self, target: int) -> list[Insn]:
        """Verified E8/E9 rel32 call/jmp instructions to target."""
        out = []
        for p in self.call_targets().get(target, []):
            ins = self.insn_at(p)
            if ins is not None and ins.is_call_rel32 and ins.target == target:
                out.append(ins)
        return out

    def call_targets(self) -> dict[int, list[int]]:
        """Unverified E8/E9 sites by target."""
        if self._calls is None:
            self._build_calls()
        return self._calls

    def _insn_with_modrm(self, p: int) -> Insn | None:
        """The instruction whose ModRM byte is at p: try the plausible starts (prefixes + opcode
        bytes before the ModRM) and keep a decode with its ModRM and disp32 there; when several
        decodes qualify, the one on the function's instruction boundaries wins."""
        found = []
        for back in range(1, 7):
            ins = decode(self.image, p - back)
            if ins is not None and not ins.bad and ins.has_mem and ins.modrm_offset == back \
                    and ins.disp_offset == back + 1 and ins.size >= back + 5:
                found.append(ins)
        if len(found) <= 1:
            return found[0] if found else None
        for ins in found:
            if self.is_boundary(ins.address):
                return ins
        return max(found, key=lambda i: i.size)

    # -------------------------------------------------------------- functions
    def function_bounds(self, rva: int) -> tuple[int, int] | None:
        """(begin, end) of the function containing rva: the .pdata entry, else (leaf code) a
        heuristic: start after the previous padding / .pdata end / call target, end at the first
        return or jump beyond every forward branch seen, at padding or at the next known start."""
        if rva in self._bounds:
            return self._bounds[rva]
        r = self.image.function_of(rva)
        if r is None:
            k = bisect.bisect_right(self._heur, (rva, 1 << 62)) - 1
            if k >= 0 and self._heur[k][0] <= rva < self._heur[k][1]:
                r = self._heur[k]
            else:
                r = self._heuristic_bounds(rva)
                if r is not None:
                    bisect.insort(self._heur, r)
        if len(self._bounds) > 100000:
            self._bounds.clear()
        self._bounds[rva] = r
        return r

    def _heuristic_bounds(self, rva: int) -> tuple[int, int] | None:
        img = self.image.img
        if not (self.text_begin <= rva < self.text_end):
            return None
        self.call_targets()
        lo = self.text_begin
        i = bisect.bisect_right(self._pends, rva) - 1
        if i >= 0:
            lo = max(lo, self._pends[i])
        j = bisect.bisect_right(self._call_starts, rva) - 1
        if j >= 0:
            lo = max(lo, self._call_starts[j])
        start = lo
        p = rva - (rva % 16)
        while p > lo and rva - p < 0x4000:
            if img[p - 1] == 0xCC:
                start = p
                break
            p -= 16
        hi = self.text_end
        k = bisect.bisect_right(self._pstarts, rva)
        if k < len(self._pstarts):
            hi = min(hi, self._pstarts[k])
        m = bisect.bisect_right(self._call_starts, rva)
        if m < len(self._call_starts):
            hi = min(hi, self._call_starts[m])
        hi = min(hi, max(rva + 0x100, start + 0x8000))
        end = start
        reach = rva
        for ins in sweep_lite(self.image, start, hi):
            end = ins.end
            mn = ins.mnemonic
            if mn.startswith("j") or mn.startswith("loop"):
                t = ins.info.rel_target
                if t is not None and ins.address < t < hi:
                    reach = max(reach, t)
            if mn in ("(bad)", "int3") and ins.address > reach:
                end = ins.address
                break
            if mn in ("ret", "jmp") and ins.end > reach:
                break
        return (start, end) if end > rva else None

    def function_lite(self, begin: int, end: int) -> list[Lite]:
        """disasm_lite sweep of a function (cached)."""
        key = (begin, end)
        hit = self._funcs.get(key)
        if hit is not None:
            self._funcs.move_to_end(key)
            return hit
        insns = sweep_lite(self.image, begin, end)
        self._funcs[key] = insns
        self._addrs[key] = [x.address for x in insns]
        if len(self._funcs) > self.FUNC_CACHE:
            old, _ = self._funcs.popitem(last=False)
            self._addrs.pop(old, None)
        return insns

    def _addresses(self, b: tuple[int, int]) -> list[int]:
        self.function_lite(*b)
        return self._addrs[b]

    LOCAL_FULL = 0x4000     # functions up to this size are swept whole for boundary questions
    LOCAL_BACK = 256        # otherwise: bytes swept before the address (resynchronising window)

    def local_lite(self, rva: int) -> list[Lite]:
        """Instructions on reliable boundaries around rva (at least LOCAL_BACK bytes before it and
        32 after). Small functions are swept from their start; inside big functions two sweeps
        from different starting points must agree (x86 decoding resynchronises within a few
        instructions), which avoids decoding a 100 KB function to answer one question."""
        b = self.function_bounds(rva)
        lo = b[0] if b is not None else self.text_begin
        if b is not None and b[1] - b[0] <= self.LOCAL_FULL:
            return self.function_lite(*b)
        hi = min(self.text_end, rva + 32)
        s1 = max(lo, rva - self.LOCAL_BACK)
        first = sweep_lite(self.image, s1, hi)
        if s1 == lo:
            return first
        second = {x.address for x in sweep_lite(self.image, max(lo, s1 - 37), hi)}
        k = 0
        while k < len(first) and first[k].address not in second:
            k += 1
        return first[k:]

    def is_boundary(self, rva: int) -> bool:
        """True if a linear sweep of the containing code has an instruction starting at rva."""
        for x in self.local_lite(rva):
            if x.address == rva:
                return True
            if x.address > rva:
                break
        return False

    def insn_at(self, rva: int, strict: bool = True) -> Insn | None:
        """The instruction starting at rva, decoded in detail. strict: None unless rva is an
        instruction boundary of the containing function (when that function is known)."""
        if strict and self.function_bounds(rva) is not None and not self.is_boundary(rva):
            return None
        ins = decode(self.image, rva)
        return ins if ins is not None and not ins.bad else None

    def lite_containing(self, rva: int) -> Lite | None:
        if self.function_bounds(rva) is None:
            return None
        for x in self.local_lite(rva):
            if x.address <= rva < x.end:
                return x
            if x.address > rva:
                break
        return None

    def insn_containing(self, rva: int) -> Insn | None:
        """The instruction covering byte rva (the function sweep when known, else a local decode)."""
        lite = self.lite_containing(rva)
        if lite is not None:
            return decode(self.image, lite.address)
        for back in range(0, 15):
            ins = decode(self.image, rva - back)
            if ins is not None and not ins.bad and ins.end > rva:
                return ins
        return None

    def insns_before(self, rva: int, count: int) -> list[Insn]:
        """Up to count instructions ending right before rva (nearest first), from the containing
        function's sweep; [] when rva is not a known instruction boundary."""
        if count <= 0 or self.function_bounds(rva) is None:
            return []
        insns = self.local_lite(rva)
        addrs = [x.address for x in insns]
        i = bisect.bisect_left(addrs, rva)
        if i >= len(insns) or addrs[i] != rva:
            return []
        out = []
        for k in range(i - 1, max(-1, i - 1 - count), -1):
            ins = decode(self.image, insns[k].address)
            if ins is None or ins.bad or ins.end != (insns[k + 1].address):
                break
            out.append(ins)
        return out

    # -------------------------------------------------------------- imports and data
    @property
    def imports(self) -> dict[int, str]:
        """IAT slot RVA -> 'dll!name' (or 'dll!#ordinal')."""
        if self._imports is None:
            self._imports = parse_imports(self.image)
        return self._imports

    def string_at(self, rva: int, min_len: int = 4) -> str | None:
        """A NUL-terminated ASCII or UTF-16LE string at rva in non-executable data, else None."""
        img = self.image
        s = img.section_of(rva)
        if s is None or s.executable or not img.in_image(rva, 2):
            return None
        data = img.img[rva:rva + 512]
        n = data.find(b"\0")
        if n >= min_len and all(c in _PRINTABLE for c in data[:n]):
            return data[:n].decode("latin-1")
        chars = []
        for k in range(0, len(data) - 1, 2):
            lo, hi = data[k], data[k + 1]
            if lo == 0 and hi == 0:
                break
            if hi != 0 or lo not in _PRINTABLE:
                return None
            chars.append(chr(lo))
        else:
            return None
        return "".join(chars) if len(chars) >= min_len else None

    def find_strings(self, text: str, exact: bool = True) -> list[tuple[int, str]]:
        """(rva, encoding) of every occurrence of text in non-executable sections, as ASCII and as
        UTF-16LE. exact: the occurrence must be a whole NUL-terminated string."""
        out = []
        img = self.image
        for enc, data, unit in (("ascii", text.encode("latin-1", "replace"), 1),
                                ("utf16", text.encode("utf-16-le"), 2)):
            needle = data + (b"\0" * unit if exact else b"")
            for s in img.sections:
                if s.executable:
                    continue
                begin, end = s.va, min(s.va + max(s.vsize, s.rsize), len(img.img))
                pos = begin
                while True:
                    k = img.img.find(needle, pos, end)
                    if k < 0:
                        break
                    pos = k + 1
                    if unit == 2 and k % 2:
                        continue
                    if exact and k > begin and img.img[k - unit:k] != b"\0" * unit:
                        continue
                    out.append((k, enc))
        return sorted(out)

    def callee_id(self, target: int) -> str:
        """Identity of a call target that survives rebuilds: 'imp:dll!name' for import thunks,
        else the robustly masked bytes of its first instructions."""
        cid = self._callee_ids.get(target)
        if cid is not None:
            return cid
        toks: list[int] = []
        pos = target
        cid = "?"
        for n in range(4):
            i = decode(self.image, pos)
            if i is None or i.bad:
                break
            if n == 0 and i.mnemonic == "jmp" and i.rip and i.target in self.imports:
                cid = "imp:" + self.imports[i.target]
                break
            toks += mask_insn(self.image, i, robust=True)
            pos = i.end
            if i.is_ret or i.is_uncond_jump or len(toks) >= 16:
                break
        if cid == "?" and toks:
            cid = "fn:" + tokens_text(toks[:16])
        self._callee_ids[target] = cid
        return cid


_INDEXES: "weakref.WeakKeyDictionary[PEImage, ImageIndex]" = weakref.WeakKeyDictionary()


def index(image: PEImage) -> ImageIndex:
    """The cached ImageIndex of an image."""
    idx = _INDEXES.get(image)
    if idx is None:
        idx = ImageIndex(image)
        _INDEXES[image] = idx
    return idx


def parse_imports(image: PEImage) -> dict[int, str]:
    """Import address table slots: RVA -> 'dll!name'."""
    d = image.directory(DIR_IMPORT)
    out: dict[int, str] = {}
    if not d.rva or not image.in_image(d.rva, 20):
        return out

    def cstr(rva: int) -> str:
        if not image.in_image(rva, 1):
            return ""
        end = image.img.find(b"\0", rva, rva + 512)
        return image.img[rva:end if end >= 0 else rva + 512].decode("latin-1")

    pos = d.rva
    while image.in_image(pos, 20):
        oft, _ts, _fc, name_rva, ft = struct.unpack_from("<IIIII", image.img, pos)
        if not (oft or name_rva or ft):
            break
        dll = cstr(name_rva).lower()
        thunks = oft or ft
        for i in range(65536):
            if not image.in_image(thunks + 8 * i, 8):
                break
            v = image.u64(thunks + 8 * i)
            if v == 0:
                break
            name = "#%d" % (v & 0xFFFF) if v >> 63 else cstr((v & 0x7FFFFFFF) + 2)
            out[ft + 8 * i] = "%s!%s" % (dll, name)
        pos += 20
    return out


# ------------------------------------------------------------------ function fingerprints
@dataclass
class FuncPrint:
    """Build-independent description of a function (or a window of code)."""
    begin: int
    end: int
    shapes: list = field(default_factory=list)        # instruction shapes in order
    consts: frozenset = frozenset()                   # immediates and read-only constants
    strings: frozenset = frozenset()                  # referenced strings
    calls: frozenset = frozenset()                    # callee identities (imports, prologue masks)
    ncalls: int = 0

    @property
    def size(self) -> int:
        return self.end - self.begin


def fingerprint(idx: ImageIndex, begin: int, end: int, insns: list[Lite] | None = None) -> FuncPrint:
    """Fingerprint of the code in [begin, end): instruction shapes, constants (immediates and
    read-only data it loads), strings, imports and callee identities."""
    image = idx.image
    if insns is None:
        insns = idx.function_lite(begin, end)
    shapes, consts, strings, calls = [], set(), set(), set()
    ncalls = 0
    imports = idx.imports
    for ins in insns:
        info = ins.info
        shapes.append(info.shape)
        for v in info.imms:
            if abs(v) > 1 and not looks_like_va(image, v & 0xFFFFFFFFFFFFFFFF):
                consts.add("i:%x" % (v & 0xFFFFFFFFFFFFFFFF))
        t = info.rip_target
        if t is not None:
            if t in imports:
                calls.add("imp:" + imports[t])
            else:
                s = idx.string_at(t)
                if s is not None:
                    strings.add(s)
                else:
                    sec = image.section_of(t)
                    if sec is not None and not sec.writable and not sec.executable \
                            and info.mem_size in (4, 8, 16):
                        consts.add("c:" + image.img[t:t + info.mem_size].hex())
        if ins.mnemonic == "call":
            ncalls += 1
            if info.rel_target is not None:
                calls.add(idx.callee_id(info.rel_target))
    return FuncPrint(begin, end, shapes, frozenset(consts), frozenset(strings), frozenset(calls), ncalls)


def seq_ratio(a: list, b: list, cap: int = 3000) -> float:
    """Similarity of two shape sequences (difflib ratio; very long ones are compared by the
    multiset overlap of their shapes plus the ratio of their heads)."""
    if not a and not b:
        return 1.0
    if not a or not b:
        return 0.0
    if len(a) > cap or len(b) > cap:
        ca, cb = Counter(a), Counter(b)
        multiset = 2.0 * sum((ca & cb).values()) / (len(a) + len(b))
        head = difflib.SequenceMatcher(None, a[:cap // 2], b[:cap // 2], autojunk=False).ratio()
        return 0.5 * multiset + 0.5 * head
    return difflib.SequenceMatcher(None, a, b, autojunk=False).ratio()


def _jaccard(a: frozenset, b: frozenset) -> float:
    if not a and not b:
        return 1.0
    return len(a & b) / float(len(a | b))


def similarity(a: FuncPrint, b: FuncPrint) -> float:
    """0..1 similarity of two fingerprints (shape sequence 55 %, strings / calls / constants by
    set overlap when present, size ratio)."""
    parts = [(0.55, seq_ratio(a.shapes, b.shapes))]
    for w, sa, sb in ((0.15, a.strings, b.strings), (0.15, a.calls, b.calls), (0.10, a.consts, b.consts)):
        if sa or sb:
            parts.append((w, _jaccard(sa, sb)))
    if a.size and b.size:
        parts.append((0.05, min(a.size, b.size) / float(max(a.size, b.size))))
    return sum(w * v for w, v in parts) / sum(w for w, _ in parts)
