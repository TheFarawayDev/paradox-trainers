"""Game-update fixer: re-find signatures that broke (or moved) in a new build of a game.

Given the OLD executable the signatures were made for, the NEW executable and a sigs.ini, every
entry is resolved on both builds:

    ok        the pattern still matches exactly once on the new build and its surroundings look
              the same (a different result is reported as 'moved': code or data shifted, or a
              struct offset that a kind=value entry reads changed)
    repaired  the pattern failed (not found / ambiguous / bad resolve) or now matches unrelated
              code, and the entry was re-found:
                1. the old match's anchor instruction is located (the instruction holding the
                   field the first resolve step reads: rip displacement, call, value field ...)
                2. its containing function is fingerprinted (instruction shapes without registers
                   or displacements, referenced strings, constants, imports and callees)
                3. candidate functions in the new build come from masked byte chunks of the old
                   function, the code shift of nearby entries that still match, string and import
                   references and the callers of matching callees; the best fingerprint wins
                4. the anchor is mapped into the new function by sequence alignment of the shapes
                   (falling back to the same shape in the most similar local context)
                5. a new unique pattern is generated at the mapped instruction (sigmaker), the old
                   tail of the resolve chain is kept, the result is validated against the old one
                   (same string / constant / import / callee, same operand kind and width)
    FAILED    no candidate reached the confidence threshold (the best guess is in the notes)

    results = refind_file(SigsFile.load(p), PEImage.from_file(old), PEImage.from_file(new))
    print(format_report(results)); sigs.save(out)

Command line: python -P -m paradox_re refind OLD.exe NEW.exe sigs.ini [-o new_sigs.ini]
"""
from __future__ import annotations

import bisect
import copy
import difflib
import re
import struct
from collections import defaultdict
from dataclasses import dataclass, field

from .pe import PEImage
from .sigdsl import (STATUS_DEFERRED, STATUS_MANUAL, STATUS_OK, WIDTH_STEPS, Pattern, resolve_entry,
                     uses_rva_step)
from .sigmaker import Field, SigMakerError, build_signature, width_step
from .sigmaker_index import (Insn, decode, fingerprint, index, mask_insn, seq_ratio, similarity,
                             sweep_lite)
from .sigsfile import SigEntry, SigsFile
from .util import ParadoxError, fmt_hex, format_table, parse_int

DEFAULT_MIN_CONFIDENCE = 0.5
GOOD = (STATUS_OK, STATUS_DEFERRED)


class UpdaterError(ParadoxError):
    pass


# ------------------------------------------------------------------ results
@dataclass
class RefindResult:
    """Outcome for one entry. status: 'ok' (still valid), 'fixed' (re-found) or 'failed'."""
    name: str
    old_status: str                 # sigdsl status of the unchanged entry against the new image
    status: str
    entry: SigEntry                 # repaired entry (a copy), or the original when ok / failed
    confidence: float
    method: str
    notes: list = field(default_factory=list)
    kind: str = "address"
    old_result: int | None = None   # result on the old image (RVA or value)
    new_result: int | None = None   # result on the new image after re-finding
    moved: bool = False             # still valid but the result changed

    @property
    def label(self) -> str:
        """Report label: ok / moved / repaired / FAILED / manual."""
        if self.status == "fixed":
            return "repaired"
        if self.status == "failed":
            return "FAILED"
        if self.method == "manual":
            return "manual"
        return "moved" if self.moved else "ok"


# ------------------------------------------------------------------ anchors
@dataclass
class Anchor:
    """The instruction a signature depends on, found by running the resolve moves from the match.
    operand: rip | rel | call | disp | imm | abs | code | raw (field is not an operand)."""
    step: str
    cursor: int
    insn: Insn
    field_off: int
    tail: list
    operand: str
    prefix_moves: int = 0


def find_anchor(image: PEImage, entry: SigEntry, match: int) -> Anchor | None:
    """Locate the anchor of an entry whose pattern matched at RVA 'match'."""
    idx = index(image)
    steps = entry.resolve.split()
    cur = match
    step, tail = "", []
    for i, s in enumerate(steps):
        low = s.lower()
        if low[0] in "+-":
            n = parse_int(low[1:])
            cur = cur + n if low[0] == "+" else cur - n
            continue
        if low == "rva":
            return None
        step, tail = low, steps[i + 1:]
        break
    if step == "call":
        insn = idx.insn_at(cur, strict=False)
    else:
        insn = idx.insn_containing(cur)
    if insn is None or insn.bad:
        return None
    off = cur - insn.address
    operand = "raw"
    if step.startswith("rip4"):
        if insn.rip and off == insn.disp_offset:
            operand = "rip"
        elif insn.rel and insn.imm_size == 4 and off == insn.imm_offset:
            operand = "rel"
    elif step == "call":
        if insn.is_call_rel32 and off == 0:
            operand = "call"
    elif step in WIDTH_STEPS:
        if insn.disp_size and off == insn.disp_offset and not insn.rip:
            operand = "disp"
        elif insn.imm_size and off == insn.imm_offset:
            operand = "imm"
    elif step == "deref":
        if insn.imm_size == 8 and off == insn.imm_offset:
            operand = "abs"
    elif step == "":
        operand = "code"
    return Anchor(step, cur, insn, off, tail, operand)


def field_for_new(a: Anchor, insn: Insn) -> Field | None:
    """The equivalent Field on a mapped instruction of the new build, None if incompatible."""
    op = a.operand
    if op == "rip":
        if insn.rip and insn.disp_size == 4:
            k = insn.size - (insn.disp_offset + 4)
            return Field("rip", insn.disp_offset, "rip4" if k == 0 else "rip4+%d" % k, "address")
        return None
    if op == "rel":
        if insn.rel and insn.imm_size == 4 and insn.imm_offset + 4 == insn.size:
            return Field("rel", insn.imm_offset, "rip4", "address")
        if insn.is_call_rel32:
            return Field("call", 0, "call", "address")
        return None
    if op == "call":
        return Field("call", 0, "call", "address") if insn.is_call_rel32 else None
    if op == "abs":
        return Field("abs", insn.imm_offset, "deref", "address") if insn.imm_size == 8 else None
    signed = a.step.startswith("i")
    if op == "disp":
        if insn.has_mem and not insn.rip and insn.disp_size in (1, 4):
            return Field("disp", insn.disp_offset, width_step(insn.disp_size, signed), "value")
        return None
    if op == "imm":
        if insn.imm_size in (1, 2, 4) and not insn.rel:
            return Field("imm", insn.imm_offset, width_step(insn.imm_size, signed), "value")
        return None
    if op == "code":
        return Field("code", min(a.field_off, insn.size - 1), "", "address")
    # raw: same field offset in an instruction of the same encoding length
    if insn.size == a.insn.size:
        return Field("raw", a.field_off, a.step, "value" if a.step in WIDTH_STEPS else "address")
    return None


# ------------------------------------------------------------------ the pair context
class _Pair:
    """Per (old, new) image pair caches."""

    def __init__(self, old: PEImage, new: PEImage):
        self.old, self.new = old, new
        self.oidx, self.nidx = index(old), index(new)
        self._prints: dict = {}
        self._new_imports: dict[str, int] | None = None

    def fp(self, which: str, bounds: tuple[int, int]):
        key = (which, bounds)
        fp = self._prints.get(key)
        if fp is None:
            idx = self.oidx if which == "old" else self.nidx
            fp = fingerprint(idx, bounds[0], bounds[1])
            self._prints[key] = fp
        return fp

    def new_import_slot(self, name: str) -> int | None:
        if self._new_imports is None:
            self._new_imports = {v: k for k, v in self.nidx.imports.items()}
        return self._new_imports.get(name)


_PAIRS: dict = {}


def _pair(old: PEImage, new: PEImage) -> _Pair:
    key = (id(old), id(new))
    p = _PAIRS.get(key)
    if p is None or p.old is not old or p.new is not new:
        if len(_PAIRS) > 8:
            _PAIRS.clear()
        p = _Pair(old, new)
        _PAIRS[key] = p
    return p


def _old_region(pair: _Pair, rva: int) -> tuple[int, int]:
    """Function of rva in the old image, or a window around it when unknown."""
    b = pair.oidx.function_bounds(rva)
    return b if b is not None else (max(pair.oidx.text_begin, rva - 0x100), rva + 0x100)


def _new_region(pair: _Pair, rva: int) -> tuple[int, int] | None:
    b = pair.nidx.function_bounds(rva)
    if b is None and pair.nidx.text_begin <= rva < pair.nidx.text_end:
        b = (max(pair.nidx.text_begin, rva - 0x100), min(pair.nidx.text_end, rva + 0x100))
    return b


# ------------------------------------------------------------------ candidate functions
def _chunks(pair: _Pair, insns, i_anchor: int, max_chunks: int = 16):
    """Robustly masked byte chunks (start offset in the function, tokens) spread over the old
    function, two of them right at the anchor."""
    n = len(insns)
    if n == 0:
        return []
    picks = {max(0, i_anchor - 2), i_anchor}
    step = max(1, n // max_chunks)
    picks.update(range(0, n, step))
    out = []
    for k in sorted(picks):
        toks: list[int] = []
        j = k
        while j < n and len(toks) < 40:
            ins = decode(pair.old, insns[j].address)
            if ins is None or ins.bad:
                break
            toks += mask_insn(pair.old, ins, robust=True)
            j += 1
            fixed = sum(1 for t in toks if t >= 0)
            if fixed >= 12 and len(toks) >= 16:
                break
        while toks and toks[-1] < 0:
            toks.pop()
        if sum(1 for t in toks if t >= 0) >= 10:
            out.append((insns[k].address - insns[0].address, toks))
    return out


def _candidates(pair: _Pair, a: Anchor, region, insns, i_anchor, fp_old, hints):
    votes: dict = defaultdict(float)
    how: dict = defaultdict(set)
    nimg = pair.new
    tb, te = pair.nidx.text_begin, pair.nidx.text_end

    def add(rva: int, w: float, tag: str) -> None:
        b = _new_region(pair, rva)
        if b is not None:
            votes[b] += w
            how[b].add(tag)

    for _off, toks in _chunks(pair, insns, i_anchor):
        hits = Pattern(toks).find_all(nimg.img, tb, te, 9)
        if 1 <= len(hits) <= 8:
            for h in hits:
                add(h, 1.0 / len(hits), "bytes")
    if hints:
        olds = [h[0] for h in hints]
        k = bisect.bisect_left(olds, a.insn.address)
        near = sorted(hints[max(0, k - 3):k + 3], key=lambda h: abs(h[0] - a.insn.address))[:4]
        for o, nw in near:
            add(a.insn.address + (nw - o), 0.6, "shift")
    add(a.insn.address, 0.3, "same-rva")
    for s in list(fp_old.strings)[:8]:
        refs = []
        for rva, _enc in pair.nidx.find_strings(s):
            refs += pair.nidx.rip_refs(rva)
        for r in refs[:16]:
            add(r.address, 1.5 / len(refs), "string")
    calls = sorted(fp_old.calls, key=lambda c: (not c.startswith("imp:"), -c.count(" ") + c.count("?")))
    for cid in calls[:10]:
        sites = []
        if cid.startswith("imp:"):
            slot = pair.new_import_slot(cid[4:])
            if slot is not None and len(pair.nidx.rip_candidates(slot - 4, slot + 1)) <= 40:
                sites = pair.nidx.rip_refs(slot)
        elif cid.startswith("fn:") and cid.count("?") <= 6:
            try:
                hits = Pattern(cid[3:]).find_all(nimg.img, tb, te, 2)
            except ParadoxError:
                hits = []
            if len(hits) == 1 and len(pair.nidx.call_targets().get(hits[0], ())) <= 40:
                sites = pair.nidx.callers(hits[0])
        if 1 <= len(sites) <= 40:
            for s in sites:
                add(s.address, 0.5 / len(sites), "callee")
    return votes, how


# ------------------------------------------------------------------ instruction mapping
def _map_anchor(old_insns, i: int, new_insns, limit: int = 4) -> list[tuple[int, float, str]]:
    """Candidate positions of old instruction i in new_insns: (index, score, how), best first."""
    old_shapes = [x.shape for x in old_insns]
    new_shapes = [x.shape for x in new_insns]
    no, nn = len(old_shapes), len(new_shapes)
    scores: dict[int, tuple[float, str]] = {}

    def put(j: int, s: float, how: str) -> None:
        if 0 <= j < nn and s > scores.get(j, (0.0, ""))[0]:
            scores[j] = (s, how)

    # sequence alignment (windowed for very long functions)
    lo_o, hi_o, lo_n, hi_n = 0, no, 0, nn
    if no > 4000 or nn > 4000:
        est = int(i * nn / max(1, no))
        lo_o, hi_o = max(0, i - 1500), min(no, i + 1500)
        lo_n, hi_n = max(0, est - 2000), min(nn, est + 2000)
    sm = difflib.SequenceMatcher(None, old_shapes[lo_o:hi_o], new_shapes[lo_n:hi_n], autojunk=False)
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        i1, i2, j1, j2 = i1 + lo_o, i2 + lo_o, j1 + lo_n, j2 + lo_n
        if i1 <= i < i2:
            if tag == "equal":
                put(j1 + i - i1, 1.0, "aligned")
            elif tag == "replace" and i2 - i1 == j2 - j1:
                put(j1 + i - i1, 0.8, "aligned (changed)")
            elif tag == "replace":
                rel = (i - i1) / max(1, i2 - i1)
                put(j1 + int(rel * (j2 - j1)), 0.55, "aligned (resized)")
            break
    # same mnemonic in the most similar local context (near the expected position in big functions)
    old = old_insns[i]
    w = 8
    ctx_old = old_shapes[max(0, i - w):i + w + 1]
    est = int(i * nn / max(1, no))
    lo, hi = (0, nn) if nn <= 3000 else (max(0, est - 1500), min(nn, est + 1500))
    for j in range(lo, hi):
        x = new_insns[j]
        if x.mnemonic != old.mnemonic:
            continue
        ctx = difflib.SequenceMatcher(None, ctx_old, new_shapes[max(0, j - w):j + w + 1], autojunk=False).ratio()
        pos = 1.0 - abs(i / max(1, no) - j / max(1, nn))
        same = 1.0 if x.shape == old.shape else 0.6
        put(j, 0.95 * (0.55 * ctx + 0.25 * same + 0.20 * pos), "context")
    out = sorted(((j, s, h) for j, (s, h) in scores.items()), key=lambda t: -t[1])
    return out[:limit]


# ------------------------------------------------------------------ validation
def _validate(pair: _Pair, a: Anchor, new_insn: Insn, f: Field) -> tuple[float, str]:
    """How well the mapped instruction's operand agrees with the old one (0..1, reason)."""
    old, new = pair.old, pair.new
    oidx, nidx = pair.oidx, pair.nidx
    if a.operand in ("rip", "rel", "abs"):
        if a.operand == "abs":
            ot, nt = old.u64(a.insn.address + a.field_off) - old.image_base, \
                new.u64(new_insn.address + f.offset) - new.image_base
        else:
            ot, nt = a.insn.target, new_insn.target
        if ot is None or nt is None:
            return 0.3, "no target"
        if ot in oidx.imports:
            same = nidx.imports.get(nt) == oidx.imports[ot]
            return (1.0, "same import") if same else (0.1, "different import")
        so = oidx.string_at(ot)
        if so is not None:
            sn = nidx.string_at(nt)
            return (1.0, "same string") if sn == so else (0.1, "different string")
        sec_o, sec_n = old.section_of(ot), new.section_of(nt)
        if sec_o is None or sec_n is None:
            return 0.3, "target outside sections"
        if sec_o.name != sec_n.name:
            return 0.15, "target in %s, was %s" % (sec_n.name, sec_o.name)
        if sec_o.executable:
            return _callee_score(pair, ot, nt)
        if not sec_o.writable:
            n = max(4, min(16, a.insn.mem_size or 8))
            same = old.img[ot:ot + n] == new.img[nt:nt + n]
            return (0.9, "same constant") if same else (0.4, "different constant")
        return 0.7, "same section"
    if a.operand == "call":
        return _callee_score(pair, a.insn.target, new_insn.target)
    if a.operand in ("disp", "imm"):
        if new_insn.mem_size != a.insn.mem_size:
            return 0.3, "operand width changed"
        fmt_o, n_o = WIDTH_STEPS[a.step]
        ov = struct.unpack(fmt_o, old.read(a.insn.address + a.field_off, n_o))[0]
        fmt_n, n_n = WIDTH_STEPS[f.step]
        nv = struct.unpack(fmt_n, new.read(new_insn.address + f.offset, n_n))[0]
        return (1.0, "same value") if ov == nv else (0.65, "value %s -> %s" % (fmt_hex(ov), fmt_hex(nv)))
    if a.operand == "code":
        return 0.8, "code"
    return 0.5, "raw field"


def _callee_score(pair: _Pair, ot: int | None, nt: int | None) -> tuple[float, str]:
    if ot is None or nt is None:
        return 0.3, "no callee"
    if pair.oidx.callee_id(ot) == pair.nidx.callee_id(nt) and not pair.oidx.callee_id(ot).startswith("?"):
        return 1.0, "same callee"
    bo, bn = pair.oidx.function_bounds(ot), pair.nidx.function_bounds(nt)
    if bo is None or bn is None or bo[0] != ot or bn[0] != nt:
        return 0.4, "callee not a known function"
    s = similarity(pair.fp("old", bo), pair.fp("new", bn))
    return s, "callee similarity %.2f" % s


# ------------------------------------------------------------------ repair
@dataclass
class _Repair:
    entry: SigEntry
    result: int
    confidence: float
    method: str
    notes: list


def _repair(pair: _Pair, entry: SigEntry, a: Anchor, old_status: str, hints, top: int = 6) -> _Repair | None:
    region = _old_region(pair, a.insn.address)
    old_insns = pair.oidx.function_lite(*region)
    addrs = [x.address for x in old_insns]
    i_anchor = bisect.bisect_left(addrs, a.insn.address)
    if i_anchor >= len(old_insns) or old_insns[i_anchor].address != a.insn.address:
        old_insns = sweep_lite(pair.old, a.insn.address - 0x80, a.insn.address + 0x80)
        addrs = [x.address for x in old_insns]
        i_anchor = bisect.bisect_left(addrs, a.insn.address)
        if i_anchor >= len(old_insns) or old_insns[i_anchor].address != a.insn.address:
            return None
        region = (old_insns[0].address, old_insns[-1].end)
    fp_old = pair.fp("old", region) if pair.oidx.function_bounds(a.insn.address) == region else \
        fingerprint(pair.oidx, region[0], region[1], old_insns)
    votes, how = _candidates(pair, a, region, old_insns, i_anchor, fp_old, hints)
    ranked = sorted(votes, key=lambda b: -votes[b])
    if ranked:
        floor = 0.15 * votes[ranked[0]]
        ranked = [b for b in ranked if votes[b] >= floor][:top]
    scored = []
    for b in ranked:
        sim = similarity(fp_old, pair.fp("new", b))
        scored.append((sim, b))
    scored.sort(key=lambda t: -t[0])
    allow_deferred = old_status == STATUS_DEFERRED
    found: list[_Repair] = []
    for sim, b in scored[:3]:
        if sim < 0.3:
            continue
        new_insns = pair.nidx.function_lite(*b)
        if not new_insns:
            continue
        if a.operand == "code" and a.cursor == region[0] and _is_function_start(pair.oidx, a.cursor):
            mapped = [(0, 1.0, "function start")]
        else:
            mapped = _map_anchor(old_insns, i_anchor, new_insns)
        for j, mscore, mhow in mapped:
            ni = decode(pair.new, new_insns[j].address)
            if ni is None or ni.bad:
                continue
            f = field_for_new(a, ni)
            if f is None:
                continue
            try:
                cand = build_signature(pair.new, ni, f, tail=a.tail, kind=entry.kind,
                                       expected=None, allow_deferred=allow_deferred)
            except SigMakerError:
                continue
            vscore, vhow = _validate(pair, a, ni, f)
            conf = 0.45 * sim + 0.30 * mscore + 0.25 * vscore
            e = copy.deepcopy(entry)
            e.pattern, e.resolve = cand.pattern, cand.resolve
            method = "function %s (%s, sim %.2f) + %s" % (fmt_hex(b[0]), "/".join(sorted(how[b])), sim, mhow)
            notes = ["anchor %s %s -> %s %s" % (fmt_hex(a.insn.address), a.insn.text, fmt_hex(ni.address), ni.text),
                     "validation: %s" % vhow]
            found.append(_Repair(e, cand.result, conf, method, notes))
    if not found:
        return None
    found.sort(key=lambda r: -r.confidence)
    best = found[0]
    rivals = [r for r in found[1:] if r.result != best.result and r.confidence > best.confidence - 0.05]
    if rivals:
        best.confidence -= 0.1
        best.notes.append("ambiguous: %s also scored %.2f" % (fmt_hex(rivals[0].result), rivals[0].confidence))
    return best


def _is_function_start(idx, rva: int) -> bool:
    b = idx.function_bounds(rva)
    return b is not None and b[0] == rva


def _function_start_repair(pair: _Pair, entry: SigEntry, old_start: int, nb) -> _Repair | None:
    """New signature for the start of the new function nb (the old entry resolved to a function
    start and its pattern now matches inside the new function)."""
    ni = decode(pair.new, nb[0])
    if ni is None or ni.bad:
        return None
    ob = pair.oidx.function_bounds(old_start)
    try:
        cand = build_signature(pair.new, ni, Field("code", 0, "", "address"), kind=entry.kind, back=0)
    except SigMakerError:
        return None
    sim = similarity(pair.fp("old", ob), pair.fp("new", nb))
    e = copy.deepcopy(entry)
    e.pattern, e.resolve = cand.pattern, cand.resolve
    return _Repair(e, cand.result, 0.5 + 0.5 * sim, "function start (sim %.2f)" % sim,
                   ["function start %s -> %s" % (fmt_hex(old_start), fmt_hex(nb[0]))])


def _surroundings(pair: _Pair, a_old: Anchor, a_new: Anchor) -> float:
    """Similarity of the code around the old and the new anchor (0..1)."""
    def window(img, ins):
        lo = ins.address - 48
        return [x.shape for x in sweep_lite(img, max(0, lo), ins.address + 64) if x.address >= ins.address - 40]
    if a_new is None:
        return 0.0
    if a_old.insn.shape != a_new.insn.shape:
        return 0.2
    return seq_ratio(window(pair.old, a_old.insn), window(pair.new, a_new.insn))


# ------------------------------------------------------------------ public API
def refind(old_image: PEImage, new_image: PEImage, entry: SigEntry, *, hints=None,
           min_confidence: float = DEFAULT_MIN_CONFIDENCE, _pre=None) -> RefindResult:
    """Check one entry against the new image and re-find it when needed (see the module doc).
    The entry itself is not modified; RefindResult.entry holds the repaired copy."""
    pair = _pair(old_image, new_image)
    old_r, new_r = _pre if _pre is not None else (resolve_entry(entry, old_image), resolve_entry(entry, new_image))
    res = RefindResult(entry.name, new_r.status, "failed", entry, 0.0, "", [], entry.kind)
    if uses_rva_step(entry.resolve) or not entry.pattern.strip():
        res.status, res.method = "ok", "manual"
        res.confidence = 1.0 if new_r.status in (STATUS_OK, STATUS_MANUAL) else 0.0
        res.new_result = new_r.result if new_r.ok else None
        res.notes.append("no pattern (manual rva / literal); not checked")
        return res
    if old_r.status not in GOOD or old_r.matches != 1:
        res.method = "none"
        res.notes.append("does not resolve on the old image (%s: %s)" % (old_r.status, old_r.error))
        return res
    res.old_result = old_r.result
    a_old = find_anchor(old_image, entry, old_r.match)
    if new_r.status in GOOD and new_r.matches == 1:
        a_new = find_anchor(new_image, entry, new_r.match)
        surround = _surroundings(pair, a_old, a_new) if a_old is not None else 0.8
        conf = 0.6 + 0.4 * surround
        res.new_result = new_r.result
        if a_old is not None and a_old.operand == "code" and _is_function_start(pair.oidx, old_r.result):
            nb = pair.nidx.function_bounds(new_r.result)
            if nb is not None and nb[0] != new_r.result:
                rep = _function_start_repair(pair, entry, old_r.result, nb)
                if rep is not None:
                    res.notes.append("pattern now matches inside a function; its start moved")
                    return _fixed(res, rep, old_r)
        if surround >= 0.45 or a_old is None:
            res.status, res.method, res.confidence = "ok", "pattern", round(conf, 2)
            res.moved = old_r.result != new_r.result
            if res.moved:
                res.notes.append("result %s -> %s" % (_fmt_result(entry, old_r.result), _fmt_result(entry, new_r.result)))
            return res
        res.notes.append("pattern still unique but its surroundings changed (%.2f)" % surround)
        rep = _repair(pair, entry, a_old, old_r.status, hints)
        if rep is not None and rep.result != new_r.result and rep.confidence >= max(min_confidence, conf + 0.1):
            return _fixed(res, rep, old_r)
        res.status, res.method, res.confidence = "ok", "pattern (low similarity)", round(conf, 2)
        res.moved = old_r.result != new_r.result
        return res
    if a_old is None:
        res.method = "none"
        res.notes.append("cannot locate the anchor instruction of the old match")
        return res
    rep = _repair(pair, entry, a_old, old_r.status, hints)
    if rep is None:
        res.method = "none"
        res.notes.append("no matching code found in the new image")
        return res
    if rep.confidence < min_confidence:
        res.method = rep.method
        res.confidence = round(rep.confidence, 2)
        res.notes += rep.notes + ["best guess %s (confidence %.2f below %.2f): pattern %s resolve %s"
                                  % (_fmt_result(entry, rep.result), rep.confidence, min_confidence,
                                     rep.entry.pattern, rep.entry.resolve)]
        return res
    return _fixed(res, rep, old_r)


def _fixed(res: RefindResult, rep: _Repair, old_r) -> RefindResult:
    res.status, res.entry, res.method = "fixed", rep.entry, rep.method
    res.confidence = round(min(1.0, rep.confidence), 2)
    res.new_result = rep.result
    res.moved = rep.result != old_r.result
    res.notes += rep.notes
    return res


def _fmt_result(entry: SigEntry, v: int | None) -> str:
    if v is None:
        return "-"
    if entry.is_value:
        return fmt_hex(v) if v >= 0 else str(v)
    return fmt_hex(v)


_TAG_RX = re.compile(r"\[(?P<build>[^\[\]]*?) (?P<what>RVA|value) (?P<v>-?(?:0x[0-9A-Fa-f]+|\d+))\]")


def update_desc_tag(desc: str, build: str, kind: str, result: int) -> str:
    """Replace a '[v1348 RVA 0x...]' / '[v1348 value 0x...]' tag with the new build's result."""
    what = "value" if kind.lower() == "value" else "RVA"
    v = fmt_hex(result) if result >= 0 else str(result)
    new_tag = "[%s %s %s]" % (build, what, v)
    if _TAG_RX.search(desc):
        return _TAG_RX.sub(lambda m: new_tag, desc, count=1)
    return desc


def refind_file(sigs: SigsFile, old_image: PEImage, new_image: PEImage, names=None, *,
                min_confidence: float = DEFAULT_MIN_CONFIDENCE, build: str | None = None,
                progress=None) -> list[RefindResult]:
    """refind() for every (or the named) entry; repaired entries are updated in place in 'sigs'
    (pattern / resolve, and the desc result tag when 'build' is given), so saving it rewrites
    only the changed lines and keeps every comment."""
    wanted = {n.lower() for n in names} if names else None
    if wanted:
        missing = sorted(n for n in names if n not in sigs)
        if missing:
            raise UpdaterError("no entr%s named %s in %s" % ("y" if len(missing) == 1 else "ies",
                                                             ", ".join(missing), sigs.path or "the file"))
    entries = [e for e in sigs.entries if wanted is None or e.name.lower() in wanted]
    pre = {}
    hints = []
    for e in entries:
        o, n = resolve_entry(e, old_image), resolve_entry(e, new_image)
        pre[e.name] = (o, n)
        if o.status in GOOD and n.status in GOOD and o.matches == 1 and n.matches == 1 and e.pattern:
            hints.append((o.match, n.match))
    hints.sort()
    results = []
    for k, e in enumerate(entries):
        if progress:
            progress(k, len(entries), e.name)
        results.append(refind(old_image, new_image, e, hints=hints, min_confidence=min_confidence,
                              _pre=pre[e.name]))
    _reject_collisions(results)
    for e, r in zip(entries, results):
        if r.status == "fixed":
            e.pattern, e.resolve = r.entry.pattern, r.entry.resolve
        r.entry = e
        if build and r.new_result is not None and r.status in ("ok", "fixed") and r.method != "manual":
            e.desc = update_desc_tag(e.desc, build, e.kind, r.new_result)
    return results


def _reject_collisions(results: list[RefindResult]) -> None:
    """Demote repairs that land on another entry's address.

    Two address entries that resolved to different addresses in the old build must not resolve to
    the same address in the new one. When that happens a repair matched the wrong code (typically:
    the old function was removed and its most similar sibling was picked), so every repaired entry
    of such a group is marked FAILED instead of silently pointing the trainer at the wrong place."""
    groups: dict[int, list[RefindResult]] = defaultdict(list)
    for r in results:
        if (r.kind.lower() != "value" and r.status in ("ok", "fixed") and r.method != "manual"
                and r.new_result is not None and r.old_result is not None):
            groups[r.new_result].append(r)
    for new_result, group in groups.items():
        if len({r.old_result for r in group}) < 2:
            continue
        for r in group:
            if r.status != "fixed":
                continue
            others = ", ".join("[%s]" % o.name for o in group if o is not r)
            r.notes.append("rejected: the repair resolves to %s like %s, which resolved to a different "
                           "address in the old build (best guess was pattern %s resolve %s)"
                           % (fmt_hex(new_result), others, r.entry.pattern, r.entry.resolve))
            r.status = "failed"
            r.new_result = None
            r.moved = False


def summary(results: list[RefindResult]) -> dict[str, int]:
    out = {"ok": 0, "moved": 0, "repaired": 0, "FAILED": 0, "manual": 0}
    for r in results:
        out[r.label] += 1
    return out


def format_report(results: list[RefindResult], notes: bool = False) -> str:
    """Aligned report table plus a summary line."""
    rows = []
    for r in results:
        rows.append((r.name, r.kind, r.old_status, r.label, "%.2f" % r.confidence,
                     _fmt_result(r.entry, r.old_result), _fmt_result(r.entry, r.new_result), r.method))
    text = format_table(["NAME", "KIND", "BEFORE", "RESULT", "CONF", "OLD", "NEW", "METHOD"], rows,
                        align="llllrrrl")
    s = summary(results)
    lines = [text, "%d entries: %d ok, %d moved, %d repaired, %d FAILED, %d manual"
             % (len(results), s["ok"], s["moved"], s["repaired"], s["FAILED"], s["manual"])]
    if notes:
        for r in results:
            if r.label in ("repaired", "FAILED") or (r.label == "ok" and r.notes):
                for n in r.notes:
                    lines.append("%s: %s" % (r.name, n))
    return "\n".join(lines)


# ------------------------------------------------------------------ command line
def _cmd_refind(args) -> int:
    import sys
    from .sigmaker import load_image
    old = load_image(args.old)
    new = load_image(args.new)
    sf = SigsFile.load(args.sigs)

    def progress(k, n, name):
        if args.progress:
            sys.stderr.write("\r[%d/%d] %-40s" % (k + 1, n, name[:40]))
            sys.stderr.flush()

    results = refind_file(sf, old, new, args.names or None, min_confidence=args.min_confidence,
                          build=args.build, progress=progress)
    if args.progress:
        sys.stderr.write("\r" + " " * 60 + "\r")
    print(format_report(results, notes=args.notes))
    out = args.sigs if args.in_place else args.output
    if out:
        sf.save(out)
        print("written %s" % out)
    return 0 if summary(results)["FAILED"] == 0 else 1


def register_commands(subparsers) -> None:
    p = subparsers.add_parser(
        "refind", help="re-find broken signatures after a game update (old exe vs new exe)",
        description="Resolve every sigs.ini entry on the OLD and the NEW build, re-find the ones "
                    "that broke or now match unrelated code, and write an updated sigs.ini "
                    "(comments preserved). Images are exe/dll paths or pid:<pid>[:module].")
    p.add_argument("old", help="executable the signatures were made for")
    p.add_argument("new", help="updated executable")
    p.add_argument("sigs", help="sigs.ini to check")
    p.add_argument("names", nargs="*", help="only these entries")
    p.add_argument("-o", "--output", help="write the updated sigs.ini here")
    p.add_argument("--in-place", action="store_true", help="overwrite SIGS with the updated file")
    p.add_argument("--build", help="new build label: rewrite the '[v... RVA 0x...]' desc tags")
    p.add_argument("--min-confidence", type=float, default=DEFAULT_MIN_CONFIDENCE,
                   help="minimum confidence to accept a repair (default %.2f)" % DEFAULT_MIN_CONFIDENCE)
    p.add_argument("--notes", action="store_true", help="print the notes of repaired / failed entries")
    p.add_argument("--progress", action="store_true", help="progress on stderr")
    p.set_defaults(func=_cmd_refind)


__all__ = [
    "Anchor", "DEFAULT_MIN_CONFIDENCE", "RefindResult", "field_for_new", "find_anchor", "format_report",
    "refind", "refind_file", "register_commands", "summary", "update_desc_tag",
]
