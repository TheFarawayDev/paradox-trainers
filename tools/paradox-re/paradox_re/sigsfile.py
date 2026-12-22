"""Read and write trainer signature files (data/sigs.ini) without losing anything.

The format is the one the trainer DLL loads (sigs::LoadFile in src/core/sigs.cpp):

    ; comment lines start with ';' or '#'
    [name]                      section = one signature (names are case-insensitive)
    group    = Core             UI grouping
    desc     = text             free text; values containing ';' or edge spaces are "quoted"
    pattern  = 48 8B 05 ? ? ? ? IDA-style bytes, '?' = wildcard byte
    resolve  = +3 rip4          resolve DSL steps (see sigdsl.py)
    kind     = address          address | value | capture
    required = 1                1/0 (also true/false/yes/no/on/off)
    rva      = 0xC              optional manual fallback (value literal for kind=value)
    register = rcx              kind = capture: the register captured at the site
    steal    = 11               kind = capture: bytes of whole instructions moved into the cave
    live     = 1000             kind = capture, optional: milliseconds a capture stays valid

kind = capture entries are read by the Paradox engine only (docs/platform/CHEAT_FILE.md, "Capture
signatures"); register, steal and live are kept with the other keys the DLL does not interpret
(SigEntry.extra) and checked by capture_problems().

Values are parsed exactly like ParseValue in sigs.cpp: either "quoted" (with \\" and \\\\ escapes) or
bare text where a ';' at the start or after whitespace starts a trailing comment.

Round trip guarantee: SigsFile.parse(text).dumps() == text for any file. Comments, blank lines, key
order, padding and the original spelling of every untouched line are preserved; only sections whose
fields were changed are re-rendered, and only on the lines that changed. New lines use the canonical
layout (key padded to 8 columns, ' = ', encoded value), the same layout as the shipped file.

    sf = SigsFile.load(path)
    e = sf.get("world")              # SigEntry (mutable)
    e.pattern = "48 8D 05 ? ? ? ?"
    sf.add(SigEntry("new_sig", group="Core", pattern="...", resolve="+3 rip4"))
    sf.save(path)                    # atomic write (temp file + rename)
"""
from __future__ import annotations

import os
import re
from dataclasses import dataclass, field

from .util import ParadoxError

C_SPACE = " \t\n\r\v\f"     # isspace() in the C locale: what Trim() in sigs.cpp removes
STANDARD_KEYS = ("group", "desc", "pattern", "resolve", "kind", "required", "rva")
KEY_WIDTH = 8
DIVIDER_PREFIX = "; " + "-" * 60 + " "

DEFAULT_PREAMBLE = [
    "; Paradox signature file.",
    "; pattern = IDA-style bytes ('?' = wildcard), matched in the game's .text section.",
    "; resolve = steps: +N -N rip4 rip4+K call deref i8 u8 i16 u16 i32 u32 rva",
    "; kind = address | value; rva = manual RVA override used when the pattern fails.",
]


CAPTURE_REGISTERS = ("rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                     "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15")   # x86-64 encoding order
CAPTURE_REGISTERS_32 = ("eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi")   # 32-bit games
CAPTURE_MIN_STEAL, CAPTURE_MAX_STEAL = 5, 32          # the site gets a 5-byte jmp rel32
CAPTURE_MIN_LIVE, CAPTURE_MAX_LIVE = 100, 600000      # milliseconds


class SigsFileError(ParadoxError):
    pass


# ------------------------------------------------------------------ value encoding
def parse_value(raw: str) -> str:
    """ParseValue from sigs.cpp: "quoted" (\\" and \\\\ escapes, unterminated takes the rest) or bare
    text where ';' at the start or after whitespace begins a comment."""
    v = raw.strip(C_SPACE)
    if v.startswith('"'):
        out, i = [], 1
        while i < len(v):
            c = v[i]
            if c == "\\" and i + 1 < len(v) and v[i + 1] in '"\\':
                out.append(v[i + 1])
                i += 2
                continue
            if c == '"':
                return "".join(out)
            out.append(c)
            i += 1
        return "".join(out)
    for i, c in enumerate(v):
        if c == ";" and (i == 0 or v[i - 1] in C_SPACE):
            return v[:i].strip(C_SPACE)
    return v


def encode_value(v: str) -> str:
    """EncodeValue from sigs.cpp: newlines become spaces; quote when parse_value would otherwise
    change the text (contains ';', starts with '"', or has leading/trailing whitespace)."""
    v = v.replace("\r", " ").replace("\n", " ")
    if ";" in v or v.startswith('"') or (v and (v[0] in C_SPACE or v[-1] in C_SPACE)):
        return '"' + v.replace("\\", "\\\\").replace('"', '\\"') + '"'
    return v


def parse_bool(v: str) -> bool | None:
    l = v.strip(C_SPACE).lower()
    if l in ("1", "true", "yes", "on"):
        return True
    if l in ("0", "false", "no", "off", ""):
        return False
    return None


_U64_RX = re.compile(r"^(?:0[xX]([0-9a-fA-F]+)|([0-9]+))$")


def parse_u64(v: str) -> int | None:
    """ParseU64 from sigs.cpp: ASCII decimal or 0x-hex, whole string, no sign, no '_' separators,
    at most 64 bits."""
    m = _U64_RX.match(v.strip(C_SPACE))
    if m is None:
        return None
    n = int(m.group(1), 16) if m.group(1) is not None else int(m.group(2), 10)
    return n if n < 1 << 64 else None


def format_line(key: str, value: str) -> str:
    """Canonical key line, as SaveFile in sigs.cpp writes it: 'pattern  = 48 8B ...', and
    'resolve  =' (no trailing space) for an empty value."""
    v = encode_value(value)
    return "%s = %s" % (key.ljust(KEY_WIDTH), v) if v else "%s =" % key.ljust(KEY_WIDTH)


def divider(group: str) -> str:
    """Group divider comment used between sections: '; ---...--- Group'."""
    return DIVIDER_PREFIX + group


# ------------------------------------------------------------------ entries
@dataclass
class SigEntry:
    """One signature. 'kind' is 'address' or 'value'; rva 0 means no manual fallback."""
    name: str
    group: str = ""
    desc: str = ""
    pattern: str = ""
    resolve: str = ""
    kind: str = "address"
    required: bool = False
    rva: int = 0
    extra: list = field(default_factory=list)   # [(key, value)] for keys the DLL does not interpret
    line: int = 0                                # 1-based header line in the loaded file (0 = new)
    problems: list = field(default_factory=list)  # parse problems (bad kind / required / rva)

    @property
    def is_value(self) -> bool:
        return self.kind.lower() == "value"

    @is_value.setter
    def is_value(self, v: bool) -> None:
        self.kind = "value" if v else "address"

    @property
    def is_capture(self) -> bool:
        return self.kind.lower() == "capture"

    def extra_value(self, key: str) -> str:
        """Value of a key the DLL does not interpret ('' when it is not set)."""
        for k, v in self.extra:
            if k == key:
                return v
        return ""

    def set_extra(self, key: str, value: str | None) -> None:
        self.extra = [(k, v) for k, v in self.extra if k != key] + ([(key, value)] if value is not None else [])

    def fields(self) -> dict:
        """Comparable snapshot of the serialised fields."""
        return {"name": self.name, "group": self.group, "desc": self.desc, "pattern": self.pattern,
                "resolve": self.resolve, "kind": self.kind.lower(), "required": bool(self.required),
                "rva": int(self.rva or 0), "extra": [tuple(x) for x in self.extra]}

    def field_text(self, key: str) -> str | None:
        """Serialised value of a standard key, or None if the key should not be written."""
        if key == "group":
            return self.group
        if key == "desc":
            return self.desc
        if key == "pattern":
            return self.pattern
        if key == "resolve":
            return self.resolve
        if key == "kind":
            return "value" if self.is_value else "capture" if self.is_capture else "address"
        if key == "required":
            return "1" if self.required else "0"
        if key == "rva":
            return "0x%X" % self.rva if self.rva else None
        raise KeyError(key)

    def is_default(self, key: str) -> bool:
        return {"group": not self.group, "desc": not self.desc, "pattern": not self.pattern,
                "resolve": not self.resolve, "kind": not (self.is_value or self.is_capture),
                "required": not self.required,
                "rva": not self.rva}[key]


def _apply_key(e: SigEntry, key: str, value: str, line_no: int) -> bool:
    """Set a field from a parsed line (ApplyKey in sigs.cpp). Returns False for unknown keys."""
    if key == "group":
        e.group = value
    elif key == "desc":
        e.desc = value
    elif key == "pattern":
        e.pattern = value
    elif key == "resolve":
        e.resolve = value
    elif key == "kind":
        l = value.lower()
        if l in ("value", "address", "capture"):
            e.kind = l
        elif not l:
            e.kind = "address"
        else:
            e.problems.append("line %d: unknown kind %r (expected address|value|capture)" % (line_no, value))
    elif key == "required":
        b = parse_bool(value)
        if b is None:
            e.problems.append("line %d: bad boolean %r for required" % (line_no, value))
        else:
            e.required = b
    elif key == "rva":
        if not value:
            e.rva = 0
        else:
            n = parse_u64(value)
            if n is None:
                e.problems.append("line %d: bad rva %r" % (line_no, value))
            else:
                e.rva = n
    else:
        return False
    return True


# ------------------------------------------------------------------ capture signatures
@dataclass
class CaptureSpec:
    """The checked form of a kind = capture entry."""
    register: str            # "rcx", or "ecx" in a 32-bit game
    reg: int                 # index in CAPTURE_REGISTERS or CAPTURE_REGISTERS_32 (the register number)
    steal: int               # bytes moved from the site into the cave
    live_ms: int             # 0 = the captured pointer stays valid once captured
    site_offset: int         # offset of the site in the pattern match (the resolve '+N')
    original: bytes          # the stolen bytes, as the pattern spells them


def capture_problems(e: SigEntry) -> tuple[list[str], CaptureSpec | None]:
    """Problems of a kind = capture entry that can be seen without the game, and its CaptureSpec
    when there are none. Same rules, order and wording as the engine (captureProblems in
    engine/src/sigs.cpp): register is a general register; steal is 5..32; live (optional) is
    100..600000; no rva key; resolve is empty or a single +N; the pattern spells the stolen bytes
    without wildcards."""
    from .sigdsl import Pattern, PatternError, steps_of
    out: list[str] = []
    reg_name = e.extra_value("register").lower()
    steal_text, live_text = e.extra_value("steal"), e.extra_value("live")
    reg = next((names.index(reg_name) for names in (CAPTURE_REGISTERS, CAPTURE_REGISTERS_32) if reg_name in names), -1)
    if not reg_name:
        out.append("kind = capture needs register = one of rax rcx rdx rbx rsp rbp rsi rdi r8..r15 (eax..edi in a 32-bit game)")
    elif reg < 0:
        out.append("register %r is not a general register (rax rcx rdx rbx rsp rbp rsi rdi r8..r15, "
                   "or eax..edi in a 32-bit game)" % reg_name)
    steal = None
    if not steal_text.strip(C_SPACE):
        out.append("kind = capture needs steal = N (the bytes moved into the cave, %d to %d)"
                   % (CAPTURE_MIN_STEAL, CAPTURE_MAX_STEAL))
    else:
        n = parse_u64(steal_text)
        if n is None or not CAPTURE_MIN_STEAL <= n <= CAPTURE_MAX_STEAL:
            out.append("steal %r is not a number from %d to %d" % (steal_text, CAPTURE_MIN_STEAL, CAPTURE_MAX_STEAL))
        else:
            steal = n
    live = 0
    if live_text.strip(C_SPACE):
        ms = parse_u64(live_text)
        if ms is None or not CAPTURE_MIN_LIVE <= ms <= CAPTURE_MAX_LIVE:
            out.append("live %r is not a number of milliseconds from %d to %d"
                       % (live_text, CAPTURE_MIN_LIVE, CAPTURE_MAX_LIVE))
        else:
            live = ms
    if e.rva:
        out.append("a capture cannot have an rva fallback (the site must match its pattern)")
    off = 0
    toks = steps_of(e.resolve)
    resolve_ok = len(toks) <= 1
    if len(toks) == 1:
        n = parse_u64(toks[0][1:]) if toks[0][0] == "+" else None
        if n is None or n > 4096:
            resolve_ok = False
        else:
            off = n
    if not resolve_ok:
        out.append("a capture's resolve must be empty or a single +N (the site lies inside the pattern)")
    original = b""
    try:
        pat = Pattern(e.pattern)
    except PatternError:
        out.append("invalid pattern")
    else:
        if steal is not None and resolve_ok:
            toks_ = pat.tokens[off:off + steal]
            if len(toks_) != steal or any(t is None or t < 0 for t in toks_):
                out.append("the pattern must spell the %d stolen bytes without wildcards (pattern bytes %d..%d)"
                           % (steal, off, off + steal - 1))
            else:
                original = bytes(toks_)
    if out:
        return out, None
    return out, CaptureSpec(reg_name, reg, steal, live, off, original)


# ------------------------------------------------------------------ document model
class _Section:
    """A section's source lines: header + body up to and including its last key line."""

    def __init__(self, entry: SigEntry, header: str | None, body: list):
        self.entry = entry
        self.header = header          # raw header line, None for new sections
        self.body = body              # [(key or None, raw line)]; key is lower-case
        self.snapshot = entry.fields() if header is not None else None

    def changed(self) -> bool:
        return self.snapshot is None or self.snapshot != self.entry.fields()

    def render(self) -> list[str]:
        e = self.entry
        if not self.changed():
            return [self.header] + [raw for _, raw in self.body]
        out: list[tuple[str | None, str]] = []
        header = self.header if (self.snapshot and self.snapshot["name"] == e.name) else "[%s]" % e.name
        # The effective line of each key is its last occurrence (later lines win when loading).
        last = {}
        for i, (k, _) in enumerate(self.body):
            if k is not None:
                last[k] = i
        old = self.snapshot or {}
        old_extra = dict(old.get("extra", []))
        new_extra = list(e.extra)
        new_extra_map = dict(new_extra)
        emitted = set()
        for i, (k, raw) in enumerate(self.body):
            if k is None:
                out.append((None, raw))
                continue
            if last[k] != i:
                continue  # overridden duplicate: drop it, it has no effect
            if k in STANDARD_KEYS:
                text = e.field_text(k)
                if text is None:
                    continue  # e.g. rva cleared
                same = old and (old[k] == e.fields()[k])
                out.append((k, raw if same else format_line(k, text)))
                emitted.add(k)
            else:
                if k not in new_extra_map:
                    continue  # extra key removed
                same = k in old_extra and old_extra[k] == new_extra_map[k]
                out.append((k, raw if same else format_line(k, new_extra_map[k])))
                emitted.add(k)
        # Insert standard keys that have no line yet at their canonical position.
        for k in STANDARD_KEYS:
            if k in emitted:
                continue
            text = e.field_text(k)
            if text is None or (self.snapshot is not None and e.is_default(k)):
                continue
            order = STANDARD_KEYS.index(k)
            pos = 0
            for j, (kk, _) in enumerate(out):
                if kk in STANDARD_KEYS and STANDARD_KEYS.index(kk) < order:
                    pos = j + 1
            out.insert(pos, (k, format_line(k, text)))
            emitted.add(k)
        # New extra keys go after the last key line.
        for k, v in new_extra:
            if k in emitted:
                continue
            pos = max((j + 1 for j, (kk, _) in enumerate(out) if kk is not None), default=0)
            out.insert(pos, (k, format_line(k, v)))
            emitted.add(k)
        return [header] + [raw for _, raw in out]


class SigsFile:
    """A parsed signature file that can be edited and written back losslessly."""

    def __init__(self):
        self._nodes: list = []        # str (raw line outside sections) or _Section
        self.newline = "\n"
        self.bom = False
        self.final_newline = True
        self.warnings: list[str] = []
        self.path: str | None = None

    # -------------------------------------------------------------- construction
    @classmethod
    def load(cls, path: str) -> "SigsFile":
        if not os.path.isfile(path):
            raise SigsFileError("signature file not found: %s" % path)
        with open(path, "rb") as f:
            data = f.read()
        sf = cls.parse(data.decode("utf-8", errors="surrogateescape"))
        sf.path = os.path.abspath(path)
        return sf

    @classmethod
    def create(cls, preamble: list[str] | None = None) -> "SigsFile":
        """An empty file with a comment preamble (DEFAULT_PREAMBLE if none is given)."""
        sf = cls()
        sf._nodes = list(DEFAULT_PREAMBLE if preamble is None else preamble)
        return sf

    @classmethod
    def parse(cls, text: str) -> "SigsFile":
        sf = cls()
        if text.startswith("\ufeff"):
            sf.bom = True
            text = text[1:]
        sf.newline = "\r\n" if "\r\n" in text else "\n"
        sf.final_newline = text.endswith("\n")
        lines = text.split("\n")
        if sf.final_newline:
            lines.pop()
        lines = [l[:-1] if l.endswith("\r") else l for l in lines]
        if not text:
            lines = []

        cur: _Section | None = None
        pending: list[str] = []   # blank/comment lines after the current section's last key line
        for n, raw in enumerate(lines, 1):
            t = raw.strip(C_SPACE)
            if not t or t[0] in ";#":
                pending.append(raw)
                continue
            if t[0] == "[":
                close = t.find("]")
                name = t[1:close].strip(C_SPACE) if close > 0 else ""
                sf._nodes.extend(pending)
                pending = []
                if not name:
                    sf.warnings.append("line %d: bad section header" % n)
                    sf._nodes.append(raw)
                    cur = None
                    continue
                cur = _Section(SigEntry(name, line=n), raw, [])
                sf._nodes.append(cur)
                continue
            eq = t.find("=")
            if eq < 0 or cur is None:
                sf.warnings.append("line %d: %s" % (n, "expected 'key = value'" if eq < 0
                                                    else "key outside of a [section] ignored"))
                if cur is None:
                    sf._nodes.extend(pending)
                    pending = []
                    sf._nodes.append(raw)
                else:
                    cur.body.extend((None, p) for p in pending)
                    pending = []
                    cur.body.append((None, raw))
                continue
            key = t[:eq].strip(C_SPACE).lower()
            value = parse_value(t[eq + 1:])
            cur.body.extend((None, p) for p in pending)
            pending = []
            cur.body.append((key, raw))
            if not _apply_key(cur.entry, key, value, n):
                # Unknown keys are kept in order; a repeated key replaces the earlier value.
                cur.entry.extra = [(k, v) for k, v in cur.entry.extra if k != key] + [(key, value)]
        sf._nodes.extend(pending)

        # Duplicate names: the later definition wins (as in the DLL); both stay in the text.
        seen = {}
        for s in sf._sections():
            low = s.entry.name.lower()
            if low in seen:
                sf.warnings.append("line %d: duplicate signature [%s] (line %d); the later one wins"
                                   % (s.entry.line, s.entry.name, seen[low]))
            seen[low] = s.entry.line
        for s in sf._sections():
            s.snapshot = s.entry.fields()
            # bad kind / required / rva values: the trainer DLL warns about them when it loads
            sf.warnings += ["[%s] %s" % (s.entry.name, p) for p in s.entry.problems]
        return sf

    # -------------------------------------------------------------- queries
    def _sections(self) -> list[_Section]:
        return [n for n in self._nodes if isinstance(n, _Section)]

    def _find_section(self, name: str) -> _Section | None:
        low = name.lower()
        found = None
        for s in self._sections():
            if s.entry.name.lower() == low:
                found = s  # last one wins
        return found

    @property
    def entries(self) -> list[SigEntry]:
        """Effective entries in file order (overridden duplicates excluded)."""
        out = []
        for s in self._sections():
            if self._find_section(s.entry.name) is s:
                out.append(s.entry)
        return out

    def names(self) -> list[str]:
        return [e.name for e in self.entries]

    def get(self, name: str) -> SigEntry | None:
        s = self._find_section(name)
        return s.entry if s else None

    def __getitem__(self, name: str) -> SigEntry:
        e = self.get(name)
        if e is None:
            raise KeyError(name)
        return e

    def __contains__(self, name: str) -> bool:
        return self._find_section(name) is not None

    def __iter__(self):
        return iter(self.entries)

    def __len__(self) -> int:
        return len(self.entries)

    def groups(self) -> list[str]:
        out = []
        for e in self.entries:
            if e.group not in out:
                out.append(e.group)
        return out

    @property
    def preamble(self) -> list[str]:
        """Comment lines before the first section."""
        out = []
        for n in self._nodes:
            if isinstance(n, _Section):
                break
            out.append(n)
        return out

    # -------------------------------------------------------------- edits
    def add(self, entry: SigEntry, after: str | None = None, replace: bool = False) -> SigEntry:
        """Insert a new signature.

        after    name of the section to insert after; by default the new entry goes after the last
                 entry of the same group, or at the end of the file (with a group divider comment).
        replace  if an entry with that name exists, update it in place instead of raising.
        """
        existing = self._find_section(entry.name)
        if existing is not None:
            if not replace:
                raise SigsFileError("signature [%s] already exists" % entry.name)
            existing.entry.__dict__.update({k: v for k, v in entry.__dict__.items()
                                            if k not in ("line", "problems")})
            return existing.entry
        sec = _Section(entry, None, [])
        anchor = None
        if after is not None:
            anchor = self._find_section(after)
            if anchor is None:
                raise SigsFileError("no signature [%s] to insert after" % after)
        else:
            same = [s for s in self._sections() if s.entry.group.lower() == entry.group.lower()]
            anchor = same[-1] if same else None
        if anchor is not None:
            i = self._nodes.index(anchor)
            self._nodes[i + 1:i + 1] = ["", sec]
            return entry
        # Append at the end: blank line, divider when the group changes, then the section.
        while self._nodes and isinstance(self._nodes[-1], str) and not self._nodes[-1].strip():
            self._nodes.pop()
        last = self._sections()[-1].entry.group if self._sections() else None
        if self._nodes:
            self._nodes.append("")
        if entry.group and entry.group != last:
            self._nodes.append(divider(entry.group))
        self._nodes.append(sec)
        return entry

    def insert_comment(self, name: str, lines: list[str]) -> None:
        """Put comment lines directly above the section [name] (each line gets a '; ' prefix
        unless it already starts with ';' or '#'). Used for the explanation block the find wizard
        writes above the entries it adds."""
        s = self._find_section(name)
        if s is None:
            raise SigsFileError("no signature [%s]" % name)
        out = []
        for ln in lines:
            t = ln.rstrip()
            out.append(t if t.startswith((";", "#")) else ("; " + t if t else ";"))
        i = self._nodes.index(s)
        self._nodes[i:i] = out

    def remove(self, name: str) -> SigEntry:
        """Remove a signature (its section and the comments inside it). Surrounding comments and
        dividers stay; a doubled blank line left behind is collapsed."""
        s = self._find_section(name)
        if s is None:
            raise SigsFileError("no signature [%s]" % name)
        i = self._nodes.index(s)
        del self._nodes[i]
        # collapse blank lines that now touch each other
        if 0 < i < len(self._nodes) and isinstance(self._nodes[i - 1], str) and isinstance(self._nodes[i], str):
            if not self._nodes[i - 1].strip() and not self._nodes[i].strip():
                del self._nodes[i]
        return s.entry

    def rename(self, old: str, new: str) -> SigEntry:
        if new.lower() != old.lower() and new in self:
            raise SigsFileError("signature [%s] already exists" % new)
        e = self[old]
        e.name = new
        return e

    # -------------------------------------------------------------- output
    def lines(self) -> list[str]:
        out = []
        for n in self._nodes:
            out.extend(n.render() if isinstance(n, _Section) else [n])
        return out

    def dumps(self) -> str:
        text = self.newline.join(self.lines())
        if self.final_newline and (text or self._nodes):
            text += self.newline
        return ("\ufeff" if self.bom else "") + text

    def save(self, path: str | None = None) -> str:
        """Write atomically (temp file + rename). Returns the path written."""
        path = os.path.abspath(path or self.path or "")
        if not path:
            raise SigsFileError("no path to save to")
        data = self.dumps().encode("utf-8", errors="surrogateescape")
        tmp = path + ".tmp"
        with open(tmp, "wb") as f:
            f.write(data)
        os.replace(tmp, path)
        self.path = path
        self.rebase()
        return path

    def rebase(self) -> None:
        """Make the current state the new baseline: changed sections keep their rendered text as
        their 'original' lines, so later edits only touch the lines they change. Entry objects held
        by callers stay valid."""
        for s in self._sections():
            if not s.changed():
                continue
            rendered = s.render()
            s.header = rendered[0]
            body = []
            for raw in rendered[1:]:
                t = raw.strip()
                key = None
                if t and t[0] not in ";#" and "=" in t:
                    key = t[:t.find("=")].strip().lower()
                body.append((key, raw))
            s.body = body
            s.snapshot = s.entry.fields()
