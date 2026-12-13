"""Guided find wizard: from "I can see this number in the game" to a finished sigs.ini entry.

The wizard chains every Paradox RE feature so that a team member without reverse-engineering
experience can add a value to the trainer:

    1 Process        attach (read only) to the game, pick the module the trainer scans
    2 First scan     scan for the number shown in the game; type "auto" tries several value types
    3 Narrow down    "change it in the game, type the new value" (or increased / decreased / ...)
                     until few candidates remain
    4 Confirm        write a test value and check the game shows it (the original is restored)
    5 Find the code  hardware breakpoint while the player makes the game use the value: the
                     instruction that writes it gives the base register and the struct offset
    6 Find object    where the base register comes from: a static backward slice through the
                     function finds "mov reg, [rip + global]" plus the pointer links (the global
                     via its RIP-relative xref); validated against the live registers. If the code
                     does not show it, a pointer scan (filtered by the live base register) is used.
    7 Signatures     AOB signatures for the global, each pointer link and the field offset, verified
                     against the executable on disk, then appended (named, commented) to sigs.ini.

Three ways to drive it:

    interactive      paradox-re find [--profile NAME]               prompts on the console
    answers file     paradox-re find --answers answers.json         no prompts (scripts, tests)
    Python           run_wizard(answers, hook=fn)                   hook(event, info) is called
                                                                     where the player would act

Answers file (JSON; every key optional unless the wizard cannot do without it):

    {
      "process": "Game.exe" | 1234,       "module": "Game.exe",      "exe": "C:/.../Game.exe",
      "name": "treasury",                 "object": "country",
      "type": "f64" | "auto",             "types": ["f64", "i32"],   "value": "12345.5",
      "tolerance": "auto",                "max_candidates": 1,
      "rounds": ["12370.5", "increased", "+25", {"op": "inc_by", "value": "25", "delay": 1.0}],
      "pick": 0,
      "confirm": {"value": "54321", "accept": true, "restore": true}   (or false to skip),
      "trace": {"mode": "write", "duration": 10, "max_hits": 200, "retry_access": true,
                "link_duration": 5},
      "method": "auto" | "code" | "pointers",   (how step 6 finds the object; auto = code first)
      "trace_links": true,
      "pointers": {"max_depth": 5, "max_offset": "0x2000"},
      "names": {"root": "g_game", "links": ["game_off_world", "world_off_countries"],
                "field": "country_off_treasury"},
      "group": "Economy",  "build": "v1348",  "required": false,
      "sigs": "path/to/sigs.ini",  "replace": false,  "dry_run": false,  "report": "out.json",
      "cheat_file": "path/to/trainer.json",   (default: the profile's cheats key, else trainer.json
                                                next to the sigs.ini if it exists)
      "cheats": true | false | "suggest"      (add the value and apply the suggested cheats / leave the
                                                cheat file alone / add the value and only print the
                                                suggestions; default: ask, or "suggest" without prompts)
      "save_result": true,                     (keep the result under sessions/finds; 'find' sets it)
      "collect": true | false | "out.zip",     (pack the result for sharing with 'paradox-re collect';
                                                default: ask on the console, no otherwise)
    }

After step 7 the value is added to the cheat file (values[name] with the address expression and an
x_found note) and suggested cheats are offered (see 'paradox-re cheats suggest').

Events (hook(event, info) / "ACTION <event> <json>" lines with --sync): "change" before each
narrowing round, "confirm" after the test value was written (return True/False, or answer
yes/no on the sync line, to override answers.confirm.accept), "use" before every trace (start
making the game use the value), "used" after it, "done" at the end.
"""
from __future__ import annotations

import bisect
import json
import os
import re
import shutil
import sys
import time
import uuid
from dataclasses import dataclass, field

from .pe import PEImage
from .process import Process
from .sigdsl import STATUS_MANUAL, STATUS_OK, SigResult, resolve_entry
from .sigsfile import SigEntry, SigsFile
from .types import ValueType
from .util import (ParadoxError, SESSIONS_DIR, WORK_DIR, ensure_dir, fmt_addr, fmt_hex, fmt_size, format_table,
                   parse_int)

STEPS = ("Process", "First scan", "Narrow down", "Confirm", "Find the code", "Find the object",
         "Signatures")
DEFAULT_TYPES = ("i32", "f32", "f64")
DEFAULT_MAX_CANDIDATES = 1
DEFAULT_TRACE_SECONDS = 15.0
DEFAULT_TRACE_HITS = 1000
LINK_TRACE_SECONDS = 5.0
LINK_TRACE_HITS = 50
MAX_INDEX = 1 << 24           # largest plausible "element offset" between a pointer and a field
SLICE_MAX_BACK = 512          # instructions walked back from the access when slicing
EVENTS = ("change", "confirm", "use", "used", "done")


class WizardError(ParadoxError):
    """The wizard cannot continue (bad answer, value not found, nothing to trace, ...)."""


# ================================================================== console / answers I/O
class Prompter:
    """All user interaction of the wizard: interactive prompts, or answers from a dict.

    answers      values for prompts (key -> answer); used whenever present, also interactively
    interactive  False: never read the console; a missing required answer is an error
    hook         hook(event, info) -> optional result, called at every player action point
    sync         print "ACTION <event> <json>" and wait for one line on 'inp' at action points
                 (lets a driver program act in the game, then answer)
    """

    def __init__(self, answers: dict | None = None, *, interactive: bool = True, hook=None,
                 sync: bool = False, out=None, inp=None):
        self.answers = dict(answers or {})
        self.interactive = interactive
        self.hook = hook
        self.sync = sync
        self.out = out or sys.stdout
        self.inp = inp or sys.stdin
        self._rounds = list(self.answers.get("rounds") or [])

    # -------------------------------------------------------------- output
    def say(self, text: str = "") -> None:
        print(text, file=self.out)
        self.out.flush()

    def step(self, n: int, title: str) -> None:
        head = "Step %d/%d  %s" % (n, len(STEPS), title)
        self.say()
        self.say(head)
        self.say("-" * len(head))

    def table(self, headers, rows, align=None) -> None:
        self.say(format_table(headers, rows, align, indent=2))

    # -------------------------------------------------------------- input
    def _input(self, prompt: str) -> str:
        self.out.write(prompt)
        self.out.flush()
        line = self.inp.readline()
        if not line:
            raise WizardError("input closed")
        return line.strip()

    def has(self, key: str) -> bool:
        return self.answers.get(key) is not None

    def ask(self, key: str, prompt: str, default=None, *, required: bool = True):
        """Answer for 'key': from the answers, else typed by the user, else the default."""
        if self.answers.get(key) is not None:
            v = self.answers[key]
            self.say("  %s: %s" % (prompt, v))
            return v
        if not self.interactive:
            if default is None and required:
                raise WizardError("the answers file has no %r (%s)" % (key, prompt))
            if default is not None:
                self.say("  %s: %s (default)" % (prompt, default))
            return default
        while True:
            hint = " [%s]" % default if default not in (None, "") else ""
            text = self._input("  %s%s: " % (prompt, hint))
            if text:
                return text
            if default is not None or not required:
                return default
            self.say("  (an answer is needed)")

    def yes(self, key: str | None, prompt: str, default: bool) -> bool:
        if key is not None and self.answers.get(key) is not None:
            v = _truthy(self.answers[key])
            self.say("  %s %s" % (prompt, "yes" if v else "no"))
            return v
        if not self.interactive:
            return default
        while True:
            text = self._input("  %s [%s]: " % (prompt, "Y/n" if default else "y/N")).lower()
            if not text:
                return default
            if text in ("y", "yes", "j", "ja", "1", "true"):
                return True
            if text in ("n", "no", "nein", "0", "false"):
                return False

    def next_round(self):
        """Next scripted narrowing round, or None when the answers have no more."""
        return self._rounds.pop(0) if self._rounds else None

    def action(self, event: str, message: str, *, wait: bool | str = False, **info):
        """A point where the player acts in the game. Returns an optional override result
        (the hook's return value, or yes/no typed on the sync line)."""
        if message:
            self.say(message)
        result = None
        if self.hook is not None:
            result = self.hook(event, dict(info))
        if self.sync:
            self.say("ACTION %s %s" % (event, json.dumps(info, sort_keys=True, default=str)))
            line = self.inp.readline()
            t = line.strip().lower()
            if t in ("y", "yes", "true", "ok"):
                result = True
            elif t in ("n", "no", "false"):
                result = False
            elif t in ("q", "quit", "abort"):
                raise WizardError("aborted by the driver")
        elif wait and self.interactive and self.hook is None:
            self._input("  %s " % (wait if isinstance(wait, str) else "Press Enter to continue"))
        return result


def _truthy(v) -> bool:
    if isinstance(v, str):
        return v.strip().lower() in ("1", "y", "yes", "true", "on")
    return bool(v)


# ================================================================== data model
@dataclass
class Link:
    """One dereference step of a pointer chain: p = [p + offset] + add."""
    offset: int
    insn_rva: int | None = None        # instruction performing it (signature anchor), if known
    text: str = ""                     # that instruction
    add: int = 0                       # constant added to the loaded pointer afterwards


@dataclass
class Location:
    """Where the value lives, in a form the trainer can rebuild after a restart.

    kind "static": the value is a global at module+root_rva+field (no pointers involved).
    kind "chain":  base = [module+root_rva] (root_deref) or module+root_rva, then the links, then
                   value = base + index + field (index = element offset, e.g. array index * size,
                   measured in this run)."""
    kind: str
    module: str
    root_rva: int
    root_deref: bool = True
    root_add: int = 0
    root_insn: int | None = None
    links: list = field(default_factory=list)         # list[Link]
    index: int = 0
    field_offset: int | None = None                   # struct offset of the value
    field_insn: int | None = None
    field_text: str = ""
    source: str = ""                                  # "static", "code", "pointer scan"
    verified: bool = False
    notes: list = field(default_factory=list)

    def pointer_path(self):
        """The equivalent Cheat Engine style PointerPath (None for static values)."""
        from .pointers import PointerPath
        if self.kind == "static":
            return None
        links = list(self.links)
        if self.root_deref:
            base, carry = self.root_rva, self.root_add
        else:
            if not links:
                return None
            first = links.pop(0)
            base, carry = self.root_rva + self.root_add + first.offset, first.add
        offs = []
        for ln in links:
            offs.append(carry + ln.offset)
            carry = ln.add
        offs.append(carry + self.index + (self.field_offset or 0))
        return PointerPath(self.module, base, tuple(offs))

    def to_dict(self) -> dict:
        p = self.pointer_path()
        return {"kind": self.kind, "module": self.module, "root_rva": fmt_hex(self.root_rva),
                "root_deref": self.root_deref, "root_add": self.root_add,
                "root_insn": fmt_hex(self.root_insn) if self.root_insn is not None else None,
                "links": [{"offset": fmt_hex(l.offset), "insn": fmt_hex(l.insn_rva) if l.insn_rva is not None
                           else None, "text": l.text, "add": l.add} for l in self.links],
                "index": fmt_hex(self.index),
                "field": fmt_hex(self.field_offset) if self.field_offset is not None else None,
                "field_insn": fmt_hex(self.field_insn) if self.field_insn is not None else None,
                "source": self.source, "verified": self.verified, "notes": list(self.notes),
                "pointer_path": p.text() if p else None}


@dataclass
class WizardEntry:
    """One sigs.ini entry produced (or reused) by the wizard."""
    role: str                          # "root", "link", "field", "value"
    entry: SigEntry
    expected: int                      # RVA (address) or value the entry must resolve to
    state: str = "added"               # added | reused | replaced | dry-run
    check: SigResult | None = None     # resolved against the exe on disk
    live: SigResult | None = None      # resolved against the module image in memory
    notes: list = field(default_factory=list)

    @property
    def ok(self) -> bool:
        return self.check is not None and self.check.status in (STATUS_OK, STATUS_MANUAL) \
            and self.check.result == self.expected

    def to_dict(self) -> dict:
        e = self.entry
        return {"role": self.role, "name": e.name, "group": e.group, "desc": e.desc, "kind": e.kind,
                "pattern": e.pattern, "resolve": e.resolve, "rva": fmt_hex(e.rva) if e.rva else None,
                "expected": fmt_hex(self.expected), "state": self.state,
                "status": self.check.status if self.check else None,
                "result": fmt_hex(self.check.result) if self.check else None,
                "live_status": self.live.status if self.live else None, "ok": self.ok,
                "notes": list(self.notes)}


@dataclass
class WizardResult:
    name: str
    vtype: ValueType
    address: int
    process: str
    pid: int
    module: str
    exe: str
    location: Location
    expression: str
    entries: list                      # list[WizardEntry]
    sigs_path: str | None
    written: bool
    hit: object = None                 # access.AccessHit used, if any
    notes: list = field(default_factory=list)
    cheat_file: str | None = None      # cheat file the value was added to (or would be, dry run)
    cheat_value: str | None = None     # added | replaced | unchanged | dry-run | skipped
    cheats_added: list = field(default_factory=list)   # ids of suggested cheats added

    @property
    def pointer_path(self):
        return self.location.pointer_path()

    @property
    def ok(self) -> bool:
        return all(e.ok for e in self.entries)

    def entry(self, role: str) -> WizardEntry | None:
        for e in self.entries:
            if e.role == role:
                return e
        return None

    def to_dict(self) -> dict:
        p = self.pointer_path
        return {"name": self.name, "type": self.vtype.short, "address": fmt_addr(self.address),
                "process": self.process, "pid": self.pid, "module": self.module, "exe": self.exe,
                "location": self.location.to_dict(), "expression": self.expression,
                "pointer_path": p.text() if p else None, "sigs": self.sigs_path, "written": self.written,
                "ok": self.ok, "entries": [e.to_dict() for e in self.entries],
                "hit": self.hit.to_dict() if self.hit is not None else None, "notes": list(self.notes),
                "cheat_file": self.cheat_file, "cheat_value": self.cheat_value,
                "cheats_added": list(self.cheats_added)}


# ================================================================== static backward slice
_FAMILIES: dict[str, str] = {}
VOLATILE = frozenset(("rax", "rcx", "rdx", "r8", "r9", "r10", "r11"))


def reg_family(name: str | None) -> str | None:
    """'eax' / 'al' / 'r9d' -> 'rax' / 'rax' / 'r9'; None for non-general-purpose registers."""
    if not _FAMILIES:
        for r64, rest in (("rax", "eax ax al ah"), ("rbx", "ebx bx bl bh"), ("rcx", "ecx cx cl ch"),
                          ("rdx", "edx dx dl dh"), ("rsi", "esi si sil"), ("rdi", "edi di dil"),
                          ("rbp", "ebp bp bpl"), ("rsp", "esp sp spl")):
            for n in [r64] + rest.split():
                _FAMILIES[n] = r64
        for i in range(8, 16):
            for suffix in ("", "d", "w", "b"):
                _FAMILIES["r%d%s" % (i, suffix)] = "r%d" % i
        _FAMILIES["rip"] = "rip"
    return _FAMILIES.get((name or "").lower())


@dataclass
class SliceResult:
    """Where a register's value came from, found by walking back through the code."""
    root_rva: int                 # global (RVA)
    root_deref: bool              # True: "mov reg, [rip+G]" (G holds a pointer); False: "lea reg, [rip+G]"
    root_insn: int                # RVA of that instruction
    root_add: int                 # constant added right after the root load
    links: list                   # list[Link], outermost first
    steps: list                   # [(rva, text)] instructions used, outermost first


def _cs_detail():
    import capstone
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    return md


def _boundaries(image: PEImage, rva: int) -> list[int]:
    """Instruction start RVAs of the code around 'rva' (the function from its start when known)."""
    from .sigmaker_index import index
    idx = index(image)
    b = idx.function_bounds(rva)
    if b is not None and b[1] - b[0] <= 0x40000:
        insns = idx.function_lite(*b)
    else:
        insns = idx.local_lite(rva)
    return [x.address for x in insns]


def slice_register(image: PEImage, insn_rva: int, register: str, *, max_back: int = SLICE_MAX_BACK
                   ) -> SliceResult | None:
    """Follow 'register' (as used by the instruction at insn_rva) backwards through the containing
    function until it is loaded from a global: "mov reg, [rip + G]" (a global pointer) or
    "lea reg, [rip + G]" (a global object). Understood on the way: "mov reg, [base + disp]"
    (a pointer link), "mov reg, reg2", "lea reg, [base + disp]", "add/sub reg, imm".
    Returns None when the register comes from anything else (a parameter, the stack, a call
    result, an array of pointers, ...). The walk is linear (no control flow), so callers must
    validate the result against live registers."""
    from capstone import x86 as X
    cur = reg_family(register)
    if cur is None or cur in ("rsp", "rip"):
        return None
    addrs = _boundaries(image, insn_rva)
    i = bisect.bisect_left(addrs, insn_rva)
    if i >= len(addrs) or addrs[i] != insn_rva:
        return None
    md = _cs_detail()
    links: list[Link] = []
    steps: list[tuple[int, str]] = []
    pending = 0
    walked = 0
    while i > 0 and walked < max_back:
        i -= 1
        walked += 1
        a = addrs[i]
        ins = next(md.disasm(bytes(image.img[a:a + 16]), a, 1), None)
        if ins is None:
            return None
        if ins.mnemonic in ("call", "syscall"):
            if cur in VOLATILE:
                return None
            continue
        try:
            _read, written = ins.regs_access()
        except Exception:
            return None
        if cur not in {reg_family(ins.reg_name(r)) for r in written}:
            continue
        ops = ins.operands
        m = ins.mnemonic
        text = ("%s %s" % (m, ins.op_str)).strip()
        dst_ok = len(ops) == 2 and ops[0].type == X.X86_OP_REG and reg_family(ins.reg_name(ops[0].reg)) == cur \
            and ops[0].size == 8
        if not dst_ok:
            return None
        src = ops[1]
        if m == "mov" and src.type == X.X86_OP_MEM and src.size == 8:
            mem = src.mem
            if mem.index != 0 or mem.segment != 0:
                return None
            if mem.base == X.X86_REG_RIP:
                steps.append((a, text))
                return SliceResult(a + ins.size + mem.disp, True, a, pending, links[::-1], steps[::-1])
            base = reg_family(ins.reg_name(mem.base))
            if base is None or base in ("rsp", "rip"):
                return None
            links.append(Link(mem.disp, a, text, pending))
            steps.append((a, text))
            pending = 0
            cur = base
        elif m == "lea" and src.type == X.X86_OP_MEM:
            mem = src.mem
            if mem.index != 0 or mem.segment != 0:
                return None
            if mem.base == X.X86_REG_RIP:
                steps.append((a, text))
                return SliceResult(a + ins.size + mem.disp, False, a, pending, links[::-1], steps[::-1])
            base = reg_family(ins.reg_name(mem.base))
            if base is None or base in ("rsp", "rip"):
                return None
            pending += mem.disp
            steps.append((a, text))
            cur = base
        elif m == "mov" and src.type == X.X86_OP_REG:
            nxt = reg_family(ins.reg_name(src.reg))
            if nxt is None or nxt in ("rsp", "rip"):
                return None
            steps.append((a, text))
            cur = nxt
        elif m in ("add", "sub") and src.type == X.X86_OP_IMM:
            pending += src.imm if m == "add" else -src.imm
            steps.append((a, text))
        else:
            return None
    return None


def evaluate_chain(proc: Process, module_base: int, sl: SliceResult) -> int | None:
    """Run a slice forward in the live process: the value the register had (None if unreadable)."""
    if sl.root_deref:
        p = proc.try_read_ptr(module_base + sl.root_rva)
        if not p:
            return None
        p += sl.root_add
    else:
        p = module_base + sl.root_rva + sl.root_add
    for ln in sl.links:
        q = proc.try_read_ptr(p + ln.offset)
        if not q:
            return None
        p = q + ln.add
    return p


# ================================================================== helpers
_NAME_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")


def _check_name(n: str, what: str) -> str:
    n = str(n).strip()
    if not _NAME_RE.match(n):
        raise WizardError("bad %s name %r (letters, digits and _ only)" % (what, n))
    return n


def parse_round(text: str) -> tuple[str, list[str]]:
    """A narrowing answer -> (scan op, operands).

    '12370.5' (the new value), 'increased', 'decreased', 'changed', 'unchanged',
    '+25' / '+= 25' / 'inc_by 25' (went up by 25), '-= 3' / 'dec_by 3' (went down by 3),
    'range 10 20', 'gt 5', 'lt 5'. A plain negative number is a value: use '-=' for "down by"."""
    from .scan import OP_ARGS, ScanError, normalize_op
    t = str(text).strip()
    if not t:
        raise WizardError("empty answer")
    for prefix, op in (("+=", "inc_by"), ("-=", "dec_by")):
        if t.startswith(prefix):
            rest = t[len(prefix):].strip()
            if not rest:
                raise WizardError("'%s' needs an amount" % prefix)
            return op, [rest]
    words = t.split()
    try:
        op = normalize_op(words[0])
        args = words[1:]
    except ScanError:
        if t.startswith("+") and len(words) == 1:
            return "inc_by", [t[1:]]
        op, args = "exact", words
    if op == "unknown":
        raise WizardError("'unknown' is only possible for the first scan")
    need = OP_ARGS[op]
    if len(args) != need:
        raise WizardError("'%s' needs %d value%s" % (op, need, "" if need == 1 else "s"))
    return op, args


def _types_for(text: str, wanted: list[str]) -> list[ValueType]:
    """Value types worth trying for the typed number (ints only if it is integral and fits)."""
    out = []
    for n in wanted:
        vt = ValueType.parse_name(n)
        try:
            vt.parse(text)
        except (ValueError, ParadoxError):
            continue
        if vt not in out:
            out.append(vt)
    try:
        v = int(str(text).strip(), 0)
        if not (-2 ** 31 <= v < 2 ** 32) and ValueType.I64 not in out:
            out.append(ValueType.I64)
    except ValueError:
        pass
    return out


def _rank_hit(h, module: str) -> tuple:
    """Sort key for access hits: usable struct offset first, then exact, write, frequency."""
    same = bool(h.module) and h.module.lower() == module.lower()
    score = 0
    if same:
        score += 16
    if h.struct_offset is not None or h.rip_relative:
        score += 8
    if h.offset_exact or h.rip_relative:
        score += 4
    if h.struct_offset:
        score += 2
    if h.access == "write":
        score += 1
    return (-score, -h.count, h.first_seen)


# ================================================================== the wizard
class FindWizard:
    """One run of the guided find. Use run_wizard() unless you need the pieces."""

    def __init__(self, io: Prompter, profile=None):
        self.io = io
        self.profile = profile
        self.proc: Process | None = None
        self.sessions: dict = {}                  # ValueType -> ScanSession
        self.work = os.path.join(WORK_DIR, "find", uuid.uuid4().hex[:12])
        self.notes: list[str] = []

    # -------------------------------------------------------------- small helpers
    def _cfg(self, section: str, key: str, default=None):
        a = self.io.answers.get(section)
        if isinstance(a, dict) and a.get(key) is not None:
            return a[key]
        if self.profile is not None:
            v = self.profile.setting(section, key)
            if v is not None:
                return v
        return default

    def note(self, text: str) -> None:
        self.notes.append(text)
        self.io.say("  note: " + text)

    # -------------------------------------------------------------- step 1
    def step_process(self) -> None:
        io, prof = self.io, self.profile
        io.step(1, STEPS[0])
        if prof is not None:
            io.say("  profile: %s (%s)" % (prof.display, prof.path))
        default = (prof.process if prof else None) or os.environ.get("PARADOX_RE_PROCESS")
        spec = io.ask("process", "Game process (name or pid)", default)
        self.proc = Process.open(spec if isinstance(spec, int) else str(spec))
        p = self.proc
        mname = io.answers.get("module") or (prof.module if prof else None) or p.main_module.name
        mod = p.module(mname)
        if mod is None:
            raise WizardError("module %s is not loaded in %s" % (mname, p.name))
        self.module = mod
        exe = io.answers.get("exe")
        if not exe and prof is not None and prof.exe and os.path.isfile(prof.exe) and \
                os.path.basename(prof.exe).lower() == mod.name.lower():
            exe = prof.exe
        self.exe = os.path.abspath(exe or mod.path)
        if not os.path.isfile(self.exe):
            raise WizardError("executable not found on disk: %s" % self.exe)
        self.image = PEImage.from_file(self.exe)
        try:
            self.live_image = PEImage.from_process(p, mod)
        except ParadoxError as e:
            self.live_image = None
            self.note("cannot read the module image from memory (%s)" % e)
        if self.live_image is not None and self.live_image.timestamp != self.image.timestamp:
            self.note("the exe on disk (timestamp %08X) is not the running build (%08X); signatures "
                      "are verified against the file" % (self.image.timestamp, self.live_image.timestamp))
        io.say(format_table(["PROCESS", "PID", "MODULE", "BASE", "EXE ON DISK"],
                            [(p.name, p.pid, mod.name, fmt_addr(mod.base), self.exe)], "lrlll", indent=2))

    # -------------------------------------------------------------- step 2
    def step_first_scan(self) -> None:
        from . import scan
        io = self.io
        io.step(2, STEPS[1])
        self.name = _check_name(io.ask("name", "Name of the value (e.g. treasury)"), "value")
        tname = str(io.ask("type", "Value type: i8 u8 i16 u16 i32 u32 i64 u64 f32 f64, or auto if unsure",
                           "auto")).strip().lower()
        text = str(io.ask("value", "Current value exactly as the game shows it (? if not shown)")).strip()
        self.tolerance = io.answers.get("tolerance")
        if tname in ("auto", "?", ""):
            if text == "?":
                raise WizardError("an unknown starting value needs an explicit type")
            wanted = io.answers.get("types") or (self.profile.setting("scan", "types") if self.profile else None) \
                or list(DEFAULT_TYPES)
            types = _types_for(text, list(wanted))
            if not types:
                raise WizardError("%r is not a number any of %s can hold" % (text, ", ".join(wanted)))
        else:
            types = [ValueType.parse_name(tname)]
        op, args = ("unknown", []) if text == "?" else ("exact", [text])
        ensure_dir(self.work)
        rows = []
        for vt in types:
            t0 = time.perf_counter()
            try:
                s = scan.first_scan(self.proc, vt, op, *args, tolerance=self.tolerance,
                                    session_dir=os.path.join(self.work, vt.short))
            except (ValueError, scan.ScanError) as e:
                if len(types) == 1:
                    raise WizardError(str(e)) from None
                continue
            rows.append((vt.short, s.count, "%.2f s" % (time.perf_counter() - t0)))
            if s.count or s.mode == "snapshot":
                self.sessions[vt] = s
            else:
                s.delete()
        io.table(["TYPE", "RESULTS", "TIME"], rows, "lrr")
        if not self.sessions:
            raise WizardError("%s was not found in writable memory as %s. Check the number (some games "
                              "show rounded values: try the type f32/f64), or start with '?'."
                              % (text, "/".join(v.short for v in types)))

    # -------------------------------------------------------------- step 3
    def _total(self) -> int:
        return sum(s.count for s in self.sessions.values())

    def _show_counts(self) -> None:
        rows = [(vt.short, s.count if s.mode != "snapshot" else "(snapshot)") for vt, s in self.sessions.items()]
        self.io.table(["TYPE", "RESULTS"], rows, "lr")

    def _show_candidates(self, limit: int = 10) -> None:
        rows = []
        for vt, s in self.sessions.items():
            if s.mode == "snapshot":
                continue
            for addr, prev, cur in s.current_values(self.proc, limit):
                rows.append((vt.short, fmt_addr(addr), self.proc.symbolize(addr) if self.proc.module_at(addr) else "",
                             "?" if cur is None else vt.format(cur)))
        if rows:
            self.io.table(["TYPE", "ADDRESS", "SYMBOL", "CURRENT"], rows, "lllr")

    def _apply_round(self, op: str, args: list[str]) -> None:
        from . import scan
        before = {vt: s.count for vt, s in self.sessions.items()}
        for vt, s in list(self.sessions.items()):
            try:
                scan.next_scan(self.proc, s, op, *args)
            except (ValueError, scan.ScanError) as e:
                if len(self.sessions) == 1:
                    raise WizardError(str(e)) from None
                s.delete()
                del self.sessions[vt]
                continue
        empty = [vt for vt, s in self.sessions.items() if s.count == 0 and s.mode != "snapshot"]
        if len(empty) == len(self.sessions):
            for s in self.sessions.values():
                s.undo()
            raise _NoneLeft(before)
        for vt in empty:
            self.sessions.pop(vt).delete()

    def step_narrow(self) -> None:
        io = self.io
        io.step(3, STEPS[2])
        limit = int(io.answers.get("max_candidates") or DEFAULT_MAX_CANDIDATES)
        n = 0
        while self._total() > limit or any(s.mode == "snapshot" for s in self.sessions.values()):
            n += 1
            msg = ("  Round %d: %d candidates. Change the value in the game (spend, build, end a turn), "
                   "then type the new value, or how it changed." % (n, self._total()))
            if io.interactive and not io.has("rounds"):
                io.action("change", msg, round=n, candidates=self._total())
                text = io.ask("_round", "New value (or increased, decreased, changed, unchanged, +N, -=N; "
                              "list, undo, done)")
                low = text.strip().lower()
                if low == "list":
                    self._show_candidates()
                    n -= 1
                    continue
                if low == "undo":
                    for s in self.sessions.values():
                        if s.can_undo:
                            s.undo()
                    self._show_counts()
                    n -= 1
                    continue
                if low in ("done", "stop"):
                    break
            else:
                item = io.next_round()
                if item is None:
                    break
                if isinstance(item, dict):
                    text = str(item.get("op", "exact")) + "".join(" %s" % v for v in
                                                                 ([item["value"]] if "value" in item else [])
                                                                 + list(item.get("values", [])))
                    delay = float(item.get("delay", 0) or 0)
                else:
                    text, delay = str(item), 0.0
                io.action("change", msg, round=n, candidates=self._total(), answer=text)
                if delay:
                    time.sleep(delay)
                io.say("  > %s" % text)
            try:
                op, args = parse_round(text)
            except WizardError as e:
                if not io.interactive:
                    raise
                io.say("  %s" % e)
                n -= 1
                continue
            try:
                self._apply_round(op, args)
            except _NoneLeft:
                if not io.interactive or io.has("rounds"):
                    raise WizardError("no candidate matches '%s' (round %d); the value was not found"
                                      % (text, n)) from None
                io.say("  Nothing matches that; the round was undone. Check the number and try again.")
                n -= 1
                continue
            self._show_counts()
        if len(self.sessions) > 1:
            order = sorted(self.sessions.items(), key=lambda kv: (kv[1].count, kv[0].size))
            names = ", ".join(vt.short for vt, _ in order)
            pick = io.ask("type_pick", "Several types still match (%s); which one" % names, order[0][0].short)
            vt = ValueType.parse_name(str(pick))
            if vt not in self.sessions:
                raise WizardError("type %s has no candidates" % vt.short)
            for other in [v for v in self.sessions if v != vt]:
                self.sessions.pop(other).delete()
        self.vtype, self.session = next(iter(self.sessions.items()))
        if self.session.mode == "snapshot":
            raise WizardError("narrow the unknown-value scan with at least one round")
        # likely game data first: heap and the game module before other modules' data (CRT, OS)
        main = self.module

        def plausibility(a: int) -> int:
            m = self.proc.module_at(a)
            return 0 if m is None or m.base == main.base else 1
        self.candidates = sorted(self.session.addresses(200), key=plausibility)[:50]
        io.say("  %d candidate%s of type %s:" % (self.session.count, "" if self.session.count == 1 else "s",
                                                 self.vtype.short))
        self._show_candidates(10)

    # -------------------------------------------------------------- step 4
    def step_confirm(self) -> int:
        io, vt = self.io, self.vtype
        io.step(4, STEPS[3])
        conf = io.answers.get("confirm", None if io.interactive else False)
        cands = list(self.candidates)
        if conf is False or (conf is None and not io.yes(None, "Write a test value to make sure?", True)):
            limit = int(io.answers.get("max_candidates") or DEFAULT_MAX_CANDIDATES)
            if not io.interactive and len(cands) > limit and "pick" not in io.answers:
                # Scripted run that ran out of rounds: guessing #0 would build signatures for an
                # arbitrary address (and report them as verified).
                raise WizardError("%d candidates are left after the last round (max_candidates %d) and "
                                  "confirm is off; add rounds, enable confirm, or choose one with 'pick'"
                                  % (self.session.count, limit))
            pick = int(io.answers.get("pick", 0) or 0)
            if pick >= len(cands):
                raise WizardError("pick %d is out of range (%d candidates)" % (pick, len(cands)))
            if len(cands) > 1:
                self.note("%d candidates left; using #%d without a test write" % (len(cands), pick))
            io.say("  using %s" % fmt_addr(cands[pick]))
            return cands[pick]
        conf = conf if isinstance(conf, dict) else {}
        with Process(self.proc.pid, write=True) as pw:
            for k, addr in enumerate(cands[:10]):
                cur = pw.try_read_value(addr, vt)
                if cur is None:
                    continue
                default = conf.get("value")
                if default is None:
                    default = vt.format(vt.wrap(cur + 100) if vt.is_int else cur + 100.0)
                text = str(io.ask("_test_value", "Test value to write to %s (now %s)" % (fmt_addr(addr), vt.format(cur)),
                                  default)) if io.interactive and conf.get("value") is None else str(default)
                test = vt.parse(text)
                pw.write_value(addr, vt, test)
                decided = False
                try:
                    res = io.action("confirm", "  Wrote %s to %s. Look at the game: does it show %s now?"
                                    % (vt.format(test), fmt_addr(addr), vt.format(test)),
                                    address=addr, value=text, candidate=k)
                    if res is None:
                        if io.interactive and conf.get("accept") is None:
                            res = io.yes(None, "Does the game show %s?" % vt.format(test), False)
                        else:
                            res = _truthy(conf.get("accept", True))
                    restore = conf.get("restore")
                    if restore is None:
                        restore = io.yes(None, "Restore the original value %s?" % vt.format(cur), True) \
                            if io.interactive else True
                    decided = True
                finally:
                    if not decided:
                        # Ctrl+C or an error at the prompt: never leave the test value in the game.
                        try:
                            pw.write_value(addr, vt, cur)
                        except ParadoxError:
                            pass
                if _truthy(restore):
                    pw.write_value(addr, vt, cur)
                if res:
                    io.say("  confirmed: %s" % fmt_addr(addr))
                    return addr
                io.say("  not this one")
        raise WizardError("no candidate was confirmed; start again with a fresh scan")

    # -------------------------------------------------------------- step 5
    def _trace(self, address: int, size: int, mode: str, duration: float, max_hits: int, purpose: str,
               message: str):
        from .access import trace_accesses
        self.io.action("use", message, wait="Press Enter to start tracing, then act in the game.",
                       address=address, size=size, mode=mode, purpose=purpose, duration=duration)
        try:
            tr = trace_accesses(self.proc, address, size, mode, duration, max_hits, stop_on_interrupt=True)
        finally:
            self.io.action("used", "", address=address, purpose=purpose)
        return tr

    def step_code(self, address: int) -> list:
        io, vt = self.io, self.vtype
        io.step(5, STEPS[4])
        mode = str(self._cfg("trace", "mode", "write"))
        duration = float(self._cfg("trace", "duration", DEFAULT_TRACE_SECONDS))
        max_hits = int(self._cfg("trace", "max_hits", DEFAULT_TRACE_HITS))
        retry = _truthy(self._cfg("trace", "retry_access", True))
        hits = []
        while True:
            verb = "changes" if mode == "write" else "uses (reads or changes)"
            msg = ("  Tracing %s for up to %.0f s: make the game do something that %s the value "
                   "(for example unpause, end a turn, spend money)." % (fmt_addr(address), duration, verb))
            tr = self._trace(address, vt.size, mode, duration, max_hits, "value", msg)
            hits = sorted(tr.hits, key=lambda h: _rank_hit(h, self.module.name))
            io.say("  %d hit%s, %d instruction%s (%s)" % (tr.total_hits, "" if tr.total_hits == 1 else "s",
                                                         len(hits), "" if len(hits) == 1 else "s", tr.reason))
            if hits:
                rows = [(i + 1, h.count, h.access, h.symbol, h.text, h.offset_text())
                        for i, h in enumerate(hits[:10])]
                io.table(["#", "COUNT", "ACCESS", "ADDRESS", "INSTRUCTION", "OFFSET"], rows, "rrllll")
            usable = [h for h in hits if h.rva is not None and h.module
                      and h.module.lower() == self.module.name.lower()]
            if usable:
                eas = [h.effective_address for h in usable if h.effective_address is not None
                       and not h.rip_relative and h.offset_exact]
                if eas and address not in eas:
                    # The code accesses memory overlapping the candidate but starting elsewhere: the
                    # candidate is most likely not the value (wrong type, size or alignment).
                    self.note("no instruction accesses exactly %s (the closest access starts at %s); the "
                              "candidate is probably not the value: check its type or confirm it with a "
                              "test write" % (fmt_addr(address), fmt_addr(min(eas, key=lambda a: abs(a - address)))))
                return usable
            if mode == "write" and (retry if not io.interactive else
                                    io.yes(None, "No code in %s wrote it. Trace reads as well?" % self.module.name, True)):
                mode = "access"
                continue
            if io.interactive and io.yes(None, "Nothing usable was found. Try again?", True):
                continue
            self.note("no instruction in %s accessed the value; the struct offset is unknown" % self.module.name)
            return []

    # -------------------------------------------------------------- step 6
    def step_object(self, address: int, hits: list) -> tuple[Location, object]:
        io = self.io
        io.step(6, STEPS[5])
        mod = self.module
        # (a) the value itself is static data of the module
        if mod.contains(address):
            rva = address - mod.base
            loc = Location("static", mod.name, rva, root_deref=False, source="static", verified=True)
            hit = next((h for h in hits if h.rip_relative), hits[0] if hits else None)
            if hit is not None and hit.rip_relative:
                loc.root_insn = hit.rva
            io.say("  The value is a global variable: %s+%s" % (mod.name, fmt_hex(rva)))
            return loc, hit
        method = str(io.answers.get("method", "auto")).lower()
        if method not in ("auto", "code", "pointers"):
            raise WizardError("method must be auto, code or pointers")
        # (b) from the code: where does the base register come from?
        for h in (hits if method != "pointers" else []):
            if h.rip_relative or not h.base_reg or h.struct_offset is None:
                continue
            sl = slice_register(self.image, h.rva, h.base_reg)
            if sl is None:
                continue
            base_now = evaluate_chain(self.proc, mod.base, sl)
            if base_now is None:
                continue
            reg_val = h.regs.get(reg_family(h.base_reg) or "")
            index = address - base_now - h.struct_offset
            if h.offset_exact and reg_val is not None:
                good = reg_val == base_now and 0 <= index < MAX_INDEX
            else:
                good = 0 <= index < MAX_INDEX
            if not good:
                continue
            loc = Location("chain", mod.name, sl.root_rva, sl.root_deref, sl.root_add, sl.root_insn,
                           list(sl.links), index, h.struct_offset, h.rva, h.text, "code",
                           verified=bool(h.offset_exact and reg_val is not None))
            io.say("  The instruction %s uses %s; walking back through the function:" % (h.symbol, h.base_reg))
            for a, t in sl.steps:
                io.say("    %s  %s" % (fmt_hex(a), t))
            io.say("    %s  %s   <- the access" % (fmt_hex(h.rva), h.text))
            self._say_location(loc)
            return loc, h
        if method == "code":
            raise WizardError("the code does not show where the object comes from (method 'code')")
        # (c) pointer scan, filtered by the live base register
        return self._pointer_fallback(address, hits)

    def _say_location(self, loc: Location) -> None:
        p = loc.pointer_path()
        self.io.say("  pointer path: %s%s" % (p.text() if p else "-", "" if loc.verified else "  (unverified)"))
        if loc.field_offset is not None:
            self.io.say("  field offset: %s, element offset in this run: %s"
                        % (fmt_hex(loc.field_offset), fmt_hex(loc.index)))

    def _pointer_fallback(self, address: int, hits: list) -> tuple[Location, object]:
        from .pointers import save_paths, search_paths
        io, mod = self.io, self.module
        hit = hits[0] if hits else None
        field_off = hit.struct_offset if hit is not None and hit.struct_offset is not None else None
        base_val = None
        if hit is not None and hit.offset_exact and hit.base_reg:
            base_val = hit.regs.get(reg_family(hit.base_reg) or "")
        if base_val is None and field_off is not None:
            base_val = address - field_off
        max_depth = int(self._cfg("pointers", "max_depth", 5))
        max_off = parse_int(str(self._cfg("pointers", "max_offset", 0x2000)))
        if base_val is not None and 0 <= address - base_val < (1 << 20):
            max_off = max(max_off, (address - base_val + 0x10) & ~7)
        io.say("  The code does not show a global; searching pointer paths from %s (depth %d, offsets "
               "up to %s) ..." % (mod.name, max_depth, fmt_hex(max_off)))
        res = search_paths(self.proc, address, max_depth=max_depth, max_offset=max_off, modules=[mod.name],
                           limit=2000)
        paths = res.paths
        if not paths:
            raise WizardError("no pointer path from %s leads to %s" % (mod.name, fmt_addr(address)))
        chosen = paths
        if base_val is not None:
            keep = []
            for pth in paths:
                steps, final = pth.trace(self.proc)
                if final == address and steps and steps[-1][1] == base_val:
                    keep.append(pth)
            if keep:
                chosen = keep
            else:
                self.note("no pointer path ends at the base register value %s" % fmt_addr(base_val))
        best = chosen[0]
        ensure_dir(SESSIONS_DIR)
        pfile = os.path.join(SESSIONS_DIR, "find-%s.ptrs.json" % self.name)
        save_paths(pfile, chosen[:500], {"address": fmt_addr(address), "type": self.vtype.short,
                                         "process": self.proc.name, "name": self.name})
        io.say("  %d paths%s; best: %s" % (len(paths), " (%d match the code)" % len(chosen)
                                           if chosen is not paths else "", best.text()))
        self.note("pointer path from a single run: restart the game and check it with "
                  "'paradox-re ptr rescan -p %s %s -v <value>'" % (self.proc.name, pfile))
        last = best.offsets[-1]
        fld = field_off if field_off is not None and 0 <= field_off <= last else None
        index = last - fld if fld is not None else 0
        links = [Link(o) for o in best.offsets[:-1]]
        loc = Location("chain", mod.name, best.base_rva, True, 0, None, links, index, fld,
                       hit.rva if (hit is not None and fld is not None) else None,
                       hit.text if hit is not None else "", "pointer scan", verified=False)
        if fld is None:
            loc.field_offset, loc.index = last, 0
            loc.notes.append("field offset unknown (no code found); the whole last offset is used")
        if _truthy(self.io.answers.get("trace_links", True)) and links:
            self._trace_links(best, loc)
        self._say_location(loc)
        return loc, hit

    def _trace_links(self, path, loc: Location) -> None:
        """Find the code that reads each pointer link (for signatures instead of literals)."""
        steps, _final = path.trace(self.proc)
        for k, ln in enumerate(loc.links):
            if ln.offset == 0 or k + 1 >= len(steps):
                continue
            slot = steps[k + 1][0]
            tr = self._trace(slot, 8, "access", float(self._cfg("trace", "link_duration", LINK_TRACE_SECONDS)),
                             LINK_TRACE_HITS, "link",
                             "  Looking for the code that reads pointer link %d (+%s) ..." % (k + 1, fmt_hex(ln.offset)))
            for h in sorted(tr.hits, key=lambda h: _rank_hit(h, self.module.name)):
                if h.module and h.module.lower() == self.module.name.lower() and h.struct_offset == ln.offset \
                        and h.offset_exact:
                    ln.insn_rva, ln.text = h.rva, h.text
                    self.io.say("    link %d: %s  %s" % (k + 1, h.symbol, h.text))
                    break
            else:
                self.io.say("    link %d: no code found (a literal offset will be written)" % (k + 1))

    # -------------------------------------------------------------- step 7
    def _names(self, loc: Location) -> dict:
        io = self.io
        names = dict(io.answers.get("names") or {})
        if loc.kind == "static":
            d = names.get("root") or self.name
            if io.interactive and not names.get("root"):
                d = io.ask("_root_name", "Entry name for the global", d)
            return {"root": _check_name(d, "entry")}
        obj = _check_name(str(io.ask("object", "Name of the object that holds the value (e.g. country)", "obj")),
                          "object")
        out = {}
        root_default = "g_%s" % obj if loc.root_deref else "%s_object" % obj
        out["root"] = _check_name(names.get("root") or
                                  (io.ask("_root_name", "Entry name for the global pointer", root_default)
                                   if io.interactive else root_default), "entry")
        link_names = list(names.get("links") or [])
        out["links"] = []
        for k, ln in enumerate(loc.links):
            d = link_names[k] if k < len(link_names) else "%s_link%d" % (obj, k + 1)
            if io.interactive and k >= len(link_names) and ln.offset != 0:
                d = io.ask("_link%d" % k, "Entry name for pointer link %d (+%s)" % (k + 1, fmt_hex(ln.offset)), d)
            out["links"].append(_check_name(d, "entry"))
        fd = names.get("field") or "%s_off_%s" % (obj, self.name)
        if io.interactive and not names.get("field"):
            fd = io.ask("_field_name", "Entry name for the field offset", fd)
        out["field"] = _check_name(fd, "entry")
        return out

    def _verify(self, e: SigEntry, image: PEImage | None) -> SigResult | None:
        if image is None:
            return None
        return resolve_entry(e, image)

    def _sig_value(self, rva: int | None, expected: int, name: str, desc: str, notes: list) -> SigEntry:
        """kind=value entry reading 'expected' from the instruction at rva; literal if impossible."""
        from .sigmaker import SigMakerError, default_desc, make_signature
        group = self.group
        if rva is not None:
            for want in ("disp", "value"):
                try:
                    c = make_signature(self.image, rva, want=want, max_len=int(self.io.answers.get("max_len", 64)))
                except SigMakerError as e:
                    notes.append("signature at %s: %s" % (fmt_hex(rva), e))
                    continue
                if c.kind == "value" and c.result == expected:
                    return c.to_entry(name, group, default_desc(c, self.image, desc, self.build), self.required)
            notes.append("the instruction at %s does not encode %s" % (fmt_hex(rva), fmt_hex(expected)))
        notes.append("literal offset (no signature): re-check it after game updates")
        return SigEntry(name, group=group, desc="%s [literal %s]" % (desc, fmt_hex(expected)), kind="value",
                        required=self.required, rva=expected)

    def _sig_address(self, target_rva: int, insn_rva: int | None, name: str, desc: str, notes: list) -> SigEntry:
        from .sigmaker import SigMakerError, default_desc, make_for_address, make_signature
        cands = []
        max_len = int(self.io.answers.get("max_len", 64))
        if insn_rva is not None:
            try:
                c = make_signature(self.image, insn_rva, want="address", max_len=max_len)
                if c.kind == "address" and c.result == target_rva:
                    cands.append(c)
            except SigMakerError:
                pass
        cands += make_for_address(self.image, target_rva, limit=5, max_len=max_len)
        if not cands:
            cands = make_for_address(self.image, target_rva, limit=5, max_len=max_len, max_delta=0x1000)
        cands = [c for c in cands if c.result == target_rva]
        if cands:
            cands.sort(key=lambda c: (c.length, -c.fixed))
            c = cands[0]
            return c.to_entry(name, self.group, default_desc(c, self.image, desc, self.build), self.required)
        notes.append("no code reference makes a unique signature; manual RVA (breaks after game updates)")
        return SigEntry(name, group=self.group, desc="%s [manual RVA %s]" % (desc, fmt_hex(target_rva)),
                        kind="address", required=self.required, rva=target_rva)

    def step_signatures(self, address: int, loc: Location, hit) -> WizardResult:
        io = self.io
        io.step(7, STEPS[6])
        prof = self.profile
        self.group = str(io.answers.get("group") or (prof.group if prof and prof.group else "") or "Wizard")
        self.build = io.answers.get("build") or (prof.build if prof else None)
        self.required = _truthy(io.answers.get("required", False))
        names = self._names(loc)
        vdesc = "%s (%s)" % (self.name, self.vtype.short)
        planned: list[WizardEntry] = []
        if loc.kind == "static":
            notes: list = []
            e = self._sig_address(loc.root_rva, loc.root_insn, names["root"], "%s global" % vdesc, notes)
            planned.append(WizardEntry("value", e, loc.root_rva, notes=notes))
        else:
            notes = []
            what = "global pointer" if loc.root_deref else "global object"
            e = self._sig_address(loc.root_rva, loc.root_insn, names["root"], "%s to %s" % (what, vdesc), notes)
            planned.append(WizardEntry("root", e, loc.root_rva, notes=notes))
            for k, ln in enumerate(loc.links):
                if ln.offset == 0:
                    continue
                notes = []
                e = self._sig_value(ln.insn_rva, ln.offset, names["links"][k],
                                    "pointer link %d on the way to %s" % (k + 1, vdesc), notes)
                planned.append(WizardEntry("link", e, ln.offset, notes=notes))
            if loc.field_offset:
                notes = []
                e = self._sig_value(loc.field_insn, loc.field_offset, names["field"], "offset of %s" % vdesc,
                                    notes)
                planned.append(WizardEntry("field", e, loc.field_offset, notes=notes))
        # file to write
        default_sigs = prof.sigs if prof and prof.sigs else None
        sigs_path = io.ask("sigs", "sigs.ini to add the entries to", default_sigs)
        sigs_path = os.path.abspath(str(sigs_path))
        if os.path.isfile(sigs_path):
            sf = SigsFile.load(sigs_path)
        else:
            if io.interactive and not io.yes(None, "%s does not exist. Create it?" % sigs_path, True):
                raise WizardError("no signature file")
            sf = SigsFile.create()
        replace = _truthy(io.answers.get("replace", False))
        dry = _truthy(io.answers.get("dry_run", False))
        # reuse identical entries, refuse conflicting names
        for we in planned:
            e = we.entry
            if we.role in ("root", "value"):
                for old in sf.entries:
                    if old.kind == "address" and old.name.lower() != e.name.lower():
                        r = resolve_entry(old, self.image)
                        if r.status == STATUS_OK and r.result == we.expected:
                            we.notes.append("the file already has [%s] for this global" % old.name)
                            we.entry, we.state = old, "reused"
                            break
                if we.state == "reused":
                    continue
            old = sf.get(e.name)
            if old is None:
                continue
            r = resolve_entry(old, self.image)
            if r.ok and r.result == we.expected and old.kind == e.kind:
                we.entry, we.state = old, "reused"
                continue
            if replace or (io.interactive and io.yes(None, "[%s] exists with a different result. Replace it?"
                                                       % e.name, False)):
                we.state = "replaced"
            else:
                raise WizardError("%s already has [%s] resolving elsewhere; choose another name or "
                                  "set replace" % (sigs_path, e.name))
        # verify
        for we in planned:
            we.check = self._verify(we.entry, self.image)
            we.live = self._verify(we.entry, self.live_image)
        bad = [we for we in planned if not we.ok]
        rows = []
        for we in planned:
            c = we.check
            res = ""
            if c is not None and c.status in (STATUS_OK, STATUS_MANUAL):
                res = fmt_hex(c.result)
            rows.append((we.role, we.entry.name, we.entry.kind, we.entry.resolve or "-", c.status if c else "-",
                         res, fmt_hex(we.expected), we.live.status if we.live else "-",
                         "ok" if we.ok else "FAILED", we.state))
        io.table(["ROLE", "NAME", "KIND", "RESOLVE", "EXE", "RESULT", "EXPECTED", "MEMORY", "CHECK", "STATE"],
                 rows, "llllllrlll")
        for we in planned:
            for n in we.notes:
                io.say("  %s: %s" % (we.entry.name, n))
        if bad:
            raise WizardError("verification failed for %s; nothing was written"
                              % ", ".join(we.entry.name for we in bad))
        expression = self._expression(loc, planned)
        # write
        new = [we for we in planned if we.state in ("added", "replaced")]
        written = False
        if new and not dry:
            first = None
            for we in new:
                sf.add(we.entry, replace=(we.state == "replaced"))
                if first is None and we.state == "added":
                    first = we.entry.name
            if first is not None:
                sf.insert_comment(first, self._comment(address, loc, hit, expression))
            sf.save(sigs_path)
            written = True
        elif dry:
            for we in new:
                we.state = "dry-run"
        io.say()
        io.say("  %s = %s" % (vdesc, expression))
        p = loc.pointer_path()
        if p is not None:
            io.say("  pointer path (this run): %s" % p.text())
        if written:
            io.say("  %d entr%s written to %s" % (len(new), "y" if len(new) == 1 else "ies", sigs_path))
        elif dry:
            io.say("  dry run: nothing written")
        else:
            io.say("  every entry already existed in %s" % sigs_path)
        from .sigmaker import render_entry
        for we in new:
            io.say()
            for line in render_entry(we.entry).splitlines():
                io.say("  " + line)
        return WizardResult(self.name, self.vtype, address, self.proc.name, self.proc.pid, self.module.name,
                            self.exe, loc, expression, planned, sigs_path, written, hit, list(self.notes))

    def _expression(self, loc: Location, planned: list) -> str:
        by_role: dict = {}
        for we in planned:
            by_role.setdefault(we.role, []).append(we.entry.name)
        if loc.kind == "static":
            return by_role["value"][0]
        expr = by_role["root"][0]
        expr = "[%s]" % expr if loc.root_deref else expr
        if loc.root_add:
            expr += " %s %s" % ("+" if loc.root_add > 0 else "-", fmt_hex(abs(loc.root_add)))
        link_names = iter(by_role.get("link", []))
        for ln in loc.links:
            expr = "[%s + %s]" % (expr, next(link_names)) if ln.offset else "[%s]" % expr
            if ln.add:
                expr += " %s %s" % ("+" if ln.add > 0 else "-", fmt_hex(abs(ln.add)))
        if loc.index:
            expr += " + %s" % fmt_hex(loc.index)
        if loc.field_offset:
            expr += " + %s" % by_role["field"][0]
        return expr

    def _comment(self, address: int, loc: Location, hit, expression: str) -> list[str]:
        p = loc.pointer_path()
        lines = ["%s (%s) - added by paradox-re find, %s" % (self.name, self.vtype.short, time.strftime("%Y-%m-%d")),
                 "  address = %s" % expression]
        if loc.index:
            lines.append("  %s = element offset in this run (array index * element size, or 0)" % fmt_hex(loc.index))
        if p is not None:
            lines.append("  pointer path: %s (%s)" % (p.text(), loc.source))
        if hit is not None:
            lines.append("  %s by: %s  %s" % ("written" if hit.access == "write" else "accessed", hit.symbol, hit.text))
        return lines

    # -------------------------------------------------------------- cheat file
    def _cheat_mode(self):
        """True (apply suggestions), False (leave the cheat file alone), "suggest" or None (ask)."""
        m = self.io.answers.get("cheats")
        if m is None:
            return None
        if isinstance(m, str):
            low = m.strip().lower()
            if low == "suggest":
                return "suggest"
            if low in ("ask", ""):
                return None
            return _truthy(low)
        return bool(m)

    def _cheat_path(self, result: WizardResult) -> tuple[str | None, bool]:
        """(cheat file, explicitly configured). The fallback (trainer.json next to the sigs.ini) is
        used only when that file exists."""
        prof = self.profile
        explicit = self.io.answers.get("cheat_file") or (prof.cheats if prof is not None and
                                                         getattr(prof, "cheats", None) else None)
        if explicit:
            return os.path.abspath(str(explicit)), True
        if result.sigs_path:
            cand = os.path.join(os.path.dirname(result.sigs_path), "trainer.json")
            if os.path.isfile(cand):
                return cand, False
        return None, False

    def step_cheats(self, result: WizardResult) -> None:
        """Add the found value to the cheat file and offer the suggested cheats."""
        from . import cheatfile as cfm
        io = self.io
        mode = self._cheat_mode()
        if mode is False:
            return
        path, _explicit = self._cheat_path(result)
        if path is None or not result.ok:
            return
        dry = _truthy(io.answers.get("dry_run", False))
        io.say()
        io.say("  Cheat file: %s" % path)
        result.cheat_file = path
        try:
            if os.path.isfile(path):
                cf = cfm.CheatFile.load(path)
            else:
                prof = self.profile
                gid = cfm.game_id_from(prof.name if prof is not None else os.path.splitext(self.proc.name)[0])
                name = (prof.title if prof is not None and prof.title else None) or cfm.humanize(gid.replace("-", "_"))
                doc = cfm.new_document(game_id=gid, name=name, process=self.proc.name, module=self.module.name,
                                       sigs_rel=cfm._rel(result.sigs_path, os.path.dirname(path)),
                                       builds=[cfm.exe_build(self.exe, self.build)])
                cf = cfm.CheatFile(path, doc)
                io.say("  (a new cheat file for %s)" % name)
            values = cf.values
        except ParadoxError as e:
            self.note("cheat file not updated: %s" % e)
            result.cheat_value = "skipped"
            return
        if cf.sigs_path is None or os.path.normcase(cf.sigs_path) != os.path.normcase(result.sigs_path):
            self.note("the cheat file uses the signatures in %s, but the entries are in %s; the value was "
                      "not added" % (cf.sigs_path, result.sigs_path))
            result.cheat_value = "skipped"
            return
        p = result.pointer_path
        found = {"by": "paradox-re find", "path": p.text() if p is not None else result.expression,
                 "date": time.strftime("%Y-%m-%d")}
        old = values.get(self.name)
        replace = _truthy(io.answers.get("replace", False))
        if isinstance(old, dict) and old.get("address") != result.expression and not replace and io.interactive:
            replace = io.yes(None, "The cheat file has %s = %s. Replace it?" % (self.name, old.get("address")), False)
        try:
            state = cf.set_value(self.name, self.vtype.short, result.expression, extra={"x_found": found},
                                 replace=replace)
        except ParadoxError as e:
            self.note("value not added to the cheat file: %s" % e)
            result.cheat_value = "skipped"
            return
        io.say("  value %s (%s) = %s: %s" % (self.name, self.vtype.short, result.expression,
                                           "already there" if state == "unchanged" else state))
        current = self.proc.try_read_value(result.address, self.vtype) if self.proc is not None else None
        sug = cfm.suggest(self.name, self.vtype.short, current=current)
        rows = [(c["id"], c["name"], c["control"] + "/" + c["action"], cfm.cheat_details(c),
                 "exists" if cf.cheat(c["id"]) is not None else "new") for c in sug]
        io.say("  Suggested cheats:")
        io.table(["ID", "NAME", "CONTROL", "DETAILS", "STATE"], rows, "lllll")
        if mode is None and io.interactive:
            apply = io.yes(None, "Add the suggested cheats to the cheat file?", True)
        else:
            apply = mode is True
        added = []
        if apply:
            added, _skipped = cfm.apply_suggestions(cf, sug)
        if dry:
            result.cheat_value = "dry-run"
            io.say("  dry run: the cheat file was not changed%s" % (
                " (%d cheats would be added)" % len(added) if added else ""))
            return
        result.cheat_value = state
        result.cheats_added = added
        if state != "unchanged" or added or not os.path.isfile(path):
            cf.touch()
            cf.save()
            io.say("  %s%s" % ("%d cheat%s added; " % (len(added), "" if len(added) == 1 else "s") if added else "",
                               "saved %s" % path))
        if not apply:
            io.say("  add them later with: paradox-re cheats suggest %s -f \"%s\" --apply" % (self.name, path))

    # -------------------------------------------------------------- run
    def run(self) -> WizardResult:
        try:
            self.step_process()
            self.step_first_scan()
            self.step_narrow()
            address = self.step_confirm()
            hits = self.step_code(address)
            loc, hit = self.step_object(address, hits)
            result = self.step_signatures(address, loc, hit)
            self.step_cheats(result)
            report = self.io.answers.get("report")
            if report:
                with open(report, "w", encoding="utf-8") as f:
                    json.dump(result.to_dict(), f, indent=2, default=str)
                self.io.say("  report: %s" % os.path.abspath(report))
            saved = self.save_record(result)
            self.step_collect(result, saved)
            self.io.action("done", "", ok=result.ok, sigs=result.sigs_path)
            return result
        finally:
            self.close()

    def save_record(self, result: WizardResult) -> str | None:
        """Keep the result under sessions/finds (answers 'save_result'; the find command sets it), so
        'paradox-re collect' can pack it later. Dry runs are not saved."""
        if not _truthy(self.io.answers.get("save_result", False)) or _truthy(self.io.answers.get("dry_run", False)):
            return None
        stem = os.path.splitext(result.process or "game")[0]
        path = os.path.join(SESSIONS_DIR, "finds", "%s-%s-%s.json" % (stem, result.name, time.strftime("%Y%m%d-%H%M%S")))
        try:
            ensure_dir(os.path.dirname(path))
            with open(path, "w", encoding="utf-8") as f:
                json.dump({"format": "paradox-re-find", "version": 1, "saved": time.strftime("%Y-%m-%d %H:%M"),
                           "result": result.to_dict()}, f, indent=1, default=str)
        except OSError as e:
            self.note("result not saved to %s: %s" % (path, e.strerror or e))
            return None
        return path

    def step_collect(self, result: WizardResult, saved: str | None = None) -> None:
        """Offer 'paradox-re collect' (answers 'collect': true / false / a zip path; default: ask
        interactively, no otherwise)."""
        want = self.io.answers.get("collect")
        out = self.io.answers.get("collect_out")
        if want is None:
            if not self.io.interactive or self.io.hook is not None or self.io.sync:
                return
            self.io.say()
            self.io.say("  'paradox-re collect' packs the result, the exe facts and the engine metadata into one zip "
                        "to attach to a chat.")
            want = self.io.yes(None, "Pack this for sharing?", False)
        elif isinstance(want, str) and want.strip().lower() not in ("", "y", "yes", "true", "1", "n", "no",
                                                                     "false", "0"):
            out = want
            want = True
        if not _truthy(want):
            return
        from . import collect as col
        try:
            b = col.collect(exe=self.exe, proc=self.proc, profile=self.profile, out=out, sessions_dir=SESSIONS_DIR,
                            find_result=None if saved else result.to_dict())
        except ParadoxError as e:
            self.note("collect failed: %s" % e)
            return
        self.io.say("  shared bundle: %s (%s); attach it to your chat. Paths and names are replaced, no memory "
                    "dumps." % (b.path, fmt_size(b.size)))
        result.notes.append("collect: %s" % b.path)

    def close(self) -> None:
        for s in self.sessions.values():
            try:
                s.delete()
            except Exception:
                pass
        self.sessions = {}
        if not _truthy(self.io.answers.get("keep_sessions", False)):
            shutil.rmtree(self.work, ignore_errors=True)
            try:
                os.rmdir(os.path.dirname(self.work))    # .work/find, unless another run uses it
            except OSError:
                pass
        if self.proc is not None:
            self.proc.close()


class _NoneLeft(Exception):
    def __init__(self, before):
        super().__init__("no candidates left")
        self.before = before


# ================================================================== API / CLI
def run_wizard(answers: dict | None = None, *, interactive: bool | None = None, hook=None, sync: bool = False,
               profile=None, out=None, inp=None) -> WizardResult:
    """Run the find wizard. answers=None (and interactive unset) prompts on the console; with an
    answers dict it runs without prompts. hook(event, info) is called where the player acts
    (see the module doc). profile: a profiles.Profile (default: the active --profile)."""
    if profile is None:
        from . import profiles
        profile = profiles.active()
    if interactive is None:
        interactive = answers is None
    io = Prompter(answers, interactive=interactive, hook=hook, sync=sync, out=out, inp=inp)
    return FindWizard(io, profile).run()


def load_answers(path: str) -> dict:
    try:
        with open(path, "r", encoding="utf-8") as f:
            data = json.load(f)
    except OSError as e:
        raise WizardError("cannot read answers file %s: %s" % (path, e.strerror or e)) from None
    except ValueError as e:
        raise WizardError("answers file %s is not valid JSON: %s" % (path, e)) from None
    if not isinstance(data, dict):
        raise WizardError("answers file %s must contain a JSON object" % path)
    return data


def cmd_find(args) -> int:
    answers = load_answers(args.answers) if args.answers else None
    overrides = {"process": args.process, "name": args.name, "type": args.type, "value": args.value,
                 "object": args.object, "sigs": args.sigs, "exe": args.exe, "group": args.group,
                 "build": args.build, "report": args.report, "cheat_file": args.cheat_file,
                 "cheats": args.cheats}
    if args.dry_run:
        overrides["dry_run"] = True
    if args.keep_sessions:
        overrides["keep_sessions"] = True
    if args.collect:
        overrides["collect"] = True
    overrides["save_result"] = not args.no_save
    given = {k: v for k, v in overrides.items() if v is not None}
    if answers is None:
        interactive = True
        answers = given
        if not sys.stdin.isatty() and not args.sync:
            sys.stderr.write("warning: stdin is not a terminal; prompts read from it\n")
    else:
        interactive = False
        answers.update(given)
    print("Paradox RE - find wizard. %s" % ("Answers: %s" % args.answers if args.answers
                                            else "Press Ctrl+C to stop at any time."))
    r = run_wizard(answers, interactive=interactive, sync=args.sync)
    return 0 if r.ok else 1


def register_commands(subparsers) -> None:
    p = subparsers.add_parser(
        "find", help="guided wizard: from a number on screen to a verified sigs.ini entry",
        description="Step by step: scan for a value you can see in the game, narrow it down, confirm it, "
                    "find the code that writes it and the global that leads to it, make signatures, "
                    "verify them against the exe on disk and append them to sigs.ini. Then the value is "
                    "added to the game's cheat file (trainer.json) with suggested cheats (--cheats). "
                    "Interactive by default; --answers FILE runs it without prompts (see "
                    "paradox_re/wizard.py).")
    p.add_argument("-p", "--process", metavar="NAME|PID", help="game process (default: the profile's)")
    p.add_argument("--answers", metavar="JSON", help="run without prompts, answers from this file")
    p.add_argument("--name", help="value name, e.g. treasury")
    p.add_argument("-t", "--type", help="value type (i8..u64, f32, f64) or auto")
    p.add_argument("--value", help="current value as shown in the game")
    p.add_argument("--object", help="name of the object holding the value, e.g. country")
    p.add_argument("--sigs", help="sigs.ini to append to (default: the profile's)")
    p.add_argument("--exe", help="executable on disk to verify against (default: the module's file)")
    p.add_argument("--group", help="group of the new entries (default: profile group or Wizard)")
    p.add_argument("--build", help="build label for the desc tags, e.g. v1348")
    p.add_argument("--report", metavar="JSON", help="write a JSON report of the result")
    p.add_argument("--cheat-file", metavar="JSON",
                   help="cheat file to add the value to (default: the profile's, or trainer.json next to sigs.ini)")
    p.add_argument("--cheats", choices=("yes", "no", "suggest"),
                   help="yes: add the value and the suggested cheats; no: leave the cheat file alone; "
                        "suggest: add the value, only print the suggestions (default: ask)")
    p.add_argument("--dry-run", action="store_true",
                   help="verify everything but write nothing (sigs.ini, cheat file)")
    p.add_argument("--sync", action="store_true",
                   help="print 'ACTION <event> <json>' at each game action and wait for a line on stdin "
                        "(for driver scripts)")
    p.add_argument("--keep-sessions", action="store_true", help="keep the scan sessions under .work/find")
    p.add_argument("--collect", action="store_true",
                   help="at the end, pack the result for sharing (paradox-re collect) without asking")
    p.add_argument("--no-save", action="store_true",
                   help="do not keep the result under sessions/finds (collect packs saved results)")
    p.set_defaults(func=cmd_find)


__all__ = ["DEFAULT_TYPES", "EVENTS", "FindWizard", "Link", "Location", "Prompter", "SliceResult", "WizardEntry",
           "WizardError", "WizardResult", "cmd_find", "evaluate_chain", "load_answers", "parse_round",
           "reg_family", "register_commands", "run_wizard", "slice_register"]
