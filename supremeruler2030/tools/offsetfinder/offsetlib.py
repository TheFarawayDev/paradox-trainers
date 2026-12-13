"""Shared helpers for the Paradox offset-finder scripts.

Everything here works on the game executable on disk (no running game needed):
PE image mapping, IDA-style pattern scanning, the sigs.ini parser and a static
implementation of the resolve DSL documented in src/core/core.h.

All addresses handled by these tools are RVAs unless a name says otherwise.
"""
from __future__ import annotations

import bisect
import os
import re
import struct
import sys
from dataclasses import dataclass, field

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_DIR = os.path.normpath(os.path.join(TOOLS_DIR, "..", ".."))

DEFAULT_EXE = r"C:/Program Files (x86)/Steam/steamapps/common/Supreme Ruler 2030/SupremeRuler2030.exe"
DEFAULT_SIGS = os.path.join(REPO_DIR, "data", "sigs.ini")
DEFAULT_CACHE = os.path.join(TOOLS_DIR, "cache")

ENV_EXE = "SR2030_EXE"
ENV_INDEX = "SR2030_IDX"
ENV_SIGS = "PARADOX_SIGS"

INDEX_VERSION = 2


def die(msg: str, code: int = 2) -> "None":
    sys.stderr.write("error: %s\n" % msg)
    sys.exit(code)


def run_main(fn) -> None:
    """Run a script entry point (its int return value is the exit code); exit quietly when the
    output pipe is closed (e.g. '| head')."""
    try:
        rc = fn()
        sys.stdout.flush()
        if isinstance(rc, int):
            sys.exit(rc)
    except KeyboardInterrupt:
        sys.exit(130)
    except (BrokenPipeError, OSError) as e:
        if isinstance(e, BrokenPipeError) or getattr(e, "errno", None) == 22:
            try:
                os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())
            except OSError:
                pass
            sys.exit(0)
        raise


def default_exe() -> str:
    return os.environ.get(ENV_EXE) or DEFAULT_EXE


def default_sigs() -> str:
    return os.environ.get(ENV_SIGS) or DEFAULT_SIGS


def require_modules():
    """Import pefile + capstone with a friendly message if they are missing."""
    try:
        import pefile  # noqa: F401
        import capstone  # noqa: F401
    except ImportError as e:
        die("%s\n  install the requirements first:  python -m pip install -r %s"
            % (e, os.path.join(TOOLS_DIR, "requirements.txt")))


def parse_int(text: str) -> int:
    text = text.strip().replace("_", "")
    neg = text.startswith("-")
    if neg or text.startswith("+"):
        text = text[1:]
    v = int(text, 16) if text.lower().startswith("0x") else int(text, 10)
    return -v if neg else v


def parse_rva(text: str) -> int:
    """Addresses typed on the command line are hex (with or without 0x)."""
    t = text.strip().replace("`", "").replace("_", "")
    if t.lower().startswith("0x"):
        t = t[2:]
    return int(t, 16)


# ------------------------------------------------------------------ colours
class C:
    on = False
    RESET = GREEN = YELLOW = RED = CYAN = DIM = BOLD = ""

    @classmethod
    def enable(cls, force: bool | None = None):
        want = force if force is not None else (sys.stdout.isatty() and not os.environ.get("NO_COLOR"))
        if want and os.name == "nt":
            try:  # enable ANSI escapes on classic Windows consoles
                import ctypes
                k = ctypes.windll.kernel32
                h = k.GetStdHandle(-11)
                mode = ctypes.c_uint32()
                if k.GetConsoleMode(h, ctypes.byref(mode)):
                    k.SetConsoleMode(h, mode.value | 0x0004)
            except Exception:
                pass
        if want:
            cls.on = True
            cls.RESET, cls.GREEN, cls.YELLOW, cls.RED = "\x1b[0m", "\x1b[32m", "\x1b[33m", "\x1b[31m"
            cls.CYAN, cls.DIM, cls.BOLD = "\x1b[36m", "\x1b[2m", "\x1b[1m"


# ------------------------------------------------------------------ PE image
@dataclass
class Section:
    name: str
    va: int
    vsize: int
    rsize: int
    chars: int

    @property
    def end(self) -> int:
        return self.va + max(self.vsize, self.rsize)

    @property
    def executable(self) -> bool:
        return bool(self.chars & 0x20000000)

    @property
    def writable(self) -> bool:
        return bool(self.chars & 0x80000000)


class Image:
    """The executable mapped as it would be in memory (sections at their RVAs)."""

    def __init__(self, path: str):
        require_modules()
        import pefile
        if not os.path.isfile(path):
            die("game executable not found: %s\n  pass --exe <path> or set %s" % (path, ENV_EXE))
        self.path = os.path.abspath(path)
        self.file_size = os.path.getsize(path)
        pe = pefile.PE(path, fast_load=True)
        if pe.FILE_HEADER.Machine != 0x8664:
            die("%s is not an x64 executable (machine 0x%X)" % (path, pe.FILE_HEADER.Machine))
        self.pe = pe
        self.base = pe.OPTIONAL_HEADER.ImageBase
        self.size_of_image = pe.OPTIONAL_HEADER.SizeOfImage
        self.timestamp = pe.FILE_HEADER.TimeDateStamp
        self.sections = [Section(s.Name.rstrip(b"\0").decode(errors="replace"), s.VirtualAddress,
                                 s.Misc_VirtualSize, s.SizeOfRawData, s.Characteristics)
                         for s in pe.sections]
        img = pe.get_memory_mapped_image()
        if len(img) < self.size_of_image:  # zero-fill trailing .bss so reads behave like memory
            img = img + b"\0" * (self.size_of_image - len(img))
        self.img = img
        self._funcs = None
        self._starts = None

    # sections ----------------------------------------------------------
    def section_of(self, rva: int) -> Section | None:
        for s in self.sections:
            if s.va <= rva < s.end:
                return s
        return None

    def section_name(self, rva: int) -> str:
        s = self.section_of(rva)
        return s.name if s else "?"

    def code_ranges(self):
        return [(s.va, s.va + s.vsize) for s in self.sections if s.executable]

    def text(self):
        """(begin, end) RVAs of the range the DLL scans: the section named exactly '.text', else the
        first code section (mem::Game in src/core/memory.cpp)."""
        sec = next((s for s in self.sections if s.name == ".text"), None) \
            or next((s for s in self.sections if s.chars & 0x20), None)  # IMAGE_SCN_CNT_CODE
        if sec is None:
            die("%s has no code section" % self.path)
        begin = sec.va
        return begin, min(begin + (sec.vsize or sec.rsize), self.size_of_image)

    def is_static(self, rva: int, n: int) -> bool:
        """True if [rva, rva+n) holds data that is known on disk (read-only, initialised)."""
        s = self.section_of(rva)
        return bool(s and not s.writable and rva + n <= s.va + s.rsize)

    def in_image(self, rva: int, n: int = 1) -> bool:
        return 0 <= rva and rva + n <= self.size_of_image

    # reads ---------------------------------------------------------------
    def read(self, rva: int, n: int) -> bytes:
        if not self.in_image(rva, n):
            raise ResolveError("read of %d bytes at RVA 0x%X is outside the image" % (n, rva))
        return self.img[rva:rva + n]

    def i32(self, rva: int) -> int:
        return struct.unpack("<i", self.read(rva, 4))[0]

    def u64(self, rva: int) -> int:
        return struct.unpack("<Q", self.read(rva, 8))[0]

    # functions (.pdata) --------------------------------------------------
    def functions(self):
        """Sorted unique (begin, end) RVAs from the exception directory."""
        if self._funcs is None:
            dd = self.pe.OPTIONAL_HEADER.DATA_DIRECTORY[3]  # IMAGE_DIRECTORY_ENTRY_EXCEPTION
            out = set()
            raw = self.img[dd.VirtualAddress:dd.VirtualAddress + dd.Size]
            for off in range(0, len(raw) - 11, 12):
                b, e, _u = struct.unpack_from("<III", raw, off)
                if b and e > b:
                    out.add((b, e))
            self._funcs = sorted(out)
            self._starts = [f[0] for f in self._funcs]
        return self._funcs

    def function_of(self, rva: int):
        funcs = self.functions()
        i = bisect.bisect_right(self._starts, rva) - 1
        while i >= 0:
            b, e = funcs[i]
            if b <= rva < e:
                return funcs[i]
            if rva - b > 0x100000:
                break
            i -= 1
        return None

    # pattern scanning ----------------------------------------------------
    def scan(self, pattern: "Pattern", limit: int = 64):
        """Matches (RVAs) in .text - the range the DLL scans - overlapping matches included."""
        begin, end = self.text()
        hits = []
        for m in pattern.regex().finditer(self.img, begin, end):
            hits.append(m.start())
            if len(hits) >= limit:
                break
        return hits


# ------------------------------------------------------------------ patterns
class PatternError(ValueError):
    pass


class Pattern:
    """IDA-style pattern: "48 8B 05 ? ? ? ? 48 85 C0". Same rules as mem::ParsePattern: tokens are
    separated by spaces/tabs/commas, '?' or '??' is one wildcard byte ('????' two), a token may hold
    several bytes ("488B05") and an optional 0x prefix."""

    def __init__(self, text: str):
        toks = []
        for t in re.split(r"[\s,]+", text.strip()):
            if not t:
                continue
            if set(t) == {"?"}:
                toks += [-1] * (1 if len(t) <= 2 else (len(t) + 1) // 2)
                continue
            h = t[2:] if t[:2].lower() == "0x" else t
            if not h or len(h) % 2 or not re.fullmatch(r"[0-9a-fA-F]+", h):
                raise PatternError("bad token %r (expected hex bytes or ?)" % t)
            toks += list(bytes.fromhex(h))
        if not any(t >= 0 for t in toks):
            raise PatternError("empty or all-wildcard pattern")
        self.tokens = toks
        self._rx = None

    def regex(self):
        if self._rx is None:
            body = b"".join(b"." if t < 0 else re.escape(bytes([t])) for t in self.tokens)
            self._rx = re.compile(b"(?=" + body + b")", re.S)
        return self._rx

    def __str__(self):
        return " ".join("?" if t < 0 else "%02X" % t for t in self.tokens)


# ------------------------------------------------------------------ resolve DSL
class ResolveError(Exception):
    pass


IMM_STEPS = {"i8": ("<b", 1), "u8": ("<B", 1), "i16": ("<h", 2), "u16": ("<H", 2),
             "i32": ("<i", 4), "u32": ("<I", 4)}
_RIP_RX = re.compile(r"^rip4(?:\+(0x[0-9a-fA-F]+|\d+))?$")


@dataclass
class Resolved:
    value: int            # RVA (address kind) or plain integer (value kind)
    is_value: bool
    deferred: bool = False  # stopped at a deref of runtime data; value = address that is dereferenced
    note: str = ""


def resolve(image: Image, match_rva: int, steps: str, is_value: bool, manual_rva: int = 0) -> Resolved:
    """Static resolve of a signature. Same semantics as sigs::Resolve in the DLL, except that a
    'deref' of writable/uninitialised data cannot be known on disk and stops early (deferred)."""
    cur = match_rva
    toks = steps.split()
    for i, raw in enumerate(toks):
        t = raw.lower()
        if t[0] in "+-":
            try:
                cur += parse_int(t)
            except ValueError:
                raise ResolveError("bad offset step %r" % raw) from None
            continue
        m = _RIP_RX.match(t)
        if m:
            extra = parse_int(m.group(1)) if m.group(1) else 0
            if extra > 16:
                raise ResolveError("bad step %r (rip4+K allows K <= 16)" % raw)
            cur = cur + 4 + extra + image.i32(cur)
            continue
        if t == "call":
            op = image.read(cur, 1)[0]
            if op not in (0xE8, 0xE9):
                raise ResolveError("'call' at RVA 0x%X expects E8/E9, found %02X" % (cur, op))
            cur = cur + 5 + image.i32(cur + 1)
            continue
        if t == "deref":
            if not image.in_image(cur, 8):
                raise ResolveError("deref at RVA 0x%X is outside the image" % cur)
            if not image.is_static(cur, 8):
                rest = " ".join(toks[i + 1:])
                note = "deref of %s data at RVA 0x%X happens at runtime" % (image.section_name(cur), cur)
                if rest:
                    note += " (then: %s)" % rest
                return Resolved(cur, False, True, note)
            ptr = image.u64(cur)
            if not (image.base <= ptr < image.base + image.size_of_image):
                raise ResolveError("deref at RVA 0x%X gives 0x%X, outside the image" % (cur, ptr))
            cur = ptr - image.base
            continue
        if t in IMM_STEPS:
            fmt, n = IMM_STEPS[t]
            v = struct.unpack(fmt, image.read(cur, n))[0]
            if i != len(toks) - 1:
                raise ResolveError("'%s' must be the last step" % raw)
            if not is_value:
                raise ResolveError("'%s' reads a value but kind=address" % raw)
            return Resolved(v, True)
        if t == "rva":
            if not manual_rva:
                raise ResolveError("'rva' step needs an rva = key")
            cur = manual_rva
            continue
        raise ResolveError("unknown step %r" % raw)
    if is_value:
        raise ResolveError("kind=value needs a final i8/u8/i16/u16/i32/u32 step")
    if not image.in_image(cur):
        raise ResolveError("result RVA 0x%X is outside the image" % cur)
    return Resolved(cur, False)


# ------------------------------------------------------------------ sigs.ini
KNOWN_KEYS = {"group", "desc", "pattern", "resolve", "kind", "required", "rva"}


@dataclass
class SigEntry:
    name: str
    line: int
    group: str = ""
    desc: str = ""
    pattern: str = ""
    resolve: str = ""
    is_value: bool = False
    required: bool = False
    manual_rva: int = 0
    problems: list = field(default_factory=list)


def parse_value(raw: str) -> str:
    """Same as ParseValue in sigs.cpp: "quoted" (with \\" and \\\\ escapes) or bare text where a ';'
    at the start or after whitespace begins a comment."""
    v = raw.strip()
    if v.startswith('"'):
        out, i = [], 1
        while i < len(v):
            c = v[i]
            if c == "\\" and i + 1 < len(v) and v[i + 1] in '"\\':
                out.append(v[i + 1])
                i += 2
                continue
            if c == '"':
                break
            out.append(c)
            i += 1
        return "".join(out)
    for i, c in enumerate(v):
        if c == ";" and (i == 0 or v[i - 1].isspace()):
            return v[:i].strip()
    return v


def encode_value(v: str) -> str:
    """Same as EncodeValue in sigs.cpp: quote values that parse_value would otherwise change."""
    v = v.replace("\r", " ").replace("\n", " ")
    if ";" in v or v.startswith('"') or (v and (v[0].isspace() or v[-1].isspace())):
        return '"' + v.replace("\\", "\\\\").replace('"', '\\"') + '"'
    return v


def load_sigs(path: str):
    """Parse sigs.ini. Returns (entries, warnings)."""
    if not os.path.isfile(path):
        die("signature file not found: %s\n  pass --sigs <path> or set %s" % (path, ENV_SIGS))
    entries, warnings = [], []
    cur = None
    with open(path, "r", encoding="utf-8-sig", errors="replace") as f:
        for n, raw in enumerate(f, 1):
            s = raw.strip()
            if not s or s[0] in ";#":
                continue
            if s.startswith("["):
                close = s.find("]")
                name = s[1:close].strip() if close > 0 else ""
                if not name:
                    warnings.append("line %d: bad section header" % n)
                    cur = None
                    continue
                for old in [e for e in entries if e.name.lower() == name.lower()]:
                    warnings.append("line %d: duplicate [%s] (line %d); the later one wins" % (n, name, old.line))
                    entries.remove(old)
                cur = SigEntry(name, n)
                entries.append(cur)
                continue
            if "=" not in s:
                warnings.append("line %d: expected 'key = value': %s" % (n, s))
                continue
            if cur is None:
                warnings.append("line %d: key outside of a [section] ignored" % n)
                continue
            k, v = s.split("=", 1)
            k, v = k.strip().lower(), parse_value(v)
            if k == "group":
                cur.group = v
            elif k == "desc":
                cur.desc = v
            elif k == "pattern":
                cur.pattern = v
            elif k == "resolve":
                cur.resolve = v
            elif k == "kind":
                if v.lower() not in ("address", "value", ""):
                    cur.problems.append("kind must be address or value, got %r" % v)
                cur.is_value = v.lower() == "value"
            elif k == "required":
                cur.required = v.lower() in ("1", "true", "yes", "on")
            elif k == "rva":
                try:
                    cur.manual_rva = parse_int(v) if v else 0
                except ValueError:
                    cur.problems.append("bad rva %r" % v)
            else:
                warnings.append("line %d: unknown key %r in [%s]" % (n, k, cur.name))
    return entries, warnings


# ------------------------------------------------------------------ signature maker
def disasm(image: Image, rva: int, length: int):
    import capstone
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    return md.disasm(image.img[rva:rva + length], rva)


def _is_rel_branch(ins) -> bool:
    import capstone
    from capstone.x86 import X86_OP_IMM
    if ins.group(capstone.CS_GRP_BRANCH_RELATIVE):
        return True
    return (ins.mnemonic == "call" or ins.mnemonic.startswith("j") or ins.mnemonic.startswith("loop")) \
        and any(op.type == X86_OP_IMM for op in ins.operands)


def _rip_operand(ins) -> bool:
    from capstone.x86 import X86_OP_MEM, X86_REG_RIP
    return any(op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP for op in ins.operands)


def insn_tokens(ins):
    """Byte tokens of one instruction with position-dependent fields wildcarded."""
    toks = [b for b in ins.bytes]
    if _rip_operand(ins) and ins.disp_size:
        for k in range(ins.disp_offset, ins.disp_offset + ins.disp_size):
            toks[k] = -1
    if _is_rel_branch(ins) and ins.imm_size:
        for k in range(ins.imm_offset, ins.imm_offset + ins.imm_size):
            toks[k] = -1
    return toks


def instruction_starts_before(image: Image, rva: int, count: int):
    """Up to 'count' instruction addresses before rva, found by disassembling from the function start."""
    f = image.function_of(rva)
    if not f or rva == f[0]:
        return []
    insns = [(ins.address, ins.size) for ins in disasm(image, f[0], rva - f[0])]
    # The decode must land exactly on rva, or the earlier starts are not instruction boundaries.
    if not insns or insns[-1][0] + insns[-1][1] != rva:
        return []
    return [a for a, _ in insns[-count:]][::-1]


def make_signature(image: Image, rva: int, max_len: int = 64, back: int = 6, wild=None):
    """Shortest unique pattern covering the instruction at rva. Grows forward first; if that is not
    unique within max_len, starts up to 'back' instructions earlier. 'wild' = (offset, size) relative
    to rva of extra bytes to wildcard (the value a kind=value signature reads must not be part of
    its own pattern, or the signature breaks exactly when that value changes).
    Returns (pattern_text, start_rva, matches)."""
    starts = [rva] + instruction_starts_before(image, rva, back)
    wbytes = image.img[rva + wild[0]:rva + wild[0] + wild[1]] if wild else b""
    best = None
    for start in starts:
        toks = []
        for ins in disasm(image, start, max_len + 16):
            itoks = insn_tokens(ins)
            if wild:
                for k in range(wild[1]):
                    pos = rva + wild[0] + k - ins.address
                    if 0 <= pos < len(itoks):
                        itoks[pos] = -1
                # the same field is often touched by neighbouring instructions: hide those too
                for off, size in ((ins.disp_offset, ins.disp_size), (ins.imm_offset, ins.imm_size)):
                    if size == len(wbytes) and bytes(ins.bytes[off:off + size]) == wbytes:
                        for k in range(off, off + size):
                            itoks[k] = -1
            toks += itoks
            if ins.address + ins.size <= rva:
                continue  # must cover the target instruction
            trimmed = list(toks)
            while trimmed and trimmed[-1] == -1:
                trimmed.pop()
            if sum(1 for t in trimmed if t >= 0) < 5:
                continue
            pat = Pattern(" ".join("?" if t < 0 else "%02X" % t for t in trimmed))
            hits = image.scan(pat, limit=4)
            if len(hits) == 1:
                return str(pat), start, 1
            best = (str(pat), start, len(hits))
            if len(toks) >= max_len:
                break
    return best if best else ("", rva, 0)
