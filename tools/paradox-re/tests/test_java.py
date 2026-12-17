"""Java class reader, on classes put together here."""
import io
import os
import struct
import tempfile
import unittest
import zipfile
from contextlib import redirect_stdout

from paradox_re import engine, java
from paradox_re.cli import main


class Pool:
    def __init__(self):
        self.out, self.n, self.seen = b"", 1, {}

    def _add(self, data, wide=False):
        if data not in self.seen:
            self.seen[data] = self.n
            self.out += data
            self.n += 2 if wide else 1
        return self.seen[data]

    def text(self, s):
        return self._add(b"\1" + struct.pack(">H", len(s.encode())) + s.encode())

    def cls(self, s):
        return self._add(b"\7" + struct.pack(">H", self.text(s)))

    def string(self, s):
        return self._add(b"\x08" + struct.pack(">H", self.text(s)))

    def long(self, v):
        return self._add(b"\5" + struct.pack(">q", v), True)

    def ref(self, tag, owner, name, desc):
        nt = self._add(b"\x0c" + struct.pack(">HH", self.text(name), self.text(desc)))
        return self._add(bytes([tag]) + struct.pack(">HH", self.cls(owner), nt))


def make(name, fields, methods):
    """fields: (access, name, desc); methods: (access, name, desc, function of the pool giving the code)."""
    p = Pool()
    head = struct.pack(">HHHH", 0x21, p.cls(name), p.cls("java/lang/Object"), 0)
    body = struct.pack(">H", len(fields))
    for a, n, d in fields:
        body += struct.pack(">HHHH", a, p.text(n), p.text(d), 0)
    body += struct.pack(">H", len(methods))
    for a, n, d, code in methods:
        c = code(p)
        attr = struct.pack(">HHI", 4, 4, len(c)) + c + struct.pack(">HH", 0, 0)
        body += struct.pack(">HHHHHI", a, p.text(n), p.text(d), 1, p.text("Code"), len(attr)) + attr
    return b"\xca\xfe\xba\xbe" + struct.pack(">HHH", 0, 52, p.n) + p.out + head + body + struct.pack(">H", 0)


def bag(hidden):
    def code(p):
        p.long(1 << 40)         # takes two places in the pool
        energy = p.ref(9, "game/Bag", hidden, "F")
        out = b"\x2a" + b"\xb4" + struct.pack(">H", energy) + b"\x57"      # aload_0, getfield, pop
        out += b"\x03" + b"\xaa"                                          # iconst_0, tableswitch
        out += b"\0" * (-len(out) % 4) + struct.pack(">iiiii", 20, 0, 1, 20, 20)
        out += b"\x12" + bytes([p.string("Low energy")]) + b"\x57"        # ldc, pop
        out += b"\x11" + struct.pack(">h", 300) + b"\x57"                 # sipush, pop
        return out + b"\xb8" + struct.pack(">H", p.ref(10, "game/a", "b", "()V")) + b"\xb1"
    return make("game/Bag", [(1, hidden, "F"), (9, "count", "I")], [(1, "update", "()V", code)])


class JavaTest(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.dir = t.name
        self.jar = self.write("Game", "aB")

    def write(self, name, hidden):
        path = os.path.join(self.dir, name)
        with zipfile.ZipFile(path, "w") as z:
            z.writestr("META-INF/MANIFEST.MF", "Manifest-Version: 1.0\r\nMain-Class: game.Main\r\n")
            z.writestr("game/Bag.class", bag(hidden))
            z.writestr("game/a.class", make("game/a", [], [(9, "b", "()V", lambda p: b"\xb1")]))
            z.writestr("org/lwjgl/Window.class", make("org/lwjgl/Window", [], []))
        return path

    def run_java(self, *a):
        out = io.StringIO()
        with redirect_stdout(out):
            code = main(["java", *a])
        return code, out.getvalue()

    def test_reads_a_class(self):
        c = java.read_class(bag("aB"))
        self.assertEqual((c.name, c.base), ("game/Bag", "java/lang/Object"))
        self.assertEqual([(m.name, m.desc, m.static) for m in c.fields], [("aB", "F", False), ("count", "I", True)])
        self.assertEqual([str(u) for u in java.uses(c, c.methods[0])],
                         ["get game/Bag.aB F", "text 'Low energy'", "number 300", "call game/a.b ()V"])

    def test_bad_files(self):
        for b in (b"", b"MZ" + b"\0" * 50, bag("aB")[:60], b"\xca\xfe\xba\xbe\0\0\0\x34\0\5\x63"):
            with self.assertRaises(java.JavaError):
                java.read_class(b)
        with self.assertRaises(java.JavaError):
            java.Jar(__file__)

    def test_finds_the_jar_beside_the_game(self):
        self.assertEqual(java.find_jars(self.dir), [self.jar])      # its name does not end in .jar
        code, out = self.run_java("info", "--exe", os.path.join(self.dir, "Game.exe"))
        self.assertEqual(code, 0)
        self.assertIn("game.Main", out)
        self.assertIn("3, 2 of them the game's own", out)
        self.assertIn("hidden names  100%", out)

    def test_find_show_uses(self):
        self.assertIn("text 'Low energy'", self.run_java("find", "energy", "--jar", self.jar)[1])
        self.assertIn("get game/Bag.aB F", self.run_java("show", "Bag", "--code", "--jar", self.jar)[1])
        self.assertIn("call game/Bag.update", self.run_java("uses", "game.a.b", "--jar", self.jar)[1])
        self.assertEqual(self.run_java("find", "nothing", "--jar", self.jar)[0], 1)

    def test_compare(self):
        out = self.run_java("compare", "Bag", "--jar", self.jar, "--with", self.write("New", "cD"))[1]
        self.assertIn("aB F -> cD F", out)
        self.assertIn("1 of 3 members", out)

    def test_engine_note(self):
        exe = os.path.join(self.dir, "Game.exe")
        info = engine.EngineInfo()
        os.mkdir(os.path.join(self.dir, "jre"))
        self.assertTrue(engine._detect_misc(info, exe, self.dir, [], False))
        self.assertEqual(info.engine, "Java")
        self.assertIn("java info", " ".join(info.notes))


if __name__ == "__main__":
    unittest.main()
