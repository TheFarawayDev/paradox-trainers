"""Shared helpers: paths, number parsing, hex formatting, aligned tables and CLI plumbing.

Output conventions (all commands follow them, see CONTRACTS.md):
  * plain ASCII only, no colour codes, no emoji;
  * addresses are printed as upper-case hex with a 0x prefix (fmt_addr), padded to 12 digits in tables
    so columns line up for user-space x64 addresses;
  * tabular output goes through print_table so every command lines up the same way;
  * errors go to stderr as "error: <message>" and the process exits with a non-zero code.
"""
from __future__ import annotations

import argparse
import os
import string
import sys
from typing import Iterable, Sequence

# ------------------------------------------------------------------ paths
PACKAGE_DIR = os.path.dirname(os.path.abspath(__file__))
TOOL_ROOT = os.path.dirname(PACKAGE_DIR)                      # tools/paradox-re
WORK_DIR = os.path.join(TOOL_ROOT, ".work")                   # scratch files (gitignored)
SESSIONS_DIR = os.path.join(TOOL_ROOT, "sessions")            # saved scan sessions (gitignored)
NATIVE_DIR = os.path.join(TOOL_ROOT, "native")


def ensure_dir(path: str) -> str:
    os.makedirs(path, exist_ok=True)
    return path


def work_path(*parts: str) -> str:
    """Path under .work/, creating the parent directory."""
    p = os.path.join(WORK_DIR, *parts)
    ensure_dir(os.path.dirname(p))
    return p


# ------------------------------------------------------------------ errors
class ExamplesFormatter(argparse.HelpFormatter):
    """argparse formatter that keeps the line breaks of a description or epilog containing a newline
    (example command lines), and wraps every other text as usual."""

    def _fill_text(self, text, width, indent):
        if "\n" in text:
            return "".join(indent + line for line in text.splitlines(keepends=True))
        return super()._fill_text(text, width, indent)


class ParadoxError(Exception):
    """Base class for expected, user-facing errors (printed without a traceback by the CLI)."""


def die(msg: str, code: int = 2):
    sys.stderr.write("error: %s\n" % msg)
    sys.exit(code)


def warn(msg: str) -> None:
    sys.stderr.write("warning: %s\n" % msg)


# ------------------------------------------------------------------ numbers
def parse_int(text: str | int) -> int:
    """Decimal or 0x-hex integer with optional sign; '_' and '`' separators are ignored
    (WinDbg style 00007ff6`12340000 works)."""
    if isinstance(text, int):
        return text
    t = text.strip().replace("_", "").replace("`", "")
    neg = t.startswith("-")
    if neg or t.startswith("+"):
        t = t[1:]
    if not t:
        raise ValueError("empty number")
    v = int(t[2:], 16) if t[:2].lower() == "0x" else int(t, 10)
    return -v if neg else v


def parse_hex(text: str | int) -> int:
    """Hex number with or without 0x (addresses typed on the command line are always hex)."""
    if isinstance(text, int):
        return text
    t = text.strip().replace("_", "").replace("`", "")
    if t[:2].lower() == "0x":
        t = t[2:]
    if not t or not all(c in string.hexdigits for c in t):
        raise ValueError("bad hex number %r" % text)
    return int(t, 16)


def fmt_hex(v: int, width: int = 0) -> str:
    """0x-prefixed upper-case hex; negative numbers get a leading '-'."""
    if v < 0:
        return "-0x%0*X" % (width, -v)
    return "0x%0*X" % (width, v)


def fmt_addr(v: int) -> str:
    """Address for tables: 0x + 12 hex digits (the x64 user-space width)."""
    return "0x%012X" % v


def fmt_size(n: int) -> str:
    """Human readable byte count: 512 B, 4.0 KiB, 1.5 MiB, 2.3 GiB."""
    if n < 1024:
        return "%d B" % n
    for unit in ("KiB", "MiB", "GiB", "TiB"):
        n /= 1024.0
        if n < 1024 or unit == "TiB":
            return "%.1f %s" % (n, unit)
    return "%d B" % n  # unreachable


def hexdump(data: bytes, base: int = 0, width: int = 16) -> str:
    """Classic hexdump: address, hex bytes, printable ASCII."""
    lines = []
    for off in range(0, len(data), width):
        chunk = data[off:off + width]
        hx = " ".join("%02X" % b for b in chunk).ljust(width * 3 - 1)
        asc = "".join(chr(b) if 32 <= b < 127 else "." for b in chunk)
        lines.append("%s  %s  %s" % (fmt_addr(base + off), hx, asc))
    return "\n".join(lines)


def bytes_to_hex(data: bytes) -> str:
    """'48 8B 05' style."""
    return " ".join("%02X" % b for b in data)


# ------------------------------------------------------------------ tables
def format_table(headers: Sequence[str], rows: Iterable[Sequence[object]],
                 align: str | None = None, indent: int = 0) -> str:
    """Aligned plain-text table.

    headers  column titles
    rows     sequences of cells (converted with str(); None prints as '')
    align    one char per column: 'l' left, 'r' right (default: left for every column)
    indent   spaces before every line

    Layout: header line, a dash rule under each header, then the rows; two spaces between columns.
    """
    rows = [["" if c is None else str(c) for c in r] for r in rows]
    ncol = len(headers)
    for r in rows:
        if len(r) != ncol:
            raise ValueError("table row has %d cells, expected %d" % (len(r), ncol))
    align = (align or "l" * ncol).ljust(ncol, "l")
    widths = [len(h) for h in headers]
    for r in rows:
        for i, c in enumerate(r):
            widths[i] = max(widths[i], len(c))
    pad = " " * indent

    def line(cells):
        out = []
        for i, c in enumerate(cells):
            out.append(c.rjust(widths[i]) if align[i] == "r" else c.ljust(widths[i]))
        return (pad + "  ".join(out)).rstrip()

    out = [line(headers), line(["-" * w for w in widths])]
    out += [line(r) for r in rows]
    return "\n".join(out)


def print_table(headers: Sequence[str], rows: Iterable[Sequence[object]],
                align: str | None = None, indent: int = 0, file=None) -> None:
    print(format_table(headers, rows, align, indent), file=file or sys.stdout)


def print_kv(pairs: Iterable[tuple[str, object]], indent: int = 0, file=None) -> None:
    """'key : value' block with the colons aligned."""
    pairs = [(k, "" if v is None else str(v)) for k, v in pairs]
    if not pairs:
        return
    w = max(len(k) for k, _ in pairs)
    for k, v in pairs:
        print("%s%s : %s" % (" " * indent, k.ljust(w), v), file=file or sys.stdout)


# ------------------------------------------------------------------ CLI plumbing
def run_main(fn, argv=None) -> None:
    """Run a CLI entry point: its int return value is the exit code. ParadoxError prints a one-line
    error, Ctrl+C exits 130, a closed output pipe ('| more') exits quietly."""
    # Redirected output uses the ANSI code page: a path or module name it cannot encode (Greek,
    # CJK, ...) must print as a backslash escape, not end the command with a UnicodeEncodeError.
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(errors="backslashreplace")
        except (AttributeError, ValueError):
            pass
    try:
        rc = fn(argv)
        sys.stdout.flush()
        sys.exit(rc if isinstance(rc, int) else 0)
    except ParadoxError as e:
        die(str(e), 1)
    except KeyboardInterrupt:
        sys.exit(130)
    except OSError as e:
        if isinstance(e, BrokenPipeError) or (e.errno == 22 and _stdout_broken()):
            # the reader of a pipe went away ('| more' quit): stop quietly
            try:
                os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())
            except OSError:
                pass
            sys.exit(0)
        # a file that cannot be read or written (bad --json / -o path, ...): one line, no traceback
        die("%s%s" % (e.strerror or e, ": %s" % e.filename if e.filename else ""), 1)


def _stdout_broken() -> bool:
    """True if writing to stdout fails (Windows reports a closed pipe as EINVAL, errno 22)."""
    try:
        sys.stdout.write("")
        sys.stdout.flush()
        return False
    except OSError:
        return True
