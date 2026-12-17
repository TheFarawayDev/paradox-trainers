"""Paradox RE command line:  python -P -m paradox_re <command> [options]   (or paradox-re.cmd)

Commands (paradox-re <command> --help documents each one):

  find       guided wizard: from a number on screen to a verified sigs.ini entry
  ps         list processes (with --profile: the game's)        modules / regions   process layout
  scan       value scanner: first/next/list/write/freeze/watch/undo/save/load (sessions)
  pointers   pointer paths: map/find/rescan/resolve/dissect      (alias of 'ptr')
  access     find the code that writes / reads / executes an address (hardware breakpoints)
  sig        signatures: make/global/function/string/verify against an exe on disk
  update     after a game patch: re-find broken signatures (old exe, new exe, sigs.ini)
  cheats     cheat files (trainer.json): init/add-value/add/remove/list/check/suggest/schema
  engine     detect the game engine from the files on disk (Unity Mono/IL2CPP, Unreal, Godot, ...)
  il2cpp     Unity IL2CPP: classes, field offsets and method addresses from the game's files
  unreal     Unreal Engine 5: native classes, property offsets and native functions from the exe
  pdb        debug information (.pdb) shipped with a game: functions, globals, structure layouts
  collect    pack everything needed to build a trainer for a game into one zip to share
  profiles   list / show game profiles; 'profiles new' scaffolds a game
  read / write / pe / sigs / doctor   utilities

Low-level equivalents kept for scripts: 'sigmake' (sig) and 'refind' (update).

--profile NAME (anywhere on the command line, or PARADOX_RE_PROFILE) loads paradox_re/profiles/
NAME.toml: its process becomes the default -p target and its exe / sigs / cheats paths the
defaults of find, sig, update and cheats ('cheats check' and 'cheats suggest' still need an explicit
-p to read a running game).
"""
from __future__ import annotations

import argparse
import importlib
import os
import sys

from . import __version__
from .util import (ExamplesFormatter, ParadoxError, fmt_addr, fmt_hex, fmt_size, hexdump, parse_int, print_kv, print_table,
                   run_main, warn)

# Feature modules that plug in their own commands (register_commands(subparsers)), in help order.
FEATURE_MODULES = ("wizard", "scan", "pointers", "access", "sigmaker", "updater", "cheatfile", "engine", "il2cpp", "unreal",
                   "pdb", "java", "collect")


# ================================================================== profile handling
def split_profile(argv: list[str]) -> tuple[list[str], str | None]:
    """Remove '--profile NAME' / '--profile=NAME' from anywhere in argv (so it works before and
    after the command name). Returns (remaining argv, profile spec or None)."""
    out, spec = [], None
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--":
            out.extend(argv[i:])
            break
        if a == "--profile":
            if i + 1 >= len(argv):
                raise ParadoxError("--profile needs a name")
            spec = argv[i + 1]
            i += 2
            continue
        if a.startswith("--profile="):
            spec = a.split("=", 1)[1]
            i += 1
            continue
        out.append(a)
        i += 1
    return out, spec


def _profile():
    from . import profiles
    return profiles.active()


def _profile_path(attr: str, what: str) -> str:
    """A path from the active profile, or a usage error naming the option to pass instead."""
    prof = _profile()
    v = getattr(prof, attr, None) if prof else None
    if not v:
        raise ParadoxError("no %s given and no --profile with one" % what)
    return v


# ================================================================== built-in commands
def cmd_ps(args) -> int:
    from .process import list_processes
    procs = list_processes()
    flt = args.filter
    prof = _profile()
    if not flt and prof is not None and prof.process:
        flt = prof.process
    if flt:
        f = flt.lower()
        procs = [p for p in procs if f in p.name.lower() or f == str(p.pid)]
    procs.sort(key=lambda p: (p.name.lower(), p.pid))
    print_table(["PID", "PPID", "THREADS", "NAME"],
                [(p.pid, p.ppid, p.threads, p.name) for p in procs], align="rrrl")
    if args.modules:
        from .process import Process
        for info in procs:
            print()
            print("%s (pid %d)" % (info.name, info.pid))
            try:
                with Process.open(info.pid) as p:
                    print_table(["BASE", "SIZE", "NAME", "PATH"],
                                [(fmt_addr(m.base), fmt_hex(m.size), m.name, m.path) for m in p.modules()],
                                align="lrll", indent=2)
            except ParadoxError as e:
                print("  (%s)" % e)
    return 0


def cmd_modules(args) -> int:
    from .process import open_from_args
    with open_from_args(args) as p:
        mods = p.modules()
        if args.filter:
            mods = [m for m in mods if args.filter.lower() in m.name.lower()]
        print_table(["BASE", "SIZE", "NAME", "PATH"],
                    [(fmt_addr(m.base), fmt_hex(m.size), m.name, m.path) for m in mods], align="lrll")
    return 0


def cmd_regions(args) -> int:
    from . import winapi as w
    from .process import open_from_args
    types = None
    if args.type:
        types = [{"image": w.MEM_IMAGE, "private": w.MEM_PRIVATE, "mapped": w.MEM_MAPPED}[args.type]]
    with open_from_args(args) as p:
        start, end = 0, w.USER_SPACE_END
        if args.module:
            m = p.module(args.module)
            if m is None:
                raise ParadoxError("no module %s in %s" % (args.module, p.name))
            start, end = m.base, m.end
        rows, total = [], 0
        for r in p.regions(start, end, writable=True if args.writable else None,
                           executable=True if args.executable else None, types=types):
            mod = p.module_at(r.base)
            rows.append((fmt_addr(r.base), fmt_addr(r.end), fmt_hex(r.size), r.protection, r.type_name,
                         mod.name if mod else ""))
            total += r.size
        print_table(["START", "END", "SIZE", "PROT", "TYPE", "MODULE"], rows, align="llrlll")
        print("%d regions, %s" % (len(rows), fmt_size(total)))
    return 0


def cmd_read(args) -> int:
    from .process import open_from_args
    from .types import ValueType
    with open_from_args(args) as p:
        addr = p.eval_address(args.address)
        if args.type is None:
            data = p.read(addr, args.count or 64)
            print(hexdump(data, addr))
            return 0
        vt = ValueType.parse_name(args.type)
        n = args.count or 1
        vals = p.read_values(addr, vt, n)
        rows = [(fmt_addr(addr + i * vt.size), p.symbolize(addr + i * vt.size), vt.short,
                 vt.format(v, hex=args.hex)) for i, v in enumerate(vals)]
        print_table(["ADDRESS", "SYMBOL", "TYPE", "VALUE"], rows, align="lllr")
    return 0


def cmd_write(args) -> int:
    from .process import open_from_args
    from .types import ValueType
    vt = ValueType.parse_name(args.type)
    try:
        value = vt.parse(args.value)
    except ValueError as e:
        raise ParadoxError("bad %s value %r: %s" % (vt.short, args.value, e)) from None
    with open_from_args(args, write=True) as p:
        addr = p.eval_address(args.address)
        old = p.read_value(addr, vt)
        p.write_value(addr, vt, value)
        new = p.read_value(addr, vt)
        print_kv([("address", "%s (%s)" % (fmt_addr(addr), p.symbolize(addr))), ("type", vt.short),
                  ("old", vt.format(old)), ("new", vt.format(new))])
    return 0


def cmd_pe(args) -> int:
    from .pe import PEError, PEImage
    from .peinfo import PEInfo
    path = args.exe or _profile_path("exe", "EXE")
    with PEInfo.load(path) as info:         # PE32 and PE32+: version, imports; PEImage is x64 only
        img = None
        try:
            img = PEImage.from_file(path)
        except PEError:
            if info.bits == 64 and info.machine_name == "x64":
                raise
        rows = [("file", info.path), ("machine", "%s (%s), %s" % (info.machine_name, "PE32+" if info.bits == 64
                                                                  else "PE32", info.subsystem_name)),
                ("image base", fmt_hex(info.image_base)), ("size of image", fmt_hex(info.size_of_image)),
                ("timestamp", "0x%08X" % info.timestamp), ("entry", fmt_hex(info.entry_rva))]
        ver = info.version_string()
        if ver:
            rows.append(("version", ver))
        if info.version.get("ProductName"):
            rows.append(("product", info.version["ProductName"]))
        if info.is_dotnet:
            rows.append((".NET", "yes (types: paradox-re engine --exe ... --candidates 30)"))
        if img is not None:
            tb, te = img.text()
            names = " + ".join(s.name for s in img.sections if s.is_code and tb <= s.va < te) or "code"
            rows += [("scan range", "%s..%s (%s)" % (fmt_hex(tb), fmt_hex(te), names)), ("functions", len(img.functions()))]
        rows.append(("imports", "%d DLLs" % len(info.all_imports())))
        print_kv(rows)
        print()
        print_table(["NAME", "RVA", "VSIZE", "RAW", "RSIZE", "FLAGS"],
                    [(s.name, fmt_hex(s.va), fmt_hex(s.vsize), fmt_hex(s.raw_ptr), fmt_hex(s.rsize), s.flags)
                     for s in info.sections], align="lrrrrl")
        if img is None:
            print()
            print("note: a %s image: the signature tools (sig, update, find) and the trainer engine need an x64 "
                  "game; engine and collect work." % info.machine_name)
    return 0


def cmd_sigs(args) -> int:
    from .sigsfile import SigsFile
    sf = SigsFile.load(args.sigs or _profile_path("sigs", "SIGS file"))
    for w_ in sf.warnings:
        warn(w_)
    entries = [e for e in sf if not args.name or args.name.lower() in e.name.lower()]
    if not args.exe:
        print_table(["NAME", "GROUP", "KIND", "REQ", "RESOLVE", "PATTERN"],
                    [(e.name, e.group, e.kind, "1" if e.required else "0", e.resolve,
                      e.pattern if len(e.pattern) <= 60 else e.pattern[:57] + "...") for e in entries])
        print("%d signatures" % len(entries))
        return 0
    from .pe import PEImage
    from .sigdsl import resolve_entry
    img = PEImage.from_file(args.exe)
    rows, bad = [], 0
    for e in entries:
        r = resolve_entry(e, img)
        note = r.error
        failed = not r.ok and r.status != "Deferred"
        if e.is_value:
            res = fmt_hex(r.result) if r.ok else ""
        else:
            res = ("rva " + fmt_hex(r.result)) if r.result else ""
        if e.is_capture:
            # kind = capture: the rules of the entry, then the stolen bytes decoded with capstone
            from .capture import check_site
            from .sigsfile import capture_problems
            problems, spec = capture_problems(e)
            if spec is not None and r.ok:
                errs, warns, listing = check_site(img, r.result, spec)
                problems = errs
                if not errs:
                    note = "%s, steal %d: %s" % (spec.register, spec.steal,
                                                 "; ".join(l.split(None, 1)[1] for l in listing))
                    note += "".join(" (warning: %s)" % w_ for w_ in warns)
            if problems:
                failed = True
                note = "; ".join(problems)
        if failed:
            bad += 1
        rows.append((e.name, e.kind, r.status, r.matches, fmt_hex(r.match) if r.match else "", res, note))
    print_table(["NAME", "KIND", "STATUS", "HITS", "MATCH RVA", "RESULT", "NOTE"], rows, align="lllrlll")
    print("%d signatures, %d failed" % (len(rows), bad))
    return 1 if bad else 0


def _is_admin() -> bool | None:
    try:
        import ctypes
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except (AttributeError, OSError):
        return None


def cmd_doctor(args) -> int:
    """Setup check: one row per item with ok / WARN / FAIL and what to do. Exit 1 on a FAIL."""
    from . import native, profiles
    from .process import DENY_ENV
    from .util import SESSIONS_DIR, WORK_DIR
    rows = [("paradox_re", "ok", __version__)]
    py = sys.version_info
    rows.append(("python", "ok" if py >= (3, 12) else "FAIL",
                 "%s (%s)%s" % (sys.version.split()[0], sys.executable,
                                "" if py >= (3, 12) else "; Python 3.12 or newer is needed")))
    is64 = sys.maxsize > 2 ** 32
    rows.append(("platform", "ok" if sys.platform == "win32" and is64 else "FAIL",
                 "%s, %d-bit Python%s" % (sys.platform, 64 if is64 else 32, "" if is64 else "; a 64-bit Python is needed")))
    need = {"capstone": ("FAIL", "access, sig, update and find need it: python -m pip install -r requirements.txt"),
            "pefile": ("WARN", "only used to read the exe's version for cheat files: python -m pip install pefile")}
    for mod, (level, hint) in need.items():
        try:
            m = importlib.import_module(mod)
            rows.append((mod, "ok", getattr(m, "__version__", "installed")))
        except ImportError:
            rows.append((mod, level, "MISSING; " + hint))
    ninfo = native.info().split(": ", 1)[-1]
    if native.available():
        rows.append(("native", "ok", ninfo))
    elif os.environ.get("PARADOX_RE_NO_NATIVE"):
        rows.append(("native", "info", ninfo + "; the pure-Python paths are used"))
    else:
        rows.append(("native", "WARN", "%s; scans and pointer maps run 10-50x slower. Build it with native\\build.bat "
                                       "(Visual Studio C++ build tools)" % ninfo))
    missing = []
    for name in FEATURE_MODULES:
        try:
            if _feature(name) is None:
                missing.append(name)
        except Exception as e:  # noqa: BLE001 - report, do not crash the check
            missing.append("%s (%s)" % (name, e))
    rows.append(("modules", "ok" if not missing else "FAIL",
                 "%d of %d loaded%s" % (len(FEATURE_MODULES) - len(missing), len(FEATURE_MODULES),
                                       "; missing: " + ", ".join(missing) if missing else "")))
    rows.append(("profiles", "ok", ", ".join(p.name for p in profiles.list_profiles()) or "none (profiles new NAME)"))
    prof = profiles.active()
    if prof is not None:
        exe_ok = bool(prof.exe and os.path.isfile(prof.exe))
        sigs_ok = bool(prof.sigs and os.path.isfile(prof.sigs))
        rows.append(("active profile", "ok" if exe_ok and sigs_ok else "WARN",
                     "%s (exe %s, sigs %s)" % (prof.name, "found" if exe_ok else "missing",
                                               "found" if sigs_ok else "missing")))
    for label, d in (("sessions dir", SESSIONS_DIR), ("work dir", WORK_DIR)):
        try:
            os.makedirs(d, exist_ok=True)
            probe = os.path.join(d, ".doctor-%d.tmp" % os.getpid())
            with open(probe, "w") as f:
                f.write("x")
            os.remove(probe)
            rows.append((label, "ok", "writable"))
        except OSError as e:
            rows.append((label, "FAIL", "%s is not writable: %s" % (d, e.strerror or e)))
    admin = _is_admin()
    rows.append(("elevation", "info", "administrator" if admin else
                 "not elevated (some games need an administrator console)" if admin is False else "unknown"))
    rows.append(("deny list", "info", os.environ.get(DENY_ENV, "") or "empty (%s)" % DENY_ENV))
    print_table(["CHECK", "STATUS", "DETAIL"], rows)
    fails = [r[0] for r in rows if r[1] == "FAIL"]
    warns = [r[0] for r in rows if r[1] == "WARN"]
    print()
    print("%s%s" % ("FAIL: " + ", ".join(fails) if fails else "all required parts are in place",
                    ("; warnings: " + ", ".join(warns)) if warns else ""))
    return 1 if fails else 0


_PROFILE_TEMPLATE = """\
# Paradox RE game profile: {title}
# Created by 'paradox-re profiles new' on {date}. Use it with --profile on any command, e.g.
#     paradox-re.cmd find --profile {name}
#     paradox-re.cmd cheats check --profile {name}
#
# Relative paths are resolved against tools/paradox-re (the folder holding paradox-re.cmd).

name    = {name_q}
title   = {title_q}
aliases = []

# Running game: process name used for -p, and the module whose .text the signatures scan.
process = {process_q}
module  = {module_q}

# Executable on disk: signatures are made and verified against this file (read only).
{exe_line}

# The game's signature file and cheat file (docs/platform/CHEAT_FILE.md).
sigs   = {sigs_q}
cheats = {cheats_q}

# Group of the entries the find wizard writes.
group = "Wizard"

notes = \"\"\"
Single-player only. Pause the game while scanning; unpause it when the wizard asks you to make the
game use the value.
\"\"\"

[scan]
# Value types tried when the wizard is told the type is "auto".
types = ["i32", "f32", "f64"]

[pointers]
max_depth  = 5
max_offset = 0x2000

[trace]
# Seconds the wizard traces while you make the game use the value.
duration = 15
max_hits = 1000
"""


def _profile_rel(path: str) -> str:
    """Path as written into a profile: relative to tools/paradox-re when inside the repository."""
    from .util import TOOL_ROOT
    repo = os.path.dirname(os.path.dirname(TOOL_ROOT))
    ap = os.path.abspath(path)
    try:
        inside = os.path.commonpath([os.path.normcase(ap), os.path.normcase(repo)]) == os.path.normcase(repo)
    except ValueError:
        inside = False
    return (os.path.relpath(ap, TOOL_ROOT) if inside else ap).replace("\\", "/")


def cmd_profiles_new(args) -> int:
    """profiles new NAME --process X.exe: profile TOML, empty sigs.ini and trainer.json."""
    import json
    import re
    import time
    from . import cheatfile, profiles
    from .sigsfile import DEFAULT_PREAMBLE, SigsFile
    from .util import TOOL_ROOT
    if len(args.names) != 2:
        raise ParadoxError("usage: profiles new NAME --process GAME.exe [--exe PATH] [--sigs PATH]")
    name = args.names[1]
    if not re.fullmatch(r"[a-z0-9][a-z0-9_-]*", name):
        raise ParadoxError("bad profile name %r (lowercase letters, digits, _ and -)" % name)
    if not args.process or not args.process.lower().endswith(".exe"):
        raise ParadoxError("profiles new needs --process GAME.exe (the exe name of the running game)")
    toml_path = os.path.abspath(args.output or os.path.join(profiles.PROFILES_DIR, name + ".toml"))
    if os.path.exists(toml_path) and not args.force:
        raise ParadoxError("%s already exists (use --force to overwrite it)" % toml_path)
    repo = os.path.dirname(os.path.dirname(TOOL_ROOT))
    sigs = os.path.abspath(args.sigs) if args.sigs else os.path.join(repo, name, "sigs.ini")
    cheats = os.path.abspath(args.cheats) if args.cheats else os.path.join(os.path.dirname(sigs), "trainer.json")
    title = args.title or cheatfile.humanize(os.path.splitext(args.process)[0])
    module = args.module or args.process
    if args.exe and not os.path.isfile(args.exe):
        warn("exe not found: %s (fix the path in the profile later)" % args.exe)
    done = []
    os.makedirs(os.path.dirname(sigs), exist_ok=True)
    if os.path.exists(sigs):
        done.append(("sigs.ini", "%s (exists, kept)" % sigs))
    else:
        head = ["; Signatures of %s (%s), made with Paradox RE." % (title, args.process),
                "; Add entries with: paradox-re find --profile %s" % name, ";"]
        SigsFile.create(head + list(DEFAULT_PREAMBLE)).save(sigs)
        done.append(("sigs.ini", "%s (created)" % sigs))
    if os.path.exists(cheats):
        done.append(("trainer.json", "%s (exists, kept)" % cheats))
    else:
        cheatfile.init_file(cheats, process=args.process, sigs=sigs, module=module, exe=args.exe, game_id=name,
                            name=title)
        done.append(("trainer.json", "%s (created)" % cheats))
    q = json.dumps
    exe_line = ("exe  = %s" % q(_profile_rel(args.exe)) if args.exe else
                '# exe  = "C:/Program Files (x86)/Steam/steamapps/common/<Game>/%s"' % args.process)
    text = _PROFILE_TEMPLATE.format(title=title, date=time.strftime("%Y-%m-%d"), name=name, name_q=q(name),
                                    title_q=q(title), process_q=q(args.process), module_q=q(module),
                                    exe_line=exe_line, sigs_q=q(_profile_rel(sigs)), cheats_q=q(_profile_rel(cheats)))
    os.makedirs(os.path.dirname(toml_path), exist_ok=True)
    with open(toml_path, "w", encoding="ascii", newline="\n") as f:
        f.write(text)
    profiles.load_profile_file(toml_path)          # must parse
    done.insert(0, ("profile", "%s (created)" % toml_path))
    print_kv(done)
    print()
    print("next: paradox-re.cmd find --profile %s%s" % (
        name if os.path.dirname(toml_path) == profiles.PROFILES_DIR else toml_path,
        "" if args.exe else "   (set exe in the profile first)"))
    return 0


def cmd_profiles(args) -> int:
    from . import profiles
    if args.names and args.names[0] == "new":
        return cmd_profiles_new(args)
    if len(args.names) > 1:
        raise ParadoxError("profiles takes one NAME (or: profiles new NAME --process GAME.exe)")
    extra = [o for o in ("process", "exe", "sigs", "cheats", "title", "module", "output") if getattr(args, o)]
    if extra:
        raise ParadoxError("--%s only works with 'profiles new NAME'" % extra[0])
    args.name = args.names[0] if args.names else None
    if args.name:
        prof = profiles.load_profile(args.name)
        print_kv(prof.summary())
        if prof.notes:
            print()
            print(prof.notes)
        return 0
    rows = [(p.name, ", ".join(p.aliases), p.title, p.process or "-",
             "yes" if p.exe and os.path.isfile(p.exe) else "no",
             "yes" if p.sigs and os.path.isfile(p.sigs) else "no") for p in profiles.list_profiles()]
    print_table(["NAME", "ALIASES", "TITLE", "PROCESS", "EXE FOUND", "SIGS FOUND"], rows)
    print("%d profile%s in %s" % (len(rows), "" if len(rows) == 1 else "s", profiles.PROFILES_DIR))
    return 0


# ================================================================== sig / update (profile-aware)
def _sig_image(args) -> str:
    return args.image or _profile_path("exe", "-i IMAGE")


def cmd_sig(args) -> int:
    """Dispatch 'sig <sub>' to the signature maker's handlers with profile defaults."""
    from . import sigmaker
    args.image = _sig_image(args)
    if args.sig_command == "verify":
        args.sigs = args.sigs or _profile_path("sigs", "SIGS file")
        return sigmaker._cmd_verify(args)
    if getattr(args, "add", None) == "profile":
        args.add = _profile_path("sigs", "SIGS file")
    if args.build is None and _profile() is not None:
        args.build = _profile().build
    handler = {"make": sigmaker._cmd_insn, "global": sigmaker._cmd_addr, "function": sigmaker._cmd_func,
               "string": sigmaker._cmd_string}[args.sig_command]
    return handler(args)


def cmd_update(args) -> int:
    """Re-find signatures after a game update: OLD exe vs NEW exe, writes the updated sigs.ini and
    a report."""
    from .sigmaker import load_image
    from .sigsfile import SigsFile
    from .updater import format_report, refind_file, summary
    new_path = args.new or _profile_path("exe", "NEW exe")
    sigs_path = args.sigs or _profile_path("sigs", "SIGS file")
    old = load_image(args.old)
    new = load_image(new_path)
    sf = SigsFile.load(sigs_path)
    for w_ in sf.warnings:
        warn(w_)
    if args.in_place and args.output:
        raise ParadoxError("use either -o or --in-place")
    out = sigs_path if args.in_place else args.output
    if out is None:
        root, ext = os.path.splitext(sigs_path)
        out = root + ".updated" + (ext or ".ini")
    report_path = args.report or os.path.splitext(out)[0] + ".report.txt"
    tty = sys.stderr.isatty()

    def progress(k, n, name):
        if tty:
            sys.stderr.write("\r[%d/%d] %-40s" % (k + 1, n, name[:40]))
            sys.stderr.flush()

    build = args.build if args.build is not None else None
    results = refind_file(sf, old, new, args.names or None, min_confidence=args.min_confidence,
                          build=build, progress=progress)
    if tty:
        sys.stderr.write("\r" + " " * 60 + "\r")
    report = format_report(results, notes=True)
    head = ["Paradox RE update report", "old exe : %s (timestamp %08X)" % (old.path or args.old, old.timestamp),
            "new exe : %s (timestamp %08X)" % (new.path or new_path, new.timestamp),
            "sigs    : %s" % sigs_path, "output  : %s" % out, ""]
    print(format_report(results, notes=args.notes))
    sf.save(out)
    with open(report_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(head) + report + "\n")
    s = summary(results)
    print()
    print_kv([("updated sigs", out), ("report", report_path),
              ("result", "%d ok, %d moved, %d repaired, %d FAILED, %d manual"
               % (s["ok"], s["moved"], s["repaired"], s["FAILED"], s["manual"]))])
    return 0 if s["FAILED"] == 0 else 1


def _add_sig_commands(sub) -> None:
    from .sigmaker import WANTS
    p = sub.add_parser("sig", help="make and verify AOB signatures (sigs.ini entries) on an exe on disk",
                       description="Signature maker. IMAGE (-i) is an exe/dll path or pid:<pid>[:module]; "
                                   "default: the profile's exe. RVA accepts an RVA, a VA or module+0x...")
    ss = p.add_subparsers(dest="sig_command", metavar="<subcommand>")
    ss.required = True

    def common(sp, limit=True):
        sp.add_argument("-i", "--image", help="exe/dll path or pid:<pid>[:module] (default: profile exe)")
        sp.add_argument("--name", default="new_sig", help="section name of the printed entry")
        sp.add_argument("--group", default="", help="group of the printed entry")
        sp.add_argument("--desc", default=None, help="desc (default: generated with the result tag)")
        sp.add_argument("--required", action="store_true", help="mark the entry required = 1")
        sp.add_argument("--build", default=None, help="build label for the desc tag, e.g. v1348")
        sp.add_argument("--max-len", type=parse_int, default=64, help="longest pattern in bytes (default 64)")
        sp.add_argument("--robust", action="store_true", help="also wildcard neighbouring struct offsets")
        sp.add_argument("--add", metavar="SIGS_INI",
                        help="append the best entry to this sigs.ini ('profile' = the profile's)")
        sp.add_argument("--replace", action="store_true", help="with --add: replace an existing entry")
        if limit:
            sp.add_argument("--limit", type=parse_int, default=10, help="candidates to list (default 10)")

    sp = ss.add_parser("make", help="signature for one instruction (e.g. an RVA from 'access')")
    sp.add_argument("rva", help="instruction RVA, VA or module+0x...")
    sp.add_argument("--want", choices=WANTS, default="auto",
                    help="address (rip/call target), value / disp / imm (operand), code; default auto")
    sp.add_argument("--back", type=parse_int, default=8, help="earlier instructions allowed as pattern start")
    common(sp, limit=False)
    sp = ss.add_parser("global", help="signatures for a global variable / static address via its code xrefs")
    sp.add_argument("rva", help="RVA, VA or module+0x... of the global")
    sp.add_argument("--max-delta", type=parse_int, default=0,
                    help="also use references up to N bytes below the address (struct fields)")
    common(sp)
    sp = ss.add_parser("function", help="signatures for a function start (own bytes or calls to it)")
    sp.add_argument("rva", help="RVA, VA or module+0x... of the function")
    common(sp)
    sp = ss.add_parser("string", help="signatures for the code referencing a string")
    sp.add_argument("text", help="string text")
    sp.add_argument("--substring", action="store_true", help="match inside longer strings too")
    common(sp)
    sp = ss.add_parser("verify", help="resolve every entry of a sigs.ini against an image")
    sp.add_argument("sigs", nargs="?", help="sigs.ini (default: the profile's)")
    sp.add_argument("names", nargs="*", help="only these entries")
    sp.add_argument("-i", "--image", help="exe/dll path or pid:<pid>[:module] (default: profile exe)")
    p.set_defaults(func=cmd_sig)

    p = sub.add_parser("update", help="after a game patch: re-find broken signatures and write a new sigs.ini",
                       description="Resolves every entry on the OLD and the NEW build, repairs the broken "
                                   "ones and writes the updated sigs.ini (comments kept) plus a report. "
                                   "NEW and SIGS default to the profile's exe and sigs.")
    p.add_argument("old", help="the executable the signatures were made for (keep a copy before patching)")
    p.add_argument("new", nargs="?", help="the updated executable (default: profile exe)")
    p.add_argument("sigs", nargs="?", help="sigs.ini to update (default: profile sigs)")
    p.add_argument("--names", nargs="+", help="only these entries")
    p.add_argument("-o", "--output", help="updated sigs.ini (default: <sigs>.updated.ini)")
    p.add_argument("--in-place", action="store_true", help="overwrite SIGS")
    p.add_argument("--report", help="report file (default: next to the output, .report.txt)")
    p.add_argument("--build", help="new build label: rewrite the '[v... RVA 0x...]' desc tags")
    p.add_argument("--min-confidence", type=float, default=0.5,
                   help="minimum confidence to accept a repair (default 0.50)")
    p.add_argument("--notes", action="store_true", help="also print the notes (always in the report)")
    p.set_defaults(func=cmd_update)


# ================================================================== parser
def _feature(name: str):
    try:
        return importlib.import_module("paradox_re." + name)
    except ModuleNotFoundError as e:
        if e.name == "paradox_re." + name:
            return None
        raise


def build_parser() -> argparse.ArgumentParser:
    from .process import add_target_argument
    ap = argparse.ArgumentParser(
        prog="paradox-re", description="Paradox RE - find and reverse-engineer game values.",
        epilog="Start with 'paradox-re find --profile <game>' (guided). Every command takes "
               "--profile NAME; 'paradox-re profiles' lists them.")
    ap.add_argument("--version", action="version", version="paradox-re " + __version__)
    ap.add_argument("--profile", metavar="NAME", help="game profile (paradox_re/profiles/NAME.toml)")
    sub = ap.add_subparsers(dest="command", metavar="<command>")
    sub.required = True

    reg = {}
    for name in FEATURE_MODULES:
        try:
            mod = _feature(name)
        except Exception as e:  # a broken feature module must not take the whole CLI down
            warn("module %s failed to load: %s" % (name, e))
            continue
        reg[name] = getattr(mod, "register_commands", None) if mod else None

    if reg.get("wizard"):
        reg["wizard"](sub)

    p = sub.add_parser("ps", help="list running processes (with --profile: the game's)")
    p.add_argument("filter", nargs="?", help="substring of the process name, or a pid")
    p.add_argument("-m", "--modules", action="store_true", help="also list each process's modules")
    p.set_defaults(func=cmd_ps)

    p = sub.add_parser("modules", help="list the modules of a process")
    add_target_argument(p)
    p.add_argument("filter", nargs="?", help="substring of the module name")
    p.set_defaults(func=cmd_modules)

    p = sub.add_parser("regions", help="list committed readable memory regions")
    add_target_argument(p)
    p.add_argument("--writable", action="store_true", help="only writable regions")
    p.add_argument("--executable", action="store_true", help="only executable regions")
    p.add_argument("--type", choices=("image", "private", "mapped"), help="only this region type")
    p.add_argument("--module", help="only regions inside this module")
    p.set_defaults(func=cmd_regions)

    for name in ("scan", "pointers", "access"):
        if reg.get(name):
            reg[name](sub)
    _add_sig_commands(sub)
    for name in ("sigmaker", "updater", "cheatfile", "engine", "il2cpp", "unreal", "pdb", "java", "collect"):
        if reg.get(name):
            reg[name](sub)

    p = sub.add_parser("read", help="read memory (hexdump, or typed values)")
    add_target_argument(p)
    p.add_argument("address", help="address expression: 0x1234, game.exe+0x10, [game.exe+0x10]+8")
    p.add_argument("type", nargs="?", help="value type (i8..u64, f32, f64); omit for a hexdump")
    p.add_argument("-n", "--count", type=lambda s: parse_int(s), help="values (or bytes) to read")
    p.add_argument("--hex", action="store_true", help="print integers in hex")
    p.set_defaults(func=cmd_read)

    p = sub.add_parser("write", help="write a typed value")
    add_target_argument(p)
    p.add_argument("address", help="address expression")
    p.add_argument("type", help="value type")
    p.add_argument("value", help="new value")
    p.set_defaults(func=cmd_write)

    p = sub.add_parser("pe", help="show PE header and sections of an executable on disk")
    p.add_argument("exe", nargs="?", help="executable (default: the profile's)")
    p.set_defaults(func=cmd_pe)

    p = sub.add_parser("sigs", help="list a sigs.ini, or resolve it statically against an executable")
    p.add_argument("sigs", nargs="?", help="path of the sigs.ini file (default: the profile's)")
    p.add_argument("--exe", help="resolve every signature against this executable (on disk)")
    p.add_argument("--name", help="only signatures whose name contains this text")
    p.set_defaults(func=cmd_sigs)

    p = sub.add_parser("profiles", help="list game profiles, show one, or create one ('profiles new')",
                       description="'profiles' lists the game profiles, 'profiles NAME' shows one, 'profiles new "
                                   "NAME --process GAME.exe' creates paradox_re/profiles/NAME.toml with an empty "
                                   "sigs.ini and a trainer.json (default: <repo>/NAME/).",
                       epilog="examples:\n"
                              "  profiles\n"
                              "  profiles sr2030\n"
                              "  profiles new mygame --process MyGame.exe --exe \"C:\\Games\\My Game\\MyGame.exe\"\n",
                       formatter_class=ExamplesFormatter)
    p.add_argument("names", nargs="*", metavar="NAME", help="profile to show, or: new NAME")
    p.add_argument("--process", metavar="GAME.exe", help="(new) process name of the game")
    p.add_argument("--exe", help="(new) the game's exe on disk")
    p.add_argument("--sigs", help="(new) sigs.ini to create (default: <repo>/NAME/sigs.ini)")
    p.add_argument("--cheats", help="(new) cheat file to create (default: trainer.json next to the sigs.ini)")
    p.add_argument("--title", help="(new) display name (default: from the process name)")
    p.add_argument("--module", help="(new) module the signatures scan (default: the process)")
    p.add_argument("-o", "--output", help="(new) profile file (default: paradox_re/profiles/NAME.toml)")
    p.add_argument("--force", action="store_true", help="(new) overwrite an existing profile file")
    p.set_defaults(func=cmd_profiles)

    p = sub.add_parser("doctor", help="show environment and module status")
    p.set_defaults(func=cmd_doctor)
    return ap


def main(argv=None) -> int:
    """Parse and run one command. --profile is applied for the duration of the command: the active
    profile is set and its process becomes the default -p target (PARADOX_RE_PROCESS)."""
    from . import profiles
    from .process import TARGET_ENV
    argv = list(sys.argv[1:] if argv is None else argv)
    argv, spec = split_profile(argv)
    spec = spec or os.environ.get(profiles.PROFILE_ENV) or None
    prof = profiles.load_profile(spec) if spec else None
    saved_env = os.environ.get(TARGET_ENV)
    try:
        profiles.set_active(prof)
        if prof is not None and prof.process and not saved_env:
            os.environ[TARGET_ENV] = prof.process
        args = build_parser().parse_args(argv)
        return args.func(args)
    finally:
        profiles.set_active(None)
        if saved_env is None:
            os.environ.pop(TARGET_ENV, None)
        else:
            os.environ[TARGET_ENV] = saved_env


def entry() -> None:
    run_main(main)


__all__ = ["FEATURE_MODULES", "build_parser", "entry", "main", "split_profile"]
