"""Patterns and the resolve DSL of the trainer's signature files.

This is a faithful Python port of mem::ParsePattern and sigs::detail::ResolveAt / sigs::Resolve
(src/core/sigs.cpp), so a signature that resolves here resolves the same way in the trainer DLL.

Pattern text: IDA style, tokens separated by spaces/tabs/commas; '?' or '??' is one wildcard byte
('????' two); a token may hold several bytes ('488B05') and an optional 0x prefix.

Resolve steps (applied left to right to a cursor that starts at the pattern match):
    +N / -N    move the cursor (decimal or 0x-hex)
    rip4       cursor = cursor + 4 + int32 [cursor]          (rip-relative disp32 at the cursor)
    rip4+K     cursor = cursor + 4 + K + int32 [cursor]      (K <= 16 immediate bytes follow the disp)
    call       expects E8/E9 at cursor; cursor = cursor + 5 + int32 [cursor + 1]
    deref      cursor = uint64 [cursor]
    rva        cursor = module base + the sig's 'rva' key (match ignored)
    i8 u8 i16 u16 i32 u32
               kind=value only: read that width at the cursor (signed widths sign-extend); must be
               the last step, exactly one is required
kind=address results must be non-zero; kind=value requires a width step.

Resolution of an entry (resolve_entry) mirrors sigs::Resolve: the pattern must match exactly once in
the scanned range ('.text'); a failing pattern falls back to the manual 'rva' key when present
(status Manual); a resolve that uses the 'rva' step ignores the match.
"""
from __future__ import annotations

import re
import struct
from dataclasses import dataclass
from typing import Callable

from .util import ParadoxError

WIDTH_STEPS = {"i8": ("<b", 1), "u8": ("<B", 1), "i16": ("<h", 2), "u16": ("<H", 2),
               "i32": ("<i", 4), "u32": ("<I", 4)}
_RIP_RX = re.compile(r"^rip4(?:\+(.*))?$")
_HEX_RX = re.compile(r"^[0-9a-fA-F]+$")

MAX_MATCHES = 64   # sigs::Resolve stops counting at 64 matches


class PatternError(ParadoxError, ValueError):
    pass


class ResolveError(ParadoxError):
    pass


# ------------------------------------------------------------------ patterns
class Pattern:
    """A byte pattern with wildcards. tokens: list of ints, -1 = wildcard."""

    def __init__(self, text_or_tokens):
        if isinstance(text_or_tokens, str):
            toks = self._parse(text_or_tokens)
        else:
            toks = [int(t) for t in text_or_tokens]
            if any(t < -1 or t > 255 for t in toks):
                raise PatternError("pattern tokens must be -1 or 0..255")
        if not any(t >= 0 for t in toks):
            raise PatternError("empty or all-wildcard pattern")
        self.tokens = toks
        self._rx = None

    @staticmethod
    def _parse(text: str) -> list[int]:
        toks: list[int] = []
        for t in re.split(r"[ \t,\r\n]+", text):
            if not t:
                continue
            if set(t) == {"?"}:
                toks += [-1] * (1 if len(t) <= 2 else (len(t) + 1) // 2)
                continue
            h = t[2:] if t[:2].lower() == "0x" else t
            if not h or len(h) % 2 or not _HEX_RX.match(h):
                raise PatternError("bad pattern token %r (expected hex bytes or ?)" % t)
            toks += list(bytes.fromhex(h))
        return toks

    @classmethod
    def from_bytes(cls, data: bytes, wildcards=()) -> "Pattern":
        """Pattern of 'data' with the given byte offsets wildcarded."""
        toks = list(data)
        for i in wildcards:
            toks[i] = -1
        return cls(toks)

    def __len__(self) -> int:
        return len(self.tokens)

    def __str__(self) -> str:
        return " ".join("?" if t < 0 else "%02X" % t for t in self.tokens)

    def __repr__(self) -> str:
        return "Pattern(%r)" % str(self)

    def __eq__(self, other) -> bool:
        return isinstance(other, Pattern) and self.tokens == other.tokens

    def __hash__(self) -> int:
        return hash(tuple(self.tokens))

    @property
    def fixed(self) -> int:
        """Number of non-wildcard bytes."""
        return sum(1 for t in self.tokens if t >= 0)

    def bytes_and_mask(self) -> tuple[bytes, bytes]:
        """(pattern bytes with 00 at wildcards, mask with FF for fixed bytes / 00 for wildcards);
        the layout pre_find_pattern in the native accelerator takes."""
        return (bytes(max(t, 0) for t in self.tokens),
                bytes(0xFF if t >= 0 else 0 for t in self.tokens))

    def regex(self):
        if self._rx is None:
            body = b"".join(b"." if t < 0 else re.escape(bytes([t])) for t in self.tokens)
            self._rx = re.compile(b"(?=" + body + b")", re.S)
        return self._rx

    def matches_at(self, data: bytes, offset: int) -> bool:
        if offset < 0 or offset + len(self.tokens) > len(data):
            return False
        return all(t < 0 or data[offset + i] == t for i, t in enumerate(self.tokens))

    def find_all(self, data, start: int = 0, end: int | None = None,
                 limit: int | None = None) -> list[int]:
        """Offsets of every match (overlapping ones included) lying wholly inside [start, end) of
        data (bytes or a ctypes buffer). Stops after 'limit' hits. Uses the native accelerator when
        it is built, else an anchored bytes.find search."""
        from . import native
        pat, mask = self.bytes_and_mask()
        hits = native.find_pattern(data, pat, mask, start, end, limit)
        if hits is not None:
            return hits
        if not isinstance(data, bytes):
            data = bytes(data)
        return self._find_all_py(data, start, len(data) if end is None else min(end, len(data)), limit)

    def _find_all_py(self, data: bytes, start: int, end: int, limit: int | None) -> list[int]:
        # Anchor on the longest run of fixed bytes and verify candidates with the full pattern.
        toks = self.tokens
        best, best_len, run_start = 0, 0, 0
        for i in range(len(toks) + 1):
            if i < len(toks) and toks[i] >= 0:
                if i == 0 or toks[i - 1] < 0:
                    run_start = i
                if i - run_start + 1 > best_len:
                    best, best_len = run_start, i - run_start + 1
        anchor = bytes(toks[best:best + best_len])
        checks = [(i, t) for i, t in enumerate(toks) if t >= 0 and not best <= i < best + best_len]
        hits: list[int] = []
        last = end - len(toks)          # last valid match start
        pos = start + best
        while True:
            k = data.find(anchor, pos, last + best + best_len)
            if k < 0:
                break
            s = k - best
            if all(data[s + i] == t for i, t in checks):
                hits.append(s)
                if limit is not None and len(hits) >= limit:
                    break
            pos = k + 1
        return hits


def parse_pattern(text: str) -> Pattern:
    return Pattern(text)


# ------------------------------------------------------------------ resolve DSL
Reader = Callable[[int, int], "bytes | None"]


_U64_RX = re.compile(r"^(?:0[xX]([0-9a-fA-F]+)|([0-9]+))$")
_C_SPACE = " \t\n\r\v\f"            # what isspace() accepts in the C locale
_TOKEN_SPLIT_RX = re.compile(r"[ \t\n\r\v\f]+")
U64_MASK = (1 << 64) - 1


def _parse_u64(s: str) -> int | None:
    """ParseU64 of sigs.cpp: ASCII decimal or 0x-hex, nothing else (no sign, no '_', no inner
    spaces), and it must fit in 64 bits."""
    m = _U64_RX.match(s.strip(_C_SPACE))
    if m is None:
        return None
    v = int(m.group(1), 16) if m.group(1) is not None else int(m.group(2), 10)
    return v if v <= U64_MASK else None


def steps_of(resolve: str) -> list[str]:
    """The resolve steps, split like Tokens() in sigs.cpp (C whitespace only)."""
    return [t for t in _TOKEN_SPLIT_RX.split(resolve) if t]


def uses_rva_step(resolve: str) -> bool:
    return any(t.lower() == "rva" for t in steps_of(resolve))


def check_resolve(resolve: str, is_value: bool, manual_rva: int = 0) -> list[str]:
    """Static syntax check of a resolve string (no memory access). Returns a list of problems."""
    problems = []
    toks = [t.lower() for t in steps_of(resolve)]
    widths = [i for i, t in enumerate(toks) if t in WIDTH_STEPS]
    for t in toks:
        if t[0] in "+-":
            if _parse_u64(t[1:]) is None:
                problems.append("bad offset %r" % t)
        elif t.startswith("rip4"):
            m = _RIP_RX.match(t)
            k = _parse_u64(m.group(1)) if m and m.group(1) is not None else (0 if m else None)
            if k is None or k > 16:
                problems.append("bad step %r (expected rip4 or rip4+K, K <= 16)" % t)
        elif t == "rva":
            if not manual_rva:
                problems.append("'rva' step but no rva key set")
        elif t not in ("call", "deref") and t not in WIDTH_STEPS:
            problems.append("unknown step %r" % t)
    if is_value:
        if not widths:
            problems.append("kind = value needs an i8/u8/i16/u16/i32/u32 step")
        elif len(widths) > 1 or widths[-1] != len(toks) - 1:
            problems.append("the width step must be the single last step")
    elif widths:
        problems.append("'%s' requires kind = value" % toks[widths[0]])
    return problems


def resolve_at(resolve: str, match: int, read: Reader, base: int = 0, manual_rva: int = 0,
               is_value: bool = False) -> int:
    """Run the resolve DSL (sigs::detail::ResolveAt) from 'match'.

    read        read(addr, n) -> bytes or None; addresses are in the same space as 'match'
                (absolute for a live process, RVA for a PEImage with base 0)
    base        module base used by the 'rva' step
    Returns the absolute address (kind=address) or the integer value (kind=value; signed widths
    are sign-extended, i.e. negative Python ints). Raises ResolveError.
    """
    cursor = match
    have_value = False
    value = 0

    def rd(addr: int, n: int, what: str) -> bytes:
        data = read(addr, n) if addr >= 0 else None
        if data is None or len(data) != n:
            raise ResolveError("%s: cannot read at 0x%X" % (what, addr))
        return data

    for raw in steps_of(resolve):
        tok = raw.lower()
        if have_value:
            raise ResolveError("step '%s' after a value read" % tok)
        if tok[0] in "+-":
            n = _parse_u64(tok[1:])
            if n is None:
                raise ResolveError("bad offset '%s'" % tok)
            cursor = (cursor + n if tok[0] == "+" else cursor - n) & U64_MASK
        elif tok.startswith("rip4"):
            m = _RIP_RX.match(tok)
            extra = 0
            if m is None:
                raise ResolveError("bad step '%s' (expected rip4 or rip4+K)" % tok)
            if m.group(1) is not None:
                extra = _parse_u64(m.group(1))
                if extra is None or extra > 16:
                    raise ResolveError("bad step '%s' (expected rip4 or rip4+K)" % tok)
            disp = struct.unpack("<i", rd(cursor, 4, "rip4"))[0]
            cursor = (cursor + 4 + extra + disp) & U64_MASK
        elif tok == "call":
            data = rd(cursor, 5, "call")
            if data[0] not in (0xE8, 0xE9):
                raise ResolveError("call: expected E8/E9 at 0x%X, found %02X" % (cursor, data[0]))
            cursor = (cursor + 5 + struct.unpack_from("<i", data, 1)[0]) & U64_MASK
        elif tok == "deref":
            cursor = struct.unpack("<Q", rd(cursor, 8, "deref"))[0]
        elif tok == "rva":
            if not manual_rva:
                raise ResolveError("rva step but no 'rva' key set")
            cursor = (base + manual_rva) & U64_MASK
        elif tok in WIDTH_STEPS:
            if not is_value:
                raise ResolveError("'%s' requires kind = value" % tok)
            fmt, n = WIDTH_STEPS[tok]
            value = struct.unpack(fmt, rd(cursor, n, tok))[0]
            have_value = True
        else:
            raise ResolveError("unknown step '%s'" % raw)
    if is_value:
        if not have_value:
            raise ResolveError("kind = value needs an i8/u8/i16/u16/i32/u32 step")
        return value
    if cursor == 0:
        raise ResolveError("resolved to null")
    return cursor


# ------------------------------------------------------------------ entry resolution
STATUS_OK = "Ok"
STATUS_NOT_FOUND = "Not found"
STATUS_AMBIGUOUS = "Ambiguous"
STATUS_BAD_RESOLVE = "Bad resolve"
STATUS_MANUAL = "Manual"
STATUS_DEFERRED = "Deferred"   # static only: needs runtime data (deref of writable memory)


@dataclass
class SigResult:
    name: str
    status: str
    result: int = 0          # address (absolute or RVA, see resolve_entry) or value
    match: int = 0           # first match (same address space as result)
    matches: int = 0
    error: str = ""

    @property
    def ok(self) -> bool:
        return self.status in (STATUS_OK, STATUS_MANUAL)


def resolve_entry(entry, image, read: Reader | None = None, base: int | None = None,
                  scan_range: tuple[int, int] | None = None) -> SigResult:
    """Resolve a sigsfile.SigEntry against a paradox_re.pe.PEImage the way sigs::Resolve does.

    Static (read=None): the pattern is scanned in image.text() and the steps run on the image in
    RVA space (base 0), so address results are RVAs. A 'deref' of writable or uninitialised data
    cannot be known on disk: the result is STATUS_DEFERRED with result = RVA being dereferenced.

    Live (read given): pass read=proc.try_read and base=module base (image typically built with
    PEImage.from_process); results are absolute addresses / live values. The pattern is still
    matched in the image's .text bytes (offsets are converted to absolute addresses).
    """
    from .pe import PEImage  # local import: pe has no dependency on this module

    assert isinstance(image, PEImage)
    live = read is not None
    # Static mode runs in the image's preferred VA space (so static pointers read by 'deref' stay
    # meaningful) and converts addresses back to RVAs at the end.
    off = (image.base if base is None else base) if live else image.image_base
    shown = 0 if live else image.image_base   # subtracted from reported addresses
    res = SigResult(entry.name, STATUS_NOT_FOUND)
    begin, end = scan_range or image.text()
    rva_step = uses_rva_step(entry.resolve)
    match = None
    err = ""

    pat = None
    if entry.pattern.strip(_C_SPACE):
        try:
            pat = Pattern(entry.pattern)
        except PatternError as e:
            # sigs::Resolve: an invalid pattern is a Bad resolve, but an 'rva' step or the manual
            # rva fallback below still apply.
            res.status, err = STATUS_BAD_RESOLVE, "invalid pattern: %s" % e
    elif not rva_step:
        res.status, err = STATUS_NOT_FOUND, "no pattern"
    if pat is not None:
        hits = pat.find_all(image.img, begin, end, MAX_MATCHES)
        res.matches = len(hits)
        if hits:
            res.match = hits[0] + off - shown
        if not hits:
            res.status, err = STATUS_NOT_FOUND, "pattern not found"
        elif len(hits) > 1:
            res.status = STATUS_AMBIGUOUS
            err = "%d%s matches" % (len(hits), "+" if len(hits) >= MAX_MATCHES else "")
        else:
            match = hits[0] + off

    if live:
        reader = read
    else:
        def reader(a: int, n: int):
            r = a - off
            return image.img[r:r + n] if image.in_image(r, n) else None

    def run(m: int) -> SigResult:
        try:
            if not live:
                _check_static_derefs(entry, image, m, reader, off)
            v = resolve_at(entry.resolve, m, reader, off, entry.rva, entry.is_value)
            if not entry.is_value:
                v -= shown
            return SigResult(entry.name, STATUS_OK, v, res.match, res.matches, "")
        except _Deferred as d:
            return SigResult(entry.name, STATUS_DEFERRED, d.rva, res.match, res.matches, str(d))
        except ResolveError as e:
            return SigResult(entry.name, STATUS_BAD_RESOLVE, 0, res.match, res.matches, str(e))

    if rva_step:
        r = run(match or 0)
        if r.status == STATUS_OK:
            r.status = STATUS_MANUAL
        return r
    if match is not None:
        r = run(match)
        if r.status in (STATUS_OK, STATUS_DEFERRED):
            return r
        res.status, err = r.status, r.error
    if entry.rva:
        res.result = entry.rva if entry.is_value else off - shown + entry.rva
        res.status = STATUS_MANUAL
        res.error = "pattern: %s; using manual rva" % err
        return res
    res.error = err
    return res


class _Deferred(ResolveError):
    def __init__(self, msg: str, rva: int):
        super().__init__(msg)
        self.rva = rva


def _check_static_derefs(entry, image, match: int, reader: Reader, base: int) -> None:
    """Raise _Deferred at the first 'deref' whose pointer lives in writable or uninitialised data
    (its value is only known at runtime). Addresses are in the image's preferred VA space."""
    toks = steps_of(entry.resolve)
    for i, t in enumerate(toks):
        if t.lower() != "deref":
            continue
        prefix = " ".join(toks[:i])
        try:
            at = resolve_at(prefix, match, reader, base, entry.rva, False) if prefix else match
        except ResolveError:
            return  # the full run reports the error
        rva = at - image.image_base
        if not image.is_static(rva, 8):
            rest = " ".join(toks[i + 1:])
            msg = "deref of %s data at RVA 0x%X happens at runtime" % (image.section_name(rva), rva)
            raise _Deferred(msg + (" (then: %s)" % rest if rest else ""), rva)
