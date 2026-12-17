"""Tests of 'collect', 'engine', the PE info reader and the .NET metadata reader.

Fake game installs are built under .work/ (copies of the test target plus small header files); no
real game folder is read. Live tests use only a target.exe started here, opened by pid.
"""
import getpass
import io
import json
import os
import shutil
import struct
import subprocess
import sys
import threading
import unittest
import uuid
import zipfile

import helpers  # noqa: F401  (sys.path, deny list)
from paradox_re import cli, collect as col, engine, profiles
from paradox_re.dotnet import Assembly, cheat_candidates, format_types
from paradox_re.peinfo import PEInfo, demangle_rtti, parse_version_info, rtti_classes, score_name, strings_of_interest

CSC = r"C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
MSCORLIB = r"C:\Windows\Microsoft.NET\Framework64\v4.0.30319\mscorlib.dll"
NOTEPAD32 = r"C:\Windows\SysWOW64\notepad.exe"

CS_SOURCE = r"""
using System.Collections.Generic;
namespace Game.Core {
    public class PlayerStats {
        public float health;
        public float maxHealth;
        public int gold;
        private int ammoCount;
        public static int HighScore;
        public const int MaxLevel = 99;
        public string playerName;
        public List<int> inventoryIds;
        public int[] slots;
        public double Stamina { get; set; }
        public void TakeDamage(float amount) { health -= amount; }
        public class Buff { public float cooldown; }
    }
    public enum Difficulty { Easy, Hard }
    public struct Coins { public long amount; }
}
public class Spawner { public float timer; private Game.Core.PlayerStats target; }
"""


def _work(name: str) -> str:
    d = os.path.join(helpers.WORK_DIR, "test_collect", "%s-%s" % (name, uuid.uuid4().hex[:8]))
    os.makedirs(d)
    return d


def _write(path: str, data: bytes = b"") -> str:
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)
    return path


def _copy_exe(dst: str) -> str:
    helpers.build_target()
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copyfile(helpers.TARGET_EXE, dst)
    return dst


def compile_assembly(out_dir: str) -> str | None:
    """Assembly-CSharp.dll compiled from CS_SOURCE with the .NET Framework compiler, or None."""
    if not os.path.isfile(CSC):
        return None
    src = os.path.join(out_dir, "src.cs")
    with open(src, "w", encoding="ascii") as f:
        f.write(CS_SOURCE)
    dll = os.path.join(out_dir, "Assembly-CSharp.dll")
    r = subprocess.run([CSC, "/nologo", "/target:library", "/out:" + dll, src], capture_output=True, text=True,
                       timeout=120, creationflags=0x08000000)
    return dll if r.returncode == 0 and os.path.isfile(dll) else None


# ------------------------------------------------------------------ minimal metadata writer
def build_metadata() -> bytes:
    """A small but valid ECMA-335 metadata root: Module, TypeRef (System.Object), TypeDef
    (<Module>, Game.Player with 3 fields and 1 method, nested Player/Wallet with 1 field), Field,
    MethodDef and NestedClass tables."""
    strings = bytearray(b"\0")
    blobs = bytearray(b"\0")

    def s(text):
        off = len(strings)
        strings.extend(text.encode() + b"\0")
        return off

    def blob(data):
        off = len(blobs)
        blobs.append(len(data))
        blobs.extend(data)
        return off

    mod_name, obj, sysns = s("Test.dll"), s("Object"), s("System")
    t_module, t_player, t_wallet, ns = s("<Module>"), s("Player"), s("Wallet"), s("Game")
    f_health, f_gold, f_name, f_coins = s("health"), s("<Gold>k__BackingField"), s("playerName"), s("coins")
    m_hit = s("TakeHit")
    sig_f32, sig_i32, sig_str, sig_i64 = blob(b"\x06\x0c"), blob(b"\x06\x08"), blob(b"\x06\x0e"), blob(b"\x06\x0a")
    sig_meth = blob(b"\x00\x00\x01")
    rows = {0x00: 1, 0x01: 1, 0x02: 3, 0x04: 4, 0x06: 1, 0x29: 1}
    tables = bytearray()
    tables += struct.pack("<HHHHH", 0, mod_name, 1, 0, 0)                          # Module
    tables += struct.pack("<HHH", (1 << 2) | 0, obj, sysns)                       # TypeRef System.Object
    ext_obj = (1 << 2) | 1                                                        # TypeDefOrRef -> TypeRef 1
    tables += struct.pack("<IHHHHH", 0, t_module, 0, 0, 1, 1)                     # TypeDef <Module>
    tables += struct.pack("<IHHHHH", 0x100001, t_player, ns, ext_obj, 1, 1)       # Game.Player
    tables += struct.pack("<IHHHHH", 0x100002, t_wallet, 0, ext_obj, 4, 2)        # Player/Wallet
    tables += struct.pack("<HHH", 0x0006, f_health, sig_f32)                      # public float health
    tables += struct.pack("<HHH", 0x0001, f_gold, sig_i32)                        # private int <Gold>k__..
    tables += struct.pack("<HHH", 0x0016, f_name, sig_str)                        # public static string
    tables += struct.pack("<HHH", 0x0006, f_coins, sig_i64)                       # Wallet.coins
    tables += struct.pack("<IHHHHH", 0, 0, 0x0086, m_hit, sig_meth, 1)            # MethodDef
    tables += struct.pack("<HH", 3, 2)                                            # NestedClass
    valid = sum(1 << t for t in rows)
    head = struct.pack("<IBBBBQQ", 0, 2, 0, 0, 1, valid, 0)
    head += b"".join(struct.pack("<I", rows[t]) for t in sorted(rows))
    streams = [("#~", bytes(head + tables)), ("#Strings", bytes(strings)), ("#Blob", bytes(blobs)),
               ("#GUID", b"\x11" * 16)]
    streams = [(n, d + b"\0" * (-len(d) % 4)) for n, d in streams]
    version = b"v4.0.30319\0\0"
    hdr_len = 16 + len(version) + 4 + sum(8 + ((len(n) + 4) & ~3) for n, _ in streams)
    root = struct.pack("<IHHII", 0x424A5342, 1, 1, 0, len(version)) + version + struct.pack("<HH", 0, len(streams))
    off = hdr_len
    body = b""
    for n, d in streams:
        name = n.encode() + b"\0"
        name += b"\0" * (-len(name) % 4)
        root += struct.pack("<II", off, len(d)) + name
        off += len(d)
        body += d
    assert len(root) == hdr_len
    return root + body


# ================================================================== privacy
class ScrubberTests(unittest.TestCase):
    def test_username_and_paths_replaced(self):
        user = os.environ.get("USERNAME") or getpass.getuser()
        home = os.path.expanduser("~")
        sc = col.Scrubber(r"D:\SteamLibrary\steamapps\common\Fake Game")
        samples = [
            os.path.join(home, "AppData", "Local", "thing.txt"),
            os.path.join(home, "AppData", "Local", "thing.txt").replace("\\", "/"),
            json.dumps(os.path.join(home, "Documents", "save.dat")),        # escaped backslashes
            "C:\\Users\\%s\\Desktop\\x.exe" % user.upper(),
            "C:/Users/%s/Desktop/x.exe" % user,
            "C:\\Users\\SomeoneElse\\Saved\\x.sav",
            "log: user %s started the game" % user,
        ]
        for text in samples:
            out = sc.text(text)
            if len(user) >= 3 and user.lower() not in col.COMMON_NAMES:
                self.assertNotIn(user.lower(), out.lower(), out)
            self.assertNotIn("SomeoneElse", out)
            self.assertIn("<USER>", out, out)
        self.assertEqual(sc.text(r"D:\SteamLibrary\steamapps\common\Fake Game\Bin\Game.exe"), "<GAME>\\Bin\\Game.exe")
        self.assertEqual(sc.text("d:/steamlibrary/steamapps/common/fake game/x.dll"), "<GAME>/x.dll")

    def test_explicit_names_steam_ids_mail(self):
        sc = col.Scrubber(r"C:\Games\Fake", home=r"C:\Users\jdoe42", user="jdoe42", machine="DESKTOP-ABC123",
                          repo=r"C:\Users\jdoe42\src\paradox-trainers")
        out = sc.text(r"C:\Users\jdoe42\src\paradox-trainers\tools\a.ini on DESKTOP-ABC123 by jdoe42 "
                      r"steam 76561198012345678 C:\Steam\userdata\12345678\config mail jdoe@example.com "
                      r"C:\Users\jdoe42\Downloads C:\Games\Fake\Game.exe")
        for bad in ("jdoe42", "DESKTOP-ABC123", "76561198012345678", "12345678", "jdoe@example.com", r"C:\Games\Fake"):
            self.assertNotIn(bad, out)
        for tag in ("<REPO>", "<MACHINE>", "<STEAMID>", "userdata\\<ID>", "<EMAIL>", "<USER>\\Downloads", "<GAME>"):
            self.assertIn(tag, out)
        self.assertEqual(sc.obj({"p": [r"C:\Users\jdoe42\x"]}), {"p": ["<USER>\\x"]})

    def test_common_user_names_do_not_eat_text(self):
        sc = col.Scrubber(None, home=r"C:\Users\user", user="user", machine="")
        self.assertEqual(sc.text("the user profile C:\\Users\\user\\x"), "the user profile <USER>\\x")


# ================================================================== PE reader
class PEInfoTests(unittest.TestCase):
    def test_target(self):
        helpers.build_target()
        with PEInfo.load(helpers.TARGET_EXE) as info:
            self.assertEqual(info.machine_name, "x64")
            self.assertEqual(info.bits, 64)
            self.assertIn(".text", [s.name for s in info.sections])
            self.assertIn("kernel32.dll", info.all_imports())
            self.assertFalse(info.is_dotnet)
            names = [s for s, _ in strings_of_interest(info, 50)]
            for w in ("treasury", "gold", "health", "ammo"):
                self.assertIn(w, names)

    @unittest.skipUnless(os.path.isfile(NOTEPAD32), "no 32-bit notepad")
    def test_pe32_and_version_resource(self):
        with PEInfo.load(NOTEPAD32) as info:
            self.assertEqual((info.machine_name, info.bits), ("x86", 32))
            self.assertTrue(info.version.get("FileVersion"))
            self.assertRegex(info.fixed_version.get("file_version", ""), r"^\d+\.\d+\.\d+\.\d+$")
            self.assertIn("user32.dll", info.all_imports())

    def test_version_info_parser_and_helpers(self):
        def node(key, value=b"", typ=1, children=b"", vlen=None):
            k = key.encode("utf-16-le") + b"\0\0"
            body = struct.pack("<HHH", 0, 0, typ) + k
            body += b"\0" * (-len(body) % 4)
            body += value
            body += b"\0" * (-len(body) % 4)
            body += children
            vl = (len(value) // 2 if typ == 1 else len(value)) if vlen is None else vlen
            return struct.pack("<HH", len(body), vl) + body[4:]
        val = "1.2.3".encode("utf-16-le") + b"\0\0"
        strings = node("FileVersion", val) + node("ProductName", "Fake".encode("utf-16-le") + b"\0\0")
        table = node("040904b0", children=strings)
        sfi = node("StringFileInfo", children=table)
        fixed = struct.pack("<13I", 0xFEEF04BD, 0x10000, 0x10002, 0x30004, 0x10002, 0x30004, 0, 0, 0, 0, 0, 0, 0)
        root = node("VS_VERSION_INFO", fixed, typ=0, children=sfi)
        fx, st = parse_version_info(root)
        self.assertEqual(fx["file_version"], "1.2.3.4")
        self.assertEqual(st, {"FileVersion": "1.2.3", "ProductName": "Fake"})
        self.assertEqual(demangle_rtti("CPlayer@game"), "game::CPlayer")
        self.assertIsNone(demangle_rtti("?$vector@H"))
        self.assertGreater(score_name("m_playerHealth"), score_name("m_window"))


# ================================================================== .NET metadata
class DotNetTests(unittest.TestCase):
    def test_synthetic_metadata(self):
        asm = Assembly.from_metadata(build_metadata())
        self.assertEqual(asm.name, "Test.dll")
        types = {t.full_name: t for t in asm.types}
        self.assertIn("Game.Player", types)
        self.assertIn("Game.Player/Wallet", types)
        p = types["Game.Player"]
        self.assertEqual(p.base, "System.Object")
        self.assertEqual([(f.name, f.type, f.cheat_type) for f in p.fields],
                         [("health", "float", "f32"), ("<Gold>k__BackingField", "int", "i32"),
                          ("playerName", "string", None)])
        self.assertTrue(p.fields[2].is_static)
        self.assertEqual(p.fields[1].display_name, "Gold (property)")
        self.assertEqual(p.methods, ["TakeHit"])
        self.assertEqual([(f.name, f.cheat_type) for f in types["Game.Player/Wallet"].fields], [("coins", "i64")])
        cands = cheat_candidates(asm.types)
        self.assertEqual({c.field.name for c in cands[:3]}, {"health", "<Gold>k__BackingField", "coins"})
        text, left = format_types(asm.types)
        self.assertIn("class Game.Player", text)
        self.assertIn("Gold (property)", text)
        self.assertEqual(left, 0)

    def test_compiled_assembly(self):
        d = _work("csc")
        try:
            dll = compile_assembly(d)
            if dll is None:
                self.skipTest("no C# compiler (csc.exe) available")
            asm = Assembly.from_file(dll)
            types = {t.full_name: t for t in asm.types}
            ps = types["Game.Core.PlayerStats"]
            fields = {f.name: f for f in ps.fields}
            self.assertEqual(fields["health"].cheat_type, "f32")
            self.assertEqual(fields["gold"].cheat_type, "i32")
            self.assertEqual(fields["ammoCount"].access, "private")
            self.assertTrue(fields["HighScore"].is_static)
            self.assertTrue(fields["MaxLevel"].is_literal)
            self.assertEqual(fields["inventoryIds"].type, "List<int>")
            self.assertEqual(fields["slots"].type, "int[]")
            self.assertEqual(fields["<Stamina>k__BackingField"].cheat_type, "f64")
            self.assertIn("TakeDamage", ps.methods)
            self.assertEqual(types["Game.Core.PlayerStats/Buff"].fields[0].name, "cooldown")
            self.assertEqual(types["Game.Core.Difficulty"].kind, "enum")
            self.assertEqual(types["Game.Core.Coins"].kind, "struct")
            self.assertEqual({f.name: f.type for f in types["Spawner"].fields}["target"], "Game.Core.PlayerStats")
            ranked = [(c.type.name, c.field.name) for c in cheat_candidates(asm.types)]
            self.assertLess(ranked.index(("PlayerStats", "health")), ranked.index(("PlayerStats", "maxHealth")))
            self.assertNotIn(("PlayerStats", "MaxLevel"), ranked)       # constants are not targets
        finally:
            shutil.rmtree(d, ignore_errors=True)

    @unittest.skipUnless(os.path.isfile(MSCORLIB), "mscorlib.dll not present")
    def test_mscorlib_smoke(self):
        asm = Assembly.from_file(MSCORLIB)          # read only
        self.assertEqual(asm.name, "mscorlib")
        self.assertGreater(len(asm.types), 1000)
        s = next(t for t in asm.types if t.full_name == "System.String")
        self.assertIn("Concat", s.methods)


# ================================================================== engine detection
def fake_unity(root: str, backend: str = "mono", csc_dir: str | None = None) -> str:
    exe = _copy_exe(os.path.join(root, "FakeGame.exe"))
    _copy_exe(os.path.join(root, "UnityPlayer.dll"))
    _write(os.path.join(root, "FakeGame_Data", "globalgamemanagers"), b"\0" * 20 + b"2021.3.16f1\0" + b"\0" * 40)
    if backend == "mono":
        dll = compile_assembly(csc_dir) if csc_dir else None
        target = os.path.join(root, "FakeGame_Data", "Managed", "Assembly-CSharp.dll")
        os.makedirs(os.path.dirname(target), exist_ok=True)
        if dll:
            shutil.copyfile(dll, target)
        else:
            _write(target, b"MZ")
        _write(os.path.join(root, "MonoBleedingEdge", "EmbedRuntime", "mono-2.0-bdwgc.dll"), b"MZ")
    else:
        _copy_exe(os.path.join(root, "GameAssembly.dll"))
        _write(os.path.join(root, "FakeGame_Data", "il2cpp_data", "Metadata", "global-metadata.dat"),
               struct.pack("<Ii", 0xFAB11BAF, 29) + b"\0" * 64)
    return exe


class EngineTests(unittest.TestCase):
    def setUp(self):
        self.dir = _work("engine")

    def tearDown(self):
        shutil.rmtree(self.dir, ignore_errors=True)

    def test_unity_il2cpp(self):
        exe = fake_unity(self.dir, "il2cpp")
        info = engine.detect(exe)
        self.assertEqual((info.engine, info.variant, info.version), ("Unity", "IL2CPP", "2021.3.16f1"))
        self.assertEqual(info.details["il2cpp_metadata_version"], 29)
        self.assertIn("game_assembly", info.files)

    def test_unity_mono(self):
        exe = fake_unity(self.dir, "mono")
        info = engine.detect(exe)
        self.assertEqual((info.engine, info.variant), ("Unity", "Mono"))
        self.assertTrue(info.files["assembly_csharp"].endswith("Assembly-CSharp.dll"))

    def test_unreal_launcher_and_version(self):
        ship = _copy_exe(os.path.join(self.dir, "Proj", "Binaries", "Win64", "Proj-Win64-Shipping.exe"))
        with open(ship, "ab") as f:
            f.write(b"\0++UE5+Release-5.3-CL-0\0")
        os.makedirs(os.path.join(self.dir, "Engine", "Binaries"))
        _write(os.path.join(self.dir, "Proj", "Content", "Paks", "Proj-Windows.pak"), b"x")
        launcher = _copy_exe(os.path.join(self.dir, "Proj.exe"))
        for exe in (launcher, ship):
            info = engine.detect(exe)
            self.assertEqual((info.engine, info.variant, info.version), ("Unreal Engine", "UE5", "5.3"))
            self.assertEqual(os.path.normcase(info.root), os.path.normcase(self.dir))
            self.assertEqual(os.path.normcase(info.files["shipping_exe"]), os.path.normcase(ship))

    def test_godot_gamemaker_rpgmaker_custom(self):
        g = os.path.join(self.dir, "godot")
        exe = _copy_exe(os.path.join(g, "Game.exe"))
        _write(os.path.join(g, "Game.pck"), b"GDPC" + struct.pack("<IIII", 2, 4, 2, 1))
        info = engine.detect(exe)
        self.assertEqual((info.engine, info.version), ("Godot", "4.2.1"))
        gm = os.path.join(self.dir, "gm")
        exe = _copy_exe(os.path.join(gm, "Game.exe"))
        gen8 = b"GEN8" + struct.pack("<I", 4) + b"\x00\x11\x00\x00"
        code = b"CODE" + struct.pack("<I", 4) + b"\x00" * 4
        _write(os.path.join(gm, "data.win"), b"FORM" + struct.pack("<I", len(gen8 + code)) + gen8 + code)
        info = engine.detect(exe)
        self.assertEqual((info.engine, info.variant), ("GameMaker", "VM"))
        self.assertEqual(info.details["bytecode_version"], 0x11)
        rm = os.path.join(self.dir, "rm")
        exe = _copy_exe(os.path.join(rm, "Game.exe"))
        _write(os.path.join(rm, "www", "js", "rpg_core.js"), b"//")
        self.assertEqual(engine.detect(exe).title, "RPG Maker (MV)")
        exe = _copy_exe(os.path.join(self.dir, "plain", "Plain.exe"))
        self.assertEqual(engine.detect(exe).engine, "custom")

    def test_steam_and_anticheat(self):
        lib = os.path.join(self.dir, "lib", "steamapps")
        exe = _copy_exe(os.path.join(lib, "common", "Fake Game", "bin", "Fake.exe"))
        _write(os.path.join(lib, "appmanifest_4242.acf"),
               b'"AppState"\n{\n\t"appid"\t\t"4242"\n\t"name"\t\t"Fake Game"\n\t"installdir"\t\t"Fake Game"\n'
               b'\t"LastOwner"\t\t"76561198000000001"\n\t"buildid"\t\t"777"\n}\n')
        _write(os.path.join(lib, "common", "Fake Game", "steam_api64.dll"), b"MZ")
        root = engine.game_root(exe)
        self.assertEqual(os.path.normcase(root), os.path.normcase(os.path.join(lib, "common", "Fake Game")))
        st = engine.steam_info(exe)
        self.assertEqual((st["appid"], st["name"], st["buildid"], st["steam_api"]),
                         (4242, "Fake Game", "777", "steam_api64.dll"))
        self.assertNotIn("76561198000000001", json.dumps(st))
        self.assertEqual(engine.find_anticheat(root), [])
        _write(os.path.join(root, "EasyAntiCheat", "EasyAntiCheat_x64.dll"), b"MZ")
        self.assertEqual({p for p, _ in engine.find_anticheat(root)}, {"EasyAntiCheat"})
        self.assertEqual(engine.find_anticheat("", ["C:/x/BEClient_x64.dll", "kernel32.dll"])[0][0], "BattlEye")

    def test_unity_game_assembly_with_another_name(self):
        data = os.path.join(self.dir, "Named_Data")
        for name, size in (("UnityEngine.dll", 900), ("Rock.dll", 500), ("Named.dll", 100)):
            _write(os.path.join(data, "Managed", name), b"x" * size)
        self.assertTrue(engine._unity_game_assembly(data, "Named").endswith("Named.dll"))
        self.assertTrue(engine._unity_game_assembly(data, "Other").endswith("Rock.dll"))
        _write(os.path.join(data, "Managed", "Assembly-CSharp.dll"), b"x")
        self.assertTrue(engine._unity_game_assembly(data, "Named").endswith("Assembly-CSharp.dll"))

    def test_modern_dotnet_game(self):
        exe = _copy_exe(os.path.join(self.dir, "net", "Game.exe"))
        _write(os.path.join(self.dir, "net", "Game.runtimeconfig.json"), b"{}")
        _write(os.path.join(self.dir, "net", "coreclr.dll"), b"")
        info = engine.detect(exe)
        self.assertEqual((info.engine, info.confidence), (".NET", "high"))
        self.assertIn("In-game helpers", " ".join(info.notes))

    def test_engine_command(self):
        exe = fake_unity(self.dir, "il2cpp")
        out = io.StringIO()
        old = sys.stdout
        sys.stdout = out
        try:
            rc = cli.main(["engine", "--exe", exe])
            rc_json = cli.main(["engine", "--exe", exe, "--json"])
        finally:
            sys.stdout = old
        self.assertEqual((rc, rc_json), (0, 0))
        text = out.getvalue()
        self.assertIn("Unity (IL2CPP) 2021.3.16f1", text)
        self.assertTrue(all(ord(c) < 128 for c in text))


# ================================================================== collect
def _unzip(path: str) -> dict:
    with zipfile.ZipFile(path) as z:
        return {n: z.read(n) for n in z.namelist()}


class CollectStaticTests(unittest.TestCase):
    def setUp(self):
        self.dir = _work("static")
        self.sessions = os.path.join(self.dir, "sessions")
        os.makedirs(self.sessions)

    def tearDown(self):
        shutil.rmtree(self.dir, ignore_errors=True)

    def test_unity_mono_bundle_is_private(self):
        lib = os.path.join(self.dir, "steamapps")
        root = os.path.join(lib, "common", "Fake Game")
        exe = fake_unity(root, "mono", csc_dir=self.dir)
        _write(os.path.join(root, "steam_appid.txt"), b"4242")
        _write(os.path.join(lib, "appmanifest_4242.acf"),
               b'"AppState"\n{\n"appid" "4242"\n"installdir" "Fake Game"\n"LastOwner" "76561198000000001"\n}\n')
        out = os.path.join(self.dir, "out.zip")
        b = col.collect(exe=exe, out=out, sessions_dir=self.sessions)
        self.assertTrue(b.written)
        files = _unzip(out)
        self.assertIn("REPORT.md", files)
        self.assertIn("game.json", files)
        facts = json.loads(files["game.json"])
        self.assertEqual(facts["engine"]["engine"], "Unity")
        self.assertEqual(facts["game"]["steam"]["appid"], 4242)
        self.assertEqual(facts["game"]["exe"], "<GAME>/FakeGame.exe")
        if os.path.isfile(CSC):
            self.assertIn("unity_types.txt", files)
            self.assertIn(b"PlayerStats", files["unity_candidates.txt"])
            self.assertIn("PlayerStats", files["REPORT.md"].decode())
        user = os.environ.get("USERNAME") or getpass.getuser()
        for name, data in files.items():
            text = data.decode("ascii")                      # everything is plain ASCII
            self.assertNotIn(os.path.expanduser("~").lower(), text.lower(), name)
            self.assertNotIn(self.dir.lower(), text.lower().replace("/", "\\"), name)
            self.assertNotIn("76561198000000001", text, name)
            if len(user) >= 3 and user.lower() not in col.COMMON_NAMES:
                self.assertNotIn(user.lower(), text.lower(), name)
            machine = os.environ.get("COMPUTERNAME", "")
            if len(machine) >= 3:
                self.assertNotIn(machine.lower(), text.lower(), name)
        report = files["REPORT.md"].decode()
        self.assertIn("## What to do next", report)
        self.assertIn("Create a profile", report)

    def test_preview_writes_nothing_and_cli(self):
        exe = fake_unity(os.path.join(self.dir, "g"), "il2cpp")
        out = os.path.join(self.dir, "p.zip")
        buf = io.StringIO()
        old = sys.stdout
        sys.stdout = buf
        try:
            rc = cli.main(["collect", "--exe", exe, "--out", out, "--preview", "--show-report"])
        finally:
            sys.stdout = old
        self.assertEqual(rc, 0)
        self.assertFalse(os.path.exists(out))
        text = buf.getvalue()
        self.assertIn("nothing was written", text)
        self.assertIn("IL2CPP", text)
        self.assertIn("metadata v29", text)

    def test_size_limit(self):
        b = col.Bundle(os.path.join(self.dir, "x.zip"))
        big = os.urandom(300 * 1024)
        lines = b"\n".join(big[i:i + 64] for i in range(0, len(big), 64))
        parts = [col.Part("sigs.ini", b"[a]\n", 90), col.Part("strings.txt", lines, 20), col.Part("blob.json", big, 10)]
        col._fit(b, parts, 0.35)
        names = [p.name for p in b.parts]
        self.assertIn("sigs.ini", names)
        self.assertNotIn("blob.json", names)
        self.assertTrue(b.omitted)

    def test_sessions_are_matched_by_process(self):
        from paradox_re.pointers import PointerPath, save_paths
        save_paths(os.path.join(self.sessions, "a.ptrs.json"), [PointerPath("FakeGame.exe", 0x1000, (8, 0x10))],
                   {"process": "FakeGame.exe", "address": "0x1234"})
        save_paths(os.path.join(self.sessions, "b.ptrs.json"), [PointerPath("Other.exe", 0x1000, (8,))],
                   {"process": "Other.exe"})
        _write(os.path.join(self.sessions, "traces", "t.json"), json.dumps({
            "pid": 1, "process": "FakeGame.exe", "address": 4660, "size": 4, "mode": "write", "total_hits": 2,
            "hits": [{"module": "FakeGame.exe", "rva": 0x223B, "text": "movsd qword ptr [rdx + rcx + 0x18], xmm0",
                      "access": "write", "count": 2, "struct_offset": 0x18, "regs": {"rax": 1}, "context": []}]}).encode())
        got = col.gather_sessions({"fakegame.exe"}, self.sessions)
        self.assertEqual(sorted(s["kind"] for s in got), ["pointers", "trace"])
        self.assertEqual(got[0]["paths"] if got[0]["kind"] == "pointers" else got[1]["paths"],
                         ["FakeGame.exe+0x1000 -> +0x8 -> +0x10"])
        exe = _copy_exe(os.path.join(self.dir, "g", "FakeGame.exe"))
        sites = col.collect_sites(got, exe, os.path.dirname(exe))
        self.assertEqual(len(sites), 1)
        self.assertTrue(any(line.startswith("=> 0000223B") for line in sites[0]["disasm"]), sites[0])
        self.assertEqual(len(sites[0]["hex"]), 3)
        self.assertIn("signature", sites[0])


class CollectLiveTests(unittest.TestCase):
    def setUp(self):
        self.dir = _work("live")

    def tearDown(self):
        shutil.rmtree(self.dir, ignore_errors=True)

    def test_live_refused_with_anticheat(self):
        root = os.path.join(self.dir, "ac")
        exe = _copy_exe(os.path.join(root, "target.exe"))
        _write(os.path.join(root, "EasyAntiCheat", "EasyAntiCheat_x64.dll"), b"MZ")
        with helpers.TargetProcess() as t:
            b = col.collect(exe=exe, pid=t.pid, preview=True, sessions_dir=self.dir)
        self.assertIsNone(b.facts["live"])
        self.assertIn("anti-cheat", b.facts["anticheat"]["live_refused"])
        self.assertIn("STOP: anti-cheat found", b.report)

    def test_wizard_then_collect(self):
        import paradox_re.wizard as wz
        sigs = os.path.join(self.dir, "sigs.ini")
        shutil.copy(os.path.join(helpers.TESTS_DIR, "data", "target", "sigs.ini"), sigs)
        shutil.copy(os.path.join(helpers.TESTS_DIR, "data", "target", "trainer.json"), self.dir)
        toml = os.path.join(self.dir, "target.toml")
        with open(toml, "w") as f:
            f.write('name = "target"\ntitle = "Paradox Test Target"\nprocess = "target.exe"\nexe = %s\nsigs = %s\n'
                    % (json.dumps(helpers.TARGET_EXE.replace("\\", "/")), json.dumps(sigs.replace("\\", "/"))))
        prof = profiles.load_profile_file(toml)
        out = os.path.join(self.dir, "bundle.zip")
        saved_dir = wz.SESSIONS_DIR
        wz.SESSIONS_DIR = os.path.join(self.dir, "sessions")
        try:
            with helpers.TargetProcess() as t:
                def hook(event, info):
                    if event == "change":
                        t.tick()
                    elif event == "use":
                        threading.Timer(0.5, t.tick).start()
                answers = {"process": t.pid, "name": "treasury", "object": "country", "type": "f64",
                           "value": "12345.5", "rounds": ["increased"], "confirm": False, "trace": {"duration": 3},
                           "sigs": sigs, "cheats": "suggest", "save_result": True, "collect": out}
                r = wz.run_wizard(answers, hook=hook, out=io.StringIO(), profile=prof)
                self.assertTrue(r.ok)
                again = col.collect(pid=t.pid, profile=prof, preview=True, sessions_dir=wz.SESSIONS_DIR)
        finally:
            wz.SESSIONS_DIR = saved_dir
        self.assertTrue(os.path.isfile(out))
        files = _unzip(out)
        report = files["REPORT.md"].decode("ascii")
        self.assertIn("### Find: treasury (f64)", report)
        self.assertIn("target.exe+0x", report)
        self.assertIn("modules.txt", files)
        self.assertIn("write_sites.txt", files)
        self.assertIn("sigs.ini", files)
        self.assertIn("trainer.json", files)
        facts = json.loads(files["game.json"])
        self.assertTrue(facts["live"]["matches_disk"])
        self.assertEqual(facts["cheats_check"]["errors"], [])
        self.assertTrue(facts["cheats_check"]["live"])
        finds = [s for s in facts["sessions"] if s["kind"] == "find"]
        self.assertEqual(len(finds), 1)                    # the saved record, not twice
        # the saved record is picked up by a later collect too
        self.assertEqual([s["value"] for s in again.facts["sessions"] if s["kind"] == "find"], ["treasury"])
        mods = files["modules.txt"].decode("ascii")
        self.assertIn("target.exe", mods)
        self.assertNotIn(os.environ.get("SystemRoot", r"C:\Windows").replace("\\", "/"), mods)


def tearDownModule():
    try:
        os.rmdir(os.path.join(helpers.WORK_DIR, "test_collect"))
    except OSError:
        pass


if __name__ == "__main__":
    unittest.main()
