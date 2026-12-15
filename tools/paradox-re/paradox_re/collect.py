"""'paradox-re collect': everything a developer (or an AI assistant) needs to start a trainer for a
game, packed into one zip the user can attach to a chat.

    paradox-re collect --exe "C:\\Games\\My Game\\MyGame.exe"      static: the game need not run
    paradox-re collect -p MyGame.exe                              live too: module list, cheats check -p
    paradox-re collect --profile mygame --preview                 show what would be packed, write nothing

The zip (paradox-collect-<game>-<yyyymmdd-hhmm>.zip) holds REPORT.md (readable summary with a
"What to do next" checklist), game.json (the same facts as data) and, when available, modules.txt,
the profile's sigs.ini / trainer.json, sessions/*.json (scan, pointer, trace and find results),
write_sites.txt (hex + disassembly + suggested signatures), engine metadata (unity_types.txt,
unity_candidates.txt) and strings of interest (strings.txt, rtti_classes.txt).

Privacy (the user shares the file): no process memory dumps (only the addresses and values of scan
results, and a few dozen code bytes around each write site, read from the exe on disk), every path
is rewritten (<GAME> = install folder, <USER> = the user's profile folder, <REPO> = this
repository), the user name, the machine name, Steam account ids and e-mail addresses are replaced,
no environment variables, and no file contents other than the files listed above.

Live attach is refused when an anti-cheat product is found (files in the install folder, or a
module of the running process); the static facts are still collected.

API: collect(exe=..., pid=..., proc=..., profile=..., find_result=..., out=..., preview=...) -> Bundle
"""
from __future__ import annotations

import datetime
import io
import json
import os
import re
import sys
import time
import zipfile
import zlib
from dataclasses import dataclass, field

from . import __version__
from .util import SESSIONS_DIR, TOOL_ROOT, ParadoxError, fmt_hex, fmt_size, print_table, warn

DEFAULT_MAX_MB = 10.0
SCAN_RESULTS = 20             # addresses listed per scan session
PATHS_LISTED = 20             # pointer paths listed per file
MAX_SITES = 12                # write sites disassembled
UNITY_TYPES = 4000            # types in unity_types.txt
UNITY_CANDIDATES = 200
STRINGS = 300
RTTI = 3000
COMMON_NAMES = {"user", "admin", "administrator", "owner", "game", "player", "test", "default", "public",
                "guest", "home", "users", "steam", "windows", "dev", "pc"}


class CollectError(ParadoxError):
    pass


# ================================================================== privacy
def _sep_regex(path: str) -> str:
    """Regex for a path that matches it with / or \\ (or doubled \\\\) separators."""
    parts = [p for p in re.split(r"[\\/]+", path.rstrip("\\/")) if p]
    return r"[\\/]+".join(re.escape(p) for p in parts)


class Scrubber:
    """Rewrites text so it can be shared: install folder -> <GAME>, this repository -> <REPO>, the
    user's profile folder and any C:\\Users\\<name> -> <USER>, the user and machine names, Steam
    account ids, Steam userdata folders and e-mail addresses."""

    def __init__(self, game_root: str | None = None, *, home: str | None = None, user: str | None = None,
                 machine: str | None = None, repo: str | None = None):
        self.rules: list[tuple[re.Pattern, str]] = []
        home = home if home is not None else os.path.expanduser("~")
        user = user if user is not None else (os.environ.get("USERNAME") or os.environ.get("USER")
                                              or os.path.basename(home.rstrip("\\/")))
        machine = machine if machine is not None else os.environ.get("COMPUTERNAME", "")
        repo = repo if repo is not None else os.path.dirname(os.path.dirname(TOOL_ROOT))
        roots = []
        if game_root:
            roots.append((game_root, "<GAME>"))
        if repo:
            roots.append((repo, "<REPO>"))
        if home and len(home.rstrip("\\/")) > 3:
            roots.append((home, "<USER>"))
        # most specific first: a game installed under the profile folder must become <GAME>
        for path, tag in sorted(roots, key=lambda r: -len(r[0])):
            rx = _sep_regex(os.path.abspath(path))
            if rx:
                self.rules.append((re.compile(r"(?i)" + rx + r"(?![A-Za-z0-9_])"), tag))
        self.rules.append((re.compile(r"(?i)\b([A-Za-z]:[\\/]+(?:Documents and Settings|Users)[\\/]+)"
                                      r"(?!<USER>)[^\\/\s\"'<>|:*?]+"), r"\1<USER>"))
        for name, tag in ((user, "<USER>"), (machine, "<MACHINE>")):
            if name and len(name) >= 3 and name.lower() not in COMMON_NAMES:
                self.rules.append((re.compile(r"(?i)(?<![A-Za-z0-9])" + re.escape(name) + r"(?![A-Za-z0-9])"), tag))
        self.rules.append((re.compile(r"\b7656119\d{10}\b"), "<STEAMID>"))
        self.rules.append((re.compile(r"(?i)(userdata[\\/]+)\d+"), r"\1<ID>"))
        self.rules.append((re.compile(r"(?i)\b(steamid|accountid|lastowner|account_id)(\W{1,4})\d{5,}"), r"\1\2<ID>"))
        self.rules.append((re.compile(r"\b[A-Za-z0-9._%+-]+@[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)*\.[A-Za-z]{2,}\b"),
                           "<EMAIL>"))

    def text(self, s: str) -> str:
        for rx, rep in self.rules:
            s = rx.sub(rep, s)
        return s

    def obj(self, o):
        """Scrub every string in a JSON-like structure (keys too)."""
        if isinstance(o, str):
            return self.text(o)
        if isinstance(o, dict):
            return {self.text(str(k)): self.obj(v) for k, v in o.items()}
        if isinstance(o, (list, tuple)):
            return [self.obj(v) for v in o]
        return o

    def path(self, p: str | None) -> str:
        """A path for the bundle: scrubbed, with forward slashes."""
        if not p:
            return ""
        return self.text(os.path.abspath(p)).replace("\\", "/")


def ascii_text(s: str) -> str:
    """Plain ASCII (the report is ASCII like every Paradox RE output)."""
    import unicodedata
    s = s.replace("\u00ae", "(R)").replace("\u2122", "(TM)").replace("\u00a9", "(C)")
    s = unicodedata.normalize("NFKD", s)
    return s.encode("ascii", "replace").decode("ascii")


# ================================================================== the bundle
@dataclass
class Part:
    name: str                 # path inside the zip
    data: bytes
    priority: int = 0         # optional parts with lower priority are dropped first to fit --max-mb
    optional: bool = True
    note: str = ""

    @property
    def size(self) -> int:
        return len(self.data)


@dataclass
class Bundle:
    path: str                                   # zip path (would-be path with preview)
    parts: list = field(default_factory=list)
    omitted: list = field(default_factory=list)  # (name, reason)
    facts: dict = field(default_factory=dict)    # game.json content
    report: str = ""
    written: bool = False
    size: int = 0                                # zip size (or estimate with preview)

    def part(self, name: str) -> Part | None:
        return next((p for p in self.parts if p.name == name), None)


def _md_cell(v) -> str:
    return str("" if v is None else v).replace("|", "\\|").replace("\n", " ")


def md_table(headers, rows) -> str:
    out = ["| " + " | ".join(headers) + " |", "| " + " | ".join("---" for _ in headers) + " |"]
    for r in rows:
        out.append("| " + " | ".join(_md_cell(c) for c in r) + " |")
    return "\n".join(out)


def _ts_text(ts: int) -> str:
    try:
        dt = datetime.datetime.fromtimestamp(ts, datetime.timezone.utc)
    except (OverflowError, OSError, ValueError):
        return "0x%08X" % ts
    text = "0x%08X (%s UTC)" % (ts, dt.strftime("%Y-%m-%d %H:%M"))
    if dt.year < 2000 or dt > datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(days=2):
        text += ", not a real date (reproducible build hash)"
    return text


# ================================================================== the target
def _image_path(pid: int) -> str | None:
    """Full exe path of a process, with only PROCESS_QUERY_LIMITED_INFORMATION (no memory access)."""
    import ctypes
    from ctypes import wintypes as wt
    from . import winapi as w
    h = w.OpenProcess(w.PROCESS_QUERY_LIMITED_INFORMATION, False, int(pid))
    if not h:
        return None
    try:
        buf = ctypes.create_unicode_buffer(32768)
        n = wt.DWORD(len(buf))
        if w.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(n)):
            return buf.value
        return None
    finally:
        w.CloseHandle(h)


def _resolve_pid(spec) -> tuple[int, str]:
    from .process import ProcessError, find_pids, process_name
    t = str(spec).strip()
    if t.isdigit():
        pid = int(t)
    else:
        pids = find_pids(t)
        if not pids:
            raise CollectError("no running process named %s (start the game, or use --exe for static data)" % t)
        if len(pids) > 1:
            raise CollectError("%d processes named %s (pids %s); pass a pid" % (len(pids), t, ", ".join(map(str, pids))))
        pid = pids[0]
    name = process_name(pid)
    if name is None:
        raise ProcessError("no process with pid %d" % pid)
    return pid, name


def _match_profile(exe: str | None, process: str | None):
    from . import profiles
    names = {n.lower() for n in (os.path.basename(exe) if exe else None, process) if n}
    for p in profiles.list_profiles():
        if p.process and p.process.lower() in names:
            return p
    return None


# ================================================================== pieces
def exe_facts(info, sc: Scrubber) -> dict:
    v = {k: ascii_text(val) for k, val in info.version.items() if val}
    return {"file": sc.path(info.path), "name": os.path.basename(info.path), "size": info.size,
            "size_text": fmt_size(info.size), "machine": info.machine_name, "bits": info.bits,
            "pe_format": "PE32+" if info.bits == 64 else "PE32", "subsystem": info.subsystem_name,
            "pe_timestamp": "0x%08X" % info.timestamp, "pe_timestamp_text": _ts_text(info.timestamp),
            "size_of_image": "0x%X" % info.size_of_image, "image_base": "0x%X" % info.image_base,
            "entry_rva": "0x%X" % info.entry_rva, "version": v, "fixed_version": dict(info.fixed_version),
            "pdb": sc.text(info.pdb) if info.pdb else None, "dotnet": info.is_dotnet,
            "exports": info.exports,
            "sections": [{"name": s.name, "rva": "0x%X" % s.va, "vsize": "0x%X" % s.vsize, "raw_size": "0x%X" % s.rsize,
                          "flags": s.flags} for s in info.sections]}


def _list_dir(path: str, sc: Scrubber, limit: int = 200) -> list[dict]:
    out = []
    try:
        entries = sorted(os.scandir(path), key=lambda e: e.name.lower())
    except OSError:
        return out
    for e in entries[:limit]:
        try:
            if e.is_dir(follow_symlinks=False):
                out.append({"name": sc.text(e.name) + "/", "size": None})
            else:
                out.append({"name": sc.text(e.name), "size": e.stat().st_size})
        except OSError:
            continue
    return out


def live_facts(proc, exe_info, sc: Scrubber) -> dict:
    """Module list and build check of a running process (read only). Paths are kept only for modules
    inside the game folder; Windows and other modules (overlays, tools) are listed by name."""
    sysroot = os.path.normcase(os.environ.get("SystemRoot", r"C:\Windows")) + os.sep
    mods = []
    for m in proc.modules():
        path = sc.path(m.path) if m.path else ""
        system = os.path.normcase(m.path or "").startswith(sysroot)
        where = "system" if system else ("game" if path.startswith("<GAME>") else "other")
        mods.append({"name": m.name, "base": "0x%X" % m.base, "size": "0x%X" % m.size, "system": system,
                     "where": where, "path": path if where == "game" else None})
    out = {"process": proc.name, "modules": mods, "module_count": len(mods)}
    try:
        main = proc.main_module
        hdr = proc.try_read(main.base, 0x400)
        if hdr and hdr[:2] == b"MZ":
            import struct
            e = struct.unpack_from("<I", hdr, 0x3C)[0]
            if e + 12 <= len(hdr):
                ts = struct.unpack_from("<I", hdr, e + 8)[0]
                out["main_module"] = main.name
                out["pe_timestamp"] = "0x%08X" % ts
                if exe_info is not None and os.path.basename(exe_info.path).lower() == main.name.lower():
                    out["matches_disk"] = ts == exe_info.timestamp
    except ParadoxError:
        pass
    return out


def cheats_check(cheat_path: str, exe: str | None, proc, sc: Scrubber) -> dict:
    """The checks of 'cheats check' as data: validation problems, signatures resolved against the
    exe on disk and, with a process, every value read live (read only)."""
    from . import cheatfile as cfm
    out: dict = {"file": sc.path(cheat_path)}
    cf = cfm.CheatFile.load(cheat_path)
    sigs, err = cfm._load_sigs(cf)
    problems = cfm.validate(cf.doc, sigs, sigs_error=err)
    structural = any(p.level == "error" for p in cfm.validate_structure(cf.doc))
    out["values"] = len(cf.values) if isinstance(cf.doc.get("values"), dict) else 0
    out["cheats"] = len(cf.cheats) if isinstance(cf.doc.get("cheats"), list) else 0
    out["value_names"] = sorted(cf.values) if isinstance(cf.doc.get("values"), dict) else []
    out["static"] = []
    out["live"] = []
    if not structural and sigs is not None and exe and os.path.basename(exe).lower() == (cf.module or "").lower():
        note = cfm._build_note(cf, exe)
        if note:
            problems.append(note)
        rows, probs = cfm.resolve_static(cf, sigs, exe)
        problems += probs
        out["static"] = [dict(zip(("signature", "kind", "status", "result", "used_by"), r)) for r in rows]
    elif not structural and sigs is not None and exe:
        out["static_note"] = "not resolved: the cheat file's module is %s, the exe is %s" % (
            cf.module, os.path.basename(exe))
    if proc is not None and not structural and sigs is not None:
        try:
            rows, probs, _cur = cfm.evaluate_live(cf, sigs, proc)
            problems += probs
            out["live"] = [dict(zip(("value", "type", "address", "symbol", "current"), r)) for r in rows]
        except ParadoxError as e:
            problems.append(cfm.Problem("error", "game", str(e)))
    out["errors"] = [str(p) for p in problems if p.level == "error"]
    out["warnings"] = [str(p) for p in problems if p.level != "error"]
    return sc.obj(out)


def _matches_game(process: str, names: set[str]) -> bool:
    return bool(process) and process.lower() in names


def gather_sessions(names: set[str], root: str | None = None) -> list[dict]:
    """Saved results for the game (process name in 'names'): scan sessions, pointer path files,
    access traces (sessions/traces) and find wizard records (sessions/finds)."""
    from .engine import walk_limited
    root = root or SESSIONS_DIR
    out: list[dict] = []
    if not os.path.isdir(root):
        return out
    try:
        from .scan import list_sessions
        for s in list_sessions(root):
            if not _matches_game(s.process, names):
                continue
            try:
                res = s.results(limit=SCAN_RESULTS) if s.mode == "list" else []
            except (ParadoxError, OSError):
                res = []
            vt = s.vtype
            out.append({"kind": "scan", "name": s.name, "process": s.process, "type": vt.short, "count": s.count,
                        "mode": s.mode, "created": s._meta.get("created"), "updated": s._meta.get("updated"),
                        "history": [{"scan": h.get("scan"), "text": h.get("text"), "count": h.get("count")}
                                    for h in s.history],
                        "results": [{"address": "0x%X" % a, "value": vt.format(v)} for a, v in res],
                        "note": "addresses are from that process run (they change when the game restarts)"})
    except ImportError:
        pass
    from .pointers import PATHS_FORMAT, load_paths
    for d, _dirs, files in walk_limited(root, 3, 20000):
        for n in files:
            p = os.path.join(d, n)
            low = n.lower()
            if not low.endswith(".json") or low == "session.json":
                continue
            try:
                if os.path.getsize(p) > 64 << 20:
                    continue
                with open(p, "r", encoding="utf-8") as f:
                    doc = json.load(f)
            except (OSError, ValueError):
                continue
            if not isinstance(doc, dict):
                continue
            rel = os.path.relpath(p, root).replace("\\", "/")
            if doc.get("format") == PATHS_FORMAT:
                meta = doc.get("meta") or {}
                if not _matches_game(str(meta.get("process", "")), names):
                    continue
                try:
                    paths, meta = load_paths(p)
                except ParadoxError:
                    continue
                keep = {k: meta[k] for k in ("process", "address", "type", "value", "rescanned", "created", "max_depth",
                                              "max_offset") if k in meta}
                out.append({"kind": "pointers", "name": rel, "meta": keep, "count": len(paths),
                            "paths": [x.text() for x in paths[:PATHS_LISTED]]})
            elif doc.get("format") == "paradox-re-find":
                r = doc.get("result") or {}
                if not _matches_game(str(r.get("process", "")), names):
                    continue
                out.append(_find_summary(rel, doc))
            elif isinstance(doc.get("hits"), list) and "mode" in doc and "address" in doc:
                if not _matches_game(str(doc.get("process", "")), names):
                    continue
                out.append(_trace_summary(rel, doc))
    return out


def _hit_summary(h: dict) -> dict:
    keep = ("module", "rva", "symbol", "text", "access", "count", "operand", "struct_offset", "rip_relative",
            "function_rva", "method")
    d = {k: h.get(k) for k in keep if h.get(k) is not None}
    for k in ("rva", "function_rva"):
        if isinstance(d.get(k), int):
            d[k] = "0x%X" % d[k]
    if isinstance(d.get("struct_offset"), int):
        d["struct_offset"] = ("-0x%X" % -d["struct_offset"]) if d["struct_offset"] < 0 else "0x%X" % d["struct_offset"]
    ctx = h.get("context") or []
    if ctx:
        d["context"] = [("=> " if c.get("current") else "   ") + str(c.get("text", "")) for c in ctx]
    return d


def _trace_summary(rel: str, doc: dict) -> dict:
    addr = doc.get("address")
    return {"kind": "trace", "name": rel, "process": doc.get("process"),
            "address": ("0x%X" % addr) if isinstance(addr, int) else addr, "size": doc.get("size"),
            "mode": doc.get("mode"), "total_hits": doc.get("total_hits"),
            "hits": [_hit_summary(h) for h in doc.get("hits", [])[:30] if isinstance(h, dict)]}


def _find_summary(rel: str, doc: dict) -> dict:
    r = doc.get("result") or {}
    entries = [{k: e.get(k) for k in ("role", "name", "kind", "pattern", "resolve", "expected", "status", "state")}
               for e in r.get("entries", []) if isinstance(e, dict)]
    return {"kind": "find", "name": rel, "saved": doc.get("saved"), "value": r.get("name"), "type": r.get("type"),
            "process": r.get("process"), "module": r.get("module"), "address": r.get("address"),
            "expression": r.get("expression"), "pointer_path": r.get("pointer_path"), "ok": r.get("ok"),
            "written": r.get("written"), "location": r.get("location"), "entries": entries,
            "hit": _hit_summary(r["hit"]) if isinstance(r.get("hit"), dict) else None,
            "cheat_value": r.get("cheat_value"), "notes": r.get("notes", [])}


def _module_file(module: str, exe: str, root: str) -> str | None:
    from .engine import walk_limited
    if not module:
        return None
    if module.lower() == os.path.basename(exe).lower():
        return exe
    for d, _dirs, files in walk_limited(os.path.dirname(exe), 2, 3000):
        for n in files:
            if n.lower() == module.lower():
                return os.path.join(d, n)
    if root and os.path.normcase(root) != os.path.normcase(os.path.dirname(exe)):
        for d, _dirs, files in walk_limited(root, 4, 6000):
            for n in files:
                if n.lower() == module.lower():
                    return os.path.join(d, n)
    return None


def write_site(img, rva: int, *, before: int = 24, after: int = 24) -> dict:
    """Hex and disassembly of the code around one instruction of an image on disk (x64)."""
    lo = max(rva - before, 0)
    hi = min(rva + after, img.size_of_image)
    data = img.read(lo, hi - lo)
    hex_lines = []
    for off in range(0, len(data), 16):
        chunk = data[off:off + 16]
        hex_lines.append("%08X  %s" % (lo + off, " ".join("%02X" % b for b in chunk)))
    asm = []
    note = ""
    try:
        import capstone
        md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        fn = img.function_of(rva)
        start = fn[0] if fn and rva - fn[0] <= 0x4000 else _sync_start(md, img, rva, lo)
        if start == rva:
            note = "function start unknown: decoded from the instruction"
        elif not fn:
            note = "function start unknown: the lines before the site are decoded from a guessed start"
        code = img.read(start, min(hi + 16, img.size_of_image) - start)
        for addr, size, mnem, ops in md.disasm_lite(code, start):
            if addr + size <= lo:
                continue
            if addr >= hi:
                break
            raw = img.read(addr, size)
            asm.append("%s %08X  %-30s %s %s" % ("=>" if addr == rva else "  ", addr,
                                                 " ".join("%02X" % b for b in raw), mnem, ops))
    except ImportError:
        note = "capstone is not installed: no disassembly"
    except ParadoxError as e:
        note = str(e)
    return {"rva": "0x%X" % rva, "range": "0x%X-0x%X" % (lo, hi), "hex": hex_lines, "disasm": asm, "note": note}


def _sync_start(md, img, rva: int, lo: int) -> int:
    """Earliest start in [lo - 16, rva) whose linear decode lands exactly on rva (x86 decoding
    synchronises after a few instructions), else rva."""
    for start in range(max(lo - 16, 0), rva):
        try:
            code = img.read(start, rva - start + 16)
        except ParadoxError:
            continue
        addr_end = start
        for addr, size, mnem, _ops in md.disasm_lite(code, start):
            if addr >= rva or mnem in ("int3", "(bad)"):
                break
            addr_end = addr + size
        else:
            continue
        if addr_end == rva and start < rva:
            return start
    return rva


def collect_sites(sessions: list[dict], exe: str, root: str, *, sigs: bool = True) -> list[dict]:
    """Write sites (instructions from finds and traces): hex + disasm + a suggested signature,
    read from the module file on disk."""
    from .pe import PEImage
    seen = set()
    sites = []
    for s in sessions:
        hits = []
        if s["kind"] == "find" and s.get("hit"):
            hits = [(s["hit"], s.get("value"))]
        elif s["kind"] == "trace":
            hits = [(h, None) for h in s.get("hits", []) if h.get("access", "write") == "write"]
        for h, label in hits:
            module, rva = h.get("module"), h.get("rva")
            if not module or rva is None:
                continue
            try:
                rva_i = int(str(rva), 16) if isinstance(rva, str) else int(rva)
            except ValueError:
                continue
            key = (module.lower(), rva_i)
            if key in seen:
                continue
            seen.add(key)
            sites.append({"module": module, "rva": rva_i, "text": h.get("text", ""), "label": label,
                          "from": s["name"]})
    out = []
    images: dict = {}
    for site in sites[:MAX_SITES]:
        path = _module_file(site["module"], exe, root)
        rec = {"module": site["module"], "rva": "0x%X" % site["rva"], "instruction": site["text"],
               "value": site["label"], "from": site["from"]}
        if path is None:
            rec["note"] = "module file not found on disk"
            out.append(rec)
            continue
        try:
            img = images.get(path) or PEImage.from_file(path)
            images[path] = img
        except ParadoxError as e:
            rec["note"] = str(e)
            out.append(rec)
            continue
        rec.update(write_site(img, site["rva"]))
        if sigs:
            try:
                from .sigmaker import make_signature
                c = make_signature(img, site["rva"], want="auto")
                name = re.sub(r"\W+", "_", "%s_site" % (site["label"] or "value_%X" % site["rva"])).strip("_")
                rec["signature"] = {"pattern": c.pattern, "resolve": c.resolve, "kind": c.kind,
                                    "result": c.result_text(), "ini": c.to_ini(name, "Collect")}
            except Exception as e:      # a signature is a bonus; never fail the bundle for it
                rec["signature_error"] = str(e)
        out.append(rec)
    if len(sites) > MAX_SITES:
        out.append({"note": "%d more write sites not shown" % (len(sites) - MAX_SITES)})
    return out


def format_sites(sites: list[dict]) -> str:
    lines = []
    for s in sites:
        if "module" not in s:
            lines.append(s.get("note", ""))
            continue
        lines.append("== %s+%s  %s%s" % (s["module"], s["rva"], s.get("instruction", ""),
                                          ("  (value %s)" % s["value"]) if s.get("value") else ""))
        if s.get("note"):
            lines.append("note: " + s["note"])
        if s.get("hex"):
            lines.append("hex (RVA):")
            lines += ["  " + x for x in s["hex"]]
        if s.get("disasm"):
            lines.append("disassembly (RVA):")
            lines += ["  " + x for x in s["disasm"]]
        if s.get("signature"):
            lines.append("suggested signature (verified against the exe on disk):")
            lines += ["  " + x for x in s["signature"]["ini"].rstrip().splitlines()]
        elif s.get("signature_error"):
            lines.append("no signature: " + s["signature_error"])
        lines.append("")
    return "\n".join(lines)


# ================================================================== main entry
def collect(*, exe: str | None = None, pid=None, proc=None, profile=None, find_result: dict | None = None,
            out: str | None = None, preview: bool = False, max_mb: float = DEFAULT_MAX_MB, strings: bool = True,
            sigs: bool = True, sessions_dir: str | None = None, log=None) -> Bundle:
    """Build the bundle. exe: the game's exe on disk; pid: a pid or process name (live facts); proc:
    an already open Process (the wizard's). profile: a profiles.Profile (default: --profile, else one
    whose process matches). preview: build everything but write nothing."""
    from .engine import detect, find_anticheat, steam_info
    from .peinfo import PEInfo, rtti_classes, strings_of_interest

    def say(msg: str) -> None:
        if log is not None:
            log(msg)

    notes: list[str] = []
    live: dict | None = None
    live_refused = ""
    own_proc = None
    process_name = None
    pid_i = None
    if proc is not None:
        process_name, pid_i = proc.name, proc.pid
        exe = exe or proc.path
    elif pid is not None:
        pid_i, process_name = _resolve_pid(pid)
        from .process import check_allowed
        check_allowed(pid_i, process_name)
        path = _image_path(pid_i)
        if exe is None:
            if not path:
                raise CollectError("cannot get the exe path of pid %d (%s); pass --exe" % (pid_i, process_name))
            exe = path
    if exe is None:
        prof = profile
        if prof is None:
            from . import profiles
            prof = profiles.active()
        exe = prof.exe if prof is not None else None
    if not exe:
        raise CollectError("collect needs --exe PATH, -p PROCESS or a --profile with an exe")
    exe = os.path.abspath(exe)
    if not os.path.isfile(exe):
        raise CollectError("exe not found: %s" % exe)
    if profile is None:
        from . import profiles
        profile = profiles.active() or _match_profile(exe, process_name)

    say("reading %s" % os.path.basename(exe))
    info = PEInfo.load(exe)
    try:
        eng = detect(exe, peinfo=info)
        root = eng.root
        sc = Scrubber(root)
        steam = steam_info(exe, root)

        # ---- live (anti-cheat first: no memory access when one is installed or loaded)
        if pid_i is not None:
            if eng.anticheat:
                live_refused = "anti-cheat files in the install folder (%s)" % ", ".join(sorted({p for p, _ in eng.anticheat}))
            else:
                try:
                    if proc is None:
                        from .process import Process
                        own_proc = Process.open(pid_i)          # read only
                    p = proc or own_proc
                    mods = [m.name for m in p.modules()]
                    ac = find_anticheat("", mods)
                    if ac:
                        live_refused = "anti-cheat module loaded (%s)" % ", ".join(sorted({x for x, _ in ac}))
                        eng.anticheat += ac
                        if own_proc is not None:
                            own_proc.close()
                            own_proc = None
                    else:
                        say("reading the module list of %s (read only)" % p.name)
                        live = live_facts(p, info, sc)
                except ParadoxError as e:
                    live_refused = "cannot open the process: %s" % e
        live_proc = (proc or own_proc) if live is not None else None

        # ---- profile, cheat file
        prof_facts = None
        check = None
        files_parts: list[Part] = []
        if profile is not None:
            prof_facts = {"name": profile.name, "title": profile.title, "process": profile.process,
                          "module": profile.module, "exe": sc.path(profile.exe), "sigs": sc.path(profile.sigs),
                          "cheats": sc.path(profile.cheats), "file": sc.path(profile.path),
                          "exe_found": bool(profile.exe and os.path.isfile(profile.exe)),
                          "sigs_found": bool(profile.sigs and os.path.isfile(profile.sigs))}
            try:
                with open(profile.path, "r", encoding="utf-8", errors="replace") as f:
                    files_parts.append(Part("profile.toml", sc.text(f.read()).encode("utf-8"), 70))
            except OSError:
                pass
            if profile.sigs and os.path.isfile(profile.sigs):
                from .sigsfile import SigsFile
                try:
                    sf = SigsFile.load(profile.sigs)
                    prof_facts["sig_entries"] = [{"name": e.name, "group": e.group, "kind": e.kind,
                                                  "required": e.required} for e in sf]
                except ParadoxError as e:
                    prof_facts["sigs_error"] = str(e)
                with open(profile.sigs, "r", encoding="utf-8", errors="replace") as f:
                    files_parts.append(Part("sigs.ini", sc.text(f.read()).encode("utf-8"), 90))
            cheat_path = profile.cheats or (os.path.join(os.path.dirname(profile.sigs), "trainer.json")
                                            if profile.sigs else None)
            if cheat_path and os.path.isfile(cheat_path):
                with open(cheat_path, "r", encoding="utf-8", errors="replace") as f:
                    files_parts.append(Part("trainer.json", sc.text(f.read()).encode("utf-8"), 90))
                say("checking the cheat file")
                try:
                    check = cheats_check(cheat_path, exe, live_proc, sc)
                except ParadoxError as e:
                    check = {"file": sc.path(cheat_path), "errors": [str(e)], "warnings": []}

        # ---- sessions
        names = {os.path.basename(exe).lower()}
        if process_name:
            names.add(process_name.lower())
        if profile is not None and profile.process:
            names.add(profile.process.lower())
        if eng.files.get("shipping_exe"):
            names.add(os.path.basename(eng.files["shipping_exe"]).lower())
        say("looking for saved sessions")
        sessions = gather_sessions(names, sessions_dir or SESSIONS_DIR)
        if find_result is not None:
            sessions.insert(0, _find_summary("(this find run)", {"result": find_result,
                                                                 "saved": time.strftime("%Y-%m-%d %H:%M")}))
        sessions = sc.obj(sessions)
        sites = []
        if any(s["kind"] in ("find", "trace") for s in sessions):
            say("disassembling write sites")
            sites = collect_sites(sessions, eng.files.get("shipping_exe") or exe, root, sigs=sigs)

        # ---- engine metadata
        unity = None
        managed = eng.files.get("assembly_csharp") or (exe if eng.engine in (".NET", "XNA/FNA/MonoGame (.NET)")
                                                       and info.is_dotnet else None)
        meta_parts: list[Part] = []
        if managed:
            say("reading the .NET metadata of %s" % os.path.basename(managed))
            from .dotnet import Assembly, cheat_candidates, format_types
            try:
                asm = Assembly.from_file(managed)
                text, left = format_types(asm.types, max_types=UNITY_TYPES)
                cands = cheat_candidates(asm.types, UNITY_CANDIDATES)
                unity = {"assembly": sc.path(managed), "name": asm.name, "types": len(asm.types),
                         "types_listed_left_out": left,
                         "candidates": [c.to_dict() for c in cands]}
                head = "# Types of %s (%d types%s). Fields: type, name, [static/const].\n" % (
                    os.path.basename(managed), len(asm.types),
                    ", %d more left out" % left if left else "")
                meta_parts.append(Part("unity_types.txt", (head + ascii_text(text)).encode("ascii"), 40))
                cl = ["%5d  %-40s %-28s %-12s %s" % (c.score, c.type.full_name, c.field.display_name, c.field.type,
                                                     c.reason) for c in cands]
                meta_parts.append(Part("unity_candidates.txt", ascii_text(
                    "# Likely cheat fields, best first: SCORE CLASS FIELD TYPE WHY\n" + "\n".join(cl) + "\n"
                ).encode("ascii"), 60))
            except ParadoxError as e:
                unity = {"assembly": sc.path(managed), "error": str(e)}

        str_parts: list[Part] = []
        strings_top, rtti_top = [], []
        if strings:
            say("looking for strings of interest")
            try:
                found = strings_of_interest(info, STRINGS)
                strings_top = [s for s, _ in found[:40]]
                if found:
                    str_parts.append(Part("strings.txt", ascii_text(
                        "# Identifier-like strings in %s that contain a cheat word (score, text)\n"
                        % os.path.basename(exe) + "\n".join("%3d  %s" % (sc_, sc.text(s)) for s, sc_ in found)
                        + "\n").encode("ascii"), 20))
                rtti = rtti_classes(info, RTTI)
                rtti_top = rtti[:40]
                if rtti and len(rtti) > 1:
                    str_parts.append(Part("rtti_classes.txt", ascii_text(
                        "# C++ class names from MSVC RTTI in %s\n" % os.path.basename(exe) + "\n".join(rtti) + "\n"
                    ).encode("ascii"), 30))
            except ParadoxError as e:
                notes.append("strings not read: %s" % e)

        # ---- facts
        game_name = _game_name(profile, steam, info, exe)
        imports = sorted(set(list(info.imports) + list(info.delay_imports)), key=str.lower)
        facts = {
            "format": "paradox-collect", "version": 1, "created": time.strftime("%Y-%m-%d %H:%M"),
            "tool": "paradox-re %s" % __version__, "mode": "static + live" if live else "static",
            "game": {"name": game_name, "exe": sc.path(exe), "install_root": "<GAME>",
                     "process": process_name or os.path.basename(exe), "steam": steam},
            "exe": exe_facts(info, sc),
            "imports": {"dlls": imports, "summary": eng.details.get("imports", {}),
                        "function_count": sum(len(v) for v in info.imports.values())},
            "engine": sc.obj({k: v for k, v in eng.to_dict().items() if k not in ("anticheat",)}),
            "anticheat": {"found": sc.obj([{"product": p, "file": f} for p, f in eng.anticheat]),
                          "live_refused": live_refused or None},
            "exe_folder": _list_dir(os.path.dirname(exe), sc),
            "profile": prof_facts, "cheats_check": check, "live": live,
            "sessions": sessions, "write_sites": sites, "unity": unity,
            "strings_top": [sc.text(s) for s in strings_top], "rtti_top": rtti_top, "notes": notes,
        }
        facts["next_steps"] = next_steps(facts, eng, profile)
        facts = sc.obj(facts)                      # once more over everything (idempotent)
    finally:
        info.close()
        if own_proc is not None:
            own_proc.close()

    # ---- parts
    parts: list[Part] = []
    if live:
        lines = ["# Modules of %s: base, size, name, location (path only inside the game folder)" % live["process"]]
        for m in live["modules"]:
            lines.append("%-16s %-10s %-36s %s" % (m["base"], m["size"], m["name"], m["path"] or m["where"]))
        parts.append(Part("modules.txt", ascii_text("\n".join(lines) + "\n").encode("ascii"), 80))
    parts += files_parts
    for i, s in enumerate(sessions):
        nm = re.sub(r"[^A-Za-z0-9_.-]+", "_", "%s-%s" % (s["kind"], s["name"])).strip("_")[:80]
        parts.append(Part("sessions/%02d-%s.json" % (i + 1, nm.replace(".json", "")),
                          (json.dumps(s, indent=1, default=str) + "\n").encode("ascii", "replace"), 85))
    if sites:
        parts.append(Part("write_sites.txt", ascii_text(format_sites(sites)).encode("ascii"), 88))
    parts += meta_parts + str_parts
    for p in parts:                                # every file passes the scrubber
        p.data = sc.text(p.data.decode("utf-8", "replace")).encode("ascii", "replace")

    if out is None:
        out = "paradox-collect-%s-%s.zip" % (_slug(game_name), time.strftime("%Y%m%d-%H%M"))
    elif os.path.isdir(out):
        out = os.path.join(out, "paradox-collect-%s-%s.zip" % (_slug(game_name), time.strftime("%Y%m%d-%H%M")))
    out = os.path.abspath(out)
    bundle = Bundle(out, facts=facts)
    _fit(bundle, parts, max_mb)
    files_list = [{"name": p.name, "size": p.size} for p in bundle.parts]
    facts["bundle"] = {"files": [{"name": "REPORT.md"}, {"name": "game.json"}] + files_list,
                       "omitted": [{"name": n, "reason": r} for n, r in bundle.omitted]}
    report = ascii_text(make_report(facts))
    game_json = (json.dumps(facts, indent=1, default=str, ensure_ascii=True) + "\n").encode("ascii")
    bundle.report = report
    bundle.parts = [Part("REPORT.md", report.encode("ascii"), 100, False),
                    Part("game.json", game_json, 100, False)] + bundle.parts
    if preview:
        bundle.size = sum(len(zlib.compress(p.data, 6)) + 100 for p in bundle.parts)
        return bundle
    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    tmp = out + ".tmp"
    with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for p in bundle.parts:
            z.writestr(p.name, p.data)
    os.replace(tmp, out)
    bundle.written = True
    bundle.size = os.path.getsize(out)
    return bundle


def _slug(name: str) -> str:
    s = re.sub(r"[^a-z0-9]+", "-", ascii_text(name).lower()).strip("-")
    return s[:40] or "game"


def _game_name(profile, steam: dict, info, exe: str) -> str:
    if profile is not None and profile.title:
        return profile.title
    if steam.get("name"):
        return steam["name"]
    for k in ("ProductName", "FileDescription"):
        v = (info.version.get(k) or "").strip()
        if v and not re.search(r"(?i)microsoft|unity|unreal|bootstrap|godot|launcher|^game$", v):
            return v
    return os.path.splitext(os.path.basename(exe))[0]


def _fit(bundle: Bundle, parts: list[Part], max_mb: float) -> None:
    """Keep the zip under max_mb: drop (or cut) optional parts, lowest priority first."""
    limit = int(max_mb * 1024 * 1024) - 64 * 1024        # room for REPORT.md and game.json
    sizes = {id(p): len(zlib.compress(p.data, 6)) for p in parts}
    total = sum(sizes.values())
    kept = list(parts)
    for p in sorted(parts, key=lambda x: x.priority):
        if total <= limit:
            break
        if not p.optional:
            continue
        if p.name.endswith(".txt") and sizes[id(p)] > 0:
            # cut the text part to what still fits
            room = limit - (total - sizes[id(p)])
            if room > 16 * 1024:
                ratio = room / sizes[id(p)]
                lines = p.data.split(b"\n")
                keep_n = max(1, int(len(lines) * ratio * 0.9))
                p.data = b"\n".join(lines[:keep_n]) + b"\n# ... cut to fit --max-mb\n"
                new = len(zlib.compress(p.data, 6))
                total += new - sizes[id(p)]
                sizes[id(p)] = new
                bundle.omitted.append((p.name, "cut to %d of %d lines (size limit)" % (keep_n, len(lines))))
                continue
        kept.remove(p)
        total -= sizes[id(p)]
        bundle.omitted.append((p.name, "left out (size limit %.1f MB)" % max_mb))
    bundle.parts = kept


# ================================================================== report
def next_steps(facts: dict, eng, profile) -> list[str]:
    steps = []
    exe = facts["exe"]
    proc = facts["game"]["process"]
    slug = _slug(facts["game"]["name"])
    if facts["anticheat"]["found"]:
        steps.append("STOP: anti-cheat found (%s). Paradox Trainers does not support protected or online games; "
                     "do not attach any tool." % ", ".join(sorted({a["product"] for a in facts["anticheat"]["found"]})))
        return steps
    if exe["bits"] != 64:
        steps.append("This is a 32-bit (%s) game. Paradox RE's live tools and the trainer engine support x64 only; "
                     "check whether a 64-bit build exists." % exe["machine"])
    if eng.files.get("shipping_exe") and os.path.normcase(eng.files["shipping_exe"]) != os.path.normcase(eng.exe):
        proc = os.path.basename(eng.files["shipping_exe"])
        steps.append("Use %s as the process and exe (the named exe is a launcher)." % proc)
    if profile is None:
        steps.append("Create a profile: paradox-re profiles new %s --process %s --exe \"%s\"" % (
            slug, proc, facts["exe"]["file"].replace("/", "\\")))
    elif not facts["profile"].get("sig_entries"):
        steps.append("The profile's sigs.ini has no entries yet: run paradox-re find --profile %s for the first value."
                     % profile.name)
    if not facts["live"]:
        steps.append("Run collect again with -p %s while the game runs a loaded single-player save (adds the "
                     "module list and live cheat file values)." % proc)
    finds = [s for s in facts["sessions"] if s["kind"] == "find"]
    if not finds:
        wanted = [c["field"] for c in (facts.get("unity") or {}).get("candidates", [])[:5]]
        steps.append("Find the first values with the wizard (money, health, ammo, ...): paradox-re find --profile %s"
                     % (profile.name if profile is not None else slug)
                     + ("; the assembly suggests: %s" % ", ".join(wanted) if wanted else ""))
    else:
        bad = [s["value"] for s in finds if not s.get("ok")]
        if bad:
            steps.append("These finds did not verify: %s. Run find again for them." % ", ".join(map(str, bad)))
        steps.append("Find more values the same way (each find reuses the signatures that already exist): "
                     "paradox-re find --profile %s" % (profile.name if profile is not None else slug))
    ck = facts.get("cheats_check")
    if ck:
        if ck.get("errors"):
            steps.append("Fix the cheat file errors (%d) listed under Cheat file." % len(ck["errors"]))
        if ck.get("values", 0) and not ck.get("cheats"):
            steps.append("Add menu entries: paradox-re cheats suggest <value> --profile %s --apply"
                         % (profile.name if profile is not None else slug))
        if any("not in builds" in w or "builds is empty" in w for w in ck.get("warnings", [])):
            steps.append("Add this exe build to trainer.json game.builds after checking every value "
                         "(cheats check -p).")
    elif profile is not None:
        steps.append("Create the cheat file: paradox-re cheats init --profile %s" % profile.name)
    if not facts["game"]["steam"].get("appid"):
        steps.append("Steam app id unknown: set game.steam_appid in trainer.json if the game is on Steam.")
    if eng.variant == "IL2CPP":
        steps.append("IL2CPP: list the classes with field offsets and method addresses (metadata v%s): "
                     "paradox-re il2cpp dump -o types.txt --game <folder>" %
                     eng.details.get("il2cpp_metadata_version", "?"))
    elif eng.variant == "Mono":
        steps.append("Mono: pick values from unity_candidates.txt; their offsets are decided at runtime, so find "
                     "them with the wizard (scan) or a Mono class dumper.")
    elif eng.engine == "Unreal Engine":
        steps.append("Unreal: an SDK dump (GObjects/GNames) would give class layouts; not built in yet. The wizard "
                     "works on the Shipping exe.")
    return steps


def make_report(f: dict) -> str:
    g, x, e = f["game"], f["exe"], f["engine"]
    L: list[str] = []
    add = L.append
    add("# Paradox RE collect: %s" % g["name"])
    add("")
    add("Made by %s `collect` on %s (%s). It is meant for the developer or AI assistant who builds a trainer "
        "for this game with Paradox Trainers (cheat file format: docs/platform/CHEAT_FILE.md in the "
        "paradox-trainers repository). Paths: `<GAME>` is the install folder, `<USER>` the user's profile "
        "folder. No memory dumps are included." % (f["tool"], f["created"], f["mode"]))
    add("")
    add("## Summary")
    add("")
    ver = x["version"]
    vtext = ver.get("FileVersion") or ver.get("ProductVersion") or x["fixed_version"].get("file_version") or "-"
    steam = g["steam"]
    ac = f["anticheat"]
    rows = [("Game", g["name"]), ("Exe", "%s (%s)" % (x["file"], x["size_text"])),
            ("Version", vtext + ("; product %s" % ver["ProductName"] if ver.get("ProductName") else "")),
            ("Company", ver.get("CompanyName", "-")),
            ("PE timestamp", x["pe_timestamp_text"]), ("Machine", "%s (%s), %s" % (x["machine"], x["pe_format"], x["subsystem"])),
            ("Engine", "%s%s%s [%s confidence]" % (e["engine"], " (%s)" % e["variant"] if e["variant"] else "",
                                                     " " + e["version"] if e["version"] else "", e["confidence"])),
            ("Steam app id", "%s (%s)" % (steam["appid"], steam.get("appid_source")) if steam.get("appid") else "not found"),
            ("Steam API", steam.get("steam_api") or "not shipped"),
            ("Anti-cheat", ", ".join(sorted({a["product"] for a in ac["found"]})) or "none found"),
            ("Profile", f["profile"]["name"] if f["profile"] else "none"),
            ("Live process", "yes (%s)" % f["live"]["process"] if f["live"] else
             ("refused: " + ac["live_refused"] if ac.get("live_refused") else "no (static only)"))]
    add(md_table(["Fact", "Value"], rows))
    add("")
    add("## Executable")
    add("")
    add("Image base %s, size of image %s, entry RVA %s, %d exported functions%s." % (
        x["image_base"], x["size_of_image"], x["entry_rva"], x["exports"],
        ", .NET assembly" if x["dotnet"] else ""))
    if x.get("pdb"):
        add("PDB path: `%s`" % x["pdb"])
    add("")
    add(md_table(["Section", "RVA", "Virtual size", "Raw size", "Flags"],
                 [(s["name"], s["rva"], s["vsize"], s["raw_size"], s["flags"]) for s in x["sections"]]))
    add("")
    imp = f["imports"]
    summ = imp.get("summary", {})
    add("Imports (%d DLLs, %d functions): graphics %s; network %s; libraries %s; Steam API %s." % (
        len(imp["dlls"]), imp["function_count"], ", ".join(summ.get("graphics", [])) or "none",
        ", ".join(summ.get("network", [])) or "none", ", ".join(summ.get("platform", [])) or "none",
        "yes" if summ.get("steam_api") else "no"))
    add("")
    add("DLLs: " + ", ".join(imp["dlls"]))
    add("")
    add("## Engine")
    add("")
    add("**%s%s%s** (confidence %s)." % (e["engine"], " (%s)" % e["variant"] if e["variant"] else "",
                                          " " + e["version"] if e["version"] else "", e["confidence"]))
    add("")
    if e["evidence"]:
        add("Evidence:")
        add("")
        for ev in e["evidence"]:
            add("* `%s`" % ev)
        add("")
    det = {k: v for k, v in e["details"].items() if k != "imports"}
    if det:
        add(md_table(["Detail", "Value"], [(k, ", ".join(map(str, v)) if isinstance(v, list) else v)
                                           for k, v in det.items()]))
        add("")
    for n in e["notes"]:
        add("* " + n)
    if e["notes"]:
        add("")
    u = f.get("unity")
    if u:
        add("### Managed classes (%s)" % u.get("name") or "assembly")
        add("")
        if u.get("error"):
            add("Could not read %s: %s" % (u["assembly"], u["error"]))
        else:
            add("%d types in `%s` (full listing: unity_types.txt; ranked list: unity_candidates.txt). Likely "
                "cheat fields:" % (u["types"], u["assembly"]))
            add("")
            add(md_table(["Score", "Class", "Field", "Type", "Why"],
                         [(c["score"], c["class"], c["field"], c["type"], c["reason"]) for c in u["candidates"][:25]]))
        add("")
    add("## Anti-cheat")
    add("")
    if ac["found"]:
        for a in ac["found"]:
            add("* %s: `%s`" % (a["product"], a["file"]))
        add("")
        add("Live attach was refused%s. Paradox Trainers does not support games with anti-cheat." % (
            " (%s)" % ac["live_refused"] if ac.get("live_refused") else ""))
    else:
        add("None found (install folder files%s)." % (" and loaded modules" if f["live"] else ""))
    add("")
    lv = f["live"]
    if lv:
        add("## Running process")
        add("")
        own = [m for m in lv["modules"] if m["where"] == "game"]
        other = [m["name"] for m in lv["modules"] if m["where"] == "other"]
        add("%d modules (%d from the game folder). Main module %s, PE timestamp %s%s. Full list: modules.txt." % (
            lv["module_count"], len(own), lv.get("main_module", "?"), lv.get("pe_timestamp", "?"),
            "" if "matches_disk" not in lv else (", same build as the exe on disk" if lv["matches_disk"]
                                                  else ", NOT the build on disk (update pending?)")))
        add("")
        add(md_table(["Module", "Base", "Size", "Path"], [(m["name"], m["base"], m["size"], m["path"]) for m in own[:60]]))
        add("")
        if other:
            add("Other modules (not Windows, not the game; overlays and tools): " + ", ".join(other[:40]))
            add("")
    add("## Profile and cheat file")
    add("")
    pf = f["profile"]
    if not pf:
        add("No Paradox RE profile matches this game yet.")
    else:
        add(md_table(["Key", "Value"], [("profile", "%s (%s)" % (pf["name"], pf["file"])), ("process", pf["process"]),
                                        ("exe", "%s%s" % (pf["exe"], "" if pf["exe_found"] else " (not found)")),
                                        ("sigs", "%s%s" % (pf["sigs"], "" if pf["sigs_found"] else " (not found)")),
                                        ("cheats", pf["cheats"] or "(trainer.json next to sigs.ini)")]))
        add("")
        ents = pf.get("sig_entries") or []
        if ents:
            add("sigs.ini: %d entries (file included as sigs.ini)." % len(ents))
            add("")
            add(md_table(["Entry", "Group", "Kind"], [(x_["name"], x_["group"], x_["kind"]) for x_ in ents[:60]]))
            add("")
    ck = f.get("cheats_check")
    if ck:
        add("Cheat file `%s`: %d values, %d cheats, %d errors, %d warnings." % (
            ck["file"], ck.get("values", 0), ck.get("cheats", 0), len(ck["errors"]), len(ck["warnings"])))
        add("")
        for p in ck["errors"] + ck["warnings"]:
            add("* " + p)
        if ck["errors"] or ck["warnings"]:
            add("")
        if ck.get("static"):
            add(md_table(["Signature", "Kind", "Status", "Result", "Used by"],
                         [(r["signature"], r["kind"], r["status"], r["result"], r["used_by"]) for r in ck["static"]]))
            add("")
        elif ck.get("static_note"):
            add("Signatures " + ck["static_note"] + ".")
            add("")
        if ck.get("live"):
            add("Values in the running game (read only):")
            add("")
            add(md_table(["Value", "Type", "Address", "Symbol", "Current"],
                         [(r["value"], r["type"], r["address"], r["symbol"], r["current"]) for r in ck["live"]]))
            add("")
    add("## Found so far (saved sessions)")
    add("")
    ss = f["sessions"]
    if not ss:
        add("No saved scan sessions, pointer paths, traces or find results for this game.")
        add("")
    for s in ss:
        if s["kind"] == "find":
            add("### Find: %s (%s)%s" % (s["value"], s["type"], "" if s.get("ok") else " - NOT verified"))
            add("")
            add("* address expression: `%s`" % s.get("expression"))
            add("* pointer path (that run): `%s`" % s.get("pointer_path"))
            add("* address (that run): %s, saved %s, written to sigs.ini: %s" % (s.get("address"), s.get("saved"),
                                                                                 s.get("written")))
            if s.get("hit"):
                add("* write instruction: %s+%s `%s`" % (s["hit"].get("module"), s["hit"].get("rva"), s["hit"].get("text")))
            add("")
            if s.get("entries"):
                add(md_table(["Role", "Entry", "Kind", "Resolve", "Status"],
                             [(x_["role"], x_["name"], x_["kind"], x_["resolve"], x_["status"]) for x_ in s["entries"]]))
                add("")
        elif s["kind"] == "scan":
            add("### Scan session %s: %s, %d candidates" % (s["name"], s["type"], s["count"]))
            add("")
            for h in s["history"]:
                add("* %s %s -> %s" % (h.get("scan"), h.get("text"), h.get("count")))
            if s["results"]:
                add("* results (that run): " + ", ".join("%s = %s" % (r["address"], r["value"]) for r in s["results"][:10])
                    + (" ..." if s["count"] > 10 else ""))
            add("")
        elif s["kind"] == "pointers":
            add("### Pointer paths %s: %d paths" % (s["name"], s["count"]))
            add("")
            for p in s["paths"][:8]:
                add("* `%s`" % p)
            add("")
        elif s["kind"] == "trace":
            add("### Trace %s: %s of %s, %s hits" % (s["name"], s.get("mode"), s.get("address"), s.get("total_hits")))
            add("")
            for h in s["hits"][:10]:
                add("* %s %s+%s `%s` (offset %s, %s times)" % (h.get("access"), h.get("module"), h.get("rva"),
                                                               h.get("text"), h.get("struct_offset"), h.get("count")))
            add("")
    sites = [s for s in f.get("write_sites", []) if "module" in s]
    if sites:
        add("## Write sites")
        add("")
        add("Code around each instruction that wrote a found value, from the exe on disk (full text: write_sites.txt).")
        add("")
        for s in sites:
            add("### %s+%s `%s`" % (s["module"], s["rva"], s.get("instruction", "")))
            add("")
            if s.get("note"):
                add(s["note"])
                add("")
            if s.get("disasm"):
                add("```")
                L.extend(s["disasm"])
                add("```")
                add("")
            if s.get("signature"):
                add("Suggested signature (verified, one match in .text):")
                add("")
                add("```ini")
                L.extend(s["signature"]["ini"].rstrip().splitlines())
                add("```")
                add("")
    if f.get("strings_top") or f.get("rtti_top"):
        add("## Names in the exe")
        add("")
        if f.get("rtti_top"):
            add("C++ classes (RTTI, first 40; all in rtti_classes.txt): " + ", ".join(f["rtti_top"]))
            add("")
        if f.get("strings_top"):
            add("Strings with cheat words (best 40; all in strings.txt): " + ", ".join(f["strings_top"]))
            add("")
    add("## What to do next")
    add("")
    for s in f["next_steps"]:
        add("- [ ] " + s)
    add("")
    add("## Files in this bundle")
    add("")
    b = f.get("bundle", {})
    add(md_table(["File", "Size"], [(x_["name"], fmt_size(x_["size"]) if x_.get("size") is not None else "")
                                   for x_ in b.get("files", [])]))
    for o in b.get("omitted", []):
        add("")
        add("Note: %s %s." % (o["name"], o["reason"]))
    for n in f.get("notes", []):
        add("")
        add("Note: " + n)
    add("")
    return "\n".join(L)


# ================================================================== command
def cmd_collect(args) -> int:
    from . import profiles
    tty = sys.stderr.isatty()

    def log(msg: str) -> None:
        if tty:
            sys.stderr.write("%s\n" % msg)

    pid = args.process
    exe = args.exe
    prof = profiles.active()
    b = collect(exe=exe, pid=pid, profile=prof, out=args.out, preview=args.preview, max_mb=args.max_mb,
                strings=not args.no_strings, sigs=not args.no_sigs, log=log)
    rows = [(p.name, fmt_size(p.size)) for p in b.parts]
    if args.preview:
        print("preview: nothing was written. The bundle would contain:")
        print()
        print_table(["FILE", "SIZE"], rows, align="lr")
        for n, r in b.omitted:
            print("%s: %s" % (n, r))
        print()
        print("file : %s (about %s compressed)" % (b.path, fmt_size(b.size)))
        print()
        print(b.report if args.show_report else "Add --show-report to print REPORT.md.")
        return 0
    print_table(["FILE", "SIZE"], rows, align="lr")
    for n, r in b.omitted:
        warn("%s: %s" % (n, r))
    print()
    print("wrote %s (%s)" % (b.path, fmt_size(b.size)))
    print("Attach this file to your chat with the developer or AI assistant. It holds no memory dumps; paths "
          "and names are replaced (<GAME>, <USER>). Open REPORT.md inside to see exactly what is shared.")
    return 0


def register_commands(subparsers) -> None:
    from .util import ExamplesFormatter
    p = subparsers.add_parser(
        "collect", help="pack everything needed to build a trainer for a game into one zip to share",
        description="Gathers the game's exe facts, engine and metadata, anti-cheat check, Steam app id, the "
                    "profile's sigs.ini and trainer.json with 'cheats check' results, saved scan / pointer / "
                    "trace / find results and the code around each write site into "
                    "paradox-collect-<game>-<date>.zip, with REPORT.md for an AI assistant. Paths and names are "
                    "replaced (<GAME>, <USER>); no memory dumps.",
        epilog="examples:\n"
               "  collect --exe \"C:\\Games\\My Game\\MyGame.exe\"     static (the game need not run)\n"
               "  collect -p MyGame.exe                              also the running game (read only)\n"
               "  collect --profile mygame --preview                 what would be included\n",
        formatter_class=ExamplesFormatter)
    p.add_argument("--exe", help="the game's exe on disk (default: the running process's, or the profile's)")
    p.add_argument("-p", "--process", metavar="NAME|PID", help="running game process (read only; adds live facts)")
    p.add_argument("--out", "-o", help="zip file or folder (default: paradox-collect-<game>-<yyyymmdd-hhmm>.zip here)")
    p.add_argument("--preview", action="store_true", help="print what would be included; write nothing")
    p.add_argument("--show-report", action="store_true", help="with --preview: also print REPORT.md")
    p.add_argument("--max-mb", type=float, default=DEFAULT_MAX_MB,
                   help="largest zip size; optional parts are cut or left out to fit (default 10)")
    p.add_argument("--no-strings", action="store_true", help="skip strings.txt and rtti_classes.txt")
    p.add_argument("--no-sigs", action="store_true", help="do not make signatures for the write sites")
    p.set_defaults(func=cmd_collect)


__all__ = ["Bundle", "CollectError", "Part", "Scrubber", "ascii_text", "cheats_check", "cmd_collect", "collect",
           "gather_sessions", "make_report", "md_table", "next_steps", "register_commands", "write_site"]
