"""Tests of the value scanner (paradox_re/scan.py + native/scan.c).

Kernel tests compare the native and pure-Python kernels on synthetic buffers and check the
semantics against hand-computed expectations. Target tests run the scanner against the test target
(tests/target), with the native kernels and with the Python fallback.
"""
import array
import contextlib
import ctypes
import io
import os
import random
import shutil
import struct
import sys
import threading
import time
import unittest
import uuid

import helpers
from paradox_re import native, scan
from paradox_re.process import Process
from paradox_re.types import ValueType

_NATIVE_ERROR = ""


def setUpModule():
    global _NATIVE_ERROR
    try:
        helpers.build_native()
    except Exception as e:  # the Python fallback is still tested
        _NATIVE_ERROR = str(e)


def _native_kernels(cap=scan._OUT_CAP):
    try:
        return scan._NativeKernels(cap)
    except OSError:
        return None


def _modes():
    """(label, use_native) pairs to run: always Python, native when the DLL provides the kernels."""
    modes = [("python", False)]
    if _native_kernels() is not None:
        modes.insert(0, ("native", True))
    return modes


class _Mem:
    """A ctypes copy of bytes (kernels take raw addresses)."""

    def __init__(self, data: bytes):
        self.n = len(data)
        self.buf = ctypes.create_string_buffer(data, max(1, self.n))
        self.ptr = ctypes.addressof(self.buf)


def _decode(out, size):
    a, v, n = out
    addrs = array.array("Q")
    addrs.frombytes(a)
    assert len(addrs) == n and len(v) == n * size
    return list(addrs), v


# ====================================================================== kernels / parsing
class ParsingTests(unittest.TestCase):
    def test_ops_and_aliases(self):
        self.assertEqual(scan.normalize_op("="), "exact")
        self.assertEqual(scan.normalize_op("Increased By"), "inc_by")
        self.assertEqual(scan.normalize_op("between"), "range")
        self.assertEqual(set(scan.FIRST_OPS) | set(scan.NEXT_OPS), set(scan.OPS))
        with self.assertRaises(scan.ScanError):
            scan.normalize_op("sideways")

    def test_tolerance(self):
        T = scan.Tolerance
        self.assertEqual(T.parse(None), T())
        self.assertEqual(T.parse("round:2"), T("round", 2))
        self.assertEqual(T.parse("eps:0.5"), T("epsilon", 0.5))
        self.assertEqual(T.parse(0.25), T("epsilon", 0.25))
        self.assertEqual(T.parse("exact"), T("exact"))
        self.assertEqual(str(T.parse("round:3")), "round:3")
        with self.assertRaises(scan.ScanError):
            T.parse("bogus")
        f64, f32 = ValueType.F64, ValueType.F32
        lo, hi, op = T().interval(f64, "12.5")
        self.assertAlmostEqual(lo, 12.45)
        self.assertAlmostEqual(hi, 12.55)
        self.assertTrue(op)
        self.assertEqual(T().interval(f64, "12")[:2], (11.5, 12.5))
        self.assertEqual(T().interval(f64, 0.25)[:2], (0.245, 0.255))
        self.assertEqual(T("epsilon", 1.0).interval(f64, "3")[:3], (2.0, 4.0, False))
        x = struct.unpack("<f", struct.pack("<f", 0.1))[0]
        self.assertEqual(T("exact").interval(f32, "0.1"), (x, x, False))
        lo, hi, _ = T("round", 0).interval(f64, "7.25")
        self.assertEqual((lo, hi), (6.75, 7.75))

    def test_compare_validation(self):
        mk = scan._make_compare
        with self.assertRaises(scan.ScanError):
            mk(ValueType.U8, "exact", "300", None, scan.Tolerance(), 1)
        with self.assertRaises(scan.ScanError):
            mk(ValueType.I32, "exact", "1.5", None, scan.Tolerance(), 4)
        with self.assertRaises(scan.ScanError):
            mk(ValueType.I32, "range", "1", None, scan.Tolerance(), 4)
        c = mk(ValueType.I32, "range", "9", "3", scan.Tolerance(), 4)
        self.assertEqual((c.a, c.b), (3, 9))                      # swapped
        c = mk(ValueType.I16, "exact", "-0x10", None, scan.Tolerance(), 2)
        self.assertEqual(c.a, -16)


class PythonKernelSemanticsTests(unittest.TestCase):
    """The Python kernels against hand-computed expectations (the native ones are compared with them
    in KernelEquivalenceTests)."""
    K = scan._PyKernels()

    def cmp(self, vt, op, a=None, b=None, tol=None, align=None):
        return scan._make_compare(vt, op, a, b, scan.Tolerance.parse(tol), align or vt.size)

    def test_first_alignment_and_bounds(self):
        data = struct.pack("<6i", 5, 1, 5, 2, 5, 5)
        m = _Mem(data)
        base = 0x10000
        addrs, vals = _decode(self.K.first(self.cmp(ValueType.I32, "exact", 5), m.ptr, m.n, base), 4)
        self.assertEqual(addrs, [base, base + 8, base + 16, base + 20])
        self.assertEqual(vals, struct.pack("<4i", 5, 5, 5, 5))
        # align 8: only 8-aligned addresses; start offset skips the first
        addrs, _ = _decode(self.K.first(self.cmp(ValueType.I32, "exact", 5, align=8), m.ptr, m.n, base, 1), 4)
        self.assertEqual(addrs, [base + 8, base + 16])
        # absolute alignment counts, not the buffer offset: base+4 with align 8 tests offsets 4, 12, 20
        addrs, _ = _decode(self.K.first(self.cmp(ValueType.I32, "exact", 5, align=8), m.ptr, m.n, base + 4), 4)
        self.assertEqual(addrs, [base + 24])
        addrs, _ = _decode(self.K.first(self.cmp(ValueType.I32, "gt", 4), m.ptr, m.n, base), 4)
        self.assertEqual(addrs, [base, base + 8, base + 16, base + 20])
        addrs, _ = _decode(self.K.first(self.cmp(ValueType.I32, "range", 1, 2), m.ptr, m.n, base), 4)
        self.assertEqual(addrs, [base + 4, base + 12])

    def test_float_tolerance(self):
        vals = [12.44, 12.45, 12.5, 12.549, 12.55, float("nan"), -12.5]
        m = _Mem(struct.pack("<7d", *vals))
        addrs, _ = _decode(self.K.first(self.cmp(ValueType.F64, "exact", "12.5"), m.ptr, m.n, 0), 8)
        self.assertEqual(addrs, [8, 16, 24])                      # [12.45, 12.55)
        addrs, _ = _decode(self.K.first(self.cmp(ValueType.F64, "exact", "12.5", tol="exact"), m.ptr, m.n, 0), 8)
        self.assertEqual(addrs, [16])
        addrs, _ = _decode(self.K.first(self.cmp(ValueType.F64, "exact", "12.5", tol=0.055), m.ptr, m.n, 0), 8)
        self.assertEqual(addrs, [8, 16, 24, 32])
        addrs, _ = _decode(self.K.first(self.cmp(ValueType.F64, "lt", "0"), m.ptr, m.n, 0), 8)
        self.assertEqual(addrs, [48])                             # NaN never matches
        f = _Mem(struct.pack("<3f", 0.1, 61.25, 61.3))
        addrs, _ = _decode(self.K.first(self.cmp(ValueType.F32, "exact", "0.1", tol="exact"), f.ptr, f.n, 0), 4)
        self.assertEqual(addrs, [0])
        addrs, _ = _decode(self.K.first(self.cmp(ValueType.F32, "exact", "61.25"), f.ptr, f.n, 0), 4)
        self.assertEqual(addrs, [4])

    def test_refine_ops(self):
        u8 = ValueType.U8
        old = bytes([255, 10, 10, 7, 0])
        cur = bytes([1, 10, 12, 3, 0])
        mc, mo = _Mem(cur), _Mem(old)
        addrs = array.array("Q", range(100, 105))

        def nxt(op, a=None, vt=u8):
            return _decode(self.K.next(self.cmp(vt, op, a), mc.ptr, mc.n, 100, addrs.buffer_info()[0],
                                       mo.ptr, len(addrs)), 1)[0]
        self.assertEqual(nxt("changed"), [100, 102, 103])
        self.assertEqual(nxt("unchanged"), [101, 104])
        self.assertEqual(nxt("increased"), [102])
        self.assertEqual(nxt("decreased"), [100, 103])
        self.assertEqual(nxt("inc_by", 2), [100, 102])            # 255 -> 1 wraps: +2
        self.assertEqual(nxt("dec_by", 4), [103])
        self.assertEqual(nxt("exact", 10), [101])
        self.assertEqual(nxt("inc_by", -4), [103])                # -4 == +252 mod 256
        # snapshot compare gives the same as the list compare
        sn = _decode(self.K.snap(self.cmp(u8, "changed", align=1), mc.ptr, mo.ptr, mc.n, 100), 1)[0]
        self.assertEqual(sn, [100, 102, 103])
        # candidates outside the buffer [101, 104) are dropped (the buffer now maps cur[0] to 101)
        out = _decode(self.K.next(self.cmp(u8, "changed"), mc.ptr, 3, 101, addrs.buffer_info()[0],
                                  mo.ptr, len(addrs)), 1)[0]
        self.assertEqual(out, [101, 103])

    def test_float_refine(self):
        f32 = ValueType.F32
        old = struct.pack("<4f", 1.0, 2.0, float("nan"), 5.0)
        cur = struct.pack("<4f", 1.5, 2.0, float("nan"), 4.75)
        mc, mo = _Mem(cur), _Mem(old)
        addrs = array.array("Q", [0, 4, 8, 12])

        def nxt(op, a=None):
            c = self.cmp(f32, op, a)
            return _decode(self.K.next(c, mc.ptr, mc.n, 0, addrs.buffer_info()[0], mo.ptr, 4), 4)[0]
        self.assertEqual(nxt("increased"), [0])
        self.assertEqual(nxt("decreased"), [12])
        self.assertEqual(nxt("unchanged"), [4, 8])                # bitwise: NaN is unchanged
        self.assertEqual(nxt("changed"), [0, 12])
        self.assertEqual(nxt("inc_by", "0.5"), [0])
        self.assertEqual(nxt("dec_by", "0.25"), [12])


class KernelEquivalenceTests(unittest.TestCase):
    """Native and Python kernels must give identical results for every type, op and alignment."""

    def setUp(self):
        self.nk = _native_kernels(cap=7)            # tiny output buffer: exercises the resume path
        if self.nk is None:
            self.skipTest("native scan kernels not available: %s" % (_NATIVE_ERROR or native.error()))
        self.pk = scan._PyKernels()
        self.rng = random.Random(1234)

    def _buffers(self, vt, n=2048):
        """Random memory with plenty of repeats, small deltas, zeros and special floats."""
        rng = self.rng
        pool = [vt.pack(v) for v in self._interesting(vt)]
        data = bytearray()
        while len(data) < n:
            data += rng.choice(pool) if rng.random() < 0.6 else bytes([rng.randrange(256)])
        cur = bytearray(data[:n])
        old = bytearray(cur)
        for _ in range(n // 16):                     # mutate some values
            o = rng.randrange(0, n - vt.size)
            old[o:o + vt.size] = rng.choice(pool)
        return bytes(cur), bytes(old)

    @staticmethod
    def _interesting(vt):
        if vt.is_float:
            vals = [0.0, -0.0, 1.0, 1.5, 2.0, 12.5, 12.45, 12.55, -3.25, 1e30, float("nan"), float("inf")]
            return [struct.unpack(vt.fmt, struct.pack(vt.fmt, v))[0] for v in vals]
        return sorted({vt.wrap(v) for v in (0, 1, 2, 3, 7, 25, -1, -5, 100, vt.max, vt.min, vt.max - 1)})

    def _cmps(self, vt, align):
        tol = scan.Tolerance
        out = []
        if vt.is_float:
            for t in (tol(), tol("exact"), tol("epsilon", 0.5), tol("round", 0)):
                out.append(("exact", "12.5", None, t))
                out.append(("inc_by", "0.5", None, t))
                out.append(("dec_by", "1", None, t))
            out += [("range", "-1", "2", tol()), ("gt", "1.5", None, tol()), ("lt", "0", None, tol())]
        else:
            out += [("exact", 7, None, tol()), ("exact", vt.max, None, tol()), ("range", 1, 25, tol()),
                    ("gt", 3, None, tol()), ("lt", 2, None, tol()), ("inc_by", 1, None, tol()),
                    ("dec_by", 5, None, tol()), ("inc_by", -1, None, tol())]
        out += [(op, None, None, tol()) for op in ("changed", "unchanged", "increased", "decreased")]
        return [scan._make_compare(vt, op, a, b, t, align) for op, a, b, t in out]

    def test_all_types_ops_alignments(self):
        for vt in ValueType:
            cur, old = self._buffers(vt)
            mc, mo = _Mem(cur), _Mem(old)
            for align in (1, 2, 4, 8, 16):
                for base in (0x7FF600001000, 0x20000003):
                    for c in self._cmps(vt, align):
                        label = "%s align=%d base=%#x %s" % (vt.short, align, base, c.text)
                        with self.subTest(label):
                            if not c.needs_old:
                                for start in (0, 5):
                                    self.assertEqual(self.nk.first(c, mc.ptr, mc.n, base, start),
                                                     self.pk.first(c, mc.ptr, mc.n, base, start), "first")
                            self.assertEqual(self.nk.snap(c, mc.ptr, mo.ptr, mc.n, base),
                                             self.pk.snap(c, mc.ptr, mo.ptr, mc.n, base), "snap")
                    if align == vt.size and base % 16 == 0:
                        # list refine over every aligned slot, with some out-of-range candidates
                        addrs = array.array("Q", [base - 8] + list(range(base, base + mc.n - vt.size + 1, align))
                                            + [base + mc.n])
                        oldv = b"".join(old[a - base:a - base + vt.size] if base <= a <= base + mc.n - vt.size
                                        else bytes(vt.size) for a in addrs)
                        mv = _Mem(oldv)
                        for c in self._cmps(vt, align):
                            with self.subTest("next %s %s" % (vt.short, c.text)):
                                args = (c, mc.ptr, mc.n, base, addrs.buffer_info()[0], mv.ptr, len(addrs))
                                n_out = self.nk.next(*args)
                                self.assertEqual(n_out, self.pk.next(*args))
                                # and the refine equals the snapshot compare of the same memory
                                sn = self.pk.snap(c, mc.ptr, mo.ptr, mc.n, base)
                                self.assertEqual(n_out, sn)

    def test_native_rejects_bad_arguments(self):
        c = scan._make_compare(ValueType.I32, "changed", None, None, scan.Tolerance(), 4)
        m = _Mem(bytes(64))
        with self.assertRaises(scan.ScanError):
            self.nk.first(c, m.ptr, m.n, 0)                       # refine op in a first scan


# ====================================================================== against the target
class _TargetCase(unittest.TestCase):
    def setUp(self):
        self.dir = os.path.join(helpers.WORK_DIR, "scan", "test-" + uuid.uuid4().hex[:10])
        os.makedirs(self.dir, exist_ok=True)
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.addCleanup(scan.set_native, True)

    def sdir(self, name):
        return os.path.join(self.dir, name)


class TargetScanTests(_TargetCase):
    def test_find_treasury_exact_then_narrow(self):
        for label, nat in _modes():
            scan.set_native(nat)
            with self.subTest(label), helpers.TargetProcess(unique_name=True) as t, Process.open(t.pid) as p:
                truth = t.address("treasury")
                s = scan.first_scan(p, "f64", "exact", "12345.5", session_dir=self.sdir("treasury-" + label))
                self.assertEqual(s.stats.native, nat)
                self.assertIn(truth, s.addresses())
                t.set("treasury", 500.25)
                scan.next_scan(p, s, "exact", "500.25")
                self.assertIn(truth, s.addresses())
                t.tick()                                          # SimTick: treasury += 25
                scan.next_scan(p, s, "increased")
                t.tick()
                scan.next_scan(p, s, "inc_by", "25")
                t.tick(2)
                scan.next_scan(p, s, "inc_by", 50)
                t.command("ping")
                scan.next_scan(p, s, "unchanged")
                self.assertEqual(s.results(), [(truth, 600.25)])
                self.assertEqual(len(s.history), 6)
                # region filters: heap memory has it, module images do not
                h = scan.first_scan(p, ValueType.F64, "exact", 600.25, region_kind="heap",
                                    session_dir=self.sdir("heap-" + label))
                self.assertIn(truth, h.addresses())
                i = scan.first_scan(p, ValueType.F64, "exact", 600.25, region_kind="image",
                                    session_dir=self.sdir("image-" + label))
                self.assertNotIn(truth, i.addresses())
                r = scan.first_scan(p, ValueType.F64, "range", 600, 601, start=truth - 0x100, end=truth + 0x100,
                                    session_dir=self.sdir("range-" + label))
                self.assertEqual(r.addresses(), [truth])

    def test_find_approval_unknown_then_increased_decreased(self):
        for label, nat in _modes():
            scan.set_native(nat)
            with self.subTest(label), helpers.TargetProcess(unique_name=True) as t, Process.open(t.pid) as p:
                truth = t.address("approval")
                s = scan.first_scan(p, ValueType.F32, "unknown", session_dir=self.sdir("approval-" + label))
                self.assertEqual(s.mode, "snapshot")
                self.assertGreater(s.count, 1000)
                rounds = 0
                while s.count > 1 and rounds < 6:
                    rounds += 1
                    t.tick()                                      # approval += 0.5
                    scan.next_scan(p, s, "increased")
                    t.command("ping")
                    scan.next_scan(p, s, "unchanged")
                    t.set("approval", t.get("approval") - 3.0)    # written by ApplySet
                    scan.next_scan(p, s, "decreased")
                    if rounds >= 2 and s.count > 1:
                        # stack garbage also moves up and down; the exact step size settles it
                        t.tick()
                        scan.next_scan(p, s, "inc_by", "0.5")
                    self.assertIn(truth, s.addresses(), "lost approval after round %d" % rounds)
                self.assertEqual(s.addresses(), [truth])
                self.assertEqual(s.results()[0][1], t.get("approval"))

    def test_integer_types(self):
        cases = [("gold", "777"), ("population", "4812345"), ("tech", "7"), ("flags", "0x42"),
                 ("score", "9000000001"), ("ammo", "321"), ("morale", "-5")]
        with helpers.TargetProcess(unique_name=True) as t, Process.open(t.pid) as p:
            for name, value in cases:
                for label, nat in _modes():
                    scan.set_native(nat)
                    with self.subTest(name=name, mode=label):
                        vt = t.value_type(name)
                        s = scan.first_scan(p, vt, "exact", value, region_kind="heap",
                                            session_dir=self.sdir("%s-%s" % (name, label)))
                        self.assertIn(t.address(name), s.addresses(), "%s %s" % (vt.short, value))
            for label, nat in _modes():
                scan.set_native(nat)
                with self.subTest("gold delta", mode=label):
                    start = t.get("gold")
                    s = scan.first_scan(p, "i32", "exact", start, session_dir=self.sdir("gold-" + label))
                    t.add("gold", 5)
                    scan.next_scan(p, s, "inc_by", 5)
                    t.add("gold", -3)
                    scan.next_scan(p, s, "dec_by", "3")
                    t.add("gold", 1000)
                    scan.next_scan(p, s, "gt", start + 1000)
                    self.assertEqual(s.addresses(), [t.address("gold")])

    def test_native_and_python_results_identical(self):
        if _native_kernels() is None:
            self.skipTest("native scan kernels not available")
        with helpers.TargetProcess(unique_name=True) as t, Process.open(t.pid) as p:
            res = {}
            for label, nat in (("native", True), ("python", False)):
                scan.set_native(nat)
                a = scan.first_scan(p, "i32", "exact", 0, writable_only=False, session_dir=self.sdir("z-" + label))
                b = scan.first_scan(p, "f32", "range", "-100", "100", align=1, session_dir=self.sdir("f-" + label))
                c = scan.first_scan(p, "i16", "gt", "1000", session_dir=self.sdir("g-" + label))
                res[label] = [x.results() for x in (a, b, c)]
                self.assertEqual(a.stats.native, nat)
            for n, py in zip(res["native"], res["python"]):
                self.assertEqual(n, py)
            # snapshot -> refine: both kernels on copies of the same snapshot
            scan.set_native(True)
            snap = scan.first_scan(p, "i32", "unknown", session_dir=self.sdir("snap"))
            snap.save(self.sdir("snap-copy"))
            copy = scan.ScanSession.load(self.sdir("snap-copy"))
            t.tick()
            scan.next_scan(p, snap, "changed")
            scan.set_native(False)
            scan.next_scan(p, copy, "changed")
            self.assertEqual(snap.results(), copy.results())
            self.assertIn(t.address("gold"), snap.addresses())
            scan.set_native(True)
            scan.next_scan(p, snap, "increased")
            scan.set_native(False)
            scan.next_scan(p, copy, "increased")
            self.assertEqual(snap.results(), copy.results())

    def test_scan_speed(self):
        """Measure first-scan throughput over all readable memory of the target (reported on stderr)."""
        with helpers.TargetProcess(unique_name=True) as t, Process.open(t.pid) as p:
            lines, rates = [], {}
            for label, nat in _modes():
                scan.set_native(nat)
                for what, vt, op, args in (("i32 exact", "i32", "exact", (123456789,)),
                                           ("f32 range", "f32", "range", ("1.0", "2.0")),
                                           ("f64 exact", "f64", "exact", ("12345.5",))):
                    best = None
                    for _ in range(3 if nat else 1):
                        s = scan.first_scan(p, vt, op, *args, writable_only=False,
                                            session_dir=self.sdir("speed-%s-%s" % (label, vt)))
                        if best is None or s.stats.seconds < best.seconds:
                            best = s.stats
                    rates[(label, what)] = best.rate
                    lines.append("  %-6s  %-9s  %9s  %8.4f s  %10s/s  %d results"
                                 % (label, what, scan.fmt_size(best.bytes), best.seconds,
                                    scan.fmt_size(int(best.rate)), best.count))
            sys.stderr.write("\nscan speed over the test target (all readable memory):\n%s\n" % "\n".join(lines))
            if ("native", "f32 range") in rates:
                self.assertGreater(rates[("native", "f32 range")], rates[("python", "f32 range")])

    def test_session_save_load_undo_cancel(self):
        with helpers.TargetProcess(unique_name=True) as t, Process.open(t.pid) as p:
            s = scan.first_scan(p, "i32", "exact", 777, session_dir=self.sdir("s"))
            n1 = s.count
            self.assertFalse(s.can_undo)
            t.add("gold", 1)
            scan.next_scan(p, s, "exact", 778)
            self.assertLess(s.count, n1)
            self.assertTrue(s.can_undo)
            s.save(self.sdir("copy"))
            loaded = scan.ScanSession.load(self.sdir("copy"))
            self.assertEqual(loaded.results(), s.results())
            self.assertEqual((loaded.vtype, loaded.align, loaded.pid, loaded.count),
                             (ValueType.I32, 4, t.pid, s.count))
            reopened = scan.ScanSession.load(self.sdir("s"))
            self.assertEqual(reopened.results(), s.results())
            reopened.undo()
            self.assertEqual(reopened.count, n1)
            with self.assertRaises(scan.ScanError):
                reopened.undo()
            # cancelling keeps the previous results
            ev = threading.Event()
            ev.set()
            with self.assertRaises(scan.ScanCancelled):
                scan.next_scan(p, reopened, "changed", cancel=ev)
            self.assertEqual(reopened.count, n1)
            self.assertEqual(sorted(os.listdir(self.sdir("s"))), ["0001.addr", "0001.val", "session.json"])
            # progress is reported
            calls = []
            scan.first_scan(p, "u8", "exact", 0x42, session_dir=self.sdir("p"),
                            progress=lambda d, tot, f: calls.append((d, tot, f)))
            self.assertTrue(calls)
            self.assertEqual(calls[-1][0], calls[-1][1])
            # errors
            with self.assertRaises(scan.ScanError):
                scan.first_scan(p, "i32", "changed", session_dir=self.sdir("x"))
            with self.assertRaises(scan.ScanError):
                scan.next_scan(p, s, "unknown")
            with self.assertRaises(scan.ScanError):
                scan.ScanSession.load(self.sdir("missing"))
            loaded.delete()
            self.assertFalse(os.path.exists(self.sdir("copy")))

    def test_dropped_after_realloc(self):
        with helpers.TargetProcess(unique_name=True) as t, Process.open(t.pid) as p:
            s = scan.first_scan(p, "f64", "exact", "12345.5", region_kind="heap", session_dir=self.sdir("r"))
            old = t.address("treasury")
            self.assertIn(old, s.addresses())
            t.realloc()
            t.set("treasury", 4242.5)
            scan.next_scan(p, s, "exact", "4242.5")
            self.assertNotIn(old, s.addresses())


class ThreadStackTests(_TargetCase):
    def test_heap_scans_skip_thread_stacks(self):
        """--memory heap leaves the threads' stacks out (they hold transient copies of values);
        include_stacks / --include-stacks and 'private' keep them."""
        with helpers.TargetProcess() as t:
            with Process.open(t.pid) as p:
                stacks = scan.thread_stacks(p)
                self.assertTrue(stacks)
                for lo, hi in stacks:
                    self.assertLess(lo, hi)
                    self.assertTrue(any(r.is_private and r.base < hi and r.end > lo for r in p.regions(lo, hi)))

                def overlaps(regions):
                    return [r for r in regions for lo, hi in stacks if r.base < hi and r.end > lo]
                heap = scan.scan_regions(p, region_kind="heap")
                with_stacks = scan.scan_regions(p, region_kind="heap", include_stacks=True)
                private = scan.scan_regions(p, region_kind="private")
                self.assertEqual(overlaps(heap), [])
                self.assertTrue(overlaps(with_stacks))
                self.assertEqual([(r.base, r.size) for r in with_stacks], [(r.base, r.size) for r in private])
                self.assertLess(sum(r.size for r in heap), sum(r.size for r in with_stacks))
                # every heap byte outside the stacks is still scanned
                in_stacks = sum(max(0, min(r.end, hi) - max(r.base, lo)) for r in with_stacks for lo, hi in stacks)
                self.assertEqual(sum(r.size for r in heap) + in_stacks, sum(r.size for r in with_stacks))
                # the value itself (heap data) is still found, and the session records the choice
                s = scan.first_scan(p, ValueType.F64, "exact", "12345.5", region_kind="heap",
                                    session_dir=self.sdir("stacks"))
                self.assertIn(t.address("treasury"), s.addresses())
                self.assertFalse(s.filters["include_stacks"])
                self.assertFalse(any(lo <= a < hi for a in s.addresses() for lo, hi in stacks))


class WriteFreezeWatchTests(_TargetCase):
    def test_write_results_and_freeze(self):
        with helpers.TargetProcess(unique_name=True) as t, Process.open(t.pid, write=True) as p:
            s = scan.first_scan(p, "i32", "exact", 777, session_dir=self.sdir("w"))
            t.add("gold", 2)
            scan.next_scan(p, s, "inc_by", 2)
            self.assertEqual(s.addresses(), [t.address("gold")])
            self.assertEqual(scan.write_results(p, s, "5000"), 1)
            self.assertEqual(t.get("gold"), 5000)
            with scan.Freezer(p, interval=0.01) as fz:
                fz.add(t.address("gold"), ValueType.I32, 1234)
                for _ in range(3):
                    t.tick()                                      # gold += 1 each tick
                    time.sleep(0.08)
                    self.assertEqual(t.get("gold"), 1234)
                self.assertGreater(fz.writes, 3)
                self.assertEqual(fz.errors, 0)
            t.tick()
            self.assertEqual(t.get("gold"), 1235)                 # not frozen any more
            n = scan.freeze(p, t.address("treasury"), "f64", 99.5, interval=0.01, duration=0.1)
            self.assertGreater(n, 0)
            self.assertEqual(t.get("treasury"), 99.5)
        with helpers.TargetProcess(unique_name=True) as t, Process.open(t.pid) as p:
            with self.assertRaises(scan.ScanError):
                scan.Freezer(p)                                   # read-only handle

    def test_watch(self):
        with helpers.TargetProcess(unique_name=True) as t, Process.open(t.pid) as p:
            t.auto(5)
            try:
                seen = []
                samples = scan.watch(p, [t.address("treasury"), t.address("ticks"), 0x10], "f64",
                                     interval=0.05, count=6, callback=seen.append)
            finally:
                t.auto(0)
            self.assertEqual(len(samples), 6)
            self.assertEqual(seen, samples)
            tre = [s.values[0] for s in samples]
            self.assertTrue(all(b >= a for a, b in zip(tre, tre[1:])))
            self.assertGreater(tre[-1], tre[0])
            self.assertTrue(all(s.values[2] is None for s in samples))   # unreadable address
            self.assertTrue(all(b.time > a.time for a, b in zip(samples, samples[1:])))
            stop = threading.Event()
            stop.set()
            self.assertEqual(scan.watch(p, [t.address("gold")], "i32", stop_event=stop), [])


class ScanCliTests(_TargetCase):
    def run_cli(self, *argv):
        from paradox_re.__main__ import main
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = main(list(argv))
        return rc, out.getvalue()

    def test_cli_workflow(self):
        sess = self.sdir("cli")
        with helpers.TargetProcess(unique_name=True) as t:
            pid = str(t.pid)
            truth = t.address("treasury")
            rc, out = self.run_cli("scan", "first", "-p", pid, "f64", "12345.5", "--session", sess)
            self.assertEqual(rc, 0)
            self.assertIn("0x%012X" % truth, out)
            self.assertIn("results", out)
            out.encode("ascii")
            t.tick()
            rc, out = self.run_cli("scan", "next", "increased", "--session", sess)   # pid from session
            self.assertEqual(rc, 0)
            rc, out = self.run_cli("scan", "next", "-p", pid, "12370.5", "--session", sess, "--python")
            self.assertEqual(rc, 0)
            self.assertIn("python", out)
            rc, out = self.run_cli("scan", "list", "--session", sess)
            self.assertIn("0x%012X" % truth, out)
            self.assertIn("12370.5", out)
            rc, out = self.run_cli("scan", "info", "--session", sess)
            self.assertIn("increased", out)
            self.assertIn("COMPARE", out)
            rc, out = self.run_cli("scan", "set", "1000.5", "--all", "--session", sess)
            self.assertEqual(t.get("treasury"), 1000.5)
            rc, out = self.run_cli("scan", "undo", "--session", sess)
            self.assertEqual(rc, 0)
            rc, out = self.run_cli("scan", "watch", "-p", pid, "0x%X" % truth, "-t", "f64", "--count", "2",
                                   "--interval", "10")
            self.assertIn("1000.5", out)
            rc, out = self.run_cli("scan", "freeze", "-p", pid, "0x%X" % t.address("gold"), "i32", "31337",
                                   "--duration", "0.05", "--interval", "10")
            self.assertEqual(t.get("gold"), 31337)
            rc, out = self.run_cli("scan", "first", "-p", pid, "float", "unknown", "--session", sess)
            self.assertIn("values remembered", out)
        with self.assertRaises(scan.ScanError):
            self.run_cli("scan", "first", "-p", pid, "i32", "range", "1", "--session", sess)


if __name__ == "__main__":
    unittest.main()
