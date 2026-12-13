"""Tests of paradox_re.types (ValueType)."""
import math
import os
import re
import struct
import unittest

import helpers  # noqa: F401  (sys.path + safety setup)
from paradox_re.types import DSL_WIDTHS, FLOAT_TYPES, INT_TYPES, ValueType


class ValueTypeTests(unittest.TestCase):
    def test_sizes_and_formats(self):
        expect = {"i8": 1, "u8": 1, "i16": 2, "u16": 2, "i32": 4, "u32": 4, "i64": 8, "u64": 8,
                  "f32": 4, "f64": 8}
        self.assertEqual({v.short: v.size for v in ValueType}, expect)
        for v in ValueType:
            self.assertEqual(struct.calcsize(v.fmt), v.size, v)
            self.assertTrue(v.fmt.startswith("<"), v)

    def test_groups(self):
        self.assertEqual(len(INT_TYPES), 8)
        self.assertEqual(FLOAT_TYPES, (ValueType.F32, ValueType.F64))
        self.assertEqual([v.short for v in DSL_WIDTHS], ["i8", "u8", "i16", "u16", "i32", "u32"])

    def test_native_codes_match_header(self):
        """ValueType.code must equal the PRE_VT_* defines of native/pre_native.h."""
        with open(os.path.join(helpers.NATIVE_DIR, "pre_native.h"), encoding="ascii") as f:
            defs = dict(re.findall(r"#define PRE_VT_([A-Z0-9]+)\s+(\d+)", f.read()))
        defs.pop("COUNT")
        self.assertEqual({k.lower(): int(v) for k, v in defs.items()},
                         {v.short: v.code for v in ValueType})
        for v in ValueType:
            self.assertIs(ValueType.from_code(v.code), v)

    def test_parse_name_and_aliases(self):
        self.assertIs(ValueType.parse_name("F32"), ValueType.F32)
        self.assertIs(ValueType.parse_name(" float "), ValueType.F32)
        self.assertIs(ValueType.parse_name("double"), ValueType.F64)
        self.assertIs(ValueType.parse_name("int"), ValueType.I32)
        self.assertIs(ValueType.parse_name("dword"), ValueType.U32)
        self.assertIs(ValueType.parse_name("byte"), ValueType.U8)
        self.assertIs(ValueType.parse_name("ptr"), ValueType.U64)
        with self.assertRaises(ValueError):
            ValueType.parse_name("i128")

    def test_ranges(self):
        self.assertEqual((ValueType.I8.min, ValueType.I8.max), (-128, 127))
        self.assertEqual((ValueType.U16.min, ValueType.U16.max), (0, 65535))
        self.assertEqual(ValueType.U64.max, 2 ** 64 - 1)
        self.assertEqual(ValueType.F32.max, math.inf)

    def test_parse_values(self):
        self.assertEqual(ValueType.I32.parse("-42"), -42)
        self.assertEqual(ValueType.U32.parse("0x10"), 16)
        self.assertEqual(ValueType.I16.parse("1_000"), 1000)
        self.assertEqual(ValueType.I32.parse("12.0"), 12)
        self.assertEqual(ValueType.F64.parse("1e3"), 1000.0)
        self.assertEqual(ValueType.F32.parse("0x10"), 16.0)
        for vt, text in ((ValueType.U8, "256"), (ValueType.I8, "-129"), (ValueType.U32, "-1"),
                         (ValueType.I32, "1.5"), (ValueType.F32, "1e39"), (ValueType.I32, "abc")):
            with self.assertRaises(ValueError, msg="%s %s" % (vt, text)):
                vt.parse(text)

    def test_pack_unpack_round_trip(self):
        samples = {ValueType.I8: [-128, -1, 0, 127], ValueType.U8: [0, 255],
                   ValueType.I16: [-32768, 32767], ValueType.U16: [0, 65535],
                   ValueType.I32: [-2 ** 31, 2 ** 31 - 1], ValueType.U32: [0, 2 ** 32 - 1],
                   ValueType.I64: [-2 ** 63, 2 ** 63 - 1], ValueType.U64: [0, 2 ** 64 - 1],
                   ValueType.F32: [0.0, -1.5, 61.25], ValueType.F64: [12345.5, -0.1, 1e300]}
        for vt, vals in samples.items():
            for v in vals:
                raw = vt.pack(v)
                self.assertEqual(len(raw), vt.size)
                self.assertEqual(vt.unpack(raw), v, vt)
                self.assertEqual(vt.unpack(b"\xAA" + raw, 1), v, vt)
        with self.assertRaises(ValueError):
            ValueType.U8.pack(300)

    def test_wrap(self):
        self.assertEqual(ValueType.U8.wrap(-1), 255)
        self.assertEqual(ValueType.I8.wrap(200), -56)
        self.assertEqual(ValueType.U32.wrap(2 ** 32 + 5), 5)

    def test_format(self):
        self.assertEqual(ValueType.F32.format(struct.unpack("<f", struct.pack("<f", 0.1))[0]), "0.1")
        self.assertEqual(ValueType.F64.format(12345.5), "12345.5")
        self.assertEqual(ValueType.I32.format(-5), "-5")
        self.assertEqual(ValueType.U32.format(255, hex=True), "0xFF")
        self.assertEqual(ValueType.I32.format(-255, hex=True), "-0xFF")
        self.assertEqual(str(ValueType.U16), "u16")


if __name__ == "__main__":
    unittest.main()
