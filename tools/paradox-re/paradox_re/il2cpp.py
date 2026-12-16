"""IL2CPP reader: the classes of a Unity IL2CPP game with field offsets and method addresses, read
from global-metadata.dat and GameAssembly.dll on disk. Stdlib only, read only.

    game = Il2Cpp.from_files(r"...\\GameAssembly.dll", r"...\\il2cpp_data\\Metadata\\global-metadata.dat")
    t = game.type("MyGame.Player")              # TypeInfo, by full name (or a unique short name)
    for f in t.fields:                          # FieldInfo(name, type, offset, is_static, ...)
        ...
    for m in t.methods:                         # MethodInfo(name, rva, signature, ...)
        ...
    game.method_at(0x123456)                    # the method whose code starts at or before an RVA
    game.type_info_globals(t)                   # RVAs of the globals that hold the class pointer

What is where. global-metadata.dat holds the names: type definitions, fields, methods, parameters
and the string heap. GameAssembly.dll holds what the compiler decided: Il2CppMetadataRegistration
(the Il2CppType table every type index refers to, the field offsets of every type and its sizes)
and Il2CppCodeRegistration (one Il2CppCodeGenModule per assembly with the method pointers, indexed
by the row number of the method token). Neither structure is exported, so both are found by their
shape: the code registration through the module name strings ("mscorlib.dll") and the module
count, the metadata registration through the two counts that equal the number of type definitions.

Supported metadata versions: 24 as written by Unity 2019 and 2020.1 (24.2 to 24.5; the files only say
"24", and the older ones are refused because their rows have another size), where the globals that code
goes through are listed in the metadata file instead of holding a token; 27, 29 and 31 (Unity 2020.2
to 2022.3), whose tables this reader uses
have the same layout except for the method definition (36 bytes in version 31, 32 before), and 108
(Unity 6), whose header gives (offset, size, row count) per table and whose rows store an index in
1, 2 or 4 bytes depending on how many rows the table it points into has. Other versions are refused
with a message instead of being misread; add their layouts to _LAYOUTS.

Reaching objects in a running game (for a trainer's address expressions):
  * a static field lives in the class's static block: [[class pointer] + S] + offset,
    S = 0xB8 in versions 24 to 31 and 0x98 in version 108 (il2cpp info prints it);
  * the class pointer is in a module global (a "type info" metadata usage). On disk the global holds
    an encoded token; the game replaces it with the pointer the first time code that uses it runs.
    type_info_globals() lists those globals;
  * an instance field of a class is at object + offset (offsets include the 16-byte object header);
    the fields of a struct stored inside another object are at field offset + (offset - 0x10);
  * a generic class has a layout per instantiation, so the binary gives no offsets for the fields of
    the generic definition (shown as "?"); read them from the code of a compiled instance
    (generic_methods), or from a class derived from the instantiation.
"""
from __future__ import annotations

import bisect
import fnmatch
import os
import struct
from dataclasses import dataclass, field

from .pe import PEImage
from .util import ParadoxError

MAGIC = 0xFAB11BAF
OBJECT_HEADER = 0x10            # Il2CppObject: klass and monitor
STATIC_FIELDS_OFFSET = 0xB8     # Il2CppClass.static_fields (the layout of metadata versions 24 to 31)
THREAD_STATIC = -1              # field offset of a [ThreadStatic] field

# header of versions 27 to 31: sanity, version, then an (offset, size) pair per table, in this order
_TABLES_27 = ("string_literals", "string_literal_data", "strings", "events", "properties", "methods",
              "parameter_defaults", "field_defaults", "default_data", "field_marshaled_sizes", "parameters",
              "fields", "generic_parameters", "generic_parameter_constraints", "generic_containers",
              "nested_types", "interfaces", "vtable_methods", "interface_offsets", "type_definitions", "images",
              "assemblies", "field_refs", "referenced_assemblies", "attribute_data", "attribute_data_ranges",
              "unresolved_call_types", "unresolved_call_ranges", "windows_runtime_type_names",
              "windows_runtime_strings", "exported_types")

# header of version 24 (24.2 to 24.5): the globals come as two tables here
_TABLES_24 = _TABLES_27[:_TABLES_27.index("assemblies") + 1] + (
    "usage_lists", "usage_pairs", "field_refs", "referenced_assemblies", "attributes_info", "attribute_types",
    "unresolved_call_types", "unresolved_call_ranges", "windows_runtime_type_names", "exported_types")

# header of version 108: sanity, version, then (offset, size, row count) per table. The generic method
# table and the method specs moved here from the binary; the specs are split into methods with class
# arguments only, with method arguments only, and with both, and are numbered through in that order.
# "new_20" is empty in every file seen so far.
_TABLES_108 = ("string_literals", "string_literal_data", "strings", "events", "properties", "methods",
               "parameter_defaults", "field_defaults", "default_data", "field_marshaled_sizes", "parameters",
               "fields", "generic_parameters", "generic_parameter_constraints", "generic_containers",
               "nested_types", "interfaces", "vtable_methods", "interface_offsets", "type_definitions", "new_20",
               "images", "assemblies", "field_refs", "referenced_assemblies", "attribute_data",
               "attribute_data_ranges", "unresolved_call_types", "unresolved_call_ranges",
               "windows_runtime_type_names", "windows_runtime_strings", "exported_types", "specs_class", "specs_method",
               "specs_both", "generic_method_table")
# its rows: column name and width, where a width is a struct letter or the table the index points into
# ("types" is the binary's type table). "-" marks columns this reader does not keep.
_ROWS_108 = {
    "type_definitions": (("name", "i"), ("namespace", "i"), ("byval_type", "types"), ("declaring_type", "types"),
                         ("parent", "types"), ("container", "generic_containers"), ("flags", "I"),
                         ("field_start", "fields"), ("method_start", "methods"), ("event_start", "events"),
                         ("property_start", "properties"), ("nested_start", "nested_types"),
                         ("interfaces_start", "interfaces"), ("vtable_start", "vtable_methods"),
                         ("interface_offsets_start", "interface_offsets"), ("method_count", "H"),
                         ("property_count", "H"), ("field_count", "H"), ("event_count", "H"), ("nested_count", "H"),
                         ("vtable_count", "H"), ("interfaces_count", "H"), ("interface_offsets_count", "H"),
                         ("bitfield", "I"), ("token", "I")),
    "methods": (("name", "i"), ("declaring", "type_definitions"), ("return_type", "types"), ("return_token", "I"),
                ("param_start", "parameters"), ("container", "generic_containers"), ("token", "I"), ("flags", "H"),
                ("iflags", "H"), ("slot", "H"), ("param_count", "H")),
    "fields": (("name", "i"), ("type", "types"), ("token", "I")),
    "parameters": (("name", "i"), ("token", "I"), ("type", "types")),
    "images": (("name", "i"), ("assembly", "i"), ("type_start", "type_definitions"), ("type_count", "I"),
               ("exported_start", "exported_types"), ("exported_count", "I"), ("entry_point", "i"), ("token", "I"),
               ("attribute_start", "i"), ("attribute_count", "I"), ("-", "18x")),
    "generic_containers": (("owner", "i"), ("type_argc", "H"), ("is_method", "B"),
                           ("parameter_start", "generic_parameters")),
    "generic_parameters": (("owner", "generic_containers"), ("name", "i"), ("constraints_start",
                           "generic_parameter_constraints"), ("constraints_count", "H"), ("num", "H"), ("flags", "H")),
    "field_defaults": (("field", "i"), ("type", "types"), ("data", "i")),
    "field_refs": (("type", "types"), ("field", "i")),
}


@dataclass(frozen=True)
class _Layout:
    tables: tuple
    method: str                 # struct format of Il2CppMethodDefinition
    method_cols: tuple          # names of its columns
    compressed_defaults: bool   # default values of i4/u4/strings use compressed integers
    rows: dict | None = None    # _ROWS_108: the header has row counts and the rows have narrow indexes
    static_fields: int = STATIC_FIELDS_OFFSET       # Il2CppClass.static_fields
    old: bool = False           # version 24: type definitions have a by-reference type, generic classes name
                                # their definition by index, and the metadata lists the globals


_METHOD_27 = ("<iiiiiIHHHH", ("name", "declaring", "return_type", "param_start", "container", "token", "flags",
                              "iflags", "slot", "param_count"))
_METHOD_31 = ("<iiiIiiIHHHH", ("name", "declaring", "return_type", "return_token", "param_start", "container",
                               "token", "flags", "iflags", "slot", "param_count"))
_LAYOUTS = {
    24: _Layout(_TABLES_24, _METHOD_27[0], _METHOD_27[1], False, old=True),
    27: _Layout(_TABLES_27, _METHOD_27[0], _METHOD_27[1], False),
    29: _Layout(_TABLES_27, _METHOD_27[0], _METHOD_27[1], True),
    31: _Layout(_TABLES_27, _METHOD_31[0], _METHOD_31[1], True),
    108: _Layout(_TABLES_108, "", tuple(c for c, _ in _ROWS_108["methods"]), True, _ROWS_108, 0x98),
}
SUPPORTED_VERSIONS = tuple(sorted(_LAYOUTS))

# Il2CppTypeDefinition (88 bytes)
_TYPEDEF = "<iiiiiiiIiiiiiiiiHHHHHHHHII"
_TYPEDEF_COLS = ("name", "namespace", "byval_type", "declaring_type", "parent", "element_type", "container", "flags",
                 "field_start", "method_start", "event_start", "property_start", "nested_start", "interfaces_start",
                 "vtable_start", "interface_offsets_start", "method_count", "property_count", "field_count",
                 "event_count", "nested_count", "vtable_count", "interfaces_count", "interface_offsets_count",
                 "bitfield", "token")
_TYPEDEF_24 = "<iiiiiiiiIiiiiiiiiHHHHHHHHII"       # 92 bytes: byref_type after byval_type
_TYPEDEF_COLS_24 = _TYPEDEF_COLS[:3] + ("byref_type",) + _TYPEDEF_COLS[3:]
_FIELD = "<iiI"                 # name, type, token
_PARAM = "<iIi"                 # name, token, type
_IMAGE = "<iiiiiiiIii"          # name, assembly, type_start, type_count, exported_start, exported_count,
                                # entry_point, token, attribute_start, attribute_count
_FIELD_DEFAULT = "<iii"         # field, type, data
_CONTAINER = "<iiii"            # owner, type_argc, is_method, parameter_start
_GENERIC_PARAM = "<iihhHH"      # owner, name, constraints_start, constraints_count, num, flags

# Il2CppTypeEnum
T_VOID, T_BOOLEAN, T_CHAR, T_I1, T_U1, T_I2, T_U2, T_I4, T_U4, T_I8, T_U8, T_R4, T_R8, T_STRING = range(1, 15)
T_PTR, T_BYREF, T_VALUETYPE, T_CLASS, T_VAR, T_ARRAY, T_GENERICINST, T_TYPEDBYREF = range(0x0F, 0x17)
T_I, T_U, T_FNPTR, T_OBJECT, T_SZARRAY, T_MVAR = 0x18, 0x19, 0x1B, 0x1C, 0x1D, 0x1E
_PRIMITIVES = {T_VOID: "void", T_BOOLEAN: "bool", T_CHAR: "char", T_I1: "sbyte", T_U1: "byte", T_I2: "short",
               T_U2: "ushort", T_I4: "int", T_U4: "uint", T_I8: "long", T_U8: "ulong", T_R4: "float",
               T_R8: "double", T_STRING: "string", T_TYPEDBYREF: "TypedReference", T_I: "IntPtr", T_U: "UIntPtr",
               T_OBJECT: "object", T_FNPTR: "fnptr"}
# what a trainer value of this field type would be (cheat file value types)
_VALUE_TYPES = {T_BOOLEAN: "bool", T_I1: "i8", T_U1: "u8", T_I2: "i16", T_U2: "u16", T_CHAR: "u16", T_I4: "i32",
                T_U4: "u32", T_I8: "i64", T_U8: "u64", T_R4: "f32", T_R8: "f64", T_I: "i64", T_U: "u64"}
_SIZES = {T_BOOLEAN: 1, T_I1: 1, T_U1: 1, T_I2: 2, T_U2: 2, T_CHAR: 2, T_I4: 4, T_U4: 4, T_I8: 8, T_U8: 8, T_R4: 4,
          T_R8: 8}

FIELD_STATIC, FIELD_LITERAL = 0x0010, 0x0040
METHOD_STATIC, METHOD_VIRTUAL, METHOD_ABSTRACT = 0x0010, 0x0040, 0x0400
TYPE_INTERFACE, TYPE_ABSTRACT, TYPE_SEALED = 0x0020, 0x0080, 0x0100

USAGE_KINDS = {1: "type_info", 2: "type", 3: "method", 4: "field", 5: "string", 6: "method_ref"}


class Il2CppError(ParadoxError):
    pass


# ====================================================================== results
@dataclass
class FieldInfo:
    name: str
    type: str                   # C#-like type name
    offset: int | None          # instance: from the object pointer (header included); static: in the static
                                # block; None for constants and when the binary gives none
    is_static: bool = False
    is_literal: bool = False    # a constant (no storage)
    is_thread_static: bool = False
    value_type: str = ""        # cheat file value type for plain numbers ("f32", "i32", ...), else ""
    default: object = None      # the constant's value, when it is a number or a string
    token: int = 0
    type_code: int = 0          # Il2CppTypeEnum of the field type

    def describe(self) -> str:
        if self.is_literal:
            where = "const"
        elif self.offset is None:
            where = "?"
        elif self.is_thread_static:
            where = "thread static"
        else:
            where = ("static+0x%X" if self.is_static else "+0x%X") % self.offset
        text = "%-14s %s %s" % (where, self.type, self.name)
        if self.is_literal and self.default is not None:
            text += " = %r" % (self.default,)
        return text


@dataclass
class MethodInfo:
    name: str
    rva: int                    # 0: no code of its own (abstract, or generic and compiled per use)
    return_type: str = "void"
    params: list = field(default_factory=list)     # (type, name) pairs
    is_static: bool = False
    is_virtual: bool = False
    is_abstract: bool = False
    is_generic: bool = False
    slot: int = -1              # vtable slot, -1 when none
    token: int = 0
    index: int = -1             # method definition index
    declaring: str = ""         # full name of the declaring type

    @property
    def signature(self) -> str:
        return "%s%s %s(%s)" % ("static " if self.is_static else "", self.return_type, self.name,
                                ", ".join("%s %s" % p for p in self.params))

    @property
    def full_name(self) -> str:
        return "%s::%s" % (self.declaring, self.name)


@dataclass
class GenericMethod:
    """One compiled instantiation of a generic method, or of a method of a generic class."""
    method: MethodInfo
    class_args: tuple           # type names, () when the class is not generic
    method_args: tuple
    rva: int

    @property
    def full_name(self) -> str:
        t = self.method.declaring
        if self.class_args:
            t = "%s<%s>" % (t.split("`")[0], ", ".join(self.class_args))
        m = self.method.name
        if self.method_args:
            m += "<%s>" % ", ".join(self.method_args)
        return "%s::%s" % (t, m)


@dataclass
class TypeInfo:
    index: int
    namespace: str
    name: str                   # as in the metadata; nested types as Outer.Inner; generics keep `1
    image: str                  # "Assembly-CSharp.dll"
    parent: str = ""            # base class (C#-like name), "" for none
    flags: int = 0
    token: int = 0
    is_value_type: bool = False
    is_enum: bool = False
    generic_params: tuple = ()
    instance_size: int = 0      # of an object of the class, header included (0 when unknown)
    static_size: int = 0        # of the static block
    thread_static_size: int = 0
    fields: list = field(default_factory=list)
    methods: list = field(default_factory=list)
    declaring_index: int = -1

    @property
    def full_name(self) -> str:
        return "%s.%s" % (self.namespace, self.name) if self.namespace else self.name

    @property
    def is_interface(self) -> bool:
        return bool(self.flags & TYPE_INTERFACE)

    @property
    def kind(self) -> str:
        return "enum" if self.is_enum else "struct" if self.is_value_type else "interface" if self.is_interface \
            else "class"

    def field(self, name: str) -> FieldInfo:
        for f in self.fields:
            if f.name == name:
                return f
        raise Il2CppError("type %s has no field %s" % (self.full_name, name))

    def method(self, name: str, params: int | None = None) -> MethodInfo:
        found = [m for m in self.methods if m.name == name and (params is None or len(m.params) == params)]
        if not found:
            raise Il2CppError("type %s has no method %s" % (self.full_name, name))
        if len(found) > 1:
            raise Il2CppError("type %s has %d methods named %s; give the parameter count" %
                              (self.full_name, len(found), name))
        return found[0]


@dataclass(frozen=True)
class MetadataUsage:
    rva: int                    # the global in the module's data
    kind: str                   # USAGE_KINDS value
    index: int
    target: str                 # the type name, the method, "Type::field" or the string


# ====================================================================== global-metadata.dat
class Metadata:
    """The tables of global-metadata.dat that name types, fields and methods."""

    def __init__(self, data: bytes, path: str = ""):
        self.data = data
        self.path = path
        if len(data) < 8 or struct.unpack_from("<I", data, 0)[0] != MAGIC:
            raise Il2CppError("%s is not an IL2CPP metadata file (no 0xFAB11BAF magic; it may be encrypted)" %
                              (path or "the file"))
        self.version = struct.unpack_from("<i", data, 4)[0]
        layout = _LAYOUTS.get(self.version)
        if layout is None:
            raise Il2CppError("IL2CPP metadata version %d is not supported (supported: %s)" %
                              (self.version, ", ".join(str(v) for v in SUPPORTED_VERSIONS)))
        self.layout = layout
        step = 12 if layout.rows else 8
        need = 8 + step * len(layout.tables)
        if len(data) < need:
            raise Il2CppError("metadata header too short")
        self._tables = {}
        self._counts = {}
        for i, name in enumerate(layout.tables):
            off, size = struct.unpack_from("<ii", data, 8 + step * i)
            if layout.rows:
                self._counts[name] = struct.unpack_from("<I", data, 16 + step * i)[0]
            if off < 0 or size < 0 or off + size > len(data):
                raise Il2CppError("metadata table %s lies outside the file (offset 0x%X, size 0x%X)" %
                                  (name, off, size))
            self._tables[name] = (off, size)
        self.type_defs = self._rows("type_definitions", _TYPEDEF_24 if layout.old else _TYPEDEF)
        self.methods = self._rows("methods", layout.method)
        self.fields = self._rows("fields", _FIELD)
        self.params = self._rows("parameters", _PARAM)
        self.images = self._rows("images", _IMAGE)
        self.containers = self._rows("generic_containers", _CONTAINER)
        self.generic_params = self._rows("generic_parameters", _GENERIC_PARAM)
        self.field_defaults = {r[0]: r for r in self._rows("field_defaults", _FIELD_DEFAULT)}
        cols = layout.method_cols
        self._m = {c: cols.index(c) for c in cols}
        self._t = {c: i for i, c in enumerate([c for c, _ in layout.rows["type_definitions"]] if layout.rows
                                              else _TYPEDEF_COLS_24 if layout.old else _TYPEDEF_COLS)}
        self._strings: dict[int, str] = {}
        self._field_refs: list | None = None

    @classmethod
    def from_file(cls, path: str) -> "Metadata":
        if not os.path.isfile(path):
            raise Il2CppError("file not found: %s" % path)
        with open(path, "rb") as f:
            return cls(f.read(), path)

    def table(self, name: str) -> tuple[int, int]:
        return self._tables[name]

    def _index_letter(self, table: str) -> str:
        """Width of an index into a table: the smallest of 1, 2 and 4 bytes that fits its row count."""
        if table == "types":        # the count is in the binary; a row of "interfaces" is one type index
            size, count = self._tables["interfaces"][1], self._counts["interfaces"]
            width = size // count if count else 4
            letter = {1: "B", 2: "H", 4: "I"}.get(width)
            if letter is None:
                raise Il2CppError("metadata table interfaces has %d-byte rows, expected one type index" % width)
            return letter
        count = self._counts[table]
        return "B" if count <= 0xFF else "H" if count <= 0xFFFF else "I"

    def _narrow_rows(self, name: str) -> list:
        """Rows of a version 108 table; an index of all ones is -1 (none)."""
        letters = [w if w in "iIHB" or w.endswith("x") else self._index_letter(w) for _, w in self.layout.rows[name]]
        fmt = "<" + "".join(letters)
        off, size = self._tables[name]
        count, n = self._counts[name], struct.calcsize(fmt)
        if size != n * count:
            raise Il2CppError("metadata table %s has %d rows in 0x%X bytes, not the %d bytes per row this reader "
                              "expects of version %d" % (name, count, size, n, self.version))
        rows = list(struct.iter_unpack(fmt, self.data[off:off + size]))
        none = {"B": 0xFF, "H": 0xFFFF, "I": 0xFFFFFFFF}
        marks = [none[x] if w not in "iIHB" else None for x, (_, w) in zip(letters, self.layout.rows[name])
                 if not x.endswith("x")]
        return [tuple([-1 if v == m else v for v, m in zip(r, marks)]) for r in rows]

    def _rows(self, name: str, fmt: str) -> list:
        if self.layout.rows:
            return self._narrow_rows(name)
        off, size = self._tables[name]
        n = struct.calcsize(fmt)
        if size % n:
            raise Il2CppError("metadata table %s has size 0x%X, not a multiple of its %d-byte rows: the "
                              "layout differs from version %d as this reader knows it" % (name, size, n, self.version))
        return list(struct.iter_unpack(fmt, self.data[off:off + size]))

    def string(self, index: int) -> str:
        s = self._strings.get(index)
        if s is None:
            off, size = self._tables["strings"]
            if index < 0 or index >= size:
                raise Il2CppError("string index %d outside the string table" % index)
            end = self.data.find(b"\0", off + index, off + size)
            if end < 0:
                end = off + size
            s = self.data[off + index:end].decode("utf-8", "replace")
            self._strings[index] = s
        return s

    def string_literal(self, index: int) -> str:
        off, size = self._tables["string_literals"]
        doff, dsize = self._tables["string_literal_data"]
        row = 4 if self.layout.rows else 8
        if index < 0 or row * index + 8 > size:
            raise Il2CppError("string literal index %d outside the table" % index)
        if self.layout.rows:        # only the starts: a literal ends where the next one begins
            start, end = struct.unpack_from("<ii", self.data, off + 4 * index)
            length = max(end - start, 0)
        else:
            length, start = struct.unpack_from("<Ii", self.data, off + 8 * index)
        if start < 0 or start + length > dsize:
            raise Il2CppError("string literal %d lies outside its data" % index)
        return self.data[doff + start:doff + start + length].decode("utf-8", "replace")

    @property
    def string_literal_count(self) -> int:
        size = self._tables["string_literals"][1]
        return max(size // 4 - 1, 0) if self.layout.rows else size // 8

    @property
    def field_ref_count(self) -> int:
        return self._counts["field_refs"] if self.layout.rows else self._tables["field_refs"][1] // 8

    def field_ref(self, index: int) -> tuple[int, int]:
        """(type index into the binary's type table, field number in that type)."""
        if self.layout.rows:
            if self._field_refs is None:
                self._field_refs = self._narrow_rows("field_refs")
            if not 0 <= index < len(self._field_refs):
                raise Il2CppError("field reference %d outside the table" % index)
            return self._field_refs[index]
        off, size = self._tables["field_refs"]
        if index < 0 or 8 * index + 8 > size:
            raise Il2CppError("field reference %d outside the table" % index)
        return struct.unpack_from("<ii", self.data, off + 8 * index)

    def _packed(self, name: str, *indexes: str) -> list:
        """Rows of a version 108 table that end in one or two equally narrow indexes into the binary."""
        off, size = self._tables[name]
        count = self._counts[name]
        if not count:
            return []
        head = "<" + "".join(self._index_letter(t) for t in indexes)
        rest = size // count - struct.calcsize(head)
        tail = {"specs_both": {2: "BB", 4: "HH", 8: "II"}}.get(name, {1: "B", 2: "H", 4: "I"}).get(rest)
        if size % count or tail is None:
            raise Il2CppError("metadata table %s: %d rows in 0x%X bytes, which this reader does not know" %
                              (name, count, size))
        return list(struct.iter_unpack(head + tail, self.data[off:off + size]))

    def method_specs(self) -> list:
        """Version 108: (method, class arguments, method arguments), -1 for none, in spec order."""
        return [(m, c, -1) for m, c in self._packed("specs_class", "methods")] + \
               [(m, -1, a) for m, a in self._packed("specs_method", "methods")] + \
               self._packed("specs_both", "methods")

    def generic_method_rows(self) -> list:
        """Version 108: (spec, generic method pointer) pairs."""
        off, size = self._tables["generic_method_table"]
        count = self._counts["generic_method_table"]
        if size != 10 * count:
            raise Il2CppError("metadata table generic_method_table has %d rows in 0x%X bytes, not the 10 bytes per "
                              "row this reader knows" % (count, size))
        return [r[:2] for r in struct.iter_unpack("<IIH", self.data[off:off + size])]

    def usage_pairs(self) -> list:
        """Version 24: (slot in the binary's table of globals, encoded kind and index) pairs."""
        off, size = self._tables["usage_pairs"]
        return list(struct.iter_unpack("<II", self.data[off:off + size // 8 * 8]))

    def mcol(self, row: tuple, col: str):
        return row[self._m[col]]

    def tcol(self, row: tuple, col: str):
        return row[self._t[col]]

    # ------------------------------------------------------------ constants
    def _compressed_u32(self, pos: int) -> tuple[int, int]:
        d = self.data
        b = d[pos]
        if b & 0x80 == 0:
            return b, pos + 1
        if b & 0xC0 == 0x80:
            return ((b & 0x7F) << 8) | d[pos + 1], pos + 2
        if b & 0xE0 == 0xC0:
            return ((b & 0x3F) << 24) | (d[pos + 1] << 16) | (d[pos + 2] << 8) | d[pos + 3], pos + 4
        if b == 0xF0:
            return struct.unpack_from("<I", d, pos + 1)[0], pos + 5
        if b == 0xFE:
            return 0xFFFFFFFE, pos + 1
        if b == 0xFF:
            return 0xFFFFFFFF, pos + 1
        raise Il2CppError("bad compressed integer at metadata offset 0x%X" % pos)

    def _compressed_i32(self, pos: int) -> tuple[int, int]:
        v, pos = self._compressed_u32(pos)
        if v == 0xFFFFFFFF:
            return -0x80000000, pos
        return (-(v >> 1) - 1 if v & 1 else v >> 1), pos

    def default_value(self, data_index: int, type_code: int):
        """The constant stored at a default-value data index, for numbers, bool, char and strings;
        None for everything else."""
        off, size = self._tables["default_data"]
        if data_index < 0 or data_index >= size:
            return None
        pos = off + data_index
        d = self.data
        try:
            if type_code == T_BOOLEAN:
                return bool(d[pos])
            if type_code == T_I1:
                return struct.unpack_from("<b", d, pos)[0]
            if type_code == T_U1:
                return d[pos]
            if type_code == T_I2:
                return struct.unpack_from("<h", d, pos)[0]
            if type_code in (T_U2, T_CHAR):
                return struct.unpack_from("<H", d, pos)[0]
            if type_code == T_I4:
                return self._compressed_i32(pos)[0] if self.layout.compressed_defaults else \
                    struct.unpack_from("<i", d, pos)[0]
            if type_code == T_U4:
                return self._compressed_u32(pos)[0] if self.layout.compressed_defaults else \
                    struct.unpack_from("<I", d, pos)[0]
            if type_code == T_I8:
                return struct.unpack_from("<q", d, pos)[0]
            if type_code == T_U8:
                return struct.unpack_from("<Q", d, pos)[0]
            if type_code == T_R4:
                return struct.unpack_from("<f", d, pos)[0]
            if type_code == T_R8:
                return struct.unpack_from("<d", d, pos)[0]
            if type_code == T_STRING:
                if self.layout.compressed_defaults:
                    n, pos = self._compressed_i32(pos)
                else:
                    n, pos = struct.unpack_from("<i", d, pos)[0], pos + 4
                if n < 0 or pos + n > off + size:
                    return None
                return d[pos:pos + n].decode("utf-8", "replace")
        except (struct.error, IndexError):
            return None
        return None


# ====================================================================== GameAssembly.dll
class _Binary:
    """Il2CppCodeRegistration and Il2CppMetadataRegistration of a mapped GameAssembly.dll."""

    def __init__(self, image: PEImage, meta: Metadata):
        self.image = image
        self.meta = meta
        self.base = image.base
        self.img = image.img
        self._data_ranges = [(s.va, min(s.va + max(s.vsize, s.rsize), image.size_of_image))
                             for s in image.sections if not s.executable]
        self._find_code_registration()
        self._find_metadata_registration()

    # ------------------------------------------------------------ reads
    def ptr(self, rva: int) -> int:
        """The pointer stored at an RVA, as an RVA (0 for null; -1 when it points outside the image)."""
        v = struct.unpack_from("<Q", self.img, rva)[0]
        if v == 0:
            return 0
        r = v - self.base
        return r if 0 < r < len(self.img) else -1

    def u32(self, rva: int) -> int:
        return struct.unpack_from("<I", self.img, rva)[0]

    def _in_data(self, rva: int, n: int = 1) -> bool:
        return any(b <= rva and rva + n <= e for b, e in self._data_ranges)

    def _in_code(self, rva: int) -> bool:
        s = self.image.section_of(rva)
        return bool(s and s.executable)

    def _find_qwords(self, value: int):
        """RVAs of 8-byte aligned qwords in the data sections that hold 'value'."""
        needle = struct.pack("<Q", value & 0xFFFFFFFFFFFFFFFF)
        for b, e in self._data_ranges:
            pos = self.img.find(needle, b, e)
            while pos >= 0:
                if pos % 8 == 0:
                    yield pos
                pos = self.img.find(needle, pos + 1, e)

    def _cstring(self, rva: int, limit: int = 256) -> str | None:
        if rva <= 0 or rva >= len(self.img):
            return None
        end = self.img.find(b"\0", rva, rva + limit)
        if end < 0:
            return None
        try:
            return self.img[rva:end].decode("ascii")
        except UnicodeDecodeError:
            return None

    # ------------------------------------------------------------ code registration
    def _module_at(self, rva: int):
        """(name, method pointer count, method pointers RVA) of an Il2CppCodeGenModule, or None."""
        if not self._in_data(rva, 0x18):
            return None
        name = self._cstring(self.ptr(rva))
        if not name or name not in self._image_names:
            return None
        count = self.u32(rva + 8)
        ptrs = self.ptr(rva + 0x10)
        if ptrs < 0 or (count and not self._in_data(ptrs, 8 * count)):
            return None
        return name, count, ptrs

    def _find_code_registration(self) -> None:
        meta = self.meta
        image_names = [meta.string(r[0]) for r in meta.images]
        n = len(image_names)
        if n == 0:
            raise Il2CppError("the metadata lists no assemblies")
        wanted = self._image_names = set(image_names)
        # anchor: any module name string -> the module that names it -> its slot in the module array
        anchor_names = ["mscorlib.dll"] + [x for x in image_names if x != "mscorlib.dll"][:3]
        for anchor in anchor_names:
            needle = anchor.encode("ascii", "replace") + b"\0"
            pos = self.img.find(needle)
            while pos >= 0:
                if pos == 0 or self.img[pos - 1] == 0:
                    for mod in self._find_qwords(self.base + pos):
                        if self._module_at(mod) is None:
                            continue
                        for slot in self._find_qwords(self.base + mod):
                            if self._try_module_array(slot, n, wanted):
                                return
                pos = self.img.find(needle, pos + 1)
        raise Il2CppError("Il2CppCodeRegistration not found in %s: no array of %d code modules named like the "
                          "metadata's assemblies (the binary may be packed or of another IL2CPP version)" %
                          (os.path.basename(self.image.path) or "the image", n))

    def _try_module_array(self, slot: int, n: int, wanted: set) -> bool:
        """slot holds a pointer to one module; find the array start and the registration that points to it."""
        for k in range(n):
            start = slot - 8 * k
            if not self._in_data(start, 8 * n):
                break
            mods = {}
            for i in range(n):
                m = self._module_at(self.ptr(start + 8 * i))
                if m is None or m[0] not in wanted or m[0] in mods:
                    mods = None
                    break
                mods[m[0]] = (m[1], m[2])
            if not mods:
                continue
            for ref in self._find_qwords(self.base + start):
                if ref >= 8 and struct.unpack_from("<Q", self.img, ref - 8)[0] == n:
                    self.modules = mods
                    self.module_array_rva = start
                    self.code_registration_end = ref + 8
                    self._read_generic_method_pointers(ref)
                    return True
        return False

    def _read_generic_method_pointers(self, modules_field: int) -> None:
        """Il2CppCodeRegistration starts with: reversePInvokeWrapperCount, reversePInvokeWrappers,
        genericMethodPointersCount, genericMethodPointers. Its length differs between versions, so the
        start is found by checking that shape at each plausible distance before the module array field."""
        self.code_registration_rva = 0
        self.generic_method_pointers = (0, 0)
        for fields_before in (16, 15, 14, 17, 13, 18):
            start = modules_field - 8 * fields_before
            if start < 0 or not self._in_data(start, 0x20):
                continue
            rp_count, rp, gm_count = struct.unpack_from("<QQQ", self.img, start)
            gm = self.ptr(start + 0x18)
            if rp_count > 0x100000 or gm_count == 0 or gm_count > 0x1000000 or gm <= 0:
                continue
            if rp_count and self.ptr(start + 8) <= 0:
                continue
            if not self._in_data(gm, 8 * gm_count):
                continue
            sample = [self.ptr(gm + 8 * i) for i in range(min(gm_count, 64))]
            if all(p == 0 or (p > 0 and self._in_code(p)) for p in sample) and any(p > 0 for p in sample):
                self.code_registration_rva = start
                self.generic_method_pointers = (gm, gm_count)
                return

    # ------------------------------------------------------------ metadata registration
    def _find_metadata_registration(self) -> None:
        n = len(self.meta.type_defs)
        for pos in self._find_qwords(n):
            # fieldOffsetsCount, fieldOffsets, typeDefinitionsSizesCount, typeDefinitionsSizes
            if not self._in_data(pos - 0x50, 0x80):
                continue
            if struct.unpack_from("<Q", self.img, pos + 0x10)[0] != n:
                continue
            offsets, sizes = self.ptr(pos + 8), self.ptr(pos + 0x18)
            if offsets <= 0 or sizes <= 0 or not self._in_data(offsets, 8 * n) or not self._in_data(sizes, 8 * n):
                continue
            if self.meta.layout.rows:
                if self._narrow_registration(pos, offsets, sizes):
                    return
                continue
            start = pos - 0x50
            counts = struct.unpack_from("<Q8xQ8xQ8xQ8xQ", self.img, start)
            ptrs = [self.ptr(start + 8 + 0x10 * i) for i in range(5)]
            if any(c > 0x4000000 for c in counts) or any(p < 0 for p in ptrs) or counts[3] == 0 or ptrs[3] <= 0:
                continue
            self.metadata_registration_rva = start
            self.generic_classes = (ptrs[0], counts[0])
            self.generic_insts = (ptrs[1], counts[1])
            self.generic_method_table = (ptrs[2], counts[2])
            self.types = (ptrs[3], counts[3])
            self.method_specs = (ptrs[4], counts[4])
            self.field_offsets = offsets
            self.type_sizes = sizes
            self.usages = (self.ptr(pos + 0x28), struct.unpack_from("<Q", self.img, pos + 0x20)[0]) \
                if self.meta.layout.old else (0, 0)
            self.generic_row = self._generic_row_size()
            return
        raise Il2CppError("Il2CppMetadataRegistration not found in %s: no structure with %d field offset "
                          "tables and %d type sizes (does the metadata file belong to this binary?)" %
                          (os.path.basename(self.image.path) or "the image", n, n))

    def _generic_row_size(self) -> int:
        """Bytes per row of the generic method table: 16 with the adjustor thunk column, 12 before it."""
        table, count = self.generic_method_table
        nspecs, nptrs = self.method_specs[1], self.generic_method_pointers[1]
        for size in (16, 12):
            if table <= 0 or not self._in_data(table, size * count):
                continue
            rows = [struct.unpack_from("<ii", self.img, table + size * i) for i in range(min(count, 512))]
            if all(0 <= s < nspecs and -1 <= m < max(nptrs, 1) for s, m in rows):
                return size
        return 16

    def _narrow_registration(self, pos: int, offsets: int, sizes: int) -> bool:
        """Version 108: generic classes, generic insts and types come before the field offsets; the
        method specs and the generic method table are in the metadata file."""
        start = pos - 0x30
        counts = struct.unpack_from("<Q8xQ8xQ", self.img, start)
        ptrs = [self.ptr(start + 8 + 0x10 * i) for i in range(3)]
        if any(c == 0 or c > 0x4000000 for c in counts) or \
                any(p <= 0 or not self._in_data(p, 8 * c) for p, c in zip(ptrs, counts)):
            return False
        self.metadata_registration_rva = start
        self.generic_classes = (ptrs[0], counts[0])
        self.generic_insts = (ptrs[1], counts[1])
        self.types = (ptrs[2], counts[2])
        self.generic_method_table = self.method_specs = (0, 0)
        self.field_offsets = offsets
        self.type_sizes = sizes
        return True


# ====================================================================== the game
class Il2Cpp:
    """Types, fields and methods of an IL2CPP game. Build with from_files() or from_game()."""

    def __init__(self, image: PEImage, meta: Metadata):
        self.image = image
        self.meta = meta
        self.version = meta.version
        self.bin = _Binary(image, meta)
        self._type_names: dict[int, str] = {}
        self._raw_types: dict[int, tuple] = {}
        self._types: list[TypeInfo] | None = None
        self._by_name: dict[str, list[TypeInfo]] = {}
        self._method_starts: list[int] | None = None
        self._method_at: list = []
        self._generic_methods: list[GenericMethod] | None = None
        self._specs = meta.method_specs() if meta.layout.rows else None     # else in the binary
        self._usages: list[MetadataUsage] | None = None
        self._def_names: dict[int, str] = {}

    @classmethod
    def from_files(cls, game_assembly: str, metadata: str) -> "Il2Cpp":
        return cls(PEImage.from_file(game_assembly), Metadata.from_file(metadata))

    @classmethod
    def from_game(cls, path: str) -> "Il2Cpp":
        """From the game's folder or its exe: GameAssembly.dll next to the exe and
        <Game>_Data/il2cpp_data/Metadata/global-metadata.dat."""
        asm, meta = find_game_files(path)
        return cls.from_files(asm, meta)

    # ------------------------------------------------------------ Il2CppType
    def _type_at(self, rva: int) -> tuple[int, int, int]:
        """(data, type code, attrs) of the Il2CppType at an RVA."""
        t = self._raw_types.get(rva)
        if t is None:
            if rva <= 0 or rva + 12 > len(self.bin.img):
                raise Il2CppError("Il2CppType pointer outside the image (RVA 0x%X)" % max(rva, 0))
            data, bits = struct.unpack_from("<QI", self.bin.img, rva)
            t = (data, (bits >> 16) & 0xFF, bits & 0xFFFF)
            self._raw_types[rva] = t
        return t

    def _type_rva(self, type_index: int) -> int:
        table, count = self.bin.types
        if type_index < 0 or type_index >= count:
            raise Il2CppError("type index %d outside the type table (%d entries)" % (type_index, count))
        return self.bin.ptr(table + 8 * type_index)

    def raw_type(self, type_index: int) -> tuple[int, int, int]:
        return self._type_at(self._type_rva(type_index))

    def type_name(self, type_index: int) -> str:
        """C#-like name of an entry of the binary's type table ("float", "List<Item>", "Player[]")."""
        s = self._type_names.get(type_index)
        if s is None:
            s = self._name_of(self._type_rva(type_index), 0)
            self._type_names[type_index] = s
        return s

    def _definition_name(self, def_index: int) -> str:
        """Full name of a type definition; nested types as Namespace.Outer.Inner."""
        s = self._def_names.get(def_index)
        if s is None:
            meta = self.meta
            if def_index < 0 or def_index >= len(meta.type_defs):
                return "?"
            row = meta.type_defs[def_index]
            name = meta.string(meta.tcol(row, "name"))
            decl = meta.tcol(row, "declaring_type")
            if decl >= 0:
                outer = self.raw_type(decl)
                s = "%s.%s" % (self._definition_name(outer[0]), name) if outer[1] in (T_CLASS, T_VALUETYPE) else name
            else:
                ns = meta.string(meta.tcol(row, "namespace"))
                s = "%s.%s" % (ns, name) if ns else name
            self._def_names[def_index] = s
        return s

    def _generic_param_name(self, index: int) -> str:
        gp = self.meta.generic_params
        return self.meta.string(gp[index][1]) if 0 <= index < len(gp) else "T?"

    def _inst_args(self, inst_rva: int, depth: int) -> tuple:
        if inst_rva <= 0:
            return ()
        argc = self.bin.u32(inst_rva)
        argv = self.bin.ptr(inst_rva + 8)
        if argc > 64 or argv <= 0:
            return ()
        return tuple(self._name_of(self.bin.ptr(argv + 8 * i), depth + 1) for i in range(argc))

    def _name_of(self, rva: int, depth: int) -> str:
        if depth > 16 or rva <= 0:
            return "?"
        data, code, _attrs = self._type_at(rva)
        if code in _PRIMITIVES:
            return _PRIMITIVES[code]
        if code in (T_CLASS, T_VALUETYPE):
            return _strip_arity(self._definition_name(data))
        if code in (T_VAR, T_MVAR):
            return self._generic_param_name(data)
        if code == T_SZARRAY:
            return self._name_of(data - self.bin.base, depth + 1) + "[]"
        if code == T_PTR:
            return self._name_of(data - self.bin.base, depth + 1) + "*"
        if code == T_ARRAY:
            arr = data - self.bin.base
            if arr <= 0 or arr + 9 > len(self.bin.img):
                return "?[]"
            rank = self.bin.img[arr + 8]
            return "%s[%s]" % (self._name_of(self.bin.ptr(arr), depth + 1), "," * max(rank - 1, 0))
        if code == T_GENERICINST:
            gc = data - self.bin.base
            if gc <= 0 or gc + 0x18 > len(self.bin.img):
                return "?<>"
            d = self._generic_base(gc)
            base = _strip_arity(self._definition_name(d)) if d >= 0 else "?"
            args = self._inst_args(self.bin.ptr(gc + 8), depth)
            return "%s<%s>" % (base, ", ".join(args))
        return "type_0x%02X" % code

    def _generic_definition(self, type_index: int) -> int:
        """Type definition index behind a type table entry (through a generic instance), or -1."""
        data, code, _ = self.raw_type(type_index)
        if code in (T_CLASS, T_VALUETYPE):
            return data
        if code == T_GENERICINST:
            gc = data - self.bin.base
            if 0 < gc < len(self.bin.img) - 8:
                return self._generic_base(gc)
        return -1

    def _generic_base(self, gc: int) -> int:
        """Type definition index of the Il2CppGenericClass at an RVA, or -1. Version 24 stores the
        index, later ones a pointer to the definition's type."""
        if self.meta.layout.old:
            d = struct.unpack_from("<i", self.bin.img, gc)[0]
            return d if 0 <= d < len(self.meta.type_defs) else -1
        base_type = self.bin.ptr(gc)
        if base_type > 0:
            data, code, _ = self._type_at(base_type)
            if code in (T_CLASS, T_VALUETYPE):
                return data
        return -1

    # ------------------------------------------------------------ types
    @property
    def types(self) -> list[TypeInfo]:
        if self._types is None:
            self._build()
        return self._types

    def _build(self) -> None:
        meta, binary = self.meta, self.bin
        image_of = {}
        for row in meta.images:
            name = meta.string(row[0])
            for i in range(row[2], row[2] + row[3]):
                image_of[i] = name
        out = []
        self._method_at = []
        ntypes = len(meta.type_defs)
        for index, row in enumerate(meta.type_defs):
            col = lambda c, row=row: meta.tcol(row, c)   # noqa: E731
            full = self._definition_name(index)
            ns = meta.string(col("namespace"))
            decl = col("declaring_type")
            if decl >= 0:
                # a nested type has no namespace of its own: split the outer chain's namespace off
                outer_index = index
                while True:
                    d = meta.tcol(meta.type_defs[outer_index], "declaring_type")
                    if d < 0:
                        break
                    raw = self.raw_type(d)
                    if raw[1] not in (T_CLASS, T_VALUETYPE) or not 0 <= raw[0] < ntypes:
                        break
                    outer_index = raw[0]
                ns = meta.string(meta.tcol(meta.type_defs[outer_index], "namespace"))
            name = full[len(ns) + 1:] if ns and full.startswith(ns + ".") else full
            bitfield = col("bitfield")
            parent_index = col("parent")
            t = TypeInfo(index=index, namespace=ns, name=name, image=image_of.get(index, ""),
                         parent=self.type_name(parent_index) if parent_index >= 0 else "",
                         flags=col("flags"), token=col("token"), is_value_type=bool(bitfield & 1),
                         is_enum=bool(bitfield & 2),
                         declaring_index=self._generic_definition(decl) if decl >= 0 else -1)
            container = col("container")
            if 0 <= container < len(meta.containers):
                _owner, argc, _is_method, start = meta.containers[container]
                t.generic_params = tuple(self._generic_param_name(start + i) for i in range(argc))
            sizes = binary.ptr(binary.type_sizes + 8 * index)
            if sizes > 0:
                t.instance_size, _native, t.static_size, t.thread_static_size = struct.unpack_from(
                    "<IiII", binary.img, sizes)
            offsets = binary.ptr(binary.field_offsets + 8 * index)
            fstart = col("field_start")
            for i in range(col("field_count")):
                fname, ftype, ftoken = meta.fields[fstart + i]
                _data, code, attrs = self.raw_type(ftype)
                f = FieldInfo(name=meta.string(fname), type=self.type_name(ftype), offset=None,
                              is_static=bool(attrs & FIELD_STATIC), is_literal=bool(attrs & FIELD_LITERAL),
                              token=ftoken, type_code=code, value_type=_VALUE_TYPES.get(code, ""))
                if not f.is_literal and offsets > 0:
                    off = struct.unpack_from("<i", binary.img, offsets + 4 * i)[0]
                    if off == THREAD_STATIC:
                        f.is_thread_static = True
                    f.offset = off
                    if off == 0 and not f.is_static:
                        # no instance field sits in the object header: the binary gives no offset here,
                        # which is the case for generic classes (each instantiation has its own layout)
                        f.offset = None
                if f.is_literal:
                    d = meta.field_defaults.get(fstart + i)
                    if d is not None and d[2] >= 0:
                        f.default = meta.default_value(d[2], self.raw_type(d[1])[1])
                t.fields.append(f)
            module = binary.modules.get(t.image)
            mstart = col("method_start")
            for i in range(col("method_count")):
                mrow = meta.methods[mstart + i]
                mc = lambda c, mrow=mrow: meta.mcol(mrow, c)   # noqa: E731
                token, flags = mc("token"), mc("flags")
                rva = 0
                rid = token & 0x00FFFFFF
                if module and 0 < rid <= module[0]:
                    p = binary.ptr(module[1] + 8 * (rid - 1))
                    rva = p if p > 0 else 0
                pstart = mc("param_start")
                params = []
                for j in range(mc("param_count")):
                    pname, _ptoken, ptype = meta.params[pstart + j]
                    params.append((self.type_name(ptype), meta.string(pname)))
                m = MethodInfo(name=meta.string(mc("name")), rva=rva, return_type=self.type_name(mc("return_type")),
                               params=params, is_static=bool(flags & METHOD_STATIC),
                               is_virtual=bool(flags & METHOD_VIRTUAL), is_abstract=bool(flags & METHOD_ABSTRACT),
                               is_generic=mc("container") >= 0 or bool(t.generic_params),
                               slot=mc("slot") if mc("slot") != 0xFFFF else -1, token=token, index=mstart + i,
                               declaring=t.full_name)
                t.methods.append(m)
                if rva:
                    self._method_at.append((rva, m))
            out.append(t)
            self._by_name.setdefault(t.full_name, []).append(t)
        self._types = out
        self._method_at.sort(key=lambda x: x[0])
        self._method_starts = [x[0] for x in self._method_at]

    def type(self, name: str) -> TypeInfo:
        """A type by full name ("Game.Player", generics as "Game.Pool`1"); a name without a namespace
        works when it is unique."""
        types = self.types
        found = self._by_name.get(name)
        if not found:
            found = [t for t in types if t.name == name or _strip_arity(t.full_name) == name
                     or _strip_arity(t.name) == name]
        if not found:
            raise Il2CppError("no type named %s" % name)
        if len(found) > 1:
            raise Il2CppError("%d types are named %s: %s" % (len(found), name, ", ".join(
                "%s (%s)" % (t.full_name, t.image) for t in found[:8])))
        return found[0]

    def find_types(self, pattern: str) -> list[TypeInfo]:
        """Types whose full name matches a wildcard pattern (case-insensitive; a pattern without a
        wildcard matches as a substring)."""
        p = pattern.lower()
        if not any(c in p for c in "*?["):
            p = "*%s*" % p
        return [t for t in self.types if fnmatch.fnmatchcase(t.full_name.lower(), p)]

    def parents(self, t: TypeInfo) -> list[TypeInfo]:
        """The base classes of a type that are defined in the game's assemblies, nearest first."""
        out = []
        seen = {t.index}
        cur = t
        while True:
            pi = self.meta.tcol(self.meta.type_defs[cur.index], "parent")
            if pi < 0:
                break
            d = self._generic_definition(pi)
            if d < 0 or d in seen:
                break
            seen.add(d)
            cur = self.types[d]
            out.append(cur)
        return out

    def all_fields(self, t: TypeInfo) -> list[tuple[TypeInfo, FieldInfo]]:
        """Instance fields of a type including the inherited ones, by offset."""
        rows = [(owner, f) for owner in [t] + self.parents(t) for f in owner.fields
                if not f.is_static and not f.is_literal and f.offset is not None]
        return sorted(rows, key=lambda r: r[1].offset)

    # ------------------------------------------------------------ methods
    def method_at(self, rva: int) -> MethodInfo | None:
        """The method whose code starts at the highest address not above rva. Generic instances and
        runtime helpers have no entry, so check the distance (rva - method.rva) against the function."""
        self.types   # noqa: B018 (builds the index)
        i = bisect.bisect_right(self._method_starts, rva) - 1
        return self._method_at[i][1] if i >= 0 else None

    def methods_at(self, rva: int) -> list[MethodInfo]:
        """Every method whose code starts exactly at rva (identical bodies are folded into one)."""
        self.types   # noqa: B018
        i = bisect.bisect_left(self._method_starts, rva)
        out = []
        while i < len(self._method_at) and self._method_at[i][0] == rva:
            out.append(self._method_at[i][1])
            i += 1
        return out

    def method_by_index(self, index: int) -> MethodInfo | None:
        row = self.meta.methods[index] if 0 <= index < len(self.meta.methods) else None
        if row is None:
            return None
        decl = self.meta.mcol(row, "declaring")
        if not 0 <= decl < len(self.types):
            return None
        t = self.types[decl]
        i = index - self.meta.tcol(self.meta.type_defs[decl], "method_start")
        return t.methods[i] if 0 <= i < len(t.methods) else None

    @property
    def generic_methods(self) -> list[GenericMethod]:
        """Compiled instantiations of generic methods and of methods of generic classes
        (Il2CppMetadataRegistration.genericMethodTable). Reference-type arguments share one body, so
        several entries can have the same RVA."""
        if self._generic_methods is None:
            b = self.bin
            out = []
            table, count = b.generic_method_table
            specs, nspecs = b.method_specs
            ptrs, nptrs = b.generic_method_pointers
            if self._specs is not None:
                rows, nspecs = self.meta.generic_method_rows() if ptrs > 0 else [], len(self._specs)
            else:
                rows = [struct.unpack_from("<ii", b.img, table + b.generic_row * i)
                        for i in range(count if table > 0 and specs > 0 and ptrs > 0 else 0)]
            for spec_index, method_index in rows:
                if not (0 <= spec_index < nspecs and 0 <= method_index < nptrs):
                    continue
                rva = b.ptr(ptrs + 8 * method_index)
                if rva <= 0:
                    continue
                g = self._method_spec(spec_index, rva)
                if g is not None:
                    out.append(g)
            self._generic_methods = out
        return self._generic_methods

    def _method_spec(self, spec_index: int, rva: int) -> GenericMethod | None:
        """An Il2CppMethodSpec (method definition, class arguments, method arguments) as a GenericMethod."""
        b = self.bin
        specs, nspecs = b.method_specs
        insts, ninsts = b.generic_insts
        if self._specs is not None:
            if not 0 <= spec_index < len(self._specs):
                return None
            mdef, class_inst, method_inst = self._specs[spec_index]
        elif specs <= 0 or not 0 <= spec_index < nspecs:
            return None
        else:
            mdef, class_inst, method_inst = struct.unpack_from("<iii", b.img, specs + 12 * spec_index)
        m = self.method_by_index(mdef)
        if m is None:
            return None
        cargs = self._inst_args(b.ptr(insts + 8 * class_inst), 0) if 0 <= class_inst < ninsts else ()
        margs = self._inst_args(b.ptr(insts + 8 * method_inst), 0) if 0 <= method_inst < ninsts else ()
        return GenericMethod(m, cargs, margs, rva)

    def find_methods(self, pattern: str) -> list[MethodInfo]:
        """Methods whose "Namespace.Type::Name" matches a wildcard pattern (case-insensitive; without a
        wildcard: substring)."""
        p = pattern.lower()
        if not any(c in p for c in "*?["):
            p = "*%s*" % p
        return [m for t in self.types for m in t.methods if fnmatch.fnmatchcase(m.full_name.lower(), p)]

    # ------------------------------------------------------------ metadata usages
    def metadata_usages(self) -> list[MetadataUsage]:
        """The module globals through which code reaches classes, methods, fields and string literals.

        On disk each such global holds a token, (kind << 29) | (index << 1) | 1, that the game replaces
        with the real pointer the first time a function that uses it runs. This scans the writable
        data for 8-byte slots that decode to a valid token. A slot of other data can look like one, so
        confirm a global by the code that reads it before relying on it. In version 24 the metadata
        names every global, and one holds 0 until its code has run."""
        if self._usages is None:
            b, meta = self.bin, self.meta
            limits = {1: b.types[1], 2: b.types[1], 3: len(meta.methods), 4: meta.field_ref_count,
                      5: meta.string_literal_count, 6: len(self._specs) if self._specs is not None else
                      b.method_specs[1]}
            out = []
            if meta.layout.old:         # the metadata says which slot of the table of globals is what
                table, count = b.usages
                for slot, source in sorted(set(meta.usage_pairs())):
                    kind, index = source >> 29, source & 0x1FFFFFFF
                    if table > 0 and slot < count and kind in limits and index < limits[kind]:
                        out.append((b.ptr(table + 8 * slot), kind, index))
            for s in self.image.sections:
                if meta.layout.old or not s.writable or s.executable:
                    continue
                begin = (s.va + 7) & ~7
                end = min(s.va + min(s.vsize, s.rsize), self.image.size_of_image) & ~7
                if end <= begin:
                    continue
                for i, (v,) in enumerate(struct.iter_unpack("<Q", b.img[begin:end])):
                    if not v & 1 or v >> 32:
                        continue
                    kind, index = v >> 29, (v & 0x1FFFFFFF) >> 1
                    if kind not in limits or index >= limits[kind]:
                        continue
                    out.append((begin + 8 * i, kind, index))
            self._usages = [MetadataUsage(rva, USAGE_KINDS[kind], index, self._usage_target(kind, index))
                            for rva, kind, index in out]
        return self._usages

    def _usage_target(self, kind: int, index: int) -> str:
        try:
            if kind in (1, 2):
                return self.type_name(index)
            if kind == 3:
                m = self.method_by_index(index)
                return m.full_name if m else "?"
            if kind == 4:
                type_index, field_index = self.meta.field_ref(index)
                d = self._generic_definition(type_index)
                if d < 0:
                    return "?"
                fields = self.types[d].fields
                fname = fields[field_index].name if 0 <= field_index < len(fields) else "?"
                return "%s::%s" % (self.type_name(type_index), fname)
            if kind == 5:
                return self.meta.string_literal(index)
            if kind == 6:
                g = self._method_spec(index, 0)
                return g.full_name if g else "?"
        except (Il2CppError, struct.error, IndexError):
            pass
        return "?"

    def type_info_globals(self, t: TypeInfo | str) -> list[int]:
        """RVAs of the globals that hold the class pointer of a type. Pass a TypeInfo, or a C#-like
        type name for a generic instance ("Game.Singleton<Game.Player>")."""
        self.types   # noqa: B018
        name = _strip_arity(t.full_name) if isinstance(t, TypeInfo) else t
        if isinstance(t, TypeInfo) and t.generic_params:
            return []       # an open generic definition has no class of its own
        return [u.rva for u in self.metadata_usages() if u.kind == "type_info" and u.target == name]

    # ------------------------------------------------------------ text
    def describe(self) -> list[tuple[str, str]]:
        b = self.bin
        return [("metadata version", str(self.version)),
                ("module", self.image.describe()),
                ("assemblies", str(len(b.modules))),
                ("types", str(len(self.meta.type_defs))),
                ("methods", str(len(self.meta.methods))),
                ("fields", str(len(self.meta.fields))),
                ("code registration", "RVA 0x%X" % b.code_registration_rva if b.code_registration_rva else
                 "start not found (module array at RVA 0x%X)" % b.module_array_rva),
                ("metadata registration", "RVA 0x%X" % b.metadata_registration_rva),
                ("type table", "%d entries at RVA 0x%X" % (b.types[1], b.types[0])),
                ("static fields", "[[class pointer] + 0x%X] + field offset" % self.meta.layout.static_fields)]

    def format_type(self, t: TypeInfo, methods: bool = True, inherited: bool = False) -> str:
        head = "%s %s" % (t.kind, _strip_arity(t.full_name))
        if t.generic_params:
            head += "<%s>" % ", ".join(t.generic_params)
        if t.parent and t.parent not in ("object", "System.ValueType", "System.Enum"):
            head += " : %s" % t.parent
        lines = ["%s    // %s, type index %d, size 0x%X%s" % (
            head, t.image, t.index, t.instance_size,
            ", static block 0x%X" % t.static_size if t.static_size else "")]
        if inherited:
            for owner in reversed(self.parents(t)):
                rows = [f for f in owner.fields if not f.is_static and not f.is_literal]
                if rows:
                    lines.append("  // from %s" % _strip_arity(owner.full_name))
                    lines.extend("  " + f.describe() for f in rows)
        lines.extend("  " + f.describe() for f in t.fields)
        if methods and t.methods:
            lines.append("")
            for m in t.methods:
                lines.append("  %-14s %s" % ("0x%X" % m.rva if m.rva else "-", m.signature))
        return "\n".join(lines)


def _strip_arity(name: str) -> str:
    """Game.Pool`1 -> Game.Pool (also inside nested names)."""
    if "`" not in name:
        return name
    out, i = [], 0
    while i < len(name):
        if name[i] == "`":
            i += 1
            while i < len(name) and name[i].isdigit():
                i += 1
            continue
        out.append(name[i])
        i += 1
    return "".join(out)


def find_game_files(path: str) -> tuple[str, str]:
    """(GameAssembly.dll, global-metadata.dat) of a Unity IL2CPP game, from its folder or its exe."""
    folder = path if os.path.isdir(path) else os.path.dirname(os.path.abspath(path))
    asm = os.path.join(folder, "GameAssembly.dll")
    if not os.path.isfile(asm):
        raise Il2CppError("no GameAssembly.dll in %s (not a Unity IL2CPP game?)" % folder)
    for name in sorted(os.listdir(folder)):
        meta = os.path.join(folder, name, "il2cpp_data", "Metadata", "global-metadata.dat")
        if name.lower().endswith("_data") and os.path.isfile(meta):
            return asm, meta
    raise Il2CppError("no <Game>_Data/il2cpp_data/Metadata/global-metadata.dat in %s" % folder)


# ====================================================================== command line
def _load(args) -> Il2Cpp:
    if args.assembly or args.metadata:
        if not (args.assembly and args.metadata):
            raise Il2CppError("give both --assembly and --metadata, or --game")
        return Il2Cpp.from_files(args.assembly, args.metadata)
    game = args.game
    if not game:
        from . import profiles
        prof = profiles.active()
        game = getattr(prof, "exe", None) if prof else None
    if not game:
        raise Il2CppError("no game given: pass --game FOLDER_OR_EXE, or --assembly and --metadata")
    return Il2Cpp.from_game(game)


def cmd_il2cpp(args) -> int:
    from .util import print_kv, print_table
    game = _load(args)
    what = args.what
    if what == "info":
        print_kv(game.describe())
        rows = [[name, count, "0x%X" % ptrs] for name, (count, ptrs) in sorted(game.bin.modules.items())]
        print()
        print_table(["ASSEMBLY", "METHODS", "POINTERS"], rows)
        return 0
    if what == "types":
        found = game.find_types(args.name or "*")
        print_table(["TYPE", "KIND", "ASSEMBLY", "SIZE", "FIELDS", "METHODS"],
                    [[t.full_name, t.kind, t.image, "0x%X" % t.instance_size, len(t.fields), len(t.methods)]
                     for t in found])
        return 0 if found else 1
    if what == "type":
        if not args.name:
            raise Il2CppError("il2cpp type needs a type name")
        t = game.type(args.name)
        print(game.format_type(t, methods=not args.no_methods, inherited=args.inherited))
        globs = game.type_info_globals(t)
        if globs:
            print("\n  class pointer globals: %s" % ", ".join("RVA 0x%X" % g for g in globs))
        return 0
    if what == "methods":
        found = game.find_methods(args.name or "*")
        print_table(["RVA", "METHOD"], [["0x%X" % m.rva if m.rva else "-", "%s::%s" % (m.declaring, m.signature)]
                                        for m in found])
        return 0 if found else 1
    if what == "at":
        if not args.name:
            raise Il2CppError("il2cpp at needs an RVA")
        from .util import parse_hex
        rva = parse_hex(args.name)
        m = game.method_at(rva)
        if m is None:
            print("no method starts at or before RVA 0x%X" % rva)
            return 1
        fn = game.image.function_of(rva)
        inside = fn is not None and fn[0] <= m.rva
        print("RVA 0x%X is %s+0x%X  (%s)%s" % (rva, m.full_name, rva - m.rva, m.signature,
                                              "" if inside else "  [nearest method before it; not the same "
                                                                "function: a generic instance or a runtime helper]"))
        return 0
    if what == "dump":
        out = args.output
        if not out:
            raise Il2CppError("il2cpp dump needs -o FILE")
        with open(out, "w", encoding="utf-8", newline="\n") as f:
            f.write("// IL2CPP metadata version %d, %d types\n" % (game.version, len(game.types)))
            for t in game.types:
                f.write("\n" + game.format_type(t, methods=not args.no_methods) + "\n")
            if not args.no_methods:
                f.write("\n// generic method instances\n")
                for g in sorted(game.generic_methods, key=lambda g: g.rva):
                    f.write("0x%X %s\n" % (g.rva, g.full_name))
        print("wrote %s (%d types)" % (out, len(game.types)))
        return 0
    if what == "globals":
        # type_info: a class pointer; type: an Il2CppType; method / method_ref: a MethodInfo (method_ref is
        # one of a generic instance, e.g. the get_Instance of a Singleton<T> that static accessors use)
        rows = [[u.kind, "0x%X" % u.rva, u.target] for u in game.metadata_usages()
                if u.kind in ("type_info", "type", "method", "method_ref")
                and (not args.name or args.name.lower() in u.target.lower())]
        print_table(["KIND", "RVA", "TARGET"], rows)
        return 0 if rows else 1
    raise Il2CppError("unknown il2cpp command %s" % what)


def register_commands(subparsers) -> None:
    from .util import ExamplesFormatter
    p = subparsers.add_parser(
        "il2cpp", help="Unity IL2CPP: classes, field offsets and method addresses from the game's files",
        description="Static, read only: reads global-metadata.dat and GameAssembly.dll and lists every class with "
                    "its fields (name, type, offset) and methods (RVA). Supported metadata versions: %s." %
                    ", ".join(str(v) for v in SUPPORTED_VERSIONS),
        epilog="examples:\n"
               "  il2cpp info --game \"C:\\Games\\My Game\"\n"
               "  il2cpp types money --game \"C:\\Games\\My Game\\MyGame.exe\"\n"
               "  il2cpp type MyGame.Player --inherited --game ...     fields with offsets, methods with RVAs\n"
               "  il2cpp methods \"*Player::Take*\" --game ...\n"
               "  il2cpp at 0x5F3A10 --game ...                        which method an RVA belongs to\n"
               "  il2cpp globals Player --game ...                     globals that hold class and method pointers\n"
               "  il2cpp dump -o types.txt --game ...                  everything, as text\n",
        formatter_class=ExamplesFormatter)
    p.add_argument("what", choices=("info", "types", "type", "methods", "at", "globals", "dump"))
    p.add_argument("name", nargs="?", help="type name, wildcard pattern or RVA, depending on the command")
    p.add_argument("--game", help="the game's folder or exe (default: the profile's exe)")
    p.add_argument("--assembly", help="GameAssembly.dll (with --metadata, instead of --game)")
    p.add_argument("--metadata", help="global-metadata.dat")
    p.add_argument("--inherited", action="store_true", help="type: also list the fields of the base classes")
    p.add_argument("--no-methods", action="store_true", help="type, dump: fields only")
    p.add_argument("-o", "--output", help="dump: the file to write")
    p.set_defaults(func=cmd_il2cpp)


__all__ = ["FieldInfo", "GenericMethod", "Il2Cpp", "Il2CppError", "Metadata", "MetadataUsage", "MethodInfo",
           "OBJECT_HEADER", "STATIC_FIELDS_OFFSET", "SUPPORTED_VERSIONS", "TypeInfo", "cmd_il2cpp",
           "find_game_files", "register_commands"]
