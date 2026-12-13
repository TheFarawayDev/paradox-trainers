"""Check every signature in data/sigs.ini against a game executable - without launching the game.

Each signature is scanned in the exe's code sections and resolved with the same DSL the DLL uses
(see src/core/core.h). The result is a status table:

  OK          exactly one match and the resolve steps worked
  MANUAL      pattern empty / failed, the manual 'rva' override is used instead (check it!)
  NOT FOUND   pattern has no match (the game code changed)
  AMBIGUOUS   pattern has several matches (make it longer)
  BAD RESOLVE single match but the resolve steps fail / point outside the image, or a broken entry

A 'deref' of writable data cannot be followed on disk; such signatures are OK with a note.
Exit code: 0 all required signatures fine, 1 a required signature failed, 2 usage/file error.

Usage:  python -P verify_sigs.py [--exe PATH] [--sigs PATH] [--strict] [--json] [--failed]
"""
from __future__ import annotations

import argparse
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import offsetlib as ol  # noqa: E402

OK, MANUAL, NOT_FOUND, AMBIGUOUS, BAD = "OK", "MANUAL", "NOT FOUND", "AMBIGUOUS", "BAD RESOLVE"
SCAN_LIMIT = 64  # same cap as the DLL


def check(image: ol.Image, e: ol.SigEntry) -> dict:
    """Mirror of sigs::Resolve (src/core/sigs.cpp), evaluated on the exe file."""
    r = {"name": e.name, "group": e.group, "required": e.required, "kind": "value" if e.is_value else "address",
         "status": BAD, "matches": 0, "match_rva": None, "result": None, "deferred": False, "note": ""}
    if e.problems:
        r["note"] = "; ".join(e.problems)
        return r
    uses_rva = any(t.lower() == "rva" for t in e.resolve.split())
    status, note, match, res = BAD, "", None, None

    if e.pattern.strip():
        try:
            hits = image.scan(ol.Pattern(e.pattern), limit=SCAN_LIMIT)
            r["matches"] = len(hits)
            r["match_rva"] = hits[0] if hits else None
            if not hits:
                status, note = NOT_FOUND, "pattern not found"
            elif len(hits) > 1:
                status = AMBIGUOUS
                note = "matches at " + ", ".join("0x%X" % h for h in hits[:4]) + (" ..." if len(hits) > 4 else "")
            else:
                match = hits[0]
        except ol.PatternError as ex:
            note = "invalid pattern: %s" % ex
    elif not uses_rva:
        status, note = NOT_FOUND, "no pattern"

    if uses_rva or match is not None:
        try:
            res = ol.resolve(image, match or 0, e.resolve, e.is_value, e.manual_rva)
            status, note = (MANUAL if uses_rva else OK), res.note
        except ol.ResolveError as ex:
            status, note = BAD, str(ex)

    if not uses_rva and status not in (OK, MANUAL) and e.manual_rva:
        # Manual override when the pattern route failed (same as the DLL).
        res = ol.Resolved(e.manual_rva, e.is_value)
        status, note = MANUAL, "%s; using manual rva" % (note or status.lower())

    r.update(status=status, note=note)
    if res is not None and status in (OK, MANUAL):
        r["result"] = res.value
        r["deferred"] = res.deferred
        if not res.is_value and not res.deferred:
            if not image.in_image(res.value):
                r.update(status=BAD, result=None, note="result RVA 0x%X is outside the image" % res.value)
            elif not note:
                r["note"] = "-> %s" % image.section_name(res.value)
    return r


def fmt_result(r: dict) -> str:
    v = r["result"]
    if v is None:
        return "-"
    if r["deferred"]:  # value/address only known at runtime: v is the RVA that gets dereferenced
        return "deref rva 0x%X" % v
    if r["kind"] == "value":
        return "0x%X (%d)" % (v, v) if v >= 0 else "%d" % v
    return "rva 0x%X" % v


def print_table(rows, image, sigs_path, strict):
    colour = {OK: ol.C.GREEN, MANUAL: ol.C.YELLOW, NOT_FOUND: ol.C.RED, AMBIGUOUS: ol.C.RED, BAD: ol.C.RED}
    print("%sexe%s   %s" % (ol.C.DIM, ol.C.RESET, image.path))
    print("%sbuild%s PE timestamp 0x%08X (%s UTC), %.1f MB" % (
        ol.C.DIM, ol.C.RESET, image.timestamp, time.strftime("%Y-%m-%d %H:%M", time.gmtime(image.timestamp)),
        image.file_size / 2**20))
    print("%ssigs%s  %s\n" % (ol.C.DIM, ol.C.RESET, sigs_path))
    headers = ("NAME", "GROUP", "REQ", "STATUS", "HITS", "RESULT", "NOTE")
    cells = [(r["name"], r["group"] or "-", "yes" if r["required"] else "", r["status"],
              "%d%s" % (r["matches"], "+" if r["matches"] >= SCAN_LIMIT else ""),
              fmt_result(r), r["note"]) for r in rows]
    widths = [max(len(h), *(len(c[i]) for c in cells)) if cells else len(h) for i, h in enumerate(headers)]
    widths[-1] = len(headers[-1])
    line = "  ".join(h.ljust(widths[i]) for i, h in enumerate(headers))
    print(ol.C.BOLD + line.rstrip() + ol.C.RESET)
    print(ol.C.DIM + "-" * min(120, len(line) + 30) + ol.C.RESET)
    for r, c in zip(rows, cells):
        parts = []
        for i, text in enumerate(c):
            pad = text.ljust(widths[i]) if i < len(c) - 1 else text
            if i == 3:
                col = colour[r["status"]]
                if r["status"] == MANUAL and strict and r["required"]:
                    col = ol.C.RED
                pad = col + pad + ol.C.RESET
            elif i == len(c) - 1:
                pad = ol.C.DIM + pad + ol.C.RESET
            parts.append(pad)
        print("  ".join(parts).rstrip())


def is_failure(r: dict, strict: bool) -> bool:
    return r["status"] not in (OK, MANUAL) or (strict and r["status"] == MANUAL)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", default=ol.default_exe(), help="game executable (env %s)" % ol.ENV_EXE)
    ap.add_argument("--sigs", default=ol.default_sigs(), help="signature file (env %s; default data/sigs.ini)"
                    % ol.ENV_SIGS)
    ap.add_argument("--strict", action="store_true", help="treat MANUAL (rva fallback) as a failure")
    ap.add_argument("--json", action="store_true", help="machine-readable output")
    ap.add_argument("--failed", action="store_true", help="only list signatures that are not OK")
    ap.add_argument("--no-color", action="store_true")
    args = ap.parse_args()
    ol.C.enable(False if (args.no_color or args.json) else None)

    image = ol.Image(args.exe)
    entries, warnings = ol.load_sigs(args.sigs)
    t0 = time.time()
    rows = [check(image, e) for e in entries]
    elapsed = time.time() - t0
    failed_required = [r for r in rows if r["required"] and is_failure(r, args.strict)]

    if args.json:
        json.dump({"exe": image.path, "timestamp": image.timestamp, "sigs": os.path.abspath(args.sigs),
                   "warnings": warnings, "results": rows, "ok": not failed_required}, sys.stdout, indent=2)
        print()
        return 1 if failed_required else 0

    shown = [r for r in rows if r["status"] != OK] if args.failed else rows
    print_table(shown, image, os.path.abspath(args.sigs), args.strict)
    for w in warnings:
        print("%swarning:%s %s" % (ol.C.YELLOW, ol.C.RESET, w))
    counts = {}
    for r in rows:
        counts[r["status"]] = counts.get(r["status"], 0) + 1
    summary = ", ".join("%d %s" % (n, s.lower()) for s, n in sorted(counts.items()))
    print("\n%d signatures in %.2fs: %s" % (len(rows), elapsed, summary or "none"))
    if not rows:
        print("%sno signatures in the file%s" % (ol.C.YELLOW, ol.C.RESET))
    if failed_required:
        print("%s%d required signature(s) failed:%s %s" % (ol.C.RED, len(failed_required), ol.C.RESET,
                                                         ", ".join(r["name"] for r in failed_required)))
        print("Fix them with re_query.py (str / fn / sig / ini) or on the in-game Offsets page.")
        return 1
    print("%sall required signatures resolved%s" % (ol.C.GREEN, ol.C.RESET))
    return 0


if __name__ == "__main__":
    ol.run_main(main)
