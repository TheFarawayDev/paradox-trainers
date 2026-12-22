"""Tests of paradox_re.unreal (the Unreal Engine reflection reader).

The fixture is a made-up game built in memory: a small PE image whose constant data carries the
class, property and function tables the reader looks for, and whose code has the few instructions
it decodes (the functions that name a class, register its natives, construct its base and set a
bool). No game files are needed. One more test reads a real Unreal game when PARADOX_RE_UNREAL_EXE
names its exe (read only, the file on disk; skipped otherwise).
"""
import contextlib
import io
import os
import shutil
import struct
import unittest
import uuid

import helpers
from paradox_re import cli
from paradox_re.engine import ue_version_from_resource
from paradox_re.pe import PEImage
from paradox_re.unreal import UnrealError, UnrealReflection
from paradox_re.util import ParadoxError

BASE = 0x140000000
TEXT, RDATA, DATA, IMAGE_SIZE = 0x1000, 0x2000, 0x4000, 0x5000
WORK = os.path.join(helpers.WORK_DIR, "unreal", "run-%d-%s" % (os.getpid(), uuid.uuid4().hex[:6]))

T_INT, T_FLOAT, T_BOOL, T_OBJECT, T_ARRAY, T_MAP, T_ENUM, T_BYTE = 0x03, 0x0A, 0x0C, 0x12, 0x16, 0x17, 0x1E, 0x00
NATIVE_BOOL = 0x40
CPF_NET = 0x20


def tearDownModule():
    shutil.rmtree(WORK, ignore_errors=True)
    try:
        os.rmdir(os.path.dirname(WORK))
    except OSError:
        pass


def run_cli(*argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        try:
            rc = cli.main(list(argv))
        except ParadoxError as e:
            err.write("error: %s\n" % e)
            rc = 1
    return rc, out.getvalue(), err.getvalue()


# ====================================================================== the made-up game
class _Section:
    """Bytes of one section, appended to; put() returns the RVA of what it added."""

    def __init__(self, rva: int, align: int):
        self.rva, self.align, self.data = rva, align, bytearray()

    def put(self, raw: bytes) -> int:
        while len(self.data) % self.align:
            self.data.append(0xCC if self.align == 16 else 0)
        at = self.rva + len(self.data)
        self.data += raw
        return at

    def patch(self, rva: int, raw: bytes) -> None:
        self.data[rva - self.rva:rva - self.rva + len(raw)] = raw


class _Game:
    def __init__(self, ue51: bool = False):
        self.ue51 = ue51        # lay the records out as Unreal Engine 5.1 does, not as 5.3
        self.code, self.ro = _Section(TEXT, 16), _Section(RDATA, 8)
        self.strings: dict[tuple[str, bool], int] = {}

    def text(self, s: str, wide: bool = False) -> int:
        key = (s, wide)
        if key not in self.strings:
            self.strings[key] = self.ro.put(s.encode("utf-16-le") + b"\0\0" if wide else s.encode("ascii") + b"\0")
        return self.strings[key]

    def func(self, build) -> int:
        """Adds a function. build(rva) returns its bytes; called twice so rip-relative operands
        can use the function's own address."""
        at = self.code.put(build(0))
        self.code.patch(at, build(at))
        return at

    @staticmethod
    def lea(prefix: bytes, at: int, target: int) -> bytes:
        """'lea reg, [rip + target]' placed at 'at' (prefix = the REX, opcode and ModRM bytes)."""
        return prefix + struct.pack("<i", target - (at + len(prefix) + 4))

    def prop(self, name: str, kind: int, offset: int = 0, flags: int = 0, dim: int = 1, set_fn: int = 0,
             gen_extra: int = 0, name_rva: int | None = None) -> int:
        n = self.text(name) if name_rva is None else name_rva
        if self.ue51:
            head = struct.pack("<QQQIIQQQ", BASE + n, 0, flags, kind | gen_extra, 0x45, dim, 0, 0)
            if kind == T_BOOL:
                return self.ro.put(head + struct.pack("<QQQ", 1, 0x60, BASE + set_fn if set_fn else 0))
            return self.ro.put(head + struct.pack("<QQ", offset, 0))
        head = struct.pack("<QQQIIQQ", BASE + n, 0, flags, kind | gen_extra, 0x45, 0, 0)
        if kind == T_BOOL:
            return self.ro.put(head + struct.pack("<HHIQ", dim, 1, 0x60, BASE + set_fn if set_fn else 0))
        return self.ro.put(head + struct.pack("<HHI", dim, offset, 0) + struct.pack("<Q", 0))

    def klass(self, name: str, size: int, props: list[int], funcs: list[tuple[str, int]], natives: list[tuple[str, int]],
              base_construct: int, package: str = "/Script/Demo", via_jump: bool = False) -> tuple[int, int]:
        """Adds a class: returns (RVA of its class record, RVA of the function that constructs it)."""
        natives_fn = 0
        if natives:
            array = self.ro.put(b"".join(struct.pack("<QQ", BASE + self.text(n), BASE + f) for n, f in natives))
            natives_fn = self.func(lambda at: self.lea(b"\x48\x8D\x15", at, array)
                                   + b"\x41\xB8" + struct.pack("<I", len(natives)) + b"\xC3")
        name_w, package_w = self.text(name, True), self.text(package, True)

        def register(at):
            raw = self.lea(b"\x48\x8D\x15", at, name_w)
            raw += self.lea(b"\x48\x8D\x0D", at + len(raw), package_w)
            if natives_fn:
                raw += self.lea(b"\x4C\x8D\x0D", at + len(raw), natives_fn)
            return raw + b"\xC7\x44\x24\x20" + struct.pack("<I", size) + b"\xC3"
        reg = self.func(register)
        if via_jump:        # a wrapper that jumps to the function, as a folded "no register" function does
            target = reg
            reg = self.func(lambda at: b"\xE9" + struct.pack("<i", target - (at + 5)))
        deps = self.ro.put(struct.pack("<QQ", BASE + base_construct, BASE + base_construct))
        prop_array = self.ro.put(b"".join(struct.pack("<Q", BASE + p) for p in props)) if props else 0
        links = self.ro.put(b"".join(struct.pack("<QQ", BASE + f, BASE + self.text(n)) for n, f in funcs)) if funcs else 0
        info = self.ro.put(struct.pack("<Q", 0))
        counts = 2 | (len(funcs) << 4) | (len(props) << 15)
        tail = struct.pack("<5I", 2, len(funcs), len(props), 0, 0x80) if self.ue51 else struct.pack("<II", counts, 0x80)
        record = self.ro.put(struct.pack("<QQQQQQQ", BASE + reg, BASE + self.text("Game"), BASE + info, BASE + deps,
                                         BASE + links if links else 0, BASE + prop_array if prop_array else 0, 0) + tail)
        construct = self.func(lambda at: self.lea(b"\x48\x8D\x15", at, record) + b"\xC3")
        return record, construct

    def image(self) -> bytes:
        img = bytearray(IMAGE_SIZE)
        img[0:2] = b"MZ"
        struct.pack_into("<I", img, 0x3C, 0x80)
        img[0x80:0x84] = b"PE\0\0"
        struct.pack_into("<HHIIIHH", img, 0x84, 0x8664, 3, 0x6A00BEEF, 0, 0, 240, 0x2022)
        opt = 0x98
        struct.pack_into("<H", img, opt, 0x20B)
        struct.pack_into("<Q", img, opt + 24, BASE)
        struct.pack_into("<II", img, opt + 32, 0x1000, 0x200)
        struct.pack_into("<II", img, opt + 56, IMAGE_SIZE, 0x400)
        struct.pack_into("<I", img, opt + 108, 16)
        for i, (name, va, size, chars) in enumerate([(b".text", TEXT, 0x1000, 0x60000020),
                                                     (b".rdata", RDATA, 0x2000, 0x40000040),
                                                     (b".data", DATA, 0x1000, 0xC0000040)]):
            o = opt + 240 + 40 * i
            img[o:o + len(name)] = name
            struct.pack_into("<IIII", img, o + 8, size, va, size, va)   # raw pointer = RVA: the file is the mapped image
            struct.pack_into("<I", img, o + 36, chars)
        assert len(self.code.data) <= 0x1000 and len(self.ro.data) <= 0x2000
        img[TEXT:TEXT + len(self.code.data)] = self.code.data
        img[RDATA:RDATA + len(self.ro.data)] = self.ro.data
        return bytes(img)


def build_game(break_property: bool = False, ue51: bool = False) -> tuple[bytes, dict]:
    g = _Game(ue51)
    ret = g.func(lambda at: b"\xC3")
    object_construct = g.func(lambda at: b"\x33\xC0\xC3")                     # the root class: no record
    set_alive = g.func(lambda at: b"\x80\x89" + struct.pack("<i", 0x51) + b"\x04\xC3")   # or byte ptr [rcx+0x51], 4
    set_whole = g.func(lambda at: b"\xC6\x81" + struct.pack("<i", 0x52) + b"\x01\xC3")   # mov byte ptr [rcx+0x52], 1
    add_coins = g.func(lambda at: b"\x90\xC3")
    base_props = [
        g.prop("Health", T_FLOAT, 0x30, CPF_NET),
        g.prop("Coins", T_INT, 0x34),
        g.prop("Scores", T_INT, 0),                       # the element of the array below
        g.prop("Scores", T_ARRAY, 0x40),
        g.prop("bAlive", T_BOOL, set_fn=set_alive),
        g.prop("bWhole", T_BOOL, set_fn=set_whole, gen_extra=NATIVE_BOOL),
        g.prop("UnderlyingType", T_BYTE, 0),              # of the enum below
        g.prop("Mood", T_ENUM, 0x53),
        g.prop("Prices", T_FLOAT, 1),                     # value and key of the map below
        g.prop("Prices_Key", T_INT, 0),
        g.prop("Prices", T_MAP, 0x58),
        g.prop("Slots", T_INT, 0x20, dim=4),
    ]
    if break_property:      # a name pointer that leads to something that is no name
        base_props[1] = g.prop("Coins", T_INT, 0x34, name_rva=g.ro.put(b"not a name!\0"))
    base, base_construct = g.klass("Base", 0x60, base_props, [("AddCoins", ret), ("OnHit", ret)],
                                   [("AddCoins", add_coins)], object_construct)
    hero_props = [g.prop("Target", T_OBJECT, 0x60, gen_extra=NATIVE_BOOL), g.prop("Coins2", T_INT, 0x68)]
    hero, _ = g.klass("Hero", 0x70, hero_props, [], [], base_construct, via_jump=True)
    other, _ = g.klass("Hero", 0x28, [], [("Go", ret)], [], object_construct, package="/Script/Other")
    return g.image(), {"base": base, "hero": hero, "other": other, "add_coins": add_coins}


def load(image: bytes) -> UnrealReflection:
    return UnrealReflection(PEImage.from_mapped(image, "Demo-Win64-Shipping.exe"))


# ====================================================================== tests
class ReaderTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.image, cls.rvas = build_game()
        cls.game = load(cls.image)

    def test_classes(self):
        self.assertEqual([(c.package, c.name) for c in self.game.classes],
                         [("/Script/Demo", "Base"), ("/Script/Demo", "Hero"), ("/Script/Other", "Hero")])
        base = self.game.cls("Base")
        self.assertEqual((base.size, base.params_rva, base.class_flags), (0x60, self.rvas["base"], 0x80))
        self.assertIsNone(base.super_name)
        self.assertEqual(base.functions, ["AddCoins", "OnHit"])
        self.assertEqual([(n.name, n.rva) for n in base.natives], [("AddCoins", self.rvas["add_coins"])])
        self.assertEqual(base.native("AddCoins").rva, self.rvas["add_coins"])
        self.assertIsNone(base.native("OnHit"))

    def test_properties(self):
        base = self.game.cls("Base")
        got = {p.name: (p.type, p.offset, p.mask) for p in base.properties if not p.inner}
        self.assertEqual(got, {
            "Health": ("Float", 0x30, 0), "Coins": ("Int", 0x34, 0), "Scores": ("Array", 0x40, 0),
            "bAlive": ("Bool", 0x51, 0x04), "bWhole": ("Bool", 0x52, 0xFF), "Mood": ("Enum", 0x53, 0),
            "Prices": ("Map", 0x58, 0), "Slots": ("Int", 0x20, 0)})
        self.assertEqual(sorted(p.name for p in base.properties if p.inner),
                         ["Prices", "Prices_Key", "Scores", "UnderlyingType"])
        self.assertEqual(base.prop("Scores").type, "Array")         # the member, not its element record
        self.assertTrue(base.prop("Health").replicated)
        self.assertFalse(base.prop("Coins").replicated)
        self.assertEqual(base.prop("Slots").array_dim, 4)
        self.assertEqual([base.prop(n).value_type for n in ("Health", "Coins", "bWhole", "bAlive", "Scores")],
                         ["f32", "i32", "bool", None, None])
        self.assertIsNone(base.prop("Nothing"))

    def test_base_class_and_wrapper(self):
        """A class whose registration record points to a wrapper that jumps to the real function,
        and whose first dependency constructs its base."""
        hero = [c for c in self.game.classes if c.name == "Hero" and c.package == "/Script/Demo"][0]
        self.assertEqual((hero.size, hero.super_name, hero.params_rva), (0x70, "Base", self.rvas["hero"]))
        self.assertEqual([c.name for c in self.game.chain(hero)], ["Hero", "Base"])
        names = [(c.name, p.name) for c, p in self.game.properties(hero, inherited=True)]
        self.assertIn(("Hero", "Target"), names)
        self.assertIn(("Base", "Health"), names)
        self.assertNotIn(("Base", "Prices_Key"), names)
        self.assertEqual([p.name for _c, p in self.game.properties(hero)], ["Target", "Coins2"])
        self.assertEqual(hero.prop("Target").type, "Object")

    def test_lookups(self):
        self.assertIs(self.game.cls("ABase"), self.game.cls("Base"))      # the C++ prefix may be given
        with self.assertRaises(UnrealError) as cm:
            self.game.cls("Hero")
        self.assertIn("2 native classes", str(cm.exception))
        with self.assertRaises(UnrealError):
            self.game.cls("Nothing")
        self.assertEqual([c.name for c in self.game.find_classes("bas")], ["Base"])
        self.assertEqual(len(self.game.find_classes("h*")), 2)
        self.assertEqual([(c.name, p.name) for c, p in self.game.find_properties("coins")],
                         [("Base", "Coins"), ("Hero", "Coins2")])
        self.assertEqual([(c.name, p.name) for c, p in self.game.find_properties("b?hole")], [("Base", "bWhole")])
        self.assertEqual(self.game.find_properties("prices_key"), [])     # element records are not members

    def test_refuses_an_image_without_tables(self):
        blank = bytearray(self.image)
        blank[RDATA:RDATA + 0x2000] = bytes(0x2000)
        with self.assertRaises(UnrealError) as cm:
            load(bytes(blank))
        self.assertIn("no Unreal class tables", str(cm.exception))

    def test_a_broken_record_drops_its_class_only(self):
        image, _ = build_game(break_property=True)
        game = load(image)
        self.assertEqual([(c.package, c.name) for c in game.classes],
                         [("/Script/Demo", "Hero"), ("/Script/Other", "Hero")])
        hero = game.classes[0]
        self.assertIsNone(hero.super_name)            # its base has no readable record any more
        self.assertEqual(game.chain(hero), [hero])

    def test_bool_without_a_readable_set_function(self):
        """A bit-field bool whose set function is not the expected instruction gets no offset."""
        image = bytearray(self.image)
        base = self.game.cls("Base")
        record = base.prop("bAlive").rva
        fn = struct.unpack_from("<Q", image, record + 0x38)[0] - BASE
        image[fn] = 0x90                              # no longer 'or byte ptr [rcx + ...], mask'
        game = load(bytes(image))
        self.assertEqual((game.cls("Base").prop("bAlive").offset, game.cls("Base").prop("bAlive").mask), (None, 0))
        self.assertEqual(game.cls("Base").prop("bWhole").offset, 0x52)


class Layout51Tests(ReaderTests):
    """The same game with the record layout of Unreal Engine 5.1: every test above again."""
    @classmethod
    def setUpClass(cls):
        cls.image, cls.rvas = build_game(ue51=True)
        cls.game = load(cls.image)

    def test_a_broken_record_drops_its_class_only(self):
        game = load(build_game(break_property=True, ue51=True)[0])
        self.assertEqual([(c.package, c.name) for c in game.classes],
                         [("/Script/Demo", "Hero"), ("/Script/Other", "Hero")])

    def test_bool_without_a_readable_set_function(self):
        image = bytearray(self.image)
        fn = struct.unpack_from("<Q", image, self.game.cls("Base").prop("bAlive").rva + 0x48)[0] - BASE
        image[fn] = 0x90
        self.assertEqual(load(bytes(image)).cls("Base").prop("bAlive").offset, None)


class EngineVersionTests(unittest.TestCase):
    def test_version_from_the_resource(self):
        self.assertEqual(ue_version_from_resource({"ProductVersion": "++UE5+Release-5.3-CL-29314046"}, {}), "5.3")
        self.assertEqual(ue_version_from_resource({"FileVersion": "++UE4+Release-4.27-CL-0"}, {}), "4.27")
        # a build made from source says only "UE5-CL-0"; its fixed file version is the engine's
        self.assertEqual(ue_version_from_resource({"ProductVersion": "UE5-CL-0"}, {"file_version": "5.3.2.0"}), "5.3.2")
        self.assertEqual(ue_version_from_resource({"ProductVersion": "UE5-CL-0"}, {"file_version": "1.0.0.0"}), "")
        self.assertEqual(ue_version_from_resource({"ProductVersion": "1.2"}, {"file_version": "5.3.2.0"}), "")
        self.assertEqual(ue_version_from_resource({}, {}), "")


class CliTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        os.makedirs(WORK, exist_ok=True)
        cls.exe = os.path.join(WORK, "Demo-Win64-Shipping.exe")
        with open(cls.exe, "wb") as f:
            f.write(build_game()[0])

    def test_info_and_classes(self):
        rc, out, err = run_cli("unreal", "info", "--exe", self.exe)
        self.assertEqual((rc, err), (0, ""))
        self.assertIn("native classes : 3", out)
        self.assertIn("/Script/Demo", out)
        rc, out, _ = run_cli("unreal", "classes", "hero", "--package", "Demo", "--exe", self.exe)
        self.assertEqual(rc, 0)
        self.assertIn("0x70", out)
        self.assertNotIn("/Script/Other", out)

    def test_class_and_props(self):
        rc, out, err = run_cli("unreal", "class", "Base", "--exe", self.exe)
        self.assertEqual((rc, err), (0, ""))
        self.assertIn("Bool (bit 0x04)", out)
        self.assertIn("Int[4]", out)
        self.assertIn("AddCoins", out)
        self.assertNotIn("Prices_Key", out)
        rc, out, _ = run_cli("unreal", "props", "*coins*", "--exe", self.exe)
        self.assertEqual(rc, 0)
        self.assertIn("0x34", out)
        self.assertIn("Coins2", out)

    def test_errors(self):
        rc, _out, err = run_cli("unreal", "info")
        self.assertEqual(rc, 1)
        self.assertIn("needs --exe", err)
        rc, _out, err = run_cli("unreal", "class", "Hero", "--exe", self.exe)
        self.assertEqual(rc, 1)
        self.assertIn("2 native classes", err)
        rc, _out, err = run_cli("unreal", "class", "--exe", self.exe)
        self.assertEqual(rc, 1)
        self.assertIn("needs a class name", err)


@unittest.skipUnless(os.path.isfile(os.environ.get("PARADOX_RE_UNREAL_EXE", "")),
                     "set PARADOX_RE_UNREAL_EXE to an Unreal Engine 5.3 game's shipping exe")
class RealGameTests(unittest.TestCase):
    def test_engine_classes(self):
        game = UnrealReflection.from_file(os.environ["PARADOX_RE_UNREAL_EXE"])
        controller = game.cls("Controller")
        self.assertEqual(controller.package, "/Script/Engine")
        self.assertEqual(game.cls("PlayerController").super_name, "Controller")
        for name in ("Pawn", "Character", "PlayerState"):
            p = controller.prop(name)
            self.assertEqual(p.type, "Object")
            self.assertTrue(0 < p.offset < (controller.size or 0x10000))
        self.assertEqual(game.cls("GameInstance").prop("LocalPlayers").type, "Array")
        self.assertTrue(all(p.offset is None or p.offset < 0x10000 for c in game.classes for p in c.properties))


if __name__ == "__main__":
    unittest.main()
