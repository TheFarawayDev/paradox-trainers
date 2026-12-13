"""Query SupremeRuler2030.exe statically. All addresses are RVAs in hex (image base 0x140000000).

Commands that need the cross-reference index build it automatically on first use (re_index.py).

  str <regex> [max]        strings matching regex + every code xref (insn rva, containing function)
  fn <rva> [maxlines]      disassemble the function containing rva; rip-relative operands annotated
  xref <rva>               rip-relative references to rva (data/globals), plus direct calls to it
  callers <rva>            direct callers of the function at rva
  callees <rva>            direct calls made by the function containing rva
  globals <rva>            rip-relative data targets used by the function containing rva (with counts)
  bytes <rva> [n]          raw bytes at rva (hex)
  sig <rva> [maxlen]       shortest unique IDA-style signature covering the instruction at rva
                           (rip displacements and branch targets wildcarded)
  ini <rva> <name> [...]   ready-to-paste data/sigs.ini section for the instruction at rva, verified
                           with the same resolver as verify_sigs.py (see 'ini -h')
  scan <ida-sig>           all matches of an IDA-style signature in the code sections

Global options (anywhere): --exe PATH (env SR2030_EXE), --index PATH (env SR2030_IDX), --no-color
Run with:  python -P re_query.py <command> ...
"""
from __future__ import annotations

import argparse
import bisect
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import offsetlib as ol  # noqa: E402
import re_index  # noqa: E402


class Ctx:
    def __init__(self, args):
        self.args = args
        self.image = ol.Image(args.exe)
        self._index = None

    @property
    def index(self) -> dict:
        if self._index is None:
            self._index = re_index.load_or_build(self.image, self.args.index)
            self.funcs = self._index["funcs"]
            self.starts = [f[0] for f in self.funcs]
        return self._index

    def try_index(self):
        """Load the index only if an up-to-date one already exists (never builds)."""
        if self._index is None:
            path = self.args.index or re_index.default_index_path(self.image)
            if os.path.isfile(path):
                idx = re_index.read_index(path)
                if re_index.index_matches(idx, self.image):
                    self._index = idx
                    self.funcs = idx["funcs"]
                    self.starts = [f[0] for f in self.funcs]
        return self._index

    def fof(self, rva):
        """Containing function from the index (falls back to .pdata if no index is loaded)."""
        if self._index is None:
            return self.image.function_of(rva)
        i = bisect.bisect_right(self.starts, rva) - 1
        if i >= 0 and self.funcs[i][0] <= rva < self.funcs[i][1]:
            return self.funcs[i]
        return self.image.function_of(rva)

    def label(self, t):
        strings = self._index["strings"] if self._index else {}
        if t in strings:
            return 'str:"%s"' % strings[t][:80]
        f = self.fof(t)
        if f and f[0] == t:
            return "func_%X" % t
        return "%s_%X" % (self.image.section_name(t), t)

    def need_func(self, rva):
        f = self.fof(rva)
        if not f:
            ol.die("RVA 0x%X is not inside a known function" % rva, 1)
        return f


def cmd_str(ctx, a):
    rx = re.compile(a.regex, 0 if a.case else re.I)
    left = a.max
    for rva, s in sorted(ctx.index["strings"].items()):
        if rx.search(s):
            xs = ctx.index["refs"].get(rva, [])
            print("%08X %s  refs=%d" % (rva, s[:120], len(xs)))
            for ia, fb in xs[:8]:
                print("     ref @%08X in func_%X" % (ia, fb))
            left -= 1
            if left <= 0:
                break


def dis(ctx, f, maxl):
    from capstone.x86 import X86_OP_MEM, X86_REG_RIP
    n = 0
    for ins in ol.disasm(ctx.image, f[0], f[1] - f[0]):
        ann = ""
        for op in ins.operands:
            if op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP:
                ann = "   ; " + ctx.label(ins.address + ins.size + op.mem.disp)
        if ins.mnemonic == "call" and ins.op_str.startswith("0x"):
            ann = "   ; " + ctx.label(int(ins.op_str, 16))
        print("%08X  %-24s %s %s%s" % (ins.address, ins.bytes.hex(" "), ins.mnemonic, ins.op_str, ann))
        n += 1
        if n >= maxl:
            print("... truncated")
            break


def cmd_fn(ctx, a):
    ctx.index  # labels need strings
    f = ctx.need_func(a.rva)
    print("func_%X - %X (%d bytes)" % (f[0], f[1], f[1] - f[0]))
    dis(ctx, f, a.maxlines)


def cmd_xref(ctx, a):
    for ia, fb in ctx.index["refs"].get(a.rva, []):
        print("data ref @%08X in func_%X" % (ia, fb))
    for ia, fb in ctx.index["calls"].get(a.rva, []):
        print("call     @%08X in func_%X" % (ia, fb))


def cmd_callers(ctx, a):
    for ia, fb in ctx.index["calls"].get(a.rva, []):
        print("call @%08X in func_%X" % (ia, fb))


def cmd_callees(ctx, a):
    ctx.index
    f = ctx.need_func(a.rva)
    for ins in ol.disasm(ctx.image, f[0], f[1] - f[0]):
        if ins.mnemonic == "call":
            tgt = ctx.label(int(ins.op_str, 16)) if ins.op_str.startswith("0x") else ins.op_str
            print("%08X call %s" % (ins.address, tgt))


def cmd_globals(ctx, a):
    from capstone.x86 import X86_OP_MEM, X86_REG_RIP
    ctx.index
    f = ctx.need_func(a.rva)
    cnt = {}
    for ins in ol.disasm(ctx.image, f[0], f[1] - f[0]):
        for op in ins.operands:
            if op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP:
                t = ins.address + ins.size + op.mem.disp
                cnt[t] = cnt.get(t, 0) + 1
    for t, c in sorted(cnt.items()):
        print("%08X x%d %s" % (t, c, ctx.label(t)))


def cmd_bytes(ctx, a):
    print(ctx.image.read(a.rva, a.n).hex(" ").upper())


def cmd_sig(ctx, a):
    pat, start, hits = ol.make_signature(ctx.image, a.rva, a.maxlen)
    if not pat:
        ol.die("could not build a signature at RVA 0x%X" % a.rva, 1)
    print(pat)
    if start != a.rva:
        print("starts at %08X (%d bytes before the target; add +0x%X to resolve)" % (start, a.rva - start, a.rva - start))
    print("matches: %d%s" % (hits, "" if hits == 1 else "  (not unique - try a larger maxlen or another instruction)"))


def suggest_resolve(ctx, ins, value_mode: bool):
    """Resolve steps relative to the instruction start for what the instruction references."""
    from capstone.x86 import X86_OP_IMM, X86_OP_MEM, X86_REG_RIP
    if value_mode:
        mem = [op for op in ins.operands if op.type == X86_OP_MEM and op.mem.base != X86_REG_RIP]
        if mem and ins.disp_size in (1, 2, 4):
            kind = {1: "i8", 2: "i16", 4: "i32"}[ins.disp_size]
            return "+%d %s" % (ins.disp_offset, kind), "struct field offset"
        if any(op.type == X86_OP_IMM for op in ins.operands) and ins.imm_size in (1, 2, 4):
            kind = {1: "i8", 2: "i16", 4: "i32"}[ins.imm_size]
            return "+%d %s" % (ins.imm_offset, kind), "immediate"
        ol.die("instruction has no field displacement or immediate to read: %s %s" % (ins.mnemonic, ins.op_str), 1)
    if any(op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP for op in ins.operands):
        tail = ins.size - ins.disp_offset - 4
        step = "rip4" if tail == 0 else "rip4+%d" % tail
        return ("+%d %s" % (ins.disp_offset, step)).replace("+0 ", ""), "rip-relative global"
    if ins.mnemonic in ("call", "jmp") and ins.size == 5 and ins.bytes[0] in (0xE8, 0xE9):
        return "call", "call target"
    ol.die("instruction references no global or call target: %s %s (use --value for fields)"
           % (ins.mnemonic, ins.op_str), 1)


def cmd_ini(ctx, a):
    if not a.name.strip() or any(c in a.name for c in "[]\r\n"):
        ol.die("bad signature name %r" % a.name, 1)
    ins = next(iter(ol.disasm(ctx.image, a.rva, 16)), None)
    if ins is None:
        ol.die("cannot disassemble at RVA 0x%X" % a.rva, 1)
    steps, what = suggest_resolve(ctx, ins, a.value)
    wild = None
    if a.value:  # keep the value being read out of the pattern
        off, width = steps.split()
        wild = (int(off), ol.IMM_STEPS[width][1])
    pat, start, hits = ol.make_signature(ctx.image, a.rva, a.maxlen, wild=wild)
    if hits != 1:
        ol.die("no unique signature within %d bytes (best has %d matches)" % (a.maxlen, hits), 1)
    if start != a.rva:
        steps = "+%d %s" % (a.rva - start, steps)
    try:
        r = ol.resolve(ctx.image, start, steps, a.value)
        ctx.try_index()
        check = ("value 0x%X (%d)" % (r.value, r.value)) if r.is_value else "RVA 0x%X (%s)" % (r.value, ctx.label(r.value))
    except ol.ResolveError as e:
        ol.die("generated resolve failed: %s" % e, 1)
    print("; %08X  %s %s   -> %s, resolves to %s" % (a.rva, ins.mnemonic, ins.op_str, what, check))
    print("[%s]" % a.name.strip())
    print("group    = %s" % ol.encode_value(a.group))
    print("desc     = %s" % ol.encode_value(a.desc or "TODO describe"))
    print("pattern  = %s" % pat)
    print("resolve  = %s" % steps)
    print("kind     = %s" % ("value" if a.value else "address"))
    print("required = %d" % (1 if a.required else 0))


def cmd_scan(ctx, a):
    try:
        pat = ol.Pattern(" ".join(a.sig))
    except ol.PatternError as e:
        ol.die(str(e), 1)
    hits = ctx.image.scan(pat, limit=1000)
    more = "+" if len(hits) >= 1000 else ""
    print("matches: %d%s %s" % (len(hits), more, " ".join("%X" % x for x in hits[:20])))


def main():
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--exe", default=argparse.SUPPRESS, help="game executable (env %s)" % ol.ENV_EXE)
    common.add_argument("--index", default=argparse.SUPPRESS, help="index file (env %s)" % ol.ENV_INDEX)
    common.add_argument("--no-color", action="store_true", default=argparse.SUPPRESS)

    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                                 parents=[common])
    sub = ap.add_subparsers(dest="cmd", metavar="command")
    sub.required = True
    rva = ol.parse_rva

    p = sub.add_parser("str", parents=[common], help="search strings")
    p.add_argument("regex")
    p.add_argument("max", nargs="?", type=int, default=40)
    p.add_argument("--case", action="store_true", help="case-sensitive")
    p.set_defaults(fn=cmd_str)

    p = sub.add_parser("fn", parents=[common], help="disassemble containing function")
    p.add_argument("rva", type=rva)
    p.add_argument("maxlines", nargs="?", type=int, default=400)
    p.set_defaults(fn=cmd_fn)

    for name, fn, hlp in (("xref", cmd_xref, "references to a global / function"),
                          ("callers", cmd_callers, "direct callers"),
                          ("callees", cmd_callees, "calls made by a function"),
                          ("globals", cmd_globals, "globals used by a function")):
        p = sub.add_parser(name, parents=[common], help=hlp)
        p.add_argument("rva", type=rva)
        p.set_defaults(fn=fn)

    p = sub.add_parser("bytes", parents=[common], help="raw bytes")
    p.add_argument("rva", type=rva)
    p.add_argument("n", nargs="?", type=int, default=64)
    p.set_defaults(fn=cmd_bytes)

    p = sub.add_parser("sig", parents=[common], help="make a unique signature")
    p.add_argument("rva", type=rva)
    p.add_argument("maxlen", nargs="?", type=int, default=64)
    p.set_defaults(fn=cmd_sig)

    p = sub.add_parser("ini", parents=[common], help="emit a sigs.ini section",
                       description="Emit a sigs.ini section for the instruction at RVA. By default the "
                                   "result is the rip-relative global (or call target) the instruction "
                                   "uses; with --value it is the field displacement or immediate.")
    p.add_argument("rva", type=rva)
    p.add_argument("name")
    p.add_argument("--group", default="Misc")
    p.add_argument("--desc", default="")
    p.add_argument("--value", action="store_true", help="kind=value: read the field offset / immediate")
    p.add_argument("--required", action="store_true")
    p.add_argument("--maxlen", type=int, default=64)
    p.set_defaults(fn=cmd_ini)

    p = sub.add_parser("scan", parents=[common], help="find a signature")
    p.add_argument("sig", nargs="+")
    p.set_defaults(fn=cmd_scan)

    args = ap.parse_args()
    args.exe = getattr(args, "exe", None) or ol.default_exe()
    args.index = getattr(args, "index", None)
    ol.C.enable(False if getattr(args, "no_color", False) else None)
    args.fn(Ctx(args), args)


if __name__ == "__main__":
    ol.run_main(main)
