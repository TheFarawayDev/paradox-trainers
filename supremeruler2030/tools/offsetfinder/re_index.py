"""Build a cross-reference index of SupremeRuler2030.exe for re_query.py.

The index holds functions (from .pdata), ASCII/UTF-16 strings, every rip-relative data reference
and every direct call, so queries like "which code touches this string/global?" are instant.
It is keyed by the exe's PE timestamp: after a game patch a new index is built automatically.

Usage:  python -P re_index.py [--exe PATH] [--out PATH] [--force]
"""
from __future__ import annotations

import argparse
import bisect
import os
import pickle
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import offsetlib as ol  # noqa: E402


def default_index_path(image: ol.Image) -> str:
    env = os.environ.get(ol.ENV_INDEX)
    if env:
        return env
    stem = os.path.splitext(os.path.basename(image.path))[0]
    return os.path.join(ol.DEFAULT_CACHE, "%s_%08X.idx" % (stem, image.timestamp))


def build_index(image: ol.Image, out: str, quiet: bool = False) -> dict:
    import capstone
    from capstone.x86 import X86_OP_IMM, X86_OP_MEM, X86_REG_RIP

    def say(*a):
        if not quiet:
            print(*a, flush=True)

    t0 = time.time()
    funcs = image.functions()
    fstarts = [f[0] for f in funcs]
    say("functions  %d" % len(funcs))

    strings = {}
    for s in image.sections:
        if s.executable:
            continue
        d = image.img[s.va:s.va + s.rsize]
        for m in re.finditer(rb"[\x20-\x7e]{5,}\x00", d):
            strings[s.va + m.start()] = m.group()[:-1].decode()
        for m in re.finditer(rb"(?:[\x20-\x7e]\x00){5,}\x00\x00", d):
            strings.setdefault(s.va + m.start(), "W:" + m.group()[:-2].decode("utf-16le"))
    say("strings    %d" % len(strings))

    def fof(a):
        i = bisect.bisect_right(fstarts, a) - 1
        return fstarts[i] if i >= 0 else 0

    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True
    md.skipdata = True
    refs, calls = {}, {}
    # Linear sweep over every executable section (also catches leaf functions without .pdata).
    for sec in image.sections:
        if not sec.executable:
            continue
        data = image.img[sec.va:sec.va + sec.vsize]
        chunk = 1 << 20
        pos = 0
        last_pct = -1
        while pos < len(data):
            endp = min(len(data), pos + chunk)
            nxt = endp
            for ins in md.disasm(data[pos:endp + 32], sec.va + pos):
                if ins.address >= sec.va + endp:
                    nxt = ins.address - sec.va
                    break
                if ins.id == 0:
                    continue
                for op in ins.operands:
                    if op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP:
                        tgt = ins.address + ins.size + op.mem.disp
                        refs.setdefault(tgt, []).append((ins.address, fof(ins.address)))
                if ins.mnemonic == "call" and ins.operands and ins.operands[0].type == X86_OP_IMM:
                    calls.setdefault(ins.operands[0].imm, []).append((ins.address, fof(ins.address)))
            pos = nxt if nxt > pos else endp
            pct = pos * 100 // len(data)
            if pct // 10 != last_pct // 10:
                last_pct = pct
                say("  %-8s %3d%%  %4ds" % (sec.name, pct, time.time() - t0))

    index = {
        "meta": {"version": ol.INDEX_VERSION, "exe": image.path, "timestamp": image.timestamp,
                 "size": image.file_size},
        "base": image.base, "funcs": funcs, "strings": strings, "refs": refs, "calls": calls,
    }
    os.makedirs(os.path.dirname(os.path.abspath(out)) or ".", exist_ok=True)
    tmp = out + ".tmp"
    with open(tmp, "wb") as f:
        pickle.dump(index, f, protocol=pickle.HIGHEST_PROTOCOL)
    os.replace(tmp, out)
    say("done: %d data refs, %d call targets in %ds -> %s" % (len(refs), len(calls), time.time() - t0, out))
    return index


def read_index(path: str):
    """The pickled index, or None if it is missing, truncated or from an incompatible script version."""
    try:
        with open(path, "rb") as f:
            index = pickle.load(f)
        return index if isinstance(index, dict) else None
    except FileNotFoundError:
        return None
    except Exception as e:  # corrupt / partial file: rebuild instead of crashing
        print("index %s is unreadable (%s)" % (path, e.__class__.__name__), file=sys.stderr)
        return None


def index_matches(index, image: ol.Image) -> bool:
    if not isinstance(index, dict):
        return False
    meta = index.get("meta", {})
    return meta.get("version") == ol.INDEX_VERSION and meta.get("timestamp") == image.timestamp \
        and meta.get("size") == image.file_size


def load_or_build(image: ol.Image, path: str | None, rebuild_ok: bool = True) -> dict:
    """Load the index for this exe; (re)build it when missing or made from a different build."""
    path = path or default_index_path(image)
    index = read_index(path) if os.path.isfile(path) else None
    if index is not None:
        if index_matches(index, image):
            return index
        if not rebuild_ok:
            ol.die("index %s was built from a different game build; run re_index.py --force" % path)
        print("index %s is stale (game was updated) - rebuilding" % path, file=sys.stderr)
    else:
        print("no index yet for this game build - building %s (one-off, a few minutes)" % path,
              file=sys.stderr)
    return build_index(image, path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", default=ol.default_exe(), help="game executable (env %s)" % ol.ENV_EXE)
    ap.add_argument("--out", help="index file (env %s; default tools/offsetfinder/cache/<exe>_<timestamp>.idx)"
                    % ol.ENV_INDEX)
    ap.add_argument("--force", action="store_true", help="rebuild even if an up-to-date index exists")
    args = ap.parse_args()
    image = ol.Image(args.exe)
    out = args.out or default_index_path(image)
    if not args.force and os.path.isfile(out) and index_matches(read_index(out), image):
        print("index is up to date: %s  (use --force to rebuild)" % out)
        return
    print("indexing %s (PE timestamp %08X, %.1f MB)" % (image.path, image.timestamp, image.file_size / 2**20))
    build_index(image, out)


if __name__ == "__main__":
    ol.run_main(main)
