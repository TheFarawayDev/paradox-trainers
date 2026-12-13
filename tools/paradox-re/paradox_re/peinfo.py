"""Static, read-only facts about a PE file on disk: header, sections, imports, version resource,
debug (PDB) path, .NET header, MSVC RTTI class names and strings of interest.

Unlike pe.PEImage (x64 images mapped for signature work), this reader accepts PE32 and PE32+ and
never loads the whole file: it memory-maps it read only and looks only at the parts it needs, so
it is quick on multi-GB game executables. Stdlib only.

    info = PEInfo.load(r"C:/.../Game.exe")
    info.machine_name, info.bits, info.timestamp, info.sections, info.imports, info.version
    rtti_classes(info)                       # ['CPlayer', 'game::Inventory', ...]
    strings_of_interest(info, limit=300)     # identifiers that look like cheat targets
"""
from __future__ import annotations

import mmap
import os
import re
import struct
from dataclasses import dataclass, field

from .util import ParadoxError

MACHINES = {0x14C: "x86", 0x8664: "x64", 0xAA64: "arm64", 0x1C4: "arm", 0x200: "ia64"}
SUBSYSTEMS = {1: "native", 2: "windows gui", 3: "windows console", 9: "windows ce gui", 10: "efi application"}

DIR_EXPORT, DIR_IMPORT, DIR_RESOURCE, DIR_DEBUG, DIR_DELAY_IMPORT, DIR_COM = 0, 1, 2, 6, 13, 14
RT_VERSION = 16


class PEInfoError(ParadoxError):
    pass


@dataclass(frozen=True)
class SectionInfo:
    name: str
    va: int
    vsize: int
    raw_ptr: int
    rsize: int
    chars: int

    @property
    def flags(self) -> str:
        return (("r" if self.chars & 0x40000000 else "-") + ("w" if self.chars & 0x80000000 else "-")
                + ("x" if self.chars & 0x20000000 else "-"))

    @property
    def executable(self) -> bool:
        return bool(self.chars & 0x20000000)


@dataclass
class PEInfo:
    path: str
    size: int
    machine: int
    timestamp: int
    characteristics: int
    magic: int
    image_base: int
    entry_rva: int
    size_of_image: int
    size_of_headers: int
    subsystem: int
    dll_characteristics: int
    directories: list
    sections: list
    imports: dict = field(default_factory=dict)          # dll name (as written) -> [function names]
    delay_imports: dict = field(default_factory=dict)
    exports: int = 0
    version: dict = field(default_factory=dict)          # StringFileInfo keys (CompanyName, ...)
    fixed_version: dict = field(default_factory=dict)    # file_version / product_version from VS_FIXEDFILEINFO
    pdb: str | None = None
    clr: tuple | None = None                             # (metadata rva, metadata size) of a .NET image
    _mm: object = None

    # -------------------------------------------------------------- construction
    @classmethod
    def load(cls, path: str, *, keep_open: bool = True) -> "PEInfo":
        if not os.path.isfile(path):
            raise PEInfoError("file not found: %s" % path)
        size = os.path.getsize(path)
        if size < 0x40:
            raise PEInfoError("%s: not a PE file (too small)" % path)
        with open(path, "rb") as f:
            mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        try:
            info = cls._parse(mm, os.path.abspath(path), size)
        except (struct.error, IndexError, ValueError) as e:
            mm.close()
            raise PEInfoError("%s: damaged PE file (%s)" % (path, e)) from None
        except Exception:
            mm.close()
            raise
        if keep_open:
            info._mm = mm
        else:
            mm.close()
        return info

    def close(self) -> None:
        if self._mm is not None:
            try:
                self._mm.close()
            except BufferError:          # a view is still alive; the GC closes the map later
                pass
            self._mm = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    @property
    def data(self):
        """The memory-mapped file (read only). Raises once closed."""
        if self._mm is None:
            raise PEInfoError("%s is closed" % self.path)
        return self._mm

    @classmethod
    def _parse(cls, b, path: str, size: int) -> "PEInfo":
        if b[:2] != b"MZ":
            raise PEInfoError("%s: not a PE file (no MZ header)" % path)
        e_lfanew = struct.unpack_from("<I", b, 0x3C)[0]
        if e_lfanew + 24 > size or b[e_lfanew:e_lfanew + 4] != b"PE\0\0":
            raise PEInfoError("%s: bad PE signature" % path)
        fh = e_lfanew + 4
        machine, nsec, timestamp, _s, _n, opt_size, chars = struct.unpack_from("<HHIIIHH", b, fh)
        opt = fh + 20
        magic = struct.unpack_from("<H", b, opt)[0]
        if magic == 0x20B:
            image_base = struct.unpack_from("<Q", b, opt + 24)[0]
            dd = opt + 112
        elif magic == 0x10B:
            image_base = struct.unpack_from("<I", b, opt + 28)[0]
            dd = opt + 96
        else:
            raise PEInfoError("%s: unknown optional header magic 0x%X" % (path, magic))
        entry = struct.unpack_from("<I", b, opt + 16)[0]
        size_of_image, size_of_headers = struct.unpack_from("<II", b, opt + 56)
        subsystem, dllchars = struct.unpack_from("<HH", b, opt + 68)
        ndirs = struct.unpack_from("<I", b, dd - 4)[0]
        dirs = []
        for i in range(min(ndirs, 16)):
            dirs.append(struct.unpack_from("<II", b, dd + 8 * i))
        while len(dirs) < 16:
            dirs.append((0, 0))
        secs = []
        so = opt + opt_size
        for i in range(min(nsec, 96)):
            o = so + 40 * i
            name = bytes(b[o:o + 8]).rstrip(b"\0").decode("latin-1")
            vsize, va, rsize, rptr = struct.unpack_from("<IIII", b, o + 8)
            schars = struct.unpack_from("<I", b, o + 36)[0]
            secs.append(SectionInfo(name, va, vsize, rptr, rsize, schars))
        info = cls(path=path, size=size, machine=machine, timestamp=timestamp, characteristics=chars,
                   magic=magic, image_base=image_base, entry_rva=entry, size_of_image=size_of_image,
                   size_of_headers=size_of_headers, subsystem=subsystem, dll_characteristics=dllchars,
                   directories=dirs, sections=secs)
        info._mm = b
        for part in (info._parse_imports, info._parse_delay_imports, info._parse_exports,
                     info._parse_version, info._parse_debug, info._parse_clr):
            try:
                part()
            except (struct.error, IndexError, ValueError, PEInfoError, UnicodeDecodeError):
                pass                       # a damaged optional part must not hide the rest
        info._mm = None
        return info

    # -------------------------------------------------------------- basics
    @property
    def bits(self) -> int:
        return 64 if self.magic == 0x20B else 32

    @property
    def machine_name(self) -> str:
        return MACHINES.get(self.machine, "0x%X" % self.machine)

    @property
    def subsystem_name(self) -> str:
        return SUBSYSTEMS.get(self.subsystem, str(self.subsystem))

    @property
    def is_dll(self) -> bool:
        return bool(self.characteristics & 0x2000)

    @property
    def is_dotnet(self) -> bool:
        return self.clr is not None

    def rva_to_offset(self, rva: int) -> int | None:
        if 0 <= rva < self.size_of_headers:
            return rva
        for s in self.sections:
            if s.va <= rva < s.va + max(s.vsize, s.rsize):
                if rva - s.va >= s.rsize:
                    return None
                return s.raw_ptr + (rva - s.va)
        return None

    def read_rva(self, rva: int, n: int) -> bytes:
        off = self.rva_to_offset(rva)
        if off is None or off + n > self.size:
            raise PEInfoError("RVA 0x%X (%d bytes) is not in the file" % (rva, n))
        return bytes(self.data[off:off + n])

    def cstring(self, rva: int, limit: int = 512) -> str:
        off = self.rva_to_offset(rva)
        if off is None:
            raise PEInfoError("RVA 0x%X is not in the file" % rva)
        end = self.data.find(b"\0", off, min(off + limit, self.size))
        if end < 0:
            end = min(off + limit, self.size)
        return bytes(self.data[off:end]).decode("latin-1")

    def section_data(self, sec: SectionInfo) -> memoryview:
        lo = min(sec.raw_ptr, self.size)
        hi = min(sec.raw_ptr + sec.rsize, self.size)
        return memoryview(self.data)[lo:hi]

    # -------------------------------------------------------------- directories
    def _thunks(self, rva: int, limit: int = 4096) -> list[str]:
        out = []
        width = 8 if self.bits == 64 else 4
        flag = 1 << (width * 8 - 1)
        for i in range(limit):
            raw = self.read_rva(rva + i * width, width)
            v = int.from_bytes(raw, "little")
            if v == 0:
                break
            if v & flag:
                out.append("#%d" % (v & 0xFFFF))
            else:
                try:
                    out.append(self.cstring((v & 0x7FFFFFFF) + 2, 256))
                except PEInfoError:
                    out.append("?")
        return out

    def _parse_imports(self) -> None:
        rva, size = self.directories[DIR_IMPORT]
        if not rva:
            return
        for i in range(1024):
            desc = self.read_rva(rva + 20 * i, 20)
            oft, _ts, _fc, name_rva, ft = struct.unpack("<IIIII", desc)
            if not name_rva and not ft:
                break
            dll = self.cstring(name_rva, 256)
            try:
                funcs = self._thunks(oft or ft)
            except PEInfoError:
                funcs = []
            self.imports.setdefault(dll, []).extend(funcs)

    def _parse_delay_imports(self) -> None:
        rva, _size = self.directories[DIR_DELAY_IMPORT]
        if not rva:
            return
        for i in range(512):
            desc = self.read_rva(rva + 32 * i, 32)
            attrs, name_rva, _hmod, _iat, int_rva = struct.unpack_from("<IIIII", desc)
            if not name_rva:
                break
            adj = 0 if attrs & 1 else self.image_base       # old style: VAs instead of RVAs
            dll = self.cstring(name_rva - adj, 256)
            try:
                funcs = self._thunks(int_rva - adj) if int_rva else []
            except PEInfoError:
                funcs = []
            self.delay_imports.setdefault(dll, []).extend(funcs)

    def _parse_exports(self) -> None:
        rva, _size = self.directories[DIR_EXPORT]
        if rva:
            self.exports = struct.unpack("<I", self.read_rva(rva + 24, 4))[0]

    def _parse_debug(self) -> None:
        rva, size = self.directories[DIR_DEBUG]
        if not rva:
            return
        for i in range(min(size // 28, 16)):
            d = self.read_rva(rva + 28 * i, 28)
            typ, dsize, _addr, ptr = struct.unpack_from("<IIII", d, 12)
            if typ == 2 and dsize >= 24 and ptr + dsize <= self.size:
                raw = bytes(self.data[ptr:ptr + min(dsize, 1024)])
                if raw[:4] == b"RSDS":
                    self.pdb = raw[24:].split(b"\0", 1)[0].decode("utf-8", "replace")
                    return

    def _parse_clr(self) -> None:
        rva, size = self.directories[DIR_COM]
        if not rva or size < 16:
            return
        hdr = self.read_rva(rva, 16)
        md_rva, md_size = struct.unpack_from("<II", hdr, 8)
        if md_rva and md_size:
            self.clr = (md_rva, md_size)

    # -------------------------------------------------------------- version resource
    def _res_dir(self, base: int, off: int) -> list[tuple[int | str, int, bool]]:
        hdr = self.read_rva(base + off, 16)
        n_named, n_id = struct.unpack_from("<HH", hdr, 12)
        out = []
        for i in range(min(n_named + n_id, 256)):
            name, target = struct.unpack("<II", self.read_rva(base + off + 16 + 8 * i, 8))
            if name & 0x80000000:
                ln = struct.unpack("<H", self.read_rva(base + (name & 0x7FFFFFFF), 2))[0]
                key: int | str = self.read_rva(base + (name & 0x7FFFFFFF) + 2, 2 * ln).decode("utf-16-le", "replace")
            else:
                key = name
            out.append((key, target & 0x7FFFFFFF, bool(target & 0x80000000)))
        return out

    def _parse_version(self) -> None:
        base, _size = self.directories[DIR_RESOURCE]
        if not base:
            return
        for key, off, is_dir in self._res_dir(base, 0):
            if key != RT_VERSION or not is_dir:
                continue
            for _k2, off2, d2 in self._res_dir(base, off):
                if not d2:
                    continue
                for _k3, off3, d3 in self._res_dir(base, off2):
                    if d3:
                        continue
                    data_rva, data_size = struct.unpack("<II", self.read_rva(base + off3, 8))
                    blob = self.read_rva(data_rva, min(data_size, 65536))
                    self.fixed_version, self.version = parse_version_info(blob)
                    return

    # -------------------------------------------------------------- convenience
    def all_imports(self) -> list[str]:
        """Imported dll names (normal and delay-load), lower case, sorted."""
        return sorted({d.lower() for d in list(self.imports) + list(self.delay_imports)})

    def version_string(self) -> str:
        """FileVersion text, else ProductVersion, else the fixed file version, else ''."""
        for k in ("FileVersion", "ProductVersion"):
            v = self.version.get(k)
            if v and v.strip():
                return v.strip()
        return self.fixed_version.get("file_version", "")


def _align4(n: int) -> int:
    return (n + 3) & ~3


def _vs_node(blob: bytes, off: int):
    """(length, value_length, type, key, value_offset, children_offset, end) of one VS_ node."""
    length, vlen, typ = struct.unpack_from("<HHH", blob, off)
    k = off + 6
    end_key = k
    while end_key + 1 < len(blob) and blob[end_key:end_key + 2] != b"\0\0":
        end_key += 2
    key = blob[k:end_key].decode("utf-16-le", "replace")
    voff = _align4(end_key + 2)
    vbytes = vlen * 2 if typ == 1 else vlen
    coff = _align4(voff + vbytes)
    return length, vlen, typ, key, voff, coff, off + length


def parse_version_info(blob: bytes) -> tuple[dict, dict]:
    """(fixed, strings) from a VS_VERSIONINFO resource. fixed: file_version, product_version
    ('1.2.3.4'); strings: the first StringTable (CompanyName, FileVersion, ProductName, ...)."""
    fixed, strings = {}, {}
    if len(blob) < 6:
        return fixed, strings
    length, vlen, _typ, key, voff, coff, end = _vs_node(blob, 0)
    if key != "VS_VERSION_INFO":
        return fixed, strings
    if vlen >= 52 and voff + 52 <= len(blob):
        sig = struct.unpack_from("<I", blob, voff)[0]
        if sig == 0xFEEF04BD:
            fms, fls, pms, pls = struct.unpack_from("<IIII", blob, voff + 8)
            fixed["file_version"] = "%d.%d.%d.%d" % (fms >> 16, fms & 0xFFFF, fls >> 16, fls & 0xFFFF)
            fixed["product_version"] = "%d.%d.%d.%d" % (pms >> 16, pms & 0xFFFF, pls >> 16, pls & 0xFFFF)
    end = min(end, len(blob))
    o = coff
    while o + 6 < end:
        clen, _cv, _ct, ckey, _cvo, ccoff, cend = _vs_node(blob, o)
        if clen == 0:
            break
        if ckey == "StringFileInfo":
            t = ccoff
            while t + 6 < min(cend, end):
                tlen, _tv, _tt, _tkey, _tvo, tcoff, tend = _vs_node(blob, t)
                if tlen == 0:
                    break
                s = tcoff
                while s + 6 < min(tend, end):
                    slen, svlen, _st, skey, svo, _sc, send = _vs_node(blob, s)
                    if slen == 0:
                        break
                    val = blob[svo:svo + svlen * 2].decode("utf-16-le", "replace").rstrip("\0")
                    strings.setdefault(skey, val)
                    s = _align4(send)
                if strings:
                    return fixed, strings
                t = _align4(tend)
        o = _align4(cend)
    return fixed, strings


# ================================================================== strings
_RTTI = re.compile(rb"\.\?A[VUT]([A-Za-z0-9_@$?<>]{1,200}?)@@")


def demangle_rtti(raw: str) -> str | None:
    """'CPlayer@game' -> 'game::CPlayer'. Templates and other complex names return None."""
    if "?" in raw or "$" in raw:
        return None
    parts = [p for p in raw.split("@") if p]
    if not parts:
        return None
    return "::".join(reversed(parts))


def _data_sections(info: PEInfo):
    secs = [s for s in info.sections if not s.executable and s.rsize]
    return secs or [s for s in info.sections if s.rsize]


def rtti_classes(info: PEInfo, limit: int = 5000) -> list[str]:
    """Class names from MSVC RTTI type descriptors ('.?AVCPlayer@@'), sorted, without templates
    and std:: internals. C++ games keep these even in release builds."""
    out = set()
    for sec in _data_sections(info):
        for m in _RTTI.finditer(info.section_data(sec)):
            name = demangle_rtti(m.group(1).decode("latin-1"))
            if not name or name.startswith(("std::", "Concurrency::", "boost::")) or name.startswith("<"):
                continue
            out.add(name)
            if len(out) >= limit * 4:
                break
    return sorted(out, key=str.lower)[:limit]


# Words that make a name a likely cheat target (also used by the Unity metadata reader).
CHEAT_WORDS = {
    "health": 10, "hp": 8, "hitpoint": 9, "life": 6, "lives": 8, "money": 10, "cash": 10, "gold": 10,
    "coin": 9, "credit": 8, "currency": 9, "funds": 9, "treasury": 10, "gem": 7, "diamond": 6,
    "ammo": 10, "bullet": 7, "clip": 4, "magazine": 5, "grenade": 6, "stamina": 9, "energy": 7,
    "mana": 9, "mp": 4, "shield": 7, "armor": 7, "armour": 7, "xp": 8, "exp": 6, "experience": 9,
    "level": 5, "skillpoint": 8, "perk": 5, "score": 8, "cooldown": 8, "speed": 6, "damage": 6,
    "durability": 7, "hunger": 7, "thirst": 7, "food": 5, "water": 4, "oxygen": 7, "fuel": 7,
    "resource": 6, "wood": 4, "stone": 4, "iron": 4, "ore": 3, "supply": 5, "population": 7,
    "reputation": 6, "karma": 6, "point": 3, "token": 5, "key": 2, "inventory": 5, "item": 3,
    "count": 2, "amount": 3, "timer": 4, "time": 2, "jump": 4, "strength": 5, "wanted": 5,
}
_STR_WORDS = sorted((w for w in CHEAT_WORDS if len(w) >= 4), key=len, reverse=True)
_ASCII_KW = re.compile(b"(?i)(?:" + b"|".join(w.encode() for w in _STR_WORDS) + b")")
_IDENT = re.compile(r"^(?:m_|_)?[A-Za-z][A-Za-z0-9_]*(?:(?:::|\.)[A-Za-z_][A-Za-z0-9_]*)*$")
_ID_CHARS = frozenset(b"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_:.")


def score_name(name: str) -> int:
    """How much a (field or class) name looks like a cheat target: sum of the CHEAT_WORDS weights of
    its words (CamelCase, snake_case and m_ prefixes are split)."""
    words = name_words(name)
    s = 0
    for w in words:
        if w in CHEAT_WORDS:
            s += CHEAT_WORDS[w]
        else:
            for k, v in CHEAT_WORDS.items():
                if len(k) >= 4 and w.startswith(k):
                    s += v - 1
                    break
    return s


def name_words(name: str) -> list[str]:
    n = re.sub(r"^(m_|_+|<)", "", name)
    n = re.sub(r">k__BackingField$", "", n)
    parts = re.findall(r"[A-Z]+(?=[A-Z][a-z]|\d|\b|_|$)|[A-Z]?[a-z]+|[A-Z]+|\d+", n)
    return [p.lower() for p in parts if p]


def _expand(buf, start: int, end: int, step: int) -> tuple[int, int]:
    """Grow [start, end) over identifier characters (step 1 for ASCII, 2 for UTF-16LE)."""
    lo, hi = start, end
    n = len(buf)
    for _ in range(64):
        if lo - step < 0 or buf[lo - step] not in _ID_CHARS or (step == 2 and buf[lo - 1] != 0):
            break
        lo -= step
    for _ in range(64):
        if hi + step > n or buf[hi] not in _ID_CHARS or (step == 2 and hi + 1 < n and buf[hi + 1] != 0):
            break
        hi += step
    return lo, hi


def strings_of_interest(info: PEInfo, limit: int = 300, max_scan: int = 512 << 20) -> list[tuple[str, int]]:
    """Identifier-like strings (class / field / variable names) in the data sections that contain
    a cheat word, ranked by score_name. Returns [(text, score)], best first. ASCII only, and
    scanning stops after max_scan bytes of section data."""
    found: dict[str, int] = {}
    skip = {f for funcs in list(info.imports.values()) + list(info.delay_imports.values()) for f in funcs}
    skip.update(info.imports)
    skip.update(info.delay_imports)
    scanned = 0
    for sec in _data_sections(info):
        if scanned >= max_scan:
            break
        buf = info.section_data(sec)
        if len(buf) > max_scan - scanned:
            buf = buf[:max_scan - scanned]
        scanned += len(buf)
        raw = bytes(buf) if len(buf) < (64 << 20) else buf
        for m in _ASCII_KW.finditer(raw):
            lo, hi = _expand(raw, m.start(), m.end(), 1)
            # a real string: NUL before and after (C strings, names tables)
            if lo == 0 or raw[lo - 1] != 0 or hi >= len(raw) or raw[hi] != 0:
                continue
            text = bytes(raw[lo:hi]).decode("latin-1")
            if not (4 <= len(text) <= 64) or not _IDENT.match(text) or text in found or text in skip:
                continue
            if text.isupper() and len(text) > 12:
                continue
            sc = score_name(text)
            if sc <= 0:
                continue
            if any(c.isupper() for c in text[1:]) or "_" in text or "::" in text:
                sc += 2            # CamelCase / snake_case / qualified: looks like code
            found[text] = sc
            if len(found) >= limit * 20:
                break
    return sorted(found.items(), key=lambda kv: (-kv[1], kv[0].lower()))[:limit]


__all__ = ["CHEAT_WORDS", "MACHINES", "PEInfo", "PEInfoError", "SectionInfo", "demangle_rtti", "name_words",
           "parse_version_info", "rtti_classes", "score_name", "strings_of_interest"]
