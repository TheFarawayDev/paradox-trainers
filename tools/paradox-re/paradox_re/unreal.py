"""Unreal Engine reflection reader: the native classes of a UE5 game with their reflected
properties (name, type, offset) and native functions, read from the exe on disk. Read only.

    game = UnrealReflection.from_file(r"...\\Game-Win64-Shipping.exe")
    c = game.cls("SCharacter")                  # UClassInfo, by the name without the A/U prefix
    for p in game.properties(c, inherited=True):
        ...                                     # UProperty(name, type, offset, ...)
    for f in c.natives:                         # UNative(name, rva): the exec thunk of a UFUNCTION
        ...

What is where. Every native class with reflected members carries tables that the Unreal Header
Tool generated and the compiler stored as constant data:

  * FClassParams: the class's registration record. It points to the function that returns the
    class (which names it), to the array of property records and to the array of function links,
    and holds their counts in a bit field;
  * a property record per UPROPERTY: the name (UTF-8), the property flags, the type and the offset
    of the member in the object. A bool that is a bit field has no offset in its record; the record
    points to a small function that sets the bit, and the offset and mask are read from its code;
  * the list of native functions (name and exec thunk) that the class registers at start-up.

None of these is exported, so the records are found by their shape: a pointer into the code, then
pointers into constant data whose targets must in turn look like property records and function
links, with the counts matching. Two layouts are known, each checked against one game: Unreal
Engine 5.3 (counts packed in one bit field, 16-bit array size and offset) and Unreal Engine 5.1
(four 32-bit counts, 32-bit array size and offset). The reader tries both and keeps the one that
finds properties. Other engine versions may lay the records out differently; an exe with another
layout gives no classes, and from_file() then refuses with a message instead of misreading.

Blueprint classes and Blueprint-only variables are not in the exe: they live in the game's assets.

Reaching objects in a running game (for a trainer's address expressions): an instance member is at
object + offset. The offsets of engine classes (UWorld, UGameInstance, UPlayer, AController) come
from the same tables, so a pointer path from a global such as the world pointer can be written
with evidence from the build at hand instead of from another game. The tables give the declared
type of a pointer, not the class of the object it holds at run time: a controller's pawn can be a
smaller class in another level, and an address expression cannot ask. When that is not certain,
capture the object at the entry of one of its own member functions instead.
"""
from __future__ import annotations

import fnmatch
import struct
from dataclasses import dataclass, field

from .pe import PEImage
from .util import ParadoxError

# EPropertyGenFlags (UE 5.3): the low six bits are the type
PROPERTY_TYPES = ("Byte", "Int8", "Int16", "Int", "Int64", "UInt16", "UInt32", "UInt64", "UnsizedInt", "UnsizedUInt",
                  "Float", "Double", "Bool", "SoftClass", "WeakObject", "LazyObject", "SoftObject", "Class", "Object",
                  "Interface", "Name", "Str", "Array", "Map", "Set", "Struct", "Delegate", "MulticastDelegate",
                  "SparseMulticastDelegate", "Text", "Enum", "FieldPath", "LargeWorldCoordinatesReal")
TYPE_BOOL = 0x0C
GEN_TYPE_MASK = 0x3F
GEN_FLAG_NATIVE_BOOL = 0x40     # for a bool: a whole bool, not a bit field (for an object: TObjectPtr)

# value type of a trainer value for the property types that have one
VALUE_TYPES = {"Byte": "u8", "Int8": "i8", "Int16": "i16", "Int": "i32", "Int64": "i64", "UInt16": "u16",
               "UInt32": "u32", "UInt64": "u64", "Float": "f32", "Double": "f64"}

CPF_NET = 0x20

# FClassParams
_CP_NO_REGISTER, _CP_CONFIG, _CP_CPP_INFO, _CP_DEPS, _CP_FUNCS, _CP_PROPS, _CP_COUNTS = (
    0x00, 0x08, 0x10, 0x18, 0x20, 0x28, 0x38)
# property record
_PR_NAME, _PR_FLAGS, _PR_GEN, _PR_OBJ_FLAGS = 0x00, 0x10, 0x18, 0x1C


@dataclass(frozen=True)
class _Layout:
    """Where the records of two engine versions differ."""
    packed_counts: bool     # 4 + 11 + 11 bits in one u32, or four u32 (dependencies, functions, properties, interfaces)
    class_flags: int
    dim: int                # of a property record: array size and offset, both of int_format
    offset: int
    int_format: str
    bool_setbit: int        # a bool record has, in place of the offset: element size, size of the class, set function
    prop_size: int


_LAYOUTS = (_Layout(True, 0x3C, 0x30, 0x32, "<H", 0x38, 0x38),      # 5.3
            _Layout(False, 0x48, 0x20, 0x38, "<I", 0x48, 0x40))     # 5.1

_NAME_CHARS = frozenset(b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_")


class UnrealError(ParadoxError):
    pass


@dataclass(frozen=True)
class UProperty:
    name: str
    type: str                   # one of PROPERTY_TYPES
    offset: int | None          # None: a bit-field bool whose set function could not be read
    array_dim: int
    flags: int                  # EPropertyFlags
    rva: int                    # of the property record
    mask: int = 0               # bit-field bool: the bit; whole bool: 0xFF; else 0
    inner: bool = False         # the element record of a container (array, map, set, enum), not a member

    @property
    def replicated(self) -> bool:
        return bool(self.flags & CPF_NET)

    @property
    def value_type(self) -> str | None:
        if self.type == "Bool":
            return "bool" if self.mask == 0xFF else None
        return VALUE_TYPES.get(self.type)


@dataclass(frozen=True)
class UNative:
    name: str
    rva: int                    # the exec thunk (reads the parameters from the script stack, calls the function)


@dataclass
class UClassInfo:
    name: str                   # without the A/U prefix, as the engine names it ("SCharacter")
    package: str                # "/Script/arr"
    size: int | None            # sizeof the class
    params_rva: int             # FClassParams
    register_rva: int           # the function that returns the class
    class_flags: int
    properties: list[UProperty] = field(default_factory=list)
    functions: list[str] = field(default_factory=list)      # every UFUNCTION, native or not
    natives: list[UNative] = field(default_factory=list)
    super_name: str | None = None

    def prop(self, name: str) -> UProperty | None:
        for p in self.properties:
            if p.name == name and not p.inner:
                return p
        return None

    def native(self, name: str) -> UNative | None:
        for n in self.natives:
            if n.name == name:
                return n
        return None


def _capstone():
    try:
        import capstone
    except ImportError as e:        # pragma: no cover - capstone is a listed requirement
        raise UnrealError("the Unreal reader needs capstone (python -m pip install -r requirements.txt)") from e
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    return capstone, md


class UnrealReflection:
    def __init__(self, pe: PEImage):
        self.pe = pe
        self._cs, self._md = _capstone()
        self._ro = [(s.va, s.va + s.rsize) for s in pe.sections if not s.writable and not s.executable and s.rsize]
        self._code = pe.code_ranges()
        self.classes: list[UClassInfo] = []
        self._by_name: dict[str, list[UClassInfo]] = {}
        self._scan()
        if not self.classes:
            raise UnrealError("%s: no Unreal class tables of the known layout (UE 5.3) found"
                              % (pe.path or "image"))

    @classmethod
    def from_file(cls, path: str) -> "UnrealReflection":
        return cls(PEImage.from_file(path))

    # -------------------------------------------------------------- lookups
    def cls(self, name: str) -> UClassInfo:
        """The class with this name. The A/U prefix of the C++ name may be given ("ASCharacter")."""
        found = self._by_name.get(name)
        if not found and len(name) > 1 and name[0] in "AU":
            found = self._by_name.get(name[1:])
        if not found:
            raise UnrealError("no native class named %s" % name)
        if len(found) > 1:
            raise UnrealError("%d native classes are named %s: %s" % (
                len(found), name, ", ".join("%s.%s" % (c.package, c.name) for c in found)))
        return found[0]

    def find_classes(self, pattern: str = "*") -> list[UClassInfo]:
        pattern = pattern.lower()
        if not any(ch in pattern for ch in "*?["):
            pattern = "*%s*" % pattern
        return [c for c in self.classes if fnmatch.fnmatchcase(c.name.lower(), pattern)]

    def chain(self, c: UClassInfo) -> list[UClassInfo]:
        """The class and its native base classes that have tables, nearest first."""
        out, seen = [c], {c.params_rva}
        while out[-1].super_name:
            nxt = self._by_name.get(out[-1].super_name)
            if not nxt or len(nxt) != 1 or nxt[0].params_rva in seen:
                break
            out.append(nxt[0])
            seen.add(nxt[0].params_rva)
        return out

    def properties(self, c: UClassInfo, inherited: bool = False) -> list[tuple[UClassInfo, UProperty]]:
        out = []
        for k in (self.chain(c) if inherited else [c]):
            out.extend((k, p) for p in k.properties if not p.inner)
        return out

    def find_properties(self, pattern: str) -> list[tuple[UClassInfo, UProperty]]:
        pattern = pattern.lower()
        if not any(ch in pattern for ch in "*?["):
            pattern = "*%s*" % pattern
        return [(c, p) for c in self.classes for p in c.properties
                if not p.inner and fnmatch.fnmatchcase(p.name.lower(), pattern)]

    # -------------------------------------------------------------- raw reads
    def _in_ro(self, rva: int, n: int = 1) -> bool:
        return any(b <= rva and rva + n <= e for b, e in self._ro)

    def _in_code(self, rva: int) -> bool:
        return any(b <= rva < e for b, e in self._code)

    def _ptr(self, rva: int) -> int:
        """The RVA a stored pointer refers to, or -1 when the 8 bytes are not a pointer into the image."""
        v = struct.unpack_from("<Q", self.pe.img, rva)[0] - self.pe.base
        return v if 0 < v < self.pe.size_of_image else -1

    def _name_at(self, rva: int) -> str | None:
        if rva <= 0 or not self._in_ro(rva, 2):
            return None
        img = self.pe.img
        end = img.find(b"\0", rva, rva + 256)
        if end <= rva:
            return None
        raw = img[rva:end]
        if not all(ch in _NAME_CHARS for ch in raw):
            return None
        return raw.decode("ascii")

    def _wide_at(self, rva: int) -> str | None:
        if rva <= 0 or not self._in_ro(rva, 4):
            return None
        img, out = self.pe.img, []
        for i in range(256):
            ch = img[rva + 2 * i] | (img[rva + 2 * i + 1] << 8)
            if ch == 0:
                break
            if not 0x20 < ch < 0x7F:
                return None
            out.append(chr(ch))
        else:
            return None
        return "".join(out) if len(out) >= 2 else None

    def _decode(self, rva: int, limit: int = 96):
        """Instructions from rva to the end of its function (a ret, a jmp or the limit)."""
        if not self._in_code(rva):
            return []
        out = []
        for ins in self._md.disasm(self.pe.img[rva:rva + limit * 8], rva):
            out.append(ins)
            if ins.mnemonic in ("ret", "jmp", "int3") or len(out) >= limit:
                break
        return out

    def _rip_target(self, ins) -> int | None:
        x86 = self._cs.x86
        for op in ins.operands:
            if op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RIP:
                return ins.address + ins.size + op.mem.disp
        return None

    def _branch_target(self, ins) -> int | None:
        x86 = self._cs.x86
        if ins.operands and ins.operands[0].type == x86.X86_OP_IMM:
            return ins.operands[0].imm
        return None

    # -------------------------------------------------------------- the scan
    def _scan(self) -> None:
        best: dict[int, UClassInfo] = {}
        best_layout, best_score = _LAYOUTS[0], (0, 0)
        for layout in _LAYOUTS:
            self._layout = layout
            found = self._scan_layout()
            score = (sum(len(c.properties) for c in found.values()), len(found))
            if score > best_score:
                best, best_layout, best_score = found, layout, score
        self._layout = best_layout
        params_of = best
        self.classes = sorted(params_of.values(), key=lambda c: (c.package, c.name))
        for c in self.classes:
            self._by_name.setdefault(c.name, []).append(c)
        for c in self.classes:
            c.super_name = self._super_of(c, params_of)

    def _scan_layout(self) -> dict[int, UClassInfo]:
        """The classes whose records fit the current layout, by the RVA of the record."""
        img, base, size = self.pe.img, self.pe.base, self.pe.size_of_image
        code = self._code
        lo = min(b for b, _ in code) + base if code else 0
        hi = max(e for _, e in code) + base if code else 0
        params_of: dict[int, UClassInfo] = {}
        for b, e in self._ro:
            b = (b + 7) & ~7
            count = (e - b) // 8
            if count < 8:
                continue
            words = memoryview(img)[b:b + count * 8].cast("Q")
            for i in range(count - 7):
                w = words[i]
                if not lo <= w < hi:
                    continue
                w2 = words[i + 2] - base
                if not 0 < w2 < size:
                    continue
                c = self._class_at(b + i * 8)
                if c is not None:
                    params_of[c.params_rva] = c
        return params_of

    def _class_at(self, rva: int) -> UClassInfo | None:
        pe = self.pe
        reg = self._ptr(rva + _CP_NO_REGISTER)
        if not self._in_code(reg) or not self._in_ro(self._ptr(rva + _CP_CPP_INFO)):
            return None
        if self._layout.packed_counts:
            counts = pe.u32(rva + _CP_COUNTS)
            n_deps, n_funcs, n_props = counts & 0xF, (counts >> 4) & 0x7FF, (counts >> 15) & 0x7FF
        else:
            if not self._in_ro(rva, self._layout.class_flags + 4):
                return None
            n_deps, n_funcs, n_props = struct.unpack_from("<3I", pe.img, rva + _CP_COUNTS)
            if n_deps > 0xF or n_funcs > 0x7FF or n_props > 0x7FF:
                return None
        deps, funcs, props = self._ptr(rva + _CP_DEPS), self._ptr(rva + _CP_FUNCS), self._ptr(rva + _CP_PROPS)
        if n_deps == 0 or not self._in_ro(deps, n_deps * 8):
            return None
        if any(not self._in_code(self._ptr(deps + 8 * i)) for i in range(n_deps)):
            return None
        if (n_funcs == 0) != (funcs == -1) or (n_props == 0) != (props == -1):
            return None
        config = struct.unpack_from("<Q", pe.img, rva + _CP_CONFIG)[0]
        if config and self._name_at(config - pe.base) is None:
            return None
        names = []
        if n_funcs:
            if not self._in_ro(funcs, n_funcs * 16):
                return None
            for i in range(n_funcs):
                name = self._name_at(self._ptr(funcs + 16 * i + 8))
                if name is None or not self._in_code(self._ptr(funcs + 16 * i)):
                    return None
                names.append(name)
        plist = []
        if n_props:
            if not self._in_ro(props, n_props * 8):
                return None
            for i in range(n_props):
                p = self._property_at(self._ptr(props + 8 * i))
                if p is None:
                    return None
                plist.append(p)
            plist = self._mark_inner(plist)
        ident = self._identify(reg)
        if ident is None:
            return None
        name, package, size, natives = ident
        return UClassInfo(name, package, size, rva, reg, pe.u32(rva + self._layout.class_flags), plist, names, natives)

    def _property_at(self, rva: int) -> UProperty | None:
        if rva <= 0 or not self._in_ro(rva, self._layout.prop_size):
            return None
        pe = self.pe
        name = self._name_at(self._ptr(rva + _PR_NAME))
        if name is None:
            return None
        gen = pe.u32(rva + _PR_GEN)
        kind = gen & GEN_TYPE_MASK
        if gen > 0xFF or kind >= len(PROPERTY_TYPES):
            return None
        dim, = struct.unpack_from(self._layout.int_format, pe.img, rva + self._layout.dim)
        offset, = struct.unpack_from(self._layout.int_format, pe.img, rva + self._layout.offset)
        flags = pe.u64(rva + _PR_FLAGS)
        mask = 0
        if kind == TYPE_BOOL:
            offset, mask = self._bool_place(rva, bool(gen & GEN_FLAG_NATIVE_BOOL))
        return UProperty(name, PROPERTY_TYPES[kind], offset, dim, flags, rva, mask)

    def _bool_place(self, rva: int, native: bool) -> tuple[int | None, int]:
        """Offset and mask of a bool from the first instruction of its set function:
        'or byte ptr [rcx + offset], mask' for a bit field, 'mov byte ptr [rcx + offset], 1' for a
        whole bool. (None, 0) when the record has no such function (an element record)."""
        if not self._in_ro(rva, self._layout.bool_setbit + 8):
            return None, 0
        fn = self._ptr(rva + self._layout.bool_setbit)
        if not self._in_code(fn):
            return None, 0
        x86 = self._cs.x86
        ins = next(self._md.disasm(self.pe.img[fn:fn + 16], fn), None)
        if ins is None or ins.mnemonic not in ("or", "mov") or len(ins.operands) != 2:
            return None, 0
        dst, src = ins.operands
        if (dst.type != x86.X86_OP_MEM or dst.size != 1 or dst.mem.base != x86.X86_REG_RCX or dst.mem.index
                or src.type != x86.X86_OP_IMM or dst.mem.disp < 0):
            return None, 0
        if ins.mnemonic == "mov":
            return (dst.mem.disp, 0xFF) if src.imm == 1 else (None, 0)
        mask = src.imm & 0xFF
        return (dst.mem.disp, mask) if mask and mask & (mask - 1) == 0 else (None, 0)

    @staticmethod
    def _mark_inner(plist: list[UProperty]) -> list[UProperty]:
        """Element records have no place of their own in the object. They come right before their
        container: one for an array or a set, two (value and key) for a map, and a record named
        UnderlyingType before every enum."""
        inner = set()
        for i, p in enumerate(plist):
            if p.type == "Enum" and i and plist[i - 1].name == "UnderlyingType":
                inner.add(i - 1)
            want = {"Array": 1, "Set": 1, "Map": 2}.get(p.type, 0)
            j = i - 1
            while want and j >= 0:
                if plist[j].name != "UnderlyingType" or plist[j].type == "Enum":
                    want -= 1
                inner.add(j)
                j -= 1
        return [UProperty(p.name, p.type, p.offset, p.array_dim, p.flags, p.rva, p.mask, True) if i in inner else p
                for i, p in enumerate(plist)]

    def _identify(self, reg: int, depth: int = 0):
        """Name, package, size and native functions of the class a registration function returns.
        The function (or the one it jumps to or calls first) hands the class body builder the
        package ('lea rcx'), the name ('lea rdx', both UTF-16), the function that registers the
        natives ('lea r9') and the size ('mov dword ptr [rsp + 0x20]')."""
        x86 = self._cs.x86
        code = self._decode(reg)
        name = package = size = natives_fn = None
        first_branch = None
        for ins in code:
            if ins.mnemonic == "lea" and ins.operands[0].type == x86.X86_OP_REG:
                target = self._rip_target(ins)
                if target is None:
                    continue
                r = ins.operands[0].reg
                if r == x86.X86_REG_RDX and name is None:
                    name = self._wide_at(target)
                elif r == x86.X86_REG_RCX and package is None:
                    text = self._wide_at(target)
                    package = text if text and text.startswith("/") else None
                elif r == x86.X86_REG_R9 and natives_fn is None and self._in_code(target):
                    natives_fn = target
            elif ins.mnemonic == "mov" and len(ins.operands) == 2 and size is None:
                dst, src = ins.operands
                if (dst.type == x86.X86_OP_MEM and dst.mem.base == x86.X86_REG_RSP and dst.mem.disp == 0x20
                        and dst.size == 4 and src.type == x86.X86_OP_IMM):
                    size = src.imm
            elif ins.mnemonic in ("call", "jmp") and first_branch is None and not (name and package):
                first_branch = self._branch_target(ins)
        if name and package:
            return name, package, size, self._natives(natives_fn)
        if first_branch is not None and depth < 3 and self._in_code(first_branch):
            return self._identify(first_branch, depth + 1)
        return None

    def _natives(self, fn: int | None) -> list[UNative]:
        """The (name, exec thunk) pairs a class registers: 'lea rdx, [array]' and 'mov r8d, count'
        in the function that registers them."""
        if fn is None:
            return []
        x86 = self._cs.x86
        array = count = None
        for ins in self._decode(fn, 24):
            if ins.mnemonic == "lea" and ins.operands[0].type == x86.X86_OP_REG and ins.operands[0].reg == x86.X86_REG_RDX:
                array = self._rip_target(ins)
            elif (ins.mnemonic == "mov" and ins.operands[0].type == x86.X86_OP_REG
                  and ins.operands[0].reg == x86.X86_REG_R8D and ins.operands[1].type == x86.X86_OP_IMM):
                count = ins.operands[1].imm
        if array is None or count is None or not 0 < count <= 0x7FF or not self._in_ro(array, count * 16):
            return []
        out = []
        for i in range(count):
            name, thunk = self._name_at(self._ptr(array + 16 * i)), self._ptr(array + 16 * i + 8)
            if name is None or not self._in_code(thunk):
                return []
            out.append(UNative(name, thunk))
        return out

    def _super_of(self, c: UClassInfo, params_of: dict[int, UClassInfo]) -> str | None:
        """The first dependency of a class is the function that constructs its base class, and that
        function refers to the base's FClassParams."""
        deps = self._ptr(c.params_rva + _CP_DEPS)
        fn = self._ptr(deps)
        for ins in self._decode(fn, 48):
            if ins.mnemonic == "lea":
                target = self._rip_target(ins)
                if target in params_of and target != c.params_rva:
                    return params_of[target].name
        return None


# ====================================================================== command line
def _fmt_prop(p: UProperty) -> list[str]:
    where = "?" if p.offset is None else "0x%X" % p.offset
    kind = p.type
    if p.type == "Bool" and p.mask not in (0, 0xFF):
        kind = "Bool (bit 0x%02X)" % p.mask
    if p.array_dim > 1:
        kind += "[%d]" % p.array_dim
    return [where, kind, p.name, "net" if p.replicated else ""]


def cmd_unreal(args) -> int:
    from .util import print_kv, print_table
    if not args.exe:
        raise ParadoxError("unreal needs --exe (the game's *-Win64-Shipping.exe)")
    game = UnrealReflection.from_file(args.exe)
    what = args.what
    if what == "info":
        packages: dict[str, int] = {}
        for c in game.classes:
            packages[c.package] = packages.get(c.package, 0) + 1
        print_kv([("exe", game.pe.path), ("native classes", len(game.classes)),
                  ("properties", sum(len(c.properties) for c in game.classes))])
        print_table(["PACKAGE", "CLASSES"], sorted(packages.items(), key=lambda kv: -kv[1])[:args.limit])
    elif what == "classes":
        rows = [[c.name, c.package, "?" if c.size is None else "0x%X" % c.size, c.super_name or "",
                 len([p for p in c.properties if not p.inner]), len(c.functions)]
                for c in game.find_classes(args.pattern or "*")
                if not args.package or c.package.lower().endswith(args.package.lower())]
        print_table(["CLASS", "PACKAGE", "SIZE", "BASE", "PROPS", "FUNCS"], rows)
    elif what == "class":
        if not args.pattern:
            raise ParadoxError("unreal class needs a class name")
        c = game.cls(args.pattern)
        print_kv([("class", "%s.%s" % (c.package, c.name)), ("base", c.super_name or "?"),
                  ("size", "?" if c.size is None else "0x%X" % c.size),
                  ("class record", "RVA 0x%X" % c.params_rva), ("returned by", "RVA 0x%X" % c.register_rva)])
        rows = [[k.name] + _fmt_prop(p) for k, p in game.properties(c, args.inherited)]
        rows.sort(key=lambda r: (int(r[1], 16) if r[1] != "?" else -1))
        print_table(["CLASS", "OFFSET", "TYPE", "PROPERTY", ""], rows)
        if c.natives:
            print_table(["NATIVE FUNCTION", "EXEC THUNK"], [[n.name, "RVA 0x%X" % n.rva] for n in c.natives])
    elif what == "props":
        if not args.pattern:
            raise ParadoxError("unreal props needs a name or pattern")
        rows = [[c.name] + _fmt_prop(p) for c, p in game.find_properties(args.pattern)]
        print_table(["CLASS", "OFFSET", "TYPE", "PROPERTY", ""], rows)
    return 0


def register_commands(subparsers) -> None:
    from .util import ExamplesFormatter
    p = subparsers.add_parser(
        "unreal", help="Unreal Engine 5: native classes with property offsets, from the exe on disk",
        formatter_class=ExamplesFormatter,
        description="Reads the reflection tables of an Unreal Engine 5.3 game's exe (on disk, read only): "
                    "native classes, their reflected properties with offsets and their native functions.",
        epilog="examples:\n"
               "  paradox-re unreal info --exe Game-Win64-Shipping.exe\n"
               "  paradox-re unreal classes character --exe ...\n"
               "  paradox-re unreal class PlayerController --inherited --exe ...\n"
               "  paradox-re unreal props \"*money*\" --exe ...")
    p.add_argument("what", choices=("info", "classes", "class", "props"))
    p.add_argument("pattern", nargs="?", help="class name, or a name pattern for classes and props")
    p.add_argument("--exe", help="the game's exe (for Unreal the *-Win64-Shipping.exe)")
    p.add_argument("--package", help="classes: only this package (for example /Script/Engine)")
    p.add_argument("--inherited", action="store_true", help="class: also the properties of the base classes")
    p.add_argument("--limit", type=int, default=30, help="info: packages to list")
    p.set_defaults(func=cmd_unreal)
