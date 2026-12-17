"""Engine detection from the files on disk (static, read only).

    info = detect(r"C:/.../Game.exe")
    info.engine, info.variant, info.version, info.evidence, info.files, info.details, info.notes

Recognised: Unity (Mono or IL2CPP, with the Unity version and the IL2CPP metadata version), Unreal
Engine (UE4/UE5, version from the exe), Godot (.pck or embedded), GameMaker (data.win), RPG Maker
(MV/MZ/VX Ace/VX/XP/2000-2003), Source and Source 2, CryEngine, XNA/FNA/MonoGame, Ren'Py, NW.js /
Electron, Java, else "custom" (with the graphics API from the imports).

The install root ('game root') is found from the exe path: the folder under steamapps/common, else
the exe's folder, moved up over Binaries/Win64-style folders. Only names, sizes and a few header
bytes are read; nothing is executed and nothing is written.

'paradox-re engine --exe PATH' prints the result.
"""
from __future__ import annotations

import fnmatch
import json
import os
import re
import struct
import sys
from dataclasses import dataclass, field

from .util import ParadoxError, fmt_size, print_kv, print_table

# Anti-cheat products by file name (lower case; '*' wildcard). Same list as the trainer engine
# (engine/src/process.cpp knownAntiCheatModules), plus their install folders.
ANTICHEAT_FILES = [
    ("EasyAntiCheat", "easyanticheat*"), ("BattlEye", "beclient*"), ("BattlEye", "beservice*"),
    ("Vanguard", "vgk*"), ("Vanguard", "valorant-win64-shipping.exe"),
    ("nProtect GameGuard", "npgg*"), ("nProtect GameGuard", "gamemon*"), ("nProtect GameGuard", "gameguard*"),
    ("XIGNCODE", "x3.xem"), ("XIGNCODE", "x3_x64.xem"), ("XIGNCODE", "xcorona*"), ("XIGNCODE", "xigncode*"),
    ("PunkBuster", "pbcl.dll"), ("PunkBuster", "pbcls.dll"), ("PunkBuster", "pbsv.dll"), ("PunkBuster", "pbag.dll"),
    ("Ricochet", "cod.exe"), ("Ricochet", "modernwarfare.exe"), ("Ricochet", "blackopscoldwar.exe"),
    ("Ricochet", "vanguard.exe"), ("Equ8", "equ8*"), ("mhyprot", "mhyprot*"), ("ACE (Tencent)", "ace-*.sys"),
]
ANTICHEAT_DIRS = [("EasyAntiCheat", "easyanticheat"), ("BattlEye", "battleye"), ("PunkBuster", "pb"),
                  ("nProtect GameGuard", "gameguard"), ("XIGNCODE", "xigncode")]

_UP_DIRS = {"win64", "win32", "x64", "x86", "bin", "bin64", "bin32", "binaries", "retail", "wingdk"}
_UNITY_VER = re.compile(rb"(20\d\d\.\d+\.\d+[abfpx]\d+|[3-6]\.\d+\.\d+[abfpx]\d+)")
_UE_VER = re.compile(rb"\+\+UE([45])\+Release-([45]\.\d+)")
_UE_VER_W = re.compile(rb"\+\0\+\0U\0E\0([45])\0\+\0R\0e\0l\0e\0a\0s\0e\0-\0([45])\0\.\0(\d)\0(\d?)\0?")

LIST_LIMIT = 4000          # directory entries looked at, at most, per walk


class EngineError(ParadoxError):
    pass


@dataclass
class EngineInfo:
    engine: str = "custom"
    variant: str = ""
    version: str = ""
    confidence: str = "low"
    root: str = ""
    exe: str = ""
    evidence: list = field(default_factory=list)       # paths (absolute) or short facts
    files: dict = field(default_factory=dict)          # role -> absolute path
    details: dict = field(default_factory=dict)
    notes: list = field(default_factory=list)          # next steps for a trainer author
    anticheat: list = field(default_factory=list)      # [(product, absolute path)]

    @property
    def title(self) -> str:
        t = self.engine
        if self.variant:
            t += " (%s)" % self.variant
        if self.version:
            t += " " + self.version
        return t

    def to_dict(self) -> dict:
        return {"engine": self.engine, "variant": self.variant, "version": self.version,
                "confidence": self.confidence, "root": self.root, "exe": self.exe, "evidence": list(self.evidence),
                "files": dict(self.files), "details": dict(self.details), "notes": list(self.notes),
                "anticheat": [{"product": p, "file": f} for p, f in self.anticheat]}


# ================================================================== file system helpers
def _ls(path: str) -> list[str]:
    try:
        return sorted(os.listdir(path))[:LIST_LIMIT]
    except OSError:
        return []


def _find_ci(folder: str, name: str) -> str | None:
    """Case-insensitive lookup of one entry in a folder."""
    p = os.path.join(folder, name)
    if os.path.exists(p):
        return p
    low = name.lower()
    for n in _ls(folder):
        if n.lower() == low:
            return os.path.join(folder, n)
    return None


def _path_ci(base: str, *parts: str) -> str | None:
    cur = base
    for p in parts:
        nxt = _find_ci(cur, p)
        if nxt is None:
            return None
        cur = nxt
    return cur


def _head(path: str, n: int, offset: int = 0) -> bytes:
    try:
        with open(path, "rb") as f:
            if offset < 0:
                f.seek(0, 2)
                f.seek(max(0, f.tell() + offset))
            else:
                f.seek(offset)
            return f.read(n)
    except OSError:
        return b""


def walk_limited(root: str, max_depth: int = 4, limit: int = LIST_LIMIT):
    """(dirpath, dirnames, filenames) like os.walk, depth- and count-limited, sorted."""
    count = 0
    stack = [(root, 0)]
    while stack:
        d, depth = stack.pop(0)
        try:
            entries = sorted(os.scandir(d), key=lambda e: e.name.lower())
        except OSError:
            continue
        dirs, files = [], []
        for e in entries:
            count += 1
            if count > limit:
                return
            try:
                (dirs if e.is_dir(follow_symlinks=False) else files).append(e.name)
            except OSError:
                continue
        yield d, dirs, files
        if depth < max_depth:
            stack.extend((os.path.join(d, x), depth + 1) for x in dirs)


def game_root(exe: str) -> str:
    """The game's install folder for an exe: <...>/steamapps/common/<Game> when the exe is inside a
    Steam library, else the exe's folder moved up over Binaries/Win64-like folders (and the Unreal
    project folder above Binaries)."""
    exe = os.path.abspath(exe)
    parts = exe.replace("/", "\\").split("\\")
    low = [p.lower() for p in parts]
    for i in range(len(low) - 2):
        if low[i] == "steamapps" and low[i + 1] in ("common", "sourcemods") and i + 3 < len(parts):
            return "\\".join(parts[:i + 3])
    if len(low) >= 5 and low[-4:-1] == ["game", "bin", "win64"]:         # Source 2
        return "\\".join(parts[:-4])
    d = os.path.dirname(exe)
    for _ in range(3):
        if os.path.basename(d).lower() in _UP_DIRS and os.path.dirname(d) != d:
            d = os.path.dirname(d)
        else:
            break
    # Unreal: <root>/<Project>/Binaries/Win64/<Project>-Win64-Shipping.exe -> <root>
    if os.path.basename(os.path.dirname(exe)).lower() in ("win64", "wingdk") and \
            os.path.basename(os.path.dirname(os.path.dirname(exe))).lower() == "binaries":
        proj = os.path.dirname(os.path.dirname(os.path.dirname(exe)))
        up = os.path.dirname(proj)
        if _find_ci(up, "Engine") and up != proj:
            return up
        return proj
    return d


def find_anticheat(root: str, extra_names=()) -> list[tuple[str, str]]:
    """Anti-cheat products whose files or folders are in the install folder (depth 4) or among
    extra_names (module names of a running process). Returns [(product, path or name)]."""
    found = []
    seen = set()

    def check(name: str, path: str, is_dir: bool) -> None:
        low = name.lower()
        pats = ANTICHEAT_DIRS if is_dir else ANTICHEAT_FILES
        for product, pat in pats:
            if (fnmatch.fnmatchcase(low, pat) if not is_dir else low == pat) and (product, path) not in seen:
                seen.add((product, path))
                found.append((product, path))

    if root and os.path.isdir(root):
        for d, dirs, files in walk_limited(root, 4):
            for n in dirs:
                check(n, os.path.join(d, n), True)
            for n in files:
                check(n, os.path.join(d, n), False)
    for n in extra_names:
        check(os.path.basename(n), n, False)
    return found


# ================================================================== Steam
def _acf_values(path: str, keys=("appid", "name", "buildid", "installdir")) -> dict:
    """Selected top-level keys of a Steam appmanifest (.acf). Only these keys are read; the file
    also holds account data (LastOwner), which is never returned."""
    out = {}
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            text = f.read(65536)
    except OSError:
        return out
    for m in re.finditer(r'^\s*"(\w+)"\s+"([^"\r\n]*)"', text, re.M):
        k = m.group(1).lower()
        if k in keys and k not in out:
            out[k] = m.group(2)
    return out


def steam_info(exe: str, root: str | None = None) -> dict:
    """Steam facts of an install: app id (steam_appid.txt next to the exe or in the root, or the
    appmanifest_<id>.acf of the library whose installdir is the root folder), name, buildid, and
    whether steam_api(64).dll ships with the game."""
    root = root or game_root(exe)
    out: dict = {}
    for d in dict.fromkeys([os.path.dirname(os.path.abspath(exe)), root]):
        p = _find_ci(d, "steam_appid.txt")
        if p:
            try:
                with open(p, "r", encoding="ascii", errors="replace") as f:
                    t = f.read(64).strip()
                if t.isdigit():
                    out["appid"] = int(t)
                    out["appid_source"] = "steam_appid.txt"
                    break
            except OSError:
                pass
    common = os.path.dirname(root)
    if os.path.basename(common).lower() == "common":
        steamapps = os.path.dirname(common)
        inst = os.path.basename(root).lower()
        for n in _ls(steamapps):
            if n.lower().startswith("appmanifest_") and n.lower().endswith(".acf"):
                vals = _acf_values(os.path.join(steamapps, n))
                if vals.get("installdir", "").lower() == inst:
                    if vals.get("appid", "").isdigit():
                        out.setdefault("appid", int(vals["appid"]))
                        out.setdefault("appid_source", "appmanifest")
                    if vals.get("name"):
                        out["name"] = vals["name"]
                    if vals.get("buildid"):
                        out["buildid"] = vals["buildid"]
                    break
    for d in dict.fromkeys([os.path.dirname(os.path.abspath(exe)), root]):
        for n in ("steam_api64.dll", "steam_api.dll"):
            if _find_ci(d, n):
                out["steam_api"] = n
                break
        if "steam_api" in out:
            break
    return out


# ================================================================== detectors
def _unity_version(data_dir: str, exe_dir: str) -> str:
    for n in ("globalgamemanagers", "data.unity3d", "mainData", "level0", "unity default resources"):
        p = _find_ci(data_dir, n)
        if p and os.path.isfile(p):
            m = _UNITY_VER.search(_head(p, 4096))
            if m:
                return m.group(1).decode("ascii")
    p = _find_ci(exe_dir, "UnityPlayer.dll")
    if p:
        try:
            from .peinfo import PEInfo
            with PEInfo.load(p) as info:
                v = info.version.get("ProductVersion") or info.version.get("FileVersion") or ""
            m = _UNITY_VER.search(v.encode("ascii", "replace"))
            if m:
                return m.group(1).decode("ascii")
            if v:
                return v.split(" ")[0]
        except ParadoxError:
            pass
    return ""


def il2cpp_metadata_version(path: str) -> int | None:
    """Version field of global-metadata.dat (magic 0xFAB11BAF), or None."""
    h = _head(path, 8)
    if len(h) == 8 and struct.unpack_from("<I", h, 0)[0] == 0xFAB11BAF:
        return struct.unpack_from("<i", h, 4)[0]
    return None


def _detect_unity(info: EngineInfo, exe: str) -> bool:
    exe_dir = os.path.dirname(exe)
    stem = os.path.splitext(os.path.basename(exe))[0]
    data = _find_ci(exe_dir, stem + "_Data")
    if data is None:
        data = next((os.path.join(exe_dir, n) for n in _ls(exe_dir)
                     if n.lower().endswith("_data") and os.path.isdir(os.path.join(exe_dir, n))
                     and _find_ci(os.path.join(exe_dir, n), "globalgamemanagers")), None)
    player = _find_ci(exe_dir, "UnityPlayer.dll")
    if data is None and player is None:
        return False
    info.engine = "Unity"
    info.confidence = "high" if player and data else "medium"
    if player:
        info.evidence.append(player)
        info.files["unity_player"] = player
    if data:
        info.evidence.append(data)
        info.files["data_dir"] = data
    game_asm = _find_ci(exe_dir, "GameAssembly.dll")
    meta = _path_ci(data, "il2cpp_data", "Metadata", "global-metadata.dat") if data else None
    managed = _unity_game_assembly(data, stem) if data else None
    if game_asm or meta:
        info.variant = "IL2CPP"
        if game_asm:
            info.files["game_assembly"] = game_asm
            info.evidence.append(game_asm)
        if meta:
            info.files["global_metadata"] = meta
            info.evidence.append(meta)
            v = il2cpp_metadata_version(meta)
            info.details["il2cpp_metadata_version"] = v if v is not None else "unknown (encrypted or modified header)"
            try:
                info.details["il2cpp_metadata_size"] = os.path.getsize(meta)
            except OSError:
                pass
        info.notes.append("IL2CPP: the C# code is compiled to native code in GameAssembly.dll. 'paradox-re il2cpp' "
                          "reads GameAssembly.dll and global-metadata.dat and lists every class with its field "
                          "offsets and method addresses (metadata versions 27, 29, 31 and 108).")
    elif managed:
        info.variant = "Mono"
        info.files["assembly_csharp"] = managed
        info.evidence.append(managed)
        mono = _find_ci(exe_dir, "MonoBleedingEdge") or _find_ci(exe_dir, "Mono")
        if mono:
            info.evidence.append(mono)
        firstpass = _path_ci(data, "Managed", "Assembly-CSharp-firstpass.dll")
        if firstpass:
            info.files["assembly_csharp_firstpass"] = firstpass
        info.notes.append("Mono: classes and fields come from %s (see unity_types.txt and unity_candidates.txt). "
                          "Field offsets are decided at runtime; scan for the value, or use an in-game helper that calls "
                          "the game's classes by name (docs/platform/CHEAT_FILE.md, \"In-game helpers\"; plugins/volcanoids "
                          "is one)." % os.path.basename(managed))
    else:
        info.variant = "unknown backend"
    v = _unity_version(data or "", exe_dir)
    if v:
        info.version = v
    return True


def _unity_game_assembly(data: str, stem: str) -> str | None:
    """The DLL with the game's own C# code: Assembly-CSharp.dll, unless the developer gave it another
    name. Then it is the one named like the game, else the largest that is no known library."""
    usual = _path_ci(data, "Managed", "Assembly-CSharp.dll")
    if usual:
        return usual
    managed = _find_ci(data, "Managed")
    if not managed:
        return None
    names = [n for n in _ls(managed) if n.lower().endswith(".dll")
             and not n.lower().startswith(("unity", "system", "mono.", "mscorlib", "netstandard", "newtonsoft", "microsoft.", "steamworks",
                                           "com.rlabrecque", "facepunch", "icsharpcode", "discord", "dotween", "fmod", "nunit", "i18n"))]
    named = next((n for n in names if n.lower() == stem.lower().replace(" ", "") + ".dll"), None)
    if not named and names:
        named = max(names, key=lambda n: os.path.getsize(os.path.join(managed, n)))
    return os.path.join(managed, named) if named else None


def ue_version_from_resource(strings: dict, fixed: dict) -> str:
    """The Unreal version from an exe's version resource: '5.3' from a '++UE5+Release-5.3' product or
    file version text, else '5.3.2' from the fixed file version of a build made from source (whose
    text is only 'UE5-CL-0'), else ''."""
    for k in ("ProductVersion", "FileVersion"):
        m = re.search(r"UE([45])\+Release-([45]\.\d+)", strings.get(k, ""))
        if m:
            return m.group(2)
    m = re.match(r"UE([45])-CL-", strings.get("ProductVersion", ""))
    parts = fixed.get("file_version", "").split(".")
    if m and len(parts) == 4 and parts[0] == m.group(1) and all(x.isdigit() for x in parts):
        return ".".join(parts[:3])
    return ""


def _scan_ue_version(path: str, max_bytes: int = 1 << 30) -> str:
    """'4.27' / '5.3' from the '++UE4+Release-4.27' build string inside an Unreal exe."""
    try:
        import mmap
        with open(path, "rb") as f:
            size = os.fstat(f.fileno()).st_size
            if size == 0:
                return ""
            with mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as mm:
                end = min(size, max_bytes)
                m = _UE_VER.search(mm, 0, end)
                if m:
                    return m.group(2).decode("ascii")
                m = _UE_VER_W.search(mm, 0, end)
                if m:
                    return "%s.%s%s" % (m.group(2).decode(), m.group(3).decode(), (m.group(4) or b"").decode())
    except (OSError, ValueError):
        pass
    return ""


def _detect_unreal(info: EngineInfo, exe: str, root: str) -> bool:
    name = os.path.basename(exe).lower()
    shipping = None
    if re.search(r"-(win64|wingdk|win32)-(shipping|test|development)\.exe$", name):
        shipping = exe
    else:
        # a launcher stub in the root: <root>/<Project>/Binaries/Win64/<Project>-Win64-Shipping.exe
        for proj in _ls(root):
            b = _path_ci(root, proj, "Binaries", "Win64") or _path_ci(root, proj, "Binaries", "WinGDK")
            if b:
                for n in _ls(b):
                    if re.search(r"-(win64|wingdk)-shipping\.exe$", n.lower()):
                        shipping = os.path.join(b, n)
                        break
            if shipping:
                break
    engine_dir = _find_ci(root, "Engine")
    paks = None
    for proj in _ls(root):
        p = _path_ci(root, proj, "Content", "Paks")
        if p:
            paks = p
            break
    if not shipping and not (engine_dir and paks):
        return False
    info.engine = "Unreal Engine"
    info.confidence = "high" if shipping and (engine_dir or paks) else "medium"
    for p in (shipping, engine_dir, paks):
        if p:
            info.evidence.append(p)
    if shipping:
        info.files["shipping_exe"] = shipping
        if os.path.normcase(shipping) != os.path.normcase(exe):
            info.notes.append("The game process is %s (the exe you named is a launcher); use it for -p and the "
                              "profile's process and exe." % os.path.basename(shipping))
    if paks:
        info.files["paks"] = paks
        try:
            info.details["pak_files"] = len([n for n in _ls(paks) if n.lower().endswith((".pak", ".utoc"))])
        except OSError:
            pass
    ver = ""
    target = shipping or exe
    try:
        from .peinfo import PEInfo
        with PEInfo.load(target) as pi:
            ver = ue_version_from_resource(pi.version, pi.fixed_version)
    except ParadoxError:
        pass
    if not ver:
        ver = _scan_ue_version(target)
    if ver:
        info.version = ver
        info.variant = "UE" + ver.split(".")[0]
    elif shipping and (_path_ci(root, "Engine", "Binaries", "ThirdParty") or engine_dir):
        info.variant = "UE4/UE5"
    info.notes.append("Unreal: native classes register their reflected members in tables in the exe; "
                      "'paradox-re unreal' reads them (classes, property offsets, native functions; made for UE "
                      "5.3). Blueprint classes live in the game's assets. The find wizard works as usual on the "
                      "Shipping exe.")
    return True


def _detect_godot(info: EngineInfo, exe: str) -> bool:
    exe_dir = os.path.dirname(exe)
    stem = os.path.splitext(os.path.basename(exe))[0]
    pck = _find_ci(exe_dir, stem + ".pck")
    embedded = False
    if pck is None:
        tail = _head(exe, 12, -12)
        if tail[-4:] == b"GDPC":
            embedded = True
            pck = exe
    if pck is None:
        return False
    info.engine = "Godot"
    info.confidence = "high"
    info.evidence.append(pck)
    info.files["pck"] = pck
    head = b""
    if not embedded:
        head = _head(pck, 20)
    else:
        size = struct.unpack_from("<Q", _head(exe, 12, -12), 0)[0]
        try:
            total = os.path.getsize(exe)
            head = _head(exe, 20, total - 12 - size)
        except (OSError, struct.error):
            head = b""
    if head[:4] == b"GDPC" and len(head) >= 20:
        fmt, major, minor, patch = struct.unpack_from("<IIII", head, 4)
        info.version = "%d.%d.%d" % (major, minor, patch)
        info.details["pck_format"] = fmt
        info.variant = "Godot %d" % major
    info.details["pck_embedded"] = embedded
    info.notes.append("Godot: game logic is GDScript (or C#) inside the .pck. Values live in script variables; "
                      "a pck explorer (for example gdsdecomp) shows the scripts and their variable names.")
    return True


def _gm_chunks(path: str, limit: int = 64) -> list[tuple[str, int]]:
    out = []
    try:
        with open(path, "rb") as f:
            hdr = f.read(8)
            if hdr[:4] != b"FORM":
                return out
            total = struct.unpack_from("<I", hdr, 4)[0] + 8
            pos = 8
            while pos + 8 <= total and len(out) < limit:
                f.seek(pos)
                ch = f.read(8)
                if len(ch) < 8:
                    break
                name = ch[:4].decode("latin-1")
                size = struct.unpack_from("<I", ch, 4)[0]
                out.append((name, size))
                if name == "GEN8":
                    out.append(("#bytecode", f.read(2)[1:2][0] if size >= 2 else 0))
                pos += 8 + size
    except (OSError, IndexError, struct.error):
        pass
    return out


def _detect_gamemaker(info: EngineInfo, exe: str) -> bool:
    exe_dir = os.path.dirname(exe)
    data = _find_ci(exe_dir, "data.win") or _find_ci(exe_dir, "game.unx") or _find_ci(exe_dir, "game.ios")
    if data is None:
        return False
    chunks = _gm_chunks(data)
    if not chunks:
        return False
    info.engine = "GameMaker"
    info.confidence = "high"
    info.evidence.append(data)
    info.files["data_win"] = data
    names = [n for n, _s in chunks if not n.startswith("#")]
    info.details["chunks"] = names
    bc = dict(chunks).get("#bytecode")
    if bc:
        info.details["bytecode_version"] = bc
    code = dict(chunks).get("CODE")
    info.variant = "VM" if code else "YYC (compiled)"
    info.notes.append("GameMaker: UndertaleModTool opens data.win (variables, scripts, objects). VM games keep "
                      "variables in instance maps; YYC games compile the code to native.")
    return True


def _detect_rpgmaker(info: EngineInfo, exe: str, root: str) -> bool:
    exe_dir = os.path.dirname(exe)
    checks = [
        ("MZ", ("js", "rmmz_core.js")), ("MZ", ("www", "js", "rmmz_core.js")),
        ("MV", ("www", "js", "rpg_core.js")), ("MV", ("js", "rpg_core.js")),
        ("VX Ace", ("Game.rgss3a",)), ("VX", ("Game.rgss2a",)), ("XP", ("Game.rgssad",)),
        ("2000/2003", ("RPG_RT.ldb",)), ("2000/2003", ("RPG_RT.exe",)),
    ]
    for base in dict.fromkeys([exe_dir, root]):
        for variant, parts in checks:
            p = _path_ci(base, *parts)
            if p:
                info.engine = "RPG Maker"
                info.variant = variant
                info.confidence = "high"
                info.evidence.append(p)
                if variant in ("MV", "MZ"):
                    info.notes.append("RPG Maker %s: an NW.js game; state lives in JavaScript objects ($gameParty._gold, "
                                      "$gameActors). Scans work on the nw.exe/Game.exe process; values are often "
                                      "doubles (f64)." % variant)
                else:
                    info.notes.append("RPG Maker %s: Ruby (RGSS) game; values are Ruby objects (integers are stored "
                                      "as 2n+1), so scan for 2*value+1 as i32." % variant)
                return True
        for n in _ls(base):
            if re.fullmatch(r"rgss\d+\w*\.dll", n.lower()):
                info.engine, info.variant, info.confidence = "RPG Maker", "XP/VX/VX Ace (RGSS)", "medium"
                info.evidence.append(os.path.join(base, n))
                return True
    return False


def _detect_source(info: EngineInfo, exe: str, root: str) -> bool:
    exe_dir = os.path.dirname(exe)
    e2 = _find_ci(exe_dir, "engine2.dll") or _path_ci(root, "game", "bin", "win64", "engine2.dll")
    if e2:
        info.engine, info.confidence = "Source 2", "high"
        info.evidence.append(e2)
        return True
    eng = _path_ci(root, "bin", "engine.dll") or _path_ci(root, "bin", "x64", "engine.dll") or \
        _find_ci(exe_dir, "engine.dll")
    if eng and (_find_ci(root, "hl2.exe") or any(_path_ci(root, d, "gameinfo.txt") for d in _ls(root)[:200])
                or _path_ci(root, "bin", "client.dll") or _find_ci(exe_dir, "tier0.dll")):
        info.engine, info.confidence = "Source", "high"
        info.evidence.append(eng)
        return True
    return False


def _detect_misc(info: EngineInfo, exe: str, root: str, imports: list[str], is_dotnet: bool) -> bool:
    exe_dir = os.path.dirname(exe)
    names = {n.lower(): n for n in _ls(exe_dir)}
    rules = [
        ("CryEngine", "", ("crysystem.dll", "cryrenderd3d11.dll", "cryaction.dll")),
        ("XNA/FNA/MonoGame (.NET)", "FNA", ("fna.dll",)),
        ("XNA/FNA/MonoGame (.NET)", "MonoGame", ("monogame.framework.dll",)),
        ("XNA/FNA/MonoGame (.NET)", "XNA", ("microsoft.xna.framework.dll", "microsoft.xna.framework.game.dll")),
        ("NW.js", "", ("nw.dll", "nw_elf.dll", "package.nw")),
        ("Electron", "", ("resources.pak",)),
        ("LOVE (Lua)", "", ("love.dll",)),
        ("Cocos2d-x", "", ("libcocos2d.dll",)),
        ("Adobe AIR", "", ("adobe air",)),
        ("Java", "", ("jre", "jvm.dll", "lwjgl.dll", "lwjgl64.dll")),
    ]
    for engine, variant, files in rules:
        hit = next((names[f] for f in files if f in names), None)
        if hit:
            if engine == "Electron" and not (_path_ci(exe_dir, "resources", "app.asar") or "chrome_100_percent.pak" in names):
                continue
            info.engine, info.variant, info.confidence = engine, variant, "medium"
            info.evidence.append(os.path.join(exe_dir, hit))
            if engine.startswith("XNA"):
                info.notes.append(".NET game: the game code is the exe itself (a .NET assembly); its types are "
                                  "listed in unity_types.txt like a Unity Mono game.")
            if engine == "Java":
                info.notes.append("Java game: its code is compiled while it runs, so it has no fixed bytes on disk for signatures. "
                                  "Read its classes with 'paradox-re java info --exe PATH' and use an in-game helper "
                                  "(docs/platform/CHEAT_FILE.md, \"In-game helpers\"; plugins/eden-crafters is one).")
            return True
    if _find_ci(root, "renpy") and _find_ci(root, "game"):
        info.engine, info.confidence = "Ren'Py", "high"
        info.evidence.append(_find_ci(root, "renpy"))
        return True
    # A modern .NET app: a small native exe, its code in the DLLs beside it.
    config = names.get(os.path.splitext(os.path.basename(exe))[0].lower() + ".runtimeconfig.json")
    if config:
        own = "coreclr.dll" in names
        info.engine, info.variant, info.confidence = ".NET", "brings its own runtime" if own else "uses the installed runtime", "high"
        info.evidence.append(os.path.join(exe_dir, config))
        info.notes.append(".NET game: its code is compiled while it runs, so it has no fixed bytes on disk for signatures. "
                          "Use an in-game helper instead (docs/platform/CHEAT_FILE.md, \"In-game helpers\"; plugins/rimworld is one): "
                          "it calls the game's own classes by name.")
        return True
    if is_dotnet:
        info.engine, info.variant, info.confidence = ".NET", "", "medium"
        info.evidence.append("the exe is a .NET assembly")
        info.notes.append(".NET game: its types are listed in unity_types.txt (same reader as Unity Mono).")
        return True
    return False


GRAPHICS = [("d3d12.dll", "Direct3D 12"), ("d3d11.dll", "Direct3D 11"), ("d3d10.dll", "Direct3D 10"),
            ("d3d10_1.dll", "Direct3D 10.1"), ("d3d9.dll", "Direct3D 9"), ("d3d8.dll", "Direct3D 8"),
            ("ddraw.dll", "DirectDraw"), ("vulkan-1.dll", "Vulkan"), ("opengl32.dll", "OpenGL"),
            ("dxgi.dll", "DXGI")]
NETWORK = [("ws2_32.dll", "Winsock"), ("wsock32.dll", "Winsock (old)"), ("winhttp.dll", "WinHTTP"),
           ("wininet.dll", "WinINet"), ("steamnetworkingsockets.dll", "Steam networking sockets"),
           ("gamenetworkingsockets.dll", "GameNetworkingSockets"), ("eossdk-win64-shipping.dll", "Epic Online Services"),
           ("galaxy64.dll", "GOG Galaxy"), ("galaxy.dll", "GOG Galaxy"), ("discord_game_sdk.dll", "Discord Game SDK"),
           ("libcurl.dll", "libcurl"), ("libcurl-x64.dll", "libcurl"), ("photon3unity3d.dll", "Photon")]
PLATFORM = [("steam_api64.dll", "Steam API"), ("steam_api.dll", "Steam API"), ("xinput1_4.dll", "XInput"),
            ("xinput1_3.dll", "XInput"), ("xinput9_1_0.dll", "XInput"), ("dinput8.dll", "DirectInput 8"),
            ("fmod.dll", "FMOD"), ("fmod64.dll", "FMOD"), ("fmodstudio.dll", "FMOD Studio"),
            ("aksoundengine.dll", "Wwise"), ("bink2w64.dll", "Bink video"), ("binkw64.dll", "Bink video"),
            ("physx3_x64.dll", "PhysX"), ("phonon.dll", "Steam Audio"), ("xaudio2_9.dll", "XAudio2"),
            ("openal32.dll", "OpenAL"), ("sdl2.dll", "SDL2"), ("sdl3.dll", "SDL3"), ("lua51.dll", "Lua"),
            ("lua5.1.dll", "Lua"), ("luajit.dll", "LuaJIT"), ("python3.dll", "Python"), ("mono-2.0-bdwgc.dll", "Mono")]


def classify_imports(dlls) -> dict:
    """{'graphics': [...], 'network': [...], 'platform': [...]} from dll names (imports or files)."""
    low = {d.lower() for d in dlls}
    out = {}
    for key, table in (("graphics", GRAPHICS), ("network", NETWORK), ("platform", PLATFORM)):
        out[key] = list(dict.fromkeys(label for dll, label in table if dll in low))
    out["steam_api"] = any(d in low for d in ("steam_api64.dll", "steam_api.dll"))
    return out


def detect(exe: str, *, peinfo=None) -> EngineInfo:
    """Detect the engine of the game whose exe is 'exe' (a path on disk)."""
    exe = os.path.abspath(exe)
    if not os.path.isfile(exe):
        raise EngineError("exe not found: %s" % exe)
    root = game_root(exe)
    info = EngineInfo(root=root, exe=exe)
    own = peinfo
    if own is None:
        try:
            from .peinfo import PEInfo
            own = PEInfo.load(exe, keep_open=False)
        except ParadoxError as e:
            info.details["pe_error"] = str(e)
            own = None
    imports = own.all_imports() if own is not None else []
    is_dotnet = bool(own is not None and own.is_dotnet)
    for det in (lambda: _detect_unity(info, exe), lambda: _detect_unreal(info, exe, root),
                lambda: _detect_godot(info, exe), lambda: _detect_gamemaker(info, exe),
                lambda: _detect_rpgmaker(info, exe, root), lambda: _detect_source(info, exe, root),
                lambda: _detect_misc(info, exe, root, imports, is_dotnet)):
        if det():
            break
    else:
        info.engine = "custom"
        info.confidence = "low"
        info.notes.append("No known engine found: probably an in-house engine. Use the find wizard (scan, trace, "
                          "signatures); the RTTI class names (rtti_classes.txt) hint at the object model.")
    exe_dir_dlls = [n for n in _ls(os.path.dirname(exe)) if n.lower().endswith(".dll")]
    info.details["imports"] = classify_imports(imports + exe_dir_dlls)
    info.anticheat = find_anticheat(root)
    if info.anticheat:
        info.notes.insert(0, "Anti-cheat files found (%s): do not attach Paradox RE to this game. Static data "
                             "only." % ", ".join(sorted({p for p, _f in info.anticheat})))
    return info


# ================================================================== command
def cmd_engine(args) -> int:
    from . import profiles
    exe = args.exe
    if not exe:
        prof = profiles.active()
        exe = prof.exe if prof is not None else None
    if not exe:
        raise EngineError("engine needs --exe PATH (or --profile with an exe)")
    info = detect(exe)
    if args.json:
        json.dump(info.to_dict(), sys.stdout, indent=1)
        print()
        return 0
    imp = info.details.get("imports", {})
    rows = [("exe", info.exe), ("install root", info.root), ("engine", info.title),
            ("confidence", info.confidence)]
    for k, v in info.details.items():
        if k != "imports":
            rows.append((k.replace("_", " "), v if not isinstance(v, list) else ", ".join(map(str, v))))
    rows += [("graphics", ", ".join(imp.get("graphics", [])) or "-"),
             ("network", ", ".join(imp.get("network", [])) or "-"),
             ("libraries", ", ".join(imp.get("platform", [])) or "-"),
             ("anti-cheat", ", ".join(sorted({p for p, _f in info.anticheat})) or "none found")]
    print_kv(rows)
    if info.evidence:
        print()
        print_table(["EVIDENCE"], [(e,) for e in info.evidence])
    if info.files:
        print()
        rows = []
        for k, p in info.files.items():
            try:
                size = fmt_size(os.path.getsize(p)) if os.path.isfile(p) else "dir"
            except OSError:
                size = "?"
            rows.append((k, size, p))
        print_table(["FILE", "SIZE", "PATH"], rows, align="lrl")
    managed = info.files.get("assembly_csharp") or (info.exe if info.engine.startswith((".NET", "XNA")) else None)
    if args.candidates and managed:
        from .dotnet import Assembly, cheat_candidates
        asm = Assembly.from_file(managed)
        cands = cheat_candidates(asm.types, args.candidates)
        print()
        print("%d types in %s" % (len(asm.types), os.path.basename(asm.path)))
        print_table(["SCORE", "CLASS", "FIELD", "TYPE", "WHY"],
                    [(c.score, c.type.full_name, c.field.display_name, c.field.type, c.reason) for c in cands],
                    align="rllll")
    if info.notes:
        print()
        for n in info.notes:
            print("note: " + n)
    return 0


def register_commands(subparsers) -> None:
    from .util import ExamplesFormatter
    p = subparsers.add_parser(
        "engine", help="detect the game engine from the files on disk (Unity Mono/IL2CPP, Unreal, Godot, ...)",
        description="Static, read only: looks at the exe, the files next to it and a few file headers to "
                    "tell the engine, its version and where the useful metadata is.",
        epilog="examples:\n"
               "  engine --exe \"C:\\Games\\My Game\\MyGame.exe\"\n"
               "  engine --profile mygame --candidates 30      Unity Mono: likely cheat fields\n"
               "  engine --exe Game.exe --json\n",
        formatter_class=ExamplesFormatter)
    p.add_argument("--exe", help="the game's exe on disk (default: the profile's)")
    p.add_argument("--json", action="store_true", help="print the result as JSON")
    p.add_argument("--candidates", type=int, default=0, metavar="N",
                   help="Unity Mono / .NET: list the N most likely cheat fields from the assembly metadata")
    p.set_defaults(func=cmd_engine)


__all__ = ["ANTICHEAT_FILES", "EngineError", "EngineInfo", "classify_imports", "cmd_engine", "detect",
           "find_anticheat", "game_root", "il2cpp_metadata_version", "register_commands", "steam_info",
           "walk_limited"]
