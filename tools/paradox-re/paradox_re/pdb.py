"""Program database (.pdb) reader: functions, global variables and structure layouts of a game that
ships its debug information next to the executable. Static and read only, on files on disk.

Some studios leave the .pdb in the game folder so that crash reports carry names. It then answers the
three questions a trainer starts with, without any scanning:
  * where is a function         funcs "*Player::heal*"   -> RVA, size and full name
  * what is at this address     at 0x5F3A10              -> function name + offset
  * where does a value live     type Player              -> every member with its offset and type
and it lists the global variables, the start of every address expression.

Layout of the file (MSF 7.00): a superblock, then numbered streams cut into blocks. Used here:
  stream 2 (TPI)     type records: structures, their field lists, pointers, function types
  stream 3 (DBI)     the list of modules, and the numbers of the streams below
  symbol records     public names and global variables
  one per module     the functions with their sizes
  section headers    section number + offset -> RVA

The .pdb and the executable must come from the same build: Pdb.matches() compares the GUID and the age
in the executable's debug directory, and the commands refuse a pair that does not match.
"""

from __future__ import annotations

import argparse
import bisect
import fnmatch
import mmap
import os
import struct
from dataclasses import dataclass

from .util import ParadoxError

MAGIC = b"Microsoft C/C++ MSF 7.00\r\n\x1aDS\x00\x00\x00"

S_GPROC32, S_LPROC32, S_GPROC32_ID, S_LPROC32_ID = 0x1110, 0x110F, 0x1147, 0x1146
S_LDATA32, S_GDATA32, S_PUB32 = 0x110C, 0x110D, 0x110E
LF_MODIFIER, LF_POINTER, LF_PROCEDURE, LF_MFUNCTION = 0x1001, 0x1002, 0x1008, 0x1009
LF_ARGLIST, LF_FIELDLIST, LF_BITFIELD, LF_METHODLIST = 0x1201, 0x1203, 0x1205, 0x1206
LF_BCLASS, LF_VBCLASS, LF_IVBCLASS, LF_INDEX, LF_VFUNCTAB = 0x1400, 0x1401, 0x1402, 0x1404, 0x1409
LF_ENUMERATE, LF_ARRAY, LF_CLASS, LF_STRUCTURE, LF_UNION, LF_ENUM = 0x1502, 0x1503, 0x1504, 0x1505, 0x1506, 0x1507
LF_MEMBER, LF_STMEMBER, LF_METHOD, LF_NESTTYPE, LF_ONEMETHOD, LF_INTERFACE = \
    0x150D, 0x150E, 0x150F, 0x1510, 0x1511, 0x1519
_NUMERIC = {0x8000: "b", 0x8001: "h", 0x8002: "H", 0x8003: "i", 0x8004: "I", 0x8009: "q", 0x800A: "Q"}
_SIMPLE = {0x00: "none", 0x03: "void", 0x08: "HRESULT", 0x10: "signed char", 0x20: "unsigned char", 0x68: "int8",
           0x69: "uint8", 0x70: "char", 0x71: "wchar_t", 0x7A: "char16", 0x7B: "char32", 0x7C: "char8", 0x11: "short",
           0x21: "unsigned short", 0x72: "int16", 0x73: "uint16", 0x12: "long", 0x22: "unsigned long", 0x74: "int32",
           0x75: "uint32", 0x13: "int64", 0x23: "uint64", 0x76: "int64", 0x77: "uint64", 0x30: "bool", 0x40: "float",
           0x41: "double", 0x42: "long double"}


class PdbError(Exception):
    pass


@dataclass(frozen=True)
class Function:
    rva: int
    size: int
    name: str
    type_index: int


@dataclass(frozen=True)
class Global:
    rva: int
    name: str
    type_index: int


@dataclass(frozen=True)
class Member:
    offset: int
    name: str
    type_index: int
    kind: str           # "member", "base", "static", "vtable"


def _cstr(data, at: int) -> tuple[str, int]:
    end = data.find(b"\0", at)
    if end < 0:
        end = len(data)
    return data[at:end].decode("utf-8", "replace"), end + 1


def _numeric(data, at: int) -> tuple[int, int]:
    v, = struct.unpack_from("<H", data, at)
    if v < 0x8000:
        return v, at + 2
    letter = _NUMERIC.get(v)
    if letter is None:
        raise PdbError("numeric leaf 0x%X is not known" % v)
    return struct.unpack_from("<" + letter, data, at + 2)[0], at + 2 + struct.calcsize(letter)


class Pdb:
    def __init__(self, data):
        if bytes(data[:len(MAGIC)]) != MAGIC:
            raise PdbError("not a program database (MSF 7.00)")
        self.data = data
        self.block, _free, blocks, dir_bytes, _, map_block = struct.unpack_from("<6I", data, 32)
        if self.block not in (512, 1024, 2048, 4096, 8192, 16384, 32768) or blocks * self.block > len(data) + self.block:
            raise PdbError("the program database is damaged or cut off")
        count = -(-dir_bytes // self.block)
        dir_blocks = struct.unpack_from("<%dI" % count, data, map_block * self.block)
        d = self._join(dir_blocks, dir_bytes)
        n, = struct.unpack_from("<I", d, 0)
        sizes = struct.unpack_from("<%dI" % n, d, 4)
        at, self._streams = 4 + 4 * n, []
        for size in sizes:
            size = 0 if size == 0xFFFFFFFF else size
            k = -(-size // self.block)
            self._streams.append((size, struct.unpack_from("<%dI" % k, d, at)))
            at += 4 * k
        info = self.stream(1)
        self.version, self.signature, self.age = struct.unpack_from("<3I", info, 0)
        self.guid = bytes(info[12:28])
        self._read_dbi()
        self._types = None
        self._functions = self._globals = self._publics = None
        self._names: dict = {}

    @classmethod
    def from_file(cls, path: str) -> "Pdb":
        with open(path, "rb") as f:
            if os.path.getsize(path) < 4096:
                raise PdbError("not a program database (MSF 7.00)")
            return cls(mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ))

    def _join(self, blocks, size: int) -> bytes:
        b = self.block
        return b"".join([self.data[i * b:i * b + b] for i in blocks])[:size]

    def stream(self, index: int) -> bytes:
        if not 0 <= index < len(self._streams):
            raise PdbError("stream %d is not in the file" % index)
        size, blocks = self._streams[index]
        return self._join(blocks, size)

    # ------------------------------------------------------------------ DBI
    def _read_dbi(self) -> None:
        d = self.stream(3)
        if len(d) < 64:
            raise PdbError("the program database has no module list (it may be a stripped one)")
        self.dbi_age, = struct.unpack_from("<I", d, 8)
        self._symbol_stream, = struct.unpack_from("<H", d, 20)
        mod, contrib, secmap, source, server = struct.unpack_from("<5i", d, 24)
        dbg_size, ec = struct.unpack_from("<2i", d, 48)
        self._modules = []          # (stream, bytes of symbols, name)
        at, end = 64, 64 + mod
        while at < end:
            stream, sym_bytes = struct.unpack_from("<HI", d, at + 34)
            name, p = _cstr(d, at + 64)
            _obj, p = _cstr(d, p)
            self._modules.append((stream, sym_bytes, name))
            at = p + 3 & ~3
        dbg = 64 + mod + contrib + secmap + source + server + ec
        if dbg_size < 12:
            raise PdbError("the program database has no section headers")
        headers = self.stream(struct.unpack_from("<H", d, dbg + 10)[0])
        self.sections = [struct.unpack_from("<I", headers, i + 12)[0] for i in range(0, len(headers) - 39, 40)]

    def _rva(self, section: int, offset: int) -> int:
        return self.sections[section - 1] + offset if 1 <= section <= len(self.sections) else 0

    # ------------------------------------------------------------------ symbols
    @property
    def functions(self) -> list:
        """Every function with a body, by address. Functions folded into one address all stay listed."""
        if self._functions is None:
            kinds, out = (S_GPROC32, S_LPROC32, S_GPROC32_ID, S_LPROC32_ID), []
            for stream, size, _name in self._modules:
                if stream == 0xFFFF or size <= 4:
                    continue
                d, at = self.stream(stream), 4
                while at + 4 <= size:
                    length, kind = struct.unpack_from("<HH", d, at)
                    if kind in kinds:
                        code, _s, _e, ti, off, sec = struct.unpack_from("<5IH", d, at + 16)
                        out.append(Function(self._rva(sec, off), code, _cstr(d, at + 39)[0], ti))
                    at += length + 2
            self._functions = sorted(set(out), key=lambda f: (f.rva, f.name))
            self._starts = [f.rva for f in self._functions]
        return self._functions

    def _read_globals(self) -> None:
        d, at, out, pub = self.stream(self._symbol_stream), 0, [], []
        while at + 4 <= len(d):
            length, kind = struct.unpack_from("<HH", d, at)
            if kind in (S_GDATA32, S_LDATA32, S_PUB32):
                ti, off, sec = struct.unpack_from("<IIH", d, at + 4)
                (pub if kind == S_PUB32 else out).append(Global(self._rva(sec, off), _cstr(d, at + 14)[0], ti))
            at += length + 2
        self._globals = sorted(set(out), key=lambda g: (g.rva, g.name))
        self._publics = sorted(set(pub), key=lambda g: (g.rva, g.name))

    @property
    def globals(self) -> list:
        if self._globals is None:
            self._read_globals()
        return self._globals

    @property
    def publics(self) -> list:
        """Public names, decorated (the only names left in a stripped program database)."""
        if self._publics is None:
            self._read_globals()
        return self._publics

    def find_functions(self, pattern: str) -> list:
        p = pattern if any(c in pattern for c in "*?") else "*%s*" % pattern
        p = p.lower()
        return [f for f in self.functions if fnmatch.fnmatchcase(f.name.lower(), p)]

    def function_at(self, rva: int) -> Function | None:
        fs = self.functions
        i = bisect.bisect_right(self._starts, rva) - 1
        while i >= 0 and rva - fs[i].rva < 0x100000:
            if rva < fs[i].rva + max(fs[i].size, 1):
                while i and fs[i - 1].rva == fs[i].rva:
                    i -= 1
                return fs[i]
            i -= 1
        return None

    # ------------------------------------------------------------------ types
    def _load_types(self) -> None:
        if self._types is not None:
            return
        d = self.stream(2)
        _v, head, first, last, size = struct.unpack_from("<5I", d, 0)
        at, end, starts, named = head, head + size, [], {}
        unpack = struct.Struct("<HH").unpack_from
        kinds = (LF_CLASS, LF_STRUCTURE, LF_UNION, LF_ENUM, LF_INTERFACE)
        while at + 4 <= end:
            length, leaf = unpack(d, at)
            starts.append(at)
            if leaf in kinds and not d[at + 6] & 0x80:          # property bit 7: a forward declaration
                name = self._record_name(d, at, leaf)
                named.setdefault(name, first + len(starts) - 1)
            at += length + 2
        self._types, self._first, self._starts_t, self._named = d, first, starts, named

    @staticmethod
    def _record_name(d, at: int, leaf: int) -> str:
        if leaf == LF_ENUM:
            return _cstr(d, at + 16)[0]
        return _cstr(d, _numeric(d, at + (12 if leaf == LF_UNION else 20))[1])[0]

    def _record(self, index: int):
        self._load_types()
        i = index - self._first
        if not 0 <= i < len(self._starts_t):
            raise PdbError("type 0x%X is not in the file" % index)
        at = self._starts_t[i]
        length, leaf = struct.unpack_from("<HH", self._types, at)
        return leaf, at, at + 2 + length

    @property
    def type_names(self) -> dict:
        """Name -> type index of every structure, union and enum that is defined."""
        self._load_types()
        return self._named

    def type_name(self, index: int) -> str:
        if index in self._names:
            return self._names[index]
        if index < 0x1000:
            base = _SIMPLE.get(index & 0xFF, "type_0x%X" % index)
            return base + ("*" if index & 0xF00 else "")
        self._names[index] = "..."              # a type that refers to itself
        leaf, at, _end = self._record(index)
        d = self._types
        if leaf == LF_POINTER:
            to, attr = struct.unpack_from("<II", d, at + 4)
            name = self.type_name(to) + {1: "&", 4: "&&"}.get(attr >> 5 & 7, "*")
        elif leaf == LF_MODIFIER:
            to, mod = struct.unpack_from("<IH", d, at + 4)
            name = ("const " if mod & 1 else "") + self.type_name(to)
        elif leaf == LF_ARRAY:
            elem, _i = struct.unpack_from("<II", d, at + 4)
            size, _p = _numeric(d, at + 12)
            each = self.type_size(elem)
            name = "%s[%s]" % (self.type_name(elem), size // each if each else "0x%X bytes" % size)
        elif leaf == LF_BITFIELD:
            to, bits, pos = struct.unpack_from("<IBB", d, at + 4)
            name = "%s bits %d..%d" % (self.type_name(to), pos, pos + bits - 1)
        elif leaf in (LF_PROCEDURE, LF_MFUNCTION):
            ret, = struct.unpack_from("<I", d, at + 4)
            args, = struct.unpack_from("<I", d, at + (20 if leaf == LF_MFUNCTION else 12))
            name = "%s(%s)" % (self.type_name(ret), ", ".join(self._arguments(args)))
        elif leaf in (LF_CLASS, LF_STRUCTURE, LF_UNION, LF_ENUM, LF_INTERFACE):
            name = self._record_name(d, at, leaf)
        else:
            name = "type_0x%X" % index
        self._names[index] = name
        return name

    def _arguments(self, index: int) -> list:
        leaf, at, _end = self._record(index)
        if leaf != LF_ARGLIST:
            return []
        n, = struct.unpack_from("<I", self._types, at + 4)
        return [self.type_name(t) for t in struct.unpack_from("<%dI" % n, self._types, at + 8)]

    def type_size(self, index: int) -> int:
        if index < 0x1000:
            if index & 0xF00:
                return 8 if index & 0xF00 == 0x600 else 4
            return {0x10: 1, 0x20: 1, 0x68: 1, 0x69: 1, 0x70: 1, 0x7C: 1, 0x30: 1, 0x11: 2, 0x21: 2, 0x71: 2, 0x72: 2,
                    0x73: 2, 0x7A: 2, 0x13: 8, 0x23: 8, 0x76: 8, 0x77: 8, 0x41: 8, 0x03: 0, 0x00: 0}.get(index, 4)
        leaf, at, _end = self._record(index)
        d = self._types
        if leaf == LF_POINTER:
            return struct.unpack_from("<I", d, at + 8)[0] >> 13 & 0x3F
        if leaf == LF_ARRAY:
            return _numeric(d, at + 12)[0]
        if leaf in (LF_MODIFIER, LF_BITFIELD):
            return self.type_size(struct.unpack_from("<I", d, at + 4)[0])
        if leaf == LF_ENUM:
            return self.type_size(struct.unpack_from("<I", d, at + 8)[0])
        if leaf in (LF_CLASS, LF_STRUCTURE, LF_INTERFACE, LF_UNION):
            if d[at + 6] & 0x80:                # a forward declaration: look at the definition
                i = self._named.get(self._record_name(d, at, leaf))
                return self.type_size(i) if i is not None and i != index else 0
            return _numeric(d, at + (12 if leaf == LF_UNION else 20))[0]
        return 0

    def find_types(self, pattern: str) -> list:
        p = (pattern if any(c in pattern for c in "*?") else "*%s*" % pattern).lower()
        return sorted(n for n in self.type_names if fnmatch.fnmatchcase(n.lower(), p))

    def resolve(self, index: int) -> int:
        """The definition behind a forward declaration, pointer or const."""
        while index >= 0x1000:
            leaf, at, _end = self._record(index)
            if leaf in (LF_POINTER, LF_MODIFIER):
                index, = struct.unpack_from("<I", self._types, at + 4)
            elif leaf in (LF_CLASS, LF_STRUCTURE, LF_UNION, LF_ENUM) and self._types[at + 6] & 0x80:
                found = self._named.get(self._record_name(self._types, at, leaf))
                if found is None:
                    return index
                return found
            else:
                return index
        return index

    def _field_list(self, index: int):
        """(leaf, offset or value, name, type) of every entry, continued lists included."""
        seen = set()
        while index and index not in seen:
            seen.add(index)
            leaf, at, end = self._record(index)
            if leaf != LF_FIELDLIST:
                return
            d, at, index = self._types, at + 4, 0
            while at < end:
                if d[at] >= 0xF0:                               # padding
                    at += max(d[at] & 0xF, 1)
                    continue
                leaf, = struct.unpack_from("<H", d, at)
                if leaf == LF_MEMBER:
                    ti, = struct.unpack_from("<I", d, at + 4)
                    off, p = _numeric(d, at + 8)
                    name, at = _cstr(d, p)
                    yield leaf, off, name, ti
                elif leaf == LF_ENUMERATE:
                    value, p = _numeric(d, at + 4)
                    name, at = _cstr(d, p)
                    yield leaf, value, name, 0
                elif leaf in (LF_STMEMBER, LF_NESTTYPE, LF_METHOD):
                    ti, = struct.unpack_from("<I", d, at + 4)
                    name, at = _cstr(d, at + 8)
                    yield leaf, 0, name, ti
                elif leaf == LF_ONEMETHOD:
                    attr, ti = struct.unpack_from("<HI", d, at + 2)
                    virtual = attr >> 2 & 7 in (4, 6)           # introduces a virtual: its table offset follows
                    off = struct.unpack_from("<I", d, at + 8)[0] if virtual else -1
                    name, at = _cstr(d, at + (12 if virtual else 8))
                    yield leaf, off, name, ti
                elif leaf == LF_BCLASS:
                    ti, = struct.unpack_from("<I", d, at + 4)
                    off, at = _numeric(d, at + 8)
                    yield leaf, off, "", ti
                elif leaf in (LF_VBCLASS, LF_IVBCLASS):
                    ti, = struct.unpack_from("<I", d, at + 4)
                    off, p = _numeric(d, at + 12)
                    _x, at = _numeric(d, p)
                    yield leaf, off, "", ti
                elif leaf == LF_VFUNCTAB:
                    yield leaf, 0, "", struct.unpack_from("<I", d, at + 4)[0]
                    at += 8
                elif leaf == LF_INDEX:
                    index, = struct.unpack_from("<I", d, at + 4)
                    break
                else:
                    raise PdbError("field list entry 0x%X is not known" % leaf)

    def type_index(self, name: str) -> int:
        names = self.type_names
        if name in names:
            return names[name]
        close = [n for n in names if n.split("::")[-1] == name]
        if len(close) == 1:
            return names[close[0]]
        raise PdbError("no structure is called %s%s" % (name, (" (did you mean: %s?)" % ", ".join(sorted(close)[:5]))
                                                         if close else ""))

    def members(self, index: int, inherited: bool = False, base: int = 0) -> list:
        leaf, at, _end = self._record(index)
        if leaf not in (LF_CLASS, LF_STRUCTURE, LF_UNION, LF_INTERFACE):
            return []
        out = []
        for kind, off, name, ti in self._field_list(struct.unpack_from("<I", self._types, at + 8)[0]):
            if kind == LF_MEMBER:
                out.append(Member(base + off, name, ti, "member"))
            elif kind == LF_STMEMBER:
                out.append(Member(0, name, ti, "static"))
            elif kind in (LF_BCLASS, LF_VBCLASS, LF_IVBCLASS):
                out.append(Member(base + off, self.type_name(ti), ti, "base"))
                if inherited and kind == LF_BCLASS:
                    out += self.members(self.resolve(ti), True, base + off)
            elif kind == LF_VFUNCTAB:
                out.append(Member(base, "virtual functions", ti, "vtable"))
        return out

    def virtuals(self, index: int) -> list:
        """(offset in the virtual function table, name) of the virtual functions a class introduces."""
        _leaf, at, _end = self._record(index)
        out = []
        for kind, off, name, ti in self._field_list(struct.unpack_from("<I", self._types, at + 8)[0]):
            if kind == LF_ONEMETHOD and off >= 0:
                out.append((off, name))
            elif kind == LF_METHOD:                             # overloads: one list of (attributes, type, offset)
                leaf, p, end = self._record(ti)
                p += 4
                while leaf == LF_METHODLIST and p + 8 <= end:
                    attr, = struct.unpack_from("<H", self._types, p)
                    p += 8
                    if attr >> 2 & 7 in (4, 6):
                        out.append((struct.unpack_from("<I", self._types, p)[0], name))
                        p += 4
        return sorted(out)

    def enum_values(self, index: int) -> list:
        leaf, at, _end = self._record(index)
        if leaf != LF_ENUM:
            return []
        return [(v, n) for k, v, n, _t in self._field_list(struct.unpack_from("<I", self._types, at + 12)[0])
                if k == LF_ENUMERATE]

    def format_type(self, index: int, inherited: bool = False) -> str:
        values = self.enum_values(index)
        if values:
            return "enum %s\n" % self.type_name(index) + "\n".join("  %-6d %s" % v for v in values)
        lines = ["%s  // size 0x%X" % (self.type_name(index), self.type_size(index))]
        for m in self.members(index, inherited):
            where = "static" if m.kind == "static" else "+0x%X" % m.offset
            text = {"base": "base " + m.name, "vtable": m.name}.get(m.kind) or \
                "%s %s" % (self.type_name(m.type_index), m.name)
            lines.append("  %-8s %s" % (where, text))
        return "\n".join(lines)

    # ------------------------------------------------------------------ the pair
    def matches(self, exe: bytes) -> bool:
        """True when the executable's debug directory names this file's GUID and age."""
        pe, = struct.unpack_from("<I", exe, 0x3C)
        opt = pe + 24
        sections, opt_size = struct.unpack_from("<H", exe, pe + 6)[0], struct.unpack_from("<H", exe, pe + 20)[0]
        wide = struct.unpack_from("<H", exe, opt)[0] == 0x20B
        rva, size = struct.unpack_from("<II", exe, opt + (112 if wide else 96) + 8 * 6)
        for i in range(sections):
            vsize, va, raw_size, raw = struct.unpack_from("<4I", exe, opt + opt_size + 40 * i + 8)
            if va <= rva < va + max(vsize, raw_size):
                for at in range(rva - va + raw, rva - va + raw + size, 28):
                    kind, length, _rva, pointer = struct.unpack_from("<4I", exe, at + 12)
                    if kind == 2 and exe[pointer:pointer + 4] == b"RSDS":
                        return exe[pointer + 4:pointer + 20] == self.guid and \
                            struct.unpack_from("<I", exe, pointer + 20)[0] == self.dbi_age
        return False


# ====================================================================== command line
def open_for(exe: str, pdb: str | None = None) -> Pdb:
    path = pdb or os.path.splitext(exe)[0] + ".pdb"
    if not os.path.isfile(path):
        raise PdbError("there is no %s" % path)
    p = Pdb.from_file(path)
    with open(exe, "rb") as f:
        if not p.matches(f.read()):
            raise PdbError("%s belongs to another build of %s" % (os.path.basename(path), os.path.basename(exe)))
    return p


def cmd_pdb(args: argparse.Namespace) -> int:
    try:
        p = open_for(args.exe, args.pdb)
        _print(p, args)
    except (PdbError, OSError, ValueError, struct.error) as e:
        raise ParadoxError(str(e)) from None
    return 0


def _print(p: Pdb, args: argparse.Namespace) -> None:
    if args.what == "info":
        print("functions : %d\nglobals   : %d\ntypes     : %d" % (len(p.functions), len(p.globals), len(p.type_names)))
    elif args.what == "funcs":
        for f in p.find_functions(args.name)[:args.limit]:
            print("0x%-9X %6d  %s" % (f.rva, f.size, f.name))
    elif args.what == "globals":
        pattern = (args.name if "*" in args.name else "*%s*" % args.name).lower()
        for g in [g for g in p.globals if fnmatch.fnmatchcase(g.name.lower(), pattern)][:args.limit]:
            print("0x%-9X %s  %s" % (g.rva, g.name, p.type_name(g.type_index)))
    elif args.what == "types":
        print("\n".join(p.find_types(args.name)[:args.limit]))
    elif args.what == "type":
        print(p.format_type(p.type_index(args.name), args.inherited))
    else:
        rva = int(args.name, 0)
        f = p.function_at(rva)
        print("%s + 0x%X" % (f.name, rva - f.rva) if f else "no function there")


def register_commands(subparsers) -> None:
    p = subparsers.add_parser("pdb", help="debug information (.pdb) next to an exe: functions, globals and structure layouts")
    what = p.add_subparsers(dest="what", required=True, metavar="<what>")
    for name, text, arg in (("info", "what the file holds", None), ("funcs", "functions by name, * and ? allowed", "name"),
                            ("globals", "global variables by name", "name"), ("types", "structures by name", "name"),
                            ("type", "the members of one structure, or the values of an enum", "name"),
                            ("at", "which function an RVA belongs to", "name")):
        c = what.add_parser(name, help=text)
        if arg:
            c.add_argument(arg, metavar="RVA" if name == "at" else "NAME")
        c.add_argument("--exe", required=True, help="the game's executable")
        c.add_argument("--pdb", help="the .pdb (default: next to the executable, same name)")
        c.add_argument("--limit", type=int, default=200)
        c.add_argument("--inherited", action="store_true", help="also list the members of the base classes")
        c.set_defaults(func=cmd_pdb)
