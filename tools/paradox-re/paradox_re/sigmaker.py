"""Signature maker: shortest unique AOB patterns with resolve steps, ready for data/sigs.ini.

Given a module image (PEImage from a file on disk, or dumped out of a running process) and an
instruction, make_signature() builds the shortest pattern that is unique in the module's '.text'
(the range the trainer scans) and the resolve steps that turn the match into the wanted result:

    mov rax, [rip + X]          address   "+3 rip4"          -> RVA of X
    mov dword [rip + X], 2      address   "+2 rip4+4"        -> RVA of X (imm follows the disp)
    call Foo                    address   "+N call"          -> RVA of Foo
    jne Foo (rel32)             address   "+N rip4"          -> RVA of Foo
    movabs rax, X               address   "+N deref"         -> X (relocated at runtime)
    mov [rcx + 0x14B88], eax    value     "+2 i32"           -> 0x14B88 (struct offset)
    cmp byte [rax + 0x2A], 5    value     "+3 i8" / imm      -> 0x2A, or 5 with want="imm"
    any instruction             address   ""                 -> RVA of the instruction ("code")

Build-dependent bytes are wildcarded (rip displacements, rel8/rel32 branch targets, 64-bit
immediates, absolute addresses, jump-table RVAs), and for kind=value the value itself (plus any
identical displacement nearby) is never part of the pattern. The pattern starts at the instruction
when that is unique within max_len bytes (simplest resolve); otherwise it starts up to 'back'
instructions earlier and the resolve offset grows accordingly. Every candidate is verified with
sigdsl.resolve_entry, the same algorithm as the trainer DLL: exactly one match in .text and the
expected result.

Higher level:
    make_for_address(image, rva)     code references to a static address (global variable)
    make_for_function(image, rva)    the function start itself, or calls to it
    make_for_string(image, "text")   functions referencing a string
    verify_file(sigs, image)         resolve every entry of a sigs.ini

Command line: python -P -m paradox_re sigmake {insn,addr,func,string,verify} ...
"""
from __future__ import annotations

import os
import struct
from dataclasses import dataclass, field

from .pe import PEImage
from .sigdsl import (STATUS_DEFERRED, STATUS_MANUAL, STATUS_OK, WIDTH_STEPS, Pattern, resolve_entry)
from .sigmaker_index import Insn, index, mask_insn, sweep, tokens_text
from .sigsfile import SigEntry, SigsFile, format_line
from .util import ParadoxError, fmt_hex, parse_int, print_table, warn

WANTS = ("auto", "address", "value", "disp", "imm", "code")
MIN_FIXED = 5           # never emit a pattern with fewer fixed bytes
CAND_CAP = 4096         # candidate list size kept while growing a pattern (as MakeSignature)


class SigMakerError(ParadoxError):
    pass


# ------------------------------------------------------------------ candidate
@dataclass
class SigCandidate:
    """A verified signature. result: RVA (kind=address) or the value read (kind=value)."""
    pattern: str
    resolve: str
    kind: str
    match_rva: int
    result: int
    length: int
    notes: list = field(default_factory=list)
    anchor_rva: int = 0          # instruction the signature is built for
    back: int = 0                # bytes the pattern starts before the anchor instruction
    fixed: int = 0               # non-wildcard bytes in the pattern
    target: str = ""             # what the result is ("rip", "call", "disp", "imm", "abs", "code")

    def to_entry(self, name: str, group: str = "", desc: str = "", required: bool = False) -> SigEntry:
        return SigEntry(name, group=group, desc=desc, pattern=self.pattern, resolve=self.resolve,
                        kind=self.kind, required=bool(required))

    def to_ini(self, name: str, group: str = "", desc: str = "", required: bool = False) -> str:
        """Ready-to-paste sigs.ini section (canonical layout, no rva key)."""
        return render_entry(self.to_entry(name, group, desc, required))

    def result_text(self) -> str:
        if self.kind == "value":
            return "%d (0x%X)" % (self.result, self.result & 0xFFFFFFFF) if self.result < 0 else fmt_hex(self.result)
        return "RVA " + fmt_hex(self.result)


def render_entry(e: SigEntry) -> str:
    """One sigs.ini section in the shipped file's layout."""
    lines = ["[%s]" % e.name]
    if e.group:
        lines.append(format_line("group", e.group))
    if e.desc:
        lines.append(format_line("desc", e.desc))
    lines.append(format_line("pattern", e.pattern))
    lines.append(format_line("resolve", e.resolve))
    lines.append(format_line("kind", e.kind))
    lines.append(format_line("required", "1" if e.required else "0"))
    if e.rva:
        lines.append(format_line("rva", fmt_hex(e.rva)))
    return "\n".join(lines) + "\n"


def build_tag(image: PEImage, build: str | None = None) -> str:
    """Build label used in desc tags: the given label, else the PE timestamp."""
    return build if build else "build %08X" % image.timestamp


def default_desc(c: SigCandidate, image: PEImage, text: str = "", build: str | None = None) -> str:
    """desc with the build-specific result kept for reference, as the shipped file does:
    'text [v1348 RVA 0x17C9020]' / 'text [v1348 value 0x49C]'."""
    tag = build_tag(image, build)
    res = ("value %s" % fmt_hex(c.result)) if c.kind == "value" and c.result >= 0 else \
          ("value %d" % c.result if c.kind == "value" else "RVA %s" % fmt_hex(c.result))
    return ("%s [%s %s]" % (text, tag, res)).strip()


# ------------------------------------------------------------------ anchors
@dataclass(frozen=True)
class Field:
    """What a signature resolves at its anchor instruction.
    target: rip | call | rel | abs | disp | imm | code; step: the DSL step for it."""
    target: str
    offset: int          # field offset within the instruction
    step: str            # 'rip4', 'rip4+4', 'call', 'deref', 'i32', ... or '' for code
    kind: str            # address | value


_WIDTH_SIGNED = {1: "i8", 2: "i16", 4: "i32"}
_WIDTH_UNSIGNED = {1: "u8", 2: "u16", 4: "u32"}


def width_step(size: int, signed: bool = True) -> str | None:
    return (_WIDTH_SIGNED if signed else _WIDTH_UNSIGNED).get(size)


def field_for(insn: Insn, want: str = "auto") -> Field:
    """Choose the operand a signature at insn resolves (see the module doc)."""
    if want not in WANTS:
        raise SigMakerError("want must be one of %s" % ", ".join(WANTS))
    if insn.bad:
        raise SigMakerError("RVA %s is not a decodable instruction" % fmt_hex(insn.address))

    def rip_field() -> Field | None:
        if insn.rip and insn.disp_size == 4:
            k = insn.size - (insn.disp_offset + 4)
            return Field("rip", insn.disp_offset, "rip4" if k == 0 else "rip4+%d" % k, "address")
        return None

    def branch_field() -> Field | None:
        if insn.is_call_rel32:
            return Field("call", 0, "call", "address")
        if insn.rel and insn.imm_size == 4 and insn.imm_offset + 4 == insn.size:
            return Field("rel", insn.imm_offset, "rip4", "address")
        return None

    def abs_field() -> Field | None:
        if insn.imm_size == 8:
            return Field("abs", insn.imm_offset, "deref", "address")
        return None

    def disp_field() -> Field | None:
        if insn.has_mem and not insn.rip and insn.disp_size in (1, 4):
            return Field("disp", insn.disp_offset, width_step(insn.disp_size), "value")
        return None

    def imm_field() -> Field | None:
        if insn.imm_size in (1, 2, 4) and not insn.rel and insn.imm is not None:
            if insn.imm_size == 1:
                step = "u8" if insn.mem_size == 1 or _op_size(insn) == 1 else "i8"
            elif insn.imm_size == 2:
                step = "u16"
            else:
                step = "i32"
            return Field("imm", insn.imm_offset, step, "value")
        return None

    order = {
        "auto": (rip_field, branch_field, disp_field, imm_field, abs_field),
        "address": (rip_field, branch_field, abs_field),
        "value": (disp_field, imm_field),
        "disp": (disp_field,),
        "imm": (imm_field,),
        "code": (),
    }[want]
    for fn in order:
        f = fn()
        if f is not None:
            return f
    if want in ("auto", "code"):
        return Field("code", 0, "", "address")
    what = {"address": "a rip-relative operand, rel32 branch or 64-bit address",
            "value": "a displacement or immediate", "disp": "a memory displacement (offset 0 has no bytes)",
            "imm": "an immediate operand"}[want]
    raise SigMakerError("%s at RVA %s has no %s" % (insn.text, fmt_hex(insn.address), what))


def _op_size(insn: Insn) -> int:
    """Operand size guess from the shape (first register/memory operand)."""
    for part in insn.shape.partition(" ")[2].split(","):
        if part.startswith("r") and part[1:].isdigit():
            return int(part[1:]) // 8
        if part.startswith("m") and part[1:2].isdigit():
            digits = "".join(ch for ch in part[1:] if ch.isdigit())
            return int(digits) if digits else 0
    return 0


def expected_result(image: PEImage, insn: Insn, f: Field) -> int:
    """The result a signature for (insn, f) must produce (static, RVA space)."""
    at = insn.address + f.offset
    if f.target in ("rip", "call", "rel"):
        return insn.target
    if f.target == "abs":
        return image.u64(at) - image.image_base
    if f.target == "code":
        return at
    fmt, n = WIDTH_STEPS[f.step]
    return struct.unpack(fmt, image.read(at, n))[0]


# ------------------------------------------------------------------ pattern growth
def _count_unique(image: PEImage, toks: list[int], start: int, tb: int, te: int) -> bool:
    hits = Pattern(toks).find_all(image.img, tb, te, 2)
    return hits == [start]


def _grow(image: PEImage, start: int, anchor_end: int, *, max_len: int, robust: bool,
          hide: bytes | None, hide_range: tuple[int, int] | None) -> list[int] | None:
    """Shortest unique pattern starting at 'start' that covers [start, anchor_end). Returns the
    tokens or None when nothing within max_len bytes is unique."""
    tb, te = image.text()
    if not (tb <= start < te):
        return None
    toks: list[int] = []
    cands: list[int] | None = None
    complete = False
    for ins in sweep(image, start, min(te, start + max_len + 16)):
        t = mask_insn(image, ins, robust=robust, hide=hide)
        if hide_range is not None:
            lo, hi = hide_range
            for k in range(len(t)):
                if lo <= ins.address + k < hi:
                    t[k] = -1
        toks.extend(t)
        if len(toks) > max_len:
            toks = toks[:max_len]
        if ins.end < anchor_end and len(toks) < max_len:
            continue
        trimmed = list(toks)
        while trimmed and trimmed[-1] < 0:
            trimmed.pop()
        if sum(1 for x in trimmed if x >= 0) < MIN_FIXED:
            if len(toks) >= max_len:
                break
            continue
        pat = Pattern(trimmed)
        if complete:
            cands = [c for c in cands if c + len(pat) <= te and pat.matches_at(image.img, c)]
        else:
            cands = pat.find_all(image.img, tb, te, CAND_CAP)
            complete = len(cands) < CAND_CAP
        if complete and cands == [start]:
            return _trim(image, trimmed, start, anchor_end, tb, te)
        if len(toks) >= max_len or ins.bad:
            break
    return None


def _trim(image: PEImage, toks: list[int], start: int, anchor_end: int, tb: int, te: int) -> list[int]:
    """Drop trailing bytes while the pattern stays unique, never cutting into the anchor."""
    best = toks
    n = len(toks) - 1
    while n > anchor_end - start:
        cut = toks[:n]
        while cut and cut[-1] < 0:
            cut.pop()
        if sum(1 for x in cut if x >= 0) < MIN_FIXED:
            break
        if not _count_unique(image, cut, start, tb, te):
            break
        best = cut
        n = len(cut) - 1
    return best


def _verify(image: PEImage, pattern: str, resolve: str, kind: str, start: int,
            expected: int | None, allow_deferred: bool = False):
    e = SigEntry("candidate", pattern=pattern, resolve=resolve, kind=kind)
    r = resolve_entry(e, image)
    good = {STATUS_OK, STATUS_DEFERRED} if allow_deferred else {STATUS_OK}
    if r.status not in good or r.matches != 1 or r.match != start:
        return None
    if expected is not None and r.result != expected:
        return None
    return r


def build_signature(image: PEImage, insn: Insn, f: Field, *, tail: list[str] | None = None,
                    kind: str | None = None, max_len: int = 64, back: int = 8, robust: bool = False,
                    expected: int | None = None, allow_deferred: bool = False,
                    prefer_anchor: bool = True) -> SigCandidate:
    """Pattern + resolve for field f of insn (optionally followed by more DSL steps 'tail'),
    verified with resolve_entry. Raises SigMakerError when no unique pattern exists."""
    tail = list(tail or [])
    kind = kind or f.kind
    if expected is None and not tail and f.target != "raw":
        expected = expected_result(image, insn, f)
    hide = None
    hide_range = None
    if f.kind == "value" and f.target in ("disp", "imm"):
        n = {"i8": 1, "u8": 1, "i16": 2, "u16": 2, "i32": 4, "u32": 4}[f.step]
        hide = insn.raw[f.offset:f.offset + n]
        hide_range = (insn.address + f.offset, insn.address + f.offset + n)
    starts = [insn.address] + [i.address for i in index(image).insns_before(insn.address, back)]
    found: list[SigCandidate] = []
    for start in starts:
        toks = _grow(image, start, insn.end, max_len=max_len, robust=robust, hide=hide, hide_range=hide_range)
        if toks is None:
            continue
        off = insn.address - start + f.offset
        steps = (["+%d" % off] if off else []) + ([f.step] if f.step else []) + tail
        resolve = " ".join(steps)
        pattern = tokens_text(toks)
        r = _verify(image, pattern, resolve, kind, start, expected, allow_deferred)
        if r is None:
            continue
        notes = ["anchor %s: %s" % (fmt_hex(insn.address), insn.text)]
        if start != insn.address:
            notes.append("starts %d bytes before the anchor" % (insn.address - start))
        if robust:
            notes.append("robust: struct displacements wildcarded")
        if r.status == STATUS_DEFERRED:
            notes.append(r.error)
        c = SigCandidate(pattern, resolve, kind, start, r.result, len(toks), notes, insn.address,
                         insn.address - start, sum(1 for x in toks if x >= 0), f.target)
        found.append(c)
        if start == insn.address and prefer_anchor:
            break
    if not found:
        raise SigMakerError("no unique pattern within %d bytes for %s at RVA %s"
                            % (max_len, insn.text, fmt_hex(insn.address)))
    return min(found, key=_rank)


def _rank(c: SigCandidate):
    return (c.length + (6 if c.back else 0), -c.fixed, c.match_rva)


# ------------------------------------------------------------------ public API
def make_signature(image: PEImage, insn_rva: int, *, want: str = "auto", max_len: int = 64,
                   back: int = 8, robust: bool = False) -> SigCandidate:
    """Signature for the instruction at insn_rva (see the module doc for 'want').

    image     PEImage (file or live module); insn_rva must be an instruction start in '.text'
    want      auto | address | value | disp | imm | code
    max_len   longest pattern to try (bytes)
    back      how many earlier instructions may serve as pattern start when the instruction
              itself is not unique enough
    robust    also wildcard struct displacements of the surrounding instructions
    """
    idx = index(image)
    tb, te = image.text()
    if not (tb <= insn_rva < te):
        raise SigMakerError("RVA %s is outside the scanned code range %s-%s"
                            % (fmt_hex(insn_rva), fmt_hex(tb), fmt_hex(te)))
    insn = idx.insn_at(insn_rva, strict=False)
    if insn is None:
        raise SigMakerError("no instruction at RVA %s" % fmt_hex(insn_rva))
    if not idx.is_boundary(insn_rva) and idx.function_bounds(insn_rva) is not None:
        warn("RVA %s is not on an instruction boundary of its function's linear sweep"
             % fmt_hex(insn_rva))
    f = field_for(insn, want)
    return build_signature(image, insn, f, max_len=max_len, back=back, robust=robust)


def make_for_address(image: PEImage, target_rva: int, *, limit: int = 10, max_len: int = 64,
                     max_refs: int = 64, max_delta: int = 0, robust: bool = False) -> list[SigCandidate]:
    """Signatures resolving to a static address (a global variable, a constant, a function):
    every rip-relative code reference and every E8/E9 call/jmp to it is tried, best first.
    max_delta > 0 also accepts references up to that many bytes below the target (field accesses
    of a global struct) and appends '+D' to the resolve."""
    idx = index(image)
    refs: list[tuple[Insn, Field, list[str]]] = []
    for ins in idx.rip_refs(target_rva, max_delta=max_delta):
        f = field_for(ins, "address")
        if f.target != "rip":
            continue
        d = target_rva - ins.target
        refs.append((ins, f, ["+%d" % d] if d else []))
    for ins in idx.callers(target_rva):
        refs.append((ins, Field("call", 0, "call", "address"), []))
    refs.sort(key=lambda r: (len(r[2]), r[0].address))
    out: list[SigCandidate] = []
    for ins, f, tail in refs[:max_refs]:
        try:
            c = build_signature(image, ins, f, tail=tail, max_len=max_len, robust=robust,
                                expected=target_rva)
        except SigMakerError:
            continue
        c.notes.append("%s reference" % ("call" if f.target == "call" else "rip-relative"))
        out.append(c)
    out.sort(key=_rank)
    return out[:limit]


def make_for_function(image: PEImage, func_rva: int, *, limit: int = 10, max_len: int = 64,
                      robust: bool = False) -> list[SigCandidate]:
    """Signatures resolving to a function start: a pattern on the function's own first bytes
    (resolve '') and patterns on calls to it ('+N call'), best first."""
    idx = index(image)
    out: list[SigCandidate] = []
    insn = idx.insn_at(func_rva, strict=False)
    if insn is not None:
        try:
            c = build_signature(image, insn, Field("code", 0, "", "address"), max_len=max_len, back=0,
                                robust=robust, expected=func_rva)
            c.notes.append("function start")
            out.append(c)
        except SigMakerError:
            pass
    for c in make_for_address(image, func_rva, limit=limit, max_len=max_len, robust=robust):
        if c.target == "call" or not any(o.pattern == c.pattern for o in out):
            out.append(c)
    out.sort(key=lambda c: (c.length + (4 if c.target != "code" else 0), -c.fixed))
    return out[:limit]


@dataclass
class StringRef:
    string_rva: int
    encoding: str
    xref_rva: int
    function: tuple[int, int] | None


def find_string_refs(image: PEImage, text: str, exact: bool = True) -> list[StringRef]:
    """Code references (rip-relative) to a string, with the containing function. exact=False
    also finds text inside longer strings (the references point at the enclosing string)."""
    idx = index(image)
    out = []
    starts = set()
    for rva, enc in idx.find_strings(text, exact=exact):
        if not exact:
            unit = 2 if enc == "utf16" else 1
            lo = image.section_of(rva).va
            while rva - unit >= lo and image.img[rva - unit:rva] != b"\0" * unit:
                rva -= unit
        if (rva, enc) in starts:
            continue
        starts.add((rva, enc))
        for ins in idx.rip_refs(rva):
            out.append(StringRef(rva, enc, ins.address, idx.function_bounds(ins.address)))
    return out


def make_for_string(image: PEImage, text: str, *, limit: int = 10, max_len: int = 64,
                    exact: bool = True, robust: bool = False) -> list[SigCandidate]:
    """Signatures for the functions that reference a string (function-start patterns first)."""
    refs = find_string_refs(image, text, exact=exact)
    if not refs:
        raise SigMakerError("no code references to the string %r" % text)
    out: list[SigCandidate] = []
    seen = set()
    for r in refs:
        if r.function is None or r.function[0] in seen:
            continue
        seen.add(r.function[0])
        for c in make_for_function(image, r.function[0], limit=3, max_len=max_len, robust=robust):
            c.notes.append("function references %r (string RVA %s, xref %s)"
                           % (text, fmt_hex(r.string_rva), fmt_hex(r.xref_rva)))
            out.append(c)
    out.sort(key=lambda c: (c.length + (4 if c.target != "code" else 0), -c.fixed))
    return out[:limit]


def verify_entry(entry: SigEntry, image: PEImage):
    """resolve_entry wrapper (status, matches, result) used by the verify command."""
    return resolve_entry(entry, image)


def verify_file(sigs: SigsFile, image: PEImage, names=None) -> list:
    """Resolve every (or the named) entries statically: list of (entry, SigResult)."""
    wanted = {n.lower() for n in names} if names else None
    if wanted:
        missing = sorted(n for n in names if n not in sigs)
        if missing:
            raise SigMakerError("no entr%s named %s in %s" % ("y" if len(missing) == 1 else "ies",
                                                              ", ".join(missing), sigs.path or "the file"))
    return [(e, resolve_entry(e, image)) for e in sigs.entries
            if wanted is None or e.name.lower() in wanted]


# ------------------------------------------------------------------ images
def load_image(spec: str) -> PEImage:
    """An image from a file path, or 'pid:<pid>[:<module>]' to read a loaded module out of a
    running process (read access only; the process deny list applies)."""
    if spec.lower().startswith("pid:"):
        from .process import Process
        parts = spec.split(":", 2)
        with Process.open(parse_int(parts[1])) as p:
            mod = p.module(parts[2]) if len(parts) > 2 and parts[2] else p.main_module
            if mod is None:
                raise SigMakerError("no module %r in process %s" % (parts[2], parts[1]))
            return PEImage.from_process(p, mod)
    if not os.path.isfile(spec):
        raise SigMakerError("image not found: %s" % spec)
    return PEImage.from_file(spec)


def parse_rva(image: PEImage, text: str) -> int:
    """RVA from 'rva', a VA inside the image ('0x14017C9020') or 'module+0x123'."""
    t = text.strip()
    if "+" in t and not t.startswith(("+", "0x", "0X")) and not t[0].isdigit():
        t = t.split("+", 1)[1]
    v = parse_int(t)
    if v >= image.base and v < image.base + image.size_of_image:
        return v - image.base
    if image.image_base != image.base and image.image_base <= v < image.image_base + image.size_of_image:
        return v - image.image_base
    return v


# ------------------------------------------------------------------ command line
def _print_candidates(image: PEImage, cands: list[SigCandidate], args, title: str) -> int:
    if not cands:
        raise SigMakerError("no unique signature found (%s)" % title)
    rows = []
    for i, c in enumerate(cands, 1):
        rows.append((i, c.length, fmt_hex(c.match_rva), c.resolve or "(none)", c.kind, c.result_text(),
                     c.pattern))
    print_table(["#", "LEN", "MATCH", "RESOLVE", "KIND", "RESULT", "PATTERN"], rows, align="rrlllll")
    best = cands[0]
    for n in best.notes:
        print("note: %s" % n)
    entry = best.to_entry(args.name, args.group or "", args.desc if args.desc is not None else
                          default_desc(best, image, title, args.build), args.required)
    print()
    print(render_entry(entry), end="")
    if args.add:
        sf = SigsFile.load(args.add) if os.path.isfile(args.add) else SigsFile.create()
        if entry.name in sf and not args.replace:
            raise SigMakerError("%s already has [%s] (use --replace)" % (args.add, entry.name))
        sf.add(entry, replace=args.replace)
        sf.save(args.add)
        print("\nwritten to %s" % args.add)
    return 0


def _cmd_insn(args) -> int:
    image = load_image(args.image)
    rva = parse_rva(image, args.rva)
    c = make_signature(image, rva, want=args.want, max_len=args.max_len, back=args.back,
                       robust=args.robust)
    insn = index(image).insn_at(rva, strict=False)
    return _print_candidates(image, [c], args, insn.text if insn else "")


def _cmd_addr(args) -> int:
    image = load_image(args.image)
    rva = parse_rva(image, args.rva)
    cands = make_for_address(image, rva, limit=args.limit, max_len=args.max_len,
                             max_delta=args.max_delta, robust=args.robust)
    return _print_candidates(image, cands, args, "%s %s" % (image.section_name(rva), fmt_hex(rva)))


def _cmd_func(args) -> int:
    image = load_image(args.image)
    rva = parse_rva(image, args.rva)
    cands = make_for_function(image, rva, limit=args.limit, max_len=args.max_len, robust=args.robust)
    return _print_candidates(image, cands, args, "function %s" % fmt_hex(rva))


def _cmd_string(args) -> int:
    image = load_image(args.image)
    refs = find_string_refs(image, args.text, exact=not args.substring)
    if refs:
        print_table(["STRING", "ENC", "XREF", "FUNCTION"],
                    [(fmt_hex(r.string_rva), r.encoding, fmt_hex(r.xref_rva),
                      fmt_hex(r.function[0]) if r.function else "?") for r in refs], align="llll")
        print()
    cands = make_for_string(image, args.text, limit=args.limit, max_len=args.max_len,
                            exact=not args.substring, robust=args.robust)
    return _print_candidates(image, cands, args, "references %r" % args.text)


def _cmd_verify(args) -> int:
    image = load_image(args.image)
    sf = SigsFile.load(args.sigs)
    for w_ in sf.warnings:
        warn(w_)
    results = verify_file(sf, image, args.names or None)
    rows, bad = [], 0
    for e, r in results:
        good = r.status in (STATUS_OK, STATUS_MANUAL, STATUS_DEFERRED)
        bad += not good
        res = ""
        if good:
            res = fmt_hex(r.result) if e.kind != "value" or r.result >= 0 else str(r.result)
        rows.append((e.name, e.kind, r.status, r.matches, fmt_hex(r.match) if r.match else "", res, r.error))
    print_table(["NAME", "KIND", "STATUS", "HITS", "MATCH", "RESULT", "NOTE"], rows, align="lllrrrl")
    print("%d entries, %d ok, %d failed" % (len(results), len(results) - bad, bad))
    return 0 if bad == 0 else 1


def register_commands(subparsers) -> None:
    p = subparsers.add_parser(
        "sigmake", help="make AOB signatures (sigs.ini entries) for instructions, globals, functions",
        description="Build the shortest unique pattern + resolve steps and print a ready sigs.ini "
                    "section. IMAGE is an exe/dll path, or pid:<pid>[:module] for a loaded module. "
                    "RVA accepts an RVA, a VA inside the image or module+0xOFFSET.")
    sub = p.add_subparsers(dest="sigmake_cmd", metavar="{insn,addr,func,string,verify}")
    sub.required = True

    def common(sp, limit=True):
        sp.add_argument("--name", default="new_sig", help="section name of the printed entry")
        sp.add_argument("--group", default="", help="group of the printed entry")
        sp.add_argument("--desc", default=None, help="desc (default: generated with the result tag)")
        sp.add_argument("--required", action="store_true", help="mark the entry required = 1")
        sp.add_argument("--build", default=None, help="build label for the desc tag, e.g. v1348")
        sp.add_argument("--max-len", type=parse_int, default=64, help="longest pattern (bytes, default 64)")
        sp.add_argument("--robust", action="store_true",
                        help="also wildcard struct displacements of neighbouring instructions")
        sp.add_argument("--add", metavar="SIGS_INI", help="add the best entry to this sigs.ini")
        sp.add_argument("--replace", action="store_true", help="with --add: replace an existing entry")
        if limit:
            sp.add_argument("--limit", type=parse_int, default=10, help="candidates to list (default 10)")

    sp = sub.add_parser("insn", help="signature for one instruction (e.g. from 'access')")
    sp.add_argument("image")
    sp.add_argument("rva")
    sp.add_argument("--want", choices=WANTS, default="auto",
                    help="what to resolve: rip/call target (address), displacement/immediate (value), "
                         "the instruction itself (code); default auto")
    sp.add_argument("--back", type=parse_int, default=8, help="earlier instructions allowed as start")
    common(sp, limit=False)
    sp.set_defaults(func=_cmd_insn)

    sp = sub.add_parser("addr", help="signatures for a static address (global variable) via its xrefs")
    sp.add_argument("image")
    sp.add_argument("rva")
    sp.add_argument("--max-delta", type=parse_int, default=0,
                    help="also use references up to N bytes below the address (struct fields)")
    common(sp)
    sp.set_defaults(func=_cmd_addr)

    sp = sub.add_parser("func", help="signatures for a function start")
    sp.add_argument("image")
    sp.add_argument("rva")
    common(sp)
    sp.set_defaults(func=_cmd_func)

    sp = sub.add_parser("string", help="signatures for the functions referencing a string")
    sp.add_argument("image")
    sp.add_argument("text")
    sp.add_argument("--substring", action="store_true", help="match inside longer strings too")
    common(sp)
    sp.set_defaults(func=_cmd_string)

    sp = sub.add_parser("verify", help="resolve every entry of a sigs.ini against an image")
    sp.add_argument("image")
    sp.add_argument("sigs")
    sp.add_argument("names", nargs="*", help="only these entries")
    sp.set_defaults(func=_cmd_verify)


__all__ = [
    "Field", "SigCandidate", "SigMakerError", "StringRef", "WANTS", "build_signature", "build_tag",
    "default_desc", "expected_result", "field_for", "find_string_refs", "load_image", "make_for_address",
    "make_for_function", "make_for_string", "make_signature", "parse_rva", "register_commands",
    "render_entry", "verify_entry", "verify_file", "width_step",
]
