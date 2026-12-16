"""Tests of paradox_re.il2cpp (the IL2CPP metadata reader).

The fixture is a made-up game built in memory: a global-metadata.dat with five types and a small
PE image that carries the two registration structures the reader looks for. It is built for each
supported metadata version, so no game files are needed. One more test reads a real Unity IL2CPP
game when PARADOX_RE_IL2CPP_GAME names its folder (read only, files on disk; skipped otherwise).
"""
import contextlib
import io
import os
import shutil
import struct
import unittest
import uuid

import helpers
from paradox_re import cli, il2cpp
from paradox_re.il2cpp import Il2Cpp, Il2CppError, Metadata
from paradox_re.pe import PEImage
from paradox_re.util import ParadoxError

BASE = 0x180000000
TEXT, RDATA, DATA, IMAGE_SIZE = 0x1000, 0x2000, 0x4000, 0x5000
WORK = os.path.join(helpers.WORK_DIR, "il2cpp", "run-%d-%s" % (os.getpid(), uuid.uuid4().hex[:6]))

# method code addresses of the fixture
RVA_CTOR, RVA_UPDATE, RVA_ADD_GOLD, RVA_SHARED, RVA_POOL_GET_INT = 0x1000, 0x1100, 0x1140, 0x1180, 0x11C0


# globals of the fixture: kind and index of what each one holds
USAGES = {"player_class": (1, 1), "pool_int_class": (1, 15), "player_type": (2, 1), "add_gold": (3, 2),
          "gold_field": (4, 0), "literal": (5, 0), "pool_get_int": (6, 0)}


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
class _Heap:
    """A string heap: text -> offset."""

    def __init__(self):
        self.data = bytearray()
        self.index = {}

    def add(self, text: str) -> int:
        if text not in self.index:
            self.index[text] = len(self.data)
            self.data += text.encode("utf-8") + b"\0"
        return self.index[text]


class _Section:
    """Bytes of one section, appended in 8-byte aligned pieces; put() returns the RVA of a piece."""

    def __init__(self, rva: int):
        self.rva = rva
        self.data = bytearray()

    def put(self, blob: bytes) -> int:
        while len(self.data) % 8:
            self.data.append(0)
        at = self.rva + len(self.data)
        self.data += blob
        return at


def _ptr(rva: int) -> int:
    return BASE + rva if rva else 0


def _ptrs(rvas) -> bytes:
    return b"".join(struct.pack("<Q", _ptr(r)) for r in rvas)


def _compressed_i32(v: int) -> bytes:
    """A small non-negative int32 as IL2CPP's compressed integer (zigzag, one byte)."""
    assert 0 <= v < 0x40
    return bytes([v << 1])


def to_narrow(data: bytes) -> bytes:
    """The same metadata in the layout of version 108: row counts in the header, narrow indexes in the
    rows, and the generic method table and the method specs in the metadata file."""
    old = {}
    for i, name in enumerate(il2cpp._TABLES_27):
        off, size = struct.unpack_from("<ii", data, 8 + 8 * i)
        old[name] = data[off:off + size]
    formats = {"type_definitions": (il2cpp._TYPEDEF, il2cpp._TYPEDEF_COLS), "methods": il2cpp._METHOD_31,
               "fields": (il2cpp._FIELD, None), "parameters": (il2cpp._PARAM, None), "images": (il2cpp._IMAGE, None),
               "generic_containers": (il2cpp._CONTAINER, None), "field_defaults": (il2cpp._FIELD_DEFAULT, None),
               "generic_parameters": (il2cpp._GENERIC_PARAM, None), "field_refs": ("<ii", None)}
    tables = {}
    for name, (fmt, cols) in formats.items():
        rows = []
        for row in struct.iter_unpack(fmt, old[name]):
            if name == "type_definitions":                      # the element type column is gone
                row = row[:cols.index("element_type")] + row[cols.index("element_type") + 1:]
            out = b""
            spec = [(w, c) for c, w in il2cpp._ROWS_108[name] if c != "-"]
            for value, (width, _) in zip(row, spec):
                letter = width if width in "iIHB" else "B"      # every table of the fixture is tiny
                out += struct.pack("<" + letter, value & {"B": 0xFF, "H": 0xFFFF}.get(letter, 0xFFFFFFFF)
                                   if letter != "i" else value)
            rows.append(out + (b"\0" * 18 if name == "images" else b""))
        tables[name] = (b"".join(rows), len(rows))
    for name in ("strings", "string_literal_data", "default_data"):
        tables[name] = (old[name], 0)
    length, start = struct.unpack("<Ii", old["string_literals"])
    tables["string_literals"] = (struct.pack("<ii", start, start + length), 2)
    tables["interfaces"] = (b"\0", 1)                           # one type index: they are one byte wide here
    tables["specs_class"] = (struct.pack("<BB", 4, 0), 1)       # Pool`1::Get with class arguments <int>
    tables["generic_method_table"] = (struct.pack("<IIH", 0, 0, 0), 1)
    out = bytearray(8 + 12 * len(il2cpp._TABLES_108))
    struct.pack_into("<Ii", out, 0, il2cpp.MAGIC, 108)
    for i, name in enumerate(il2cpp._TABLES_108):
        blob, count = tables.get(name, (b"", 0))
        while len(out) % 4:
            out.append(0)
        struct.pack_into("<iiI", out, 8 + 12 * i, len(out), len(blob), count)
        out += blob
    return bytes(out)


def build_metadata(version: int) -> bytes:
    if version == 108:
        return to_narrow(build_metadata(31))
    compressed = version >= 29
    s = _Heap()
    s.add("")
    T_OBJ, T_PLAYER, T_STATE, T_POOL, T_VEC2, T_FLOAT, T_INT, T_VOID, T_CONST_FLOAT, T_STATIC_PLAYER, \
        T_STATIC_INT, T_VAR_T, T_ARRAY_T, T_CONST_INT, T_CONST_STRING, T_POOL_INT = range(16)

    def typedef(name, ns, byval, declaring, parent, container, flags, field_start, field_count, method_start,
                method_count, bitfield, token):
        types = (byval, byval) if version == 24 else (byval,)       # version 24 has a by-reference type as well
        return struct.pack(il2cpp._TYPEDEF_24 if version == 24 else il2cpp._TYPEDEF, s.add(name), s.add(ns),
                           *types, declaring, parent, -1, container, flags,
                           field_start, method_start, -1, -1, -1, -1, -1, -1, method_count, 0, field_count, 0, 0, 0,
                           0, 0, bitfield, token)

    typedefs = b"".join([
        typedef("Object", "System", T_OBJ, -1, -1, -1, 0x1, 0, 0, 0, 1, 0, 0x02000001),
        typedef("Player", "Game", T_PLAYER, -1, T_POOL_INT, -1, 0x1, 0, 6, 1, 3, 0, 0x02000002),   # : Pool<int>
        typedef("State", "", T_STATE, T_PLAYER, -1, -1, 0x102, 6, 2, 4, 0, 3, 0x02000003),   # nested enum
        typedef("Pool`1", "Game", T_POOL, -1, T_OBJ, 0, 0x1, 8, 1, 4, 1, 0, 0x02000004),
        typedef("Vec2", "Game", T_VEC2, -1, -1, -1, 0x109, 9, 2, 5, 1, 1, 0x02000005),
    ])
    fields = b"".join(struct.pack(il2cpp._FIELD, s.add(n), t, 0x04000001 + i) for i, (n, t) in enumerate([
        ("health", T_FLOAT), ("gold", T_INT), ("MaxHealth", T_CONST_FLOAT), ("Instance", T_STATIC_PLAYER),
        ("counter", T_STATIC_INT), ("Title", T_CONST_STRING),
        ("value__", T_INT), ("Alive", T_CONST_INT),
        ("items", T_ARRAY_T),
        ("x", T_FLOAT), ("y", T_FLOAT)]))

    def method(name, declaring, ret, param_start, param_count, container, token, flags, slot=0xFFFF):
        if version >= 31:
            return struct.pack(il2cpp._METHOD_31[0], s.add(name), declaring, ret, 0, param_start, container, token,
                               flags, 0, slot, param_count)
        return struct.pack(il2cpp._METHOD_27[0], s.add(name), declaring, ret, param_start, container, token, flags, 0,
                           slot, param_count)

    methods = b"".join([
        method(".ctor", 0, T_VOID, 0, 0, -1, 0x06000001, 0x1886),
        method("Update", 1, T_VOID, 0, 0, -1, 0x06000001, 0x0081),
        method("AddGold", 1, T_VOID, 0, 1, -1, 0x06000002, 0x0086),
        method("get_Health", 1, T_FLOAT, 1, 0, -1, 0x06000003, 0x0886),
        method("Get", 3, T_VAR_T, 1, 0, -1, 0x06000004, 0x00C6, slot=4),
        method("Zero", 4, T_VEC2, 1, 0, -1, 0x06000005, 0x0096),
    ])
    params = struct.pack(il2cpp._PARAM, s.add("amount"), 0x08000001, T_INT)
    images = b"".join([
        struct.pack(il2cpp._IMAGE, s.add("mscorlib.dll"), 0, 0, 1, 0, 0, -1, 1, 0, 0),
        struct.pack(il2cpp._IMAGE, s.add("Assembly-CSharp.dll"), 1, 1, 4, 0, 0, -1, 1, 0, 0),
    ])
    containers = struct.pack(il2cpp._CONTAINER, 3, 1, 0, 0)
    generic_params = struct.pack(il2cpp._GENERIC_PARAM, 0, s.add("T"), 0, 0, 0, 0)
    # constants: MaxHealth = 100.0, Title = "hero", Alive = 1
    title = b"hero"
    default_data = struct.pack("<f", 100.0)
    title_at = len(default_data)
    default_data += (_compressed_i32(len(title)) if compressed else struct.pack("<i", len(title))) + title
    alive_at = len(default_data)
    default_data += _compressed_i32(1) if compressed else struct.pack("<i", 1)
    field_defaults = b"".join([struct.pack(il2cpp._FIELD_DEFAULT, 2, T_FLOAT, 0),
                               struct.pack(il2cpp._FIELD_DEFAULT, 5, T_CONST_STRING, title_at),
                               struct.pack(il2cpp._FIELD_DEFAULT, 7, T_INT, alive_at)])
    literal = "hello world".encode("utf-8")
    string_literals = struct.pack("<Ii", len(literal), 0)
    field_refs = struct.pack("<ii", T_PLAYER, 1)        # Game.Player::gold

    tables = {"type_definitions": typedefs, "fields": fields, "methods": methods, "parameters": params,
              "images": images, "generic_containers": containers, "generic_parameters": generic_params,
              "default_data": default_data, "field_defaults": field_defaults, "string_literals": string_literals,
              "string_literal_data": literal, "field_refs": field_refs, "strings": bytes(s.data)}
    names = il2cpp._TABLES_27
    if version == 24:       # the globals are listed here; the last two pairs name no global of the fixture
        names = il2cpp._TABLES_24
        tables["usage_pairs"] = b"".join(
            struct.pack("<II", slot, kind << 29 | index)
            for slot, (kind, index) in enumerate(USAGES.values())) + struct.pack("<IIII", 0, 1 << 29 | 999, 99, 1 << 29)
    out = bytearray(8 + 8 * len(names))
    struct.pack_into("<Ii", out, 0, il2cpp.MAGIC, version)
    for i, name in enumerate(names):
        blob = tables.get(name, b"")
        while len(out) % 4:
            out.append(0)
        struct.pack_into("<ii", out, 8 + 8 * i, len(out), len(blob))
        out += blob
    return bytes(out)


def build_image(version: int) -> bytes:
    """The mapped GameAssembly.dll of the fixture: .text (method bodies), .rdata (the registrations and
    everything they point to), .data (metadata usage globals)."""
    r = _Section(RDATA)
    r.put(b"\0" * 0x40)
    name_mscorlib = r.put(b"mscorlib.dll\0")
    name_game = r.put(b"Assembly-CSharp.dll\0")

    def il2cpp_type(data: int, code: int, attrs: int = 0) -> int:
        return r.put(struct.pack("<QI4x", data, (code << 16) | attrs))

    S, L = il2cpp.FIELD_STATIC, il2cpp.FIELD_LITERAL
    t_obj = il2cpp_type(0, il2cpp.T_OBJECT)
    t_player = il2cpp_type(1, il2cpp.T_CLASS)
    t_state = il2cpp_type(2, il2cpp.T_VALUETYPE)
    t_pool = il2cpp_type(3, il2cpp.T_CLASS)
    t_vec2 = il2cpp_type(4, il2cpp.T_VALUETYPE)
    t_float = il2cpp_type(0, il2cpp.T_R4)
    t_int = il2cpp_type(0, il2cpp.T_I4)
    t_void = il2cpp_type(0, il2cpp.T_VOID)
    t_const_float = il2cpp_type(0, il2cpp.T_R4, S | L)
    t_static_player = il2cpp_type(1, il2cpp.T_CLASS, S)
    t_static_int = il2cpp_type(0, il2cpp.T_I4, S)
    t_var = il2cpp_type(0, il2cpp.T_VAR)
    t_array = il2cpp_type(_ptr(t_var), il2cpp.T_SZARRAY)
    t_const_int = il2cpp_type(0, il2cpp.T_I4, S | L)
    t_const_string = il2cpp_type(0, il2cpp.T_STRING, S | L)
    inst_int = r.put(struct.pack("<I4xQ", 1, _ptr(r.put(_ptrs([t_int])))))        # Il2CppGenericInst <int>
    generic_class = r.put(struct.pack("<QQQ", 3 if version == 24 else _ptr(t_pool), _ptr(inst_int), 0))  # Pool<int>
    t_pool_int = il2cpp_type(_ptr(generic_class), il2cpp.T_GENERICINST)
    types = [t_obj, t_player, t_state, t_pool, t_vec2, t_float, t_int, t_void, t_const_float, t_static_player,
             t_static_int, t_var, t_array, t_const_int, t_const_string, t_pool_int]
    type_table = r.put(_ptrs(types))
    generic_classes = r.put(_ptrs([generic_class]))
    generic_insts = r.put(_ptrs([inst_int]))
    method_specs = r.put(struct.pack("<iii", 4, 0, -1))              # Pool`1::Get with class arguments <int>
    generic_method_table = r.put(struct.pack("<iiii", 0, 0, 0, -1))  # spec 0 -> generic method pointer 0
    generic_method_pointers = r.put(_ptrs([RVA_POOL_GET_INT]))

    field_offsets = r.put(_ptrs([
        0,
        r.put(struct.pack("<6i", 0x10, 0x14, 0, 0, il2cpp.THREAD_STATIC, 0)),
        r.put(struct.pack("<2i", 0x10, 0)),
        r.put(struct.pack("<1i", 0)),                                # generic definition: no layout
        r.put(struct.pack("<2i", 0x10, 0x14)),
    ]))
    sizes = r.put(_ptrs([
        r.put(struct.pack("<IiII", 0x10, 0, 0, 0)),
        r.put(struct.pack("<IiII", 0x18, 0, 8, 4)),
        r.put(struct.pack("<IiII", 0x14, 0, 0, 0)),
        r.put(struct.pack("<IiII", 0, 0, 0, 0)),
        r.put(struct.pack("<IiII", 0x18, 0, 0, 0)),
    ]))
    r.put(b"\0" * 0x20)
    first_usage = DATA + 0x10
    usage_table = r.put(_ptrs([first_usage + 8 * i for i in range(len(USAGES))])) if version == 24 else 0
    if version == 108:
        metadata_registration = r.put(struct.pack(
            "<12Q", 1, _ptr(generic_classes), 1, _ptr(generic_insts), len(types), _ptr(type_table), 5,
            _ptr(field_offsets), 5, _ptr(sizes), 0, 0))
    else:
        metadata_registration = r.put(struct.pack(
            "<16Q", 1, _ptr(generic_classes), 1, _ptr(generic_insts), 1, _ptr(generic_method_table), len(types),
            _ptr(type_table), 1, _ptr(method_specs), 5, _ptr(field_offsets), 5, _ptr(sizes),
            len(USAGES) if version == 24 else 0, _ptr(usage_table)))

    mod_mscorlib = r.put(struct.pack("<QQQ", _ptr(name_mscorlib), 1, _ptr(r.put(_ptrs([RVA_CTOR])))))
    mod_game = r.put(struct.pack("<QQQ", _ptr(name_game), 5, _ptr(r.put(_ptrs(
        [RVA_UPDATE, RVA_ADD_GOLD, RVA_SHARED, 0, RVA_SHARED])))))
    modules = r.put(_ptrs([mod_mscorlib, mod_game]))
    r.put(b"\0" * 0x40)
    head = [0, 0, 1, _ptr(generic_method_pointers), 0]
    # the fields between the generic method pointers and the module array differ between versions
    middle = [0] * (10 if version >= 31 else 8)
    code_registration = r.put(struct.pack("<%dQ" % (len(head) + len(middle) + 2), *head, *middle, 2, _ptr(modules)))
    assert len(r.data) <= DATA - RDATA

    d = _Section(DATA)
    d.put(struct.pack("<QQ", 0x1234, 0))
    usages = {name: d.put(struct.pack("<Q", 0 if version == 24 else (kind << 29) | (index << 1) | 1))
              for name, (kind, index) in USAGES.items()}       # version 24: empty until the game has run
    assert usages["player_class"] == first_usage
    d.put(struct.pack("<QQ", (1 << 29) | (999 << 1) | 1, 0x2000000A))    # index out of range; an even number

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
    code = 0x60000020
    for i, (name, va, size, chars) in enumerate([(b".text", TEXT, 0x1000, code), (b".rdata", RDATA, 0x2000, 0x40000040),
                                                 (b".data", DATA, 0x1000, 0xC0000040)]):
        o = opt + 240 + 40 * i
        img[o:o + len(name)] = name
        struct.pack_into("<IIII", img, o + 8, size, va, size, va)   # raw pointer = RVA: the file is the mapped image
        struct.pack_into("<I", img, o + 36, chars)
    for rva in (RVA_CTOR, RVA_UPDATE, RVA_ADD_GOLD, RVA_SHARED, RVA_POOL_GET_INT):
        img[rva] = 0xC3
    img[RDATA:RDATA + len(r.data)] = r.data
    img[DATA:DATA + len(d.data)] = d.data
    build_image.last = {"usages": usages, "code_registration": code_registration,
                        "metadata_registration": metadata_registration, "type_table": type_table}
    return bytes(img)


def make_game(version: int):
    image = build_image(version)
    info = dict(build_image.last)
    game = Il2Cpp(PEImage.from_mapped(image, "GameAssembly.dll"), Metadata(build_metadata(version)))
    return game, info


# ====================================================================== tests
class ReaderTests(unittest.TestCase):
    """The same checks for every supported metadata version."""

    def test_versions(self):
        self.assertEqual(il2cpp.SUPPORTED_VERSIONS, (24, 27, 29, 31, 108))

    def check_game(self, version: int):
        game, info = make_game(version)
        self.assertEqual(game.version, version)
        self.assertEqual(game.bin.metadata_registration_rva, info["metadata_registration"])
        self.assertEqual(game.bin.code_registration_rva, info["code_registration"])
        self.assertEqual(game.bin.types, (info["type_table"], 16))
        self.assertEqual(sorted(game.bin.modules), ["Assembly-CSharp.dll", "mscorlib.dll"])
        self.assertEqual([t.full_name for t in game.types],
                         ["System.Object", "Game.Player", "Game.Player.State", "Game.Pool`1", "Game.Vec2"])

        player = game.type("Game.Player")
        self.assertIs(game.type("Player"), player)                 # a unique short name works
        self.assertEqual((player.namespace, player.name, player.image), ("Game", "Player", "Assembly-CSharp.dll"))
        self.assertEqual(player.kind, "class")
        self.assertEqual(player.parent, "Game.Pool<int>")
        self.assertEqual((player.instance_size, player.static_size, player.thread_static_size), (0x18, 8, 4))
        health = player.field("health")
        self.assertEqual((health.type, health.offset, health.is_static, health.value_type), ("float", 0x10, False, "f32"))
        gold = player.field("gold")
        self.assertEqual((gold.type, gold.offset, gold.value_type), ("int", 0x14, "i32"))
        const = player.field("MaxHealth")
        self.assertTrue(const.is_literal)
        self.assertIsNone(const.offset)
        self.assertEqual(const.default, 100.0)
        self.assertEqual(player.field("Title").default, "hero")
        inst = player.field("Instance")
        self.assertEqual((inst.type, inst.offset, inst.is_static, inst.is_literal), ("Game.Player", 0, True, False))
        self.assertEqual(inst.describe().split(), ["static+0x0", "Game.Player", "Instance"])
        counter = player.field("counter")
        self.assertTrue(counter.is_thread_static)
        self.assertIn("thread static", counter.describe())
        with self.assertRaises(Il2CppError):
            player.field("nope")

        update = player.method("Update")
        self.assertEqual((update.rva, update.signature, update.is_static), (RVA_UPDATE, "void Update()", False))
        add = player.method("AddGold")
        self.assertEqual((add.rva, add.params, add.full_name), (RVA_ADD_GOLD, [("int", "amount")], "Game.Player::AddGold"))
        self.assertEqual(player.method("get_Health").return_type, "float")
        self.assertEqual(game.type("System.Object").method(".ctor").rva, RVA_CTOR)

        state = game.type("Game.Player.State")
        self.assertEqual((state.kind, state.namespace, state.name, state.declaring_index), ("enum", "Game", "Player.State", 1))
        self.assertEqual(state.field("value__").offset, 0x10)
        self.assertEqual(state.field("Alive").default, 1)

        pool = game.type("Game.Pool`1")
        self.assertIs(game.type("Game.Pool"), pool)
        self.assertEqual(pool.generic_params, ("T",))
        items = pool.field("items")
        self.assertEqual((items.type, items.offset), ("T[]", None))       # a generic definition has no layout
        get = pool.method("Get")
        self.assertEqual((get.rva, get.return_type, get.is_generic, get.slot), (0, "T", True, 4))
        self.assertEqual(game.type_info_globals(pool), [])

        vec = game.type("Game.Vec2")
        self.assertEqual(vec.kind, "struct")
        self.assertEqual([(f.name, f.offset) for f in vec.fields], [("x", 0x10), ("y", 0x14)])
        self.assertEqual(vec.method("Zero").return_type, "Game.Vec2")
        self.assertTrue(vec.method("Zero").is_static)

        # methods by address: identical bodies share one address
        self.assertEqual(game.method_at(RVA_UPDATE + 5).name, "Update")
        self.assertEqual(game.method_at(RVA_ADD_GOLD).name, "AddGold")
        self.assertIsNone(game.method_at(0x800))
        self.assertEqual(sorted(m.full_name for m in game.methods_at(RVA_SHARED)),
                         ["Game.Player::get_Health", "Game.Vec2::Zero"])
        self.assertEqual([m.full_name for m in game.find_methods("*player::add*")], ["Game.Player::AddGold"])
        self.assertEqual([t.full_name for t in game.find_types("vec")], ["Game.Vec2"])
        self.assertEqual([t.full_name for t in game.parents(player)], ["Game.Pool`1"])
        self.assertEqual(game.parents(game.type("Game.Vec2")), [])
        self.assertEqual([(o.name, f.name) for o, f in game.all_fields(player)], [("Player", "health"), ("Player", "gold")])

        # compiled generic instances
        gm = game.generic_methods
        self.assertEqual(len(gm), 1)
        self.assertEqual((gm[0].full_name, gm[0].rva, gm[0].class_args), ("Game.Pool<int>::Get", RVA_POOL_GET_INT, ("int",)))

        # metadata usage globals
        by_rva = {u.rva: u for u in game.metadata_usages()}
        u = info["usages"]
        self.assertEqual(len(by_rva), len(u))                      # the out-of-range and even slots are not usages
        self.assertEqual((by_rva[u["player_class"]].kind, by_rva[u["player_class"]].target), ("type_info", "Game.Player"))
        self.assertEqual(by_rva[u["pool_int_class"]].target, "Game.Pool<int>")
        self.assertEqual(by_rva[u["player_type"]].kind, "type")
        self.assertEqual((by_rva[u["add_gold"]].kind, by_rva[u["add_gold"]].target), ("method", "Game.Player::AddGold"))
        self.assertEqual((by_rva[u["gold_field"]].kind, by_rva[u["gold_field"]].target), ("field", "Game.Player::gold"))
        self.assertEqual((by_rva[u["literal"]].kind, by_rva[u["literal"]].target), ("string", "hello world"))
        self.assertEqual((by_rva[u["pool_get_int"]].kind, by_rva[u["pool_get_int"]].target),
                         ("method_ref", "Game.Pool<int>::Get"))
        self.assertEqual(game.type_info_globals(player), [u["player_class"]])
        self.assertEqual(game.type_info_globals("Game.Pool<int>"), [u["pool_int_class"]])

        text = game.format_type(player)
        self.assertIn("class Game.Player", text)
        self.assertIn("+0x10          float health", text)
        self.assertIn("0x%X" % RVA_ADD_GOLD, text)
        self.assertNotIn("AddGold", game.format_type(player, methods=False))
        self.assertIn(("metadata version", str(version)), game.describe())
        static = "0x98" if version == 108 else "0xB8"
        self.assertIn(("static fields", "[[class pointer] + %s] + field offset" % static), game.describe())

    def test_version_108(self):
        self.check_game(108)

    def test_version_31(self):
        self.check_game(31)

    def test_version_29(self):
        self.check_game(29)

    def test_version_27(self):
        self.check_game(27)

    def test_version_24(self):
        self.check_game(24)

    def test_method_definition_size_follows_the_version(self):
        self.assertEqual(struct.calcsize(Metadata(build_metadata(31)).layout.method), 36)
        self.assertEqual(struct.calcsize(Metadata(build_metadata(29)).layout.method), 32)
        self.assertEqual(len(Metadata(build_metadata(31)).methods), 6)
        self.assertEqual(len(Metadata(build_metadata(27)).methods), 6)


class RefusalTests(unittest.TestCase):
    def test_not_a_metadata_file(self):
        with self.assertRaisesRegex(Il2CppError, "not an IL2CPP metadata file"):
            Metadata(b"\0" * 64)
        with self.assertRaisesRegex(Il2CppError, "not an IL2CPP metadata file"):
            Metadata(b"abc")

    def test_unsupported_version(self):
        data = bytearray(build_metadata(31))
        for version in (23, 26, 32, 39):
            struct.pack_into("<i", data, 4, version)
            with self.assertRaisesRegex(Il2CppError, "version %d is not supported" % version):
                Metadata(bytes(data))

    def test_layout_mismatch_is_reported(self):
        # version 29 data read as version 31: the method table is not a multiple of 36 bytes
        data = bytearray(build_metadata(29))
        struct.pack_into("<i", data, 4, 31)
        with self.assertRaisesRegex(Il2CppError, "methods has size"):
            Metadata(bytes(data))

    def test_narrow_row_size_is_checked(self):
        data = bytearray(build_metadata(108))
        at = 8 + 12 * il2cpp._TABLES_108.index("fields") + 8
        struct.pack_into("<I", data, at, struct.unpack_from("<I", data, at)[0] + 1)
        with self.assertRaisesRegex(Il2CppError, "fields has 12 rows"):
            Metadata(bytes(data))

    def test_table_outside_the_file(self):
        data = build_metadata(31)
        with self.assertRaisesRegex(Il2CppError, "outside the file"):
            Metadata(data[:len(data) - 16])
        with self.assertRaisesRegex(Il2CppError, "header too short"):
            Metadata(data[:40])

    def test_binary_of_another_game(self):
        image = bytearray(build_image(31))
        meta = Metadata(build_metadata(31))
        # no module names: the code registration cannot be found
        blank = bytes(image).replace(b"mscorlib.dll\0", b"xxxxxxxx.dll\0").replace(b"Assembly-CSharp.dll\0",
                                                                                 b"Yyyyyyyy-ZZZZZZ.dll\0")
        with self.assertRaisesRegex(Il2CppError, "Il2CppCodeRegistration not found"):
            Il2Cpp(PEImage.from_mapped(blank, "GameAssembly.dll"), meta)
        # another number of types: the metadata registration does not fit this metadata file
        reg = build_image.last["metadata_registration"]
        struct.pack_into("<Q", image, reg + 0x50, 7)
        struct.pack_into("<Q", image, reg + 0x60, 7)
        with self.assertRaisesRegex(Il2CppError, "Il2CppMetadataRegistration not found"):
            Il2Cpp(PEImage.from_mapped(bytes(image), "GameAssembly.dll"), meta)

    def test_unknown_names(self):
        game, _ = make_game(31)
        with self.assertRaisesRegex(Il2CppError, "no type named"):
            game.type("Game.Nothing")
        with self.assertRaisesRegex(Il2CppError, "has no method"):
            game.type("Game.Player").method("Nothing")


class FilesAndCliTests(unittest.TestCase):
    """The reader on files in a game folder, and the il2cpp command."""

    @classmethod
    def setUpClass(cls):
        cls.game_dir = os.path.join(WORK, "My Game")
        meta_dir = os.path.join(cls.game_dir, "My Game_Data", "il2cpp_data", "Metadata")
        os.makedirs(meta_dir)
        cls.assembly = os.path.join(cls.game_dir, "GameAssembly.dll")
        cls.metadata = os.path.join(meta_dir, "global-metadata.dat")
        with open(cls.assembly, "wb") as f:
            f.write(build_image(31))
        with open(cls.metadata, "wb") as f:
            f.write(build_metadata(31))
        with open(os.path.join(cls.game_dir, "My Game.exe"), "wb") as f:
            f.write(b"MZ")

    def test_find_game_files(self):
        self.assertEqual(il2cpp.find_game_files(self.game_dir), (self.assembly, self.metadata))
        self.assertEqual(il2cpp.find_game_files(os.path.join(self.game_dir, "My Game.exe")),
                         (self.assembly, self.metadata))
        with self.assertRaisesRegex(Il2CppError, "no GameAssembly.dll"):
            il2cpp.find_game_files(WORK)
        game = Il2Cpp.from_game(self.game_dir)
        self.assertEqual(game.type("Game.Player").method("Update").rva, RVA_UPDATE)
        self.assertEqual(Il2Cpp.from_files(self.assembly, self.metadata).version, 31)

    def test_cli_info_and_type(self):
        rc, out, err = run_cli("il2cpp", "info", "--game", self.game_dir)
        self.assertEqual((rc, err), (0, ""))
        self.assertIn("metadata version", out)
        self.assertIn("Assembly-CSharp.dll", out)
        rc, out, err = run_cli("il2cpp", "type", "Game.Player", "--assembly", self.assembly, "--metadata", self.metadata)
        self.assertEqual((rc, err), (0, ""))
        self.assertIn("+0x14          int gold", out)
        self.assertIn("0x%X" % RVA_UPDATE, out)
        self.assertIn("class pointer globals", out)
        rc, out, _ = run_cli("il2cpp", "type", "Game.Player", "--no-methods", "--game", self.game_dir)
        self.assertEqual(rc, 0)
        self.assertNotIn("Update", out)

    def test_cli_lists(self):
        rc, out, _ = run_cli("il2cpp", "types", "game.*", "--game", self.game_dir)
        self.assertEqual(rc, 0)
        self.assertIn("Game.Vec2", out)
        self.assertNotIn("System.Object", out)
        rc, out, _ = run_cli("il2cpp", "methods", "*::AddGold", "--game", self.game_dir)
        self.assertEqual(rc, 0)
        self.assertIn("0x%X" % RVA_ADD_GOLD, out)
        rc, out, _ = run_cli("il2cpp", "at", "0x%X" % (RVA_ADD_GOLD + 3), "--game", self.game_dir)
        self.assertEqual(rc, 0)
        self.assertIn("Game.Player::AddGold+0x3", out)
        rc, out, _ = run_cli("il2cpp", "globals", "Pool", "--game", self.game_dir)
        self.assertEqual(rc, 0)
        self.assertIn("type_info", out)
        self.assertIn("method_ref", out)
        self.assertIn("Game.Pool<int>::Get", out)
        self.assertEqual(run_cli("il2cpp", "types", "nothing-like-this", "--game", self.game_dir)[0], 1)

    def test_cli_dump(self):
        out_file = os.path.join(WORK, "dump.txt")
        rc, out, err = run_cli("il2cpp", "dump", "-o", out_file, "--game", self.game_dir)
        self.assertEqual((rc, err), (0, ""))
        with open(out_file, encoding="utf-8") as f:
            text = f.read()
        self.assertIn("enum Game.Player.State", text)
        self.assertIn("0x%X Game.Pool<int>::Get" % RVA_POOL_GET_INT, text)

    def test_cli_errors(self):
        rc, _out, err = run_cli("il2cpp", "info", "--assembly", self.assembly)
        self.assertEqual(rc, 1)
        self.assertIn("give both", err)
        rc, _out, err = run_cli("il2cpp", "type", "Game.Nothing", "--game", self.game_dir)
        self.assertEqual(rc, 1)
        self.assertIn("no type named", err)
        rc, _out, err = run_cli("il2cpp", "info", "--game", WORK)
        self.assertEqual(rc, 1)
        self.assertIn("no GameAssembly.dll", err)


class ScanRangeTests(unittest.TestCase):
    """PEImage.text(): signatures are searched in .text and the code sections right behind it."""

    def image(self, sections):
        img = bytearray(0x8000)
        img[0:2] = b"MZ"
        struct.pack_into("<I", img, 0x3C, 0x80)
        img[0x80:0x84] = b"PE\0\0"
        struct.pack_into("<HHIIIHH", img, 0x84, 0x8664, len(sections), 1, 0, 0, 240, 0x2022)
        opt = 0x98
        struct.pack_into("<H", img, opt, 0x20B)
        struct.pack_into("<Q", img, opt + 24, BASE)
        struct.pack_into("<II", img, opt + 32, 0x1000, 0x200)
        struct.pack_into("<II", img, opt + 56, 0x8000, 0x400)
        struct.pack_into("<I", img, opt + 108, 16)
        for i, (name, va, vsize, chars) in enumerate(sections):
            o = opt + 240 + 40 * i
            img[o:o + len(name)] = name
            struct.pack_into("<IIII", img, o + 8, vsize, va, vsize, va)
            struct.pack_into("<I", img, o + 36, chars)
        return PEImage.from_mapped(bytes(img), "module.dll")

    def test_adjacent_code_section_joins_the_range(self):
        code, data = 0x60000020, 0x40000040
        img = self.image([(b".text", 0x1000, 0x1ACB, code), (b"il2cpp", 0x3000, 0x18AC, code),
                          (b".rdata", 0x5000, 0x800, data), (b".stub", 0x6000, 0x100, code)])
        self.assertEqual(img.text(), (0x1000, 0x48AC))

    def test_a_gap_ends_the_range(self):
        code = 0x60000020
        img = self.image([(b".text", 0x1000, 0x1000, code), (b"il2cpp", 0x3000, 0x1000, code)])
        self.assertEqual(img.text(), (0x1000, 0x2000))

    def test_first_code_section_without_text(self):
        code, data = 0x60000020, 0x40000040
        img = self.image([(b".rdata", 0x1000, 0x1000, data), (b"CODE", 0x2000, 0x1000, code),
                          (b"CODE2", 0x3000, 0x234, code)])
        self.assertEqual(img.text(), (0x2000, 0x3234))


@unittest.skipUnless(os.environ.get("PARADOX_RE_IL2CPP_GAME") and
                     os.path.isdir(os.environ.get("PARADOX_RE_IL2CPP_GAME", "")),
                     "set PARADOX_RE_IL2CPP_GAME to a Unity IL2CPP game's folder to read a real game (files only)")
class RealGameTests(unittest.TestCase):
    def test_reads_a_real_game(self):
        game = Il2Cpp.from_game(os.environ["PARADOX_RE_IL2CPP_GAME"])
        self.assertIn(game.version, il2cpp.SUPPORTED_VERSIONS)
        self.assertGreater(len(game.types), 1000)
        obj = game.type("System.Object")
        self.assertEqual(obj.image, "mscorlib.dll")
        code = [m for t in game.types for m in t.methods if m.rva]
        self.assertGreater(len(code), 1000)
        ranges = game.image.code_ranges()
        for m in code[::997]:
            self.assertTrue(any(b <= m.rva < e for b, e in ranges), m.full_name)
        string = game.type("System.String")
        self.assertEqual(string.field("_stringLength").offset, 0x10)
        self.assertEqual(string.field("_firstChar").offset, 0x14)


if __name__ == "__main__":
    unittest.main()
