"""Value scanner: find a game value in a running process by its value and how it changes.

Cheat Engine style workflow:

    from paradox_re.process import Process
    from paradox_re.scan import first_scan, next_scan
    from paradox_re.types import ValueType

    with Process.open(pid) as p:
        s = first_scan(p, ValueType.F64, "exact", "12345.5")     # every f64 that rounds to 12345.5
        ... the value changes in the game ...
        next_scan(p, s, "increased")                               # keep the ones that went up
        next_scan(p, s, "exact", "12370.5")
        s.results(10)                                              # [(address, value), ...]

First scan operations (FIRST_OPS):
    exact a          value equals a (floats: within the tolerance, see Tolerance)
    range a b        a <= value <= b
    gt a / lt a      value > a / value < a
    unknown          remember every value (a snapshot of the scanned memory); refine with next scans
Next scan operations (NEXT_OPS): exact, range, gt, lt and, compared with the value of the previous
scan, changed, unchanged, increased, decreased, inc_by d (new == old + d), dec_by d (new == old - d).

Floats compare with a tolerance. The default ("auto") rounds to the precision the value was typed
with: "12.5" matches [12.45, 12.55), "12" matches [11.5, 12.5). Pass the value as text to keep the
typed precision (a Python float uses its shortest repr). Other modes: "exact" (bit-exact value of
the type), "round:N" (N decimals), "eps:X" / a number (|value - a| <= X). Integer compares are exact.
changed/unchanged compare bit patterns.

Memory: by default only writable committed memory (heap, stacks, .data) is scanned, at addresses
aligned to min(size, 4). Region filters: region_kind "all", "image" (module images), "heap"
(private memory without the threads' stacks, unless include_stacks=True), "private" (all private
memory, stacks included), "mapped"; a module name or an address range limits the scan further.
thread_stacks(proc) lists the stack ranges (from each thread's TEB).

Results live on disk in a session directory (sessions/<name>/ by default): compact files of
addresses (u64) and previous values (raw bytes), or for an unknown-value first scan a raw snapshot
of the scanned memory. Memory is read in chunks of CHUNK bytes, so multi-GB processes and millions of
candidates are fine. Each next scan writes a new generation; the previous one is kept for undo().

The bulk compares run in native/pre_native.dll (scan.c) when it is available; an identical
pure-Python implementation is used otherwise (set_native(False) forces it, as does the environment
variable PARADOX_RE_NO_NATIVE=1).

Also here: Freezer / freeze() keep values written, watch() samples values over time, and the
'scan' command line (register_commands).
"""
from __future__ import annotations

import array
import bisect
import ctypes
import json
import math
import os
import random
import re
import shutil
import struct
import sys
import threading
import time
from dataclasses import dataclass, field
from decimal import Decimal, InvalidOperation
from typing import Callable, Iterable, Iterator, Sequence

from . import native
from . import winapi as w
from .process import MemoryAccessError, Process, add_target_argument, open_from_args, process_name
from .types import ValueType
from .util import (SESSIONS_DIR, ParadoxError, fmt_addr, fmt_size, parse_hex, parse_int, print_kv, warn,
                   print_table)

__all__ = [
    "OPS", "FIRST_OPS", "NEXT_OPS", "OP_ARGS", "REGION_KINDS", "CHUNK",
    "ScanError", "ScanCancelled", "Tolerance", "ScanStats", "ScanSession",
    "first_scan", "next_scan", "scan_regions", "normalize_op", "default_align", "session_path",
    "list_sessions", "set_native", "native_active", "thread_stacks",
    "write_results", "Freezer", "freeze", "WatchSample", "watch", "register_commands",
]

# ------------------------------------------------------------------ constants
OPS = ("exact", "range", "gt", "lt", "unknown",
       "changed", "unchanged", "increased", "decreased", "inc_by", "dec_by")
FIRST_OPS = ("exact", "range", "gt", "lt", "unknown")
NEXT_OPS = ("exact", "range", "gt", "lt", "changed", "unchanged", "increased", "decreased",
            "inc_by", "dec_by")
OP_ARGS = {"exact": 1, "range": 2, "gt": 1, "lt": 1, "unknown": 0, "changed": 0, "unchanged": 0,
           "increased": 0, "decreased": 0, "inc_by": 1, "dec_by": 1}
_OP_ALIASES = {
    "=": "exact", "==": "exact", "eq": "exact", "value": "exact",
    "between": "range", "in": "range",
    ">": "gt", "bigger": "gt", "greater": "gt", "<": "lt", "smaller": "lt", "less": "lt",
    "?": "unknown", "any": "unknown",
    "!=": "changed", "ne": "changed", "same": "unchanged", "==old": "unchanged",
    "inc": "increased", "up": "increased", "dec": "decreased", "down": "decreased",
    "+=": "inc_by", "incby": "inc_by", "increased_by": "inc_by", "inc-by": "inc_by",
    "-=": "dec_by", "decby": "dec_by", "decreased_by": "dec_by", "dec-by": "dec_by",
}
# PRE_CMP_* codes of native/scan.c
_CODE = {"exact": 0, "range": 1, "gt": 2, "lt": 3, "changed": 4, "unchanged": 5, "increased": 6,
         "decreased": 7, "inc_by": 8, "dec_by": 9}
_EQ, _RANGE, _GT, _LT, _CHANGED, _UNCHANGED, _INCREASED, _DECREASED, _INC_BY, _DEC_BY = range(10)
_NEEDS_OLD = {"changed", "unchanged", "increased", "decreased", "inc_by", "dec_by"}

REGION_KINDS = ("all", "image", "heap", "private", "mapped")   # "heap" = "private" minus thread stacks
_KIND_TYPES = {"all": None, "image": (w.MEM_IMAGE,), "heap": (w.MEM_PRIVATE,),
               "private": (w.MEM_PRIVATE,), "mapped": (w.MEM_MAPPED,)}

CHUNK = 4 << 20                 # bytes of target memory read (and compared) at once
_PAGE = 0x1000
_BLOCK = 1 << 18                # candidates processed per block in a next scan
_GAP = 64 << 10                 # sparse candidates further apart than this are read separately
_OUT_CAP = 1 << 16              # native output buffer capacity (entries)
_PROGRESS_EVERY = 0.1           # seconds between progress callbacks

_SESSION_FORMAT = "paradox-re-scan"
_SESSION_VERSION = 1
_META = "session.json"

# memoryview cast codes for little-endian values (Windows x64: native byte order is little-endian)
_CAST = {ValueType.I8: "b", ValueType.U8: "B", ValueType.I16: "h", ValueType.U16: "H",
         ValueType.I32: "i", ValueType.U32: "I", ValueType.I64: "q", ValueType.U64: "Q",
         ValueType.F32: "f", ValueType.F64: "d"}
_BITS_CAST = {1: "B", 2: "H", 4: "I", 8: "Q"}


class ScanError(ParadoxError):
    """Invalid scan request or unusable session."""


class ScanCancelled(ScanError):
    """The scan was cancelled; the session keeps its previous results."""


# ------------------------------------------------------------------ tolerance
@dataclass(frozen=True)
class Tolerance:
    """How float values are compared with an operand.

    mode "auto"     round to the number of decimals the operand was typed with (default)
         "round"    round to 'value' decimals: [a - 0.5e-N, a + 0.5e-N)
         "epsilon"  |v - a| <= value
         "exact"    v equals a converted to the value type (f32: rounded to single precision)
    """
    mode: str = "auto"
    value: float = 0.0

    @classmethod
    def parse(cls, spec: "Tolerance | str | float | int | None") -> "Tolerance":
        """None/'auto', 'exact', 'round:N' (also 'rounded:N', 'dN'), 'eps:X' (also 'epsilon:X', '+-X'),
        or a plain number (epsilon)."""
        if spec is None:
            return cls()
        if isinstance(spec, Tolerance):
            return spec
        if isinstance(spec, (int, float)):
            if spec < 0:
                raise ScanError("tolerance must be >= 0")
            return cls("epsilon", float(spec))
        t = str(spec).strip().lower()
        if t in ("", "auto", "default"):
            return cls()
        if t in ("exact", "none"):
            return cls("exact")
        for pre, mode in (("round:", "round"), ("rounded:", "round"), ("d", "round"),
                          ("eps:", "epsilon"), ("epsilon:", "epsilon"), ("+-", "epsilon"),
                          ("+/-", "epsilon")):
            if t.startswith(pre) and t[len(pre):]:
                rest = t[len(pre):]
                try:
                    v = int(rest) if mode == "round" else float(rest)
                except ValueError:
                    break
                if v < 0:
                    raise ScanError("tolerance must be >= 0: %r" % spec)
                return cls(mode, float(v))
        try:
            v = float(t)
        except ValueError:
            raise ScanError("bad tolerance %r (auto, exact, round:N, eps:X or a number)" % spec) from None
        if v < 0:
            raise ScanError("tolerance must be >= 0: %r" % spec)
        return cls("epsilon", v)

    def __str__(self) -> str:
        if self.mode == "round":
            return "round:%d" % int(self.value)
        if self.mode == "epsilon":
            return "eps:%s" % _num_text(self.value)
        return self.mode

    def interval(self, vt: ValueType, a) -> tuple[float, float, bool]:
        """(lo, hi, hi_open) of the float values that 'equal' operand a (text or number)."""
        x = _parse_float(vt, a)
        if self.mode == "exact":
            if vt is ValueType.F32:
                x = struct.unpack("<f", struct.pack("<f", x))[0]
            return x, x, False
        if self.mode == "epsilon":
            return x - self.value, x + self.value, False
        d = int(self.value) if self.mode == "round" else _decimals(a)
        h = 0.5 * 10.0 ** -d
        return x - h, x + h, True


def _num_text(v) -> str:
    if isinstance(v, float) and v.is_integer() and abs(v) < 1e16:
        return str(int(v))
    return repr(v) if isinstance(v, float) else str(v)


def _decimals(a) -> int:
    """Number of decimals an operand was given with ('12.50' -> 2, '12' -> 0, 0.1 -> 1)."""
    if isinstance(a, bool) or isinstance(a, int):
        return 0
    text = repr(float(a)) if isinstance(a, float) else str(a).strip().replace("_", "")
    if text.lower().lstrip("+-").startswith("0x"):
        return 0
    try:
        exp = Decimal(text).as_tuple().exponent
    except InvalidOperation:
        return 0
    return max(0, -exp) if isinstance(exp, int) else 0


def _parse_float(vt: ValueType, a) -> float:
    if isinstance(a, str):
        try:
            v = float(vt.parse(a)) if vt.is_float else float(ValueType.F64.parse(a))
        except ValueError as e:
            raise ScanError(str(e)) from None
    else:
        v = float(a)
    if math.isnan(v):
        raise ScanError("nan cannot be scanned for (it never compares equal); use 'unknown'")
    return v


# ------------------------------------------------------------------ comparison spec
@dataclass(frozen=True)
class _Compare:
    """A normalized comparison, as the kernels see it (see native/scan.c)."""
    vt: ValueType
    op: str
    code: int
    a: int | float
    b: int | float
    hi_open: bool
    align: int
    text: str           # human readable description

    @property
    def needs_old(self) -> bool:
        return self.op in _NEEDS_OLD


def normalize_op(op: str) -> str:
    """Canonical operation name ('=' -> 'exact', 'increased_by' -> 'inc_by', ...)."""
    key = str(op).strip().lower().replace(" ", "_")
    key = _OP_ALIASES.get(key, key)
    if key not in OPS:
        raise ScanError("unknown scan operation %r (one of: %s)" % (op, ", ".join(OPS)))
    return key


def default_align(vt: ValueType) -> int:
    """Default alignment of scanned addresses: min(size, 4), as Cheat Engine's 'fast scan'."""
    return min(vt.size, 4)


def _int_operand(vt: ValueType, x, what: str) -> int:
    try:
        if isinstance(x, str):
            return vt.parse(x)
        return vt.check(x)
    except ValueError as e:
        raise ScanError("%s: %s" % (what, e)) from None


def _delta_operand(x) -> int:
    try:
        if isinstance(x, str):
            return parse_int(x)
        if isinstance(x, float):
            if not x.is_integer():
                raise ValueError("%r is not an integer" % x)
            return int(x)
        return int(x)
    except ValueError as e:
        raise ScanError("delta: %s" % e) from None


def _make_compare(vt: ValueType, op: str, a, b, tolerance: Tolerance, align: int) -> _Compare:
    need = OP_ARGS[op]
    if need >= 1 and a is None:
        raise ScanError("'%s' needs a value" % op)
    if need >= 2 and b is None:
        raise ScanError("'%s' needs two values (low and high)" % op)
    code = _CODE[op]
    hi_open = False
    av: int | float = 0
    bv: int | float = 0
    if op in ("changed", "unchanged", "increased", "decreased"):
        text = op
    elif vt.is_int:
        if op in ("inc_by", "dec_by"):
            av = _delta_operand(a)
        else:
            av = _int_operand(vt, a, "value")
            if op == "range":
                bv = _int_operand(vt, b, "high value")
                if bv < av:
                    av, bv = bv, av
        text = op + " " + " ".join(str(v) for v in ((av, bv) if op == "range" else (av,)))
    else:
        if op in ("exact", "inc_by", "dec_by"):
            av, bv, hi_open = tolerance.interval(vt, a)
            text = "%s %s (%s)" % (op, a if isinstance(a, str) else _num_text(a), _interval_text(av, bv, hi_open))
        elif op == "range":
            av, bv = _parse_float(vt, a), _parse_float(vt, b)
            if bv < av:
                av, bv = bv, av
            text = "range %s %s" % (_num_text(av), _num_text(bv))
        else:
            av = _parse_float(vt, a)
            text = "%s %s" % (op, _num_text(av))
    return _Compare(vt, op, code, av, bv, hi_open, align, text)


def _interval_text(lo: float, hi: float, hi_open: bool) -> str:
    """'12345.45 <= v < 12345.55' style description of a float interval."""
    if lo == hi:
        return "v == %s" % _num_text(lo)
    return "%.15g <= v %s %.15g" % (lo, "<" if hi_open else "<=", hi)


# ------------------------------------------------------------------ kernels
class _Operand(ctypes.Union):
    _fields_ = [("i", ctypes.c_int64), ("f", ctypes.c_double)]


class _Params(ctypes.Structure):
    _fields_ = [("vt", ctypes.c_int32), ("op", ctypes.c_int32), ("align", ctypes.c_uint32),
                ("flags", ctypes.c_uint32), ("a", _Operand), ("b", _Operand)]


def _to_i64(v: int) -> int:
    v &= (1 << 64) - 1
    return v - (1 << 64) if v >= 1 << 63 else v


class _PyKernels:
    """Pure-Python implementation of the native/scan.c kernels (identical results).

    All entry points take raw memory addresses (of buffers the caller keeps alive) and return
    (address bytes, value bytes, count) ready to be appended to the session files."""
    native = False

    # ---------------------------------------------------------- public kernel interface
    def first(self, cmp: _Compare, ptr: int, n: int, base: int, start: int = 0):
        data = ctypes.string_at(ptr, n) if n else b""
        if cmp.vt.is_int and cmp.code == _EQ:
            offs = self._find_exact(cmp, data, base, start)
        else:
            offs = self._match(cmp, data, None, base, start)
        return self._emit(data, base, offs, cmp.vt.size)

    def snap(self, cmp: _Compare, cur_ptr: int, old_ptr: int, n: int, base: int, start: int = 0):
        cur = ctypes.string_at(cur_ptr, n) if n else b""
        old = ctypes.string_at(old_ptr, n) if n else b""
        if cur == old and cmp.op in ("changed", "increased", "decreased"):
            return b"", b"", 0          # shortcut: nothing changed in this chunk
        offs = self._match(cmp, cur, old if cmp.needs_old else None, base, start)
        return self._emit(cur, base, offs, cmp.vt.size)

    def next(self, cmp: _Compare, ptr: int, n: int, base: int, addrs_ptr: int, vals_ptr: int, count: int):
        if count <= 0:
            return b"", b"", 0
        size = cmp.vt.size
        data = ctypes.string_at(ptr, n) if n else b""
        addrs = array.array("Q")
        addrs.frombytes(ctypes.string_at(addrs_ptr, count * 8))
        oldraw = ctypes.string_at(vals_ptr, count * size)
        idx = [i for i, a in enumerate(addrs) if a >= base and a - base + size <= n]
        if not idx:
            return b"", b"", 0
        bitwise = cmp.vt.is_float and cmp.code in (_CHANGED, _UNCHANGED)
        code = _BITS_CAST[size] if bitwise else _CAST[cmp.vt]
        fmt = "<" + code
        unpack = struct.unpack_from
        cur = [unpack(fmt, data, addrs[i] - base)[0] for i in idx]
        olds_all = memoryview(oldraw).cast(code).tolist()
        olds = [olds_all[i] for i in idx]
        sel = _filter(cmp, cur, olds)
        keep = [addrs[idx[j]] for j in sel]
        out_a = array.array("Q", keep).tobytes()
        out_v = b"".join(data[a - base:a - base + size] for a in keep)
        return out_a, out_v, len(keep)

    # ---------------------------------------------------------- helpers
    @staticmethod
    def _emit(data: bytes, base: int, offs: list[int], size: int):
        if not offs:
            return b"", b"", 0
        out_a = array.array("Q", [base + o for o in offs]).tobytes()
        out_v = b"".join(data[o:o + size] for o in offs)
        return out_a, out_v, len(offs)

    @staticmethod
    def _first_offset(base: int, start: int, align: int) -> int:
        mis = (base + start) % align
        return start + (align - mis if mis else 0)

    def _find_exact(self, cmp: _Compare, data: bytes, base: int, start: int) -> list[int]:
        """Integer exact match via bytes.find (fast path of the first scan)."""
        size, align = cmp.vt.size, cmp.align
        needle = cmp.vt.pack(cmp.a)
        o0 = self._first_offset(base, start, align)
        out = []
        find = data.find
        pos = find(needle, o0)
        while pos >= 0:
            if (base + pos) % align == 0:
                out.append(pos)
            pos = find(needle, pos + 1)
        return out

    def _match(self, cmp: _Compare, cur: bytes, old: bytes | None, base: int, start: int) -> list[int]:
        """Offsets (ascending) of the aligned values in cur (vs. old) that satisfy cmp."""
        vt, align = cmp.vt, cmp.align
        size = vt.size
        n = len(cur)
        o0 = self._first_offset(base, start, align)
        if o0 + size > n:
            return []
        bitwise = vt.is_float and cmp.code in (_CHANGED, _UNCHANGED)
        code = _BITS_CAST[size] if bitwise else _CAST[vt]
        mcur = memoryview(cur)
        mold = memoryview(old) if old is not None else None
        runs = _runs(n, o0, size, align)
        out: list[int] = []
        for off, step, cnt in runs:
            vals = _run_values(mcur, code, size, off, step, cnt)
            olds = _run_values(mold, code, size, off, step, cnt) if mold is not None else None
            sel = _filter(cmp, vals, olds)
            out.extend(off + j * step for j in sel)
        if len(runs) > 1:
            out.sort()
        return out


def _runs(n: int, o0: int, size: int, align: int) -> list[tuple[int, int, int]]:
    """Decompose the aligned offsets {o0 + k*align : o + size <= n} into runs (offset, step, count)
    that can be unpacked with one memoryview cast each."""
    if align >= size:
        cnt = (n - o0 - size) // align + 1
        return [(o0, align, cnt)] if cnt > 0 else []
    runs = []
    for p in range(0, size, align):            # align < size: size is a multiple of align
        off = o0 + p
        if off + size <= n:
            runs.append((off, size, (n - off) // size))
    return runs


def _run_values(mv: memoryview, code: str, size: int, off: int, step: int, cnt: int) -> list:
    if cnt <= 0:
        return []
    if step == size:
        return mv[off:off + cnt * size].cast(code).tolist()
    span = (cnt - 1) * step + size
    return mv[off:off + span].cast(code)[::step // size].tolist()


def _filter(cmp: _Compare, vals: list, olds: list | None) -> list[int]:
    """Indices i where vals[i] (and olds[i]) satisfy the comparison. Mirrors DISPATCH_INT/FLT."""
    c, a, b = cmp.code, cmp.a, cmp.b
    e = enumerate
    if c == _EQ and cmp.vt.is_int:
        return [i for i, v in e(vals) if v == a]
    if c in (_EQ, _RANGE):
        if cmp.vt.is_float and cmp.hi_open:
            return [i for i, v in e(vals) if a <= v < b]
        return [i for i, v in e(vals) if a <= v <= b]
    if c == _GT:
        return [i for i, v in e(vals) if v > a]
    if c == _LT:
        return [i for i, v in e(vals) if v < a]
    pairs = e(zip(vals, olds))
    if c == _CHANGED:
        return [i for i, (v, o) in pairs if v != o]
    if c == _UNCHANGED:
        return [i for i, (v, o) in pairs if v == o]
    if c == _INCREASED:
        return [i for i, (v, o) in pairs if v > o]
    if c == _DECREASED:
        return [i for i, (v, o) in pairs if v < o]
    if cmp.vt.is_int:
        mask = (1 << (cmp.vt.size * 8)) - 1
        am = a & mask
        if c == _INC_BY:
            return [i for i, (v, o) in pairs if (v - o) & mask == am]
        return [i for i, (v, o) in pairs if (o - v) & mask == am]
    if c == _INC_BY:
        if cmp.hi_open:
            return [i for i, (v, o) in pairs if a <= v - o < b]
        return [i for i, (v, o) in pairs if a <= v - o <= b]
    if cmp.hi_open:
        return [i for i, (v, o) in pairs if a <= o - v < b]
    return [i for i, (v, o) in pairs if a <= o - v <= b]


class _NativeKernels:
    """ctypes front end of native/scan.c (same interface as _PyKernels)."""
    native = True

    def __init__(self, cap: int = _OUT_CAP):
        ver = native.bind("pre_scan_version", ctypes.c_int64, [])
        if ver is None or ver() != 1:
            raise OSError("pre_scan kernels not available")
        sz = ctypes.c_size_t
        vp = ctypes.c_void_p
        pp = ctypes.POINTER(_Params)
        self._first = native.bind("pre_scan_first", ctypes.c_int64,
                                  [vp, sz, ctypes.c_uint64, pp, sz, vp, vp, sz, ctypes.POINTER(sz)])
        self._snap = native.bind("pre_scan_snap", ctypes.c_int64,
                                 [vp, vp, sz, ctypes.c_uint64, pp, sz, vp, vp, sz, ctypes.POINTER(sz)])
        self._next = native.bind("pre_scan_next", ctypes.c_int64,
                                 [vp, sz, ctypes.c_uint64, pp, vp, vp, sz, vp, vp, sz])
        if not (self._first and self._snap and self._next):
            raise OSError("pre_scan kernels not available")
        self.cap = int(cap)                      # output entries per native call
        self._out_a = (ctypes.c_uint64 * self.cap)()
        self._out_v = (ctypes.c_ubyte * (self.cap * 8))()
        self._next_a = None
        self._next_v = None
        self._next_cap = 0
        self._stop = ctypes.c_size_t(0)
        self._params_cache: tuple | None = None

    def _params(self, cmp: _Compare) -> _Params:
        if self._params_cache is not None and self._params_cache[0] is cmp:
            return self._params_cache[1]
        p = _Params()
        p.vt, p.op, p.align = cmp.vt.code, cmp.code, cmp.align
        p.flags = 1 if cmp.hi_open else 0
        if cmp.vt.is_float and cmp.op not in ("changed", "unchanged", "increased", "decreased"):
            p.a.f, p.b.f = float(cmp.a), float(cmp.b)
        else:
            p.a.i, p.b.i = _to_i64(int(cmp.a)), _to_i64(int(cmp.b))
        self._params_cache = (cmp, p)
        return p

    @staticmethod
    def _check(rc: int, what: str) -> int:
        if rc < 0:
            raise ScanError("native %s failed with status %d" % (what, rc))
        return rc

    def _collect(self, call, cmp: _Compare, n: int, start: int):
        size = cmp.vt.size
        parts_a, parts_v, total = [], [], 0
        pos = start
        out_a, out_v = self._out_a, self._out_v
        while True:
            rc = self._check(call(pos), "scan")
            if rc:
                parts_a.append(ctypes.string_at(out_a, rc * 8))
                parts_v.append(ctypes.string_at(out_v, rc * size))
                total += rc
            if rc < self.cap:
                break
            pos = self._stop.value
            if pos + size > n:
                break
        return b"".join(parts_a), b"".join(parts_v), total

    def first(self, cmp: _Compare, ptr: int, n: int, base: int, start: int = 0):
        p = ctypes.byref(self._params(cmp))
        stop = ctypes.byref(self._stop)
        return self._collect(lambda pos: self._first(ptr, n, base, p, pos, self._out_a, self._out_v,
                                                     self.cap, stop), cmp, n, start)

    def snap(self, cmp: _Compare, cur_ptr: int, old_ptr: int, n: int, base: int, start: int = 0):
        p = ctypes.byref(self._params(cmp))
        stop = ctypes.byref(self._stop)
        return self._collect(lambda pos: self._snap(cur_ptr, old_ptr, n, base, p, pos, self._out_a,
                                                    self._out_v, self.cap, stop), cmp, n, start)

    def next(self, cmp: _Compare, ptr: int, n: int, base: int, addrs_ptr: int, vals_ptr: int, count: int):
        if count <= 0:
            return b"", b"", 0
        size = cmp.vt.size
        if count > self._next_cap:
            self._next_cap = max(count, 1024)
            self._next_a = (ctypes.c_uint64 * self._next_cap)()
            self._next_v = (ctypes.c_ubyte * (self._next_cap * 8))()
        rc = self._check(self._next(ptr, n, base, ctypes.byref(self._params(cmp)), addrs_ptr, vals_ptr,
                                    count, self._next_a, self._next_v, self._next_cap), "refine")
        if not rc:
            return b"", b"", 0
        return ctypes.string_at(self._next_a, rc * 8), ctypes.string_at(self._next_v, rc * size), rc


_use_native = True
_native_kernels: _NativeKernels | None = None
_native_failed = False


def set_native(enabled: bool) -> None:
    """Use (True, default) or bypass (False) the native kernels for subsequent scans."""
    global _use_native
    _use_native = bool(enabled)


def native_active() -> bool:
    """True if subsequent scans will use the native kernels."""
    return _kernels().native


def _kernels():
    global _native_kernels, _native_failed
    if _use_native and not _native_failed:
        if _native_kernels is None:
            try:
                _native_kernels = _NativeKernels()
            except OSError:
                _native_failed = True
        if _native_kernels is not None:
            return _native_kernels
    return _PyKernels()


# ------------------------------------------------------------------ memory helpers
class _Buffer:
    """Reusable ctypes buffer for chunked reads of target memory."""

    def __init__(self, size: int):
        self.cap = size
        self.buf = (ctypes.c_ubyte * size)()
        self.ptr = ctypes.addressof(self.buf)

    def read(self, proc: Process, addr: int, n: int, offset: int = 0) -> bool:
        """All-or-nothing read of n bytes at addr into the buffer at 'offset'."""
        if n <= 0:
            return True
        if offset + n > self.cap:
            raise ValueError("read larger than the buffer")
        return proc.read_into(addr, self.buf, n, offset) == n


# ------------------------------------------------------------------ thread stacks
class _THREAD_BASIC_INFORMATION(ctypes.Structure):
    _fields_ = [("ExitStatus", ctypes.c_long), ("TebBaseAddress", ctypes.c_void_p),
                ("UniqueProcess", ctypes.c_void_p), ("UniqueThread", ctypes.c_void_p),
                ("AffinityMask", ctypes.c_size_t), ("Priority", ctypes.c_long), ("BasePriority", ctypes.c_long)]


_NTQIT = None
_THREAD_BASIC = 0                   # THREADINFOCLASS ThreadBasicInformation
_TEB_DEALLOCATION_STACK = 0x1478    # x64 TEB.DeallocationStack (lowest address of the reservation)


def _nt_query_thread():
    global _NTQIT
    if _NTQIT is None:
        import ctypes.wintypes as wt
        fn = ctypes.WinDLL("ntdll").NtQueryInformationThread
        fn.restype = ctypes.c_long
        fn.argtypes = [wt.HANDLE, ctypes.c_int, ctypes.c_void_p, wt.ULONG, ctypes.POINTER(wt.ULONG)]
        _NTQIT = fn
    return _NTQIT


def thread_stacks(proc: Process) -> list[tuple[int, int]]:
    """Address ranges [low, high) of the stacks of every thread of the process, merged and sorted.

    For each thread: NtQueryInformationThread(ThreadBasicInformation) gives the TEB address, the
    TEB's NT_TIB gives StackBase and StackLimit (ReadProcessMemory through proc). The range covers
    the whole stack reservation: from TEB.DeallocationStack (or the allocation base of the region at
    StackLimit) up to StackBase. Threads that cannot be queried are skipped."""
    ntq = _nt_query_thread()
    out = []
    for tid in proc.threads():
        h = w.OpenThread(w.THREAD_QUERY_LIMITED_INFORMATION, False, tid) or \
            w.OpenThread(w.THREAD_QUERY_INFORMATION, False, tid)
        if not h:
            continue
        try:
            tbi = _THREAD_BASIC_INFORMATION()
            if ntq(h, _THREAD_BASIC, ctypes.byref(tbi), ctypes.sizeof(tbi), None) != 0:
                continue
            teb = tbi.TebBaseAddress or 0
        finally:
            w.CloseHandle(h)
        tib = proc.try_read(teb, 0x18) if teb else None
        if tib is None:
            continue
        stack_base, stack_limit = struct.unpack_from("<QQ", tib, 8)
        if not stack_base or not stack_limit or stack_limit >= stack_base:
            continue
        low = stack_limit
        dealloc = proc.try_read_ptr(teb + _TEB_DEALLOCATION_STACK)
        if dealloc and dealloc < low and stack_base - dealloc <= (1 << 30):
            low = dealloc
        r = proc.region_at(stack_limit)
        if r is not None and r.alloc_base and r.alloc_base < low:
            low = r.alloc_base
        out.append((low, stack_base))
    out.sort()
    merged: list[list[int]] = []
    for lo, hi in out:
        if merged and lo <= merged[-1][1]:
            merged[-1][1] = max(merged[-1][1], hi)
        else:
            merged.append([lo, hi])
    return [(lo, hi) for lo, hi in merged]


def _subtract(regions: list, holes: list[tuple[int, int]]) -> list:
    """Regions with the [lo, hi) holes cut out (pieces keep the region's attributes)."""
    import dataclasses
    if not holes:
        return regions
    out = []
    for r in regions:
        pieces = [(r.base, r.end)]
        for lo, hi in holes:
            if hi <= r.base or lo >= r.end:
                continue
            nxt = []
            for a, b in pieces:
                if hi <= a or lo >= b:
                    nxt.append((a, b))
                    continue
                if a < lo:
                    nxt.append((a, lo))
                if hi < b:
                    nxt.append((hi, b))
            pieces = nxt
        for a, b in pieces:
            out.append(r if (a, b) == (r.base, r.end) else dataclasses.replace(r, base=a, size=b - a))
    return out


def scan_regions(proc: Process, *, writable_only: bool = True, region_kind: str = "all", start: int = 0,
                 end: int | None = None, module: str | None = None, include_stacks: bool = False) -> list:
    """The memory regions a first scan covers (process.Region list, ascending, clipped).
    region_kind "heap" leaves out the threads' stacks unless include_stacks is True."""
    kind = (region_kind or "all").lower()
    if kind not in _KIND_TYPES:
        raise ScanError("unknown region kind %r (one of: %s)" % (region_kind, ", ".join(REGION_KINDS)))
    end = w.USER_SPACE_END if end is None else end
    if module:
        m = proc.module(module)
        if m is None:
            raise ScanError("no module %s in %s" % (module, proc.name))
        start, end = max(start, m.base), min(end, m.end)
    if end <= start:
        return []
    regions = list(proc.regions(start, end, writable=True if writable_only else None,
                                types=_KIND_TYPES[kind]))
    if kind == "heap" and not include_stacks:
        regions = _subtract(regions, thread_stacks(proc))
    return regions


def _slots(base: int, n: int, size: int, align: int) -> int:
    """Number of aligned values that fit wholly in [base, base + n)."""
    o0 = (-base) % align
    if n < o0 + size:
        return 0
    return (n - o0 - size) // align + 1


def _check_alive(proc: Process) -> None:
    """Raise ScanError if the target exited: its memory reads fail, and the scan would otherwise
    silently store an empty (or partial) result set."""
    if not proc.is_running():
        raise ScanError("%s (pid %d) exited during the scan; the scan was discarded"
                        % (proc.name, proc.pid))


def _check_cancel(cancel) -> None:
    if cancel is None:
        return
    hit = cancel.is_set() if hasattr(cancel, "is_set") else cancel()
    if hit:
        raise ScanCancelled("scan cancelled")


class _Progress:
    """Throttled progress callback: progress(done, total, found)."""

    def __init__(self, fn, total: int):
        self.fn = fn
        self.total = total
        self.last = 0.0

    def __call__(self, done: int, found: int, final: bool = False) -> None:
        if self.fn is None:
            return
        now = time.perf_counter()
        if final or now - self.last >= _PROGRESS_EVERY:
            self.last = now
            self.fn(done, self.total, found)


# ------------------------------------------------------------------ session files
class _ListWriter:
    """Appends (address, value) results to the .addr/.val files of one generation."""

    def __init__(self, addr_path: str, val_path: str):
        self.fa = open(addr_path, "wb")
        self.fv = open(val_path, "wb")
        self.count = 0

    def write(self, addr_bytes: bytes, val_bytes: bytes, n: int) -> None:
        if n:
            self.fa.write(addr_bytes)
            self.fv.write(val_bytes)
            self.count += n

    def close(self) -> None:
        self.fa.close()
        self.fv.close()


class _SnapWriter:
    """Writes the raw memory snapshot of an unknown-value first scan (.snap data + .sidx index)."""

    def __init__(self, snap_path: str, idx_path: str, size: int, align: int):
        self.f = open(snap_path, "wb")
        self.idx_path = idx_path
        self.entries: list[list[int]] = []        # [base, size, file offset]
        self.offset = 0
        self.size, self.align = size, align
        self.bytes = 0

    def add(self, base: int, ptr: int, n: int) -> None:
        if n <= 0:
            return
        self.f.write(ctypes.string_at(ptr, n))
        last = self.entries[-1] if self.entries else None
        if last is not None and last[0] + last[1] == base:
            last[1] += n
        else:
            self.entries.append([base, n, self.offset])
        self.offset += n
        self.bytes += n

    @property
    def count(self) -> int:
        return sum(_slots(b, n, self.size, self.align) for b, n, _ in self.entries)

    def close(self) -> None:
        self.f.close()
        arr = array.array("Q", [v for e in self.entries for v in e])
        with open(self.idx_path, "wb") as f:
            arr.tofile(f)


def _read_snap_index(path: str) -> list[tuple[int, int, int]]:
    arr = array.array("Q")
    with open(path, "rb") as f:
        arr.frombytes(f.read())
    return [(arr[i], arr[i + 1], arr[i + 2]) for i in range(0, len(arr), 3)]


def session_path(name_or_path: str) -> str:
    """Directory of a session: a bare name lives under sessions/, anything with a path separator
    (or an absolute path) is used as is."""
    t = str(name_or_path).strip()
    if not t:
        raise ScanError("empty session name")
    if os.path.isabs(t) or "/" in t or "\\" in t or t.startswith("."):
        return os.path.abspath(t)
    return os.path.join(SESSIONS_DIR, t)


def list_sessions(root: str | None = None) -> list["ScanSession"]:
    """Sessions stored directly under root (default sessions/), sorted by name."""
    root = root or SESSIONS_DIR
    out = []
    if not os.path.isdir(root):
        return out
    for name in sorted(os.listdir(root)):
        d = os.path.join(root, name)
        if os.path.isfile(os.path.join(d, _META)):
            try:
                out.append(ScanSession.load(d))
            except ScanError:
                pass
    return out


@dataclass
class ScanStats:
    """Figures of one scan (first or next)."""
    op: str                 # canonical op
    text: str               # description, e.g. "exact 12345.5 [12345.45..12345.55)"
    before: int             # candidates before the scan (0 for a first scan)
    count: int              # candidates after
    bytes: int              # target memory bytes compared
    regions: int            # memory regions (first scan) or candidates examined (next scan)
    seconds: float
    native: bool

    @property
    def rate(self) -> float:
        """Bytes per second."""
        return self.bytes / self.seconds if self.seconds > 0 else 0.0


class ScanSession:
    """Candidates of a scan, stored on disk in a session directory.

    Attributes: path, vtype, align, count, pid, process, mode ("list" or "snapshot"), history
    (list of dicts, one per scan), tolerance (default for float compares), stats (ScanStats of the
    last scan in this Python process, or None).

    Files: session.json (metadata) plus per generation NNNN.addr (u64 addresses, ascending) and
    NNNN.val (raw values, size bytes each) or, for an unknown-value first scan, NNNN.snap (raw memory)
    and NNNN.sidx (u64 triples base, size, file offset). The previous generation is kept for undo().
    """

    def __init__(self, path: str, meta: dict):
        self.path = path
        self._meta = meta
        self.stats: ScanStats | None = None

    # -------------------------------------------------------------- metadata
    @property
    def vtype(self) -> ValueType:
        return ValueType.parse_name(self._meta["vtype"])

    @property
    def count(self) -> int:
        return int(self._meta["count"])

    @property
    def align(self) -> int:
        return int(self._meta["align"])

    @property
    def pid(self) -> int:
        return int(self._meta.get("pid") or 0)

    @property
    def process(self) -> str:
        return self._meta.get("process", "")

    @property
    def mode(self) -> str:
        return self._meta["mode"]

    @property
    def gen(self) -> int:
        return int(self._meta["gen"])

    @property
    def history(self) -> list[dict]:
        return list(self._meta.get("history", []))

    @property
    def tolerance(self) -> Tolerance:
        return Tolerance.parse(self._meta.get("tolerance"))

    @property
    def filters(self) -> dict:
        return dict(self._meta.get("filters", {}))

    @property
    def name(self) -> str:
        return os.path.basename(self.path.rstrip("\\/"))

    @property
    def can_undo(self) -> bool:
        return self._meta.get("prev") is not None

    def __len__(self) -> int:
        return self.count

    def __repr__(self) -> str:
        return "<ScanSession %s %s %d %s>" % (self.name, self.vtype.short, self.count, self.mode)

    # -------------------------------------------------------------- files
    @staticmethod
    def _gen_files(path: str, gen: int, mode: str) -> list[str]:
        exts = (".addr", ".val") if mode == "list" else (".snap", ".sidx")
        return [os.path.join(path, "%04d%s" % (gen, e)) for e in exts]

    def _files(self, gen: int | None = None, mode: str | None = None) -> list[str]:
        return self._gen_files(self.path, self.gen if gen is None else gen, mode or self.mode)

    def _write_meta(self) -> None:
        self._meta["updated"] = time.strftime("%Y-%m-%d %H:%M:%S")
        tmp = os.path.join(self.path, _META + ".tmp")
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(self._meta, f, indent=1)
        os.replace(tmp, os.path.join(self.path, _META))

    @staticmethod
    def _remove(paths: Iterable[str]) -> None:
        for p in paths:
            try:
                os.remove(p)
            except OSError:
                pass

    @classmethod
    def _create(cls, path: str, vt: ValueType, align: int, proc: Process, filters: dict,
                tolerance: Tolerance) -> "ScanSession":
        os.makedirs(path, exist_ok=True)
        # replace an existing session in that directory (only files a session owns)
        for n in os.listdir(path):
            if n == _META or n.endswith((".addr", ".val", ".snap", ".sidx", ".tmp")):
                cls._remove([os.path.join(path, n)])
        now = time.strftime("%Y-%m-%d %H:%M:%S")
        meta = {"format": _SESSION_FORMAT, "version": _SESSION_VERSION, "vtype": vt.short, "align": align,
                "pid": proc.pid, "process": proc.name, "filters": filters, "tolerance": str(tolerance),
                "created": now, "updated": now, "gen": 0, "mode": "list", "count": 0, "prev": None,
                "history": []}
        return cls(path, meta)

    def _commit(self, gen: int, mode: str, count: int, entry: dict) -> None:
        prev = self._meta.get("prev")
        if prev is not None:
            self._remove(self._files(prev["gen"], prev["mode"]))
        if self._meta["history"]:
            self._meta["prev"] = {"gen": self.gen, "mode": self.mode, "count": self.count}
        else:
            self._meta["prev"] = None
        self._meta.update(gen=gen, mode=mode, count=count)
        self._meta["history"].append(entry)
        self._write_meta()

    # -------------------------------------------------------------- public API
    @classmethod
    def load(cls, path: str) -> "ScanSession":
        """Open a session directory (or a session name under sessions/)."""
        d = session_path(path)
        meta_path = os.path.join(d, _META)
        try:
            with open(meta_path, "r", encoding="utf-8") as f:
                meta = json.load(f)
        except FileNotFoundError:
            raise ScanError("no scan session at %s" % d) from None
        except (OSError, ValueError) as e:
            raise ScanError("cannot read %s: %s" % (meta_path, e)) from None
        if meta.get("format") != _SESSION_FORMAT or int(meta.get("version", 0)) > _SESSION_VERSION:
            raise ScanError("%s is not a supported scan session" % meta_path)
        s = cls(d, meta)
        if s.gen > 0:
            missing = [p for p in s._files() if not os.path.isfile(p)]
            if missing:
                raise ScanError("scan session %s is incomplete (missing %s)" % (d, os.path.basename(missing[0])))
        return s

    def save(self, path: str) -> None:
        """Write the session to 'path' (a directory, or a name under sessions/). Saving to another
        directory copies the current results there (without undo history); this object keeps
        using its own directory."""
        dst = session_path(path)
        if os.path.normcase(dst) == os.path.normcase(os.path.abspath(self.path)):
            self._write_meta()
            return
        os.makedirs(dst, exist_ok=True)
        for n in os.listdir(dst):
            if n == _META or n.endswith((".addr", ".val", ".snap", ".sidx", ".tmp")):
                self._remove([os.path.join(dst, n)])
        if self.gen > 0:
            for src in self._files():
                shutil.copyfile(src, os.path.join(dst, os.path.basename(src)))
        meta = json.loads(json.dumps(self._meta))
        meta["prev"] = None
        other = ScanSession(dst, meta)
        other._write_meta()

    def delete(self) -> None:
        """Remove the session's files (and its directory when it is then empty)."""
        if os.path.isdir(self.path):
            for n in os.listdir(self.path):
                if n == _META or n.endswith((".addr", ".val", ".snap", ".sidx", ".tmp")):
                    self._remove([os.path.join(self.path, n)])
            try:
                os.rmdir(self.path)
            except OSError:
                pass

    def undo(self) -> None:
        """Return to the results before the last next scan (one level)."""
        prev = self._meta.get("prev")
        if prev is None:
            raise ScanError("nothing to undo")
        self._remove(self._files())
        self._meta.update(gen=prev["gen"], mode=prev["mode"], count=prev["count"], prev=None)
        if self._meta["history"]:
            self._meta["history"].pop()
        self._write_meta()

    def iter_results(self) -> Iterator[tuple[int, int | float]]:
        """All candidates in address order as (address, previous value)."""
        if self.gen == 0 or self.count == 0:
            return
        vt = self.vtype
        size = vt.size
        code = _CAST[vt]
        if self.mode == "list":
            fa_path, fv_path = self._files()
            with open(fa_path, "rb") as fa, open(fv_path, "rb") as fv:
                while True:
                    raw = fa.read(_BLOCK * 8)
                    if not raw:
                        break
                    addrs = array.array("Q")
                    addrs.frombytes(raw)
                    vals = memoryview(fv.read(len(addrs) * size)).cast(code).tolist()
                    yield from zip(addrs, vals)
            return
        snap_path, idx_path = self._files()
        align = self.align
        with open(snap_path, "rb") as f:
            for base, n, off in _read_snap_index(idx_path):
                pos = 0
                while pos < n:
                    scan_len = min(CHUNK, n - pos)
                    rd = min(scan_len + size - 1, n - pos)
                    f.seek(off + pos)
                    data = f.read(rd)
                    o = _PyKernels._first_offset(base + pos, 0, align)
                    while o < scan_len and o + size <= len(data):
                        yield base + pos + o, struct.unpack_from(vt.fmt, data, o)[0]
                        o += align
                    pos += scan_len

    def results(self, limit: int | None = None) -> list[tuple[int, int | float]]:
        """The first 'limit' candidates (all when None) as (address, previous value)."""
        out = []
        if limit is not None and limit <= 0:
            return out
        for item in self.iter_results():
            out.append(item)
            if limit is not None and len(out) >= limit:
                break
        return out

    def addresses(self, limit: int | None = None) -> list[int]:
        return [a for a, _ in self.results(limit)]

    def current_values(self, proc: Process, limit: int | None = None) -> list[tuple[int, object, object]]:
        """(address, previous value, current value or None if unreadable) of the first candidates."""
        vt = self.vtype
        return [(a, v, proc.try_read_value(a, vt)) for a, v in self.results(limit)]


# ------------------------------------------------------------------ scanning
def _vtype(vtype) -> ValueType:
    if isinstance(vtype, ValueType):
        return vtype
    try:
        return ValueType.parse_name(str(vtype))
    except ValueError as e:
        raise ScanError(str(e)) from None


def _new_session_dir(proc: Process) -> str:
    stem = os.path.splitext(proc.name)[0] or "process"
    return os.path.join(SESSIONS_DIR, "%s-%d-%s-%04x" % (stem, proc.pid, time.strftime("%Y%m%d-%H%M%S"),
                                                         random.getrandbits(16)))


def _arg_text(v) -> str | None:
    if v is None:
        return None
    return v if isinstance(v, str) else _num_text(v)


def first_scan(proc: Process, vtype, op: str, a=None, b=None, *, writable_only: bool = True,
               align: int | None = None, start: int = 0, end: int | None = None, tolerance=None,
               progress: Callable[[int, int, int], None] | None = None, region_kind: str = "all",
               module: str | None = None, session_dir: str | None = None, cancel=None,
               chunk_size: int = CHUNK, include_stacks: bool = False) -> ScanSession:
    """Scan the process memory for values of type 'vtype' matching op (FIRST_OPS).

    proc           open Process (read access is enough)
    vtype          ValueType or its name ("f64", "float", ...)
    op, a, b       operation and operands; operands may be numbers or text as typed by a user
    writable_only  only writable memory (default); False adds read-only data (and code)
    align          address alignment (1, 2, 4, 8, ...); default min(size, 4)
    start, end     address range limit (end exclusive; default the whole user space)
    tolerance      float compare mode, see Tolerance.parse (default "auto"); kept for next scans
    progress       callback(done_bytes, total_bytes, found), called at most every 0.1 s
    region_kind    "all", "image", "heap" (private memory without thread stacks), "private" or
                   "mapped"
    include_stacks with region_kind "heap": keep the threads' stacks
    module         only memory inside this module's image
    session_dir    session directory or name (default: a new directory under sessions/)
    cancel         threading.Event (or callable returning True) that aborts with ScanCancelled
    Returns the new ScanSession (results on disk; .stats holds speed figures).
    """
    vt = _vtype(vtype)
    op = normalize_op(op)
    if op not in FIRST_OPS:
        raise ScanError("'%s' needs a previous scan (first scan: %s)" % (op, ", ".join(FIRST_OPS)))
    align = default_align(vt) if align is None else int(align)
    if align < 1 or align > 4096:
        raise ScanError("alignment must be between 1 and 4096")
    if chunk_size < _PAGE or chunk_size % _PAGE:
        raise ScanError("chunk_size must be a multiple of 4096")
    tol = Tolerance.parse(tolerance)
    cmp = _make_compare(vt, op, a, b, tol, align) if op != "unknown" else None
    regions = scan_regions(proc, writable_only=writable_only, region_kind=region_kind, start=start,
                           end=end, module=module, include_stacks=include_stacks)
    total = sum(r.size for r in regions)
    filters = {"writable_only": bool(writable_only), "region_kind": region_kind, "start": start,
               "end": end, "module": module}
    if (region_kind or "").lower() == "heap":
        filters["include_stacks"] = bool(include_stacks)
    path = session_path(session_dir) if session_dir else _new_session_dir(proc)
    session = ScanSession._create(path, vt, align, proc, filters, tol)
    kern = _kernels()
    size = vt.size
    gen = 1
    prog = _Progress(progress, total)
    buf = _Buffer(chunk_size + 8)
    t0 = time.perf_counter()
    done = 0
    if op == "unknown":
        writer = _SnapWriter(*ScanSession._gen_files(path, gen, "snapshot"), size, align)
    else:
        writer = _ListWriter(*ScanSession._gen_files(path, gen, "list"))
    try:
        for r in regions:
            pos = r.base
            while pos < r.end:
                _check_cancel(cancel)
                scan_len = min(chunk_size, r.end - pos)
                if op == "unknown":
                    if buf.read(proc, pos, scan_len):
                        writer.add(pos, buf.ptr, scan_len)
                    else:
                        _check_alive(proc)
                        for pg in range(pos, pos + scan_len, _PAGE):
                            n = min(_PAGE, pos + scan_len - pg)
                            if buf.read(proc, pg, n):
                                writer.add(pg, buf.ptr, n)
                else:
                    n = min(scan_len + size - 1, r.end - pos)
                    if buf.read(proc, pos, n):
                        writer.write(*kern.first(cmp, buf.ptr, n, pos))
                    else:
                        _check_alive(proc)
                        _first_by_page(proc, kern, cmp, buf, writer, pos, scan_len, r.end)
                done += scan_len
                pos += scan_len
                prog(done, writer.count)
        _check_alive(proc)
    except BaseException:
        writer.close()
        ScanSession._remove(ScanSession._gen_files(path, gen, "snapshot" if op == "unknown" else "list"))
        raise
    writer.close()
    secs = time.perf_counter() - t0
    count = writer.count
    prog(done, count, final=True)
    text = "unknown" if cmp is None else cmp.text
    session.stats = ScanStats(op, text, 0, count, done, len(regions), secs, kern.native)
    entry = {"scan": "first", "op": op, "a": _arg_text(a), "b": _arg_text(b), "text": text,
             "count": count, "bytes": done, "regions": len(regions), "seconds": round(secs, 6),
             "native": kern.native, "time": time.strftime("%Y-%m-%d %H:%M:%S")}
    session._commit(gen, "snapshot" if op == "unknown" else "list", count, entry)
    return session


def _first_by_page(proc, kern, cmp, buf, writer, pos, scan_len, region_end) -> None:
    """Slow path of a first scan: the chunk was not fully readable, scan it page by page."""
    size = cmp.vt.size
    for pg in range(pos, pos + scan_len, _PAGE):
        own = min(_PAGE, pos + scan_len - pg)
        n = min(own + size - 1, region_end - pg)
        if buf.read(proc, pg, n):
            writer.write(*kern.first(cmp, buf.ptr, n, pg))
        elif buf.read(proc, pg, own):
            writer.write(*kern.first(cmp, buf.ptr, own, pg))


def next_scan(proc: Process, session: ScanSession, op: str, a=None, b=None, *, tolerance=None,
              progress: Callable[[int, int, int], None] | None = None, cancel=None,
              chunk_size: int = CHUNK) -> ScanSession:
    """Refine 'session' in place with op (NEXT_OPS) against the current memory of proc.

    Ops comparing with the previous value (changed, unchanged, increased, decreased, inc_by, dec_by)
    use the value each candidate had at the previous scan. Candidates whose memory is no longer
    readable are dropped. tolerance defaults to the session's (from the first scan).
    progress(done, total, found) counts bytes for a snapshot session, candidates otherwise.
    Returns the session (now holding the survivors and their current values).
    """
    op = normalize_op(op)
    if op not in NEXT_OPS:
        raise ScanError("'%s' is only valid for a first scan" % op)
    if session.gen == 0:
        raise ScanError("session has no results yet")
    if chunk_size < _PAGE or chunk_size % _PAGE:
        raise ScanError("chunk_size must be a multiple of 4096")
    vt = session.vtype
    tol = Tolerance.parse(tolerance) if tolerance is not None else session.tolerance
    cmp = _make_compare(vt, op, a, b, tol, session.align)
    kern = _kernels()
    gen = session.gen + 1
    before = session.count
    new_files = session._gen_files(session.path, gen, "list")
    writer = _ListWriter(*new_files)
    t0 = time.perf_counter()
    try:
        if session.mode == "snapshot":
            nbytes, examined = _next_snapshot(proc, session, kern, cmp, writer, progress, cancel, chunk_size)
        else:
            nbytes, examined = _next_list(proc, session, kern, cmp, writer, progress, cancel, chunk_size)
        _check_alive(proc)
    except BaseException:
        writer.close()
        ScanSession._remove(new_files)
        raise
    writer.close()
    secs = time.perf_counter() - t0
    count = writer.count
    session.stats = ScanStats(op, cmp.text, before, count, nbytes, examined, secs, kern.native)
    entry = {"scan": "next", "op": op, "a": _arg_text(a), "b": _arg_text(b), "text": cmp.text,
             "count": count, "bytes": nbytes, "seconds": round(secs, 6), "native": kern.native,
             "time": time.strftime("%Y-%m-%d %H:%M:%S")}
    if tolerance is not None:
        entry["tolerance"] = str(tol)
    session._commit(gen, "list", count, entry)
    return session


def _next_snapshot(proc, session, kern, cmp, writer, progress, cancel, chunk_size) -> tuple[int, int]:
    """Compare a snapshot session with current memory chunk by chunk."""
    size = cmp.vt.size
    snap_path, idx_path = session._files()
    entries = _read_snap_index(idx_path)
    total = sum(n for _, n, _ in entries)
    prog = _Progress(progress, total)
    cur = _Buffer(chunk_size + 8)
    old = _Buffer(chunk_size + 8)
    small = _Buffer(_PAGE + 8)
    old_mv = memoryview(old.buf).cast("B")
    done = 0
    with open(snap_path, "rb") as f:
        for base, n_entry, off in entries:
            pos = 0
            while pos < n_entry:
                _check_cancel(cancel)
                scan_len = min(chunk_size, n_entry - pos)
                n = min(scan_len + size - 1, n_entry - pos)
                f.seek(off + pos)
                if f.readinto(old_mv[:n]) != n:
                    raise ScanError("snapshot file %s is truncated" % snap_path)
                addr = base + pos
                if cur.read(proc, addr, n):
                    writer.write(*kern.snap(cmp, cur.ptr, old.ptr, n, addr))
                else:
                    # partly unreadable now: compare page by page what can still be read
                    for pg in range(0, scan_len, _PAGE):
                        own = min(_PAGE, scan_len - pg)
                        m = min(own + size - 1, n - pg)
                        if not small.read(proc, addr + pg, m):
                            m = own
                            if not small.read(proc, addr + pg, m):
                                continue
                        writer.write(*kern.snap(cmp, small.ptr, old.ptr + pg, m, addr + pg))
                pos += scan_len
                done += scan_len
                prog(done, writer.count)
    prog(done, writer.count, final=True)
    return done, total


def _next_list(proc, session, kern, cmp, writer, progress, cancel, chunk_size) -> tuple[int, int]:
    """Refine an address list: read the memory around the candidates region by region."""
    size = cmp.vt.size
    fa_path, fv_path = session._files()
    total = session.count
    prog = _Progress(progress, total)
    if total == 0:
        prog(0, 0, final=True)
        return 0, 0
    with open(fa_path, "rb") as fa:
        first = struct.unpack("<Q", fa.read(8))[0]
        fa.seek((total - 1) * 8)
        last = struct.unpack("<Q", fa.read(8))[0]
    regions = list(proc.regions(first, last + size))
    nreg = len(regions)
    buf = _Buffer(chunk_size + 8)
    one = _Buffer(16)
    vals_buf = _Buffer(_BLOCK * 8)
    ri = 0
    done = 0
    nbytes = 0
    with open(fa_path, "rb") as fa, open(fv_path, "rb") as fv:
        vals_mv = memoryview(vals_buf.buf).cast("B")
        while True:
            _check_cancel(cancel)
            raw = fa.read(_BLOCK * 8)
            if not raw:
                break
            addrs = array.array("Q")
            addrs.frombytes(raw)
            n = len(addrs)
            if fv.readinto(vals_mv[:n * size]) != n * size:
                raise ScanError("session file %s is truncated" % fv_path)
            a_ptr = addrs.buffer_info()[0]
            v_ptr = vals_buf.ptr
            i = 0
            while i < n:
                a0 = addrs[i]
                while ri < nreg and regions[ri].end < a0 + size:
                    ri += 1
                if ri >= nreg:
                    break
                r = regions[ri]
                if a0 < r.base:
                    i = bisect.bisect_left(addrs, r.base, i, n)
                    continue
                j = bisect.bisect_right(addrs, r.end - size, i, n)
                while i < j:
                    _check_cancel(cancel)
                    lo = addrs[i]
                    k = bisect.bisect_right(addrs, min(lo + chunk_size, r.end) - size, i, j)
                    if k - i <= 64 and addrs[k - 1] + size - lo > _GAP:
                        groups = []
                        g = i
                        for m in range(i + 1, k):
                            if addrs[m] - addrs[m - 1] > _GAP:
                                groups.append((g, m))
                                g = m
                        groups.append((g, k))
                    else:
                        groups = [(i, k)]
                    for gi, gk in groups:
                        glo = addrs[gi]
                        span = addrs[gk - 1] + size - glo
                        if buf.read(proc, glo, span):
                            writer.write(*kern.next(cmp, buf.ptr, span, glo, a_ptr + gi * 8,
                                                    v_ptr + gi * size, gk - gi))
                            nbytes += span
                        else:
                            for m in range(gi, gk):
                                am = addrs[m]
                                if one.read(proc, am, size):
                                    writer.write(*kern.next(cmp, one.ptr, size, am, a_ptr + m * 8,
                                                            v_ptr + m * size, 1))
                                    nbytes += size
                    i = k
                prog(done + i, writer.count)
            done += n
            prog(done, writer.count)
    prog(done, writer.count, final=True)
    return nbytes, done


# ------------------------------------------------------------------ write / freeze / watch
def write_results(proc: Process, session: ScanSession, value, *, limit: int | None = None,
                  indices: Sequence[int] | None = None) -> int:
    """Write 'value' to candidates of the session (the given result indices, or the first 'limit',
    or all). proc must be opened with write=True. Returns the number of successful writes."""
    vt = session.vtype
    try:
        v = vt.parse(value) if isinstance(value, str) else vt.check(value)
    except ValueError as e:
        raise ScanError(str(e)) from None
    if indices is not None:
        want = sorted(set(int(i) for i in indices))
        rows = session.results((want[-1] + 1) if want else 0)
        targets = [rows[i][0] for i in want if 0 <= i < len(rows)]
    else:
        targets = session.addresses(limit)
    ok = 0
    data = vt.pack(v)
    for addr in targets:
        try:
            proc.write(addr, data)
            ok += 1
        except MemoryAccessError:
            pass
    return ok


@dataclass
class _FreezeEntry:
    address: int
    vtype: ValueType
    value: int | float
    data: bytes


class Freezer:
    """Keeps values written from a background thread (Cheat Engine's 'freeze').

        with Process.open(pid, write=True) as p, Freezer(p, interval=0.02) as fz:
            fz.add(addr, ValueType.I32, 9999)
            ...                                  # the value is rewritten every 20 ms

    Attributes: writes (successful writes), errors (failed writes), last_error (message).
    """

    def __init__(self, proc: Process, interval: float = 0.05):
        if not proc.writable:
            raise ScanError("freezing needs a process opened with write access")
        if interval <= 0:
            raise ScanError("interval must be > 0")
        self.proc = proc
        self.interval = float(interval)
        self.writes = 0
        self.errors = 0
        self.last_error = ""
        self._entries: dict[int, _FreezeEntry] = {}
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._thread: threading.Thread | None = None

    def add(self, address: int, vtype, value) -> None:
        """Freeze (or re-target) the value at address; the first write happens immediately."""
        vt = _vtype(vtype)
        try:
            v = vt.parse(value) if isinstance(value, str) else vt.check(value)
        except ValueError as e:
            raise ScanError(str(e)) from None
        e = _FreezeEntry(int(address), vt, v, vt.pack(v))
        with self._lock:
            self._entries[e.address] = e
        self._write(e)

    def remove(self, address: int) -> None:
        with self._lock:
            self._entries.pop(int(address), None)

    @property
    def entries(self) -> list[tuple[int, ValueType, int | float]]:
        with self._lock:
            return [(e.address, e.vtype, e.value) for e in self._entries.values()]

    @property
    def running(self) -> bool:
        return self._thread is not None and self._thread.is_alive()

    def _write(self, e: _FreezeEntry) -> None:
        try:
            self.proc.write(e.address, e.data)
            self.writes += 1
        except ParadoxError as ex:
            self.errors += 1
            self.last_error = str(ex)

    def _run(self) -> None:
        while not self._stop.is_set():
            with self._lock:
                items = list(self._entries.values())
            for e in items:
                self._write(e)
            self._stop.wait(self.interval)

    def start(self) -> "Freezer":
        if not self.running:
            self._stop.clear()
            self._thread = threading.Thread(target=self._run, name="paradox-re-freeze", daemon=True)
            self._thread.start()
        return self

    def stop(self) -> None:
        self._stop.set()
        if self._thread is not None:
            self._thread.join(timeout=5)
            self._thread = None

    def __enter__(self) -> "Freezer":
        return self.start()

    def __exit__(self, *exc) -> None:
        self.stop()


def freeze(proc: Process, address: int, vtype, value, *, interval: float = 0.05,
           duration: float | None = None, stop_event=None) -> int:
    """Blocking freeze of one value until 'duration' seconds pass, stop_event is set or Ctrl+C.
    Returns the number of successful writes."""
    fz = Freezer(proc, interval)
    fz.add(address, vtype, value)
    deadline = None if duration is None else time.perf_counter() + duration
    fz.start()
    try:
        while True:
            if stop_event is not None and stop_event.is_set():
                break
            if deadline is not None and time.perf_counter() >= deadline:
                break
            wait = 0.1 if deadline is None else max(0.0, min(0.1, deadline - time.perf_counter()))
            if stop_event is not None:
                stop_event.wait(wait)
            else:
                time.sleep(wait)
    finally:
        fz.stop()
    return fz.writes


@dataclass
class WatchSample:
    """One watch() sample: seconds since the start and one value per address (None if unreadable)."""
    time: float
    values: list = field(default_factory=list)


def watch(proc: Process, addresses: Sequence[int], vtype, *, interval: float = 0.25,
          count: int | None = None, duration: float | None = None, stop_event=None,
          callback: Callable[[WatchSample], object] | None = None) -> list[WatchSample]:
    """Sample the values at 'addresses' every 'interval' seconds.

    Stops after 'count' samples, after 'duration' seconds, when stop_event is set, when callback
    returns False, or on Ctrl+C (the samples so far are returned). Returns the samples."""
    vt = _vtype(vtype)
    addrs = [int(a) for a in addresses]
    if interval < 0:
        raise ScanError("interval must be >= 0")
    samples: list[WatchSample] = []
    t0 = time.perf_counter()
    nxt = t0
    try:
        while True:
            if stop_event is not None and stop_event.is_set():
                break
            now = time.perf_counter()
            if duration is not None and now - t0 > duration:
                break
            s = WatchSample(now - t0, [proc.try_read_value(a, vt) for a in addrs])
            samples.append(s)
            if callback is not None and callback(s) is False:
                break
            if count is not None and len(samples) >= count:
                break
            nxt += interval
            delay = max(0.0, nxt - time.perf_counter())
            if stop_event is not None:
                stop_event.wait(delay)
            elif delay:
                time.sleep(delay)
    except KeyboardInterrupt:
        pass
    return samples


# ------------------------------------------------------------------ command line
_DEFAULT_SESSION = "default"


def _stderr_progress(label: str):
    """Progress printer for interactive terminals (nothing when stderr is redirected)."""
    if not sys.stderr.isatty():
        return None, lambda: None
    state = {"shown": False}

    def cb(done, total, found):
        pct = 100.0 * done / total if total else 100.0
        sys.stderr.write("\r%s %5.1f%%  %d found " % (label, pct, found))
        sys.stderr.flush()
        state["shown"] = True

    def end():
        if state["shown"]:
            sys.stderr.write("\r" + " " * 60 + "\r")
            sys.stderr.flush()
    return cb, end


def _open_for_session(args, session: ScanSession, write: bool = False, strict: bool = False) -> Process:
    """-p if given, else the session's process (only if a process of that name still has that pid).
    A -p naming another process run than the session's is an error with strict=True (next scans
    compare against the old values of that run) and a warning otherwise."""
    if getattr(args, "process", None):
        p = open_from_args(args, write=write)
        if session.pid and p.pid != session.pid:
            msg = ("session %s was scanned in %s pid %d, not in %s pid %d: its addresses belong to that "
                   "process run" % (session.name, session.process or "?", session.pid, p.name, p.pid))
            if strict:
                p.close()
                raise ScanError(msg + "; start a new 'scan first' for this process")
            warn(msg)
        return p
    name = process_name(session.pid) if session.pid else None
    if not name or name.lower() != session.process.lower():
        raise ScanError("the session's process %s (pid %d) is not running; pass -p NAME|PID"
                        % (session.process or "?", session.pid))
    return Process(session.pid, write=write)


def _try_open_for_session(args, session: ScanSession) -> Process | None:
    try:
        return _open_for_session(args, session)
    except ParadoxError:
        if getattr(args, "process", None):
            raise
        return None


def _split_op(vt: ValueType, words: list[str], first: bool) -> tuple[str, list[str]]:
    """'exact 5' / '5' (shorthand for exact) / 'range 1 9' -> (op, operands)."""
    if not words:
        raise ScanError("missing scan operation")
    head = words[0]
    if not first and len(words) == 1:
        # '+25' / '+=25' / '-=25' (went up / down by 25), as the find wizard accepts them. A plain
        # negative number stays an exact value.
        for prefix, op in (("+=", "inc_by"), ("-=", "dec_by"), ("+", "inc_by")):
            if head.startswith(prefix) and len(head) > len(prefix):
                return op, [head[len(prefix):]]
    try:
        op = normalize_op(head)
        rest = words[1:]
    except ScanError:
        try:
            v = vt.parse(head)
        except ValueError as e:
            if re.match(r"^[+-]?(\d|\.\d|0[xX])", head):
                raise ScanError("bad %s value %r: %s" % (vt.short, head, e)) from None
            raise ScanError("%r is neither a %s value nor a scan operation (one of: %s)"
                            % (head, vt.short, ", ".join(FIRST_OPS if first else NEXT_OPS))) from None
        if isinstance(v, float) and math.isnan(v):
            raise ScanError("nan cannot be scanned for (it never compares equal); use 'unknown'")
        op, rest = "exact", words
    need = OP_ARGS[op]
    if len(rest) != need:
        raise ScanError("'%s' takes %d value%s, got %d" % (op, need, "" if need == 1 else "s", len(rest)))
    return op, rest


def _print_summary(session: ScanSession, scan_no: int) -> None:
    st = session.stats
    rows = [("session", "%s (%s)" % (session.name, session.path)),
            ("type", "%s, align %d%s" % (session.vtype.short, session.align,
                                         ", tolerance " + str(session.tolerance) if session.vtype.is_float else "")),
            ("scan", "#%d %s" % (scan_no, st.text if st else "?"))]
    if st is not None:
        rate = fmt_size(int(st.rate)) + "/s" if st.seconds > 0 else "-"
        what = ("%d regions" % st.regions) if scan_no == 1 else ("%d candidates" % st.before)
        rows.append(("memory", "%s, %s in %.3f s (%s, %s)" % (what, fmt_size(st.bytes), st.seconds, rate,
                                                             "native" if st.native else "python")))
    rows.append(("results", "%d%s" % (session.count, " values remembered" if session.mode == "snapshot" else "")))
    print_kv(rows)


def _print_results(session: ScanSession, proc: Process | None, limit: int, current: bool = True) -> None:
    if session.mode == "snapshot":
        print("(unknown initial value: refine with 'scan next changed|unchanged|increased|decreased ...')")
        return
    if session.count == 0:
        return
    vt = session.vtype
    rows = []
    for i, (addr, v) in enumerate(session.results(limit)):
        sym = proc.symbolize(addr) if proc is not None and proc.module_at(addr) else ""
        row = [i, fmt_addr(addr), sym, vt.format(v)]
        if current and proc is not None:
            cur = proc.try_read_value(addr, vt)
            row.append("?" if cur is None else vt.format(cur))
        rows.append(row)
    headers = ["#", "ADDRESS", "SYMBOL", "VALUE"]
    if current and proc is not None:
        headers.append("CURRENT")
    print()
    print_table(headers, rows, align="rllrr")
    if session.count > len(rows):
        print("... %d more" % (session.count - len(rows)))


def _cmd_first(args) -> int:
    vt = _vtype(args.type)
    op, vals = _split_op(vt, args.values, first=True)
    try:
        align = parse_int(args.align) if args.align else None
        start = parse_hex(args.start) if args.start else 0
        end = parse_hex(args.end) if args.end else None
    except ValueError as e:
        raise ScanError("bad --align/--start/--end: %s" % e) from None
    set_native(not args.python)
    cb, end_progress = _stderr_progress("scanning")
    with open_from_args(args) as p:
        try:
            s = first_scan(p, vt, op, *vals, writable_only=not args.all_memory, align=align, start=start,
                           end=end, tolerance=args.tolerance, progress=cb, region_kind=args.memory,
                           module=args.module, session_dir=session_path(args.session),
                           include_stacks=args.include_stacks)
        finally:
            end_progress()
        _print_summary(s, 1)
        _print_results(s, p, args.limit, current=False)
    return 0


def _cmd_next(args) -> int:
    s = ScanSession.load(session_path(args.session))
    op, vals = _split_op(s.vtype, args.values, first=False)
    set_native(not args.python)
    cb, end_progress = _stderr_progress("scanning")
    with _open_for_session(args, s, strict=True) as p:
        try:
            next_scan(p, s, op, *vals, tolerance=args.tolerance, progress=cb)
        finally:
            end_progress()
        _print_summary(s, len(s.history))
        _print_results(s, p, args.limit, current=False)
    return 0


def _cmd_list(args) -> int:
    s = ScanSession.load(session_path(args.session))
    p = _try_open_for_session(args, s)
    try:
        print_kv([("session", "%s (%s)" % (s.name, s.path)), ("process", "%s (pid %d)" % (s.process, s.pid)),
                  ("type", s.vtype.short), ("results", s.count)])
        if s.mode == "snapshot":
            print("(unknown initial value: %d values remembered; refine with 'scan next')" % s.count)
            return 0
        _print_results(s, p, args.limit, current=not args.no_current)
    finally:
        if p is not None:
            p.close()
    return 0


def _cmd_info(args) -> int:
    s = ScanSession.load(session_path(args.session))
    f = s.filters
    mem = "%s%s" % (f.get("region_kind", "all"), ", writable only" if f.get("writable_only", True) else "")
    if f.get("region_kind") == "heap":
        mem += ", thread stacks included" if f.get("include_stacks") else ", without thread stacks"
    if f.get("module"):
        mem += ", module " + f["module"]
    print_kv([("session", s.name), ("path", s.path), ("process", "%s (pid %d)" % (s.process, s.pid)),
              ("type", s.vtype.short), ("align", s.align), ("tolerance", str(s.tolerance)),
              ("memory", mem), ("results", "%d (%s)" % (s.count, s.mode)),
              ("undo", "available" if s.can_undo else "-")])
    print()
    rows = [(i + 1, h.get("scan", ""), h.get("text", h.get("op", "")), h.get("count", ""),
             fmt_size(int(h.get("bytes", 0))), "%.3f" % float(h.get("seconds", 0.0)),
             "native" if h.get("native") else "python") for i, h in enumerate(s.history)]
    print_table(["#", "SCAN", "COMPARE", "RESULTS", "MEMORY", "SECONDS", "KERNEL"], rows, align="rllrrrl")
    return 0


def _cmd_undo(args) -> int:
    s = ScanSession.load(session_path(args.session))
    s.undo()
    print_kv([("session", s.name), ("results", s.count)])
    return 0


def _cmd_sessions(args) -> int:
    rows = []
    for s in list_sessions():
        h = s.history
        rows.append((s.name, s.process, s.pid, s.vtype.short, len(h), s.count, s.mode,
                     s._meta.get("updated", "")))
    print_table(["NAME", "PROCESS", "PID", "TYPE", "SCANS", "RESULTS", "MODE", "UPDATED"], rows,
                align="llrlrrll")
    return 0


def _cmd_delete(args) -> int:
    s = ScanSession.load(session_path(args.name))
    s.delete()
    print("deleted session %s" % s.name)
    return 0


def _cmd_save(args) -> int:
    s = ScanSession.load(session_path(args.session))
    dst = session_path(args.dest)
    if os.path.normcase(dst) == os.path.normcase(os.path.abspath(s.path)):
        raise ScanError("source and destination are the same session")
    if os.path.isfile(os.path.join(dst, _META)) and not args.force:
        raise ScanError("session %s already exists (use --force to overwrite)" % dst)
    s.save(dst)
    print_kv([("saved", "%s -> %s" % (s.name, dst)), ("results", s.count)])
    return 0


def _cmd_load(args) -> int:
    src = ScanSession.load(session_path(args.source))
    dst = session_path(args.session)
    if os.path.normcase(dst) == os.path.normcase(os.path.abspath(src.path)):
        raise ScanError("source and destination are the same session")
    if os.path.isfile(os.path.join(dst, _META)) and not args.force:
        raise ScanError("session %s already exists (use --force to overwrite, or -s NAME)" % dst)
    src.save(dst)
    s = ScanSession.load(dst)
    print_kv([("loaded", "%s -> %s" % (src.path, s.name)), ("process", "%s (pid %d)" % (s.process, s.pid)),
              ("type", s.vtype.short), ("results", s.count)])
    return 0


def _cmd_set(args) -> int:
    s = ScanSession.load(session_path(args.session))
    if s.mode == "snapshot":
        raise ScanError("refine the unknown-value scan first")
    if args.first is not None and args.first < 1:
        raise ScanError("--first must be at least 1")
    if args.index and any(i < 0 or i >= s.count for i in args.index):
        raise ScanError("--index must be between 0 and %d" % (s.count - 1))
    with _open_for_session(args, s, write=True, strict=True) as p:
        if args.all:
            n = write_results(p, s, args.value)
        elif args.index:
            n = write_results(p, s, args.value, indices=args.index)
        else:
            n = write_results(p, s, args.value, limit=args.first)
    print("wrote %s to %d address%s" % (args.value, n, "" if n == 1 else "es"))
    return 0


def _cmd_freeze(args) -> int:
    vt = _vtype(args.type)
    vt.parse(args.value)                 # reject a bad value before anything is opened or printed
    if args.interval <= 0:
        raise ScanError("--interval must be at least 1 ms")
    interval = args.interval / 1000.0
    with open_from_args(args, write=True) as p:
        addr = p.eval_address(args.address)
        sys.stderr.write("freezing %s (%s) = %s every %d ms; Ctrl+C to stop\n"
                         % (fmt_addr(addr), p.symbolize(addr), args.value, args.interval))
        try:
            n = freeze(p, addr, vt, args.value, interval=interval, duration=args.duration)
        except KeyboardInterrupt:
            n = -1
    if n >= 0:
        print("%d writes" % n)
    return 0


def _cmd_watch(args) -> int:
    if args.results:
        s = ScanSession.load(session_path(args.session))
        vt = s.vtype
        p = _open_for_session(args, s)
        addrs = s.addresses(args.limit)
    else:
        if not args.address or not args.type:
            raise ScanError("watch needs ADDRESS... and --type, or --results")
        vt = _vtype(args.type)
        p = open_from_args(args)
        addrs = []
    with p:
        if not args.results:
            addrs = [p.eval_address(a) for a in args.address]
        if not addrs:
            raise ScanError("nothing to watch")
        labels = [p.symbolize(a) for a in addrs]
        width = [max(len(l), 12) for l in labels]
        head = "%9s  " % "TIME" + "  ".join(l.rjust(wd) for l, wd in zip(labels, width))
        print(head)
        print("%9s  " % ("-" * 9) + "  ".join("-" * wd for wd in width))
        sys.stdout.flush()

        def show(sample: WatchSample):
            cells = ["?" if v is None else vt.format(v) for v in sample.values]
            print("%9.3f  " % sample.time + "  ".join(c.rjust(wd) for c, wd in zip(cells, width)))
            sys.stdout.flush()

        watch(p, addrs, vt, interval=args.interval / 1000.0, count=args.count, duration=args.duration,
              callback=show)
    return 0


def register_commands(subparsers) -> None:
    """Add the 'scan' command (with its sub-commands) to the paradox-re command line."""
    sp = subparsers.add_parser("scan", help="find values by scanning memory (first/next scans, freeze, watch)",
                               description="Cheat Engine style value scanner. Results are kept in a "
                                           "session directory (sessions/<name>, default 'default').")
    sub = sp.add_subparsers(dest="scan_command", metavar="<subcommand>")
    sub.required = True

    def session_opt(p):
        p.add_argument("-s", "--session", default=_DEFAULT_SESSION,
                       help="session name (under sessions/) or directory (default: %(default)s)")

    ops_help = ("operation and values: exact V | range LO HI | gt V | lt V | unknown | V (= exact V); "
                "next scans also: changed | unchanged | increased | decreased | inc_by D | dec_by D")

    p = sub.add_parser("first", help="start a new scan", description="Start a new scan. " + ops_help)
    add_target_argument(p)
    p.add_argument("type", help="value type: %s (aliases: int, float, double, ...)" % " ".join(ValueType.names()))
    p.add_argument("values", nargs="+", metavar="OP [VALUE ...]", help=ops_help)
    session_opt(p)
    p.add_argument("--align", help="address alignment (default min(size, 4))")
    p.add_argument("--tolerance", help="float compare: auto (default), exact, round:N, eps:X")
    p.add_argument("--memory", choices=REGION_KINDS, default="all",
                   help="region kind (default all): heap = private memory without thread stacks, "
                        "private = with them, image = module images, mapped = file mappings")
    p.add_argument("--include-stacks", action="store_true", help="with --memory heap: keep the thread stacks")
    p.add_argument("--all-memory", action="store_true", help="include read-only memory (default: writable only)")
    p.add_argument("--module", help="only memory inside this module")
    p.add_argument("--start", help="lowest address (hex)")
    p.add_argument("--end", help="end address, exclusive (hex)")
    p.add_argument("--limit", type=int, default=20, help="results to print (default 20)")
    p.add_argument("--python", action="store_true", help="use the pure-Python kernels")
    p.set_defaults(func=_cmd_first)

    p = sub.add_parser("next", help="refine the current scan", description="Refine the scan. " + ops_help)
    add_target_argument(p, required=False)
    p.add_argument("values", nargs="+", metavar="OP [VALUE ...]", help=ops_help)
    session_opt(p)
    p.add_argument("--tolerance", help="float compare for this scan (default: the session's)")
    p.add_argument("--limit", type=int, default=20, help="results to print (default 20)")
    p.add_argument("--python", action="store_true", help="use the pure-Python kernels")
    p.set_defaults(func=_cmd_next)

    p = sub.add_parser("list", help="show the results with their current values")
    add_target_argument(p, required=False)
    session_opt(p)
    p.add_argument("--limit", type=int, default=50, help="results to print (default 50)")
    p.add_argument("--no-current", action="store_true", help="do not read current values")
    p.set_defaults(func=_cmd_list)

    p = sub.add_parser("info", help="show session details and scan history")
    session_opt(p)
    p.set_defaults(func=_cmd_info)

    p = sub.add_parser("undo", help="return to the results before the last next scan")
    session_opt(p)
    p.set_defaults(func=_cmd_undo)

    p = sub.add_parser("sessions", help="list saved sessions")
    p.set_defaults(func=_cmd_sessions)

    p = sub.add_parser("delete", help="delete a session")
    p.add_argument("name", help="session name or directory")
    p.set_defaults(func=_cmd_delete)

    p = sub.add_parser("save", help="copy a session's current results to another name or directory")
    p.add_argument("dest", help="destination session name (under sessions/) or directory")
    session_opt(p)
    p.add_argument("--force", action="store_true", help="overwrite an existing destination")
    p.set_defaults(func=_cmd_save)

    p = sub.add_parser("load", help="continue from a saved session (copies it into -s, default 'default')")
    p.add_argument("source", help="saved session name or directory")
    session_opt(p)
    p.add_argument("--force", action="store_true", help="overwrite the working session")
    p.set_defaults(func=_cmd_load)

    p = sub.add_parser("write", aliases=["set"], help="write a value to scan results")
    add_target_argument(p, required=False)
    p.add_argument("value", help="value to write")
    session_opt(p)
    g = p.add_mutually_exclusive_group()
    g.add_argument("--index", type=int, action="append", help="result index (repeatable)")
    g.add_argument("--first", type=int, default=1, help="write to the first N results (default 1)")
    g.add_argument("--all", action="store_true", help="write to every result")
    p.set_defaults(func=_cmd_set)

    p = sub.add_parser("freeze", help="keep a value written until Ctrl+C")
    add_target_argument(p)
    p.add_argument("address", help="address expression (0x..., game.exe+0x10, [game.exe+0x10]+8)")
    p.add_argument("type", help="value type")
    p.add_argument("value", help="value to keep")
    p.add_argument("--interval", type=int, default=50, help="milliseconds between writes (default 50)")
    p.add_argument("--duration", type=float, help="stop after this many seconds")
    p.set_defaults(func=_cmd_freeze)

    p = sub.add_parser("watch", help="sample values over time")
    add_target_argument(p, required=False)
    p.add_argument("address", nargs="*", help="address expressions")
    p.add_argument("-t", "--type", help="value type of the addresses")
    p.add_argument("--results", action="store_true", help="watch the session's results instead")
    session_opt(p)
    p.add_argument("--limit", type=int, default=8, help="results to watch with --results (default 8)")
    p.add_argument("--interval", type=int, default=250, help="milliseconds between samples (default 250)")
    p.add_argument("--count", type=int, help="stop after this many samples")
    p.add_argument("--duration", type=float, help="stop after this many seconds")
    p.set_defaults(func=_cmd_watch)
