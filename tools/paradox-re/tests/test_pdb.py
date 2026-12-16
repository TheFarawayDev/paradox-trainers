"""pdb.py against a made-up program database built in memory."""
import io
import os
import struct
import tempfile
import unittest
from contextlib import redirect_stdout

from paradox_re import pdb
from paradox_re.cli import main

BLOCK = 512
GUID = bytes(range(16))


def record(leaf: int, body: bytes) -> bytes:
    body += b"\0" * (-(len(body) + 4) % 4)
    return struct.pack("<HH", len(body) + 2, leaf) + body


def member(offset: int, type_index: int, name: str) -> bytes:
    b = struct.pack("<HHIH", pdb.LF_MEMBER, 3, type_index, offset) + name.encode() + b"\0"
    pad = -len(b) % 4
    return b + bytes(0xF0 | n for n in range(pad, 0, -1))


def structure(fields: int, size: int, name: str, forward: bool = False) -> bytes:
    return record(pdb.LF_STRUCTURE, struct.pack("<HHIIIH", 2, 0x80 if forward else 0, fields, 0, 0, size)
                  + name.encode() + b"\0")


def msf(streams: list) -> bytes:
    blocks = [b"", b"\0" * BLOCK, b"\0" * BLOCK]
    places = []
    for s in streams:
        own = []
        for i in range(0, len(s), BLOCK):
            own.append(len(blocks))
            blocks.append(s[i:i + BLOCK].ljust(BLOCK, b"\0"))
        places.append(own)
    d = struct.pack("<I", len(streams)) + b"".join(struct.pack("<I", len(s)) for s in streams)
    d += b"".join(struct.pack("<I", b) for own in places for b in own)
    dir_blocks = []
    for i in range(0, len(d), BLOCK):
        dir_blocks.append(len(blocks))
        blocks.append(d[i:i + BLOCK].ljust(BLOCK, b"\0"))
    map_block = len(blocks)
    blocks.append(struct.pack("<%dI" % len(dir_blocks), *dir_blocks).ljust(BLOCK, b"\0"))
    blocks[0] = (pdb.MAGIC + struct.pack("<6I", BLOCK, 1, len(blocks), len(d), 0, map_block)).ljust(BLOCK, b"\0")
    return b"".join(blocks)


def program() -> bytes:
    # 0x1000 forward Player, 0x1001 Player*, 0x1002 fields of Player, 0x1003 Player, 0x1004 fields of Game, 0x1005 Game
    types = (structure(0, 0, "Player", True)
             + record(pdb.LF_POINTER, struct.pack("<II", 0x1000, 8 << 13 | 0xC))
             + record(pdb.LF_FIELDLIST, member(0, 0x40, "health") + member(8, 0x41, "money"))
             + structure(0x1002, 16, "Player")
             + record(pdb.LF_FIELDLIST, member(0x40, 0x1001, "localPlayer"))
             + structure(0x1004, 0x48, "Game"))
    tpi = struct.pack("<5I", 20040203, 56, 0x1000, 0x1006, len(types)).ljust(56, b"\0") + types

    def proc(offset: int, size: int, name: str) -> bytes:
        return record(pdb.S_GPROC32, struct.pack("<3I", 0, 0, 0) + struct.pack("<5IHB", size, 0, 0, 0, offset, 1, 0)
                      + name.encode() + b"\0")
    module = struct.pack("<I", 4) + proc(0x10, 0x20, "Player::heal") + proc(0x40, 0x10, "Game::update")
    symbols = record(pdb.S_GDATA32, struct.pack("<IIH", 0x1005, 0x30, 2) + b"theGame\0")
    symbols += record(pdb.S_PUB32, struct.pack("<IIH", 2, 0x10, 1) + b"?heal@Player@@\0")
    headers = b"".join(struct.pack("<8sII24x", n, 0x1000, va) for n, va in ((b".text", 0x1000), (b".data", 0x5000)))
    mod = struct.pack("<34xHI24x", 5, len(module)) + b"game.obj\0game.obj\0"
    mod += b"\0" * (-len(mod) % 4)
    dbg = struct.pack("<11H", *[0xFFFF] * 5, 7, *[0xFFFF] * 5)
    dbi = struct.pack("<iIIHHHHHH5i", -1, 19990903, 1, 0, 0, 0, 0, 6, 0, len(mod), 0, 0, 0, 0)
    dbi += struct.pack("<IiiHHI", 0, len(dbg), 0, 0, 0x8664, 0)
    info = struct.pack("<3I", 20000404, 1, 1) + GUID
    return msf([b"", info, tpi, dbi + mod + dbg, b"", module, symbols, headers])


class PdbTests(unittest.TestCase):
    def setUp(self):
        self.p = pdb.Pdb(program())

    def test_functions(self):
        self.assertEqual([(f.rva, f.size, f.name) for f in self.p.functions],
                         [(0x1010, 0x20, "Player::heal"), (0x1040, 0x10, "Game::update")])
        self.assertEqual([f.rva for f in self.p.find_functions("heal")], [0x1010])
        self.assertEqual(self.p.function_at(0x102F).name, "Player::heal")
        self.assertIsNone(self.p.function_at(0x1030))

    def test_globals(self):
        g, = self.p.globals
        self.assertEqual((g.rva, g.name, self.p.type_name(g.type_index)), (0x5030, "theGame", "Game"))
        self.assertEqual([x.rva for x in self.p.publics], [0x1010])

    def test_types(self):
        i = self.p.type_index("Player")
        self.assertEqual(i, 0x1003)                     # the definition, not the forward declaration
        self.assertEqual([(m.offset, m.name, self.p.type_name(m.type_index)) for m in self.p.members(i)],
                         [(0, "health", "float"), (8, "money", "double")])
        m, = self.p.members(self.p.type_index("Game"))
        self.assertEqual((m.offset, self.p.type_name(m.type_index)), (0x40, "Player*"))
        self.assertEqual(self.p.resolve(m.type_index), i)
        self.assertIn("localPlayer", self.p.format_type(self.p.type_index("Game")))
        with self.assertRaises(pdb.PdbError):
            self.p.type_index("Nobody")

    def test_bad_files(self):
        with self.assertRaises(pdb.PdbError):
            pdb.Pdb(b"MZ" + b"\0" * 5000)
        self.assertFalse(self.p.matches(b"MZ" + b"\0" * 5000))

    def test_command_refuses_other_exe(self):
        with tempfile.TemporaryDirectory() as t:
            exe = os.path.join(t, "game.exe")
            with open(exe, "wb") as f:
                f.write(b"MZ" + b"\0" * 5000)
            with open(os.path.join(t, "game.pdb"), "wb") as f:
                f.write(program())
            with redirect_stdout(io.StringIO()):
                try:
                    code = main(["pdb", "info", "--exe", exe])
                except pdb.ParadoxError:
                    code = 1
            self.assertNotEqual(code, 0)


if __name__ == "__main__":
    unittest.main()
