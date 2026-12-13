"""Pointer scanner: stable pointer paths from a module base to a dynamic address.

Game values usually live on the heap, so their address changes every run. What stays the same is the
path the game itself uses to reach them: a static global in a module image (".data"/".bss") holds a
pointer to an object, which holds a pointer to another object, ..., and the value sits at a fixed
offset in the last one. This module finds such paths in the Cheat Engine sense (CONTRACTS.md 3.7):

    p = [module_base + base_rva];  p = [p + off] for every offset but the last;  address = p + last

Workflow
    pmap  = build_pointer_map(proc)                      # every aligned qword that points somewhere
    paths = find_paths(proc, address, pmap=pmap)         # search backwards to static bases
    save_paths("treasury.ptrs.json", paths, meta)        # keep the candidates
    ... restart the game (new heap addresses) ...
    paths = rescan(proc2, paths, value=12345.5, vtype=ValueType.F64)   # survivors are stable
    dissect(proc, address)                               # typed view of the memory around it

The pointer map is a snapshot of "the qword at A holds pointer V" for every A in writable memory
(8-byte aligned by default) whose V lies in readable memory. It is sorted by V, so "who points into
[X - max_offset, X]" is a binary search. The search runs breadth-first from the target address (each
node is expanded once, at its shortest distance), stops at pointer locations inside module images,
then enumerates the paths shortest first. Ranking: fewer levels, then the main executable before
other modules, then smaller offsets.

Speed-critical loops (scanning gigabytes of memory for pointers, sorting tens of millions of pairs)
run in native/pointers.c (exports pre_ptr_collect, pre_ptr_sort); identical pure-Python fallbacks
are used when the DLL is not available.

Text forms of a path (both accepted by PointerPath.parse):
    Game.exe+0x1234 -> +0x10 -> +0x8 -> +0x14B88          PointerPath.text()
    [[[Game.exe+0x1234]+0x10]+0x8]+0x14B88                 PointerPath.expression() (eval_address)
"""
from __future__ import annotations

import ctypes
import json
import math
import os
import re
import struct
import sys
import time
from array import array
from bisect import bisect_left, bisect_right
from dataclasses import dataclass, field
from typing import Callable, Iterable, Sequence

from . import native
from .process import Module, Process, ProcessError, add_target_argument, open_from_args
from .types import ValueType
from .util import (ParadoxError, fmt_addr, fmt_hex, fmt_size, parse_hex, parse_int, print_kv, print_table,
                   warn)

# Search defaults (CLI and API).
DEFAULT_MAX_DEPTH = 5
DEFAULT_MAX_OFFSET = 0x2000
DEFAULT_LIMIT = 1000
DEFAULT_MAX_NODES = 2_000_000       # heap objects expanded per search before it gives up widening
DEFAULT_MAX_STEPS = 20_000_000      # edge visits while enumerating paths

MAP_MAGIC = b"PREPMAP\x01"
PATHS_FORMAT = "paradox-re pointer paths"
PATHS_VERSION = 1
CHUNK_SIZE = 4 << 20                # bytes read from the target per native call

ProgressFn = Callable[[str, int, int], None]   # progress(phase, done, total)

if array("Q").itemsize != 8:        # pragma: no cover - holds on every 64-bit CPython
    raise ImportError("array('Q') is not 64-bit on this platform")


# ================================================================== PointerPath
def _fmt_off(off: int) -> str:
    return "-0x%X" % -off if off < 0 else "+0x%X" % off


@dataclass(frozen=True)
class PointerPath:
    """A Cheat Engine style pointer path: module + base_rva, then offsets (see module docstring).
    With no offsets the path is the static address module + base_rva itself."""
    module: str
    base_rva: int
    offsets: tuple[int, ...] = ()

    def __post_init__(self):
        object.__setattr__(self, "offsets", tuple(int(o) for o in self.offsets))

    @property
    def depth(self) -> int:
        """Number of pointer dereferences."""
        return len(self.offsets)

    def base_text(self) -> str:
        return self.module + _fmt_off(self.base_rva)

    def expression(self) -> str:
        """eval_address form: '[[[target.exe+0x35D30]+0x8]+0x10]+0x88'."""
        s = self.base_text()
        for off in self.offsets:
            s = "[%s]%s" % (s, _fmt_off(off))
        return s

    def text(self) -> str:
        """Arrow form: 'target.exe+0x35D30 -> +0x8 -> +0x10 -> +0x88'."""
        return " -> ".join([self.base_text()] + [_fmt_off(o) for o in self.offsets])

    def __str__(self) -> str:
        return self.text()

    def resolve(self, proc: Process) -> int | None:
        """Address the path leads to in 'proc', or None (module missing, unreadable or null pointer)."""
        m = proc.module(self.module)
        if m is None:
            return None
        return proc.follow_chain(m.base + self.base_rva, self.offsets)

    def trace(self, proc: Process) -> tuple[list[tuple[int, int | None]], int | None]:
        """Step by step resolution: ([(address read, pointer found there), ...], final address).
        The step list ends early, and the final address is None, at the first unreadable or null
        pointer. Raises ProcessError if the module is not loaded."""
        m = proc.module(self.module)
        if m is None:
            raise ProcessError("module %s is not loaded in %s" % (self.module, proc.name))
        addr = m.base + self.base_rva
        steps: list[tuple[int, int | None]] = []
        for off in self.offsets:
            p = proc.try_read_ptr(addr)
            steps.append((addr, p))
            if not p:
                return steps, None
            addr = p + off
        return steps, addr

    # -------------------------------------------------------------- (de)serialisation
    def to_json(self) -> dict:
        return {"module": self.module, "base_rva": "0x%X" % self.base_rva,
                "offsets": [("-0x%X" % -o) if o < 0 else ("0x%X" % o) for o in self.offsets],
                "text": self.text()}

    @classmethod
    def from_json(cls, obj: dict) -> "PointerPath":
        if "module" not in obj and "text" in obj:
            return cls.parse(obj["text"])
        return cls(str(obj["module"]), parse_int(obj["base_rva"]),
                   tuple(parse_int(o) for o in obj.get("offsets", ())))

    @classmethod
    def parse(cls, text: str) -> "PointerPath":
        """Parse expression() or text() output. Numbers are hex (0x optional), as in eval_address.
        Raises ValueError for anything that is not 'module+rva' followed by dereferences."""
        t = text.strip()
        if "->" in t:
            parts = [p.strip() for p in t.split("->")]
            module, rva = _parse_base(parts[0], text)
            offs = []
            for p in parts[1:]:
                if not p:
                    raise ValueError("empty offset in pointer path %r" % text)
                offs.append(_parse_signed_hex(p, text))
            return cls(module, rva, tuple(offs))
        toks = _path_tokens(t)
        if not toks:
            raise ValueError("empty pointer path")
        parser = _ExprParser(toks, text)
        module, rva, offs = parser.parse()
        return cls(module, rva, tuple(offs))


def _path_tokens(t: str) -> list[str]:
    """Tokens of the bracket form. A module name may contain '-' ('Game-Win64-Shipping.exe'): in a
    run of name characters the name extends to the end of its extension (the first '-' after the
    last '.'), everything after it is split into '-' and numbers as usual."""
    toks: list[str] = []
    for tok in re.findall(r"\[|\]|\+|[^\s\[\]+]+", t):
        if tok in ("[", "]", "+") or "-" not in tok:
            toks.append(tok)
            continue
        dot = tok.rfind(".")
        cut = tok.find("-", dot) if dot > 0 else -1
        head, rest = (tok[:cut], tok[cut:]) if cut > 0 else (("", tok) if dot < 0 else (tok, ""))
        if head:
            toks.append(head)
        toks += re.findall(r"-|[^-]+", rest)
    return toks


def _parse_signed_hex(tok: str, text: str) -> int:
    t = tok.replace(" ", "")
    neg = t.startswith("-")
    if t[:1] in "+-":
        t = t[1:]
    try:
        v = parse_hex(t)
    except ValueError:
        raise ValueError("bad offset %r in pointer path %r" % (tok, text)) from None
    return -v if neg else v


def _parse_base(s: str, text: str) -> tuple[str, int]:
    m = re.fullmatch(r"\s*(.+?)\s*(?:([+-])\s*((?:0[xX])?[0-9A-Fa-f`_]+))?\s*", s)
    if not m or not m.group(1):
        raise ValueError("bad pointer path base %r in %r" % (s, text))
    module = m.group(1)
    if re.fullmatch(r"(0[xX])?[0-9A-Fa-f`_]+", module):
        raise ValueError("pointer path %r has no module base (absolute addresses are not stable)" % text)
    rva = parse_hex(m.group(3)) if m.group(3) else 0
    if m.group(2) == "-":
        rva = -rva
    return module, rva


class _ExprParser:
    """expr := '[' expr ']' offset* | base offset* ;  offset := ('+'|'-') hex."""

    def __init__(self, toks: list[str], text: str):
        self.toks, self.i, self.text = toks, 0, text

    def _peek(self):
        return self.toks[self.i] if self.i < len(self.toks) else None

    def _offset_sum(self) -> int:
        total = 0
        while self._peek() in ("+", "-"):
            sign = self.toks[self.i]
            self.i += 1
            tok = self._peek()
            if tok is None or tok in ("[", "]", "+", "-"):
                raise ValueError("expected a number after %r in %r" % (sign, self.text))
            self.i += 1
            v = _parse_signed_hex(tok, self.text)
            total += -v if sign == "-" else v
        return total

    def _expr(self) -> tuple[str, int, list[int]]:
        tok = self._peek()
        if tok is None:
            raise ValueError("incomplete pointer path %r" % self.text)
        if tok == "[":
            self.i += 1
            module, rva, offs = self._expr()
            if self._peek() != "]":
                raise ValueError("missing ']' in pointer path %r" % self.text)
            self.i += 1
            return module, rva, offs + [self._offset_sum()]
        if tok in ("]", "+", "-"):
            raise ValueError("unexpected %r in pointer path %r" % (tok, self.text))
        self.i += 1
        if re.fullmatch(r"(0[xX])?[0-9A-Fa-f`_]+", tok):
            raise ValueError("pointer path %r has no module base (absolute addresses are not stable)"
                             % self.text)
        return tok, self._offset_sum(), []

    def parse(self) -> tuple[str, int, list[int]]:
        r = self._expr()
        if self.i != len(self.toks):
            raise ValueError("unexpected %r in pointer path %r" % (self.toks[self.i], self.text))
        return r


def rank_key(path: PointerPath, main_module: str = "") -> tuple:
    """Sort key of the ranking: fewer levels, main executable first, smaller offsets, then stable
    tie-breakers (module, base RVA, offsets)."""
    other = 0 if main_module and path.module.lower() == main_module.lower() else 1
    offs = path.offsets
    return (len(offs), other, sum(abs(o) for o in offs), max((abs(o) for o in offs), default=0),
            path.module.lower(), path.base_rva, offs)


# ================================================================== path files
def save_paths(path: str, paths: Iterable[PointerPath], meta: dict | None = None) -> None:
    """Write paths (and free-form metadata, e.g. process, address, value type) as JSON."""
    doc = {"format": PATHS_FORMAT, "version": PATHS_VERSION, "meta": dict(meta or {}),
           "paths": [p.to_json() for p in paths]}
    d = os.path.dirname(os.path.abspath(path))
    os.makedirs(d, exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="ascii", newline="\n") as f:
        json.dump(doc, f, indent=1)
        f.write("\n")
    os.replace(tmp, path)


def load_paths(path: str) -> tuple[list[PointerPath], dict]:
    """Read a file written by save_paths: (paths, meta). Plain text files with one path per line
    (either text form; '#' comments) are accepted too."""
    try:
        with open(path, "r", encoding="utf-8-sig") as f:
            data = f.read()
    except OSError as e:
        raise ParadoxError("cannot read %s: %s" % (path, e.strerror)) from None
    if data.lstrip().startswith("{"):
        try:
            doc = json.loads(data)
            if doc.get("format") != PATHS_FORMAT:
                raise ParadoxError("%s is not a pointer path file" % path)
            return [PointerPath.from_json(o) for o in doc.get("paths", [])], dict(doc.get("meta", {}))
        except (ValueError, KeyError, TypeError) as e:
            raise ParadoxError("bad pointer path file %s: %s" % (path, e)) from None
    out = []
    for n, line in enumerate(data.splitlines(), 1):
        line = line.split("#", 1)[0].strip()
        if line:
            try:
                out.append(PointerPath.parse(line))
            except ValueError as e:
                raise ParadoxError("%s:%d: %s" % (path, n, e)) from None
    return out, {}


# ================================================================== kernels (native + Python)
_U64P = ctypes.POINTER(ctypes.c_uint64)
_native_fns: dict | None = None


def _natives() -> dict:
    """{'collect': fn, 'sort': fn} for the native kernels that exist and are implemented (empty
    without the DLL). Each export is probed once with an empty input: an old stub build answers
    E_NOTIMPL and is treated as missing."""
    global _native_fns
    if _native_fns is None:
        fns = {}
        f = native.bind("pre_ptr_collect", ctypes.c_int64,
                        [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint64, ctypes.c_size_t,
                         ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t])
        if f is not None and f(None, 0, 0, 8, None, 0, None, 0) == 0:
            fns["collect"] = f
        f = native.bind("pre_ptr_sort", ctypes.c_int64, [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p])
        if f is not None and f(None, 0, None) == 0:
            fns["sort"] = f
        _native_fns = fns
    return _native_fns


def native_available() -> bool:
    """True when both native pointer kernels are loaded (else the Python fallbacks run)."""
    return len(_natives()) == 2


def _merge_ranges(spans: Iterable[tuple[int, int]]) -> list[tuple[int, int]]:
    out: list[list[int]] = []
    for lo, hi in sorted(spans):
        if out and lo <= out[-1][1]:
            out[-1][1] = max(out[-1][1], hi)
        else:
            out.append([lo, hi])
    return [(a, b) for a, b in out]


class _Ranges:
    """Valid pointer targets: sorted, merged [lo, hi) ranges in both native and Python form."""

    def __init__(self, spans: Iterable[tuple[int, int]]):
        self.spans = _merge_ranges(spans)
        self.starts = [a for a, _ in self.spans]
        self.ends = [b for _, b in self.spans]
        flat = [v for s in self.spans for v in s]
        self.c_array = (ctypes.c_uint64 * max(1, len(flat)))(*flat)
        self.lo = self.starts[0] if self.spans else 0
        self.hi = self.ends[-1] if self.spans else 0

    def __len__(self) -> int:
        return len(self.spans)

    def contains(self, v: int) -> bool:
        if not (self.lo <= v < self.hi):
            return False
        k = bisect_right(self.starts, v) - 1
        return k >= 0 and v < self.ends[k]


def collect_pointers_py(data: bytes, base: int, align: int, ranges: _Ranges) -> array:
    """Pure-Python pre_ptr_collect: interleaved (address, value) pairs of data = memory at base."""
    if align not in (4, 8):
        raise ValueError("align must be 4 or 8")
    out = array("Q")
    n = len(data)
    if n < 8 or not len(ranges):
        return out
    first = (align - base % align) % align
    lo_all, hi_all, starts, ends = ranges.lo, ranges.hi, ranges.starts, ranges.ends
    # One array per residue class of 8 so the qwords come out of C-speed array conversions.
    lanes = []
    for k in range(first, min(first + 8, n), align):
        cnt = (n - k) // 8
        a = array("Q")
        a.frombytes(data[k:k + cnt * 8])
        lanes.append((k, a))
    if len(lanes) == 1:                       # align 8: one lane, already in address order
        k0, a = lanes[0]
        for i, v in enumerate(a):
            if lo_all <= v < hi_all:
                j = bisect_right(starts, v) - 1
                if j >= 0 and v < ends[j]:
                    out.append(base + k0 + 8 * i)
                    out.append(v)
        return out
    (ka, a), (kb, b) = lanes                  # align 4: interleave the two lanes by address
    for i in range(len(a)):
        for k, lane in ((ka, a), (kb, b)):
            if i < len(lane):
                v = lane[i]
                if lo_all <= v < hi_all:
                    j = bisect_right(starts, v) - 1
                    if j >= 0 and v < ends[j]:
                        out.append(base + k + 8 * i)
                        out.append(v)
    return out


def collect_pointers(buf, size: int, base: int, align: int, ranges: _Ranges, use_native: bool = True,
                     out=None) -> array:
    """Pointers in a buffer (bytes or ctypes buffer) of 'size' bytes holding target memory at 'base':
    interleaved (address, value) pairs in ascending address order. 'out' is an optional reusable
    ctypes uint64 array for the native kernel (at least 2 * (size // align + 1) items)."""
    fn = _natives().get("collect") if use_native else None
    if fn is not None and len(ranges):
        if isinstance(buf, bytes):
            cbuf = ctypes.create_string_buffer(buf, len(buf))
        else:
            cbuf = buf
        cap = size // align + 1
        if out is None or len(out) < 2 * cap:
            out = (ctypes.c_uint64 * (2 * cap))()
        n = fn(ctypes.addressof(cbuf), size, base, align, ctypes.addressof(ranges.c_array), len(ranges),
               ctypes.addressof(out), cap)
        if n >= 0:
            res = array("Q")
            res.frombytes(ctypes.string_at(ctypes.addressof(out), n * 16))
            return res
        if n != native.E_NOTIMPL:
            raise ParadoxError("pre_ptr_collect failed with status %d" % n)
    data = buf if isinstance(buf, bytes) else ctypes.string_at(ctypes.addressof(buf), size)
    return collect_pointers_py(data[:size], base, align, ranges)


def sort_pairs(pairs: array, use_native: bool = True) -> array:
    """Sort interleaved (address, value) pairs (ascending address order) by (value, address).
    Sorts in place when native, returns the sorted array either way."""
    n = len(pairs) // 2
    if n < 2:
        return pairs
    fn = _natives().get("sort") if use_native else None
    if fn is not None:
        scratch = (ctypes.c_uint64 * (2 * n))()
        rc = fn(pairs.buffer_info()[0], n, ctypes.addressof(scratch))
        del scratch
        if rc == n:
            return pairs
        if rc != native.E_NOTIMPL:
            raise ParadoxError("pre_ptr_sort failed with status %d" % rc)
    addrs, values = pairs[0::2], pairs[1::2]
    order = sorted(range(n), key=lambda i: (values[i], addrs[i]))
    out = array("Q", bytes(16 * n))
    out[0::2] = array("Q", (addrs[i] for i in order))
    out[1::2] = array("Q", (values[i] for i in order))
    return out


# ================================================================== PointerMap
class PointerMap:
    """Snapshot of every pointer in a process: "the qword at address A holds pointer V".

    values         array('Q') of pointer values, ascending
    addrs          array('Q') of the matching pointer locations (ties ordered by address)
    static_addrs   array('Q'), ascending: the pointer locations inside module images (path bases)
    modules        list[Module] at snapshot time (bases are needed to turn static addresses into
                   module + RVA)
    """

    def __init__(self, values: array, addrs: array, static_addrs: array, modules: Sequence[Module], *,
                 main_module: str = "", pid: int = 0, process: str = "", align: int = 8,
                 writable_only: bool = True, created: float | None = None, scanned_bytes: int = 0,
                 region_count: int = 0):
        if len(values) != len(addrs):
            raise ValueError("values and addrs differ in length")
        self.values = values
        self.addrs = addrs
        self.static_addrs = static_addrs
        self.modules = sorted(modules, key=lambda m: m.base)
        self._bases = [m.base for m in self.modules]
        self.main_module = main_module
        self.pid = pid
        self.process = process
        self.align = align
        self.writable_only = writable_only
        self.created = time.time() if created is None else created
        self.scanned_bytes = scanned_bytes
        self.region_count = region_count
        self._static_set: set | None = None

    def __len__(self) -> int:
        return len(self.values)

    def __repr__(self) -> str:
        return "<PointerMap %s pid=%d %d pointers, %d static>" % (self.process, self.pid, len(self),
                                                                  len(self.static_addrs))

    # -------------------------------------------------------------- queries
    def range_of(self, target: int, max_offset: int) -> tuple[int, int]:
        """Index range [lo, hi) of the pointers whose value lies in [target - max_offset, target]."""
        lo = bisect_left(self.values, target - max_offset if target > max_offset else 0)
        return lo, bisect_right(self.values, target, lo)

    def pointers_to(self, target: int, max_offset: int = 0) -> list[tuple[int, int]]:
        """(pointer location, offset) for every pointer into [target - max_offset, target]; offset
        = target - pointer value. Ordered by offset descending (value ascending)."""
        lo, hi = self.range_of(target, max_offset)
        return [(self.addrs[i], target - self.values[i]) for i in range(lo, hi)]

    def module_at(self, addr: int) -> Module | None:
        k = bisect_right(self._bases, addr) - 1
        if k >= 0 and self.modules[k].contains(addr):
            return self.modules[k]
        return None

    def module(self, name: str) -> Module | None:
        """Module by name (case-insensitive, extension optional), like Process.module."""
        want = os.path.basename(name).lower()
        for m in self.modules:
            if m.name.lower() == want:
                return m
        for m in self.modules:
            if os.path.splitext(m.name.lower())[0] == want:
                return m
        return None

    def is_static(self, addr: int) -> bool:
        """True if 'addr' is a pointer location inside a module image."""
        if self._static_set is None:
            self._static_set = set(self.static_addrs)
        return addr in self._static_set

    def static_in(self, module: Module) -> array:
        """Static pointer locations inside one module."""
        i = bisect_left(self.static_addrs, module.base)
        j = bisect_left(self.static_addrs, module.end, i)
        return self.static_addrs[i:j]

    # -------------------------------------------------------------- files
    def header(self) -> dict:
        return {"pid": self.pid, "process": self.process, "main_module": self.main_module,
                "align": self.align, "writable_only": self.writable_only, "created": self.created,
                "scanned_bytes": self.scanned_bytes, "region_count": self.region_count,
                "count": len(self.values), "static_count": len(self.static_addrs),
                "modules": [{"name": m.name, "base": m.base, "size": m.size, "path": m.path}
                            for m in self.modules]}

    def save(self, path: str) -> None:
        """Binary file: magic, u32 header length, JSON header, then the values, addrs and
        static_addrs arrays (little-endian uint64)."""
        head = json.dumps(self.header(), separators=(",", ":")).encode("ascii")
        d = os.path.dirname(os.path.abspath(path))
        os.makedirs(d, exist_ok=True)
        tmp = path + ".tmp"
        with open(tmp, "wb") as f:
            f.write(MAP_MAGIC)
            f.write(struct.pack("<I", len(head)))
            f.write(head)
            self.values.tofile(f)
            self.addrs.tofile(f)
            self.static_addrs.tofile(f)
        os.replace(tmp, path)

    @classmethod
    def load(cls, path: str) -> "PointerMap":
        try:
            with open(path, "rb") as f:
                if f.read(len(MAP_MAGIC)) != MAP_MAGIC:
                    raise ParadoxError("%s is not a Paradox RE pointer map" % path)
                (hlen,) = struct.unpack("<I", f.read(4))
                h = json.loads(f.read(hlen).decode("ascii"))
                arrays = []
                for n in (h["count"], h["count"], h["static_count"]):
                    a = array("Q")
                    a.fromfile(f, n)
                    arrays.append(a)
        except (OSError, EOFError, ValueError, KeyError, struct.error) as e:
            raise ParadoxError("cannot read pointer map %s: %s" % (path, e)) from None
        mods = [Module(m["name"], m["base"], m["size"], m.get("path", "")) for m in h["modules"]]
        return cls(arrays[0], arrays[1], arrays[2], mods, main_module=h.get("main_module", ""),
                   pid=h.get("pid", 0), process=h.get("process", ""), align=h.get("align", 8),
                   writable_only=h.get("writable_only", True), created=h.get("created"),
                   scanned_bytes=h.get("scanned_bytes", 0), region_count=h.get("region_count", 0))


def build_pointer_map(proc: Process, progress: ProgressFn | None = None, *, align: int = 8,
                      writable_only: bool = True, use_native: bool | None = None,
                      chunk_size: int = CHUNK_SIZE) -> PointerMap:
    """Snapshot every pointer of a process.

    Pointer locations: every 'align'-aligned qword (8, or 4 for packed data) in the committed
    readable regions, only writable ones when writable_only (static bases live in .data/.bss and the
    objects on the heap, both writable). A qword counts as a pointer when its value lies in any
    committed readable region. Memory is read in chunks of chunk_size bytes, so huge processes never
    have to fit in memory at once (the map itself costs 16 bytes per pointer).
    progress('map', bytes done, bytes total) is called after each chunk.
    use_native None = native kernels when available, False = force the Python fallback.
    """
    if align not in (4, 8):
        raise ParadoxError("pointer alignment must be 4 or 8")
    if chunk_size < 4096 or chunk_size % 8:
        raise ValueError("chunk_size must be a multiple of 8 and at least 4096")
    use_native = True if use_native is None else bool(use_native)
    mods = proc.modules(refresh=True)
    readable = list(proc.regions())
    ranges = _Ranges((r.base, r.end) for r in readable)
    scan = [r for r in readable if r.writable or not writable_only]
    total = sum(r.size for r in scan)
    buf = ctypes.create_string_buffer(chunk_size)
    out = (ctypes.c_uint64 * (2 * (chunk_size // align + 1)))() if use_native and _natives() else None
    pairs = array("Q")
    static = array("Q")
    done = 0
    mod_bases = [m.base for m in mods]

    def in_module(addr: int) -> bool:
        k = bisect_right(mod_bases, addr) - 1
        return k >= 0 and mods[k].contains(addr)

    def take(n: int, addr: int, is_static: bool) -> None:
        got = collect_pointers(buf, n, addr, align, ranges, use_native, out)
        if got:
            pairs.extend(got)
            if is_static:
                static.extend(got[0::2])

    for r in scan:
        is_static = r.is_image and in_module(r.base)
        addr = r.base
        while addr < r.end:
            n = min(chunk_size, r.end - addr)
            if proc.read_into(addr, buf, n) == n:
                take(n, addr, is_static)
            else:
                # Part of the chunk went away or is unreadable: retry page by page.
                page = addr
                while page < addr + n:
                    pn = min(0x1000 - (page & 0xFFF), addr + n - page)
                    if proc.read_into(page, buf, pn) == pn:
                        # Qwords crossing a page boundary are skipped here (rare, chunk is broken).
                        take(pn, page, is_static)
                    page += pn
            addr += n
            done += n
            if progress:
                progress("map", done, total)
    if not proc.is_running():
        # Reads of an exited process fail silently; a partial map would make searches report
        # "no paths" (or only some) instead of the real cause.
        raise ProcessError("%s (pid %d) exited while the pointer map was built" % (proc.name, proc.pid))
    pairs = sort_pairs(pairs, use_native)
    main = ""
    try:
        main = proc.main_module.name
    except ProcessError:
        pass
    return PointerMap(pairs[1::2], pairs[0::2], static, mods, main_module=main, pid=proc.pid,
                      process=proc.name, align=align, writable_only=writable_only, scanned_bytes=total,
                      region_count=len(scan))


# ================================================================== search
@dataclass
class PathSearch:
    """Result of search_paths: the ranked paths plus statistics of the search."""
    address: int
    paths: list[PointerPath]
    max_depth: int
    max_offset: int
    nodes: int = 0                      # heap locations expanded
    map_size: int = 0                   # pointers in the map
    found: int = 0                      # paths enumerated before ranking/limiting
    truncated: bool = False             # a budget was hit: more paths may exist
    elapsed: float = 0.0
    notes: list[str] = field(default_factory=list)


class _Stop(Exception):
    pass


def _select_modules(pmap: PointerMap, modules: Sequence[str] | None) -> list[Module]:
    if not modules:
        return list(pmap.modules)
    out = []
    for name in modules:
        m = pmap.module(name)
        if m is None:
            raise ParadoxError("no module %s in %s" % (name, pmap.process or "the pointer map"))
        if m not in out:
            out.append(m)
    return out


def search_paths(proc: Process | None, address: int, *, max_depth: int = DEFAULT_MAX_DEPTH,
                 max_offset: int = DEFAULT_MAX_OFFSET, modules: Sequence[str] | None = None,
                 pmap: PointerMap | None = None, limit: int = DEFAULT_LIMIT,
                 progress: ProgressFn | None = None, max_nodes: int = DEFAULT_MAX_NODES,
                 max_steps: int = DEFAULT_MAX_STEPS) -> PathSearch:
    """Find pointer paths from static bases to 'address' (see find_paths); returns the paths with
    search statistics. 'proc' may be None when 'pmap' is given (offline search in a saved map)."""
    t0 = time.perf_counter()
    if max_depth < 1:
        raise ParadoxError("max depth must be at least 1")
    if max_offset < 0:
        raise ParadoxError("max offset must not be negative")
    if pmap is None:
        if proc is None:
            raise ParadoxError("search_paths needs a process or a pointer map")
        pmap = build_pointer_map(proc, progress)
    res = PathSearch(address, [], max_depth, max_offset, map_size=len(pmap))
    allowed = _select_modules(pmap, modules)
    values, addrs = pmap.values, pmap.addrs
    all_static: set = set(pmap.static_addrs)
    base_ok: set = set()
    for m in allowed:
        base_ok.update(pmap.static_in(m))

    # ---- 1. breadth-first expansion from the target; each node is expanded once.
    run: dict[int, tuple[int, int]] = {}
    levels: list[list[int]] = []
    seen = {address}
    frontier = [address]
    for depth in range(1, max_depth + 1):
        nxt: set = set()
        widen = depth < max_depth
        for n in frontier:
            lo = bisect_left(values, n - max_offset if n > max_offset else 0)
            hi = bisect_right(values, n, lo)
            if lo < hi:
                run[n] = (lo, hi)
                if widen:
                    nxt.update(addrs[lo:hi])
        levels.append(frontier)
        if progress:
            progress("search", depth, max_depth)
        nxt.difference_update(seen)
        nxt.difference_update(all_static)      # static locations are path bases, not objects
        if not nxt:
            break
        room = max_nodes - len(seen)
        if len(nxt) > room:
            res.truncated = True
            res.notes.append("node budget reached at level %d (%d of %d locations kept); raise "
                             "max_nodes or lower max_offset/max_depth" % (depth + 1, max(room, 0), len(nxt)))
            nxt = set(sorted(nxt)[:max(room, 0)])
            if not nxt:
                break
        seen.update(nxt)
        frontier = sorted(nxt)
    res.nodes = len(run)

    # ---- 2. h[n] = fewest further levels from node n back to an allowed static base: a
    #         multi-source BFS from the nodes that have a static source, over the edges between
    #         expanded nodes (edges from never-expanded locations cannot lead to a base).
    INF = max_depth + 1
    h: dict[int, int] = {}
    queue: list[int] = []
    fwd: dict[int, list[int]] = {}
    expanded = set(run)
    for level, nodes in enumerate(levels):
        # A node at this level can only use paths of at most max_depth - level more levels, so
        # edges into it matter only if that leaves room for a non-static source (>= 2 levels).
        need_edges = max_depth - level >= 2
        for n in nodes:
            span = run.get(n)
            if span is None:
                continue
            srcs = addrs[span[0]:span[1]]
            if not base_ok.isdisjoint(srcs):
                h[n] = 1
                queue.append(n)
            if need_edges:
                for a in expanded.intersection(srcs):
                    if a != n:
                        fwd.setdefault(a, []).append(n)
    qi = 0
    while qi < len(queue):
        a = queue[qi]
        qi += 1
        ha = h[a] + 1
        if ha > max_depth:
            continue
        for n in fwd.get(a, ()):
            if n not in h:
                h[n] = ha
                queue.append(n)
    del fwd, queue, expanded

    # ---- 3. enumerate the paths of each length k (iterative deepening), rank, apply the limit.
    #         Every length gets a guaranteed share of the limit (limit // max_depth): heap-manager
    #         pointers produce many short but unstable paths, and they must not crowd out the
    #         longer real chain before 'rescan' can tell them apart.
    mod_bases = [m.base for m in pmap.modules]

    def module_of(a: int) -> Module | None:
        k = bisect_right(mod_bases, a) - 1
        return pmap.modules[k] if k >= 0 and pmap.modules[k].contains(a) else None

    def rank(p: PointerPath) -> tuple:
        return rank_key(p, pmap.main_module)

    allowed_ids = {id(m) for m in allowed}
    direct: list[PointerPath] = []
    m0 = module_of(address)
    if m0 is not None and id(m0) in allowed_ids:
        direct.append(PointerPath(m0.name, address - m0.base, ()))      # the value itself is static
    cap = max(4 * limit, 10000)
    buckets: list[list[PointerPath]] = []
    steps = 0
    for k in range(1, max_depth + 1):
        if h.get(address, INF) > k:              # no path this short exists
            continue
        bucket: list[PointerPath] = []
        onpath = {address}

        def dfs(n: int, suffix: tuple, budget: int) -> None:
            nonlocal steps
            lo, hi = run.get(n, (0, 0))
            for i in range(hi - 1, lo - 1, -1):      # smallest offset first
                steps += 1
                a = addrs[i]
                off = n - values[i]
                if a in all_static:
                    if budget == 1 and a in base_ok:
                        m = module_of(a)
                        bucket.append(PointerPath(m.name, a - m.base, (off,) + suffix))
                        if len(bucket) >= cap:
                            raise _Stop()
                    continue
                if budget > 1:
                    ha = h.get(a)
                    if ha is not None and ha < budget and a not in onpath:
                        onpath.add(a)
                        dfs(a, (off,) + suffix, budget - 1)
                        onpath.discard(a)
                if steps > max_steps:
                    raise _Stop()

        try:
            dfs(address, (), k)
        except _Stop:
            res.truncated = True
            res.notes.append("enumeration stopped at depth %d after %d paths / %d steps; ranking of "
                             "that depth is partial" % (k, len(bucket), steps))
        bucket.sort(key=rank)
        buckets.append(bucket)
        if steps > max_steps:
            break
    res.found = len(direct) + sum(len(b) for b in buckets)
    chosen = direct[:limit]
    quota = max(1, limit // max_depth)
    rest: list[PointerPath] = []
    for bucket in buckets:
        chosen.extend(bucket[:quota])
        rest.extend(bucket[quota:])
    if len(chosen) > limit:                      # tiny limits: keep the best of the guaranteed ones
        chosen.sort(key=rank)
        del chosen[limit:]
    rest.sort(key=rank)
    chosen.extend(rest[:limit - len(chosen)])
    chosen.sort(key=rank)
    res.paths = chosen
    res.elapsed = time.perf_counter() - t0
    return res


def find_paths(proc: Process | None, address: int, *, max_depth: int = DEFAULT_MAX_DEPTH,
               max_offset: int = DEFAULT_MAX_OFFSET, modules: Sequence[str] | None = None,
               pmap: PointerMap | None = None, limit: int = DEFAULT_LIMIT,
               progress: ProgressFn | None = None) -> list[PointerPath]:
    """Pointer paths that lead to 'address', best first: fewer levels, main executable before other
    modules, smaller offsets. Bases are pointer locations inside module images (all modules, or only
    the named ones); every offset lies in [0, max_offset]. Builds a pointer map of 'proc' unless
    'pmap' is given. At most 'limit' paths are returned; each path length gets at least
    limit // max_depth of them (when it has that many), so long real chains are not crowded out by
    short unstable ones."""
    return search_paths(proc, address, max_depth=max_depth, max_offset=max_offset, modules=modules,
                        pmap=pmap, limit=limit, progress=progress).paths


# ================================================================== validation (rescan)
class _Resolver:
    """Resolves many paths in one process with cached module bases and pointer reads."""

    def __init__(self, proc: Process):
        self.proc = proc
        self.bases: dict[str, int | None] = {}
        self.ptrs: dict[int, int | None] = {}

    def resolve(self, path: PointerPath) -> int | None:
        key = path.module.lower()
        if key not in self.bases:
            m = self.proc.module(path.module)
            self.bases[key] = m.base if m else None
        base = self.bases[key]
        if base is None:
            return None
        addr = base + path.base_rva
        for off in path.offsets:
            if addr not in self.ptrs:
                self.ptrs[addr] = self.proc.try_read_ptr(addr)
            p = self.ptrs[addr]
            if not p:
                return None
            addr = p + off
        return addr


def filter_paths(proc: Process, paths: Iterable[PointerPath], address: int) -> list[PointerPath]:
    """The paths that resolve to 'address' in 'proc' (order kept). Use it with a new run of the
    game (or after its data moved) to keep only the stable paths."""
    r = _Resolver(proc)
    return [p for p in paths if r.resolve(p) == address]


def _value_matcher(vtype: ValueType, value, tolerance: float | None) -> Callable[[object], bool]:
    """Predicate on unpacked values. Floats: an explicit tolerance, or 'rounded' comparison against
    the text the user typed (12.5 matches [12.45, 12.55)), or near-exact for numbers."""
    if vtype.is_float:
        if isinstance(value, str):
            text = value.strip()
            v = vtype.parse(text)
            if tolerance is None:
                m = re.fullmatch(r"[+-]?\d*\.(\d+)", text)
                tolerance = 0.5 * 10.0 ** -len(m.group(1)) if m else 0.5
                lo, hi = v - tolerance, v + tolerance
                return lambda x: lo <= x < hi
        else:
            v = float(value)
        if tolerance is None:
            tolerance = max(abs(v) * (1e-6 if vtype is ValueType.F32 else 1e-12), 1e-30)
        return lambda x: math.isfinite(x) and abs(x - v) <= tolerance
    v = vtype.parse(value) if isinstance(value, str) else vtype.check(int(value))
    return lambda x: x == v


def filter_paths_by_value(proc: Process, paths: Iterable[PointerPath], vtype: ValueType, value,
                          tolerance: float | None = None) -> list[PointerPath]:
    """The paths whose target currently holds 'value' (typed; text or number, see _value_matcher).
    This validates paths in a new run without knowing the value's new address."""
    ok = _value_matcher(vtype, value, tolerance)
    r = _Resolver(proc)
    out = []
    for p in paths:
        a = r.resolve(p)
        if a is None:
            continue
        v = proc.try_read_value(a, vtype)
        if v is not None and ok(v):
            out.append(p)
    return out


def rescan(proc: Process, paths: Iterable[PointerPath], *, address: int | None = None, value=None,
           vtype: ValueType | None = None, tolerance: float | None = None) -> list[PointerPath]:
    """Validate saved paths against a (new) run: keep those that resolve to 'address', and/or whose
    target holds 'value' of type 'vtype'. At least one criterion is required."""
    paths = list(paths)
    if address is None and value is None:
        raise ParadoxError("rescan needs the new address or the expected value")
    if address is not None:
        paths = filter_paths(proc, paths, address)
    if value is not None:
        if vtype is None:
            raise ParadoxError("rescan by value needs a value type")
        paths = filter_paths_by_value(proc, paths, vtype, value, tolerance)
    if not proc.is_running():
        raise ProcessError("%s (pid %d) exited during the rescan" % (proc.name, proc.pid))
    return paths


# ================================================================== dissect
@dataclass
class DissectRow:
    address: int
    offset: int            # relative to Dissection.origin
    size: int              # bytes covered (8 or 4)
    type: str              # 'ptr' 'vtable' 'f64' 'f32' 'i64' 'i32' 'char[8]' 'char[4]' 'zero' '??'
    value: object          # int / float / str
    text: str              # formatted value
    note: str = ""         # pointer target, RTTI class, alternatives


@dataclass
class Dissection:
    address: int                    # the address that was asked for
    origin: int                     # offsets are relative to this (object_start or address)
    object_start: int | None        # nearest preceding vtable pointer slot, if any
    vtable: int | None              # the vtable it points to
    class_name: str | None          # MSVC RTTI class name of that vtable, if available
    rows: list[DissectRow]


class _MemView:
    """Region/module lookups for dissect (one VirtualQueryEx walk, then bisect)."""

    def __init__(self, proc: Process):
        self.proc = proc
        self.regions = list(proc.regions())
        self.starts = [r.base for r in self.regions]
        try:
            self.main = proc.main_module
        except ProcessError:
            self.main = None

    def region(self, addr: int):
        k = bisect_right(self.starts, addr) - 1
        if k >= 0 and self.regions[k].contains(addr):
            return self.regions[k]
        return None

    def vtable(self, q: int, any_module: bool) -> tuple[bool, str | None]:
        """Is q a vtable (in read-only module data, first entry pointing at module code)? And the
        RTTI class name if the complete object locator before it is intact."""
        m = self.proc.module_at(q)
        if m is None or (not any_module and (self.main is None or m.base != self.main.base)):
            return False, None
        r = self.region(q)
        if r is None or r.writable or r.executable or q % 8:
            return False, None
        f = self.proc.try_read_ptr(q)
        rf = self.region(f) if f else None
        if rf is None or not rf.executable or self.proc.module_at(f) is None:
            return False, None
        return True, self.rtti_name(q, m)

    def rtti_name(self, vt: int, m: Module) -> str | None:
        col = self.proc.try_read_ptr(vt - 8)
        if not col or not m.contains(col):
            return None
        data = self.proc.try_read(col, 24)
        if data is None:
            return None
        sig, _off, _cd, td_rva, _cls_rva, self_rva = struct.unpack("<IIIiii", data)
        if sig != 1 or m.base + self_rva != col:
            return None
        raw = self.proc.read_cstring(m.base + td_rva + 16, 512)
        return demangle_type(raw) if raw else None


def demangle_type(raw: str) -> str:
    """'.?AVCountry@Game@@' -> 'Game::Country' (MSVC type descriptor names; others unchanged)."""
    m = re.fullmatch(r"\.\?A[VUW](.+?)@@", raw)
    if not m or "?" in m.group(1):
        return raw
    return "::".join(reversed(m.group(1).split("@")))


def _plausible_f64(q: int) -> float | None:
    d = struct.unpack("<d", struct.pack("<Q", q))[0]
    return d if math.isfinite(d) and 1e-4 <= abs(d) <= 1e15 else None


def _plausible_f32(u: int) -> float | None:
    f = struct.unpack("<f", struct.pack("<I", u))[0]
    return f if math.isfinite(f) and 1e-4 <= abs(f) <= 1e9 else None


def _two_dwords(lo32: int, hi32: int) -> bool:
    """A qword that parses as a plausible double but is more likely two 4-byte fields: an int
    followed by a float (low dword a small integer), or two floats with short mantissas (vec2).
    Genuine doubles have either an all-zero or a 'random' low dword."""
    if not lo32 or _plausible_f32(hi32) is None:
        return False
    return lo32 < 0x100000 or (lo32 & 0xFFFF == 0 and _plausible_f32(lo32) is not None)


def _printable(b: bytes) -> bool:
    return all(32 <= c < 127 for c in b)


def _string_slot(raw: bytes) -> str | None:
    """8 bytes that look like text: at least 4 printable characters, then printable or NUL."""
    text = raw.split(b"\0", 1)[0]
    if len(text) < 4 or not _printable(text):
        return None
    tail = raw[len(text):]
    if tail.strip(b"\0"):
        return None
    return text.decode("ascii")


def _i32_text(u: int) -> tuple[int, str]:
    v = u - (1 << 32) if u >= 1 << 31 else u
    return v, str(v)


def _describe_target(view: _MemView, q: int) -> str:
    proc = view.proc
    r = view.region(q)
    m = proc.module_at(q)
    if m is not None:
        kind = "code" if r is not None and r.executable else "data"
        return "-> %s (%s)" % (proc.symbolize(q), kind)
    s = proc.try_read(q, 32)
    if s:
        text = s.split(b"\0", 1)[0]
        if len(text) >= 4 and _printable(text):
            return '-> "%s"' % text.decode("ascii")
    return "-> %s memory" % (r.type_name if r is not None else "?")


def find_object_start(proc: Process, address: int, search_back: int = 0x1000, *,
                      any_module: bool = False, view: _MemView | None = None):
    """Nearest 8-aligned slot at or before 'address' (within search_back bytes) holding a vtable
    pointer into the main module (any module with any_module=True). Returns (slot address, vtable,
    class name or None), or None when there is none."""
    view = view or _MemView(proc)
    a = address & ~7
    lo = max(a - search_back, 0)
    while a >= lo:
        q = proc.try_read_ptr(a)
        if q is not None:
            ok, name = view.vtable(q, any_module)
            if ok:
                return a, q, name
        a -= 8
    return None


def dissect(proc: Process, address: int, size: int = 0x80, *, before: int = 0, search_back: int = 0x1000,
            any_module: bool = False, from_start: bool = False) -> Dissection:
    """Typed view of the memory around 'address': one row per 8-byte slot, guessed as pointer
    (vtable / code / data / heap), f64, two f32/i32 halves, i64, short text or zero. Offsets are
    relative to the object start when a vtable pointer precedes the address (see find_object_start),
    else to the address itself. from_start=True begins the table at the object start."""
    view = _MemView(proc)
    found = find_object_start(proc, address, search_back, any_module=any_module, view=view)
    start, vt, cname = found if found else (None, None, None)
    origin = start if start is not None else address
    first = ((start if from_start and start is not None else address) - before) & ~7
    end = address + max(size, 8)
    rows: list[DissectRow] = []
    a = first
    while a < end:
        raw = proc.try_read(a, 8)
        if raw is None:
            rows.append(DissectRow(a, a - origin, 8, "??", None, "(unreadable)"))
            a += 8
            continue
        q = struct.unpack("<Q", raw)[0]
        lo32, hi32 = q & 0xFFFFFFFF, q >> 32
        if q == 0:
            rows.append(DissectRow(a, a - origin, 8, "zero", 0, "0"))
        elif view.region(q) is not None:
            ok, name = view.vtable(q, True)
            if ok:
                note = "vtable of %s" % name if name else "vtable %s" % proc.symbolize(q)
                rows.append(DissectRow(a, a - origin, 8, "vtable", q, fmt_addr(q), note))
            else:
                rows.append(DissectRow(a, a - origin, 8, "ptr", q, fmt_addr(q), _describe_target(view, q)))
        elif _string_slot(raw) is not None:
            s = _string_slot(raw)
            rows.append(DissectRow(a, a - origin, 8, "char[8]", s, '"%s"' % s))
        elif _plausible_f64(q) is not None and not _two_dwords(lo32, hi32):
            d = _plausible_f64(q)
            rows.append(DissectRow(a, a - origin, 8, "f64", d, ValueType.F64.format(d)))
        elif (0 < hi32 < 0x100 and _plausible_f32(lo32) is None and not _printable(raw[:4])) or \
                (hi32 == 0xFFFFFFFF and lo32 >= 0x80000000):
            v = struct.unpack("<q", raw)[0]
            rows.append(DissectRow(a, a - origin, 8, "i64", v, str(v),
                                   "or i32 %s, %s" % (_i32_text(lo32)[1], _i32_text(hi32)[1])))
        else:
            for half, u in ((0, lo32), (4, hi32)):
                f = _plausible_f32(u) if u else None
                if _printable(raw[half:half + 4]):
                    t4 = raw[half:half + 4].decode("ascii")
                    rows.append(DissectRow(a + half, a + half - origin, 4, "char[4]", t4, '"%s"' % t4,
                                           "or i32 %s" % _i32_text(u)[1]))
                elif f is not None:
                    rows.append(DissectRow(a + half, a + half - origin, 4, "f32", f, ValueType.F32.format(f)))
                else:
                    v, t = _i32_text(u)
                    note = ""
                    if u > 0xFFFF and (u & 0xFFFF) < 0x1000 and (u >> 16) < 0x1000:
                        note = "or i16 %d, %d" % (struct.unpack("<hh", raw[half:half + 4]))
                    rows.append(DissectRow(a + half, a + half - origin, 4, "i32", v, t, note))
        a += 8
    return Dissection(address, origin, start, vt, cname, rows)


# ================================================================== command line
class _Progress:
    """Single-line progress on stderr (only when stderr is a terminal)."""

    def __init__(self, enabled: bool | None = None):
        self.enabled = sys.stderr.isatty() if enabled is None else enabled
        self.last = ""

    def __call__(self, phase: str, done: int, total: int) -> None:
        if not self.enabled:
            return
        if phase == "map":
            msg = "building pointer map: %3d%% of %s" % (100 * done // max(total, 1), fmt_size(total))
        else:
            msg = "searching: level %d of %d" % (done, total)
        if msg != self.last:
            sys.stderr.write("\r" + msg.ljust(60))
            sys.stderr.flush()
            self.last = msg

    def done(self) -> None:
        if self.enabled and self.last:
            sys.stderr.write("\r" + " " * 60 + "\r")
            sys.stderr.flush()
            self.last = ""


def _path_rows(paths: Sequence[PointerPath], proc: Process | None, vtype: ValueType | None, start: int = 1):
    rows = []
    r = _Resolver(proc) if proc is not None else None
    for i, p in enumerate(paths, start):
        row = [i, p.depth, p.text()]
        if r is not None:
            a = r.resolve(p)
            row.append(fmt_addr(a) if a is not None else "-")
            if vtype is not None:
                v = proc.try_read_value(a, vtype) if a is not None else None
                row.append(vtype.format(v) if v is not None else "-")
        rows.append(row)
    return rows


def _print_paths(paths: Sequence[PointerPath], proc: Process | None, vtype: ValueType | None, show: int) -> None:
    headers = ["#", "DEPTH", "PATH"]
    align = "rrl"
    if proc is not None:
        headers.append("ADDRESS")
        align += "l"
        if vtype is not None:
            headers.append("VALUE")
            align += "r"
    print_table(headers, _path_rows(paths[:show], proc, vtype), align=align)
    if len(paths) > show:
        print("... %d more (use --show to list them)" % (len(paths) - show))


def _where(proc: Process, addr: int) -> str:
    """'0x7FF6...  (game.exe+0x1234)' for module addresses, just the address otherwise."""
    m = proc.module_at(addr)
    return fmt_addr(addr) + (" (%s)" % proc.symbolize(addr) if m else "")


def _vtype_arg(name: str | None) -> ValueType | None:
    if name is None:
        return None
    try:
        return ValueType.parse_name(name)
    except ValueError as e:
        raise ParadoxError(str(e)) from None


def cmd_map(args) -> int:
    prog = _Progress()
    with open_from_args(args) as p:
        t0 = time.perf_counter()
        pmap = build_pointer_map(p, prog, align=args.align, writable_only=not args.all_memory)
        prog.done()
        pmap.save(args.out)
        print_kv([("process", "%s (pid %d)" % (pmap.process, pmap.pid)),
                  ("scanned", "%s in %d regions" % (fmt_size(pmap.scanned_bytes), pmap.region_count)),
                  ("pointers", len(pmap)), ("static", "%d (in module images)" % len(pmap.static_addrs)),
                  ("time", "%.2f s" % (time.perf_counter() - t0)), ("saved", os.path.abspath(args.out))])
    return 0


def cmd_find(args) -> int:
    prog = _Progress()
    vtype = _vtype_arg(args.type)
    with open_from_args(args) as p:
        address = p.eval_address(args.address)
        pmap = PointerMap.load(args.map) if args.map else None
        if pmap is not None and pmap.pid != p.pid:
            raise ParadoxError("pointer map %s was built for pid %d, not %d" % (args.map, pmap.pid, p.pid))
        if pmap is None:
            pmap = build_pointer_map(p, prog, align=args.align)
            if args.save_map:
                pmap.save(args.save_map)
        res = search_paths(p, address, max_depth=args.depth, max_offset=args.max_offset,
                           modules=args.module, pmap=pmap, limit=args.limit, progress=prog,
                           max_nodes=args.max_nodes)
        prog.done()
        for n in res.notes:
            sys.stderr.write("warning: %s\n" % n)
        value = p.try_read_value(address, vtype) if vtype is not None else None
        meta = {"process": p.name, "pid": p.pid, "address": "0x%X" % address,
                "symbol": p.symbolize(address), "type": vtype.short if vtype else None,
                "value": vtype.format(value) if value is not None else None,
                "max_depth": args.depth, "max_offset": "0x%X" % args.max_offset,
                "created": time.strftime("%Y-%m-%d %H:%M:%S")}
        if args.out:
            save_paths(args.out, res.paths, meta)
        if args.json:
            json.dump({"meta": meta, "truncated": res.truncated,
                       "paths": [x.to_json() for x in res.paths]}, sys.stdout, indent=1)
            print()
            return 0
        print_kv([("target", _where(p, address) + (" = %s %s" % (vtype.short, vtype.format(value))
                                                    if value is not None else "")),
                  ("pointer map", "%d pointers, %d static" % (len(pmap), len(pmap.static_addrs))),
                  ("search", "depth <= %d, offset <= %s, %d locations expanded, %.2f s"
                   % (args.depth, fmt_hex(args.max_offset), res.nodes, res.elapsed)),
                  ("paths", "%d%s" % (len(res.paths), " (limit reached)" if len(res.paths) >= args.limit
                                      else ""))] + ([("saved", os.path.abspath(args.out))] if args.out else []))
        print()
        _print_paths(res.paths, p, vtype, args.show)
    return 0 if res.paths else 1


def cmd_rescan(args) -> int:
    paths, meta = load_paths(args.paths)
    vtype = _vtype_arg(args.type or meta.get("type"))
    if args.address is None and args.value is None:
        raise ParadoxError("pass --address and/or --value (with --type) to validate the paths")
    with open_from_args(args) as p:
        address = p.eval_address(args.address) if args.address is not None else None
        kept = rescan(p, paths, address=address, value=args.value, vtype=vtype, tolerance=args.tolerance)
        if args.out and not kept:
            # Never replace a path list with an empty one: a mistyped value or address would
            # otherwise destroy the candidates of every earlier run (-o is usually the input file).
            warn("no path survived; %s was not written" % args.out)
        elif args.out:
            meta = dict(meta)
            meta.update({"process": p.name, "pid": p.pid, "rescanned": time.strftime("%Y-%m-%d %H:%M:%S"),
                         "rescans": int(meta.get("rescans", 0)) + 1})
            if address is not None:
                meta["address"] = "0x%X" % address
            if args.value is not None:
                meta["value"] = args.value
                meta["type"] = vtype.short
            save_paths(args.out, kept, meta)
        if args.json:
            json.dump({"kept": len(kept), "of": len(paths), "paths": [x.to_json() for x in kept]},
                      sys.stdout, indent=1)
            print()
            return 0 if kept else 1
        print("kept %d of %d paths%s" % (len(kept), len(paths),
                                         " (saved to %s)" % os.path.abspath(args.out) if args.out and kept else ""))
        if kept:
            print()
            _print_paths(kept, p, vtype, args.show)
    return 0 if kept else 1


def cmd_resolve(args) -> int:
    try:
        path = PointerPath.parse(args.path)
    except ValueError as e:
        raise ParadoxError(str(e)) from None
    vtype = _vtype_arg(args.type)
    with open_from_args(args) as p:
        steps, final = path.trace(p)
        rows = []
        for i, (addr, ptr) in enumerate(steps):
            label = path.base_text() if i == 0 else "level %d" % i
            rows.append((label, fmt_addr(addr), "unreadable" if ptr is None else fmt_addr(ptr),
                         _fmt_off(path.offsets[i]) if ptr else ""))
        if rows:
            print_table(["STEP", "ADDRESS", "POINTER", "OFFSET"], rows, align="llll")
            print()
        if final is None:
            raise ParadoxError("path %s does not resolve (null or unreadable pointer)" % path.text())
        kv = [("path", path.text()), ("expression", path.expression()),
              ("address", _where(p, final))]
        if vtype is not None:
            v = p.try_read_value(final, vtype)
            kv.append(("value", "%s %s" % (vtype.short, vtype.format(v) if v is not None else "(unreadable)")))
        print_kv(kv)
    return 0


def cmd_dissect(args) -> int:
    with open_from_args(args) as p:
        address = p.eval_address(args.address)
        d = dissect(p, address, args.size, before=args.before, search_back=args.back,
                    any_module=args.any_module, from_start=args.from_start)
        kv = [("address", _where(p, address))]
        if d.object_start is not None:
            kv.append(("object start", "%s (address %s), vtable %s%s"
                       % (fmt_addr(d.object_start), _fmt_off(address - d.object_start), p.symbolize(d.vtable),
                          ", class " + d.class_name if d.class_name else "")))
        else:
            kv.append(("object start", "unknown (no vtable pointer within %s before the address)"
                       % fmt_hex(args.back)))
        print_kv(kv)
        print()
        rows = []
        for r in d.rows:
            note = r.note
            if r.address <= address < r.address + r.size:
                note = "<- address" + ("; " + note if note else "")
            rows.append((_fmt_off(r.offset), fmt_addr(r.address), r.type, r.text, note))
        print_table(["OFFSET", "ADDRESS", "TYPE", "VALUE", "NOTE"], rows, align="rllrl")
    return 0


def _offset_type(text: str) -> int:
    """argparse type: decimal or 0x-hex, not negative."""
    v = parse_int(text)
    if v < 0:
        raise ValueError("negative offset")
    return v


def register_commands(subparsers) -> None:
    """Adds 'ptr' with sub-commands map, find, rescan, resolve, dissect."""
    ptr = subparsers.add_parser("pointers", aliases=["ptr"],
                                help="pointer scanner: stable pointer paths to an address (alias: ptr)",
                                description="Find stable pointer paths (module + offsets) to a dynamic "
                                            "address, validate them across game restarts and inspect "
                                            "the memory around an address.")
    sub = ptr.add_subparsers(dest="ptr_command", metavar="<subcommand>")
    sub.required = True
    num = lambda s: parse_int(s)   # noqa: E731 - decimal or 0x

    p = sub.add_parser("map", help="snapshot all pointers of a process to a file")
    add_target_argument(p)
    p.add_argument("-o", "--out", required=True, help="pointer map file to write (e.g. sessions\\game.pmap)")
    p.add_argument("--align", type=int, choices=(4, 8), default=8, help="pointer alignment (default 8)")
    p.add_argument("--all-memory", action="store_true", help="also read-only memory as pointer locations")
    p.set_defaults(func=cmd_map)

    p = sub.add_parser("find", help="find pointer paths to an address")
    add_target_argument(p)
    p.add_argument("address", help="target address expression (0x1234, [game.exe+0x10]+8, ...)")
    p.add_argument("-d", "--depth", type=num, default=DEFAULT_MAX_DEPTH,
                   help="maximum pointer levels (default %d)" % DEFAULT_MAX_DEPTH)
    p.add_argument("-x", "--max-offset", type=_offset_type, default=DEFAULT_MAX_OFFSET,
                   help="maximum offset per level, hex or decimal (default 0x%X)" % DEFAULT_MAX_OFFSET)
    p.add_argument("-m", "--module", action="append",
                   help="only bases in this module (repeatable; default: every module)")
    p.add_argument("--limit", type=num, default=DEFAULT_LIMIT, help="paths to keep (default %d)" % DEFAULT_LIMIT)
    p.add_argument("--show", type=num, default=40, help="paths to print (default 40)")
    p.add_argument("-t", "--type", help="value type to show at the target (i32, f64, ...)")
    p.add_argument("--map", help="use this saved pointer map (same process run) instead of building one")
    p.add_argument("--save-map", help="save the pointer map built for this search")
    p.add_argument("--align", type=int, choices=(4, 8), default=8, help="pointer alignment (default 8)")
    p.add_argument("--max-nodes", type=num, default=DEFAULT_MAX_NODES,
                   help="heap locations to expand before giving up widening (default %d)" % DEFAULT_MAX_NODES)
    p.add_argument("-o", "--out", help="save the paths (JSON) for 'ptr rescan'")
    p.add_argument("--json", action="store_true", help="print the result as JSON")
    p.set_defaults(func=cmd_find)

    p = sub.add_parser("rescan", help="keep only saved paths that still work in a (new) run")
    add_target_argument(p)
    p.add_argument("paths", help="path file written by 'ptr find --out' (or one path per line)")
    p.add_argument("-a", "--address", help="the value's address in this run")
    p.add_argument("-v", "--value", help="the value it must hold now (with --type)")
    p.add_argument("-t", "--type", help="value type (default: the type stored in the path file)")
    p.add_argument("--tolerance", type=float, help="float tolerance (default: rounded to the digits typed)")
    p.add_argument("-o", "--out", help="write the surviving paths here (may be the input file)")
    p.add_argument("--show", type=num, default=40, help="paths to print (default 40)")
    p.add_argument("--json", action="store_true", help="print the result as JSON")
    p.set_defaults(func=cmd_rescan)

    p = sub.add_parser("resolve", help="follow a pointer path step by step")
    add_target_argument(p)
    p.add_argument("path", help="'game.exe+0x10 -> +0x8 -> +0x88' or '[[game.exe+0x10]+0x8]+0x88'")
    p.add_argument("-t", "--type", help="read a value of this type at the end")
    p.set_defaults(func=cmd_resolve)

    p = sub.add_parser("dissect", help="typed view of the memory around an address")
    add_target_argument(p)
    p.add_argument("address", help="address expression")
    p.add_argument("-n", "--size", type=num, default=0x80, help="bytes after the address (default 0x80)")
    p.add_argument("-b", "--before", type=num, default=0, help="bytes before the address (default 0)")
    p.add_argument("--back", type=num, default=0x1000,
                   help="how far back to look for the object's vtable (default 0x1000)")
    p.add_argument("--any-module", action="store_true", help="accept vtables of any module, not just the exe")
    p.add_argument("-s", "--from-start", action="store_true", help="start the table at the object start")
    p.set_defaults(func=cmd_dissect)


__all__ = [
    "DEFAULT_LIMIT", "DEFAULT_MAX_DEPTH", "DEFAULT_MAX_NODES", "DEFAULT_MAX_OFFSET", "DissectRow",
    "Dissection", "PathSearch", "PointerMap", "PointerPath", "build_pointer_map", "collect_pointers",
    "collect_pointers_py", "demangle_type", "dissect", "filter_paths", "filter_paths_by_value",
    "find_object_start", "find_paths", "load_paths", "native_available", "rank_key", "register_commands", "rescan",
    "save_paths", "search_paths", "sort_pairs",
]
