"""Value types shared by every Paradox RE module.

ValueType names match the width steps of the sigs.ini resolve DSL (i8 u8 i16 u16 i32 u32) and extend
them with i64/u64/f32/f64. Each member knows its size, struct format, native type code (the integer
the C accelerator uses, see native/pre_native.h PRE_VT_*), and how to parse, format, pack and unpack
values. All encodings are little-endian.

Example:
    vt = ValueType.parse_name("float")      # ValueType.F32
    raw = vt.pack(vt.parse("12.5"))          # b'\\x00\\x00HA'
    vt.format(vt.unpack(raw))                # '12.5'
"""
from __future__ import annotations

import enum
import math
import struct

from .util import ParadoxError


class ValueTypeError(ParadoxError, ValueError):
    """A bad type name or a value that does not parse / fit. It is a ValueError for callers that
    catch those, and a ParadoxError so the command line prints it without a traceback."""


class ValueType(enum.Enum):
    # name = (native code, size, struct format, signed, float)
    I8 = (0, 1, "<b", True, False)
    U8 = (1, 1, "<B", False, False)
    I16 = (2, 2, "<h", True, False)
    U16 = (3, 2, "<H", False, False)
    I32 = (4, 4, "<i", True, False)
    U32 = (5, 4, "<I", False, False)
    I64 = (6, 8, "<q", True, False)
    U64 = (7, 8, "<Q", False, False)
    F32 = (8, 4, "<f", True, True)
    F64 = (9, 8, "<d", True, True)

    # -------------------------------------------------------------- properties
    @property
    def code(self) -> int:
        """Native type code (PRE_VT_* in native/pre_native.h)."""
        return self.value[0]

    @property
    def size(self) -> int:
        return self.value[1]

    @property
    def fmt(self) -> str:
        """struct format string, little-endian, e.g. '<i'."""
        return self.value[2]

    @property
    def signed(self) -> bool:
        return self.value[3]

    @property
    def is_float(self) -> bool:
        return self.value[4]

    @property
    def is_int(self) -> bool:
        return not self.value[4]

    @property
    def short(self) -> str:
        """Lower-case name used on the command line and in sigs.ini: 'i32', 'f64'."""
        return self.name.lower()

    @property
    def min(self) -> int | float:
        if self.is_float:
            return -math.inf
        return -(1 << (self.size * 8 - 1)) if self.signed else 0

    @property
    def max(self) -> int | float:
        if self.is_float:
            return math.inf
        return (1 << (self.size * 8 - 1)) - 1 if self.signed else (1 << (self.size * 8)) - 1

    @property
    def is_dsl_width(self) -> bool:
        """True for the widths the sigs.ini resolve DSL can read (i8 u8 i16 u16 i32 u32)."""
        return self.is_int and self.size <= 4

    def __str__(self) -> str:
        return self.short

    # -------------------------------------------------------------- lookup
    @classmethod
    def parse_name(cls, name: str) -> "ValueType":
        """Look a type up by short name or a common alias (case-insensitive):
        byte, short, int, long/int64, float, double, ptr/pointer (u64), dword, qword, ..."""
        key = name.strip().lower()
        key = _ALIASES.get(key, key)
        for vt in cls:
            if vt.short == key:
                return vt
        raise ValueTypeError("unknown value type %r (expected one of: %s)"
                         % (name, ", ".join(v.short for v in cls)))

    @classmethod
    def from_code(cls, code: int) -> "ValueType":
        for vt in cls:
            if vt.code == code:
                return vt
        raise ValueTypeError("unknown native type code %d" % code)

    @classmethod
    def names(cls) -> list[str]:
        return [v.short for v in cls]

    # -------------------------------------------------------------- conversion
    def parse(self, text: str) -> int | float:
        """Parse user text into a value of this type. Integers accept decimal, 0x-hex and a sign;
        floats accept anything float() does. Raises ValueError if the value does not fit."""
        t = text.strip().replace("_", "")
        if self.is_float:
            try:
                if t[:2].lower() == "0x" or t[:3].lower() in ("-0x", "+0x"):
                    v = float(int(t, 16))
                else:
                    v = float(t)
            except ValueError:
                raise ValueTypeError("%r is not a number" % text) from None
            if not math.isfinite(v) and t.lower().lstrip("+-") not in ("inf", "infinity", "nan"):
                # e.g. 1e400: float() overflows to inf silently; only an explicit inf/nan may be inf
                raise ValueTypeError("%s does not fit in %s" % (text, self.short))
            if self is ValueType.F32 and math.isfinite(v) and abs(v) > 3.4028234663852886e38:
                raise ValueTypeError("%s does not fit in f32" % text)
            return v
        neg = t.startswith("-")
        body = t[1:] if t[:1] in "+-" else t
        if not body:
            raise ValueTypeError("empty number")
        try:
            v = int(body, 16) if body[:2].lower() == "0x" else int(body, 10)
        except ValueError:
            # allow "12.0" for integer types when it is integral
            try:
                f = float(body)
            except ValueError:
                raise ValueTypeError("%r is not a number" % text) from None
            if not math.isfinite(f) or not f.is_integer():
                raise ValueTypeError("%s is not an integer" % text) from None
            v = int(f)
        v = -v if neg else v
        return self.check(v)

    def check(self, v: int | float) -> int | float:
        """Validate the range of an integer value (floats pass through). Returns v."""
        if self.is_int:
            if not isinstance(v, int):
                if isinstance(v, float) and v.is_integer():
                    v = int(v)
                else:
                    raise ValueTypeError("%r is not an integer" % (v,))
            if not (self.min <= v <= self.max):
                raise ValueTypeError("%d does not fit in %s (%d..%d)" % (v, self.short, self.min, self.max))
        return v

    def wrap(self, v: int) -> int:
        """Wrap an integer into this type's range (two's complement), e.g. u8.wrap(-1) == 255."""
        if self.is_float:
            return v
        bits = self.size * 8
        v &= (1 << bits) - 1
        if self.signed and v >= 1 << (bits - 1):
            v -= 1 << bits
        return v

    def pack(self, v: int | float) -> bytes:
        return struct.pack(self.fmt, self.check(v) if self.is_int else float(v))

    def unpack(self, data: bytes, offset: int = 0) -> int | float:
        return struct.unpack_from(self.fmt, data, offset)[0]

    def format(self, v: int | float, hex: bool = False) -> str:  # noqa: A002 - mirrors CLI flag
        """Human readable value. Floats use repr-style shortest round-trip text (f32 values are
        first rounded to single precision so 0.1f prints as 0.1); integers in decimal or 0x-hex."""
        if self.is_float:
            if self is ValueType.F32 and math.isfinite(v):
                return _shortest_f32(v)
            return repr(float(v))
        if hex:
            return ("-0x%X" % -v) if v < 0 else ("0x%X" % v)
        return str(int(v))


_ALIASES = {
    "byte": "u8", "char": "i8", "int8": "i8", "uint8": "u8", "bool": "u8",
    "short": "i16", "int16": "i16", "uint16": "u16", "word": "u16",
    "int": "i32", "int32": "i32", "uint32": "u32", "dword": "u32", "uint": "u32",
    "long": "i64", "int64": "i64", "longlong": "i64", "uint64": "u64", "qword": "u64",
    "ptr": "u64", "pointer": "u64",
    "float": "f32", "single": "f32", "float32": "f32",
    "double": "f64", "float64": "f64",
}


def _shortest_f32(v: float) -> str:
    """Shortest decimal text that round-trips through single precision."""
    target = struct.pack("<f", v)
    for digits in range(1, 10):
        s = "%.*g" % (digits, v)
        if struct.pack("<f", float(s)) == target:
            return repr(float(s))
    return repr(struct.unpack("<f", target)[0])


INT_TYPES = tuple(v for v in ValueType if v.is_int)
FLOAT_TYPES = tuple(v for v in ValueType if v.is_float)
DSL_WIDTHS = tuple(v for v in ValueType if v.is_dsl_width)
