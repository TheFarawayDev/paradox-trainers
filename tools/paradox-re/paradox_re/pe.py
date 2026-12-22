"""PE image mapping (x64 and 32-bit x86) for static analysis.

PEImage holds the executable laid out as the loader maps it (every section at its RVA, .bss zero
filled), so every address handled here is an RVA. It can be built from a file on disk or read out of a
running process (Process + Module), which makes the same analysis code work on both.

    img = PEImage.from_file(r"C:/.../Game.exe")
    begin, end = img.text()                # range signatures are searched in (the module's code)
    img.read(rva, 16); img.i32(rva); img.function_of(rva)

The header parser is self-contained (no pefile needed); it supports x64 (PE32+)
and 32-bit x86 (PE32) images; PEImage.bits says which. A 32-bit image has no function table.
"""
from __future__ import annotations

import bisect
import os
import struct
from dataclasses import dataclass

from .util import ParadoxError

IMAGE_SCN_CNT_CODE = 0x00000020
IMAGE_SCN_MEM_EXECUTE = 0x20000000
IMAGE_SCN_MEM_READ = 0x40000000
IMAGE_SCN_MEM_WRITE = 0x80000000

DIR_EXPORT = 0
DIR_IMPORT = 1
DIR_EXCEPTION = 3
DIR_BASERELOC = 5


class PEError(ParadoxError):
    pass


@dataclass(frozen=True)
class Section:
    name: str
    va: int          # RVA of the section start
    vsize: int       # VirtualSize
    raw_ptr: int     # PointerToRawData (file offset)
    rsize: int       # SizeOfRawData
    chars: int       # Characteristics

    @property
    def end(self) -> int:
        """End RVA (max of virtual and raw size, as the loader maps it)."""
        return self.va + max(self.vsize, self.rsize)

    @property
    def executable(self) -> bool:
        return bool(self.chars & IMAGE_SCN_MEM_EXECUTE)

    @property
    def writable(self) -> bool:
        return bool(self.chars & IMAGE_SCN_MEM_WRITE)

    @property
    def is_code(self) -> bool:
        return bool(self.chars & IMAGE_SCN_CNT_CODE)

    def contains(self, rva: int) -> bool:
        return self.va <= rva < self.end


@dataclass(frozen=True)
class DataDirectory:
    rva: int
    size: int


class PEImage:
    """A mapped PE image (x64 or 32-bit x86: bits = 64 or 32). Construct with from_file / from_process / from_mapped."""

    def __init__(self, img: bytes, path: str = "", load_base: int = 0, file_size: int = 0):
        self.img = bytes(img)
        self.path = path
        self.load_base = load_base      # actual base when read from a process, else 0
        self.file_size = file_size
        self._parse_headers()
        self._funcs: list[tuple[int, int]] | None = None
        self._starts: list[int] | None = None

    # -------------------------------------------------------------- construction
    @classmethod
    def from_file(cls, path: str) -> "PEImage":
        if not os.path.isfile(path):
            raise PEError("file not found: %s" % path)
        with open(path, "rb") as f:
            raw = f.read()
        return cls(map_file_bytes(raw), os.path.abspath(path), 0, len(raw))

    @classmethod
    def from_mapped(cls, img: bytes, path: str = "", load_base: int = 0) -> "PEImage":
        """From bytes already in memory layout (e.g. a dump of a loaded module)."""
        return cls(img, path, load_base)

    @classmethod
    def from_process(cls, proc, module) -> "PEImage":
        """Read a loaded module out of a running process (paradox_re.process.Process / Module).
        Unreadable pages are zero filled."""
        img = bytearray(module.size)
        for r in proc.regions(module.base, module.end):
            data = proc.try_read(r.base, r.size)
            if data is not None:
                off = r.base - module.base
                img[off:off + len(data)] = data
        return cls(bytes(img), module.path, module.base)

    # -------------------------------------------------------------- headers
    def _parse_headers(self) -> None:
        b = self.img
        if len(b) < 0x40 or b[:2] != b"MZ":
            raise PEError("%s: not a PE file (no MZ header)" % (self.path or "image"))
        e_lfanew = struct.unpack_from("<I", b, 0x3C)[0]
        if e_lfanew + 24 > len(b) or b[e_lfanew:e_lfanew + 4] != b"PE\0\0":
            raise PEError("%s: bad PE signature" % (self.path or "image"))
        fh = e_lfanew + 4
        machine, nsec, timestamp, _symptr, _nsym, opt_size, chars = struct.unpack_from("<HHIIIHH", b, fh)
        self.bits = {0x8664: 64, 0x14C: 32}.get(machine, 0)
        if not self.bits:
            raise PEError("%s: not an x64 or x86 image (machine 0x%X)" % (self.path or "image", machine))
        opt = fh + 20
        magic = struct.unpack_from("<H", b, opt)[0]
        if magic != (0x20B if self.bits == 64 else 0x10B):
            raise PEError("%s: the optional header does not fit the machine (magic 0x%X)" % (self.path or "image", magic))
        self.machine = machine
        self.timestamp = timestamp
        self.characteristics = chars
        self.entry_rva = struct.unpack_from("<I", b, opt + 16)[0]
        wide = self.bits == 64
        self.image_base = struct.unpack_from("<Q", b, opt + 24)[0] if wide else struct.unpack_from("<I", b, opt + 28)[0]
        dirs = opt + (112 if wide else 96)
        self.section_alignment, self.file_alignment = struct.unpack_from("<II", b, opt + 32)
        self.size_of_image, self.size_of_headers = struct.unpack_from("<II", b, opt + 56)
        self.checksum = struct.unpack_from("<I", b, opt + 64)[0]
        ndirs = struct.unpack_from("<I", b, dirs - 4)[0]
        self.directories = []
        for i in range(min(ndirs, 16)):
            rva, size = struct.unpack_from("<II", b, dirs + 8 * i)
            self.directories.append(DataDirectory(rva, size))
        self.sections = []
        sec = opt + opt_size
        for i in range(nsec):
            o = sec + 40 * i
            name = b[o:o + 8].rstrip(b"\0").decode("latin-1")
            vsize, va, rsize, rptr = struct.unpack_from("<IIII", b, o + 8)
            schars = struct.unpack_from("<I", b, o + 36)[0]
            self.sections.append(Section(name, va, vsize, rptr, rsize, schars))
        if len(self.img) < self.size_of_image:
            self.img = self.img + b"\0" * (self.size_of_image - len(self.img))

    @property
    def base(self) -> int:
        """Load base when read from a process, else the preferred ImageBase from the header."""
        return self.load_base or self.image_base

    def directory(self, index: int) -> DataDirectory:
        return self.directories[index] if index < len(self.directories) else DataDirectory(0, 0)

    # -------------------------------------------------------------- sections
    def section_of(self, rva: int) -> Section | None:
        for s in self.sections:
            if s.contains(rva):
                return s
        return None

    def section(self, name: str) -> Section | None:
        for s in self.sections:
            if s.name == name:
                return s
        return None

    def section_name(self, rva: int) -> str:
        s = self.section_of(rva)
        return s.name if s else ("headers" if 0 <= rva < self.size_of_headers else "?")

    def code_ranges(self) -> list[tuple[int, int]]:
        """(begin, end) RVAs of every executable section."""
        return [(s.va, s.va + (s.vsize or s.rsize)) for s in self.sections if s.executable]

    def text(self) -> tuple[int, int]:
        """(begin, end) RVAs of the range signatures are searched in: the section named exactly
        '.text', else the first code section, together with the code sections that follow it without
        a gap. A Unity IL2CPP game's GameAssembly.dll keeps the game's own code in such a section
        ('il2cpp', right behind '.text'). ModuleImage::parseHeaders of the engine does the same."""
        sec = self.section(".text") or next((s for s in self.sections if s.is_code), None)
        if sec is None:
            raise PEError("%s has no code section" % (self.path or "image"))
        end = sec.va + (sec.vsize or sec.rsize)
        align = max(self.section_alignment, 1)
        grew = True
        while grew:
            grew = False
            nxt = (end + align - 1) // align * align
            for s in self.sections:
                if s.is_code and s.va == nxt and (s.vsize or s.rsize):
                    end = s.va + (s.vsize or s.rsize)
                    grew = True
                    break
        return sec.va, min(end, self.size_of_image)

    def rva_to_offset(self, rva: int) -> int | None:
        """File offset of an RVA, or None if it has no file backing (e.g. .bss)."""
        if 0 <= rva < self.size_of_headers:
            return rva
        s = self.section_of(rva)
        if s is None or rva - s.va >= s.rsize:
            return None
        return s.raw_ptr + (rva - s.va)

    def offset_to_rva(self, offset: int) -> int | None:
        if 0 <= offset < self.size_of_headers:
            return offset
        for s in self.sections:
            if s.raw_ptr <= offset < s.raw_ptr + s.rsize:
                return s.va + (offset - s.raw_ptr)
        return None

    def va_to_rva(self, va: int) -> int:
        return va - self.base

    def rva_to_va(self, rva: int) -> int:
        return rva + self.base

    def is_static(self, rva: int, n: int) -> bool:
        """True if [rva, rva+n) is read-only, file-backed data (known on disk, never changes)."""
        s = self.section_of(rva)
        return bool(s and not s.writable and rva + n <= s.va + s.rsize)

    def in_image(self, rva: int, n: int = 1) -> bool:
        return 0 <= rva and rva + n <= self.size_of_image

    # -------------------------------------------------------------- reads
    def read(self, rva: int, n: int) -> bytes:
        if not self.in_image(rva, n):
            raise PEError("read of %d bytes at RVA 0x%X is outside the image" % (n, rva))
        return self.img[rva:rva + n]

    def u8(self, rva: int) -> int:
        return self.read(rva, 1)[0]

    def i32(self, rva: int) -> int:
        return struct.unpack("<i", self.read(rva, 4))[0]

    def u32(self, rva: int) -> int:
        return struct.unpack("<I", self.read(rva, 4))[0]

    def u64(self, rva: int) -> int:
        return struct.unpack("<Q", self.read(rva, 8))[0]

    # -------------------------------------------------------------- functions (.pdata)
    def functions(self) -> list[tuple[int, int]]:
        """Sorted unique (begin, end) RVAs from the exception directory (RUNTIME_FUNCTION table)."""
        if self._funcs is None:
            d = self.directory(DIR_EXCEPTION) if self.bits == 64 else DataDirectory(0, 0)
            out = set()
            raw = self.img[d.rva:d.rva + d.size]
            for off in range(0, len(raw) - 11, 12):
                b, e, _unwind = struct.unpack_from("<III", raw, off)
                if b and e > b:
                    out.add((b, e))
            self._funcs = sorted(out)
            self._starts = [f[0] for f in self._funcs]
        return self._funcs

    def function_of(self, rva: int) -> tuple[int, int] | None:
        """(begin, end) of the .pdata function containing rva, or None (leaf functions have none)."""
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

    # -------------------------------------------------------------- exports
    def exports(self) -> dict[str, int]:
        """Exported names -> RVA (forwarders skipped)."""
        d = self.directory(DIR_EXPORT)
        if not d.rva or not self.in_image(d.rva, 40):
            return {}
        nfuncs, nnames, afuncs, anames, aords = struct.unpack_from("<IIIII", self.img, d.rva + 20)
        out = {}
        for i in range(nnames):
            name_rva = self.u32(anames + 4 * i)
            ordinal = struct.unpack_from("<H", self.img, aords + 2 * i)[0]
            if ordinal >= nfuncs:
                continue
            frva = self.u32(afuncs + 4 * ordinal)
            if d.rva <= frva < d.rva + d.size:
                continue  # forwarder string
            end = self.img.find(b"\0", name_rva)
            out[self.img[name_rva:end].decode("latin-1")] = frva
        return out

    def describe(self) -> str:
        return "%s  base 0x%X  size 0x%X  timestamp 0x%08X" % (
            os.path.basename(self.path) or "image", self.base, self.size_of_image, self.timestamp)


def map_file_bytes(raw: bytes) -> bytes:
    """Lay out a PE file's bytes as the loader would map them (sections at their RVAs)."""
    if len(raw) < 0x40 or raw[:2] != b"MZ":
        raise PEError("not a PE file (no MZ header)")
    e_lfanew = struct.unpack_from("<I", raw, 0x3C)[0]
    fh = e_lfanew + 4
    nsec = struct.unpack_from("<H", raw, fh + 2)[0]
    opt_size = struct.unpack_from("<H", raw, fh + 16)[0]
    opt = fh + 20
    size_of_image, size_of_headers = struct.unpack_from("<II", raw, opt + 56)
    img = bytearray(size_of_image)
    hdr = raw[:min(size_of_headers, size_of_image)]
    img[0:len(hdr)] = hdr
    sec = opt + opt_size
    for i in range(nsec):
        o = sec + 40 * i
        vsize, va, rsize, rptr = struct.unpack_from("<IIII", raw, o + 8)
        n = min(rsize, max(vsize, rsize), size_of_image - va, max(0, len(raw) - rptr))
        if n > 0:
            img[va:va + n] = raw[rptr:rptr + n]
    return bytes(img)
