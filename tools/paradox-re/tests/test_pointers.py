"""Tests of paradox_re.pointers: path syntax, kernels (native vs Python), offline search on synthetic
maps, dissect heuristics, and the real workflow against the test target (find in run 1, validate in
run 2). Only processes started by tests/helpers.py are ever opened."""
import contextlib
import ctypes
import io
import os
import random
import shutil
import struct
import unittest
from array import array

import helpers
from paradox_re import pointers as P
from paradox_re import winapi as w
from paradox_re.process import Module, Process, Region
from paradox_re.types import ValueType

WORK = os.path.join(helpers.WORK_DIR, "ptr", "tests-%d" % os.getpid())


def setUpModule():
    os.makedirs(WORK, exist_ok=True)
    try:                                  # use the current kernels if the shared DLL can be rebuilt
        helpers.build_native()
    except Exception:                     # another agent's half-edited file: fall back silently
        pass


def tearDownModule():
    shutil.rmtree(WORK, ignore_errors=True)
    try:
        os.rmdir(os.path.dirname(WORK))   # only if no other run is using it
    except OSError:
        pass


def run_cli(*argv):
    from paradox_re.__main__ import main
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = main(list(argv))
    return rc, out.getvalue(), err.getvalue()


def truth_path(t, name):
    mod, rva, offs = t.chain(name)
    return P.PointerPath(mod, rva, tuple(offs))


# ====================================================================== path syntax
class PointerPathTests(unittest.TestCase):
    def test_text_and_expression(self):
        p = P.PointerPath("Game.exe", 0x1234, (0x10, 0x8, 0x14B88))
        self.assertEqual(p.text(), "Game.exe+0x1234 -> +0x10 -> +0x8 -> +0x14B88")
        self.assertEqual(p.expression(), "[[[Game.exe+0x1234]+0x10]+0x8]+0x14B88")
        self.assertEqual(str(p), p.text())
        self.assertEqual(p.depth, 3)
        self.assertEqual(P.PointerPath.parse(p.text()), p)
        self.assertEqual(P.PointerPath.parse(p.expression()), p)

    def test_parse_variants(self):
        parse = P.PointerPath.parse
        self.assertEqual(parse("game.exe+10 -> +8 -> 88"), P.PointerPath("game.exe", 0x10, (8, 0x88)))
        self.assertEqual(parse(" [ [game.exe + 0x10] + 8 ] + 0x88 "), P.PointerPath("game.exe", 0x10, (8, 0x88)))
        self.assertEqual(parse("[game.exe+0x10]"), P.PointerPath("game.exe", 0x10, (0,)))
        self.assertEqual(parse("game.exe+0x10"), P.PointerPath("game.exe", 0x10, ()))
        self.assertEqual(parse("[[game.exe+0x10]-0x8]+0x4+0x4"), P.PointerPath("game.exe", 0x10, (-8, 8)))
        neg = P.PointerPath("a.dll", 0x20, (-0x10, 0))
        self.assertEqual(neg.text(), "a.dll+0x20 -> -0x10 -> +0x0")
        self.assertEqual(parse(neg.text()), neg)
        self.assertEqual(parse(neg.expression()), neg)
        for bad in ("", "0x7FF600001000 -> +0x8", "[0x1234]+8", "[[game.exe+0x10]+8", "game.exe+0x10]",
                    "game.exe+0x10 -> -> +8", "game.exe+0x10 -> +zz"):
            with self.assertRaises(ValueError, msg=bad):
                parse(bad)

    def test_json_and_files(self):
        paths = [P.PointerPath("target.exe", 0x35D30, (8, 0x10, 0x88)), P.PointerPath("x.dll", 0x40, ())]
        for p in paths:
            self.assertEqual(P.PointerPath.from_json(p.to_json()), p)
        self.assertEqual(P.PointerPath.from_json({"module": "a.exe", "base_rva": 16, "offsets": [8]}),
                         P.PointerPath("a.exe", 16, (8,)))
        f = os.path.join(WORK, "paths.json")
        P.save_paths(f, paths, {"type": "f64"})
        got, meta = P.load_paths(f)
        self.assertEqual(got, paths)
        self.assertEqual(meta["type"], "f64")
        with open(f, "rb") as fh:
            self.assertTrue(all(b < 128 for b in fh.read()))
        txt = os.path.join(WORK, "paths.txt")
        with open(txt, "w") as fh:
            fh.write("# saved by hand\n%s\n\n%s  # comment\n" % (paths[0].text(), paths[1].expression()))
        self.assertEqual(P.load_paths(txt)[0], paths)

    def test_ranking(self):
        a = P.PointerPath("other.dll", 0x10, (8,))
        b = P.PointerPath("game.exe", 0x10, (0x100,))
        c = P.PointerPath("game.exe", 0x10, (0x10,))
        d = P.PointerPath("game.exe", 0x10, (0, 0))
        ranked = sorted([d, a, b, c], key=lambda p: P.rank_key(p, "Game.exe"))
        self.assertEqual(ranked, [c, b, a, d])     # fewer levels, main exe, smaller offsets

    def test_demangle(self):
        self.assertEqual(P.demangle_type(".?AVCountry@@"), "Country")
        self.assertEqual(P.demangle_type(".?AVCountry@Game@@"), "Game::Country")
        self.assertEqual(P.demangle_type(".?AUPOD@@"), "POD")
        self.assertEqual(P.demangle_type("weird"), "weird")

    def test_value_matcher(self):
        m = P._value_matcher(ValueType.F64, "12345.5", None)
        self.assertTrue(m(12345.5) and m(12345.54) and not m(12345.56))
        m = P._value_matcher(ValueType.F32, 61.25, None)
        self.assertTrue(m(61.25) and not m(61.3))
        m = P._value_matcher(ValueType.I32, "777", None)
        self.assertTrue(m(777) and not m(778))
        m = P._value_matcher(ValueType.F64, 100.0, 1.0)
        self.assertTrue(m(100.9) and not m(101.5))


# ====================================================================== kernels
def _reference_collect(data, base, align, spans):
    out = []
    for off in range((align - base % align) % align, len(data) - 7, align):
        v = struct.unpack_from("<Q", data, off)[0]
        if any(lo <= v < hi for lo, hi in spans):
            out += [base + off, v]
    return out


class KernelTests(unittest.TestCase):
    def _sample(self, seed, size=1 << 14):
        rnd = random.Random(seed)
        spans = [(0x10000, 0x20000), (0x7FF600000000, 0x7FF600100000), (0x20000000, 0x20004000)]
        data = bytearray(rnd.randbytes(size))
        for _ in range(size // 64):        # plant pointers (some unaligned, some at range edges)
            off = rnd.randrange(0, size - 8)
            lo, hi = rnd.choice(spans)
            v = rnd.choice([lo, hi - 1, hi, lo - 1, rnd.randrange(lo, hi)])
            struct.pack_into("<Q", data, off, v)
        return bytes(data), spans

    def test_python_collect_matches_reference(self):
        for seed, base, align in ((1, 0x20000000, 8), (2, 0x20000004, 4), (3, 0x20000000, 4), (4, 0x20000003, 8)):
            data, spans = self._sample(seed, 4096)
            ranges = P._Ranges(spans)
            got = P.collect_pointers_py(data, base, align, ranges)
            self.assertEqual(list(got), _reference_collect(data, base, align, spans), (seed, base, align))
            self.assertTrue(len(got) > 0)

    def test_native_collect_matches_python(self):
        if "collect" not in P._natives():
            self.skipTest("native pre_ptr_collect not available")
        for seed, base, align in ((5, 0x20000000, 8), (6, 0x20000004, 4), (7, 0x20000000, 4), (8, 0x7FF600000005, 8)):
            data, spans = self._sample(seed)
            ranges = P._Ranges(spans)
            buf = ctypes.create_string_buffer(data, len(data))
            nat = P.collect_pointers(buf, len(data), base, align, ranges, use_native=True)
            py = P.collect_pointers(buf, len(data), base, align, ranges, use_native=False)
            self.assertEqual(nat, py, (seed, base, align))
            self.assertTrue(len(nat) > 0)
        # an empty range list and a short buffer give nothing, not an error
        self.assertEqual(len(P.collect_pointers(b"\0" * 4, 4, 0, 8, P._Ranges([(1, 2)]))), 0)

    def test_sort_native_matches_python(self):
        rnd = random.Random(9)
        n = 5000
        addrs = sorted(rnd.sample(range(0x10000000, 0x20000000, 8), n))
        vals = [rnd.choice([0x20000000 + 8 * rnd.randrange(50), rnd.randrange(1 << 47)]) for _ in range(n)]
        pairs = array("Q", [x for pair in zip(addrs, vals) for x in pair])
        expect = sorted(zip(vals, addrs))
        py = P.sort_pairs(array("Q", pairs), use_native=False)
        self.assertEqual(list(zip(py[1::2], py[0::2])), expect)
        if "sort" not in P._natives():
            self.skipTest("native pre_ptr_sort not available")
        nat = P.sort_pairs(array("Q", pairs), use_native=True)
        self.assertEqual(nat, py)


# ====================================================================== offline search
GAME_BASE = 0x140000000


def _synthetic_map(extra=()):
    """game.exe at 0x140000000. Static G (game.exe+0x5000) -> A; A+0x10 -> B; value at B+0x88.
    Plus: a cycle on A, a second static H (other.dll) -> B directly, a static S -> A+0x8."""
    A, B = 0x20000000, 0x20100000
    other = 0x7FF800000000
    mods = [Module("game.exe", GAME_BASE, 0x100000, "C:/g/game.exe"), Module("other.dll", other, 0x10000, "")]
    entries = [(GAME_BASE + 0x5000, A), (A + 0x10, B), (A + 0x18, A), (other + 0x100, B),
               (GAME_BASE + 0x5008, A + 0x8), (0x30000000, 0x30000040)] + list(extra)
    static = sorted(a for a, _ in entries if any(m.contains(a) for m in mods))
    entries.sort(key=lambda e: (e[1], e[0]))
    pm = P.PointerMap(array("Q", [v for _, v in entries]), array("Q", [a for a, _ in entries]),
                      array("Q", static), mods, main_module="game.exe", pid=1, process="game.exe")
    return pm, B + 0x88


class OfflineSearchTests(unittest.TestCase):
    def test_finds_and_ranks(self):
        pm, target = _synthetic_map()
        res = P.search_paths(None, target, pmap=pm)
        texts = [p.text() for p in res.paths]
        self.assertEqual(texts[0], "other.dll+0x100 -> +0x88")                 # one level wins
        self.assertIn("game.exe+0x5000 -> +0x10 -> +0x88", texts)
        self.assertIn("game.exe+0x5008 -> +0x8 -> +0x88", texts)
        self.assertLess(texts.index("game.exe+0x5008 -> +0x8 -> +0x88"),
                        texts.index("game.exe+0x5000 -> +0x10 -> +0x88"))      # smaller offsets first
        # the A+0x18 -> A cycle gives longer variants, never an infinite loop
        self.assertIn("game.exe+0x5000 -> +0x18 -> +0x10 -> +0x88", texts)
        self.assertEqual(len(texts), len(set(texts)))
        self.assertEqual([p.depth for p in res.paths], sorted(p.depth for p in res.paths))
        self.assertFalse(res.truncated)

    def test_limits(self):
        pm, target = _synthetic_map()
        only_game = P.find_paths(None, target, pmap=pm, modules=["game"])
        self.assertTrue(only_game and all(p.module == "game.exe" for p in only_game))
        self.assertEqual(P.find_paths(None, target, pmap=pm, max_offset=0x80), [])
        self.assertEqual([p.text() for p in P.find_paths(None, target, pmap=pm, max_depth=1)],
                         ["other.dll+0x100 -> +0x88"])
        self.assertEqual(len(P.find_paths(None, target, pmap=pm, limit=2)), 2)
        two = P.find_paths(None, target, pmap=pm, max_depth=2)
        self.assertTrue(all(p.depth <= 2 for p in two))
        with self.assertRaises(P.ParadoxError):
            P.find_paths(None, target, pmap=pm, modules=["nosuch.dll"])
        # a target inside a module is itself a (depth 0) path
        self.assertEqual(P.find_paths(None, GAME_BASE + 0x6000, pmap=pm)[0], P.PointerPath("game.exe", 0x6000))

    def test_short_paths_do_not_crowd_out_long_ones(self):
        many = [(GAME_BASE + 0x7000 + 8 * i, 0x20100000) for i in range(30)]   # 30 one-level paths
        pm, target = _synthetic_map(many)
        res = P.find_paths(None, target, pmap=pm, max_depth=2, limit=10)
        self.assertEqual(len(res), 10)
        self.assertIn("game.exe+0x5000 -> +0x10 -> +0x88", [p.text() for p in res])
        self.assertEqual([p.depth for p in res], sorted(p.depth for p in res))
        self.assertEqual(P.search_paths(None, target, pmap=pm, max_depth=2, limit=10).found, 31 + 2)

    def test_node_budget(self):
        pm, target = _synthetic_map()
        res = P.search_paths(None, target, pmap=pm, max_nodes=2)
        self.assertTrue(res.truncated)
        self.assertTrue(res.notes)

    def test_map_save_load(self):
        pm, target = _synthetic_map()
        f = os.path.join(WORK, "synthetic.pmap")
        pm.save(f)
        pm2 = P.PointerMap.load(f)
        self.assertEqual((pm2.values, pm2.addrs, pm2.static_addrs), (pm.values, pm.addrs, pm.static_addrs))
        self.assertEqual(pm2.modules, pm.modules)
        self.assertEqual((pm2.main_module, pm2.pid, pm2.process), ("game.exe", 1, "game.exe"))
        self.assertEqual(P.find_paths(None, target, pmap=pm2), P.find_paths(None, target, pmap=pm))
        self.assertEqual(pm2.pointers_to(target, 0x88), [(0x20000010, 0x88), (0x7FF800000100, 0x88)])
        with open(f, "r+b") as fh:
            fh.write(b"XXXX")
        with self.assertRaises(P.ParadoxError):
            P.PointerMap.load(f)


# ====================================================================== dissect (synthetic process)
class _FakeProc:
    """Minimal stand-in for Process: a module with .text/.rdata/.data and one heap block."""

    def __init__(self):
        b = GAME_BASE
        self.mod = Module("game.exe", b, 0x4000, "")
        self.mem = {b + 0x1000: bytearray(0x1000), b + 0x2000: bytearray(0x1000),
                    b + 0x3000: bytearray(0x1000), 0x20000000: bytearray(0x1000)}
        self.prot = {b + 0x1000: w.PAGE_EXECUTE_READ, b + 0x2000: w.PAGE_READONLY,
                     b + 0x3000: w.PAGE_READWRITE, 0x20000000: w.PAGE_READWRITE}
        vt, col, td = b + 0x2100, b + 0x2200, b + 0x3100
        self.put(vt - 8, struct.pack("<Q", col))
        self.put(vt, struct.pack("<QQ", b + 0x1010, b + 0x1020))
        self.put(col, struct.pack("<IIIiii", 1, 0, 0, td - b, 0, col - b))
        self.put(td + 16, b".?AVCountry@Game@@\0")
        obj = 0x20000000
        self.put(obj, struct.pack("<Qd", vt, 12345.5))
        self.put(obj + 0x10, struct.pack("<if", 5, 2.5))
        self.put(obj + 0x18, struct.pack("<Q", obj + 0x100))
        self.put(obj + 0x20, b"Carpania")
        self.put(obj + 0x28, struct.pack("<q", 9000000001))
        self.put(obj + 0x100, b"Hello world\0")
        self.vtable, self.obj = vt, obj

    def put(self, addr, data):
        for base, buf in self.mem.items():
            if base <= addr < base + len(buf):
                buf[addr - base:addr - base + len(data)] = data
                return
        raise AssertionError(hex(addr))

    def regions(self):
        for base in sorted(self.mem):
            t = w.MEM_IMAGE if self.mod.contains(base) else w.MEM_PRIVATE
            yield Region(base, len(self.mem[base]), self.prot[base], w.MEM_COMMIT, t, base, self.prot[base])

    def try_read(self, addr, n):
        for base, buf in self.mem.items():
            if base <= addr and addr + n <= base + len(buf):
                return bytes(buf[addr - base:addr - base + n])
        return None

    def try_read_ptr(self, addr):
        d = self.try_read(addr, 8)
        return None if d is None else struct.unpack("<Q", d)[0]

    def read_cstring(self, addr, max_len=256, encoding="latin-1"):
        d = self.try_read(addr, 32)
        return None if d is None else d.split(b"\0", 1)[0].decode(encoding)

    def module_at(self, addr):
        return self.mod if self.mod.contains(addr) else None

    @property
    def main_module(self):
        return self.mod

    def symbolize(self, addr):
        return "game.exe+0x%X" % (addr - self.mod.base) if self.mod.contains(addr) else "0x%012X" % addr


class DissectTests(unittest.TestCase):
    def test_vtable_rtti_and_types(self):
        fp = _FakeProc()
        d = P.dissect(fp, fp.obj + 0x10, 0x20)
        self.assertEqual((d.object_start, d.vtable, d.class_name), (fp.obj, fp.vtable, "Game::Country"))
        self.assertEqual(d.origin, fp.obj)
        rows = {r.offset: r for r in d.rows}
        self.assertEqual(min(rows), 0x10)
        self.assertEqual((rows[0x10].type, rows[0x10].value), ("i32", 5))
        self.assertEqual((rows[0x14].type, rows[0x14].value), ("f32", 2.5))
        self.assertEqual(rows[0x18].type, "ptr")
        self.assertIn("Hello world", rows[0x18].note)
        self.assertEqual((rows[0x20].type, rows[0x20].value), ("char[8]", "Carpania"))
        self.assertEqual((rows[0x28].type, rows[0x28].value), ("i64", 9000000001))
        full = P.dissect(fp, fp.obj + 0x10, 0x10, from_start=True)
        self.assertEqual(full.rows[0].type, "vtable")
        self.assertIn("Game::Country", full.rows[0].note)
        self.assertEqual((full.rows[1].type, full.rows[1].value), ("f64", 12345.5))

    def test_no_vtable_outside_main_module_or_range(self):
        fp = _FakeProc()
        self.assertIsNone(P.find_object_start(fp, fp.obj + 0x10, search_back=8))
        self.assertEqual(P.find_object_start(fp, fp.obj + 0x10)[0], fp.obj)
        fp.prot[GAME_BASE + 0x2000] = w.PAGE_READWRITE     # vtables live in read-only data
        self.assertIsNone(P.find_object_start(fp, fp.obj + 0x10))


# ====================================================================== against the test target
class TargetTests(unittest.TestCase):
    """The known chains of the test target are found, survive realloc and a restart."""

    def test_find_in_run1_validate_in_run2(self):
        found = {}
        with helpers.TargetProcess() as t1, Process.open(t1.pid) as p1:
            pmap = P.build_pointer_map(p1)
            self.assertGreater(len(pmap), 100)
            self.assertEqual(pmap.main_module.lower(), "target.exe")
            for name in ("treasury", "gold"):
                res = P.search_paths(p1, t1.address(name), pmap=pmap)
                self.assertIn(truth_path(t1, name), res.paths, name)
                self.assertEqual([p.depth for p in res.paths], sorted(p.depth for p in res.paths))
                for p in res.paths[:50]:
                    self.assertEqual(p.resolve(p1), t1.address(name), p.text())
                found[name] = res.paths
            saved = os.path.join(WORK, "run1.ptrs.json")
            P.save_paths(saved, found["treasury"], {"type": "f64"})
            run1_addr = t1.address("treasury")

        with helpers.TargetProcess() as t2, Process.open(t2.pid) as p2:
            self.assertNotEqual(t2.address("treasury") - t2.module_base, run1_addr - t1.module_base)
            paths, meta = P.load_paths(saved)
            for name in ("treasury", "gold"):
                cand = paths if name == "treasury" else found[name]
                kept = P.filter_paths(p2, cand, t2.address(name))
                self.assertIn(truth_path(t2, name), kept, name)
                # Unstable candidates (through heap-manager data) are dropped; the survivors all
                # resolve. Some are stable alternatives, e.g. along the Country.ally ring.
                self.assertLess(len(kept), len(cand), name)
                for p in kept:
                    self.assertEqual(p.resolve(p2), t2.address(name), p.text())
                by_value = P.rescan(p2, cand, value=t2.value_info(name)["value"], vtype=t2.value_type(name))
                self.assertIn(truth_path(t2, name), by_value, name)
                both = P.rescan(p2, cand, address=t2.address(name), value=str(t2.get(name)),
                                vtype=t2.value_type(name))
                self.assertIn(truth_path(t2, name), both)

    def test_realloc_and_saved_map(self):
        with helpers.TargetProcess() as t, Process.open(t.pid) as p:
            pmap = P.build_pointer_map(p, use_native=False)
            f = os.path.join(WORK, "target.pmap")
            pmap.save(f)
            offline = P.find_paths(None, t.address("treasury"), pmap=P.PointerMap.load(f), limit=300)
            live = P.find_paths(p, t.address("treasury"), pmap=pmap, limit=300)
            self.assertEqual(offline, live)
            self.assertIn(truth_path(t, "treasury"), live)
            t.realloc()
            kept = P.filter_paths(p, live, t.address("treasury"))
            self.assertIn(truth_path(t, "treasury"), kept)
            self.assertLess(len(kept), len(live))
            only_exe = P.find_paths(p, t.address("gold"), modules=["target.exe"], max_depth=3)
            self.assertIn(truth_path(t, "gold"), only_exe)
            self.assertTrue(all(x.module == "target.exe" and x.depth <= 3 for x in only_exe))

    def test_native_collect_matches_python_on_target_memory(self):
        if "collect" not in P._natives():
            self.skipTest("native pre_ptr_collect not available")
        with helpers.TargetProcess() as t, Process.open(t.pid) as p:
            ranges = P._Ranges((r.base, r.end) for r in p.regions())
            region = p.region_at(t.truth["objects"]["countries"])
            buf = ctypes.create_string_buffer(region.size)
            self.assertEqual(p.read_into(region.base, buf, region.size), region.size)
            for align in (8, 4):
                nat = P.collect_pointers(buf, region.size, region.base, align, ranges, use_native=True)
                py = P.collect_pointers(buf, region.size, region.base, align, ranges, use_native=False)
                self.assertEqual(nat, py)
                self.assertIn(t.truth["objects"]["countries"] + 0x30, nat[0::2])   # Country.ally

    def test_dissect_target_objects(self):
        with helpers.TargetProcess() as t, Process.open(t.pid) as p:
            size = t.truth["struct_sizes"]["Country"]
            player = t.truth["objects"]["countries"] + t.truth["player_index"] * size
            d = P.dissect(p, player, size)
            self.assertIsNone(d.object_start)                      # plain struct, no vtable
            rows = {r.offset: r for r in d.rows}
            off = t.truth["offsets"]
            self.assertEqual((rows[0].type, rows[0].value), ("char[8]", "Carpania"))
            self.assertEqual((rows[off["Country.treasury"]].type, rows[off["Country.treasury"]].value),
                             ("f64", 12345.5))
            self.assertEqual(rows[off["Country.approval"]].value, 61.25)
            self.assertEqual((rows[off["Country.population"]].type, rows[off["Country.population"]].value),
                             ("i32", 4812345))
            self.assertEqual(rows[size - 8].type, "ptr")             # Country.ally
            inv = P.dissect(p, t.truth["objects"]["inventory"], 0x20)
            rows = {r.offset: r for r in inv.rows}
            self.assertEqual(rows[0].value, "!INV")
            self.assertEqual(rows[off["Inventory.gold"]].value, 777)
            self.assertEqual(rows[off["Inventory.score"]].value, 9000000001)

    def test_cli(self):
        out = os.path.join(WORK, "cli.ptrs.json")
        with helpers.TargetProcess() as t:
            pid, name = str(t.pid), "treasury"
            want = truth_path(t, name)
            rc, text, _ = run_cli("ptr", "find", "-p", pid, hex(t.address(name)), "-t", "f64", "--depth", "4",
                                  "--max-offset", "0x1000", "--show", "2000", "-o", out)
            self.assertEqual(rc, 0)
            self.assertIn(want.text(), text)
            self.assertIn("12345.5", text)
            self.assertTrue(text.isascii())
            rc, text, _ = run_cli("ptr", "resolve", "-p", pid, want.expression(), "-t", "f64")
            self.assertEqual(rc, 0)
            self.assertIn("f64 12345.5", text)
            self.assertIn(want.text(), text)
            rc, text, _ = run_cli("ptr", "dissect", "-p", pid, want.expression(), "-b", "0x18", "-n", "0x10")
            self.assertEqual(rc, 0)
            self.assertIn("<- address", text)
            pmap = os.path.join(WORK, "cli.pmap")
            rc, text, _ = run_cli("ptr", "map", "-p", pid, "-o", pmap)
            self.assertEqual(rc, 0)
            rc, text, _ = run_cli("ptr", "find", "-p", pid, hex(t.address(name)), "--map", pmap, "--json")
            self.assertEqual(rc, 0)
            self.assertIn('"%s"' % want.text(), text)
        with helpers.TargetProcess() as t:
            rc, text, _ = run_cli("ptr", "rescan", "-p", str(t.pid), out, "-v", "12345.5", "-o", out)
            self.assertEqual(rc, 0)
            self.assertIn(truth_path(t, name).text(), text)
            kept, meta = P.load_paths(out)
            self.assertIn(truth_path(t, name), kept)
            self.assertEqual((meta["type"], meta["rescans"]), ("f64", 1))
            rc, text, _ = run_cli("ptr", "rescan", "-p", str(t.pid), out, "-a", hex(t.address("gold")))
            self.assertEqual(rc, 1)                                  # nothing leads to gold
            self.assertIn("kept 0 of", text)


if __name__ == "__main__":
    unittest.main()
