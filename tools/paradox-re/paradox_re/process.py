"""Access to a running x64 Windows process: modules, memory regions, reads and writes.

    with Process.open("target.exe") as p:            # or Process.open(1234) / Process(1234)
        mod = p.main_module
        for r in p.regions(writable=True):           # committed, readable regions
            data = p.try_read(r.base, r.size)
        p.read_value(addr, ValueType.F64)

Handles are opened with the least access the requested operations need:
    read-only (default)  PROCESS_QUERY_INFORMATION | PROCESS_VM_READ
    write=True           adds PROCESS_VM_WRITE | PROCESS_VM_OPERATION
Anything else (debugging, thread contexts) is done by the feature module that needs it with its own
handles (see access.py).

Safety: names listed in the PARADOX_RE_DENY environment variable (separated by ';' or ',') are refused
before any handle is opened. The test helpers set it so automated tests can never touch a real game.
"""
from __future__ import annotations

import ctypes
import ctypes.wintypes as wt
import os
import re
import struct
from dataclasses import dataclass
from typing import Iterator, Sequence

from . import winapi as w
from .types import ValueType
from .util import ParadoxError, fmt_addr, parse_hex

DENY_ENV = "PARADOX_RE_DENY"
TARGET_ENV = "PARADOX_RE_PROCESS"

ACCESS_READ = w.PROCESS_QUERY_INFORMATION | w.PROCESS_VM_READ
ACCESS_WRITE = ACCESS_READ | w.PROCESS_VM_WRITE | w.PROCESS_VM_OPERATION


class ProcessError(ParadoxError):
    """Opening or querying a process failed."""


class MemoryAccessError(ProcessError):
    """A read or write of target memory failed (unmapped, protected, or partially copied)."""

    def __init__(self, msg: str, address: int = 0, size: int = 0):
        super().__init__(msg)
        self.address = address
        self.size = size


# ------------------------------------------------------------------ data classes
@dataclass(frozen=True)
class ProcessInfo:
    pid: int
    ppid: int
    name: str
    threads: int


@dataclass(frozen=True)
class Module:
    name: str
    base: int
    size: int
    path: str

    @property
    def end(self) -> int:
        return self.base + self.size

    def contains(self, addr: int) -> bool:
        return self.base <= addr < self.base + self.size


@dataclass(frozen=True)
class Region:
    """One committed range from VirtualQueryEx (all pages share protection and type)."""
    base: int
    size: int
    protect: int          # PAGE_* of the range
    state: int            # MEM_COMMIT for everything regions() yields
    type: int             # MEM_IMAGE / MEM_MAPPED / MEM_PRIVATE
    alloc_base: int
    alloc_protect: int

    @property
    def end(self) -> int:
        return self.base + self.size

    @property
    def readable(self) -> bool:
        return bool(self.protect & w.PAGE_READABLE) and not self.protect & w.PAGE_GUARD

    @property
    def writable(self) -> bool:
        return bool(self.protect & w.PAGE_WRITABLE) and not self.protect & w.PAGE_GUARD

    @property
    def executable(self) -> bool:
        return bool(self.protect & w.PAGE_EXECUTABLE)

    @property
    def is_image(self) -> bool:
        return self.type == w.MEM_IMAGE

    @property
    def is_private(self) -> bool:
        return self.type == w.MEM_PRIVATE

    @property
    def is_mapped(self) -> bool:
        return self.type == w.MEM_MAPPED

    @property
    def protection(self) -> str:
        return w.protection_string(self.protect)

    @property
    def type_name(self) -> str:
        return w.type_string(self.type)

    def contains(self, addr: int) -> bool:
        return self.base <= addr < self.base + self.size


# ------------------------------------------------------------------ process list
def list_processes() -> list[ProcessInfo]:
    """Snapshot of all processes (no handles are opened on them)."""
    snap = w.CreateToolhelp32Snapshot(w.TH32CS_SNAPPROCESS, 0)
    if not snap or snap == w.INVALID_HANDLE_VALUE:
        raise ProcessError(str(w.win_error("CreateToolhelp32Snapshot")))
    out = []
    try:
        e = w.PROCESSENTRY32W()
        e.dwSize = ctypes.sizeof(e)
        ok = w.Process32FirstW(snap, ctypes.byref(e))
        while ok:
            out.append(ProcessInfo(int(e.th32ProcessID), int(e.th32ParentProcessID), e.szExeFile,
                                   int(e.cntThreads)))
            ok = w.Process32NextW(snap, ctypes.byref(e))
    finally:
        w.CloseHandle(snap)
    return out


def _norm_name(name: str) -> str:
    n = os.path.basename(name.strip()).lower()
    return n if n.endswith(".exe") or "." in n else n + ".exe"


def find_pids(name: str) -> list[int]:
    """PIDs of processes whose executable name matches (case-insensitive, '.exe' optional)."""
    want = _norm_name(name)
    return sorted(p.pid for p in list_processes() if p.name.lower() == want)


def process_name(pid: int) -> str | None:
    for p in list_processes():
        if p.pid == pid:
            return p.name
    return None


def denied_names() -> set[str]:
    raw = os.environ.get(DENY_ENV, "")
    return {_norm_name(n) for n in re.split(r"[;,]", raw) if n.strip()}


def check_allowed(pid: int, name: str | None = None) -> None:
    """Raise ProcessError if the process is on the PARADOX_RE_DENY list."""
    deny = denied_names()
    if not deny:
        return
    name = name or process_name(pid)
    if name and name.lower() in deny:
        raise ProcessError("process %s (pid %d) is on the %s deny list" % (name, pid, DENY_ENV))


# ------------------------------------------------------------------ Process
class Process:
    """An open handle on a running x64 process. Use as a context manager or call close()."""

    def __init__(self, pid: int, write: bool = False):
        self.pid = int(pid)
        self.writable = bool(write)
        self._handle = None
        self._modules: list[Module] | None = None
        name = process_name(self.pid)
        if name is None:
            raise ProcessError("no process with pid %d" % self.pid)
        check_allowed(self.pid, name)
        access = ACCESS_WRITE if write else ACCESS_READ
        h = w.OpenProcess(access, False, self.pid)
        if not h:
            raise ProcessError("cannot open pid %d (%s): %s"
                               % (self.pid, name, w.win_error("OpenProcess").strerror))
        self._handle = h
        wow = wt.BOOL(0)
        if w.IsWow64Process(h, ctypes.byref(wow)) and wow.value:
            self.close()
            raise ProcessError("%s (pid %d) is a 32-bit process; only x64 targets are supported"
                               % (name, self.pid))
        self.name = name
        self.path = self._query_path() or name

    # -------------------------------------------------------------- open / close
    @classmethod
    def open(cls, target: int | str, write: bool = False) -> "Process":
        """Open by pid (int or decimal string) or by executable name. A name must match exactly one
        running process; otherwise the error lists the candidates so the user can pick a pid."""
        if isinstance(target, int):
            return cls(target, write)
        t = str(target).strip()
        if t.isdigit():
            return cls(int(t), write)
        pids = find_pids(t)
        if not pids:
            raise ProcessError("no running process named %s" % _norm_name(t))
        if len(pids) > 1:
            raise ProcessError("%d processes named %s (pids %s); pass a pid instead"
                               % (len(pids), _norm_name(t), ", ".join(map(str, pids))))
        return cls(pids[0], write)

    @property
    def handle(self):
        if not self._handle:
            raise ProcessError("process handle is closed")
        return self._handle

    def close(self) -> None:
        if self._handle:
            w.CloseHandle(self._handle)
            self._handle = None

    def __enter__(self) -> "Process":
        return self

    def __exit__(self, *exc) -> None:
        self.close()

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass

    def __repr__(self) -> str:
        return "<Process %s pid=%d%s>" % (getattr(self, "name", "?"), self.pid,
                                          " rw" if self.writable else "")

    def _query_path(self) -> str | None:
        buf = ctypes.create_unicode_buffer(32768)
        n = wt.DWORD(len(buf))
        if w.QueryFullProcessImageNameW(self._handle, 0, buf, ctypes.byref(n)):
            return buf.value
        return None

    def is_running(self) -> bool:
        code = wt.DWORD(0)
        if not w.GetExitCodeProcess(self.handle, ctypes.byref(code)):
            return False
        return code.value == w.STILL_ACTIVE

    # -------------------------------------------------------------- modules
    def modules(self, refresh: bool = False) -> list[Module]:
        """Loaded modules sorted by base address (cached; pass refresh=True after loads)."""
        if self._modules is not None and not refresh:
            return self._modules
        h = self.handle
        count = 256
        while True:
            arr = (wt.HMODULE * count)()
            needed = wt.DWORD(0)
            if not w.K32EnumProcessModulesEx(h, arr, ctypes.sizeof(arr), ctypes.byref(needed),
                                             w.LIST_MODULES_ALL):
                raise ProcessError(str(w.win_error("EnumProcessModulesEx")))
            n = needed.value // ctypes.sizeof(wt.HMODULE)
            if n <= count:
                break
            count = n + 16
        mods = []
        name = ctypes.create_unicode_buffer(1024)
        path = ctypes.create_unicode_buffer(32768)
        for i in range(n):
            hm = arr[i]
            if not hm:
                continue
            info = w.MODULEINFO()
            if not w.K32GetModuleInformation(h, hm, ctypes.byref(info), ctypes.sizeof(info)):
                continue
            w.K32GetModuleBaseNameW(h, hm, name, len(name))
            w.K32GetModuleFileNameExW(h, hm, path, len(path))
            mods.append(Module(name.value, int(info.lpBaseOfDll or 0), int(info.SizeOfImage), path.value))
        mods.sort(key=lambda m: m.base)
        self._modules = mods
        return mods

    def module(self, name: str) -> Module | None:
        """Module by base name (case-insensitive; '.dll'/'.exe' optional when unambiguous)."""
        want = os.path.basename(name).lower()
        mods = self.modules()
        for m in mods:
            if m.name.lower() == want:
                return m
        for m in mods:
            if os.path.splitext(m.name.lower())[0] == want:
                return m
        return None

    @property
    def main_module(self) -> Module:
        exe = os.path.basename(self.path).lower()
        for m in self.modules():
            if m.name.lower() == exe:
                return m
        mods = self.modules()
        if not mods:
            raise ProcessError("pid %d has no modules" % self.pid)
        return mods[0]

    def module_at(self, addr: int) -> Module | None:
        for m in self.modules():
            if m.contains(addr):
                return m
        return None

    def symbolize(self, addr: int) -> str:
        """'target.exe+0x1A40' for addresses inside a module, else '0x00001234ABCD'."""
        m = self.module_at(addr)
        return "%s+0x%X" % (m.name, addr - m.base) if m else fmt_addr(addr)

    # -------------------------------------------------------------- regions
    def region_at(self, addr: int) -> Region | None:
        """The VirtualQueryEx range containing addr (any state), or None."""
        mbi = w.MEMORY_BASIC_INFORMATION()
        if not w.VirtualQueryEx(self.handle, ctypes.c_void_p(addr), ctypes.byref(mbi), ctypes.sizeof(mbi)):
            return None
        return Region(int(mbi.BaseAddress), int(mbi.RegionSize), int(mbi.Protect), int(mbi.State),
                      int(mbi.Type), int(mbi.AllocationBase), int(mbi.AllocationProtect))

    def regions(self, start: int = 0, end: int = w.USER_SPACE_END, readable: bool = True,
                writable: bool | None = None, executable: bool | None = None,
                types: Sequence[int] | None = None) -> Iterator[Region]:
        """Committed regions overlapping [start, end) in address order, clipped to that range.

        readable    only regions that can be read (no PAGE_NOACCESS / PAGE_GUARD)
        writable    True/False to filter on write access, None for either
        executable  True/False/None likewise
        types       iterable of MEM_IMAGE / MEM_MAPPED / MEM_PRIVATE, None for all
        """
        h = self.handle
        mbi = w.MEMORY_BASIC_INFORMATION()
        size = ctypes.sizeof(mbi)
        addr = start
        while addr < end:
            if not w.VirtualQueryEx(h, ctypes.c_void_p(addr), ctypes.byref(mbi), size):
                break
            base, rsize = int(mbi.BaseAddress), int(mbi.RegionSize)
            if rsize == 0:
                break
            nxt = base + rsize
            if mbi.State == w.MEM_COMMIT:
                r = Region(base, rsize, int(mbi.Protect), int(mbi.State), int(mbi.Type),
                           int(mbi.AllocationBase), int(mbi.AllocationProtect))
                if ((not readable or r.readable)
                        and (writable is None or r.writable == writable)
                        and (executable is None or r.executable == executable)
                        and (types is None or r.type in types)):
                    lo, hi = max(base, start), min(nxt, end)
                    if lo != base or hi != nxt:
                        r = Region(lo, hi - lo, r.protect, r.state, r.type, r.alloc_base, r.alloc_protect)
                    yield r
            if nxt <= addr:
                break
            addr = nxt

    # -------------------------------------------------------------- reads
    def read_into(self, addr: int, buf, size: int | None = None, offset: int = 0) -> int:
        """Read into a ctypes buffer (e.g. ctypes.create_string_buffer / (c_ubyte * n)()) at byte
        'offset' without an extra copy. Returns the number of bytes read (0 on failure)."""
        size = ctypes.sizeof(buf) - offset if size is None else size
        if size <= 0:
            return 0
        got = ctypes.c_size_t(0)
        dst = ctypes.c_void_p(ctypes.addressof(buf) + offset)
        if w.ReadProcessMemory(self.handle, ctypes.c_void_p(addr), dst, size, ctypes.byref(got)):
            return int(got.value)
        return 0

    def try_read(self, addr: int, size: int) -> bytes | None:
        """Bytes at addr, or None if any part of the range cannot be read."""
        if size <= 0:
            return b""
        if addr <= 0:
            return None
        buf = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t(0)
        if not w.ReadProcessMemory(self.handle, ctypes.c_void_p(addr), buf, size, ctypes.byref(got)):
            return None
        if got.value != size:
            return None
        return buf.raw

    def read(self, addr: int, size: int) -> bytes:
        """Bytes at addr; raises MemoryAccessError if the range is not fully readable."""
        data = self.try_read(addr, size)
        if data is None:
            raise MemoryAccessError("cannot read %d bytes at %s" % (size, fmt_addr(addr)), addr, size)
        return data

    def read_value(self, addr: int, vtype: ValueType) -> int | float:
        return vtype.unpack(self.read(addr, vtype.size))

    def try_read_value(self, addr: int, vtype: ValueType) -> int | float | None:
        data = self.try_read(addr, vtype.size)
        return None if data is None else vtype.unpack(data)

    def read_values(self, addr: int, vtype: ValueType, count: int) -> list:
        data = self.read(addr, vtype.size * count)
        return [v[0] for v in struct.iter_unpack(vtype.fmt, data)]

    def read_ptr(self, addr: int) -> int:
        return struct.unpack("<Q", self.read(addr, 8))[0]

    def try_read_ptr(self, addr: int) -> int | None:
        data = self.try_read(addr, 8)
        return None if data is None else struct.unpack("<Q", data)[0]

    def read_i32(self, addr: int) -> int:
        return struct.unpack("<i", self.read(addr, 4))[0]

    def read_u32(self, addr: int) -> int:
        return struct.unpack("<I", self.read(addr, 4))[0]

    def read_u64(self, addr: int) -> int:
        return struct.unpack("<Q", self.read(addr, 8))[0]

    def read_f32(self, addr: int) -> float:
        return struct.unpack("<f", self.read(addr, 4))[0]

    def read_f64(self, addr: int) -> float:
        return struct.unpack("<d", self.read(addr, 8))[0]

    def read_cstring(self, addr: int, max_len: int = 256, encoding: str = "latin-1") -> str | None:
        data = self.try_read(addr, max_len)
        if data is None:
            return None
        return data.split(b"\0", 1)[0].decode(encoding, errors="replace")

    # -------------------------------------------------------------- writes
    def write(self, addr: int, data: bytes, force: bool = False) -> None:
        """Write bytes. With force=True a protection that blocks the write (e.g. code pages) is
        lifted with VirtualProtectEx for the duration of the write and restored afterwards."""
        if not self.writable:
            raise ProcessError("process was opened read-only (open with write=True)")
        data = bytes(data)
        n = len(data)
        if n == 0:
            return
        got = ctypes.c_size_t(0)
        ok = w.WriteProcessMemory(self.handle, ctypes.c_void_p(addr), data, n, ctypes.byref(got))
        if ok and got.value == n:
            return
        if not force:
            raise MemoryAccessError("cannot write %d bytes at %s: %s"
                                    % (n, fmt_addr(addr), w.win_error("WriteProcessMemory").strerror),
                                    addr, n)
        old = wt.DWORD(0)
        if not w.VirtualProtectEx(self.handle, ctypes.c_void_p(addr), n, w.PAGE_EXECUTE_READWRITE,
                                  ctypes.byref(old)):
            raise MemoryAccessError("cannot unprotect %d bytes at %s" % (n, fmt_addr(addr)), addr, n)
        try:
            ok = w.WriteProcessMemory(self.handle, ctypes.c_void_p(addr), data, n, ctypes.byref(got))
            if not ok or got.value != n:
                raise MemoryAccessError("cannot write %d bytes at %s" % (n, fmt_addr(addr)), addr, n)
        finally:
            tmp = wt.DWORD(0)
            w.VirtualProtectEx(self.handle, ctypes.c_void_p(addr), n, old.value, ctypes.byref(tmp))
            if old.value & w.PAGE_EXECUTABLE:
                w.FlushInstructionCache(self.handle, ctypes.c_void_p(addr), n)

    def write_value(self, addr: int, vtype: ValueType, value: int | float) -> None:
        self.write(addr, vtype.pack(value))

    # -------------------------------------------------------------- pointer chains
    def follow_chain(self, base: int, offsets: Sequence[int]) -> int | None:
        """Cheat Engine semantics: p = [base]; for every offset but the last p = [p + off];
        result = p + last offset. With no offsets the result is base itself.
        Returns None if any pointer in the chain cannot be read or is null."""
        if not offsets:
            return base
        p = self.try_read_ptr(base)
        if not p:
            return None
        for off in offsets[:-1]:
            p = self.try_read_ptr(p + off)
            if not p:
                return None
        return p + offsets[-1]

    def eval_address(self, expr: str) -> int:
        """Evaluate an address expression:
            0x7FF600001000      absolute (hex, 0x optional)
            target.exe+0x1A0    module base plus offset ('-' also allowed)
            target.exe          module base
            [target.exe+0x40]+8 '[...]' reads the 8-byte pointer at the inner address
        Numbers are hex. Raises ProcessError for bad syntax or unreadable pointers."""
        return _AddressParser(self, expr).parse()

    # -------------------------------------------------------------- threads
    def threads(self) -> list[int]:
        """Thread ids of this process (toolhelp snapshot)."""
        snap = w.CreateToolhelp32Snapshot(w.TH32CS_SNAPTHREAD, 0)
        if not snap or snap == w.INVALID_HANDLE_VALUE:
            raise ProcessError(str(w.win_error("CreateToolhelp32Snapshot")))
        out = []
        try:
            e = w.THREADENTRY32()
            e.dwSize = ctypes.sizeof(e)
            ok = w.Thread32First(snap, ctypes.byref(e))
            while ok:
                if e.th32OwnerProcessID == self.pid:
                    out.append(int(e.th32ThreadID))
                ok = w.Thread32Next(snap, ctypes.byref(e))
        finally:
            w.CloseHandle(snap)
        return out


class _AddressParser:
    """Recursive descent over the text: expr := term (('+'|'-') term)*;
    term := '[' expr ']' | module name | hex number.

    Module names are matched against the loaded modules first (longest name wins), so names that
    contain '-', '+' or spaces work ('Game-Win64-Shipping.exe+0x10'). A word that is both a module
    name and a hex number ('ace' for ace.dll) is the module; write 0xACE for the number."""
    _HEX = re.compile(r"(0[xX])?[0-9a-fA-F`_]+")
    _WORD = re.compile(r"[^\s\[\]+\-]+")

    def __init__(self, proc: Process, text: str):
        self.proc = proc
        self.text = text
        self.s = text.strip()
        self.i = 0
        self._names: list[tuple[str, int]] | None = None

    def _skip(self) -> None:
        while self.i < len(self.s) and self.s[self.i].isspace():
            self.i += 1

    def _peek(self) -> str | None:
        self._skip()
        return self.s[self.i] if self.i < len(self.s) else None

    def parse(self) -> int:
        v = self._expr()
        if self._peek() is not None:
            raise ProcessError("unexpected %r in address expression %r" % (self.s[self.i:], self.text))
        return v

    def _expr(self) -> int:
        v = self._term()
        while self._peek() in ("+", "-"):
            op = self.s[self.i]
            self.i += 1
            t = self._term()
            v = v + t if op == "+" else v - t
        return v

    def _module_names(self) -> list[tuple[str, int]]:
        if self._names is None:
            names = {}
            for m in self.proc.modules():
                names.setdefault(m.name.lower(), m.base)
                names.setdefault(os.path.splitext(m.name)[0].lower(), m.base)
            self._names = sorted(names.items(), key=lambda kv: -len(kv[0]))
        return self._names

    def _match_module(self) -> tuple[int, int] | None:
        """(length, base) of the longest module name at the current position."""
        rest = self.s[self.i:].lower()
        for name, base in self._module_names():
            if rest.startswith(name):
                after = rest[len(name):len(name) + 1]
                if not after or after.isspace() or after in "+-]":
                    return len(name), base
        return None

    def _term(self) -> int:
        c = self._peek()
        if c is None:
            raise ProcessError("incomplete address expression %r" % self.text)
        if c == "[":
            self.i += 1
            inner = self._expr()
            if self._peek() != "]":
                raise ProcessError("missing ']' in address expression %r" % self.text)
            self.i += 1
            p = self.proc.try_read_ptr(inner)
            if p is None:
                raise MemoryAccessError("cannot read pointer at %s" % fmt_addr(inner), inner, 8)
            return p
        if c in "]+-":
            raise ProcessError("unexpected %r in address expression %r" % (c, self.text))
        num = self._HEX.match(self.s, self.i)
        word = self._WORD.match(self.s, self.i)
        num_len = num.end() - self.i if num and num.end() == word.end() else 0
        mod = self._match_module()
        if mod is not None and (mod[0] > num_len or (mod[0] == num_len and not num.group(1))):
            self.i += mod[0]
            return mod[1]
        if num_len:
            self.i += num_len
            return parse_hex(num.group(0))
        raise ProcessError("unknown module or number %r in %r" % (word.group(0), self.text))


# ------------------------------------------------------------------ CLI helpers
def add_target_argument(parser, required: bool = True) -> None:
    """Standard '-p/--process NAME|PID' option (default from the PARADOX_RE_PROCESS variable)."""
    default = os.environ.get(TARGET_ENV)
    parser.add_argument("-p", "--process", metavar="NAME|PID", default=default,
                        required=required and not default,
                        help="target process name or pid (default: $%s)" % TARGET_ENV)


def open_from_args(args, write: bool = False) -> Process:
    target = getattr(args, "process", None)
    if not target:
        raise ProcessError("no target process: pass -p NAME|PID or set %s" % TARGET_ENV)
    return Process.open(target, write=write)


__all__ = [
    "ACCESS_READ", "ACCESS_WRITE", "DENY_ENV", "TARGET_ENV", "MemoryAccessError", "Module", "Process",
    "ProcessError", "ProcessInfo", "Region", "add_target_argument", "check_allowed", "denied_names",
    "find_pids", "list_processes", "open_from_args", "process_name",
]
