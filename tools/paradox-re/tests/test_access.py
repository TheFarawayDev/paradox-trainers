"""Tests of paradox_re.access (hardware breakpoint access tracer).

Static tests check debug register planning, the walk back from the trap RIP to the accessing
instruction and the struct offset derivation on fixed code bytes. Dynamic tests trace the test
target (our own child process, opened by PID) while another thread drives it, and check that the
known accessor instructions are found, the offsets match the truth file and that the target keeps
running normally after the tracer detached.
"""
import contextlib
import ctypes
import io
import ctypes.wintypes as wt
import os
import threading
import time
import unittest

import helpers
from paradox_re import access
from paradox_re.access import (AccessHit, analyze_operand, dr7_value, find_accesses,
                               locate_accessing_instruction, normalize_mode, plan_slots, trace_accesses)
from paradox_re.pe import PEImage
from paradox_re.process import Process, ProcessError
from paradox_re.util import ParadoxError

# SimTick of the variant-1 target around the treasury update (see tests/target/target.cpp):
#   1fe0 mov rdx, [r9+0x10]; 1fe4 movsd xmm0, [rdx+rcx+0x18]; 1fea add dword [rdx+rcx+0x24], 3
#   1fef addsd xmm0, xmm2;   1ff3 movsd [rdx+rcx+0x18], xmm0; 1ff9 movss xmm0, [rdx+rcx+0x20]
SIM_CODE = bytes.fromhex("498b5110" "f20f10440a18" "83440a2403" "f20f58c2" "f20f11440a18" "f30f10440a20")
SIM_BASE = 0x140001FE0
COUNTRIES = 0x2000_0000
PLAYER = 2


def _sim_regs():
    return {"rdx": COUNTRIES, "rcx": PLAYER * 56, "r9": 0x3000_0000, "rax": 0x1234, "rsp": 0x10000,
            "rip": 0}


def _decode_at(code, base, addr):
    return access._decode(code, base, addr)


class PlanningTests(unittest.TestCase):
    def test_aligned_and_unaligned_slots(self):
        self.assertEqual(plan_slots(0x1000, 8), [(0x1000, 8)])
        self.assertEqual(plan_slots(0x1004, 4), [(0x1004, 4)])
        self.assertEqual(plan_slots(0x1006, 8), [(0x1006, 2), (0x1008, 4), (0x100C, 2)])
        self.assertEqual(plan_slots(0x1001, 1), [(0x1001, 1)])
        self.assertEqual(plan_slots(0x1000, 32), [(0x1000 + 8 * i, 8) for i in range(4)])
        self.assertEqual(plan_slots(0x1003, 99, "execute"), [(0x1003, 1)])
        with self.assertRaises(ParadoxError):
            plan_slots(0x1001, 32)                 # needs more than four registers
        with self.assertRaises(ParadoxError):
            plan_slots(0x1000, 0)
        with self.assertRaises(ParadoxError):
            plan_slots(0, 4)

    def test_dr7_encoding(self):
        # slot 0: L0, RW=01 (write), LEN=10 (8 bytes)
        self.assertEqual(dr7_value([(0x1000, 8)], "write"), 0x1 | (0b1001 << 16))
        # slot 0 4-byte read/write, slot 1 2-byte read/write
        self.assertEqual(dr7_value([(0x1000, 4), (0x1004, 2)], "access"),
                         0x1 | 0x4 | (0b1111 << 16) | (0b0111 << 20))
        self.assertEqual(dr7_value([(0x1000, 1)], "execute"), 0x1)

    def test_modes(self):
        self.assertEqual(normalize_mode("rw"), "access")
        self.assertEqual(normalize_mode("X"), "execute")
        self.assertEqual(normalize_mode("write"), "write")
        with self.assertRaises(ParadoxError):
            normalize_mode("readonly-please")


class StaticAnalysisTests(unittest.TestCase):
    def test_walk_back_finds_store_and_offset(self):
        watch = COUNTRIES + PLAYER * 56 + 0x18
        rip = SIM_BASE + 0x19                       # after the movsd store at 0x1ff3
        insn, method = locate_accessing_instruction(SIM_CODE, SIM_BASE, rip, _sim_regs(), watch, watch + 8)
        self.assertEqual(method, "heuristic")
        self.assertEqual(insn.address, SIM_BASE + 0x13)
        self.assertEqual(insn.mnemonic, "movsd")
        info = analyze_operand(insn, _sim_regs(), watch, watch + 8)
        self.assertEqual((info["base_reg"], info["index_reg"], info["scale"], info["disp"]), ("rdx", "rcx", 1, 0x18))
        self.assertEqual(info["struct_offset"], 0x18)
        self.assertTrue(info["offset_exact"])
        self.assertEqual(info["object_address"], COUNTRIES + PLAYER * 56)
        self.assertEqual(info["operand"], "qword ptr [rdx + rcx + 0x18]")

    def test_walk_back_from_function_start(self):
        watch = COUNTRIES + PLAYER * 56 + 0x18
        rip = SIM_BASE + 0x0A                       # after the movsd load at 0x1fe4
        insn, method = locate_accessing_instruction(SIM_CODE, SIM_BASE, rip, _sim_regs(), watch, watch + 8,
                                                    func_start=SIM_BASE)
        self.assertEqual(method, "function")
        self.assertEqual(insn.address, SIM_BASE + 4)

    def test_wider_access_offset(self):
        # watching population (+0x24) while 'add dword ptr [rdx+rcx+0x24], 3' runs
        watch = COUNTRIES + PLAYER * 56 + 0x24
        rip = SIM_BASE + 0x0F
        insn, _m = locate_accessing_instruction(SIM_CODE, SIM_BASE, rip, _sim_regs(), watch, watch + 4)
        self.assertEqual(insn.mnemonic, "add")
        info = analyze_operand(insn, _sim_regs(), watch + 2, watch + 3)   # a byte inside the dword
        self.assertEqual(info["struct_offset"], 0x26)
        self.assertEqual(info["object_address"], COUNTRIES + PLAYER * 56)

    def test_overwritten_base_register_is_flagged(self):
        # mov rcx, qword ptr [rcx + 0x18] ; the base register is the destination
        code = bytes.fromhex("90909090" "488b4918" "90")
        base = 0x1000
        regs = {"rcx": 0xDEAD, "rax": 0}
        insn, _m = locate_accessing_instruction(code, base, base + 8, regs, 0x5018, 0x5020)
        self.assertEqual(insn.address, base + 4)
        info = analyze_operand(insn, regs, 0x5018, 0x5020)
        self.assertEqual(info["struct_offset"], 0x18)
        self.assertFalse(info["offset_exact"])
        self.assertEqual(info["object_address"], 0x5000)

    def test_rip_relative_and_rep_string(self):
        # mov eax, dword ptr [rip + 0x100]
        code = bytes.fromhex("8b0500010000" "90")
        insn = _decode_at(code, 0x2000, 0x2000)
        info = analyze_operand(insn, {}, 0x2106, 0x210A)
        self.assertTrue(info["rip_relative"])
        self.assertEqual(info["effective_address"], 0x2106)
        self.assertIsNone(info["struct_offset"])
        # rep movsb traps between iterations with RIP still on the instruction
        code = bytes.fromhex("909090" "f3a4" "90")
        regs = {"rdi": 0x9001, "rsi": 0x8001, "rcx": 5}
        insn, method = locate_accessing_instruction(code, 0x3000, 0x3003, regs, 0x9000, 0x9001)
        self.assertEqual(method, "string")
        self.assertEqual(insn.address, 0x3003)

    def test_hit_helpers(self):
        h = AccessHit(address=1, module="m.exe", rva=1, raw=b"\x90", text="nop", access="write", count=1,
                      data_address=2, regs={}, base_reg="rcx", index_reg="rax", scale=8, disp=-0x10,
                      struct_offset=-0x10, offset_exact=True)
        self.assertEqual(h.address_expression(), "rcx + rax*8 - 0x10")
        self.assertEqual(h.offset_text(), "-0x10")
        self.assertEqual(h.to_dict()["raw"], "90")


# ------------------------------------------------------------------ dynamic tests
@contextlib.contextmanager
def driving(t, action, interval=0.01):
    """Run action(t) repeatedly on a background thread while the body traces the target."""
    stop = threading.Event()
    errors = []

    def loop():
        while not stop.is_set():
            try:
                action(t)
            except Exception as e:      # stop driving on target errors; reported below
                if not stop.is_set():
                    errors.append(e)
                return
            time.sleep(interval)

    th = threading.Thread(target=loop, daemon=True)
    th.start()
    try:
        yield
    finally:
        stop.set()
        th.join(timeout=30)
    if errors:
        raise errors[0]


def _debugger_present(pid: int) -> bool:
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.CheckRemoteDebuggerPresent.argtypes = [wt.HANDLE, ctypes.POINTER(wt.BOOL)]
    k32.CheckRemoteDebuggerPresent.restype = wt.BOOL
    with Process.open(pid) as p:
        flag = wt.BOOL(0)
        if not k32.CheckRemoteDebuggerPresent(p.handle, ctypes.byref(flag)):
            raise OSError("CheckRemoteDebuggerPresent failed")
        return bool(flag.value)


class TraceTests(unittest.TestCase):
    def assert_target_healthy(self, t):
        """After detaching: no debugger, no stale breakpoints (ticks would crash the target with an
        unhandled single-step exception), values consistent."""
        self.assertFalse(_debugger_present(t.pid))
        before = t.get("treasury")
        t.tick(5)
        self.assertTrue(t.running)
        self.assertEqual(t.get("treasury"), before + 5 * 25.0)
        self.assertEqual(t.command("ping"), "pong")

    def _sim_tick_range(self, t):
        rva = t.truth["functions"]["sim_tick"]["rva"]
        f = PEImage.from_file(t.exe_path).function_of(rva)
        return (rva, f[1]) if f else (rva, rva + 0x100)      # SimTick is a leaf without .pdata

    def check_treasury_write(self, variant):
        with helpers.TargetProcess(variant=variant, unique_name=True) as t:
            addr = t.address("treasury")
            with driving(t, lambda t: t.tick()):
                trace = trace_accesses(t.pid, addr, 8, "write", duration=10.0, max_hits=10)
            self.assertEqual(trace.reason, "max hits")
            self.assertGreaterEqual(trace.total_hits, 10)
            self.assertGreaterEqual(trace.threads_armed, 2)
            self.assertEqual(len(trace.hits), 1, [h.text for h in trace.hits])
            h = trace.hits[0]
            lo, hi = self._sim_tick_range(t)
            self.assertEqual(h.module, t.module_name)
            self.assertTrue(lo <= h.rva < hi, "hit %s outside SimTick" % h.symbol)
            self.assertEqual(h.access, "write")
            self.assertTrue(h.text.startswith("movsd qword ptr ["), h.text)
            self.assertEqual(h.data_address, addr)
            self.assertEqual(h.count, trace.total_hits)
            # the struct offset of treasury inside Country, and the Country object itself
            off = t.truth["offsets"]["Country.treasury"]
            self.assertEqual(h.struct_offset, off)
            self.assertTrue(h.offset_exact)
            self.assertEqual(h.object_address, addr - off)
            self.assertEqual(h.object_address, t.truth["objects"]["countries"]
                             + t.truth["player_index"] * t.truth["struct_sizes"]["Country"])
            self.assertEqual(h.disp, off)
            self.assertIsNotNone(h.base_reg)
            self.assertEqual(h.regs["rip"], h.address + len(h.raw))      # trap after the instruction
            self.assertTrue(any(c.current and c.address == h.address for c in h.context))
            self.assert_target_healthy(t)

    def test_write_in_sim_tick_v1(self):
        self.check_treasury_write(1)

    def test_write_in_sim_tick_v2_offset_moves(self):
        self.check_treasury_write(2)          # Country.treasury is 32 there

    def test_set_found_in_apply_set(self):
        with helpers.TargetProcess(unique_name=True) as t:
            addr = t.address("treasury")
            rva = t.truth["functions"]["apply_set"]["rva"]
            func = PEImage.from_file(t.exe_path).function_of(rva)
            self.assertIsNotNone(func)
            with driving(t, lambda t: t.set("treasury", 500.25)):
                hits = find_accesses(t.pid, addr, 8, "write", duration=10.0, max_hits=3)
            self.assertEqual(len(hits), 1)
            h = hits[0]
            self.assertTrue(func[0] <= h.rva < func[1], h.symbol)
            self.assertEqual(h.method, "function")             # decoded from the .pdata start
            self.assertEqual(h.function_rva, func[0])
            self.assertEqual(h.struct_offset, 0)                # *(double*)r.ptr = v
            self.assertEqual(h.object_address, addr)
            self.assert_target_healthy(t)

    def test_access_mode_reports_reads_and_writes(self):
        with helpers.TargetProcess(unique_name=True) as t:
            addr = t.address("treasury")
            with driving(t, lambda t: t.tick()):
                hits = find_accesses(t.pid, addr, 8, "access", duration=10.0, max_hits=12)
            kinds = {h.access for h in hits}
            self.assertEqual(kinds, {"read", "write"}, [(h.access, h.text) for h in hits])
            lo, hi = self._sim_tick_range(t)
            for h in hits:
                self.assertTrue(lo <= h.rva < hi)
                self.assertEqual(h.struct_offset, t.truth["offsets"]["Country.treasury"])
            reads = [h for h in hits if h.access == "read"]
            writes = [h for h in hits if h.access == "write"]
            self.assertLess(reads[0].rva, writes[0].rva)        # load, add, store
            self.assert_target_healthy(t)

    def test_u16_value_in_inventory(self):
        with helpers.TargetProcess(unique_name=True) as t:
            addr = t.address("ammo")                            # u16 in the inventory
            with driving(t, lambda t: t.tick()):
                hits = find_accesses(t.pid, addr, 2, "write", duration=10.0, max_hits=3)
            self.assertEqual(len(hits), 1)
            self.assertEqual(hits[0].struct_offset, t.truth["offsets"]["Inventory.ammo"])
            self.assertEqual(hits[0].object_address, t.truth["objects"]["inventory"])
            self.assert_target_healthy(t)

    def test_execute_mode_finds_caller(self):
        with helpers.TargetProcess(unique_name=True) as t:
            target = t.truth["functions"]["sim_tick"]["address"]
            with driving(t, lambda t: t.tick()):
                trace = trace_accesses(t.pid, target, mode="execute", duration=10.0, max_hits=4)
            self.assertEqual(trace.total_hits, 4)
            self.assertEqual(len(trace.hits), 1)
            h = trace.hits[0]
            self.assertEqual(h.access, "execute")
            self.assertEqual(h.target, target)
            self.assertTrue(h.text.startswith("call "), h.text)
            self.assertEqual(int(h.text.split()[1], 16), target)
            self.assertEqual(h.return_address, h.address + len(h.raw))
            self.assertEqual(h.module, t.module_name)
            self.assert_target_healthy(t)

    def test_stop_event_and_duration(self):
        with helpers.TargetProcess(unique_name=True) as t:
            addr = t.address("treasury")
            ev = threading.Event()
            threading.Timer(0.5, ev.set).start()
            t0 = time.monotonic()
            trace = trace_accesses(t.pid, addr, 8, "write", duration=20.0, stop_event=ev)
            self.assertEqual(trace.reason, "stopped")
            self.assertLess(time.monotonic() - t0, 10)
            self.assertEqual(trace.hits, [])                    # nothing touched it
            trace = trace_accesses(t.pid, addr, 8, "write", duration=0.3)
            self.assertEqual(trace.reason, "time")
            self.assert_target_healthy(t)

    def test_interrupt_from_callback_still_detaches(self):
        with helpers.TargetProcess(unique_name=True) as t:
            def boom(hit):
                raise KeyboardInterrupt
            with driving(t, lambda t: t.tick()):
                with self.assertRaises(KeyboardInterrupt):
                    find_accesses(t.pid, t.address("gold"), 4, "write", duration=10.0, on_hit=boom)
                trace = trace_accesses(t.pid, t.address("gold"), 4, "write", duration=10.0, on_hit=boom,
                                       stop_on_interrupt=True)
            self.assertEqual(trace.reason, "interrupted")
            self.assertEqual(len(trace.hits), 1)
            self.assertEqual(trace.hits[0].struct_offset, t.truth["offsets"]["Inventory.gold"])
            self.assert_target_healthy(t)

    def test_safety_refusals(self):
        with self.assertRaises(ProcessError):
            find_accesses(os.getpid(), 0x1000, 4, duration=0.1)
        with helpers.TargetProcess(unique_name=True) as t:
            name = os.path.basename(t.exe_path)
            old = os.environ.get("PARADOX_RE_DENY", "")
            with Process.open(t.pid) as p:
                os.environ["PARADOX_RE_DENY"] = old + ";" + name
                try:
                    with self.assertRaises(ProcessError):
                        find_accesses(t.pid, t.address("gold"), 4, duration=0.1)
                    with self.assertRaises(ProcessError):           # an already open handle too
                        find_accesses(p, t.address("gold"), 4, duration=0.1)
                finally:
                    os.environ["PARADOX_RE_DENY"] = old
            self.assertFalse(_debugger_present(t.pid))
            self.assertEqual(t.command("ping"), "pong")


class ClearTests(unittest.TestCase):
    """'access clear': leftover hardware breakpoints (a trace that was killed) are removed."""

    @staticmethod
    def _debug_regs(tid):
        h = access.OpenThread(access.THREAD_ACCESS, False, tid)
        if not h:
            return None
        try:
            ctx = access._Context(access.CONTEXT_DEBUG_REGISTERS)
            if not ctx.get(h):
                return None
            c = ctx.c
            return (c.Dr0, c.Dr1, c.Dr2, c.Dr3, c.Dr7)
        finally:
            access.CloseHandle(h)

    @staticmethod
    def _plant(tid, addr, dr7):
        """Leave a breakpoint behind the way a killed trace does (no debugger attached)."""
        h = access.OpenThread(access.THREAD_ACCESS, False, tid)
        if not h:
            return False
        try:
            access.SuspendThread(h)
            try:
                ctx = access._Context(access.CONTEXT_DEBUG_REGISTERS)
                if not ctx.get(h):
                    return False
                ctx.c.Dr0, ctx.c.Dr7 = addr, dr7
                return ctx.set(h, access.CONTEXT_DEBUG_REGISTERS)
            finally:
                access.ResumeThread(h)
        finally:
            access.CloseHandle(h)

    def test_clear_leftover_breakpoints(self):
        with helpers.TargetProcess() as t:
            # a write breakpoint on the target's PE header: armed, but never hit
            addr = t.module_base
            dr7 = dr7_value(plan_slots(addr, 1, "write"), "write")
            with Process.open(t.pid) as p:
                tids = p.threads()
            planted = [tid for tid in tids if self._plant(tid, addr, dr7)]
            self.assertTrue(planted)
            for tid in planted:                          # DR7 bit 10 is reserved and may read as 1
                self.assertEqual(self._debug_regs(tid)[4] & ~0x400, dr7)
            out = io.StringIO()
            from paradox_re import cli
            with contextlib.redirect_stdout(out):
                rc = cli.main(["access", "-p", str(t.pid), "clear"])
            self.assertEqual(rc, 0, out.getvalue())
            self.assertIn("%d cleared" % len(planted), out.getvalue())
            for tid in planted:
                regs = self._debug_regs(tid)
                if regs is not None:                     # (a thread may have ended meanwhile)
                    self.assertEqual(regs[:4] + (regs[4] & ~0x400,), (0, 0, 0, 0, 0))
            # nothing left: a second run finds no breakpoints
            res = access.clear_debug_registers(t.pid)
            self.assertEqual((res.cleared, res.failed), ([], []))
            self.assertFalse(_debugger_present(t.pid))
            t.tick(3)
            self.assertEqual(t.command("ping"), "pong")
        with self.assertRaises(ParadoxError):
            access.clear_debug_registers(os.getpid())


if __name__ == "__main__":
    unittest.main()
