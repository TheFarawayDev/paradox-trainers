"""Cheat files: the data a Paradox trainer engine reads to build its menu (docs/platform/CHEAT_FILE.md).

A cheat file (trainer.json) names memory locations ("values", built from sigs.ini signatures with
address expressions) and the menu entries ("cheats") that act on them. This module reads, edits,
validates and evaluates such files; the 'cheats' command is its front end:

    cheats init      create trainer.json for a game (from a profile or -p/--exe/--sigs)
    cheats add-value add a named value:   cheats add-value treasury -t f64 --address "[g_game]+0x88"
    cheats add       add a menu entry:    cheats add freeze_treasury --control toggle --action freeze ...
    cheats remove    remove cheats (or values with --value)
    cheats list      the values and cheats as tables
    cheats suggest   propose cheats for a value from its name and type (--apply writes them)
    cheats check     every validation rule, signatures resolved against the exe on disk and, with
                     -p, every value evaluated in the running game (read only)
    cheats schema    print the JSON Schema of the format (docs/platform/cheatfile.schema.json)

Python API:

    cf = CheatFile.load("trainer.json")          # key order, number text and x_ keys are kept
    cf.doc["values"]["gold"] = {"type": "i32", "address": "[g_session]+0x28"}
    cf.save()                                     # 2-space indented JSON, trailing newline
    problems = validate(cf.doc, sigs=SigsFile.load(cf.sigs_path))
    parse_address("[[g_game]+game_off_world]+${player_index}*56")   # -> Expr

Address expressions (spec "values"): numbers (0x1F0 or decimal 16), signature names, module names
(target.exe, 'My Game.exe' in single quotes when the name has spaces), [expr] reads an 8-byte
pointer, ${value} is the current integer value of another value, + - * and parentheses with the
usual precedence, unary minus.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import re
import struct
import sys
import time
from dataclasses import dataclass

from .util import ExamplesFormatter, ParadoxError, fmt_addr, fmt_hex, format_table, print_table, warn

FORMAT = 1
TYPES = ("i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "f32", "f64", "bool")
CONTROLS = ("toggle", "number", "slider", "button", "select")
ACTIONS = ("freeze", "set", "bits", "patch", "multiply", "add", "plugin")
MULTIPLAYER = ("blocked", "local", "plugin")
# The one set of categories every trainer uses, in menu order. A cheat file lists the ones it has
# cheats for, with exactly these ids and names, in this order (the engine has the same table:
# standardCategories() in engine/include/paradox/cheatfile.h).
STANDARD_CATEGORIES = (("player", "Player"), ("money", "Money and resources"), ("items", "Items and equipment"),
                       ("units", "Units and vehicles"), ("world", "World"), ("game", "Game"))
STANDARD_CATEGORY_IDS = tuple(i for i, _n in STANDARD_CATEGORIES)
STANDARD_CATEGORY_NAMES = dict(STANDARD_CATEGORIES)
DEFAULT_AUTHOR = "thefarawaydev"
DEFAULT_VERSION = "0.1.0"

# (control, action) -> (required extra keys, optional extra keys); "plugin" works with any control
COMBOS: dict[tuple[str, str], tuple[tuple[str, ...], tuple[str, ...]]] = {
    ("toggle", "freeze"): (("value",), ("to",)),
    ("toggle", "set"): (("value", "on", "off"), ()),
    ("toggle", "bits"): (("value", "mask"), ()),
    # "bytes" for a plain patch, or "cave" (and optionally "value") for a patch with a code cave
    ("toggle", "patch"): (("site", "original"), ("bytes", "cave", "value")),
    ("number", "set"): (("value", "min", "max", "step"), ()),
    ("slider", "set"): (("value", "min", "max", "step"), ()),
    ("slider", "multiply"): (("value", "min", "max", "step"), ()),
    ("button", "add"): (("value", "amount"), ()),
    ("button", "set"): (("value", "to"), ()),
    ("select", "set"): (("value", "options"), ()),
}
for _c in CONTROLS:
    COMBOS[(_c, "plugin")] = (("plugin_command",), ("args",))
CHEAT_BASE = ("id", "name", "category", "control", "action")
CHEAT_OPTIONAL = ("description", "hotkey", "part_of", "requires", "warning")
# key order of a cheat written by the tools
CHEAT_ORDER = CHEAT_BASE + ("value", "to", "on", "off", "mask", "site", "bytes", "original", "cave", "min", "max",
                            "step", "amount", "options", "plugin_command", "args") + CHEAT_OPTIONAL
NUMBER_KEYS = ("to", "on", "off", "min", "max", "step", "amount")
# patches with a code cave (CHEAT_FILE.md); the engine has the same limits (paradox/cheatfile.h)
CAVE_MIN_STEAL, CAVE_MAX_STEAL, CAVE_MAX_CODE = 5, 32, 512


def parse_cave(text: str):
    """The "cave" text of a patch as a list of tokens: ("byte", n), ("site", n) or ("slot", 0); a
    site or slot token stands for the four bytes of a rel32 and is listed four times. None when
    malformed."""
    out = []
    for w in text.split(" "):
        if not w:
            continue
        if w == "slot":
            out += [("slot", 0)] * 4
            continue
        if re.fullmatch(r"@[0-9]{1,2}", w):
            out.append(("sitebyte", int(w[1:])))
            continue
        m = re.fullmatch(r"site([+-])(0[xX][0-9A-Fa-f]{1,8}|[0-9]{1,8})", w)
        if m:
            n = int(m.group(2), 0) if m.group(2)[:2].lower() == "0x" else int(m.group(2))
            out += [("site", -n if m.group(1) == "-" else n)] * 4
            continue
        if re.fullmatch(r"[0-9A-Fa-f]{2}", w):
            out.append(("byte", int(w, 16)))
            continue
        return None
    return out or None


def original_matches(pattern: str, have: bytes) -> bool:
    """Whether 'have' is what a patch's "original" (hex bytes and ??) spells."""
    toks = pattern.replace(" ", "")
    toks = [toks[i:i + 2] for i in range(0, len(toks), 2)]
    return len(toks) == len(have) and all(t == "??" or int(t, 16) == b for t, b in zip(toks, have))


def build_cave(tokens, cave: int, site: int, actual: bytes = b"", slot_offset: int = 0x1000) -> bytes:
    """The bytes of a cave at 'cave' for a patch at 'site' (the engine's buildPatchCave); 'actual'
    are the bytes found at the site, which @N copies."""
    out = bytearray()
    i = 0
    while i < len(tokens):
        kind, n = tokens[i]
        if kind in ("byte", "sitebyte"):
            out.append(n if kind == "byte" else (actual[n] if n < len(actual) else 0xCC))
            i += 1
            continue
        target = cave + slot_offset if kind == "slot" else site + n
        out += ((target - (cave + len(out) + 4)) & 0xFFFFFFFF).to_bytes(4, "little")
        i += 4
    return bytes(out)

TOP_KEYS = ("format", "game", "trainer", "signatures", "values", "categories", "cheats")
GAME_REQUIRED = ("id", "name", "process")
GAME_OPTIONAL = ("module", "steam_appid", "epic_id", "gog_id", "builds")
TRAINER_REQUIRED = ("version", "author")
TRAINER_OPTIONAL = ("updated", "multiplayer", "plugin")
BUILD_REQUIRED = ("pe_timestamp", "size_of_image")
BUILD_OPTIONAL = ("label",)

# regular expressions (ECMA-262 compatible: the same text is used in the JSON Schema)
RE_GAME_ID = r"^[a-z0-9][a-z0-9-]*$"
RE_ID = r"^[a-z][a-z0-9_]*$"
RE_NAME = r"^[A-Za-z_][A-Za-z0-9_]*$"
RE_TEXT = r"^[ -~]*$"                                    # printable ASCII
RE_EXE = r'^[^\\/:*?"<>|]+\.[eE][xX][eE]$'
RE_MODULE = r'^[^\\/:*?"<>|]+\.([eE][xX][eE]|[dD][lL][lL])$'
RE_HEX32 = r"^0x[0-9A-Fa-f]{1,8}$"
RE_VERSION = r"^[0-9]+\.[0-9]+\.[0-9]+$"
RE_DATE = r"^[0-9]{4}-[0-9]{2}-[0-9]{2}$"
RE_PLUGIN = r"^[A-Za-z0-9_-]+$"
RE_BYTES = r"^[0-9A-Fa-f]{2}( ?[0-9A-Fa-f]{2})*$"
_CAVE_TOKEN = r"(?:[0-9A-Fa-f]{2}|slot|@[0-9]{1,2}|site[+-](?:0[xX][0-9A-Fa-f]{1,8}|[0-9]{1,8}))"
RE_ORIGINAL = r"^(?:[0-9A-Fa-f]{2}|\?\?)( ?(?:[0-9A-Fa-f]{2}|\?\?))*$"
RE_CAVE = r"^ *%s(?: +%s)* *$" % (_CAVE_TOKEN, _CAVE_TOKEN)
RE_EXTRA = r"^x_"
HOTKEY_KEYS = (["F%d" % i for i in range(1, 25)] + [chr(c) for c in range(ord("A"), ord("Z") + 1)]
               + [str(d) for d in range(10)] + ["Num%d" % d for d in range(10)]
               + ["NumAdd", "NumSub", "NumMul", "NumDiv", "NumDot", "Insert", "Delete", "Home", "End",
                  "PageUp", "PageDown", "Up", "Down", "Left", "Right", "Space", "Tab", "Backspace",
                  "Enter", "Pause"])
RE_HOTKEY = r"^((Ctrl|Shift|Alt)\+){0,3}(%s)$" % "|".join(sorted(HOTKEY_KEYS, key=lambda k: -len(k)))

_JSON_SAFE_INT = 1 << 53


class CheatFileError(ParadoxError):
    """A cheat file cannot be read, written or edited."""


# ================================================================== JSON with preserved layout
class JsonFloat(float):
    """A float parsed from a file; remembers its text so '1e15' is written back as '1e15'."""

    def __new__(cls, text: str):
        obj = float.__new__(cls, text)
        obj.text = text
        return obj


def _no_duplicates(pairs):
    out = {}
    for k, v in pairs:
        if k in out:
            raise CheatFileError('duplicate key "%s" in a JSON object' % k)
        out[k] = v
    return out


def loads(text: str) -> object:
    """Parse cheat file JSON: key order kept, float text kept, duplicate keys rejected."""
    try:
        return json.loads(text, object_pairs_hook=_no_duplicates, parse_float=JsonFloat,
                          parse_constant=_bad_constant)
    except json.JSONDecodeError as e:
        raise CheatFileError("not valid JSON: %s (line %d, column %d)" % (e.msg, e.lineno, e.colno)) from None


def _bad_constant(name: str):
    raise CheatFileError("not valid JSON: %s is not a number" % name)


def _fmt_float(v: float) -> str:
    if isinstance(v, JsonFloat):
        return v.text
    if not math.isfinite(v):
        raise CheatFileError("cannot write %r to JSON" % v)
    if v.is_integer() and abs(v) < 1e16:
        return str(int(v))
    return repr(v)


def dumps(obj, level: int = 0) -> str:
    """JSON text in the layout of json.dumps(obj, indent=2) (ASCII, ', ' / ': ' separators), with
    the original text of parsed floats. Files in this layout round-trip byte for byte."""
    pad = "  " * (level + 1)
    end = "  " * level
    if isinstance(obj, dict):
        if not obj:
            return "{}"
        items = ["%s%s: %s" % (pad, json.dumps(str(k)), dumps(v, level + 1)) for k, v in obj.items()]
        return "{\n" + ",\n".join(items) + "\n" + end + "}"
    if isinstance(obj, (list, tuple)):
        if not obj:
            return "[]"
        return "[\n" + ",\n".join(pad + dumps(v, level + 1) for v in obj) + "\n" + end + "]"
    if obj is None:
        return "null"
    if obj is True:
        return "true"
    if obj is False:
        return "false"
    if isinstance(obj, int):
        return str(int(obj))
    if isinstance(obj, float):
        return _fmt_float(obj)
    if isinstance(obj, str):
        return json.dumps(obj)
    raise CheatFileError("cannot write %s to JSON" % type(obj).__name__)


# ================================================================== address expressions
class AddressError(ParadoxError):
    """An address expression has bad syntax or cannot be evaluated."""


_NUM = re.compile(r"0[xX][0-9A-Fa-f]+|[0-9]+")
_IDENT = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
_REF = re.compile(r"\$\{([A-Za-z_][A-Za-z0-9_]*)\}")
_RUN = re.compile(r"[A-Za-z0-9_.\-]+")
_MOD_SUFFIX = re.compile(r"\.(?:exe|dll)", re.I)
_NAME_CHAR = re.compile(r"[A-Za-z0-9_]")


def _tokens(text: str) -> list[tuple[str, object, int]]:
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c.isspace():
            i += 1
            continue
        if c in "+-*[](),":
            out.append((c, c, i))
            i += 1
            continue
        if c == "$":
            m = _REF.match(text, i)
            if not m:
                raise AddressError("bad value reference at position %d (write ${name})" % (i + 1))
            out.append(("ref", m.group(1), i))
            i = m.end()
            continue
        if c == "'":
            j = text.find("'", i + 1)
            if j < 0:
                raise AddressError("unterminated quoted module name at position %d" % (i + 1))
            name = text[i + 1:j]
            if not re.search(r"\.(exe|dll)$", name, re.I):
                raise AddressError("quoted name '%s' is not a module (.exe or .dll)" % name)
            out.append(("module", name, i))
            i = j + 1
            continue
        m = _RUN.match(text, i)
        if m:
            run = m.group(0)
            best = 0
            for mm in _MOD_SUFFIX.finditer(run):
                nxt = run[mm.end():mm.end() + 1]
                if nxt in ("", "-") and mm.start() > 0:
                    best = mm.end()
            if best:
                out.append(("module", run[:best], i))
                i += best
                continue
            if c.isdigit():
                m2 = _NUM.match(text, i)
                end = m2.end()
                if end < n and _NAME_CHAR.match(text[end]):
                    raise AddressError("bad number %r at position %d (hex numbers need 0x)"
                                       % (_RUN.match(text, i).group(0), i + 1))
                s = m2.group(0)
                out.append(("num", int(s, 16) if s[:2].lower() == "0x" else int(s), i))
                i = end
                continue
            m2 = _IDENT.match(text, i)
            if m2:
                out.append(("name", m2.group(0), i))
                i = m2.end()
                continue
        raise AddressError("unexpected %r at position %d" % (c, i + 1))
    return out


class Expr:
    """A parsed address expression. Nodes are tuples: ("num", n), ("sig", name), ("module", name),
    ("ref", value name), ("deref", node), ("neg", node), (op, a, b) with op in + - *,
    ("find", list, stride, offset, mask, key), ("map", table, key), ("index", list, stride, key) and
    ("ptr32", address)."""

    def __init__(self, text: str, node):
        self.text = text
        self.node = node

    def _walk(self, node=None):
        node = self.node if node is None else node
        yield node
        for child in node[1:]:
            if isinstance(child, tuple):
                yield from self._walk(child)

    @property
    def signatures(self) -> list[str]:
        return _unique(n[1] for n in self._walk() if n[0] == "sig")

    @property
    def refs(self) -> list[str]:
        return _unique(n[1] for n in self._walk() if n[0] == "ref")

    @property
    def modules(self) -> list[str]:
        return _unique(n[1] for n in self._walk() if n[0] == "module")

    def evaluate(self, env) -> int:
        """env: object with sig(name), module(name), value(name), read_ptr(address) -> int and, for
        ptr32(), find(), map() and index(), read_raw(address, n) -> bytes or None."""
        return _eval(self.node, env) & 0xFFFFFFFFFFFFFFFF

    def __repr__(self) -> str:
        return "Expr(%r)" % self.text


def _unique(items) -> list:
    out = []
    for x in items:
        if x not in out:
            out.append(x)
    return out


NOT_THERE = "Not in the game right now. Load a save, or get one of these first."


def _raw(env, at: int, fmt: str, what: str):
    n = struct.calcsize(fmt)
    b = env.read_raw(at & 0xFFFFFFFFFFFFFFFF, n)
    if b is None:
        raise AddressError("%s: cannot read %s" % (what, fmt_addr(at)))
    v = struct.unpack(fmt, b)
    return v[0] if len(v) == 1 else v


def _eval_find(env, lst: int, stride: int, offset: int, mask: int, key: int) -> int:
    """find(): the engine's evalFind (engine/src/expr.cpp), same layout and checks."""
    if stride < 8 or stride > 256 or stride % 8:
        raise AddressError("find: the stride must be 8 to 256 and a multiple of 8")
    data, cap, size = _raw(env, lst, "<QII", "find")
    if size > cap or size > 65536 or (size and (data == 0 or data % 8)):
        raise AddressError("find: there is no list at %s" % fmt_addr(lst))
    block = env.read_raw(data, size * stride) if size else b""
    if block is None:
        raise AddressError("find: cannot read the list at %s" % fmt_addr(lst))
    for i in range(size):
        obj = int.from_bytes(block[i * stride:i * stride + 8], "little")
        if obj == 0 or obj % 8:
            continue
        have = env.read_raw((obj + offset) & 0xFFFFFFFFFFFFFFFF, 8)
        if have is not None and int.from_bytes(have, "little") & mask == key:
            return obj
    raise AddressError(NOT_THERE)


def _eval_index(env, lst: int, stride: int, key: int) -> int:
    """index(): the engine's evalIndex, same layout and checks."""
    if stride < 4 or stride > 256 or stride % 4:
        raise AddressError("index: the stride must be 4 to 256 and a multiple of 4")
    data, cap, size = _raw(env, lst, "<QII", "index")
    if size > cap or size > 65536 or (size and (data == 0 or data % 4)):
        raise AddressError("index: there is no list at %s" % fmt_addr(lst))
    block = env.read_raw(data, size * stride) if size else b""
    if block is None:
        raise AddressError("index: cannot read the list at %s" % fmt_addr(lst))
    for i in range(size):
        if int.from_bytes(block[i * stride:i * stride + 4], "little") == key:
            return i
    raise AddressError(NOT_THERE)


def _eval_map(env, table: int, key: int) -> int:
    """map(): the engine's evalMap, same layout and checks."""
    index, size, cap, nodes, _x, stride = _raw(env, table, "<QIIQII", "map")
    if size == 0:
        raise AddressError(NOT_THERE)
    if cap == 0 or size > cap or cap > 0x1000000 or stride < 16 or stride > 4096 or stride % 8 or index % 4 or nodes % 8:
        raise AddressError("map: there is no table at %s" % fmt_addr(table))
    at = _raw(env, index + 4 * ((key & 0xFFFFFFFF) % cap), "<I", "map")
    steps = 0
    while at != 0xFFFFFFFF:
        if at >= cap or steps >= cap:
            raise AddressError("map: there is no table at %s" % fmt_addr(table))
        node = nodes + at * stride
        if _raw(env, node + 8, "<Q", "map") == key:
            return node + 16
        at = _raw(env, node, "<I", "map")
        steps += 1
    raise AddressError(NOT_THERE)


def _eval_ptr32(env, at: int) -> int:
    """ptr32(): a 4-byte pointer of a 32-bit game; like [ ], an odd number is not a pointer."""
    b = env.read_raw(at, 4)
    if b is None:
        raise AddressError("cannot read the pointer at %s" % fmt_addr(at))
    p = int.from_bytes(b, "little")
    if p & 1:
        raise AddressError("the pointer at %s is not set yet" % fmt_addr(at))
    return p


def _eval(node, env) -> int:
    kind = node[0]
    if kind == "num":
        return node[1]
    if kind == "sig":
        return env.sig(node[1])
    if kind == "module":
        return env.module(node[1])
    if kind == "ref":
        return env.value(node[1])
    if kind == "deref":
        return env.read_ptr(_eval(node[1], env) & 0xFFFFFFFFFFFFFFFF)
    if kind == "neg":
        return -_eval(node[1], env)
    if kind in _FUNCTIONS:
        args = [_eval(n, env) & 0xFFFFFFFFFFFFFFFF for n in node[1:]]
        return {"find": _eval_find, "map": _eval_map, "index": _eval_index, "ptr32": _eval_ptr32}[kind](env, *args)
    a, b = _eval(node[1], env), _eval(node[2], env)
    return a + b if kind == "+" else a - b if kind == "-" else a * b


_FUNCTIONS = {"find": 5, "map": 2, "index": 3, "ptr32": 1}     # name -> number of arguments


def parse_address(text: str) -> Expr:
    """Parse an address expression (raises AddressError with the position of the problem)."""
    if not isinstance(text, str) or not text.strip():
        raise AddressError("empty address expression")
    toks = _tokens(text)
    pos = 0

    def peek():
        return toks[pos][0] if pos < len(toks) else None

    def expect(kind, what):
        nonlocal pos
        if peek() != kind:
            where = "position %d" % (toks[pos][2] + 1) if pos < len(toks) else "the end"
            raise AddressError("expected %s at %s" % (what, where))
        pos += 1

    def expr():
        nonlocal pos
        node = term()
        while peek() in ("+", "-"):
            op = toks[pos][0]
            pos += 1
            node = (op, node, term())
        return node

    def term():
        nonlocal pos
        node = factor()
        while peek() == "*":
            pos += 1
            node = ("*", node, factor())
        return node

    def factor():
        nonlocal pos
        if pos >= len(toks):
            raise AddressError("incomplete expression: a number, name or [ ... ] is missing at the end")
        kind, val, at = toks[pos]
        if kind == "num":
            pos += 1
            return ("num", val)
        if kind == "name":
            pos += 1
            if val in _FUNCTIONS and peek() == "(":
                pos += 1
                args = []
                for i in range(_FUNCTIONS[val]):
                    if i:
                        expect(",", "','")
                    args.append(expr())
                expect(")", "')'")
                return (val, *args)
            return ("sig", val)
        if kind == "module":
            pos += 1
            return ("module", val)
        if kind == "ref":
            pos += 1
            return ("ref", val)
        if kind == "-":
            pos += 1
            return ("neg", factor())
        if kind == "[":
            pos += 1
            inner = expr()
            expect("]", "']'")
            return ("deref", inner)
        if kind == "(":
            pos += 1
            inner = expr()
            expect(")", "')'")
            return inner
        raise AddressError("unexpected %r at position %d" % (word(at), at + 1))

    def word(at: int) -> str:
        m = _RUN.match(text, at)
        return m.group(0) if m else text[at]

    node = expr()
    if pos != len(toks):
        raise AddressError("unexpected %r at position %d" % (word(toks[pos][2]), toks[pos][2] + 1))
    return Expr(text, node)


def value_order(values: dict) -> tuple[list[str], list[list[str]]]:
    """Values in dependency order (${} references first) and the reference cycles found."""
    deps = {}
    for name, v in values.items():
        try:
            deps[name] = parse_address(v.get("address", "")).refs if isinstance(v, dict) else []
        except AddressError:
            deps[name] = []
    order, cycles, state = [], [], {}

    def visit(n, stack):
        st = state.get(n)
        if st == 2:
            return
        if st == 1:
            cyc = stack[stack.index(n):] + [n]
            if sorted(cyc[:-1]) not in [sorted(c[:-1]) for c in cycles]:
                cycles.append(cyc)
            return
        state[n] = 1
        for d in deps.get(n, []):
            if d in deps:
                visit(d, stack + [n])
        state[n] = 2
        order.append(n)

    for n in deps:
        visit(n, [])
    return order, cycles


# ================================================================== validation
@dataclass
class Problem:
    level: str          # "error" | "warning"
    where: str          # "cheat freeze_treasury", "values.treasury", "game", ...
    message: str

    def __str__(self) -> str:
        return "%s: %s: %s" % (self.level, self.where, self.message) if self.where else \
            "%s: %s" % (self.level, self.message)


def _is_num(v) -> bool:
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def _is_int(v) -> bool:
    return _is_num(v) and (isinstance(v, int) or (math.isfinite(v) and float(v).is_integer()))


def _rx(pattern: str, v: str) -> bool:
    """re.search with ECMA-262 '$' semantics (no match before a trailing newline), so the Python
    checks and the JSON Schema patterns accept exactly the same strings."""
    m = re.search(pattern, v)
    return m is not None and (not pattern.endswith("$") or m.end() == len(v))


def _match(pattern: str, v) -> bool:
    return isinstance(v, str) and _rx(pattern, v)


def _num_text(v) -> str:
    if isinstance(v, float):
        return _fmt_float(v)
    return str(v)


class _Checker:
    def __init__(self):
        self.problems: list[Problem] = []

    def err(self, where, msg):
        self.problems.append(Problem("error", where, msg))

    def warn(self, where, msg):
        self.problems.append(Problem("warning", where, msg))

    # ------------------------------------------------------------ generic helpers
    def keys(self, obj: dict, where: str, required, optional) -> None:
        for k in required:
            if k not in obj:
                self.err(where, 'missing key "%s"' % k)
        allowed = set(required) | set(optional)
        for k in obj:
            if k not in allowed and not re.search(RE_EXTRA, k):
                self.err(where, 'unknown key "%s" (keys of your own must start with x_)' % k)

    def string(self, obj, key, where, pattern=None, what="", required=True, nonempty=True) -> None:
        if key not in obj:
            return
        v = obj[key]
        if not isinstance(v, str):
            self.err(where, '"%s" must be a string' % key)
        elif nonempty and not v:
            self.err(where, '"%s" must not be empty' % key)
        elif pattern and not _rx(pattern, v):
            self.err(where, '"%s" %r is not %s' % (key, v, what or "valid"))

    def text(self, obj, key, where, nonempty=True) -> None:
        self.string(obj, key, where, RE_TEXT, "plain printable ASCII text", nonempty=nonempty)


def _where_cheat(c, i: int) -> str:
    if isinstance(c, dict) and isinstance(c.get("id"), str) and c["id"]:
        return "cheat %s" % c["id"]
    return "cheats[%d]" % i


def validate_structure(doc) -> list[Problem]:
    """The rules that docs/platform/cheatfile.schema.json expresses: types, required and allowed
    keys, patterns, control/action combinations. A document passes this exactly when it is valid
    against the schema (tests/test_cheatfile.py checks that they agree)."""
    ck = _Checker()
    if not isinstance(doc, dict):
        ck.err("", "the file must contain a JSON object")
        return ck.problems
    ck.keys(doc, "top level", TOP_KEYS, ())
    if "format" in doc:
        f = doc["format"]
        if _is_int(f) and f > FORMAT:
            ck.err("top level", "format %s is newer than this tool knows (%d); update Paradox RE" % (f, FORMAT))
        elif not (_is_int(f) and f == FORMAT):
            ck.err("top level", '"format" must be %d' % FORMAT)
    # game
    g = doc.get("game")
    if "game" in doc and not isinstance(g, dict):
        ck.err("game", "must be an object")
    elif isinstance(g, dict):
        ck.keys(g, "game", GAME_REQUIRED, GAME_OPTIONAL)
        ck.string(g, "id", "game", RE_GAME_ID, "lowercase letters, digits and -")
        ck.text(g, "name", "game")
        ck.string(g, "process", "game", RE_EXE, "an exe file name")
        ck.string(g, "module", "game", RE_MODULE, "an exe or dll file name")
        for k in ("steam_appid", "gog_id"):
            if k in g and not (_is_int(g[k]) and g[k] >= 1):
                ck.err("game", '"%s" must be a positive integer' % k)
        ck.string(g, "epic_id", "game", RE_TEXT, "plain ASCII text")
        if "builds" in g:
            b = g["builds"]
            if not isinstance(b, list):
                ck.err("game", '"builds" must be a list')
            else:
                for i, item in enumerate(b):
                    w = "game.builds[%d]" % i
                    if not isinstance(item, dict):
                        ck.err(w, "must be an object")
                        continue
                    ck.keys(item, w, BUILD_REQUIRED, BUILD_OPTIONAL)
                    ck.text(item, "label", w)
                    ck.string(item, "pe_timestamp", w, RE_HEX32, "a hex number like 0x6B09C8BC")
                    ck.string(item, "size_of_image", w, RE_HEX32, "a hex number like 0x24A1000")
    # trainer
    t = doc.get("trainer")
    if "trainer" in doc and not isinstance(t, dict):
        ck.err("trainer", "must be an object")
    elif isinstance(t, dict):
        ck.keys(t, "trainer", TRAINER_REQUIRED, TRAINER_OPTIONAL)
        ck.string(t, "version", "trainer", RE_VERSION, "a version like 1.2.0")
        ck.text(t, "author", "trainer")
        ck.string(t, "updated", "trainer", RE_DATE, "a date like 2026-12-13")
        if "multiplayer" in t and t["multiplayer"] not in MULTIPLAYER:
            ck.err("trainer", '"multiplayer" must be one of %s' % ", ".join(MULTIPLAYER))
        if "plugin" in t and t["plugin"] is not None and not _match(RE_PLUGIN, t["plugin"]):
            ck.err("trainer", '"plugin" must be null or a DLL name without .dll (letters, digits, _ and -)')
    if "signatures" in doc:
        ck.string(doc, "signatures", "top level")
    # values
    vals = doc.get("values")
    if "values" in doc and not isinstance(vals, dict):
        ck.err("values", "must be an object")
    elif isinstance(vals, dict):
        for name, v in vals.items():
            w = "value %s" % name
            if not _rx(RE_NAME, name):
                ck.err(w, "bad name (letters, digits and _, not starting with a digit)")
            if not isinstance(v, dict):
                ck.err(w, "must be an object")
                continue
            ck.keys(v, w, ("type", "address"), ())
            if "type" in v and v["type"] not in TYPES:
                ck.err(w, '"type" must be one of %s' % " ".join(TYPES))
            ck.string(v, "address", w)
    # categories
    cats = doc.get("categories")
    if "categories" in doc and not isinstance(cats, list):
        ck.err("categories", "must be a list")
    elif isinstance(cats, list):
        for i, c in enumerate(cats):
            w = "categories[%d]" % i
            if not isinstance(c, dict):
                ck.err(w, "must be an object")
                continue
            if isinstance(c.get("id"), str) and c["id"]:
                w = "category %s" % c["id"]
            ck.keys(c, w, ("id", "name"), ())
            ck.string(c, "id", w, RE_ID, "an id (lowercase letters, digits and _)")
            ck.text(c, "name", w)
            if _match(RE_ID, c.get("id")):
                std = STANDARD_CATEGORY_NAMES.get(c["id"])
                name = c.get("name")
                if std is None:
                    ck.err(w, '"id" %r is not a standard category (%s)' % (c["id"], ", ".join(STANDARD_CATEGORY_IDS)))
                elif isinstance(name, str) and name and _rx(RE_TEXT, name) and name != std:
                    ck.err(w, '"name" must be "%s" (the standard name of category %s)' % (std, c["id"]))
    # cheats
    cheats = doc.get("cheats")
    if "cheats" in doc and not isinstance(cheats, list):
        ck.err("cheats", "must be a list")
    elif isinstance(cheats, list):
        for i, c in enumerate(cheats):
            _structure_cheat(ck, c, _where_cheat(c, i))
    return ck.problems


def _structure_cheat(ck: _Checker, c, w: str) -> None:
    if not isinstance(c, dict):
        ck.err(w, "must be an object")
        return
    ctl, act = c.get("control"), c.get("action")
    if "control" in c and ctl not in CONTROLS:
        ck.err(w, '"control" must be one of %s' % ", ".join(CONTROLS))
    if "action" in c and act not in ACTIONS:
        ck.err(w, '"action" must be one of %s' % ", ".join(ACTIONS))
    combo = COMBOS.get((ctl, act))
    if combo is None and ctl in CONTROLS and act in ACTIONS:
        ok = sorted({a for (cc, a) in COMBOS if cc == ctl})
        ck.err(w, "control %s cannot use action %s (possible: %s)" % (ctl, act, ", ".join(ok)))
    req, opt = combo if combo else ((), tuple(k for k in CHEAT_ORDER if k not in CHEAT_BASE))
    ck.keys(c, w, CHEAT_BASE + req, opt + CHEAT_OPTIONAL)
    ck.string(c, "id", w, RE_ID, "an id (lowercase letters, digits and _, starting with a letter)")
    ck.text(c, "name", w)
    ck.string(c, "category", w, RE_ID, "a category id")
    ck.text(c, "description", w)
    ck.text(c, "warning", w)
    ck.string(c, "hotkey", w, RE_HOTKEY, "a hotkey like F1, Ctrl+F2 or Shift+Num5")
    ck.string(c, "part_of", w, RE_ID, "a cheat id")
    ck.string(c, "value", w, RE_NAME, "a value name")
    ck.string(c, "site", w, RE_NAME, "a signature name")
    ck.string(c, "bytes", w, RE_BYTES, "hex bytes like \"90 90\"")
    ck.string(c, "original", w, RE_ORIGINAL, "hex bytes like \"74 05\" (?? for any byte, with \"cave\")")
    ck.string(c, "cave", w, RE_CAVE, "code cave text: hex bytes, site+N, site-N and slot")
    ck.string(c, "plugin_command", w, RE_NAME, "a command name")
    for k in NUMBER_KEYS:
        if k in c and not _is_num(c[k]):
            ck.err(w, '"%s" must be a number' % k)
    if "step" in c and _is_num(c["step"]) and not c["step"] > 0:
        ck.err(w, '"step" must be greater than 0')
    if "mask" in c and not (_is_int(c["mask"]) and c["mask"] >= 1):
        ck.err(w, '"mask" must be a positive integer')
    if "requires" in c:
        r = c["requires"]
        if not isinstance(r, list) or not all(_match(RE_ID, x) for x in r):
            ck.err(w, '"requires" must be a list of cheat ids')
        elif len(set(r)) != len(r):
            ck.err(w, '"requires" lists a cheat twice')
    if "options" in c:
        o = c["options"]
        if not isinstance(o, list) or not o:
            ck.err(w, '"options" must be a non-empty list')
        else:
            for k, item in enumerate(o):
                ow = "%s option %d" % (w, k + 1)
                if not isinstance(item, dict):
                    ck.err(ow, "must be an object")
                    continue
                ck.keys(item, ow, ("name", "value"), ())
                ck.text(item, "name", ow)
                if "value" in item and not _is_num(item["value"]):
                    ck.err(ow, '"value" must be a number')


def _type_limits(t: str) -> tuple[bool, float, float]:
    """(integral, min, max) of a value type."""
    if t == "bool":
        return True, 0, 1
    if t == "f32":
        return False, -3.4028234663852886e38, 3.4028234663852886e38
    if t == "f64":
        return False, -sys.float_info.max, sys.float_info.max
    bits = int(t[1:])
    if t[0] == "i":
        return True, -(1 << (bits - 1)), (1 << (bits - 1)) - 1
    return True, 0, (1 << bits) - 1


def fits(t: str, v) -> str | None:
    """None if number v can be stored in a value of type t, else the reason."""
    integral, lo, hi = _type_limits(t)
    if not _is_num(v) or not math.isfinite(v):
        return "is not a finite number"
    if integral and not _is_int(v):
        return "has a fraction, but %s is an integer type" % t
    if v < lo or v > hi:
        return "is out of range for %s (%s..%s)" % (t, _num_text(lo) if integral else "%g" % lo,
                                                     _num_text(hi) if integral else "%g" % hi)
    return None


def validate(doc, sigs=None, *, sigs_error: str | None = None) -> list[Problem]:
    """Every rule of the spec: validate_structure() plus ids, references, number ranges, address
    syntax, ${} cycles and (when 'sigs', a SigsFile, is given) signature names."""
    problems = validate_structure(doc)
    if not isinstance(doc, dict):
        return problems
    ck = _Checker()
    if sigs_error:
        ck.err("signatures", sigs_error)
    vals = doc.get("values") if isinstance(doc.get("values"), dict) else {}
    cats = doc.get("categories") if isinstance(doc.get("categories"), list) else []
    cheats = doc.get("cheats") if isinstance(doc.get("cheats"), list) else []
    trainer = doc.get("trainer") if isinstance(doc.get("trainer"), dict) else {}
    sig_names = {n.lower(): n for n in sigs.names()} if sigs is not None else None
    if trainer.get("multiplayer") == "plugin" and not trainer.get("plugin"):
        ck.err("trainer", 'multiplayer "plugin" needs a "plugin" DLL')
    # capture signatures: the rules that need no exe ('cheats check --exe' also decodes the stolen bytes)
    if sigs is not None:
        from .sigsfile import capture_problems
        for e in sigs.entries:
            if e.is_capture:
                for msg in capture_problems(e)[0]:
                    ck.err("signature %s" % e.name, msg)
    # values: address syntax, references, signatures
    for name, v in vals.items():
        if not isinstance(v, dict) or not isinstance(v.get("address"), str) or not v.get("address"):
            continue
        w = "value %s" % name
        try:
            e = parse_address(v["address"])
        except AddressError as ex:
            ck.err(w, "address: %s" % ex)
            continue
        for r in e.refs:
            tgt = vals.get(r)
            if r == name:
                ck.err(w, "address refers to itself (${%s})" % r)
            elif not isinstance(tgt, dict):
                ck.err(w, "address uses ${%s}, but there is no value %s" % (r, r))
            elif tgt.get("type") in ("f32", "f64"):
                ck.err(w, "address uses ${%s}, a %s value; ${} needs an integer type" % (r, tgt["type"]))
        if sig_names is not None:
            for s in e.signatures:
                if s.lower() not in sig_names:
                    ck.err(w, "signature %s is not in the sigs.ini file" % s)
                elif sig_names[s.lower()] != s:
                    ck.warn(w, "signature %s is spelled %s in the sigs.ini file" % (s, sig_names[s.lower()]))
    _order, cycles = value_order(vals)
    for cyc in cycles:
        if len(cyc) > 2:
            ck.err("value %s" % cyc[0], "${} references form a cycle: %s" % " -> ".join(cyc))
    # categories
    cat_ids = []
    for c in cats:
        if isinstance(c, dict) and isinstance(c.get("id"), str):
            if c["id"] in cat_ids:
                ck.err("category %s" % c["id"], "id is used twice")
            cat_ids.append(c["id"])
    order = [STANDARD_CATEGORY_IDS.index(c) for c in dict.fromkeys(cat_ids) if c in STANDARD_CATEGORY_IDS]
    if order != sorted(order):
        ck.err("categories", "must be in the standard order: %s" % ", ".join(STANDARD_CATEGORY_IDS))
    used_cats = set()
    # cheats
    ids: dict[str, dict] = {}
    for c in cheats:
        if isinstance(c, dict) and isinstance(c.get("id"), str):
            if c["id"] in ids:
                ck.err("cheat %s" % c["id"], "id is used twice")
            ids.setdefault(c["id"], c)
    hotkeys: dict[str, str] = {}
    for i, c in enumerate(cheats):
        if not isinstance(c, dict):
            continue
        w = _where_cheat(c, i)
        cat = c.get("category")
        if isinstance(cat, str):
            used_cats.add(cat)
            if cat not in cat_ids:
                ck.err(w, "category %s does not exist (add it to \"categories\")" % cat)
        hk = c.get("hotkey")
        if _match(RE_HOTKEY, hk):
            mods = hk.split("+")[:-1]
            if len(set(mods)) != len(mods):
                ck.err(w, "hotkey %s repeats a modifier" % hk)
            key = "+".join(sorted(mods) + [hk.split("+")[-1]]).lower()
            if key in hotkeys:
                ck.err(w, "hotkey %s is also used by cheat %s" % (hk, hotkeys[key]))
            else:
                hotkeys[key] = c.get("id", "?")
        req = c.get("requires")
        if isinstance(req, list):
            for r in req:
                if r == c.get("id"):
                    ck.err(w, "requires itself")
                elif r not in ids:
                    ck.err(w, "requires cheat %s, which does not exist" % r)
                elif ids[r].get("control") != "toggle":
                    ck.err(w, "requires cheat %s, which is not a toggle (only toggles are on or off)" % r)
        part = c.get("part_of")
        if isinstance(part, str):
            lead = ids.get(part)
            if lead is None:
                ck.err(w, "part of cheat %s, which does not exist" % part)
            elif lead.get("control") != "toggle" or c.get("control") != "toggle":
                ck.err(w, "part of cheat %s, but both must be toggles" % part)
            elif "part_of" in lead:
                ck.err(w, "part of cheat %s, which is a part itself" % part)
            if "hotkey" in c or "requires" in c:
                ck.err(w, "a part has no \"hotkey\" or \"requires\" of its own")
        _semantic_cheat(ck, c, w, vals, trainer, sig_names, sigs)
    # requires cycles
    graph = {cid: [r for r in (c.get("requires") or []) if r in ids] if isinstance(c.get("requires"), list) else []
             for cid, c in ids.items()}
    _o, req_cycles = value_order({k: {"address": " + ".join("${%s}" % d for d in v) or "0"} for k, v in graph.items()})
    for cyc in req_cycles:
        if len(cyc) > 2:
            ck.err("cheat %s" % cyc[0], "\"requires\" forms a cycle: %s" % " -> ".join(cyc))
    for cid in cat_ids:
        if cid not in used_cats:
            ck.err("category %s" % cid, "no cheat uses it (list only the categories that have cheats)")
    return problems + ck.problems


def _semantic_cheat(ck: _Checker, c: dict, w: str, vals: dict, trainer: dict, sig_names, sigs) -> None:
    act, ctl = c.get("action"), c.get("control")
    if act == "plugin":
        if not trainer.get("plugin"):
            ck.err(w, 'action "plugin" needs trainer.plugin (the plugin DLL name)')
        return
    if act == "patch":
        site = c.get("site")
        if isinstance(site, str) and sig_names is not None:
            if site.lower() not in sig_names:
                ck.err(w, "site %s is not in the sigs.ini file" % site)
            else:
                e = sigs.get(sig_names[site.lower()])
                if e is not None and e.kind != "address":
                    ck.err(w, "site %s is a kind = %s signature; a patch site needs kind = address" % (site, e.kind))
        b, o, cv = c.get("bytes"), c.get("original"), c.get("cave")
        if ("bytes" in c) == ("cave" in c):
            ck.err(w, 'a patch needs one of "bytes" and "cave"')
        if "value" in c and "cave" not in c:
            ck.err(w, '"value" on a patch needs "cave" (it fills the cave\'s slot)')
        if _match(RE_ORIGINAL, o) and not _match(RE_BYTES, o) and "cave" not in c:
            ck.err(w, '?? in "original" needs "cave"')
        if isinstance(cv, str) and _match(RE_ORIGINAL, o):
            n = len(o.replace(" ", "")) // 2
            if n < CAVE_MIN_STEAL or n > CAVE_MAX_STEAL:
                ck.err(w, 'a patch with a cave replaces %d to %d bytes ("original")' % (CAVE_MIN_STEAL, CAVE_MAX_STEAL))
            t = parse_cave(cv)
            if t is not None and len(t) > CAVE_MAX_CODE:
                ck.err(w, "the cave is longer than %d bytes" % CAVE_MAX_CODE)
            if t is not None:
                past = [x for k, x in t if k == "sitebyte" and x >= n]
                if past:
                    ck.err(w, '@%d is past the end of "original"' % past[0])
        vn = c.get("value")
        if isinstance(vn, str) and "cave" in c:
            v = vals.get(vn)
            if not isinstance(v, dict):
                ck.err(w, "value %s does not exist (add it to \"values\")" % vn)
            elif v.get("type") in TYPES and v.get("type") not in ("u64", "i64", "u32"):
                ck.err(w, "the cave slot value %s must be a u64 (a pointer), or a u32 in a 32-bit game" % vn)
        if _match(RE_BYTES, b) and _match(RE_BYTES, o) and len(b.replace(" ", "")) != len(o.replace(" ", "")):
            ck.err(w, '"bytes" and "original" must have the same length')
        return
    vname = c.get("value")
    if not isinstance(vname, str):
        return
    v = vals.get(vname)
    if not isinstance(v, dict):
        ck.err(w, "value %s does not exist (add it to \"values\")" % vname)
        return
    t = v.get("type")
    if t not in TYPES:
        return
    if t == "bool" and act in ("bits", "add", "multiply"):
        ck.err(w, "action %s does not work on the bool value %s" % (act, vname))
        return
    if t == "bool" and ctl == "slider":
        ck.err(w, "a slider does not work on the bool value %s" % vname)
        return
    if act == "bits":
        if t in ("f32", "f64"):
            ck.err(w, "action bits needs an integer value; %s is %s" % (vname, t))
        elif _is_int(c.get("mask")) and c["mask"] > _type_limits("u" + t[1:])[2]:
            ck.err(w, "mask %s does not fit in %s" % (fmt_hex(int(c["mask"])), t))
        return
    if act == "multiply":
        if _is_num(c.get("min")) and _is_num(c.get("max")) and c["min"] > c["max"]:
            ck.err(w, "min %s is greater than max %s" % (_num_text(c["min"]), _num_text(c["max"])))
        return
    checks = []
    if act == "freeze" and "to" in c:
        checks.append("to")
    elif act == "set" and ctl == "toggle":
        checks += ["on", "off"]
    elif act == "set" and ctl in ("number", "slider"):
        checks += ["min", "max"]
        if _is_num(c.get("min")) and _is_num(c.get("max")) and c["min"] > c["max"]:
            ck.err(w, "min %s is greater than max %s" % (_num_text(c["min"]), _num_text(c["max"])))
        integral = _type_limits(t)[0]
        if integral and _is_num(c.get("step")) and not _is_int(c["step"]):
            ck.err(w, "step %s has a fraction, but %s is an integer type" % (_num_text(c["step"]), t))
    elif act == "set" and ctl == "button":
        checks.append("to")
    elif act == "set" and ctl == "select":
        opts = c.get("options") if isinstance(c.get("options"), list) else []
        names = []
        for k, o in enumerate(opts):
            if isinstance(o, dict):
                if _is_num(o.get("value")):
                    why = fits(t, o["value"])
                    if why:
                        ck.err(w, "option %d value %s %s" % (k + 1, _num_text(o["value"]), why))
                if o.get("name") in names:
                    ck.err(w, "option name %r is used twice" % o.get("name"))
                names.append(o.get("name"))
    elif act == "add":
        a = c.get("amount")
        integral, lo, hi = _type_limits(t)
        if _is_num(a):
            if integral and not _is_int(a):
                ck.err(w, "amount %s has a fraction, but %s is an integer type" % (_num_text(a), t))
            elif abs(a) > hi - lo:
                ck.err(w, "amount %s is out of range for %s" % (_num_text(a), t))
            elif a == 0:
                ck.warn(w, "amount 0 does nothing")
    for k in checks:
        if _is_num(c.get(k)):
            why = fits(t, c[k])
            if why:
                ck.err(w, "%s %s %s" % (k, _num_text(c[k]), why))


# ================================================================== JSON Schema
def json_schema() -> dict:
    """The JSON Schema (draft 2020-12) of format 1; docs/platform/cheatfile.schema.json is this
    output. It covers the structural rules (validate_structure); the cross-reference rules
    (validate) need 'paradox-re cheats check'."""
    def s(pattern=None, min_len=1, desc=None):
        d = {"type": "string"}
        if min_len:
            d["minLength"] = min_len
        if pattern:
            d["pattern"] = pattern
        if desc:
            d["description"] = desc
        return d

    extra = {RE_EXTRA: {}}

    def obj(props: dict, required, desc=None):
        d = {"type": "object"}
        if desc:
            d["description"] = desc
        d["properties"] = props
        d["patternProperties"] = dict(extra)
        d["additionalProperties"] = False
        d["required"] = list(required)
        return d

    defs = {
        "text": s(RE_TEXT, desc="Text shown to users: plain printable ASCII."),
        "id": s(RE_ID, desc="Id: lowercase letters, digits and _, starting with a letter."),
        "name": s(RE_NAME, desc="Value, signature or command name."),
        "number": {"type": "number"},
        "positive": {"type": "number", "exclusiveMinimum": 0},
        "hexbytes": s(RE_BYTES, desc="Hex bytes, for example \"90 90 90\"."),
        "hexoriginal": s(RE_ORIGINAL, desc="Hex bytes, for example \"74 05\"; ?? (any byte) only in a patch with \"cave\"."),
        "hotkey": s(RE_HOTKEY, desc="Ctrl/Shift/Alt modifiers joined with + and a key: F1, Ctrl+F2, Shift+Num5."),
    }
    base_props = {"id": {"$ref": "#/$defs/id"}, "name": {"$ref": "#/$defs/text"},
                  "category": {"$ref": "#/$defs/id"}, "description": {"$ref": "#/$defs/text"},
                  "hotkey": {"$ref": "#/$defs/hotkey"},
                  "part_of": {"$ref": "#/$defs/id", "description": "The toggle this one follows; it has no row of its own."},
                  "requires": {"type": "array", "items": {"$ref": "#/$defs/id"}, "uniqueItems": True},
                  "warning": {"$ref": "#/$defs/text"}}
    extra_props = {"value": {"$ref": "#/$defs/name"}, "to": {"$ref": "#/$defs/number"},
                   "on": {"$ref": "#/$defs/number"}, "off": {"$ref": "#/$defs/number"},
                   "mask": {"type": "integer", "minimum": 1}, "site": {"$ref": "#/$defs/name"},
                   "bytes": {"$ref": "#/$defs/hexbytes"}, "original": {"$ref": "#/$defs/hexoriginal"},
                   "cave": {"type": "string", "minLength": 1,
                            "description": "Code cave text: hex bytes, site+N / site-N (a rel32 to the patch site plus N) and slot (a rel32 to the u64 the engine fills with \"value\")."},
                   "min": {"$ref": "#/$defs/number"}, "max": {"$ref": "#/$defs/number"},
                   "step": {"$ref": "#/$defs/positive"}, "amount": {"$ref": "#/$defs/number"},
                   "options": {"type": "array", "minItems": 1, "items": obj(
                       {"name": {"$ref": "#/$defs/text"}, "value": {"$ref": "#/$defs/number"}}, ("name", "value"))},
                   "plugin_command": {"$ref": "#/$defs/name"}, "args": {}}
    variants = []
    for (ctl, act), (req, opt) in COMBOS.items():
        if act == "plugin":
            continue
        props = dict(base_props)
        props["control"] = {"const": ctl}
        props["action"] = {"const": act}
        for k in req + opt:
            props[k] = extra_props[k]
        variants.append(obj(props, CHEAT_BASE + req, "control %s, action %s" % (ctl, act)))
    props = dict(base_props)
    props["control"] = {"enum": list(CONTROLS)}
    props["action"] = {"const": "plugin"}
    req, opt = COMBOS[("toggle", "plugin")]
    for k in req + opt:
        props[k] = extra_props[k]
    variants.append(obj(props, CHEAT_BASE + req, "any control, action plugin (calls the game plugin)"))
    defs["cheat"] = {"oneOf": variants}
    hex32 = s(RE_HEX32)
    game = obj({"id": s(RE_GAME_ID, desc="Lowercase letters, digits and -; the game's folder name."),
                "name": {"$ref": "#/$defs/text"},
                "process": s(RE_EXE, desc="Exe name the engine waits for."),
                "module": s(RE_MODULE, desc="Module the signatures scan (default: process)."),
                "steam_appid": {"type": "integer", "minimum": 1},
                "epic_id": s(RE_TEXT),
                "gog_id": {"type": "integer", "minimum": 1},
                "builds": {"type": "array", "items": obj({"label": {"$ref": "#/$defs/text"},
                                                           "pe_timestamp": hex32, "size_of_image": hex32},
                                                          BUILD_REQUIRED)}},
               GAME_REQUIRED, "Which game and which builds the file was made for.")
    trainer = obj({"version": s(RE_VERSION), "author": {"$ref": "#/$defs/text"}, "updated": s(RE_DATE),
                   "multiplayer": {"enum": list(MULTIPLAYER)},
                   "plugin": {"anyOf": [{"type": "null"}, s(RE_PLUGIN)]}},
                  TRAINER_REQUIRED, "Version, author and multiplayer policy.")
    value = obj({"type": {"enum": list(TYPES)}, "address": s(desc="Address expression (see CHEAT_FILE.md).")},
                ("type", "address"))
    category = {"description": "One of the standard categories, with its standard name. List the ones the "
                               "trainer has cheats for, in this order.",
                "oneOf": [obj({"id": {"const": cid}, "name": {"const": cname}}, ("id", "name"))
                          for cid, cname in STANDARD_CATEGORIES]}
    top = {
        "$schema": "https://json-schema.org/draft/2020-12/schema",
        "title": "Paradox cheat file, format 1",
        "description": "Generated by 'paradox-re cheats schema'. Structural rules only: 'paradox-re "
                       "cheats check' also checks ids, references, number ranges, address expressions "
                       "and signatures.",
        "type": "object",
        "properties": {
            "format": {"const": FORMAT},
            "game": game,
            "trainer": trainer,
            "signatures": s(desc="Path of the sigs.ini file, relative to the cheat file."),
            "values": {"type": "object", "propertyNames": {"pattern": RE_NAME},
                       "additionalProperties": value},
            "categories": {"type": "array", "items": category},
            "cheats": {"type": "array", "items": {"$ref": "#/$defs/cheat"}},
        },
        "patternProperties": {RE_EXTRA: {}},
        "additionalProperties": False,
        "required": list(TOP_KEYS),
        "$defs": defs,
    }
    return top


def schema_text() -> str:
    return dumps(json_schema()) + "\n"


# ================================================================== the file
def _today() -> str:
    return time.strftime("%Y-%m-%d")


def _rel(path: str, start: str) -> str:
    try:
        r = os.path.relpath(path, start)
    except ValueError:          # another drive
        r = os.path.abspath(path)
    return r.replace("\\", "/")


def exe_build(exe: str, label: str | None = None) -> dict:
    """A builds[] entry for an exe on disk: label (given, or v<FileVersion>), PE timestamp, size."""
    from .pe import PEImage
    img = PEImage.from_file(exe)
    if not label:
        label = file_version(exe)
        label = "v" + label if label else None
    out = {}
    if label:
        out["label"] = label
    out["pe_timestamp"] = "0x%08X" % img.timestamp
    out["size_of_image"] = "0x%X" % img.size_of_image
    return out


def file_version(exe: str) -> str | None:
    """FileVersion of the exe's version resource as '12.1.1376', or None."""
    try:
        import pefile
        pe = pefile.PE(exe, fast_load=True)
        try:
            pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_RESOURCE"]])
            for fi in getattr(pe, "FileInfo", None) or []:
                for f in fi:
                    for st in getattr(f, "StringTable", None) or []:
                        for k, v in st.entries.items():
                            if k in (b"FileVersion", b"ProductVersion"):
                                parts = [p for p in re.split(r"[,.\s]+", v.decode("ascii", "replace")) if p]
                                if parts and all(p.isdigit() for p in parts):
                                    return ".".join(str(int(p)) for p in parts)
        finally:
            pe.close()
    except Exception:
        return None
    return None


def new_document(*, game_id: str, name: str, process: str, module: str | None = None, sigs_rel: str = "sigs.ini",
                 steam_appid: int | None = None, builds: list | None = None, author: str = DEFAULT_AUTHOR,
                 version: str = DEFAULT_VERSION) -> dict:
    game = {"id": game_id, "name": name, "process": process, "module": module or process}
    if steam_appid:
        game["steam_appid"] = int(steam_appid)
    game["builds"] = list(builds or [])
    return {"format": FORMAT, "game": game,
            "trainer": {"version": version, "author": author, "updated": _today(), "multiplayer": "blocked",
                        "plugin": None},
            "signatures": sigs_rel, "values": {}, "categories": [], "cheats": []}


def game_id_from(text: str) -> str:
    t = re.sub(r"[^a-z0-9-]+", "-", text.lower()).strip("-")
    return t or "game"


class CheatFile:
    """A loaded cheat file. doc is the parsed JSON (dicts keep the file's key order)."""

    def __init__(self, path: str, doc: dict, text: str | None = None):
        self.path = os.path.abspath(path)
        self.doc = doc
        self.text = text

    @classmethod
    def load(cls, path: str) -> "CheatFile":
        if not os.path.isfile(path):
            raise CheatFileError("cheat file not found: %s" % path)
        with open(path, "rb") as f:
            raw = f.read()
        try:
            text = raw.decode("utf-8-sig")
        except UnicodeDecodeError as e:
            raise CheatFileError("%s is not UTF-8: %s" % (path, e)) from None
        try:
            doc = loads(text)
        except CheatFileError as e:
            raise CheatFileError("%s: %s" % (path, e)) from None
        return cls(path, doc, text)

    def dumps(self) -> str:
        return dumps(self.doc) + "\n"

    def save(self, path: str | None = None) -> str:
        """Write atomically (2-space indent, ASCII, trailing newline). Returns the path."""
        path = os.path.abspath(path or self.path)
        text = self.dumps()
        d = os.path.dirname(path)
        if d:
            os.makedirs(d, exist_ok=True)
        tmp = path + ".tmp"
        with open(tmp, "w", encoding="ascii", newline="\n") as f:
            f.write(text)
        os.replace(tmp, path)
        self.path, self.text = path, text
        return path

    # ------------------------------------------------------------ accessors (tolerant of bad files)
    def _section(self, key, kind):
        v = self.doc.get(key) if isinstance(self.doc, dict) else None
        if not isinstance(v, kind):
            raise CheatFileError('%s: "%s" is missing or is not a%s %s' % (
                self.path, key, "n" if kind is dict else "", "object" if kind is dict else "list"))
        return v

    @property
    def values(self) -> dict:
        return self._section("values", dict)

    @property
    def cheats(self) -> list:
        return self._section("cheats", list)

    @property
    def categories(self) -> list:
        return self._section("categories", list)

    @property
    def game(self) -> dict:
        g = self.doc.get("game") if isinstance(self.doc, dict) else None
        return g if isinstance(g, dict) else {}

    @property
    def module(self) -> str:
        g = self.game
        return str(g.get("module") or g.get("process") or "")

    @property
    def sigs_path(self) -> str | None:
        s = self.doc.get("signatures") if isinstance(self.doc, dict) else None
        if not isinstance(s, str) or not s:
            return None
        return os.path.normpath(os.path.join(os.path.dirname(self.path), s))

    def cheat(self, cid: str) -> dict | None:
        for c in self.cheats:
            if isinstance(c, dict) and c.get("id") == cid:
                return c
        return None

    def category(self, cid: str) -> dict | None:
        for c in self.categories:
            if isinstance(c, dict) and c.get("id") == cid:
                return c
        return None

    # ------------------------------------------------------------ edits
    def set_value(self, name: str, vtype: str, address: str, extra: dict | None = None,
                  replace: bool = False) -> str:
        """Add or replace a value. Returns 'added', 'replaced' or 'unchanged'."""
        if not _rx(RE_NAME, name):
            raise CheatFileError("bad value name %r (letters, digits and _, not starting with a digit)" % name)
        if vtype not in TYPES:
            raise CheatFileError("bad type %r (one of: %s)" % (vtype, " ".join(TYPES)))
        parse_address(address)
        vals = self.values
        old = vals.get(name)
        if isinstance(old, dict) and old.get("type") == vtype and old.get("address") == address:
            return "unchanged"
        if old is not None and not replace:
            raise CheatFileError("value %s already exists (%s %s); use --replace to overwrite it"
                                 % (name, old.get("type") if isinstance(old, dict) else "?",
                                    old.get("address") if isinstance(old, dict) else "?"))
        new = {"type": vtype, "address": address}
        if isinstance(old, dict):        # keep the user's own x_ keys
            new.update((k, v) for k, v in old.items() if k.startswith("x_"))
        if extra:
            new.update(extra)
        vals[name] = new
        return "replaced" if old is not None else "added"

    def ensure_category(self, cid: str) -> bool:
        """Add the standard category 'cid' if it is missing, at its place in the standard order.
        Returns True if it was added."""
        if self.category(cid) is not None:
            return False
        if cid not in STANDARD_CATEGORY_NAMES:
            raise CheatFileError("%r is not a standard category (one of: %s)" % (cid, ", ".join(STANDARD_CATEGORY_IDS)))
        cats = self.categories
        rank = STANDARD_CATEGORY_IDS.index(cid)
        pos = len(cats)
        for i, c in enumerate(cats):
            other = c.get("id") if isinstance(c, dict) else None
            if other in STANDARD_CATEGORY_IDS and STANDARD_CATEGORY_IDS.index(other) > rank:
                pos = i
                break
        cats.insert(pos, {"id": cid, "name": STANDARD_CATEGORY_NAMES[cid]})
        return True

    def drop_empty_categories(self) -> list[str]:
        """Remove categories no cheat uses (a file lists only the ones it has cheats for)."""
        used = {c.get("category") for c in self.cheats if isinstance(c, dict)}
        gone = [c["id"] for c in self.categories if isinstance(c, dict) and c.get("id") not in used]
        self.categories[:] = [c for c in self.categories if not (isinstance(c, dict) and c.get("id") not in used)]
        return gone

    def add_cheat(self, cheat: dict, replace: bool = False) -> str:
        cid = cheat.get("id")
        ordered = {k: cheat[k] for k in CHEAT_ORDER if k in cheat}
        ordered.update((k, v) for k, v in cheat.items() if k not in ordered)
        lst = self.cheats
        for i, c in enumerate(lst):
            if isinstance(c, dict) and c.get("id") == cid:
                if not replace:
                    raise CheatFileError("cheat %s already exists; use --replace to overwrite it" % cid)
                ordered.update((k, v) for k, v in c.items() if k.startswith("x_") and k not in ordered)
                lst[i] = ordered
                return "replaced"
        lst.append(ordered)
        return "added"

    def remove_cheat(self, cid: str) -> dict:
        lst = self.cheats
        for i, c in enumerate(lst):
            if isinstance(c, dict) and c.get("id") == cid:
                return lst.pop(i)
        raise CheatFileError("no cheat %s in %s" % (cid, self.path))

    def users_of_value(self, name: str) -> list[str]:
        """Cheats and values that use a value."""
        out = ["cheat " + str(c.get("id")) for c in self.cheats if isinstance(c, dict) and c.get("value") == name]
        for vn, v in self.values.items():
            if vn != name and isinstance(v, dict):
                try:
                    if name in parse_address(v.get("address", "")).refs:
                        out.append("value " + vn)
                except AddressError:
                    pass
        return out

    def touch(self) -> None:
        """Set trainer.updated to today (when the file has a trainer object)."""
        t = self.doc.get("trainer")
        if isinstance(t, dict):
            t["updated"] = _today()


def humanize(name: str) -> str:
    """'treasury' -> 'Treasury', 'max_hp' -> 'Max Hp' (names start every word with a capital)."""
    t = re.sub(r"(?<=[a-z0-9])(?=[A-Z])", " ", name).replace("_", " ").strip()
    t = re.sub(r"\s+", " ", t)
    return " ".join(w[:1].upper() + w[1:].lower() for w in t.split()) if t else name


# ================================================================== resolution and evaluation
def _sig_table(cf: CheatFile) -> dict[str, list[str]]:
    """signature name -> users ('value x', 'cheat y') of every name used by the file."""
    out: dict[str, list[str]] = {}
    for name, v in cf.values.items():
        if isinstance(v, dict):
            try:
                for s in parse_address(v.get("address", "")).signatures:
                    out.setdefault(s, []).append("value " + name)
            except AddressError:
                pass
    for c in cf.cheats:
        if isinstance(c, dict) and c.get("action") == "patch" and isinstance(c.get("site"), str):
            out.setdefault(c["site"], []).append("cheat %s" % c.get("id"))
    return out


def resolve_static(cf: CheatFile, sigs, exe: str) -> tuple[list[tuple], list[Problem]]:
    """Resolve every signature the file uses against the exe on disk.
    Returns (rows NAME KIND STATUS RESULT USED BY, problems)."""
    from .pe import PEImage
    from .sigdsl import STATUS_DEFERRED, resolve_entry
    img = PEImage.from_file(exe)
    rows, probs = [], []
    captures, sites = [], {}             # (name, rva, steal) of good captures; lower name -> rva
    for name, users in _sig_table(cf).items():
        e = sigs.get(name)
        if e is None:
            continue                     # reported by validate()
        r = resolve_entry(e, img)
        if r.ok and not e.is_value:
            sites[name.lower()] = r.result
        if r.ok and e.is_capture:
            from .capture import check_site
            from .sigsfile import capture_problems
            bad, spec = capture_problems(e)
            w = "signature %s" % name
            if spec is None:
                res = "rva %s: %s" % (fmt_hex(r.result), bad[0])       # the rules are reported by validate()
            else:
                errs, warns, listing = check_site(img, r.result, spec)
                probs += [Problem("error", w, m) for m in errs] + [Problem("warning", w, m) for m in warns]
                res = "rva %s, %s, steal %d: %s" % (fmt_hex(r.result), spec.register, spec.steal,
                                                    "; ".join(l.split(None, 1)[1] for l in listing) or "?")
                if not errs:
                    captures.append((name, r.result, spec.steal))
        elif r.ok:
            res = fmt_hex(r.result) if e.is_value else "rva " + fmt_hex(r.result)
        elif r.status == STATUS_DEFERRED:
            res = "(runtime) " + r.error
        else:
            res = r.error
            probs.append(Problem("error", "signature %s" % name, "%s against %s: %s (used by %s)"
                                 % (r.status, os.path.basename(exe), r.error or r.status, ", ".join(users))))
        rows.append((name, e.kind, r.status, res, ", ".join(users)))
    # the bytes a patch replaces must be the ones in the exe; a patch with a code cave also gets the
    # capture rules for whole instructions and branches into the replaced bytes
    from types import SimpleNamespace
    from .capture import check_site
    for c in cf.cheats:
        if not (isinstance(c, dict) and c.get("action") == "patch" and isinstance(c.get("site"), str)
                and c["site"].lower() in sites and _match(RE_ORIGINAL, c.get("original"))):
            continue
        w = "cheat %s" % c.get("id")
        n = len(c["original"].replace(" ", "")) // 2
        rva = sites[c["site"].lower()]
        have = img.read(rva, n) if img.in_image(rva, n) else b""
        if not original_matches(c["original"], have):
            probs.append(Problem("error", w, "the bytes at RVA %s are %s, not the original %s"
                                 % (fmt_hex(rva), have.hex(" ").upper(), c["original"].upper())))
        elif "cave" in c and n >= CAVE_MIN_STEAL:
            errs, warns, _l = check_site(img, rva, SimpleNamespace(steal=n, original=have), movable=False)
            probs += [Problem("error", w, m) for m in errs] + [Problem("warning", w, m) for m in warns]
    # a patch and a capture must never change the same bytes
    from .capture import patch_overlaps
    patches = []
    for c in cf.cheats:
        if isinstance(c, dict) and c.get("action") == "patch" and isinstance(c.get("site"), str) \
                and c["site"].lower() in sites and _match(RE_ORIGINAL, c.get("original")):
            patches.append((str(c.get("id")), sites[c["site"].lower()], len(c["original"].replace(" ", "")) // 2))
    for cname, cid in patch_overlaps(captures, patches):
        probs.append(Problem("error", "cheat %s" % cid, "its patch bytes overlap the stolen bytes of capture %s; "
                             "a patch and a capture cannot share bytes" % cname))
    return rows, probs


class CaptureNeeded(AddressError):
    """A value needs a capture signature: only the engine, which hooks the game, can read it."""


class LiveContext:
    """Evaluates values in a running process (read only). It is the environment of Expr.evaluate:
    sig(), module(), read_ptr() and value() (the integer behind a ${} reference)."""

    def __init__(self, cf: CheatFile, sigs, proc):
        from .pe import PEImage
        self.cf, self.sigs, self.proc = cf, sigs, proc
        mod = proc.module(cf.module) if cf.module else proc.main_module
        if mod is None:
            raise AddressError("module %s is not loaded in %s (pid %d)" % (cf.module, proc.name, proc.pid))
        self.mod = mod
        self.image = PEImage.from_process(proc, mod)
        self._sig: dict[str, int] = {}
        self._addr: dict[str, int] = {}
        self._stack: list[str] = []

    def sig(self, name: str) -> int:
        from .sigdsl import resolve_entry
        if name not in self._sig:
            e = self.sigs.get(name) if self.sigs is not None else None
            if e is None:
                raise AddressError("signature %s is not in the sigs.ini file" % name)
            if e.is_capture:
                raise CaptureNeeded("signature %s is a capture: only the Paradox engine, which hooks the "
                                    "game, can read it" % name)
            r = resolve_entry(e, self.image, read=self.proc.try_read, base=self.mod.base)
            if not r.ok:
                raise AddressError("signature %s: %s%s" % (name, r.status, " (%s)" % r.error if r.error else ""))
            self._sig[name] = r.result
        return self._sig[name]

    def module(self, name: str) -> int:
        m = self.proc.module(name)
        if m is None:
            raise AddressError("module %s is not loaded" % name)
        return m.base

    def read_raw(self, addr: int, n: int):
        return self.proc.try_read(addr, n) if n else b""

    def read_ptr(self, addr: int) -> int:
        p = self.proc.try_read_ptr(addr)
        if p is None:
            raise AddressError("cannot read the pointer at %s" % fmt_addr(addr))
        return p

    def value(self, name: str) -> int:
        x = self.read(name)
        if isinstance(x, float):
            raise AddressError("${%s} is a float value" % name)
        return x

    def address(self, name: str) -> int:
        """Address of a value (memoized; ${} cycles raise AddressError)."""
        if name in self._addr:
            return self._addr[name]
        if name in self._stack:
            raise AddressError("${} cycle: %s" % " -> ".join(self._stack + [name]))
        v = self.cf.values.get(name)
        if not isinstance(v, dict):
            raise AddressError("no value %s" % name)
        self._stack.append(name)
        try:
            a = parse_address(v.get("address", "")).evaluate(self)
        finally:
            self._stack.pop()
        self._addr[name] = a
        return a

    def read(self, name: str):
        """Current value of a value (int for integer types and bool, float otherwise)."""
        from .types import ValueType
        v = self.cf.values.get(name)
        t = v.get("type") if isinstance(v, dict) else None
        if t not in TYPES:
            raise AddressError("value %s has no valid type" % name)
        vt = ValueType.U8 if t == "bool" else ValueType.parse_name(t)
        a = self.address(name)
        x = self.proc.try_read_value(a, vt)
        if x is None:
            raise AddressError("cannot read %s at %s" % (t, fmt_addr(a)))
        return x


def format_value(t: str, x) -> str:
    if x is None:
        return "?"
    if t in ("f32", "f64"):
        from .types import ValueType
        return ValueType.parse_name(t).format(x)
    return str(int(x))


def evaluate_live(cf: CheatFile, sigs, proc) -> tuple[list[tuple], list[Problem], dict]:
    """Evaluate every value in the process. Returns (rows VALUE TYPE ADDRESS SYMBOL CURRENT,
    problems, {name: current value})."""
    ctx = LiveContext(cf, sigs, proc)
    order, _cycles = value_order(cf.values)
    rows, probs, current = [], [], {}
    for name in order:
        v = cf.values.get(name)
        t = v.get("type") if isinstance(v, dict) else "?"
        try:
            a = ctx.address(name)
            x = ctx.read(name)
            current[name] = x
            rows.append((name, t, fmt_addr(a), proc.symbolize(a) if proc.module_at(a) else "", format_value(t, x)))
        except CaptureNeeded:
            rows.append((name, t, "-", "", "needs the engine (capture)"))
        except (AddressError, ParadoxError) as e:
            rows.append((name, t, "-", "", "unavailable"))
            probs.append(Problem("error", "value %s" % name, "cannot evaluate in %s: %s" % (proc.name, e)))
    for c in cf.cheats:
        if not (isinstance(c, dict) and c.get("action") == "patch" and isinstance(c.get("site"), str)):
            continue
        w = "cheat %s" % c.get("id")
        try:
            site = ctx.sig(c["site"])
        except AddressError as e:
            probs.append(Problem("error", w, str(e)))
            continue
        pattern = str(c.get("original", ""))
        n = len(pattern.replace(" ", "")) // 2 if _match(RE_ORIGINAL, pattern) else 0
        patched = bytes.fromhex(str(c.get("bytes", "")).replace(" ", "")) if _match(RE_BYTES, c.get("bytes")) else b""
        have = proc.try_read(site, n) if n else None
        if have is None:
            probs.append(Problem("error", w, "cannot read the patch site at %s" % fmt_addr(site)))
        elif original_matches(pattern, have):
            pass
        elif have == patched or ("cave" in c and have[:1] == b"\xe9"):
            probs.append(Problem("warning", w, "the site at %s is currently patched" % proc.symbolize(site)))
        else:
            probs.append(Problem("error", w, "the bytes at %s are %s, not the original %s" % (
                proc.symbolize(site), have.hex(" ").upper(), pattern.upper())))
    return rows, probs, current


# ================================================================== suggestions
MONEY_WORDS = {"money", "gold", "cash", "treasury", "credits", "credit", "funds", "coins", "coin", "dollars",
               "currency", "budget", "silver", "wealth", "bank", "savings"}
VITAL_WORDS = {"health", "hp", "armor", "armour", "shield", "shields", "stamina", "energy", "mana", "life",
               "oxygen", "sanity"}
AMMO_WORDS = {"ammo", "ammunition", "clip", "grenades", "grenade", "magazine", "mag", "rounds", "bullets",
              "arrows", "shells", "rockets"}
SCALE_WORDS = {"speed", "multiplier", "mult", "rate", "scale", "factor", "modifier", "multiplicator"}
COUNT_HINTS = {"count", "amount", "num", "number", "qty", "quantity", "level", "points", "xp", "score",
               "population", "lives", "items", "units", "resources", "food", "wood", "stone", "iron"}
RESOURCE_WORDS = {"resources", "resource", "food", "wood", "stone", "iron", "ore", "oil", "fuel", "metal",
                  "minerals", "supplies", "materials", "goods", "water", "power", "electricity"}
UNIT_WORDS = {"unit", "units", "troops", "army", "soldiers", "vehicle", "vehicles", "car", "truck", "ship",
              "ships", "tank", "tanks", "fleet", "squad"}
WORLD_WORDS = {"population", "time", "day", "year", "weather", "season", "turn", "world", "country", "city",
               "approval", "tech"}
# value kind (classify) -> standard category id; suggestion_category() refines "count" and "float"
CATEGORIES = {"money": "money", "vital": "player", "ammo": "items", "scale": "game", "bool": "game",
              "count": "game", "float": "game"}


def name_words(name: str) -> list[str]:
    t = re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "_", name)
    return [w for w in re.split(r"[^A-Za-z0-9]+", t.lower()) if w]


def classify(name: str, vtype: str) -> str:
    """'money', 'vital', 'ammo', 'scale', 'bool', 'count' or 'float'."""
    words = set(name_words(name))
    if vtype == "bool":
        return "bool"
    if words & MONEY_WORDS:
        return "money"
    if words & VITAL_WORDS:
        return "vital"
    if words & AMMO_WORDS:
        return "ammo"
    if vtype in ("f32", "f64") and words & SCALE_WORDS:
        return "scale"
    return "count" if vtype not in ("f32", "f64") else "float"


def _pow10(m) -> int:
    """Largest power of ten <= m (at least 1)."""
    if m is None or not math.isfinite(m) or m < 1:
        return 1
    return 10 ** int(math.floor(math.log10(m)))


def _cap(vtype: str) -> float:
    integral, _lo, hi = _type_limits(vtype)
    if integral:
        return min(hi, _JSON_SAFE_INT)
    return 1e15 if vtype == "f64" else 1e9


def _num(v):
    """int when integral (written without .0), else float."""
    if isinstance(v, float) and v.is_integer() and abs(v) < _JSON_SAFE_INT:
        return int(v)
    return v


def _fmt_amount(a) -> str:
    return "{:,}".format(int(a)) if float(a).is_integer() else str(a)


def suggest(name: str, vtype: str, *, current=None, category: str | None = None) -> list[dict]:
    """Suggested cheats for value 'name' of type 'vtype' (see 'cheats suggest --help')."""
    kind = classify(name, vtype)
    cat = category or suggestion_category(name, vtype)[0]
    disp = humanize(name)
    integral = vtype not in ("f32", "f64")
    m = abs(current) if _is_num(current) and math.isfinite(current) else None
    cap = _cap(vtype)
    out: list[dict] = []

    def cheat(cid, title, control, action, **extra):
        d = {"id": cid, "name": title, "category": cat, "control": control, "action": action, "value": name}
        d.update(extra)
        out.append(d)

    def number(max_value):
        cheat(name.lower(), disp, "number", "set", min=0, max=_num(max_value), step=1)

    def freeze(title=None, cid=None):
        cheat(cid or "freeze_" + name.lower(), title or "Freeze " + disp, "toggle", "freeze")

    if kind == "bool":
        cheat(name.lower(), disp, "toggle", "set", on=1, off=0)
    elif kind == "money":
        number(cap)
        freeze()
        base = _pow10(m) if m is not None and m >= 10 else 1000
        for a in (base, base * 10):
            if a <= cap and (not integral or a <= _type_limits(vtype)[2]):
                cheat("add_%s_%d" % (name.lower(), a), "%s +%s" % (disp, _fmt_amount(a)), "button", "add",
                      amount=int(a))
    elif kind == "vital":
        freeze("Infinite " + disp, "infinite_" + name.lower())
        top = max(100, _pow10(m) * 10) if m is not None else (cap if integral and cap < 1e6 else 10000)
        number(min(top, cap))
    elif kind == "ammo":
        freeze("Infinite " + disp, "infinite_" + name.lower())
    elif kind == "scale":
        top = 10 if m is None or m <= 5 else _pow10(m) * 10
        cheat(name.lower(), disp, "slider", "set", min=0, max=_num(float(top)), step=0.1)
    else:
        top = max(100, _pow10(m) * 100) if m is not None else (cap if integral and cap < 1e6 else 1000000)
        number(min(top, cap))
        freeze()
    if category is None:
        for c in out:
            c["category"] = cat
    return out


def suggestion_category(name: str, vtype: str) -> tuple[str, str]:
    """(id, name) of the standard category a value's cheats go in."""
    kind = classify(name, vtype)
    cid = CATEGORIES[kind]
    if kind in ("count", "float"):
        words = set(name_words(name))
        if words & RESOURCE_WORDS:
            cid = "money"
        elif words & UNIT_WORDS:
            cid = "units"
        elif words & WORLD_WORDS:
            cid = "world"
    return cid, STANDARD_CATEGORY_NAMES[cid]


def cheat_details(c: dict) -> str:
    """Short text of a cheat's extra keys for tables: 'min 0, max 1000000, step 1'."""
    parts = []
    for k in ("to", "on", "off", "mask", "site", "bytes", "min", "max", "step", "amount", "plugin_command"):
        if k in c:
            v = c[k]
            if k == "mask" and _is_int(v):
                v = fmt_hex(int(v))
            elif _is_num(v):
                v = _num_text(v)
            parts.append("%s %s" % (k, v))
    if isinstance(c.get("options"), list):
        parts.append("%d options" % len(c["options"]))
    if c.get("requires"):
        parts.append("requires %s" % ",".join(map(str, c["requires"])))
    return ", ".join(parts)


def apply_suggestions(cf: CheatFile, cheats: list[dict]) -> tuple[list[str], list[str]]:
    """Add suggested cheats whose id is free (categories created as needed).
    Returns (added ids, skipped ids)."""
    added, skipped = [], []
    for c in cheats:
        if cf.cheat(c["id"]) is not None:
            skipped.append(c["id"])
            continue
        cf.ensure_category(c["category"])
        cf.add_cheat(c)
        added.append(c["id"])
    return added, skipped


# ================================================================== command line
def _profile():
    from . import profiles
    return profiles.active()


def default_cheat_file(explicit: str | None = None) -> str:
    """-f FILE, else the profile's cheats key, else trainer.json next to the profile's sigs."""
    if explicit:
        return os.path.abspath(explicit)
    prof = _profile()
    if prof is not None:
        if getattr(prof, "cheats", None):
            return prof.cheats
        if prof.sigs:
            return os.path.join(os.path.dirname(prof.sigs), "trainer.json")
    raise CheatFileError("no cheat file: pass -f FILE or --profile NAME")


def _load_sigs(cf: CheatFile):
    """(SigsFile or None, error text or None)."""
    from .sigsfile import SigsFile
    p = cf.sigs_path
    if p is None:
        return None, '"signatures" is not set'
    if not os.path.isfile(p):
        return None, "sigs.ini not found: %s" % p
    try:
        return SigsFile.load(p), None
    except ParadoxError as e:
        return None, str(e)


def _print_problems(problems: list[Problem]) -> None:
    for p in problems:
        print(str(p))


def init_file(out: str, *, process: str, sigs: str, module: str | None = None, exe: str | None = None,
              game_id: str | None = None, name: str | None = None, steam_appid: int | None = None,
              build: str | None = None, author: str = DEFAULT_AUTHOR, force: bool = False) -> CheatFile:
    """Create a cheat file (game info, builds[] from the exe on disk, empty values/categories/cheats)."""
    out = os.path.abspath(out)
    if os.path.exists(out) and not force:
        raise CheatFileError("%s already exists (use --force to overwrite it)" % out)
    if not re.search(RE_EXE, process or ""):
        raise CheatFileError("process %r is not an exe name like Game.exe" % process)
    gid = game_id_from(game_id or os.path.splitext(process)[0])
    builds = []
    if exe and os.path.isfile(exe):
        builds.append(exe_build(exe, build))
    elif exe:
        warn("exe not found, builds left empty: %s" % exe)
    else:
        warn("no exe given (--exe or the profile's exe), builds left empty")
    doc = new_document(game_id=gid, name=name or humanize(gid.replace("-", "_")), process=process,
                       module=module or process, sigs_rel=_rel(os.path.abspath(sigs), os.path.dirname(out)),
                       steam_appid=steam_appid, builds=builds, author=author)
    problems = validate_structure(doc)
    if problems:
        raise CheatFileError("the new cheat file would not be valid: %s" % "; ".join(map(str, problems)))
    cf = CheatFile(out, doc)
    cf.save()
    return cf


def cmd_init(args) -> int:
    from .util import print_kv
    prof = _profile()
    process = args.process or (prof.process if prof else None)
    if not process:
        raise CheatFileError("no process name: pass -p GAME.exe or --profile NAME")
    sigs = args.sigs or (prof.sigs if prof else None)
    if not sigs:
        raise CheatFileError("no sigs.ini: pass --sigs PATH or --profile NAME")
    sigs = os.path.abspath(sigs)
    out = args.output or (prof.cheats if prof is not None and prof.cheats else None) or \
        os.path.join(os.path.dirname(sigs), "trainer.json")
    cf = init_file(out, process=process, sigs=sigs, module=args.module or (prof.module if prof else None),
                   exe=args.exe or (prof.exe if prof else None),
                   game_id=args.id or (prof.name if prof else None),
                   name=args.name or (prof.title if prof and prof.title else None), steam_appid=args.steam_appid,
                   build=args.build or (prof.build if prof else None), author=args.author, force=args.force)
    g = cf.doc["game"]
    print("created %s" % cf.path)
    rows = [("game", "%s (%s)" % (g["name"], g["id"])), ("process", g["process"]), ("module", g["module"]),
            ("signatures", cf.doc["signatures"] + ("" if os.path.isfile(sigs) else "  (not found yet)"))]
    for b in g["builds"]:
        rows.append(("build", "%s timestamp %s size %s" % (b.get("label", "-"), b["pe_timestamp"], b["size_of_image"])))
    print_kv(rows, indent=2)
    print("next: run 'paradox-re find' (it adds what it finds), or 'paradox-re cheats add-value NAME -t TYPE "
          "--address EXPR -f \"%s\"'" % cf.path)
    return 0


def cmd_add_value(args) -> int:
    cf = CheatFile.load(default_cheat_file(args.file))
    t = args.type.lower()
    if t not in TYPES:
        from .types import ValueType
        try:
            t = ValueType.parse_name(t).short
        except ParadoxError:
            raise CheatFileError("bad type %r (one of: %s)" % (args.type, " ".join(TYPES))) from None
    try:
        expr = parse_address(args.address)
    except AddressError as e:
        raise CheatFileError("address: %s" % e) from None
    sigs, err = _load_sigs(cf)
    if sigs is not None:
        missing = [s for s in expr.signatures if s not in sigs]
        if missing and not args.force:
            raise CheatFileError("not in %s: %s (add the signatures first, or --force)" % (cf.sigs_path, ", ".join(missing)))
    for r in expr.refs:
        if r not in cf.values:
            raise CheatFileError("${%s}: there is no value %s" % (r, r))
    state = cf.set_value(args.name, t, args.address, replace=args.replace)
    if state == "unchanged":
        print("value %s is already %s %s" % (args.name, t, args.address))
        return 0
    cf.touch()
    cf.save()
    print("%s value %s (%s) = %s in %s" % (state, args.name, t, args.address, cf.path))
    return 0


def _parse_number(text: str, what: str):
    t = str(text).strip()
    try:
        if re.fullmatch(r"[+-]?0[xX][0-9A-Fa-f]+", t):
            return int(t, 16)
        if re.fullmatch(r"[+-]?[0-9]+", t):
            return int(t)
        v = float(t)
    except ValueError:
        raise CheatFileError("%s: %r is not a number" % (what, text)) from None
    if not math.isfinite(v):
        raise CheatFileError("%s: %r is not a finite number" % (what, text))
    return JsonFloat(t) if not v.is_integer() or "e" in t.lower() or "." in t else v


def _slug(text: str) -> str:
    t = re.sub(r"[^a-z0-9]+", "_", text.lower()).strip("_")
    if not t or not t[0].isalpha():
        t = "cheat_" + t
    return t


def cmd_add(args) -> int:
    cf = CheatFile.load(default_cheat_file(args.file))
    cid, name = args.id, args.name
    if not _rx(RE_ID, cid):
        # a display name was given: make the id from it
        name = name or cid
        cid = _slug(cid)
    ctl, act = args.control, args.action
    if (ctl, act) not in COMBOS:
        ok = sorted({a for (c, a) in COMBOS if c == ctl})
        raise CheatFileError("control %s cannot use action %s (possible: %s)" % (ctl, act, ", ".join(ok)))
    req, opt = COMBOS[(ctl, act)]
    cheat = {"id": cid, "name": name or humanize(cid), "category": args.category, "control": ctl, "action": act}
    given = {"value": args.value, "site": args.site, "bytes": args.bytes, "original": args.original,
             "plugin_command": args.plugin_command}
    for k in NUMBER_KEYS + ("mask",):
        v = getattr(args, k)
        if v is not None:
            given[k] = _parse_number(v, "--" + k)
    if args.option:
        opts = []
        for o in args.option:
            if "=" not in o:
                raise CheatFileError("--option needs NAME=VALUE, got %r" % o)
            n, v = o.rsplit("=", 1)
            opts.append({"name": n.strip(), "value": _parse_number(v, "--option %s" % n.strip())})
        given["options"] = opts
    if args.args is not None:
        try:
            given["args"] = loads(args.args)
        except CheatFileError as e:
            raise CheatFileError("--args: %s" % e) from None
    unused = [k for k, v in given.items() if v is not None and k not in req + opt]
    if unused:
        raise CheatFileError("%s/%s does not take %s" % (ctl, act, ", ".join("--" + k.replace("_", "-") for k in unused)))
    missing = [k for k in req if given.get(k) is None]
    if missing:
        raise CheatFileError("%s/%s needs %s" % (ctl, act, ", ".join("--" + k.replace("_", "-") for k in missing)))
    for k in req + opt:
        if given.get(k) is not None:
            cheat[k] = given[k]
    for k in ("description", "hotkey", "requires", "warning"):
        v = getattr(args, k)
        if v:
            cheat[k] = v
    before = {str(p) for p in validate(cf.doc, *_sigs_or_none(cf))}
    added_cat = cf.ensure_category(args.category)
    state = cf.add_cheat(cheat, replace=args.replace)
    cf.drop_empty_categories()        # a replaced cheat may have left its old category empty
    after = [p for p in validate(cf.doc, *_sigs_or_none(cf)) if p.level == "error" and str(p) not in before]
    if after and not args.force:
        _print_problems(after)
        raise CheatFileError("cheat %s was not added (fix the errors above, or --force)" % cid)
    cf.touch()
    cf.save()
    if added_cat:
        print("added category %s (%s)" % (args.category, cf.category(args.category)["name"]))
    print("%s cheat %s (%s/%s) in %s" % (state, cid, ctl, act, cf.path))
    return 0


def _sigs_or_none(cf: CheatFile) -> tuple:
    sigs, _err = _load_sigs(cf)
    return (sigs,)


def cmd_remove(args) -> int:
    cf = CheatFile.load(default_cheat_file(args.file))
    if args.value:
        for n in args.ids:
            if n not in cf.values:
                raise CheatFileError("no value %s in %s" % (n, cf.path))
            users = [u for u in cf.users_of_value(n) if u.split(" ", 1)[1] not in args.ids]
            if users and not args.force:
                raise CheatFileError("value %s is used by %s (remove them first, or --force)" % (n, ", ".join(users)))
        for n in args.ids:
            del cf.values[n]
            print("removed value %s" % n)
    else:
        for cid in args.ids:
            cf.remove_cheat(cid)
            print("removed cheat %s" % cid)
        users = {cid: [str(c.get("id")) for c in cf.cheats if isinstance(c, dict)
                       and isinstance(c.get("requires"), list) and cid in c["requires"]] for cid in args.ids}
        for cid, us in users.items():
            if us:
                warn("cheat%s %s still require%s %s" % ("s" if len(us) > 1 else "", ", ".join(us),
                                                         "" if len(us) > 1 else "s", cid))
        for cat in cf.drop_empty_categories():
            print("removed category %s (no cheat uses it any more)" % cat)
    cf.touch()
    cf.save()
    return 0


def cmd_list(args) -> int:
    cf = CheatFile.load(default_cheat_file(args.file))
    g = cf.game
    print("%s (%s), process %s, %s" % (g.get("name", "?"), g.get("id", "?"), g.get("process", "?"), cf.path))
    print()
    vrows = [(n, v.get("type", "?") if isinstance(v, dict) else "?", v.get("address", "?") if isinstance(v, dict) else "?")
             for n, v in cf.values.items()]
    if vrows:
        print_table(["VALUE", "TYPE", "ADDRESS"], vrows)
    else:
        print("no values")
    print()
    cat_names = {c.get("id"): c.get("name") for c in cf.categories if isinstance(c, dict)}
    order = {cid: i for i, cid in enumerate(cat_names)}
    cheats = [c for c in cf.cheats if isinstance(c, dict)]
    cheats.sort(key=lambda c: order.get(c.get("category"), len(order)))      # stable: file order within
    crows = [(cat_names.get(c.get("category"), c.get("category", "?")), c.get("id", "?"), c.get("name", "?"),
              c.get("control", "?"), c.get("action", "?"), c.get("value", c.get("site", "")), c.get("hotkey", ""),
              cheat_details(c)) for c in cheats]
    if crows:
        print_table(["CATEGORY", "ID", "NAME", "CONTROL", "ACTION", "VALUE", "HOTKEY", "DETAILS"], crows)
    else:
        print("no cheats")
    print()
    print("%d value%s, %d categor%s, %d cheat%s" % (len(vrows), "" if len(vrows) == 1 else "s", len(cat_names),
                                                    "y" if len(cat_names) == 1 else "ies", len(crows),
                                                    "" if len(crows) == 1 else "s"))
    return 0


def _exe_for(cf: CheatFile, explicit: str | None, proc=None) -> tuple[str | None, str]:
    """(exe to resolve the signatures against, or None and the reason)."""
    if explicit:
        if not os.path.isfile(explicit):
            raise CheatFileError("exe not found: %s" % explicit)
        return explicit, ""
    prof = _profile()
    mod = cf.module.lower()
    why = "pass --exe, -p or --profile"
    if prof is not None and prof.exe:
        if not os.path.isfile(prof.exe):
            why = "the profile's exe was not found (%s)" % prof.exe
        elif os.path.basename(prof.exe).lower() != mod:
            why = "the profile's exe is %s, not the module %s; pass --exe" % (os.path.basename(prof.exe), cf.module)
        else:
            return prof.exe, ""
    if proc is not None:
        m = proc.module(cf.module) if cf.module else proc.main_module
        if m is not None and m.path and os.path.isfile(m.path):
            return m.path, ""
    return None, why


def _build_note(cf: CheatFile, exe: str) -> Problem | None:
    from .pe import PEImage
    img = PEImage.from_file(exe)
    builds = cf.game.get("builds") if isinstance(cf.game.get("builds"), list) else []
    for b in builds:
        if isinstance(b, dict):
            try:
                if int(b.get("pe_timestamp", ""), 16) == img.timestamp and \
                        int(b.get("size_of_image", ""), 16) == img.size_of_image:
                    return None
            except ValueError:
                continue
    what = "timestamp 0x%08X, size 0x%X" % (img.timestamp, img.size_of_image)
    if not builds:
        return Problem("warning", "game", "builds is empty; the exe (%s) counts as not verified" % what)
    return Problem("warning", "game", "the exe (%s) is not in builds; the engine shows "
                   "\"not verified on this game version\"" % what)


def cmd_check(args) -> int:
    from .process import Process
    path = default_cheat_file(args.file)
    cf = CheatFile.load(path)
    sigs, sig_err = _load_sigs(cf)
    problems = validate(cf.doc, sigs, sigs_error=sig_err)
    structural = any(p.level == "error" for p in validate_structure(cf.doc))
    print("cheat file: %s" % cf.path)
    print("signatures: %s%s" % (cf.sigs_path or "-", " (%d entries)" % len(sigs) if sigs is not None else ""))
    proc = None
    try:
        if args.process:
            proc = Process.open(args.process)          # read only
        exe, why = (None, "") if structural else _exe_for(cf, args.exe, proc)
        if exe and sigs is not None:
            print("exe       : %s" % exe)
            note = _build_note(cf, exe)
            if note:
                problems.append(note)
            rows, probs = resolve_static(cf, sigs, exe)
            problems += probs
            print()
            if rows:
                print_table(["SIGNATURE", "KIND", "STATUS", "RESULT", "USED BY"], rows)
            else:
                print("no signatures used")
        elif not structural and sigs is not None and _sig_table(cf):
            problems.append(Problem("warning", "", "signatures not resolved: no exe on disk (%s)" % why))
        if proc is not None and sigs is not None and not structural:
            print()
            print("process   : %s (pid %d), read only" % (proc.name, proc.pid))
            gp = str(cf.game.get("process", ""))
            if gp and gp.lower() != proc.name.lower():
                problems.append(Problem("warning", "game", "process is %s, but -p opened %s" % (gp, proc.name)))
            try:
                rows, probs, _cur = evaluate_live(cf, sigs, proc)
            except AddressError as e:
                rows, probs = [], [Problem("error", "game", str(e))]
            problems += probs
            if rows:
                print_table(["VALUE", "TYPE", "ADDRESS", "SYMBOL", "CURRENT"], rows, "lllll")
    finally:
        if proc is not None:
            proc.close()
    if not structural and not any(isinstance(c, dict) and c.get("control") == "number" for c in cf.cheats):
        problems.append(Problem("warning", "cheats", "no cheat has a number control; every trainer should let the "
                                "player type a value for money or its main resource"))
    if problems:
        print()
        _print_problems(problems)
    nerr = sum(1 for p in problems if p.level == "error")
    nwarn = len(problems) - nerr
    print()
    print("%d value%s, %d cheat%s: %d error%s, %d warning%s" % (
        len(cf.values) if isinstance(cf.doc.get("values"), dict) else 0,
        "" if isinstance(cf.doc.get("values"), dict) and len(cf.values) == 1 else "s",
        len(cf.cheats) if isinstance(cf.doc.get("cheats"), list) else 0,
        "" if isinstance(cf.doc.get("cheats"), list) and len(cf.cheats) == 1 else "s",
        nerr, "" if nerr == 1 else "s", nwarn, "" if nwarn == 1 else "s"))
    return 1 if nerr else 0


def cmd_suggest(args) -> int:
    from .process import Process
    cf = CheatFile.load(default_cheat_file(args.file))
    v = cf.values.get(args.value)
    if not isinstance(v, dict):
        known = ", ".join(cf.values) or "none"
        raise CheatFileError("no value %s in %s (values: %s)" % (args.value, cf.path, known))
    t = v.get("type")
    if t not in TYPES:
        raise CheatFileError("value %s has no valid type" % args.value)
    current = None
    if args.around is not None:
        current = _parse_number(args.around, "--around")
    elif args.process:
        sigs, err = _load_sigs(cf)
        if sigs is None:
            raise CheatFileError(err)
        with Process.open(args.process) as p:
            ctx = LiveContext(cf, sigs, p)
            try:
                current = ctx.read(args.value)
            except AddressError as e:
                raise CheatFileError("cannot read %s: %s" % (args.value, e)) from None
        print("%s = %s (read from %s)" % (args.value, format_value(t, current), args.process))
    sug = suggest(args.value, t, current=current, category=args.category)
    rows = [(c["id"], c["name"], c["category"], c["control"], c["action"], cheat_details(c),
             "exists" if cf.cheat(c["id"]) is not None else "new") for c in sug]
    print("%s (%s) looks like a %s value" % (args.value, t, classify(args.value, t)))
    print_table(["ID", "NAME", "CATEGORY", "CONTROL", "ACTION", "DETAILS", "STATE"], rows)
    if not args.apply:
        print("run again with --apply to add the new ones")
        return 0
    added, skipped = apply_suggestions(cf, sug)
    if added:
        cf.touch()
        cf.save()
    print("added %d cheat%s to %s%s" % (len(added), "" if len(added) == 1 else "s", cf.path,
                                         "; %d already existed" % len(skipped) if skipped else ""))
    return 0


def cmd_schema(args) -> int:
    text = schema_text()
    if args.output:
        with open(args.output, "w", encoding="ascii", newline="\n") as f:
            f.write(text)
        print("wrote %s" % args.output)
    else:
        sys.stdout.write(text)
    return 0


def register_commands(subparsers) -> None:
    p = subparsers.add_parser(
        "cheats", help="cheat files (trainer.json): create, edit, suggest and check menu entries",
        description="Cheat files describe a trainer as data (docs/platform/CHEAT_FILE.md): named values "
                    "built from sigs.ini signatures, and the menu entries that act on them. FILE (-f) "
                    "defaults to the profile's cheats file, or trainer.json next to its sigs.ini.")
    ss = p.add_subparsers(dest="cheats_command", metavar="<subcommand>")
    ss.required = True

    def file_opt(sp):
        sp.add_argument("-f", "--file", metavar="FILE", help="cheat file (default: from --profile)")

    sp = ss.add_parser("init", help="create a trainer.json for a game",
                       description="Creates the cheat file with the game info filled in: process, module, "
                                   "the build of the exe on disk (PE timestamp and size), trainer version "
                                   "0.1.0 and the sigs.ini path.",
                       epilog="examples:\n"
                              "  cheats init --profile sr2030\n"
                              "  cheats init -p Game.exe --exe \"C:\\Games\\Game\\Game.exe\" --sigs mygame\\sigs.ini "
                              "--name \"My Game\"\n",
                       formatter_class=ExamplesFormatter)
    sp.add_argument("-o", "--output", help="cheat file to create (default: trainer.json next to the sigs.ini)")
    sp.add_argument("-p", "--process", metavar="GAME.exe", help="process name (default: the profile's)")
    sp.add_argument("--module", help="module the signatures scan (default: the process)")
    sp.add_argument("--exe", help="exe on disk, for builds[] (default: the profile's)")
    sp.add_argument("--sigs", help="sigs.ini of the game (default: the profile's)")
    sp.add_argument("--id", help="game id: lowercase letters, digits and - (default: the profile name)")
    sp.add_argument("--name", help="game name shown to users (default: the profile title)")
    sp.add_argument("--steam-appid", type=int, help="Steam app id")
    sp.add_argument("--build", help="label of the exe's build (default: v<file version>)")
    sp.add_argument("--author", default=DEFAULT_AUTHOR, help="trainer author (default %s)" % DEFAULT_AUTHOR)
    sp.add_argument("--force", action="store_true", help="overwrite an existing file")
    sp.set_defaults(func=cmd_init)

    sp = ss.add_parser("add-value", help="add a named value (type + address expression)",
                       description="Adds a value. The address is an expression over signature names: "
                                   "\"[[g_game]+game_off_world]+${player_index}*56+country_off_treasury\".",
                       epilog="example: cheats add-value gold -t i32 --address \"[[g_session]+0x18]+gold_off\"")
    sp.add_argument("name", help="value name (letters, digits, _)")
    sp.add_argument("-t", "--type", required=True, help="type: %s" % " ".join(TYPES))
    sp.add_argument("--address", "-a", required=True, help="address expression")
    sp.add_argument("--replace", action="store_true", help="overwrite an existing value of that name")
    sp.add_argument("--force", action="store_true", help="add even if a signature is not in sigs.ini yet")
    file_opt(sp)
    sp.set_defaults(func=cmd_add_value)

    combos = ", ".join("%s/%s" % k for k in COMBOS if k[1] != "plugin") + ", any/plugin"
    sp = ss.add_parser("add", help="add a menu entry (control + action)",
                       description="Adds a cheat. Combinations: %s. The keys each one needs are in "
                                   "docs/platform/CHEAT_FILE.md." % combos,
                       epilog="examples:\n"
                              "  cheats add freeze_treasury --name \"Freeze Treasury\" -c money "
                              "--control toggle --action freeze --value treasury --hotkey F1\n"
                              "  cheats add add_gold -c money --control button --action add --value gold "
                              "--amount 1000\n"
                              "  cheats add difficulty -c game --control select --action set --value diff "
                              "--option Easy=0 --option Hard=2",
                       formatter_class=ExamplesFormatter)
    sp.add_argument("id", help="cheat id (lowercase, digits, _); a display name also works, the id is made from it")
    sp.add_argument("--name", help="name shown in the menu (default: from the id)")
    sp.add_argument("-c", "--category", required=True, choices=STANDARD_CATEGORY_IDS,
                    help="standard category: %s (added to the file if missing)"
                         % ", ".join("%s (%s)" % c for c in STANDARD_CATEGORIES))
    sp.add_argument("--control", required=True, choices=CONTROLS)
    sp.add_argument("--action", required=True, choices=ACTIONS)
    sp.add_argument("--value", help="value the cheat acts on")
    for k, h in (("to", "value to write (freeze, button set)"), ("on", "value written when turned on"),
                 ("off", "value written when turned off"), ("mask", "bits to set (toggle bits)"),
                 ("min", "smallest value / factor"), ("max", "largest value / factor"), ("step", "step (> 0)"),
                 ("amount", "amount to add (may be negative)")):
        sp.add_argument("--" + k, help=h)
    sp.add_argument("--site", help="signature of the code to patch (toggle patch)")
    sp.add_argument("--bytes", help="patch bytes in hex, e.g. \"90 90\"")
    sp.add_argument("--original", help="original bytes at the site, in hex (checked before patching)")
    sp.add_argument("--option", action="append", metavar="NAME=VALUE", help="select option (repeat)")
    sp.add_argument("--plugin-command", help="plugin command (action plugin)")
    sp.add_argument("--args", help="plugin arguments as JSON")
    sp.add_argument("--description", help="one sentence shown with the cheat")
    sp.add_argument("--hotkey", help="F1, Ctrl+F2, Shift+Num5, ...")
    sp.add_argument("--requires", nargs="+", metavar="ID", help="cheats that must be on")
    sp.add_argument("--warning", help="shown before the first use")
    sp.add_argument("--replace", action="store_true", help="overwrite a cheat with the same id")
    sp.add_argument("--force", action="store_true", help="add even if the check finds errors")
    file_opt(sp)
    sp.set_defaults(func=cmd_add)

    sp = ss.add_parser("remove", help="remove cheats (or values with --value)")
    sp.add_argument("ids", nargs="+", metavar="ID", help="cheat ids (value names with --value)")
    sp.add_argument("--value", action="store_true", help="remove values instead of cheats")
    sp.add_argument("--force", action="store_true", help="remove a value even if cheats use it")
    file_opt(sp)
    sp.set_defaults(func=cmd_remove)

    sp = ss.add_parser("list", help="show the values and cheats as tables")
    file_opt(sp)
    sp.set_defaults(func=cmd_list)

    sp = ss.add_parser("check", help="validate the file, resolve its signatures and (with -p) read every value",
                       description="Applies every rule of the spec, resolves each signature the file uses "
                                   "against the exe on disk (--exe, the profile's exe, or the running "
                                   "module's file) and, with -p, evaluates every value in the running game "
                                   "(read only) and prints its current value. Exit code 1 on any error.",
                       epilog="examples:\n"
                              "  cheats check --profile sr2030                 rules + signatures on the exe on disk\n"
                              "  cheats check --profile sr2030 -p 1234         also read every value in process 1234\n"
                              "  cheats check -f game\\trainer.json --exe game.exe\n",
                       formatter_class=ExamplesFormatter)
    file_opt(sp)
    sp.add_argument("-p", "--process", metavar="NAME|PID",
                    help="running game to read the values from (read only; never implied by --profile)")
    sp.add_argument("--exe", help="exe on disk to resolve the signatures against")
    sp.set_defaults(func=cmd_check)

    sp = ss.add_parser("suggest", help="suggest cheats for a value from its name and type",
                       description="Money-like names (gold, cash, treasury, credits) get a number, a freeze "
                                   "and add buttons sized to the value; health, armor, energy, mana get "
                                   "'Infinite X' and a number; ammo gets 'Infinite X'; speed and multiplier "
                                   "floats get a slider; bool values a toggle (on 1, off 0); other values a "
                                   "number and a freeze. -p reads the current value (read only) to size the "
                                   "amounts.",
                       epilog="example: cheats suggest treasury -p Game.exe --apply")
    sp.add_argument("value", help="value name")
    sp.add_argument("-p", "--process", metavar="NAME|PID", help="read the current value from this process")
    sp.add_argument("--around", help="size the amounts for this value instead of reading it")
    sp.add_argument("-c", "--category", choices=STANDARD_CATEGORY_IDS,
                    help="standard category for the cheats (default: from the value name)")
    sp.add_argument("--apply", action="store_true", help="add the suggestions to the file")
    file_opt(sp)
    sp.set_defaults(func=cmd_suggest)

    sp = ss.add_parser("schema", help="print the JSON Schema of the format")
    sp.add_argument("-o", "--output", help="write it to this file")
    sp.set_defaults(func=cmd_schema)


__all__ = ["ACTIONS", "AddressError", "CHEAT_ORDER", "COMBOS", "CONTROLS", "CheatFile", "CheatFileError", "Expr",
           "FORMAT", "JsonFloat", "LiveContext", "Problem", "STANDARD_CATEGORIES", "TYPES", "apply_suggestions", "classify", "dumps",
           "evaluate_live", "exe_build", "fits", "init_file", "json_schema", "loads", "new_document",
           "parse_address",
           "register_commands", "resolve_static", "schema_text", "suggest", "validate", "validate_structure",
           "value_order"]
