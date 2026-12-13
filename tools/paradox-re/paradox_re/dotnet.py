""".NET (ECMA-335) metadata reader: the types, fields and methods of an assembly such as a Unity
Mono game's Assembly-CSharp.dll. Stdlib only, read only.

    asm = Assembly.from_file(r"...\\Game_Data\\Managed\\Assembly-CSharp.dll")
    for t in asm.types:                     # TypeInfo(namespace, name, full_name, base, fields, methods)
        for f in t.fields:                  # FieldInfo(name, type, is_static, is_literal, cheat_type)
            ...
    cheat_candidates(asm.types)             # fields whose names look like cheat targets, best first
    format_types(asm.types)                 # text listing (unity_types.txt of 'paradox-re collect')

Only what a trainer author needs is decoded: the TypeDef, Field, MethodDef, TypeRef, NestedClass
and Assembly tables, the #Strings and #Blob heaps, and field signatures. Field offsets are not in
the metadata (the Mono runtime lays objects out when it loads the class), so they are not shown.
"""
from __future__ import annotations

import struct
from dataclasses import dataclass, field

from .util import ParadoxError

# table numbers (ECMA-335 II.22)
MODULE, TYPEREF, TYPEDEF, FIELDPTR, FIELD, METHODPTR, METHODDEF = 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06
PARAM, TYPESPEC, ASSEMBLY, NESTEDCLASS = 0x08, 0x1B, 0x20, 0x29

# coded index kinds: (tag bits, tables)
_CODED = {
    "TypeDefOrRef": (2, (TYPEDEF, TYPEREF, TYPESPEC)),
    "HasConstant": (2, (FIELD, PARAM, 0x17)),
    "HasCustomAttribute": (5, (METHODDEF, FIELD, TYPEREF, TYPEDEF, PARAM, 0x09, 0x0A, MODULE, 0x0E, 0x17, 0x14,
                               0x11, 0x1A, TYPESPEC, ASSEMBLY, 0x23, 0x26, 0x27, 0x28, 0x2A, 0x2C, 0x2B)),
    "HasFieldMarshal": (1, (FIELD, PARAM)),
    "HasDeclSecurity": (2, (TYPEDEF, METHODDEF, ASSEMBLY)),
    "MemberRefParent": (3, (TYPEDEF, TYPEREF, 0x1A, METHODDEF, TYPESPEC)),
    "HasSemantics": (1, (0x14, 0x17)),
    "MethodDefOrRef": (1, (METHODDEF, 0x0A)),
    "MemberForwarded": (1, (FIELD, METHODDEF)),
    "Implementation": (2, (0x26, 0x23, 0x27)),
    "CustomAttributeType": (3, (METHODDEF, 0x0A)),
    "ResolutionScope": (2, (MODULE, 0x1A, 0x23, TYPEREF)),
    "TypeOrMethodDef": (1, (TYPEDEF, METHODDEF)),
}

# column kinds: "2"/"4" fixed, "s" string, "g" guid, "b" blob, ("t", table) simple index, ("c", name) coded
_T = lambda n: ("t", n)          # noqa: E731
_C = lambda n: ("c", n)          # noqa: E731
SCHEMA = {
    0x00: ("Module", ["2", "s", "g", "g", "g"]),
    0x01: ("TypeRef", [_C("ResolutionScope"), "s", "s"]),
    0x02: ("TypeDef", ["4", "s", "s", _C("TypeDefOrRef"), _T(FIELD), _T(METHODDEF)]),
    0x03: ("FieldPtr", [_T(FIELD)]),
    0x04: ("Field", ["2", "s", "b"]),
    0x05: ("MethodPtr", [_T(METHODDEF)]),
    0x06: ("MethodDef", ["4", "2", "2", "s", "b", _T(PARAM)]),
    0x07: ("ParamPtr", [_T(PARAM)]),
    0x08: ("Param", ["2", "2", "s"]),
    0x09: ("InterfaceImpl", [_T(TYPEDEF), _C("TypeDefOrRef")]),
    0x0A: ("MemberRef", [_C("MemberRefParent"), "s", "b"]),
    0x0B: ("Constant", ["2", _C("HasConstant"), "b"]),
    0x0C: ("CustomAttribute", [_C("HasCustomAttribute"), _C("CustomAttributeType"), "b"]),
    0x0D: ("FieldMarshal", [_C("HasFieldMarshal"), "b"]),
    0x0E: ("DeclSecurity", ["2", _C("HasDeclSecurity"), "b"]),
    0x0F: ("ClassLayout", ["2", "4", _T(TYPEDEF)]),
    0x10: ("FieldLayout", ["4", _T(FIELD)]),
    0x11: ("StandAloneSig", ["b"]),
    0x12: ("EventMap", [_T(TYPEDEF), _T(0x14)]),
    0x13: ("EventPtr", [_T(0x14)]),
    0x14: ("Event", ["2", "s", _C("TypeDefOrRef")]),
    0x15: ("PropertyMap", [_T(TYPEDEF), _T(0x17)]),
    0x16: ("PropertyPtr", [_T(0x17)]),
    0x17: ("Property", ["2", "s", "b"]),
    0x18: ("MethodSemantics", ["2", _T(METHODDEF), _C("HasSemantics")]),
    0x19: ("MethodImpl", [_T(TYPEDEF), _C("MethodDefOrRef"), _C("MethodDefOrRef")]),
    0x1A: ("ModuleRef", ["s"]),
    0x1B: ("TypeSpec", ["b"]),
    0x1C: ("ImplMap", ["2", _C("MemberForwarded"), "s", _T(0x1A)]),
    0x1D: ("FieldRVA", ["4", _T(FIELD)]),
    0x1E: ("EncLog", ["4", "4"]),
    0x1F: ("EncMap", ["4"]),
    0x20: ("Assembly", ["4", "2", "2", "2", "2", "4", "b", "s", "s"]),
    0x21: ("AssemblyProcessor", ["4"]),
    0x22: ("AssemblyOS", ["4", "4", "4"]),
    0x23: ("AssemblyRef", ["2", "2", "2", "2", "4", "b", "s", "s", "b"]),
    0x24: ("AssemblyRefProcessor", ["4", _T(0x23)]),
    0x25: ("AssemblyRefOS", ["4", "4", "4", _T(0x23)]),
    0x26: ("File", ["4", "s", "b"]),
    0x27: ("ExportedType", ["4", "4", "s", "s", _C("Implementation")]),
    0x28: ("ManifestResource", ["4", "4", "s", _C("Implementation")]),
    0x29: ("NestedClass", [_T(TYPEDEF), _T(TYPEDEF)]),
    0x2A: ("GenericParam", ["2", "2", _C("TypeOrMethodDef"), "s"]),
    0x2B: ("MethodSpec", [_C("MethodDefOrRef"), "b"]),
    0x2C: ("GenericParamConstraint", [_T(0x2A), _C("TypeDefOrRef")]),
}

# element types of signatures -> (C# name, cheat file type or None)
ELEMENT = {0x01: ("void", None), 0x02: ("bool", "bool"), 0x03: ("char", "u16"), 0x04: ("sbyte", "i8"),
           0x05: ("byte", "u8"), 0x06: ("short", "i16"), 0x07: ("ushort", "u16"), 0x08: ("int", "i32"),
           0x09: ("uint", "u32"), 0x0A: ("long", "i64"), 0x0B: ("ulong", "u64"), 0x0C: ("float", "f32"),
           0x0D: ("double", "f64"), 0x0E: ("string", None), 0x16: ("TypedReference", None),
           0x18: ("IntPtr", None), 0x19: ("UIntPtr", None), 0x1C: ("object", None)}
# well-known value types referenced by name
NAMED_PRIMS = {"System.Int32": "i32", "System.Single": "f32", "System.Double": "f64", "System.Int64": "i64",
               "System.Boolean": "bool", "System.Byte": "u8", "System.Int16": "i16", "System.UInt32": "u32",
               "System.UInt16": "u16", "System.UInt64": "u64", "System.SByte": "i8"}

FIELD_STATIC, FIELD_LITERAL, FIELD_ACCESS = 0x10, 0x40, 0x7
TYPE_INTERFACE = 0x20


class MetadataError(ParadoxError):
    pass


@dataclass
class FieldInfo:
    name: str
    type: str                     # C# style text: int, float, List<Item>, Player, int[]
    flags: int = 0
    cheat_type: str | None = None # i32 / f32 / f64 / bool ... when the field is a plain number

    @property
    def is_static(self) -> bool:
        return bool(self.flags & FIELD_STATIC)

    @property
    def is_literal(self) -> bool:
        return bool(self.flags & FIELD_LITERAL)

    @property
    def access(self) -> str:
        return {1: "private", 2: "famandassem", 3: "internal", 4: "protected", 5: "famorassem",
                6: "public"}.get(self.flags & FIELD_ACCESS, "")

    @property
    def display_name(self) -> str:
        """Auto-property backing fields ('<Health>k__BackingField') show as 'Health (property)'."""
        if self.name.startswith("<") and self.name.endswith(">k__BackingField"):
            return self.name[1:-len(">k__BackingField")] + " (property)"
        return self.name


@dataclass
class TypeInfo:
    namespace: str
    name: str
    flags: int = 0
    base: str = ""
    fields: list = field(default_factory=list)       # list[FieldInfo]
    methods: list = field(default_factory=list)      # method names
    enclosing: str = ""                               # full name of the enclosing type (nested types)

    @property
    def full_name(self) -> str:
        if self.enclosing:
            return self.enclosing + "/" + self.name
        return (self.namespace + "." + self.name) if self.namespace else self.name

    @property
    def kind(self) -> str:
        if self.flags & TYPE_INTERFACE:
            return "interface"
        if self.base == "System.Enum":
            return "enum"
        if self.base == "System.ValueType":
            return "struct"
        return "class"

    @property
    def is_compiler_generated(self) -> bool:
        return self.name.startswith("<") or "<" in self.enclosing


@dataclass
class Candidate:
    score: int
    type: TypeInfo
    field: FieldInfo
    reason: str

    def to_dict(self) -> dict:
        return {"score": self.score, "class": self.type.full_name, "field": self.field.display_name,
                "type": self.field.type, "cheat_type": self.field.cheat_type, "static": self.field.is_static,
                "reason": self.reason}


def _compressed(blob: bytes, off: int) -> tuple[int, int]:
    """ECMA-335 compressed unsigned integer at off: (value, new offset)."""
    b0 = blob[off]
    if b0 & 0x80 == 0:
        return b0, off + 1
    if b0 & 0xC0 == 0x80:
        return ((b0 & 0x3F) << 8) | blob[off + 1], off + 2
    if b0 & 0xE0 == 0xC0:
        return ((b0 & 0x1F) << 24) | (blob[off + 1] << 16) | (blob[off + 2] << 8) | blob[off + 3], off + 4
    raise MetadataError("bad compressed integer at blob offset %d" % off)


class Assembly:
    """Parsed metadata of one .NET module. Build with from_file (a PE) or from_metadata (the raw
    metadata root, starting with 'BSJB')."""

    def __init__(self, md: bytes, path: str = ""):
        self.path = path
        self.md = md
        self.name = ""
        self.version = ""
        self.runtime = ""
        try:
            self._parse_root()
            self._parse_tables()
            self.types = self._read_types()
        except (struct.error, IndexError, ValueError, KeyError) as e:
            raise MetadataError("%s: damaged or obfuscated metadata (%s)" % (path or "metadata", e)) from None

    # -------------------------------------------------------------- construction
    @classmethod
    def from_file(cls, path: str) -> "Assembly":
        from .peinfo import PEInfo, PEInfoError
        try:
            with PEInfo.load(path) as info:
                if info.clr is None:
                    raise MetadataError("%s is not a .NET assembly (no CLI header)" % path)
                rva, size = info.clr
                md = info.read_rva(rva, size)
        except PEInfoError as e:
            raise MetadataError(str(e)) from None
        return cls(md, path)

    @classmethod
    def from_metadata(cls, md: bytes, path: str = "") -> "Assembly":
        return cls(md, path)

    # -------------------------------------------------------------- root and streams
    def _parse_root(self) -> None:
        md = self.md
        if len(md) < 20 or struct.unpack_from("<I", md, 0)[0] != 0x424A5342:
            raise MetadataError("%s: no metadata root (BSJB)" % (self.path or "metadata"))
        vlen = struct.unpack_from("<I", md, 12)[0]
        self.runtime = md[16:16 + vlen].split(b"\0", 1)[0].decode("ascii", "replace")
        o = 16 + vlen
        _flags, nstreams = struct.unpack_from("<HH", md, o)
        o += 4
        self.streams: dict[str, tuple[int, int]] = {}
        for _ in range(nstreams):
            off, size = struct.unpack_from("<II", md, o)
            o += 8
            end = md.index(b"\0", o)
            name = md[o:end].decode("ascii", "replace")
            o = (end + 4) & ~3
            self.streams[name] = (off, size)
        tbl = self.streams.get("#~") or self.streams.get("#-")
        if tbl is None or "#Strings" not in self.streams:
            raise MetadataError("%s: metadata has no table stream" % (self.path or "metadata"))

    def _heap(self, name: str) -> bytes:
        off, size = self.streams.get(name, (0, 0))
        return self.md[off:off + size]

    def string(self, idx: int) -> str:
        h = self._strings
        if idx <= 0 or idx >= len(h):
            return ""
        end = h.find(b"\0", idx)
        return h[idx:end if end >= 0 else len(h)].decode("utf-8", "replace")

    def blob(self, idx: int) -> bytes:
        h = self._blobs
        if idx <= 0 or idx >= len(h):
            return b""
        n, o = _compressed(h, idx)
        return h[o:o + n]

    # -------------------------------------------------------------- tables
    def _parse_tables(self) -> None:
        self._strings = self._heap("#Strings")
        self._blobs = self._heap("#Blob")
        off, size = self.streams.get("#~") or self.streams.get("#-")
        t = self.md[off:off + size]
        heap_sizes = t[6]
        valid = struct.unpack_from("<Q", t, 8)[0]
        o = 24
        self.rows = [0] * 64
        for i in range(64):
            if valid >> i & 1:
                self.rows[i] = struct.unpack_from("<I", t, o)[0]
                o += 4
        if heap_sizes & 0x40:          # ExtraData flag: one more dword after the row counts
            o += 4
        sw = 4 if heap_sizes & 1 else 2
        gw = 4 if heap_sizes & 2 else 2
        bw = 4 if heap_sizes & 4 else 2
        self._layout: dict[int, tuple[int, int, list]] = {}      # table -> (offset, row size, columns)
        for num in range(64):
            if not self.rows[num]:
                continue
            if num not in SCHEMA:
                raise MetadataError("unsupported metadata table 0x%02X" % num)
            cols = []
            for c in SCHEMA[num][1]:
                if c == "2":
                    w = 2
                elif c == "4":
                    w = 4
                elif c == "s":
                    w = sw
                elif c == "g":
                    w = gw
                elif c == "b":
                    w = bw
                elif c[0] == "t":
                    w = 2 if self.rows[c[1]] < 0x10000 else 4
                else:
                    bits, tables = _CODED[c[1]]
                    w = 2 if max(self.rows[x] for x in tables) < (1 << (16 - bits)) else 4
                cols.append(w)
            rsize = sum(cols)
            self._layout[num] = (o, rsize, cols)
            o += rsize * self.rows[num]
        if o > len(t):
            raise MetadataError("%s: metadata tables are truncated" % (self.path or "metadata"))
        self._tables = t

    def row(self, table: int, index: int) -> list[int]:
        """Columns of row 'index' (1-based) of a table."""
        off, rsize, cols = self._layout[table]
        o = off + (index - 1) * rsize
        out = []
        for w in cols:
            out.append(int.from_bytes(self._tables[o:o + w], "little"))
            o += w
        return out

    def count(self, table: int) -> int:
        return self.rows[table]

    # -------------------------------------------------------------- types
    def _typeref_name(self, idx: int) -> str:
        if not 1 <= idx <= self.count(TYPEREF):
            return "?"
        _scope, name, ns = self.row(TYPEREF, idx)
        n, s = self.string(name), self.string(ns)
        return (s + "." + n) if s else n

    def _typedef_name(self, idx: int) -> str:
        if not 1 <= idx <= self.count(TYPEDEF):
            return "?"
        return self._names[idx - 1] if hasattr(self, "_names") else "?"

    def _coded_type(self, value: int) -> str:
        tag, idx = value & 3, value >> 2
        if tag == 0:
            return self._typedef_name(idx)
        if tag == 1:
            return self._typeref_name(idx)
        if tag == 2 and 1 <= idx <= self.count(TYPESPEC):
            try:
                return self._sig_type(self.blob(self.row(TYPESPEC, idx)[0]), 0)[0]
            except (IndexError, MetadataError, RecursionError):
                return "?"
        return "?"

    def _sig_type(self, b: bytes, o: int, depth: int = 0) -> tuple[str, int]:
        """Decode one type of a signature at offset o: (text, new offset)."""
        if depth > 16:
            raise MetadataError("signature too deep")
        et = b[o]
        o += 1
        while et in (0x1F, 0x20):                  # custom modifiers
            _tok, o = _compressed(b, o)
            et = b[o]
            o += 1
        if et in ELEMENT:
            return ELEMENT[et][0], o
        if et in (0x11, 0x12):                     # valuetype / class
            tok, o = _compressed(b, o)
            return self._coded_type(tok), o
        if et == 0x0F:                             # pointer
            inner, o = self._sig_type(b, o, depth + 1)
            return inner + "*", o
        if et == 0x10:                             # byref
            inner, o = self._sig_type(b, o, depth + 1)
            return "ref " + inner, o
        if et == 0x1D:                             # szarray
            inner, o = self._sig_type(b, o, depth + 1)
            return inner + "[]", o
        if et == 0x14:                             # general array
            inner, o = self._sig_type(b, o, depth + 1)
            rank, o = _compressed(b, o)
            nsizes, o = _compressed(b, o)
            for _ in range(nsizes):
                _v, o = _compressed(b, o)
            nlo, o = _compressed(b, o)
            for _ in range(nlo):
                _v, o = _compressed(b, o)
            return inner + "[" + "," * max(rank - 1, 0) + "]", o
        if et == 0x15:                             # generic instance
            gen, o = self._sig_type(b, o, depth + 1)
            n, o = _compressed(b, o)
            args = []
            for _ in range(n):
                a, o = self._sig_type(b, o, depth + 1)
                args.append(a)
            base = gen.split("`")[0]
            return "%s<%s>" % (_short(base), ", ".join(_short(a) for a in args)), o
        if et in (0x13, 0x1E):                     # type / method generic parameter
            n, o = _compressed(b, o)
            return ("T%d" if et == 0x13 else "M%d") % n, o
        if et == 0x1B:                             # function pointer
            return "fnptr", len(b)
        return "?%02X" % et, len(b)

    def field_type(self, sig: bytes) -> tuple[str, str | None]:
        """(type text, cheat file type or None) of a field signature blob."""
        if not sig or sig[0] & 0x0F != 0x06:
            return "?", None
        try:
            text, _o = self._sig_type(sig, 1)
        except (IndexError, MetadataError, RecursionError):
            return "?", None
        o = 1
        while o < len(sig) and sig[o] in (0x1F, 0x20):
            try:
                _t, o = _compressed(sig, o + 1)
            except (IndexError, MetadataError):
                break
        et = sig[o] if o < len(sig) else 0
        cheat = ELEMENT.get(et, (None, None))[1]
        if cheat is None and et == 0x11:
            cheat = NAMED_PRIMS.get(text)
        return _short(text), cheat

    def _read_types(self) -> list[TypeInfo]:
        n_types = self.count(TYPEDEF)
        # unoptimised (#-) metadata may list fields and methods through FieldPtr / MethodPtr
        fptr = self.count(FIELDPTR)
        mptr = self.count(METHODPTR)
        n_fields = fptr or self.count(FIELD)
        n_methods = mptr or self.count(METHODDEF)
        raw = [self.row(TYPEDEF, i) for i in range(1, n_types + 1)]
        nested: dict[int, int] = {}
        for i in range(1, self.count(NESTEDCLASS) + 1):
            inner, outer = self.row(NESTEDCLASS, i)
            nested[inner] = outer
        types: list[TypeInfo] = []
        for r in raw:
            flags, name, ns, _ext, _fl, _ml = r
            types.append(TypeInfo(self.string(ns), self.string(name), flags))
        # full names (nested types need the enclosing type first)
        for i, t in enumerate(types, 1):
            chain, cur, seen = [], nested.get(i), set()
            while cur and cur not in seen and 1 <= cur <= n_types:
                seen.add(cur)
                chain.append(cur)
                cur = nested.get(cur)
            if chain:
                outer = types[chain[-1] - 1]
                parts = [types[c - 1].name for c in reversed(chain[:-1])]
                t.enclosing = "/".join([outer.full_name] + parts)
        self._names = [t.full_name for t in types]
        for i, (t, r) in enumerate(zip(types, raw)):
            t.base = self._coded_type(r[3]) if r[3] else ""
            f_lo = r[4]
            f_hi = raw[i + 1][4] if i + 1 < len(raw) else n_fields + 1
            for fi in range(max(f_lo, 1), min(f_hi, n_fields + 1)):
                real = self.row(FIELDPTR, fi)[0] if fptr else fi
                if not 1 <= real <= self.count(FIELD):
                    continue
                fflags, fname, fsig = self.row(FIELD, real)
                text, cheat = self.field_type(self.blob(fsig))
                t.fields.append(FieldInfo(self.string(fname), text, fflags, cheat))
            m_lo = r[5]
            m_hi = raw[i + 1][5] if i + 1 < len(raw) else n_methods + 1
            for mi in range(max(m_lo, 1), min(m_hi, n_methods + 1)):
                real = self.row(METHODPTR, mi)[0] if mptr else mi
                if 1 <= real <= self.count(METHODDEF):
                    t.methods.append(self.string(self.row(METHODDEF, real)[3]))
        if self.count(ASSEMBLY):
            a = self.row(ASSEMBLY, 1)
            self.name = self.string(a[7])
            self.version = "%d.%d.%d.%d" % tuple(a[1:5])
        elif self.count(MODULE):
            self.name = self.string(self.row(MODULE, 1)[1])
        return types


def _short(name: str) -> str:
    """'System.Collections.Generic.List' -> 'List'; keeps game namespaces."""
    if name.startswith("System.") and "<" not in name:
        return name.rsplit(".", 1)[-1]
    return name


# ================================================================== cheat candidates
OWNER_WORDS = {"player": 4, "character": 3, "hero": 3, "stats": 3, "stat": 2, "inventory": 3, "wallet": 4,
               "economy": 3, "currency": 3, "resources": 3, "resource": 2, "game": 1, "save": 1, "data": 1,
               "manager": 1, "weapon": 2, "gun": 2, "vehicle": 1, "unit": 1, "country": 2, "team": 1, "party": 2}
SKIP_NAMESPACES = ("UnityEngine", "TMPro", "System", "Unity.", "Microsoft.", "Mono.", "JetBrains", "Steamworks",
                   "Newtonsoft", "Rewired", "DG.Tweening", "Sirenix", "Cinemachine", "FMOD", "Photon")


def cheat_candidates(types: list[TypeInfo], limit: int = 200) -> list[Candidate]:
    """Fields whose name looks like a cheat target (health, gold, ammo, ...), best first. Numeric
    fields and fields of player-like classes rank higher; constants and third-party namespaces are
    skipped."""
    from .peinfo import CHEAT_WORDS, name_words, score_name
    out = []
    for t in types:
        if t.kind in ("enum", "interface") or t.namespace.startswith(SKIP_NAMESPACES) or t.name == "<Module>":
            continue
        owner = sum(OWNER_WORDS.get(w, 0) for w in name_words(t.name))
        owner += min(score_name(t.name), 6) // 2
        for f in t.fields:
            if f.is_literal:
                continue
            base = score_name(f.display_name.replace(" (property)", ""))
            if base <= 0:
                continue
            reasons = []
            s = base
            if f.cheat_type:
                s += 4 if f.cheat_type in ("i32", "f32", "f64", "i64") else 2
                reasons.append("number (%s)" % f.cheat_type)
            elif f.type in ("string", "bool") or f.type.endswith("[]") or "<" in f.type:
                s -= 3
            if owner:
                s += owner
                reasons.append("in %s" % t.name)
            if f.is_static:
                s += 1
                reasons.append("static")
            if f.display_name.lower().startswith(("max", "min", "default", "base")):
                s -= 2
            words = [w for w in name_words(f.display_name) if w in CHEAT_WORDS]
            reasons.insert(0, "name: " + ", ".join(dict.fromkeys(words)) if words else "name")
            out.append(Candidate(s, t, f, "; ".join(reasons)))
    out.sort(key=lambda c: (-c.score, c.type.full_name.lower(), c.field.name.lower()))
    return out[:limit]


def format_types(types: list[TypeInfo], *, max_types: int = 4000, max_lines: int = 60000,
                 skip_compiler_generated: bool = True) -> tuple[str, int]:
    """Text listing of the types with fields and methods. Returns (text, types left out)."""
    lines: list[str] = []
    shown = 0
    left = 0
    for t in sorted(types, key=lambda x: (x.namespace.lower(), x.full_name.lower())):
        if t.name == "<Module>" or (skip_compiler_generated and t.is_compiler_generated):
            continue
        if shown >= max_types or len(lines) >= max_lines:
            left += 1
            continue
        shown += 1
        head = "%s %s" % (t.kind, t.full_name)
        if t.base and t.base not in ("System.Object", "System.ValueType", "System.Enum"):
            head += " : " + t.base
        lines.append(head)
        for f in t.fields:
            if t.kind == "enum" and f.name == "value__":
                continue
            mods = " ".join(x for x in ("static" if f.is_static else "", "const" if f.is_literal else "") if x)
            lines.append("    %-28s %s%s" % (f.type, f.display_name, ("  [" + mods + "]") if mods else ""))
        meth = [m for m in t.methods if not m.startswith(("get_", "set_", ".ctor", ".cctor", "<"))]
        if meth:
            text = ", ".join(dict.fromkeys(meth))
            if len(text) > 300:
                text = text[:297] + "..."
            lines.append("    methods: " + text)
    return "\n".join(lines) + ("\n" if lines else ""), left


__all__ = ["Assembly", "Candidate", "FieldInfo", "MetadataError", "TypeInfo", "cheat_candidates", "format_types"]
