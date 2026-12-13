"""Access tracer: "find out what writes / accesses / executes this address".

Uses x64 hardware breakpoints (debug registers DR0-DR3, DR7) through the Win32 debug API:

    hits = find_accesses(pid, address, size=8, mode="write", duration=5.0)
    for h in hits:
        print(h.symbol, h.access, h.count, h.text)          # target.exe+0x1FF3 write 20 movsd ...
        print(h.base_reg, h.index_reg, hex(h.struct_offset)) # rdx rcx 0x18  -> the struct field offset

How it works
  * DebugActiveProcess attaches; DebugSetProcessKillOnExit(FALSE) is set at once so the target
    survives even if this tool dies. The debug loop runs on the calling thread (a Win32 rule).
  * Every thread gets the breakpoint in its debug registers when the attach (or a later
    CREATE_THREAD_DEBUG_EVENT) reports it. The watched range is split into up to four naturally
    aligned slots of 1/2/4/8 bytes.
  * Modes: "write" (DR7 RW=01), "access" (RW=11, reads and writes) and "execute" (RW=00: who calls
    a function; the hit is grouped by the caller found through the return address at [rsp]).
  * Data breakpoints trap AFTER the instruction, so RIP is the next instruction. The accessing
    instruction is found by decoding forward from the function start (.pdata of the module) when
    possible, otherwise by a scored backward search that checks the memory operand of every
    candidate against the watched address using the register snapshot.
  * For every unique instruction the memory operand is broken down ([rdx + rcx + 0x18] -> base rdx,
    index rcx, displacement 0x18), which yields the struct offset of the watched field and the
    address of the object that holds it.
  * Whatever happens (time out, hit limit, stop_event, Ctrl+C, Ctrl+Break, console close, error)
    the breakpoints are removed from every thread, pending debug events are drained, and
    DebugActiveProcessStop detaches, so the target keeps running.

Recovery: if this tool is killed during a trace (Task Manager, a crash of Python itself), nothing
can remove the breakpoints and the target keeps them in its debug registers; without a debugger
attached its next access to the watched address raises an exception it does not expect (usually a
crash). clear_debug_registers(pid) / 'paradox-re access clear -p GAME' sets DR0-DR3 and DR7 to 0 in
every thread, so the game can go on without a restart.

Safety: only processes allowed by the PARADOX_RE_DENY list (see process.check_allowed) can be traced;
the current process is refused.
"""
from __future__ import annotations

import bisect
import ctypes
import ctypes.wintypes as wt
import json
import os
import signal
import struct
import sys
import threading
import time
from contextlib import contextmanager
from dataclasses import dataclass, field
from typing import Callable, Sequence

from . import winapi as w
from .process import (Process, ProcessError, add_target_argument, check_allowed, open_from_args,
                      process_name)
from .util import ExamplesFormatter, ParadoxError, bytes_to_hex, fmt_addr, fmt_hex, print_kv, print_table

MODES = ("write", "access", "execute")
_MODE_ALIASES = {"w": "write", "write": "write", "a": "access", "access": "access", "rw": "access",
                 "readwrite": "access", "read": "access", "x": "execute", "exec": "execute",
                 "execute": "execute"}

# ------------------------------------------------------------------ Win32 debug API (local)
_k32 = ctypes.WinDLL("kernel32", use_last_error=True)


def _proto(name, restype, *argtypes):
    fn = getattr(_k32, name)
    fn.restype = restype
    fn.argtypes = list(argtypes)
    return fn


DEBUG_ONLY_THIS_PROCESS = 0
EXCEPTION_DEBUG_EVENT = 1
CREATE_THREAD_DEBUG_EVENT = 2
CREATE_PROCESS_DEBUG_EVENT = 3
EXIT_THREAD_DEBUG_EVENT = 4
EXIT_PROCESS_DEBUG_EVENT = 5
LOAD_DLL_DEBUG_EVENT = 6
UNLOAD_DLL_DEBUG_EVENT = 7
OUTPUT_DEBUG_STRING_EVENT = 8
RIP_EVENT = 9

DBG_CONTINUE = 0x00010002
DBG_EXCEPTION_NOT_HANDLED = 0x80010001

EXCEPTION_BREAKPOINT = 0x80000003
EXCEPTION_SINGLE_STEP = 0x80000004
STATUS_WX86_BREAKPOINT = 0x4000001F
STATUS_WX86_SINGLE_STEP = 0x4000001E

ERROR_SEM_TIMEOUT = 121

CONTEXT_AMD64 = 0x00100000
CONTEXT_CONTROL = CONTEXT_AMD64 | 0x01
CONTEXT_INTEGER = CONTEXT_AMD64 | 0x02
CONTEXT_FLOATING_POINT = CONTEXT_AMD64 | 0x08
CONTEXT_DEBUG_REGISTERS = CONTEXT_AMD64 | 0x10
CONTEXT_FULL = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT

EFLAGS_RF = 0x10000   # resume flag: lets an execute breakpoint's instruction run once
DR6_BS = 0x4000       # Dr6 single-step bit: the trap came from EFLAGS.TF, not a breakpoint

THREAD_ACCESS = (w.THREAD_GET_CONTEXT | w.THREAD_SET_CONTEXT | w.THREAD_SUSPEND_RESUME
                 | w.THREAD_QUERY_LIMITED_INFORMATION)


class M128A(ctypes.Structure):
    _fields_ = [("Low", ctypes.c_uint64), ("High", ctypes.c_uint64)]


class CONTEXT(ctypes.Structure):
    """x64 CONTEXT (winnt.h), 0x4D0 bytes; must be 16-byte aligned (see _Context)."""
    _fields_ = ([("P%dHome" % i, ctypes.c_uint64) for i in range(1, 7)]
                + [("ContextFlags", wt.DWORD), ("MxCsr", wt.DWORD)]
                + [(n, wt.WORD) for n in ("SegCs", "SegDs", "SegEs", "SegFs", "SegGs", "SegSs")]
                + [("EFlags", wt.DWORD)]
                + [(n, ctypes.c_uint64) for n in ("Dr0", "Dr1", "Dr2", "Dr3", "Dr6", "Dr7")]
                + [(n, ctypes.c_uint64) for n in ("Rax", "Rcx", "Rdx", "Rbx", "Rsp", "Rbp", "Rsi", "Rdi",
                                                   "R8", "R9", "R10", "R11", "R12", "R13", "R14", "R15",
                                                   "Rip")]
                + [("FltSave", ctypes.c_ubyte * 512), ("VectorRegister", M128A * 26),
                   ("VectorControl", ctypes.c_uint64)]
                + [(n, ctypes.c_uint64) for n in ("DebugControl", "LastBranchToRip", "LastBranchFromRip",
                                                   "LastExceptionToRip", "LastExceptionFromRip")])


assert ctypes.sizeof(CONTEXT) == 0x4D0

_XMM_OFFSET = 160   # XmmRegisters inside XMM_SAVE_AREA32 (FltSave)


class DEBUG_EVENT(ctypes.Structure):
    """DEBUG_EVENT; the union (largest member EXCEPTION_DEBUG_INFO, 160 bytes) is decoded by hand."""
    _fields_ = [("dwDebugEventCode", wt.DWORD), ("dwProcessId", wt.DWORD), ("dwThreadId", wt.DWORD),
                ("_pad", wt.DWORD), ("u", ctypes.c_ubyte * 160)]


assert ctypes.sizeof(DEBUG_EVENT) == 176

DebugActiveProcess = _proto("DebugActiveProcess", wt.BOOL, wt.DWORD)
DebugActiveProcessStop = _proto("DebugActiveProcessStop", wt.BOOL, wt.DWORD)
DebugSetProcessKillOnExit = _proto("DebugSetProcessKillOnExit", wt.BOOL, wt.BOOL)
WaitForDebugEvent = _proto("WaitForDebugEvent", wt.BOOL, ctypes.POINTER(DEBUG_EVENT), wt.DWORD)
ContinueDebugEvent = _proto("ContinueDebugEvent", wt.BOOL, wt.DWORD, wt.DWORD, wt.DWORD)
GetThreadContext = _proto("GetThreadContext", wt.BOOL, wt.HANDLE, ctypes.c_void_p)
SetThreadContext = _proto("SetThreadContext", wt.BOOL, wt.HANDLE, ctypes.c_void_p)
SuspendThread = _proto("SuspendThread", wt.DWORD, wt.HANDLE)
ResumeThread = _proto("ResumeThread", wt.DWORD, wt.HANDLE)
OpenThread = _proto("OpenThread", wt.HANDLE, wt.DWORD, wt.BOOL, wt.DWORD)
CloseHandle = _proto("CloseHandle", wt.BOOL, wt.HANDLE)

_SUSPEND_FAILED = 0xFFFFFFFF


class _Context:
    """A 16-byte aligned CONTEXT buffer."""

    def __init__(self, flags: int):
        self._buf = ctypes.create_string_buffer(ctypes.sizeof(CONTEXT) + 16)
        addr = (ctypes.addressof(self._buf) + 15) & ~15
        self.c = CONTEXT.from_address(addr)
        self.ptr = ctypes.c_void_p(addr)
        self.c.ContextFlags = flags

    def get(self, h) -> bool:
        return bool(GetThreadContext(h, self.ptr))

    def set(self, h, flags: int | None = None) -> bool:
        if flags is not None:
            self.c.ContextFlags = flags
        return bool(SetThreadContext(h, self.ptr))


_GPRS = ("rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
         "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15")


def _regs_from_context(c: CONTEXT) -> dict:
    regs = {n: int(getattr(c, n.capitalize() if not n[1:].isdigit() else n.upper())) for n in _GPRS}
    regs["rip"] = int(c.Rip)
    regs["rflags"] = int(c.EFlags)
    raw = bytes(c.FltSave)
    for i in range(16):
        regs["xmm%d" % i] = int.from_bytes(raw[_XMM_OFFSET + 16 * i:_XMM_OFFSET + 16 * i + 16], "little")
    return regs


# ------------------------------------------------------------------ debug register planning
_LEN_BITS = {1: 0b00, 2: 0b01, 8: 0b10, 4: 0b11}
_RW_BITS = {"execute": 0b00, "write": 0b01, "access": 0b11}


def normalize_mode(mode: str) -> str:
    m = _MODE_ALIASES.get(str(mode).strip().lower())
    if m is None:
        raise ParadoxError("unknown access mode %r (use %s)" % (mode, ", ".join(MODES)))
    return m


def plan_slots(address: int, size: int, mode: str = "write") -> list[tuple[int, int]]:
    """Split [address, address+size) into naturally aligned (address, length) hardware slots.

    Execute breakpoints always use one 1-byte slot. Data breakpoints need lengths of 1, 2, 4 or 8
    bytes aligned to their length; at most four slots exist, so e.g. an unaligned 8-byte value may
    need two or three. Raises ParadoxError if the range cannot be covered."""
    mode = normalize_mode(mode)
    if address <= 0 or address >= 1 << 64:
        raise ParadoxError("bad breakpoint address %s" % fmt_hex(address))
    if mode == "execute":
        return [(address, 1)]
    if not 1 <= size <= 32:
        raise ParadoxError("watch size must be 1..32 bytes, got %d" % size)
    slots, a, end = [], address, address + size
    while a < end:
        for ln in (8, 4, 2, 1):
            if a % ln == 0 and a + ln <= end:
                slots.append((a, ln))
                a += ln
                break
    if len(slots) > 4:
        raise ParadoxError("%d bytes at %s need %d debug registers (only 4 exist); watch a smaller "
                           "or better aligned range" % (size, fmt_addr(address), len(slots)))
    return slots


def dr7_value(slots: Sequence[tuple[int, int]], mode: str) -> int:
    """DR7 with local-enable, RW and LEN bits for the given slots (slot i -> DRi)."""
    rw = _RW_BITS[normalize_mode(mode)]
    v = 0
    for i, (_a, ln) in enumerate(slots):
        v |= 1 << (2 * i)
        v |= (rw | (_LEN_BITS[ln] << 2)) << (16 + 4 * i)
    return v


# ------------------------------------------------------------------ disassembly helpers
_tls = threading.local()


def _cs():
    md = getattr(_tls, "md", None)
    if md is None:
        try:
            import capstone
        except ImportError as e:  # pragma: no cover - capstone is a hard requirement
            raise ParadoxError("the access tracer needs capstone (pip install capstone)") from e
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        md.detail = True
        _tls.md = md
    return md


def _decode(code: bytes, code_base: int, addr: int):
    """Decode one instruction at addr from a code window, or None."""
    off = addr - code_base
    if off < 0 or off >= len(code):
        return None
    for insn in _cs().disasm(code[off:off + 15], addr, 1):
        return insn
    return None


def _family_table() -> dict:
    t = {}
    for fam, names in {"rax": ("al", "ah", "ax", "eax"), "rbx": ("bl", "bh", "bx", "ebx"),
                       "rcx": ("cl", "ch", "cx", "ecx"), "rdx": ("dl", "dh", "dx", "edx"),
                       "rsi": ("sil", "si", "esi"), "rdi": ("dil", "di", "edi"),
                       "rbp": ("bpl", "bp", "ebp"), "rsp": ("spl", "sp", "esp"),
                       "rip": ("ip", "eip")}.items():
        t[fam] = fam
        for n in names:
            t[n] = fam
    for i in range(8, 16):
        r = "r%d" % i
        for n in (r, r + "b", r + "w", r + "d"):
            t[n] = r
    for i in range(32):
        for p in ("xmm", "ymm", "zmm"):
            t["%s%d" % (p, i)] = "xmm%d" % i
    return t


_FAMILY = _family_table()
_NO_MEMORY = {"lea", "nop", "prefetch", "prefetchw", "prefetcht0", "prefetcht1", "prefetcht2",
              "prefetchnta", "endbr64", "clflush", "clflushopt", "clwb"}
_IMPLICIT_MEMORY = {"push", "pop", "pushfq", "popfq", "pushf", "popf", "call", "ret", "enter", "leave",
                    "movsb", "movsw", "movsd", "movsq", "stosb", "stosw", "stosd", "stosq",
                    "lodsb", "lodsw", "lodsd", "lodsq", "scasb", "scasw", "scasd", "scasq",
                    "cmpsb", "cmpsw", "cmpsd", "cmpsq", "xlatb"}
_STRING_OPS = {m for m in _IMPLICIT_MEMORY if m[:4] in ("movs", "stos", "lods", "scas", "cmps")}

MATCH, MAYBE, NONE = 2, 1, 0


def _written_families(insn) -> set:
    try:
        _r, wr = insn.regs_access()
    except Exception:
        return set()
    return {_FAMILY.get(insn.reg_name(r), insn.reg_name(r)) for r in wr}


def _mem_operands(insn) -> list:
    from capstone import x86
    if insn.mnemonic in _NO_MEMORY:
        return []
    return [(i, op) for i, op in enumerate(insn.operands) if op.type == x86.X86_OP_MEM]


def _reg_value(insn, reg_id, regs, written):
    name = insn.reg_name(reg_id)
    fam = _FAMILY.get(name)
    if fam is None or fam == "rip" or fam in written or fam not in regs:
        return None
    v = regs[fam]
    if name.startswith("e") or name.endswith("d"):
        v &= 0xFFFFFFFF
    return v


def _effective_address(insn, op, regs: dict, written: set) -> int | None:
    """EA of a memory operand from the register snapshot, or None when it cannot be trusted (a
    register the instruction itself overwrote, fs/gs segment, unknown register)."""
    m = op.mem
    if m.segment and insn.reg_name(m.segment) in ("fs", "gs"):
        return None
    ea = m.disp
    if m.base:
        if insn.reg_name(m.base) in ("rip", "eip"):
            ea += insn.address + insn.size
        else:
            v = _reg_value(insn, m.base, regs, written)
            if v is None:
                return None
            ea += v
    if m.index:
        v = _reg_value(insn, m.index, regs, written)
        if v is None:
            return None
        ea += v * m.scale
    return ea & 0xFFFFFFFFFFFFFFFF


def _memory_relation(insn, regs: dict, lo: int, hi: int) -> tuple[int, int | None, int | None]:
    """How an instruction relates to the watched range [lo, hi).

    Returns (relation, operand index, effective address): MATCH when a memory operand provably
    overlaps the range, MAYBE when it accesses memory at an address that cannot be computed from the
    post-instruction registers, NONE when it accesses no memory or provably other memory."""
    ops = _mem_operands(insn)
    if not ops:
        return (MAYBE, None, None) if insn.mnemonic in _IMPLICIT_MEMORY else (NONE, None, None)
    written = _written_families(insn)
    unknown = None
    for idx, op in ops:
        ea = _effective_address(insn, op, regs, written)
        if ea is None:
            if unknown is None:
                unknown = idx
            continue
        if ea < hi and ea + max(op.size, 1) > lo:
            return MATCH, idx, ea
    if unknown is not None:
        return MAYBE, unknown, None
    return NONE, None, None


def _sync_count(code: bytes, code_base: int, start: int, span: int = 32) -> int:
    """How many decode start points in [start-span, start) run linearly into 'start' (a measure of
    how plausible it is that an instruction begins there)."""
    n = 0
    for s in range(max(code_base, start - span), start):
        a = s
        while a < start:
            insn = _decode(code, code_base, a)
            if insn is None:
                break
            a += insn.size
        if a == start:
            n += 1
    return n


def locate_accessing_instruction(code: bytes, code_base: int, rip: int, regs: dict, lo: int, hi: int,
                                 func_start: int | None = None):
    """Find the instruction that caused a data breakpoint trap.

    code/code_base  code window read from the target (must cover rip-15 .. rip+15, and func_start..rip
                    if func_start is given)
    rip             RIP reported by the trap (the instruction after the access)
    regs            register snapshot at the trap (post-instruction values)
    lo, hi          the watched range
    func_start      start of the containing function (.pdata) if known

    Returns (capstone instruction or None, method) with method "function" (decoded forward from the
    function start), "heuristic" (scored backward search), "string" (rep string op still at RIP)
    or "unknown"."""
    if func_start is not None and code_base <= func_start < rip:
        a, prev = func_start, None
        while a < rip:
            insn = _decode(code, code_base, a)
            if insn is None:
                break
            prev, a = insn, a + insn.size
        if a == rip and prev is not None and _memory_relation(prev, regs, lo, hi)[0] != NONE:
            return prev, "function"
    best, best_score = None, None
    for k in range(1, 16):
        start = rip - k
        if start < code_base:
            break
        insn = _decode(code, code_base, start)
        if insn is None or insn.size != k:
            continue
        rel = _memory_relation(insn, regs, lo, hi)[0]
        if rel == NONE:
            continue
        score = (100 if rel == MATCH else 40) + _sync_count(code, code_base, start)
        if best_score is None or score > best_score:
            best, best_score = insn, score
    # rep-prefixed string instructions trap between iterations with RIP still on the instruction
    cur = _decode(code, code_base, rip)
    if cur is not None and cur.mnemonic.startswith("rep") and cur.mnemonic.split()[-1] in _STRING_OPS:
        if best_score is None or best_score < 100:
            return cur, "string"
    if best is not None:
        return best, "heuristic"
    return None, "unknown"


def _split_operands(op_str: str) -> list[str]:
    parts, depth, cur = [], 0, []
    for ch in op_str:
        if ch == "[":
            depth += 1
        elif ch == "]":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    if cur:
        parts.append("".join(cur).strip())
    return parts


def analyze_operand(insn, regs: dict, lo: int, hi: int) -> dict:
    """Break down the memory operand that touched [lo, hi).

    Keys: operand (text), base_reg, index_reg, scale, disp, effective_address (None if not
    computable), struct_offset (offset of 'lo' relative to base + index*scale), object_address
    (lo - struct_offset), offset_exact (registers were trustworthy), rip_relative."""
    out = {"operand": "", "base_reg": None, "index_reg": None, "scale": 1, "disp": 0,
           "effective_address": None, "struct_offset": None, "object_address": None,
           "offset_exact": False, "rip_relative": False}
    ops = _mem_operands(insn)
    if not ops:
        return out
    rel, idx, ea = _memory_relation(insn, regs, lo, hi)
    if idx is None:
        idx = ops[0][0]
    op = insn.operands[idx]
    texts = _split_operands(insn.op_str)
    if idx < len(texts):
        out["operand"] = texts[idx]
    m = op.mem
    base = insn.reg_name(m.base) if m.base else None
    index = insn.reg_name(m.index) if m.index else None
    out.update(base_reg=base, index_reg=index, scale=m.scale, disp=m.disp)
    if base in ("rip", "eip"):
        out["rip_relative"] = True
        out["effective_address"] = (insn.address + insn.size + m.disp) & 0xFFFFFFFFFFFFFFFF
        return out
    if ea is None and rel != MATCH:
        ea = _effective_address(insn, op, regs, _written_families(insn))
        if ea is not None and not (ea < hi and ea + max(op.size, 1) > lo):
            ea = None
    out["effective_address"] = ea
    if base is None and index is None:
        return out          # absolute address: no object
    if ea is not None:
        out["struct_offset"] = m.disp + (lo - ea)
        out["offset_exact"] = True
    else:
        out["struct_offset"] = m.disp      # assume the access starts at the watched address
    out["object_address"] = (lo - out["struct_offset"]) & 0xFFFFFFFFFFFFFFFF
    return out


def _context_from(code: bytes, code_base: int, addr: int, before: int, after: int,
                  func_start: int | None = None) -> list[tuple[int, bytes, str]]:
    """Instructions around addr: up to 'before' preceding ones (found by decoding from the function
    start or from the earliest start point that runs into addr), addr itself and 'after' following."""
    prev: list = []
    starts = []
    if func_start is not None and code_base <= func_start <= addr:
        starts.append(func_start)
    starts += list(range(max(code_base, addr - 64), addr))
    for s in starts:
        a, seq = s, []
        while a < addr:
            insn = _decode(code, code_base, a)
            if insn is None:
                break
            seq.append(insn)
            a += insn.size
        if a == addr:
            prev = seq[-before:] if before > 0 else []
            break
    out = [(i.address, bytes(i.bytes), ("%s %s" % (i.mnemonic, i.op_str)).strip()) for i in prev]
    a = addr
    for _ in range(after + 1):
        insn = _decode(code, code_base, a)
        if insn is None:
            break
        out.append((insn.address, bytes(insn.bytes), ("%s %s" % (insn.mnemonic, insn.op_str)).strip()))
        a += insn.size
    return out


# ------------------------------------------------------------------ results
@dataclass
class ContextLine:
    address: int
    raw: bytes
    text: str
    current: bool = False        # the reported instruction itself


@dataclass
class AccessHit:
    """One unique instruction that touched the watched address (see CONTRACTS.md 6.3).

    In "execute" mode a hit is one unique caller: address/raw/text describe the call instruction
    (or the breakpoint instruction when no caller could be identified), target is the breakpoint
    address and return_address the value found at [rsp]."""
    address: int              # absolute address of the start of the accessing instruction
    module: str | None        # module containing it
    rva: int | None           # address - module base
    raw: bytes                # instruction bytes
    text: str                 # capstone text, e.g. "movsd qword ptr [rcx + 0x88], xmm0"
    access: str               # "read", "write" (read-modify-write counts as write) or "execute"
    count: int                # times it fired
    data_address: int         # the watched address
    regs: dict                # register snapshot at the first hit ("rax".."r15", "rip", "rflags", "xmm0"..)
    # ---- extensions
    symbol: str = ""          # "target.exe+0x1FF3" or a bare address
    mnemonic: str = ""
    operand: str = ""         # memory operand text, e.g. "qword ptr [rdx + rcx + 0x18]"
    base_reg: str | None = None
    index_reg: str | None = None
    scale: int = 1
    disp: int = 0
    effective_address: int | None = None
    struct_offset: int | None = None    # field offset of data_address in the object at base(+index*scale)
    object_address: int | None = None   # data_address - struct_offset
    offset_exact: bool = False          # computed from trustworthy registers (not assumed)
    rip_relative: bool = False          # static data addressed relative to RIP
    method: str = ""                    # how the instruction was located (function/heuristic/...)
    function_rva: int | None = None     # start of the containing function (.pdata), if known
    threads: list = field(default_factory=list)
    context: list = field(default_factory=list)   # list[ContextLine]
    target: int | None = None           # execute mode: the breakpoint address
    return_address: int | None = None   # execute mode: [rsp] at the breakpoint
    first_seen: float = 0.0             # seconds since the trace started

    def address_expression(self) -> str:
        """'rdx + rcx*1 + 0x18' style text of how the instruction formed the address."""
        if not (self.base_reg or self.index_reg):
            return self.operand
        parts = []
        if self.base_reg:
            parts.append(self.base_reg)
        if self.index_reg:
            parts.append(self.index_reg if self.scale == 1 else "%s*%d" % (self.index_reg, self.scale))
        s = " + ".join(parts)
        if self.disp:
            s += (" + " if self.disp > 0 else " - ") + fmt_hex(abs(self.disp))
        return s

    def offset_text(self) -> str:
        """Short description of the struct offset for tables, e.g. '+0x18' or 'static'."""
        if self.rip_relative:
            return "static"
        if self.struct_offset is None:
            return ""
        return ("+" if self.struct_offset >= 0 else "") + fmt_hex(self.struct_offset) + \
            ("" if self.offset_exact else "?")

    def to_dict(self) -> dict:
        d = {k: getattr(self, k) for k in (
            "address", "module", "rva", "text", "access", "count", "data_address", "symbol", "mnemonic",
            "operand", "base_reg", "index_reg", "scale", "disp", "effective_address", "struct_offset",
            "object_address", "offset_exact", "rip_relative", "method", "function_rva", "threads",
            "target", "return_address", "first_seen")}
        d["raw"] = self.raw.hex()
        d["regs"] = dict(self.regs)
        d["context"] = [{"address": c.address, "raw": c.raw.hex(), "text": c.text, "current": c.current}
                        for c in self.context]
        return d


@dataclass
class AccessTrace:
    """Everything a trace produced (find_accesses returns only .hits)."""
    pid: int
    process: str
    address: int
    size: int
    mode: str
    slots: list
    hits: list                 # list[AccessHit] in order of first occurrence
    total_hits: int = 0
    elapsed: float = 0.0
    reason: str = ""           # "time", "max hits", "stopped", "interrupted", "exited", "error"
    threads_armed: int = 0
    notes: list = field(default_factory=list)

    def to_dict(self) -> dict:
        return {"pid": self.pid, "process": self.process, "address": self.address, "size": self.size,
                "mode": self.mode, "slots": [list(s) for s in self.slots], "total_hits": self.total_hits,
                "elapsed": round(self.elapsed, 3), "reason": self.reason,
                "threads_armed": self.threads_armed, "notes": list(self.notes),
                "hits": [h.to_dict() for h in self.hits]}


# ------------------------------------------------------------------ module function tables
class _FunctionTable:
    """Function ranges (.pdata) of one loaded module, read straight from the target's memory."""

    def __init__(self, proc: Process, base: int):
        self.ranges: list[tuple[int, int]] = []
        try:
            hdr = proc.try_read(base, 0x400)
            if not hdr or hdr[:2] != b"MZ":
                return
            e = struct.unpack_from("<I", hdr, 0x3C)[0]
            hdr = proc.try_read(base + e, 0x108)
            if not hdr or hdr[:4] != b"PE\0\0":
                return
            opt = 24
            if struct.unpack_from("<H", hdr, opt)[0] != 0x20B:
                return
            ndirs = struct.unpack_from("<I", hdr, opt + 108)[0]
            if ndirs <= 3:
                return
            rva, size = struct.unpack_from("<II", hdr, opt + 112 + 8 * 3)
            raw = proc.try_read(base + rva, size) if rva and size else None
            if not raw:
                return
            out = set()
            for off in range(0, len(raw) - 11, 12):
                b, en, _u = struct.unpack_from("<III", raw, off)
                if b and en > b:
                    out.add((b, en))
            self.ranges = sorted(out)
        except Exception:
            self.ranges = []
        self._starts = [r[0] for r in self.ranges]

    def function_of(self, rva: int) -> tuple[int, int] | None:
        i = bisect.bisect_right(self._starts, rva) - 1
        while i >= 0:
            b, e = self.ranges[i]
            if b <= rva < e:
                return b, e
            if rva - b > 0x100000:
                break
            i -= 1
        return None


# ------------------------------------------------------------------ the tracer
_CTRL_CLOSE_EVENT, _CTRL_LOGOFF_EVENT, _CTRL_SHUTDOWN_EVENT = 2, 5, 6
_HANDLER_ROUTINE = ctypes.WINFUNCTYPE(wt.BOOL, wt.DWORD)
SetConsoleCtrlHandler = _proto("SetConsoleCtrlHandler", wt.BOOL, _HANDLER_ROUTINE, wt.BOOL)
_CLOSE_WAIT = 4.5     # Windows ends the process about 5 s after a console close event


@contextmanager
def _sigint_deferred(on_interrupt: Callable[[], None], detached: threading.Event | None = None):
    """Turn Ctrl+C and Ctrl+Break into a call of on_interrupt() instead of a KeyboardInterrupt or
    an immediate exit (signal handlers: main thread only).

    A KeyboardInterrupt can be raised between any two bytecodes, for example right after
    WaitForDebugEvent returned an event and before it was answered. An unanswered event leaves the
    target frozen, and one answered wrongly can kill it, so during a trace Ctrl+C only sets a flag
    that the debug loop checks between events. Ctrl+Break would otherwise end Python at once with
    the breakpoints still set in the target, which then crashes at its next access of the value.

    Closing the console window (or logoff / shutdown) cannot be cancelled: Windows ends the process
    a few seconds later. A console control handler requests the stop and holds the close until
    'detached' is set (at most _CLOSE_WAIT seconds), so the breakpoints are removed first."""
    installed = []
    if threading.current_thread() is threading.main_thread():
        for name in ("SIGINT", "SIGBREAK"):
            sig = getattr(signal, name, None)
            if sig is None:
                continue
            try:
                installed.append((sig, signal.signal(sig, lambda _signum, _frame: on_interrupt())))
            except (ValueError, OSError):
                pass

    def on_console_event(event: int) -> bool:
        if event not in (_CTRL_CLOSE_EVENT, _CTRL_LOGOFF_EVENT, _CTRL_SHUTDOWN_EVENT):
            return False            # Ctrl+C / Ctrl+Break: handled by the signal handlers above
        on_interrupt()
        if detached is not None:
            detached.wait(_CLOSE_WAIT)
        return True

    console_handler = _HANDLER_ROUTINE(on_console_event)
    console_installed = bool(SetConsoleCtrlHandler(console_handler, True))
    try:
        yield
    finally:
        if console_installed:
            SetConsoleCtrlHandler(console_handler, False)
        for sig, old in installed:
            try:
                signal.signal(sig, old)
            except (ValueError, OSError):
                pass


def _event_u(ev: DEBUG_EVENT) -> bytes:
    return bytes(ev.u)


class _Tracer:
    def __init__(self, proc: Process, address: int, size: int, mode: str, max_hits: int,
                 duration: float | None, stop_event, on_hit, context: int, stop_on_interrupt: bool):
        self.proc = proc
        self.mode = mode
        self.address = address
        self.size = 1 if mode == "execute" else size
        self.slots = plan_slots(address, self.size, mode)
        self.dr7 = dr7_value(self.slots, mode)
        self.slot_mask = (1 << len(self.slots)) - 1
        self.lo, self.hi = address, address + self.size
        self.max_hits = max(1, int(max_hits))
        self.duration = duration if duration and duration > 0 else None
        self.stop_event = stop_event
        self.on_hit = on_hit
        self.context = max(0, int(context))
        self.stop_on_interrupt = stop_on_interrupt

        self.attached = False
        self.exited = False
        self.draining = False
        self.seen_attach_bp = False
        self.handles: dict[int, int] = {}       # tid -> our thread handle
        self.saved: dict[int, tuple] = {}       # tid -> original (Dr0..Dr3, Dr7) of armed threads
        self.was_armed: set[int] = set()        # every thread that ever held the breakpoint
        self.interrupt_requested = False        # Ctrl+C seen (see _sigint_deferred)
        self.detached = threading.Event()       # set once the debugger let go of the target
        self.known: set[int] = set()
        self.arm_failures: set[int] = set()
        self.hits: dict = {}                    # key -> AccessHit
        self.order: list = []
        self.new_hits: list = []
        self.exec_keys: dict = {}               # (rip, return address) -> hit key (execute mode)
        self.armed = 0                          # threads that received the breakpoint
        self.total = 0
        self.notes: list[str] = []
        self.modules_dirty = True
        self.functions: dict[int, _FunctionTable] = {}
        self.t0 = 0.0

    # -------------------------------------------------------------- threads
    def _thread(self, tid: int):
        h = self.handles.get(tid)
        if h is None:
            h = OpenThread(THREAD_ACCESS, False, tid)
            if not h:
                return None
            self.handles[tid] = h
        return h

    def _close_thread(self, tid: int) -> None:
        h = self.handles.pop(tid, None)
        if h:
            CloseHandle(h)

    def _arm(self, tid: int) -> None:
        """Install the breakpoint in one thread (the process is frozen at a debug event)."""
        self.known.add(tid)
        h = self._thread(tid)
        ctx = _Context(CONTEXT_DEBUG_REGISTERS)
        if not h or not ctx.get(h):
            self.arm_failures.add(tid)
            return
        c = ctx.c
        if tid not in self.saved:
            self.saved[tid] = (c.Dr0, c.Dr1, c.Dr2, c.Dr3, c.Dr7)
        addrs = [a for a, _l in self.slots] + [0] * (4 - len(self.slots))
        c.Dr0, c.Dr1, c.Dr2, c.Dr3 = addrs
        c.Dr6 = 0
        c.Dr7 = self.dr7
        if ctx.set(h, CONTEXT_DEBUG_REGISTERS):
            self.armed += 1
            self.was_armed.add(tid)
        else:
            self.arm_failures.add(tid)

    def _disarm_all(self) -> None:
        """Restore the original debug registers of every thread we armed (suspending each one so the
        change is applied reliably).

        Dr6 is left alone on purpose: a thread may already have trapped on the breakpoint with its
        debug event still queued. Its Dr6 is what lets _single_step recognise that event as ours
        while draining; clearing it would make the trap look foreign, it would be passed to the
        target as an unhandled EXCEPTION_SINGLE_STEP and the target would crash."""
        for tid, orig in list(self.saved.items()):
            h = self._thread(tid)
            if not h:
                continue            # thread is gone
            suspended = SuspendThread(h) != _SUSPEND_FAILED
            try:
                ctx = _Context(CONTEXT_DEBUG_REGISTERS)
                if ctx.get(h):
                    c = ctx.c
                    c.Dr0, c.Dr1, c.Dr2, c.Dr3, c.Dr7 = orig
                    if not ctx.set(h, CONTEXT_DEBUG_REGISTERS):
                        self.notes.append("could not clear the breakpoint of thread %d" % tid)
            finally:
                if suspended:
                    ResumeThread(h)
        self.saved.clear()

    # -------------------------------------------------------------- event handling
    def _provisional_status(self, ev: DEBUG_EVENT) -> int:
        """Safe reply for an event if handling it fails half-way."""
        if ev.dwDebugEventCode != EXCEPTION_DEBUG_EVENT:
            return DBG_CONTINUE
        code = struct.unpack_from("<I", _event_u(ev), 0)[0]
        if code in (EXCEPTION_SINGLE_STEP, STATUS_WX86_SINGLE_STEP):
            return DBG_CONTINUE
        if code in (EXCEPTION_BREAKPOINT, STATUS_WX86_BREAKPOINT) and not self.seen_attach_bp:
            return DBG_CONTINUE
        return DBG_EXCEPTION_NOT_HANDLED

    def _handle(self, ev: DEBUG_EVENT) -> int:
        code, tid = ev.dwDebugEventCode, ev.dwThreadId
        u = _event_u(ev)
        if code == CREATE_PROCESS_DEBUG_EVENT:
            hfile = struct.unpack_from("<Q", u, 0)[0]
            if hfile:
                CloseHandle(hfile)
            if not self.draining:
                self._arm(tid)
        elif code == CREATE_THREAD_DEBUG_EVENT:
            if not self.draining:
                self._arm(tid)
        elif code == EXIT_THREAD_DEBUG_EVENT:
            self.saved.pop(tid, None)
            self.known.discard(tid)
            self._close_thread(tid)
        elif code == EXIT_PROCESS_DEBUG_EVENT:
            self.exited = True
        elif code == LOAD_DLL_DEBUG_EVENT:
            hfile = struct.unpack_from("<Q", u, 0)[0]
            if hfile:
                CloseHandle(hfile)
            self.modules_dirty = True
        elif code == UNLOAD_DLL_DEBUG_EVENT:
            self.modules_dirty = True
        elif code == EXCEPTION_DEBUG_EVENT:
            exc = struct.unpack_from("<I", u, 0)[0]
            if exc in (EXCEPTION_BREAKPOINT, STATUS_WX86_BREAKPOINT):
                if not self.seen_attach_bp:
                    self.seen_attach_bp = True      # the break-in of DebugActiveProcess
                    return DBG_CONTINUE
                return DBG_EXCEPTION_NOT_HANDLED
            if exc in (EXCEPTION_SINGLE_STEP, STATUS_WX86_SINGLE_STEP):
                return self._single_step(tid)
            return DBG_EXCEPTION_NOT_HANDLED       # the target's own exceptions go to its handlers
        return DBG_CONTINUE

    def _single_step(self, tid: int) -> int:
        h = self._thread(tid)
        ctx = _Context(CONTEXT_FULL | CONTEXT_DEBUG_REGISTERS)
        if not h or not ctx.get(h):
            return DBG_CONTINUE      # cannot tell; our breakpoint is by far the likeliest cause
        c = ctx.c
        if not (c.Dr6 & self.slot_mask):
            # Not flagged by our slots. While draining, a trap of a thread that held our breakpoint
            # is still ours unless Dr6.BS says it came from the trap flag (the target single-stepping
            # itself): passing our own trap on to the target would crash it.
            if not (self.draining and tid in self.was_armed and not c.Dr6 & DR6_BS):
                return DBG_EXCEPTION_NOT_HANDLED   # not ours (e.g. the target single-steps itself)
            ctx.c.Dr6 = 0
            ctx.set(h, CONTEXT_DEBUG_REGISTERS)
            return DBG_CONTINUE
        self.total += 1
        try:
            self._record(tid, _regs_from_context(c))
        except Exception as e:  # analysis must never break the debug loop
            if len(self.notes) < 20:
                self.notes.append("analysis error at %s: %s" % (fmt_addr(c.Rip), e))
        c.Dr6 = 0
        flags = CONTEXT_DEBUG_REGISTERS
        if self.mode == "execute":
            c.EFlags |= EFLAGS_RF           # execute the instruction once without re-triggering
            flags |= CONTEXT_CONTROL
        ctx.set(h, flags)
        return DBG_CONTINUE

    # -------------------------------------------------------------- hit analysis
    def _module_at(self, addr: int):
        if self.modules_dirty:
            try:
                self.proc.modules(refresh=True)
            except Exception:
                pass
            self.modules_dirty = False
        return self.proc.module_at(addr)

    def _function_start(self, addr: int) -> int | None:
        m = self._module_at(addr)
        if m is None:
            return None
        t = self.functions.get(m.base)
        if t is None:
            t = self.functions[m.base] = _FunctionTable(self.proc, m.base)
        f = t.function_of(addr - m.base)
        return m.base + f[0] if f else None

    def _read_around(self, lo: int, hi: int, anchor: int) -> tuple[int, bytes]:
        """Readable bytes of [lo, hi) that contain anchor (page-wise fallback)."""
        data = self.proc.try_read(lo, hi - lo)
        if data is not None:
            return lo, data
        page = 0x1000
        a0 = anchor & ~(page - 1)
        start = a0
        while start - page >= lo and self.proc.try_read(start - page, 1) is not None:
            start -= page
        start = max(start, lo)
        end = min(hi, a0 + page)
        while end < hi and self.proc.try_read(end, 1) is not None:
            end = min(hi, end + page)
        data = self.proc.try_read(start, end - start)
        return (start, data) if data is not None else (anchor, b"")

    def _code_window(self, addr: int, func_start: int | None) -> tuple[int, bytes]:
        lo = addr - 128
        if func_start is not None and 0 <= addr - func_start <= 0x40000:
            lo = min(lo, func_start)
        return self._read_around(lo, addr + 16 * (self.context + 2), addr)

    def _make_hit(self, insn, fallback_addr: int, regs: dict, method: str, func_start, code, code_base,
                  access: str) -> AccessHit:
        addr = insn.address if insn is not None else fallback_addr
        m = self._module_at(addr)
        hit = AccessHit(
            address=addr, module=m.name if m else None, rva=(addr - m.base) if m else None,
            raw=bytes(insn.bytes) if insn is not None else b"",
            text=("%s %s" % (insn.mnemonic, insn.op_str)).strip() if insn is not None else "(unknown)",
            access=access, count=0, data_address=self.address, regs=regs,
            symbol=self.proc.symbolize(addr), mnemonic=insn.mnemonic if insn is not None else "",
            method=method, first_seen=round(time.monotonic() - self.t0, 4))
        if func_start is not None and m is not None:
            hit.function_rva = func_start - m.base
        if self.context and code and insn is not None:
            lines = _context_from(code, code_base, addr, self.context, self.context, func_start)
            hit.context = [ContextLine(a, r, t, a == addr) for a, r, t in lines]
        return hit

    def _record(self, tid: int, regs: dict) -> None:
        rip = regs["rip"]
        if self.mode == "execute":
            key, maker = self._execute_key(rip, regs)
        else:
            key, maker = rip, None
        hit = self.hits.get(key)
        if hit is None:
            hit = maker() if maker is not None else self._analyze_data(rip, regs)
            if self.mode == "execute":
                self.exec_keys[(rip, hit.return_address)] = key
            self.hits[key] = hit
            self.order.append(key)
            if not self.draining:
                self.new_hits.append(hit)
        hit.count += 1
        if tid not in hit.threads:
            hit.threads.append(tid)

    def _analyze_data(self, rip: int, regs: dict) -> AccessHit:
        func_start = self._function_start(rip)
        if func_start is not None and func_start >= rip:
            func_start = None
        code_base, code = self._code_window(rip, func_start)
        insn, method = locate_accessing_instruction(code, code_base, rip, regs, self.lo, self.hi, func_start)
        if insn is not None and insn.address != rip:
            func_start2 = self._function_start(insn.address)
            func_start = func_start2 if func_start2 is not None else func_start
        access = "write"
        if insn is not None:
            info = analyze_operand(insn, regs, self.lo, self.hi)
            if self.mode == "access":
                access = self._classify(insn, regs)
        else:
            info = {}
        hit = self._make_hit(insn, rip, regs, method, func_start, code, code_base, access)
        for k, v in info.items():
            setattr(hit, k, v)
        return hit

    def _classify(self, insn, regs: dict) -> str:
        """'write' if the memory operand that touched the watched range is written (read-modify-write
        included), else 'read'."""
        import capstone
        _rel, idx, _ea = _memory_relation(insn, regs, self.lo, self.hi)
        ops = _mem_operands(insn)
        chosen = [insn.operands[idx]] if idx is not None else [op for _i, op in ops]
        if not chosen:
            if insn.mnemonic in ("push", "call", "pushfq", "pushf", "enter") or \
                    insn.mnemonic.split()[-1][:4] in ("stos", "movs"):
                return "write"
            return "read"
        return "write" if any(op.access & capstone.CS_AC_WRITE for op in chosen) else "read"

    def _execute_key(self, rip: int, regs: dict):
        """Execute breakpoints fault before the instruction: group by caller (return address)."""
        ret = self.proc.try_read_ptr(regs["rsp"])
        cached = self.exec_keys.get((rip, ret))
        if cached is not None:
            return cached, None
        caller = None
        code_base, code = 0, b""
        if ret:
            code_base, code = self._read_around(ret - 32, ret + 16 * (self.context + 2), ret)
            best = None
            for k in range(2, 10):
                insn = _decode(code, code_base, ret - k)
                if insn is None or insn.size != k or insn.mnemonic != "call":
                    continue
                direct = False
                try:
                    from capstone import x86
                    op = insn.operands[0]
                    direct = op.type == x86.X86_OP_IMM and op.imm == rip
                except Exception:
                    pass
                if best is None or (direct and not best[1]):
                    best = (insn, direct)
            caller = best[0] if best else None
        key = ("call", ret) if caller is not None else ("bp", rip)

        def maker():
            if caller is not None:
                fs = self._function_start(caller.address)
                cb, cd = code_base, code
                if fs is not None and fs < caller.address and caller.address - fs <= 0x40000:
                    cb, cd = self._code_window(caller.address, fs)
                hit = self._make_hit(caller, caller.address, regs, "caller", fs, cd, cb, "execute")
            else:
                fs = self._function_start(rip)
                cb, cd = self._code_window(rip, fs)
                insn = _decode(cd, cb, rip)
                hit = self._make_hit(insn, rip, regs, "breakpoint", fs, cd, cb, "execute")
            hit.target = rip
            hit.return_address = ret
            return hit
        return key, maker

    # -------------------------------------------------------------- main loop
    def run(self) -> AccessTrace:
        pid = self.proc.pid
        if pid == os.getpid():
            raise ProcessError("refusing to trace the current process")
        if not self.proc.is_running():
            raise ProcessError("process %d is not running" % pid)
        name = process_name(pid)
        if name is None or name.lower() != self.proc.name.lower():
            raise ProcessError("pid %d is no longer %s" % (pid, self.proc.name))
        check_allowed(pid, name)

        def on_interrupt() -> None:
            self.interrupt_requested = True

        with _sigint_deferred(on_interrupt, self.detached):
            return self._run_attached(pid)

    def _run_attached(self, pid: int) -> AccessTrace:
        """Attach, run the debug loop and always detach. Called with Ctrl+C deferred."""
        if not DebugActiveProcess(pid):
            err = w.win_error("DebugActiveProcess")
            raise ProcessError("cannot attach to pid %d (%s): %s (is another debugger attached?)"
                               % (pid, self.proc.name, err.strerror))
        self.attached = True
        self.t0 = time.monotonic()
        reason = "error"
        pending = None
        interrupted = None
        try:
            if not DebugSetProcessKillOnExit(False):
                self.notes.append("DebugSetProcessKillOnExit failed: %s"
                                  % w.win_error("DebugSetProcessKillOnExit").strerror)
            ev = DEBUG_EVENT()
            deadline = self.t0 + self.duration if self.duration else None
            while True:
                if self.interrupt_requested:
                    raise KeyboardInterrupt
                if self.stop_event is not None and self.stop_event.is_set():
                    reason = "stopped"
                    break
                if deadline is not None and time.monotonic() >= deadline:
                    reason = "time"
                    break
                if not WaitForDebugEvent(ctypes.byref(ev), 50):
                    err = ctypes.get_last_error()
                    if err == ERROR_SEM_TIMEOUT:
                        continue
                    raise ProcessError("WaitForDebugEvent failed: %s" % w.win_error("", err).strerror)
                pending = (ev.dwProcessId, ev.dwThreadId, self._provisional_status(ev))
                status = pending[2]
                try:
                    status = self._handle(ev)
                finally:
                    ContinueDebugEvent(pending[0], pending[1], status)
                    pending = None
                self._flush_callbacks()
                if self.exited:
                    reason = "exited"
                    break
                if self.total >= self.max_hits:
                    reason = "max hits"
                    break
        except KeyboardInterrupt as e:
            reason = "interrupted"
            interrupted = e
        finally:
            elapsed = time.monotonic() - self.t0      # tracing time, without the detach
            if pending is not None:
                ContinueDebugEvent(*pending)
            self._detach()
        if interrupted is not None and not self.stop_on_interrupt:
            raise interrupted
        if self.arm_failures:
            self.notes.append("could not set the breakpoint in %d thread(s)" % len(self.arm_failures))
        return AccessTrace(pid=pid, process=self.proc.name, address=self.address, size=self.size,
                           mode=self.mode, slots=list(self.slots), hits=[self.hits[k] for k in self.order],
                           total_hits=self.total, elapsed=elapsed, reason=reason,
                           threads_armed=self.armed, notes=self.notes)

    def _flush_callbacks(self) -> None:
        new, self.new_hits = self.new_hits, []
        if self.on_hit is not None:
            for h in new:
                self.on_hit(h)

    def _drain(self, quiet: float = 0.2, limit: float = 3.0) -> None:
        """Answer every debug event still queued (breakpoint traps that fired before the registers
        were cleared) so none is pending when the debugger detaches."""
        ev = DEBUG_EVENT()
        now = time.monotonic()
        quiet_until, hard = now + quiet, now + limit
        while not self.exited:
            now = time.monotonic()
            if now >= hard:
                self.notes.append("debug events still arriving after %.0f s of draining" % limit)
                break
            if WaitForDebugEvent(ctypes.byref(ev), 20):
                pending = (ev.dwProcessId, ev.dwThreadId, self._provisional_status(ev))
                status = pending[2]
                try:
                    status = self._handle(ev)
                except Exception as e:
                    self.notes.append("error while draining: %s" % e)
                finally:
                    ContinueDebugEvent(pending[0], pending[1], status)
                quiet_until = time.monotonic() + quiet
            elif now >= quiet_until:
                break

    def _detach(self) -> None:
        if not self.attached:
            return
        self.draining = True
        try:
            if not self.exited:
                try:
                    self._disarm_all()
                except Exception as e:
                    self.notes.append("error clearing breakpoints: %s" % e)
                try:
                    self._drain()
                except Exception as e:
                    self.notes.append("error draining debug events: %s" % e)
            if not DebugActiveProcessStop(self.proc.pid) and not self.exited:
                self.notes.append("DebugActiveProcessStop failed: %s"
                                  % w.win_error("DebugActiveProcessStop").strerror)
        finally:
            self.attached = False
            for tid in list(self.handles):
                self._close_thread(tid)
            self.detached.set()


# ------------------------------------------------------------------ public API
def _open_target(target) -> tuple[Process, bool]:
    if isinstance(target, Process):
        return target, False
    return Process.open(target), True


def trace_accesses(pid_or_proc, address: int, size: int = 4, mode: str = "write",
                   duration: float | None = 5.0, max_hits: int = 1000, stop_event=None, *,
                   on_hit: Callable[[AccessHit], None] | None = None, context: int = 3,
                   stop_on_interrupt: bool = False) -> AccessTrace:
    """Trace accesses to [address, address+size) and return the full AccessTrace.

    pid_or_proc        pid, process name or an open Process (only read access is needed; the debug
                       API opens its own handles)
    mode               "write", "access" (reads and writes) or "execute" (size is then ignored)
    duration           seconds to trace; None or 0 = until max_hits, stop_event or Ctrl+C
    max_hits           stop after this many breakpoint hits in total
    stop_event         threading.Event; set it from another thread to stop
    on_hit             called (on the tracing thread, between debug events) with each new unique hit
    context            disassembly lines before/after each instruction to keep in AccessHit.context
    stop_on_interrupt  True: Ctrl+C ends the trace normally (reason "interrupted"); False: the
                       KeyboardInterrupt is re-raised after the target was detached cleanly

    The debug loop runs on the calling thread. While the target is stopped at a debug event it
    cannot run, so drive it from another thread."""
    mode = normalize_mode(mode)
    proc, own = _open_target(pid_or_proc)
    try:
        tracer = _Tracer(proc, int(address), int(size), mode, max_hits, duration, stop_event, on_hit,
                         context, stop_on_interrupt)
        return tracer.run()
    finally:
        if own:
            proc.close()


def find_accesses(pid_or_proc, address: int, size: int = 4, mode: str = "write", duration: float = 5.0,
                  max_hits: int = 1000, stop_event=None, **kwargs) -> list[AccessHit]:
    """Unique instructions that wrote / accessed / executed the address (CONTRACTS.md 6.3).
    Keyword extensions (on_hit, context, stop_on_interrupt) are passed to trace_accesses."""
    return trace_accesses(pid_or_proc, address, size, mode, duration, max_hits, stop_event, **kwargs).hits


# ------------------------------------------------------------------ leftover breakpoints
@dataclass
class ClearResult:
    threads: int = 0                                  # threads looked at
    cleared: list = field(default_factory=list)       # [(tid, (dr0, dr1, dr2, dr3, dr7) before)]
    failed: list = field(default_factory=list)        # [(tid, reason)]


def clear_debug_registers(pid_or_proc) -> ClearResult:
    """Remove leftover hardware breakpoints: set DR0-DR3, DR6 and DR7 to 0 in every thread of the
    process that has any of DR0-DR3 or DR7 set. Each such thread is suspended for the change and
    resumed at once. Use it after a trace was killed (the target was not debugged any more, so it
    still holds the breakpoints). Not for a process that is being traced right now."""
    import os as _os
    proc, own = _open_target(pid_or_proc)
    try:
        if proc.pid == _os.getpid():
            raise ParadoxError("refusing to change the debug registers of this process")
        res = ClearResult()
        for tid in proc.threads():
            res.threads += 1
            h = OpenThread(THREAD_ACCESS, False, tid)
            if not h:
                res.failed.append((tid, "cannot open the thread: %s" % w.win_error("OpenThread").strerror))
                continue
            try:
                suspended = SuspendThread(h) != _SUSPEND_FAILED
                try:
                    ctx = _Context(CONTEXT_DEBUG_REGISTERS)
                    if not ctx.get(h):
                        res.failed.append((tid, "cannot read the thread context"))
                        continue
                    c = ctx.c
                    before = (int(c.Dr0), int(c.Dr1), int(c.Dr2), int(c.Dr3), int(c.Dr7))
                    if not any(before[:4]) and not before[4] & ~0x400:   # DR7 bit 10 is reserved (reads 1)
                        continue
                    c.Dr0 = c.Dr1 = c.Dr2 = c.Dr3 = 0
                    c.Dr6 = 0
                    c.Dr7 = 0
                    if ctx.set(h, CONTEXT_DEBUG_REGISTERS):
                        res.cleared.append((tid, before))
                    else:
                        res.failed.append((tid, "cannot write the thread context: %s"
                                           % w.win_error("SetThreadContext").strerror))
                finally:
                    if suspended:
                        ResumeThread(h)
            finally:
                CloseHandle(h)
        return res
    finally:
        if own:
            proc.close()


def cmd_clear(args) -> int:
    with open_from_args(args) as p:
        res = clear_debug_registers(p)
        print("%s (pid %d): %d thread%s checked, %d had hardware breakpoints, %d cleared" % (
            p.name, p.pid, res.threads, "" if res.threads == 1 else "s", len(res.cleared) + len(res.failed),
            len(res.cleared)))
        if res.cleared:
            print_table(["THREAD", "DR0", "DR1", "DR2", "DR3", "DR7 BEFORE"],
                        [(tid,) + tuple(fmt_hex(v) for v in before) for tid, before in res.cleared], align="rlllll")
        for tid, why in res.failed:
            print("thread %d: %s" % (tid, why))
    return 1 if res.failed else 0


# ------------------------------------------------------------------ command line
def _xmm_text(v: int) -> str:
    lo = v & 0xFFFFFFFFFFFFFFFF
    f64 = struct.unpack("<d", lo.to_bytes(8, "little"))[0]
    f32 = struct.unpack("<f", (lo & 0xFFFFFFFF).to_bytes(4, "little"))[0]
    return "%s (f64 %.10g, f32 %.7g)" % (fmt_hex(v), f64, f32)


def _regs_used(hit: AccessHit) -> list[str]:
    names = []
    if hit.raw:
        insn = _decode(hit.raw, hit.address, hit.address)
        if insn is not None:
            try:
                r, wr = insn.regs_access()
                for reg in list(r) + list(wr):
                    fam = _FAMILY.get(insn.reg_name(reg))
                    if fam and fam != "rip" and fam not in names:
                        names.append(fam)
            except Exception:
                pass
    for n in (hit.base_reg, hit.index_reg):
        fam = _FAMILY.get(n or "")
        if fam and fam != "rip" and fam not in names:
            names.append(fam)
    if hit.access == "execute":
        for n in ("rcx", "rdx", "r8", "r9", "rsp"):      # x64 argument registers at a call
            if n not in names:
                names.append(n)
    return names


def _reg_text(name: str, regs: dict) -> str | None:
    """Value of a register (any width name) from a snapshot, masked to the name's width."""
    fam = _FAMILY.get(name or "")
    if fam not in regs:
        return None
    v = regs[fam]
    if fam.startswith("xmm"):
        return _xmm_text(v)
    if name.startswith("e") or (name[0] == "r" and name.endswith("d")):
        v &= 0xFFFFFFFF
    return fmt_hex(v)


def _print_hit(i: int, hit: AccessHit, show_all_regs: bool, proc: Process) -> None:
    print("[%d] %s  %s  %d hit%s  thread%s %s" % (
        i, hit.symbol, hit.access, hit.count, "" if hit.count == 1 else "s",
        "" if len(hit.threads) == 1 else "s", ", ".join(map(str, hit.threads))))
    if hit.context:
        rows = [(">" if c.current else "", proc.symbolize(c.address), bytes_to_hex(c.raw), c.text)
                for c in hit.context]
        print_table(["", "ADDRESS", "BYTES", "INSTRUCTION"], rows, indent=4)
    elif hit.raw:
        print("    %s  %s  %s" % (hit.symbol, bytes_to_hex(hit.raw), hit.text))
    kv = []
    if hit.access == "execute":
        kv.append(("called", "%s (%s)" % (proc.symbolize(hit.target), fmt_addr(hit.target))))
        if hit.return_address:
            kv.append(("returns to", proc.symbolize(hit.return_address)))
    elif hit.operand:
        kv.append(("operand", hit.operand))
        if hit.rip_relative:
            ea = hit.effective_address
            kv.append(("address", "rip-relative static data %s (%s)" % (proc.symbolize(ea), fmt_addr(ea))))
        elif hit.struct_offset is not None:
            parts = ["%s=%s" % (n, _reg_text(n, hit.regs)) for n in (hit.base_reg, hit.index_reg)
                     if n and _reg_text(n, hit.regs) is not None]
            kv.append(("address", "%s  (%s)" % (hit.address_expression(), ", ".join(parts))))
            note = "" if hit.offset_exact else "  (assumed: the instruction overwrote its address register)"
            kv.append(("struct offset", "%s in the object at %s%s"
                       % (fmt_hex(hit.struct_offset), fmt_addr(hit.object_address), note)))
    if hit.rva is not None:
        kv.append(("module rva", "%s %s (anchor for sigmake)" % (hit.module, fmt_hex(hit.rva))))
    if hit.function_rva is not None:
        kv.append(("function", "%s+%s" % (hit.module, fmt_hex(hit.function_rva))))
    if hit.method not in ("function", "caller"):
        kv.append(("located by", hit.method))
    print_kv(kv, indent=4)
    if show_all_regs:
        names = list(_GPRS) + ["rip", "rflags"] + ["xmm%d" % n for n in range(16)]
    else:
        names = _regs_used(hit)
    rows = [(n, _reg_text(n, hit.regs) if n != "rflags" else fmt_hex(hit.regs["rflags"]))
            for n in names if n in hit.regs]
    if rows:
        print_table(["REGISTER", "VALUE AT FIRST HIT"], rows, indent=4)
    print()


def cmd_access(args) -> int:
    from .types import ValueType
    if args.address.strip().lower() == "clear":
        return cmd_clear(args)
    mode = normalize_mode(args.mode)
    vt = ValueType.parse_name(args.type) if args.type else None
    size = args.size or (vt.size if vt else 4)
    with open_from_args(args) as p:
        addr = p.eval_address(args.address)
        plan_slots(addr, size, mode)        # reject a range the debug registers cannot cover first
        what = {"write": "writes to", "access": "reads and writes of", "execute": "calls of / execution at"}[mode]
        span = "" if mode == "execute" else " (%d byte%s)" % (size, "" if size == 1 else "s")
        limit_text = ("%.1f s" % args.duration) if args.duration and args.duration > 0 else "until Ctrl+C"
        sys.stderr.write("tracing %s %s%s in %s (pid %d), %s or %d hits; Ctrl+C stops\n"
                         % (what, fmt_addr(addr), span, p.name, p.pid, limit_text, args.max_hits))
        if vt is not None and mode != "execute":
            v = p.try_read_value(addr, vt)
            if v is not None:
                sys.stderr.write("current value: %s %s\n" % (vt.short, vt.format(v)))

        def live(h: AccessHit) -> None:
            sys.stderr.write("found %-24s %-6s %s\n" % (h.symbol, h.access, h.text))

        trace = trace_accesses(p, addr, size, mode, args.duration, args.max_hits, on_hit=live,
                               context=args.context, stop_on_interrupt=True)
        hits = trace.hits
        print("%s %s%s: %d hit%s, %d unique instruction%s in %.1f s (stopped: %s)" % (
            mode, fmt_addr(addr), span, trace.total_hits, "" if trace.total_hits == 1 else "s",
            len(hits), "" if len(hits) == 1 else "s", trace.elapsed, trace.reason))
        for n in trace.notes:
            sys.stderr.write("note: %s\n" % n)
        if hits:
            print()
            if mode == "execute":
                rows = [(i, h.count, h.symbol, h.text) for i, h in enumerate(hits, 1)]
                print_table(["#", "COUNT", "CALLER", "INSTRUCTION"], rows, align="rrll")
            else:
                rows = [(i, h.count, h.access, h.symbol, h.text, h.offset_text())
                        for i, h in enumerate(hits, 1)]
                print_table(["#", "COUNT", "ACCESS", "ADDRESS", "INSTRUCTION", "OFFSET"], rows, align="rrllll")
            print()
            shown = hits[:args.limit] if args.limit and args.limit > 0 else hits
            for i, h in enumerate(shown, 1):
                _print_hit(i, h, args.regs, p)
            if len(shown) < len(hits):
                print("%d more instruction%s (raise --limit to see them)"
                      % (len(hits) - len(shown), "" if len(hits) - len(shown) == 1 else "s"))
        if args.json:
            with open(args.json, "w", encoding="ascii") as f:
                json.dump(trace.to_dict(), f, indent=2)
            sys.stderr.write("wrote %s\n" % args.json)
        if hits and not args.no_save:
            saved = _save_trace(trace)
            if saved:
                sys.stderr.write("trace saved: %s (paradox-re collect packs it)\n" % saved)
    return 0


def _save_trace(trace: AccessTrace) -> str | None:
    """Keep a trace with hits under sessions/traces for 'paradox-re collect'."""
    from .util import SESSIONS_DIR
    stem = os.path.splitext(trace.process or "process")[0]
    path = os.path.join(SESSIONS_DIR, "traces", "%s-%s-%s.json" % (stem, trace.mode, time.strftime("%Y%m%d-%H%M%S")))
    try:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="ascii") as f:
            json.dump(trace.to_dict(), f, indent=1)
    except OSError:
        return None
    return path


def register_commands(subparsers) -> None:
    p = subparsers.add_parser(
        "access", help="find the code that writes, reads or executes an address (hardware breakpoints)",
        description="Attach as a debugger, put a hardware breakpoint on the address in every thread and "
                    "report each unique instruction that hit it, with disassembly context, the register "
                    "snapshot and the struct offset its memory operand used. The breakpoints are removed "
                    "and the debugger detaches when the trace ends, so the process keeps running. "
                    "'access clear -p GAME' removes breakpoints left behind when Paradox RE was killed "
                    "during a trace (DR0-DR3 and DR7 set to 0 in every thread).",
        epilog="examples:\n"
               "  access -p Game.exe 0x1F2A3B4C5D0 -t f64     who writes this f64\n"
               "  access -p Game.exe 0x1F2A3B4C5D0 -m access  who reads or writes it\n"
               "  access -p Game.exe clear                    remove leftover breakpoints\n",
        formatter_class=ExamplesFormatter)
    add_target_argument(p)
    p.add_argument("address", help="address expression (0x1234, game.exe+0x10, [[game.exe+0x10]+8]+0x20), "
                                   "or 'clear' to remove leftover hardware breakpoints")
    p.add_argument("-m", "--mode", default="write", choices=list(MODES) + ["rw", "x"],
                   help="write (default), access (read or write) or execute (who calls this code)")
    p.add_argument("-s", "--size", type=int, help="bytes to watch, 1..32 (default 4 or the --type size)")
    p.add_argument("-t", "--type", help="value type of the watched value (sets --size, shows the value)")
    p.add_argument("-d", "--duration", type=float, default=10.0,
                   help="seconds to trace (default 10; 0 = until Ctrl+C or --max-hits)")
    p.add_argument("-n", "--max-hits", type=int, default=1000, help="stop after this many hits (default 1000)")
    p.add_argument("-c", "--context", type=int, default=3, help="disassembly lines before/after (default 3)")
    p.add_argument("--regs", action="store_true", help="print the full register snapshot of each hit")
    p.add_argument("--limit", type=int, default=20, help="details for at most N instructions (default 20)")
    p.add_argument("--json", metavar="PATH", help="also write the whole trace as JSON")
    p.add_argument("--no-save", action="store_true",
                   help="do not keep the trace under sessions/traces (collect packs saved traces)")
    p.set_defaults(func=cmd_access)


__all__ = ["AccessHit", "AccessTrace", "ClearResult", "ContextLine", "MODES", "analyze_operand",
           "clear_debug_registers", "dr7_value",
           "find_accesses", "locate_accessing_instruction", "normalize_mode", "plan_slots",
           "register_commands", "trace_accesses"]
