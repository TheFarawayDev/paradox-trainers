"""Address expressions shared with the C++ engine (engine/tests/data/expressions.json).

The same file drives engine/tests/test_expr.cpp, so both evaluators agree on the grammar, the
64-bit arithmetic, ${} references and the parse error messages. SharedEnv mirrors LiveContext
(cheatfile.py): it resolves signatures and modules case-insensitively, reads 8-byte pointers from a
fake memory, and evaluates ${value} by reading the referenced value's typed integer, with the same
memoised address lookup and cycle detection.
"""
import json
import os
import struct
import unittest

import helpers  # noqa: F401  (puts the package on the path)
from paradox_re.cheatfile import AddressError, parse_address

TOOL_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO = os.path.dirname(os.path.dirname(TOOL_ROOT))
SHARED = os.path.join(REPO, "engine", "tests", "data", "expressions.json")
MASK = (1 << 64) - 1
FORMATS = {"i8": "<b", "u8": "<B", "i16": "<h", "u16": "<H", "i32": "<i", "u32": "<I", "i64": "<q", "u64": "<Q",
           "f32": "<f", "f64": "<d", "bool": "<B"}


def num(text: str) -> int:
    """'0x..' or decimal (may be negative), modulo 2^64."""
    t = text.strip()
    neg = t.startswith("-")
    if neg:
        t = t[1:]
    v = int(t, 16) if t[:2].lower() == "0x" else int(t)
    return (-v if neg else v) & MASK


class SharedEnv:
    def __init__(self, env: dict):
        self.sigs = {k.lower(): num(v) for k, v in env.get("signatures", {}).items()}
        self.mods = {k.lower(): num(v) for k, v in env.get("modules", {}).items()}
        self.mem: dict[int, int] = {}
        for m in env.get("memory", []):
            at = num(m["address"])
            data = struct.pack("<Q", num(m["u64"])) if "u64" in m else bytes.fromhex(m["bytes"])
            for i, b in enumerate(data):
                self.mem[at + i] = b
        self.values = env.get("values", {})
        self._addr: dict[str, int] = {}
        self._stack: list[str] = []

    def read(self, addr: int, n: int) -> bytes:
        try:
            return bytes(self.mem[addr + i] for i in range(n))
        except KeyError:
            raise AddressError("cannot read %d bytes at 0x%X" % (n, addr)) from None

    # the environment of Expr.evaluate
    def sig(self, name: str) -> int:
        if name.lower() not in self.sigs:
            raise AddressError("signature %s is not in the sigs.ini file" % name)
        return self.sigs[name.lower()]

    def module(self, name: str) -> int:
        if name.lower() not in self.mods:
            raise AddressError("module %s is not loaded" % name)
        return self.mods[name.lower()]

    def read_raw(self, addr: int, n: int):
        try:
            return self.read(addr, n)
        except AddressError:
            return None

    def read_ptr(self, addr: int) -> int:
        return struct.unpack("<Q", self.read(addr, 8))[0]

    def address(self, name: str) -> int:
        if name in self._addr:
            return self._addr[name]
        if name in self._stack:
            raise AddressError("${} cycle: %s" % " -> ".join(self._stack + [name]))
        v = self.values.get(name)
        if not isinstance(v, dict):
            raise AddressError("no value %s" % name)
        self._stack.append(name)
        try:
            a = parse_address(v.get("address", "")).evaluate(self)
        finally:
            self._stack.pop()
        self._addr[name] = a
        return a

    def value(self, name: str) -> int:
        v = self.values.get(name)
        if not isinstance(v, dict) or v.get("type") not in FORMATS:
            raise AddressError("no value %s" % name)
        t = v["type"]
        fmt = FORMATS[t]
        x = struct.unpack(fmt, self.read(self.address(name), struct.calcsize(fmt)))[0]
        if isinstance(x, float):
            raise AddressError("${%s} is a float value" % name)
        return x


class SharedExpressionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with open(SHARED, encoding="utf-8") as f:
            cls.data = json.load(f)

    def test_cases(self):
        cases = self.data["cases"]
        self.assertGreater(len(cases), 50)
        for case in cases:
            expr = case["expr"]
            with self.subTest(expr=expr):
                env = SharedEnv(self.data["environment"])
                if "result" in case:
                    self.assertEqual(parse_address(expr).evaluate(env), num(case["result"]))
                elif case["error"] == "parse":
                    with self.assertRaises(AddressError) as cm:
                        parse_address(expr)
                    self.assertEqual(str(cm.exception), case["message"])
                else:
                    self.assertEqual(case["error"], "eval")
                    e = parse_address(expr)          # parses fine ...
                    with self.assertRaises(AddressError):
                        e.evaluate(env)              # ... and fails when evaluated


if __name__ == "__main__":
    unittest.main()
