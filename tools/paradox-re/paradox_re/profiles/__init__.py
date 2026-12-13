"""Game profiles: per-game settings in paradox_re/profiles/<name>.toml.

A profile saves typing and mistakes: the process name to attach to, the module the trainer scans,
the executable on disk that signatures are verified against, the trainer's sigs.ini and defaults
for the find wizard. Every command accepts '--profile NAME' (or the PARADOX_RE_PROFILE variable);
NAME is a profile file name without '.toml', a name or alias declared inside a profile, or a path to
a .toml file anywhere.

Keys (all optional except name):

    name      = "supremeruler2030"         profile name (also the file name)
    title     = "Supreme Ruler 2030"       display name
    aliases   = ["sr2030"]                 other names accepted by --profile
    process   = "Game.exe"                 default -p target of every command
    module    = "Game.exe"                 module the trainer scans (default: the main module)
    exe       = "C:/.../Game.exe"          executable on disk (static analysis, verification)
    sigs      = "../../game/data/sigs.ini" trainer signature file
    cheats    = "../../game/trainer.json"  cheat file (default: trainer.json next to sigs, if present)
    group     = "Wizard"                   group of entries the find wizard writes
    build     = "v1348"                    build label for desc tags (default: PE timestamp)
    notes     = "..."                      free text shown by 'profiles show' and the wizard
    [scan]      types = ["f64", "i32"]     value types the wizard tries for "auto"
    [pointers]  max_depth = 5, max_offset = 0x2000
    [trace]     duration = 15, max_hits = 1000

Relative paths are resolved against tools/paradox-re (util.TOOL_ROOT); ~ and %VARS% are expanded.
"""
from __future__ import annotations

import os
import tomllib
from dataclasses import dataclass, field

from ..util import TOOL_ROOT, ParadoxError

PROFILES_DIR = os.path.dirname(os.path.abspath(__file__))
PROFILE_ENV = "PARADOX_RE_PROFILE"


class ProfileError(ParadoxError):
    pass


@dataclass
class Profile:
    name: str
    path: str
    title: str = ""
    aliases: list = field(default_factory=list)
    process: str | None = None
    module: str | None = None
    exe: str | None = None
    sigs: str | None = None
    cheats: str | None = None
    group: str = ""
    build: str | None = None
    notes: str = ""
    scan: dict = field(default_factory=dict)
    pointers: dict = field(default_factory=dict)
    trace: dict = field(default_factory=dict)
    raw: dict = field(default_factory=dict)

    @property
    def display(self) -> str:
        return self.title or self.name

    def setting(self, section: str, key: str, default=None):
        """A value of one of the [scan] / [pointers] / [trace] tables."""
        table = getattr(self, section, None) or {}
        return table.get(key, default)

    def summary(self) -> list[tuple[str, object]]:
        """(key, value) rows for print_kv."""
        rows = [("name", self.name), ("title", self.title), ("file", self.path)]
        if self.aliases:
            rows.append(("aliases", ", ".join(self.aliases)))
        rows += [("process", self.process or "-"), ("module", self.module or "(main module)"),
                 ("exe", _with_state(self.exe)), ("sigs", _with_state(self.sigs)),
                 ("cheats", _with_state(self.cheats)),
                 ("group", self.group or "-"), ("build", self.build or "(PE timestamp)")]
        for section in ("scan", "pointers", "trace"):
            for k, v in sorted((getattr(self, section) or {}).items()):
                rows.append(("%s.%s" % (section, k), v))
        return rows


def _with_state(path: str | None) -> str:
    if not path:
        return "-"
    return path if os.path.exists(path) else path + "  (not found)"


def resolve_path(value: str | None, base: str = TOOL_ROOT) -> str | None:
    """Expand ~ and %VARS%; relative paths are taken relative to 'base' (tools/paradox-re)."""
    if not value:
        return None
    v = os.path.expandvars(os.path.expanduser(str(value)))
    if not os.path.isabs(v):
        v = os.path.join(base, v)
    return os.path.normpath(v)


def load_profile_file(path: str) -> Profile:
    """Parse one profile file."""
    try:
        with open(path, "rb") as f:
            data = tomllib.load(f)
    except OSError as e:
        raise ProfileError("cannot read profile %s: %s" % (path, e.strerror or e)) from None
    except tomllib.TOMLDecodeError as e:
        raise ProfileError("bad profile %s: %s" % (path, e)) from None
    name = str(data.get("name") or os.path.splitext(os.path.basename(path))[0])
    aliases = data.get("aliases", [])
    if isinstance(aliases, str):
        aliases = [aliases]
    for section in ("scan", "pointers", "trace"):
        if not isinstance(data.get(section, {}), dict):
            raise ProfileError("bad profile %s: [%s] must be a table" % (path, section))
    return Profile(
        name=name, path=os.path.abspath(path), title=str(data.get("title", "")),
        aliases=[str(a) for a in aliases], process=data.get("process") or None,
        module=data.get("module") or None, exe=resolve_path(data.get("exe")),
        sigs=resolve_path(data.get("sigs")), cheats=resolve_path(data.get("cheats")),
        group=str(data.get("group", "")),
        build=data.get("build") or None, notes=str(data.get("notes", "")).strip(),
        scan=dict(data.get("scan", {})), pointers=dict(data.get("pointers", {})),
        trace=dict(data.get("trace", {})), raw=data)


def list_profiles() -> list[Profile]:
    """Every profile shipped in paradox_re/profiles, sorted by name (broken files are skipped)."""
    out = []
    for fn in sorted(os.listdir(PROFILES_DIR)):
        if fn.lower().endswith(".toml"):
            try:
                out.append(load_profile_file(os.path.join(PROFILES_DIR, fn)))
            except ProfileError:
                continue
    return out


def load_profile(spec: str) -> Profile:
    """A profile by file name, declared name or alias (case-insensitive), or by .toml path."""
    s = str(spec).strip()
    if not s:
        raise ProfileError("empty profile name")
    if s.lower().endswith(".toml") or os.sep in s or "/" in s:
        if os.path.isfile(s):
            return load_profile_file(s)
        if s.lower().endswith(".toml") and os.path.isfile(os.path.join(PROFILES_DIR, s)):
            return load_profile_file(os.path.join(PROFILES_DIR, s))
        raise ProfileError("profile file not found: %s" % s)
    direct = os.path.join(PROFILES_DIR, s + ".toml")
    if os.path.isfile(direct):
        return load_profile_file(direct)
    low = s.lower()
    profiles = list_profiles()
    for p in profiles:
        if p.name.lower() == low or low in (a.lower() for a in p.aliases):
            return p
    names = ", ".join(p.name for p in profiles) or "none"
    raise ProfileError("unknown profile %r (available: %s)" % (s, names))


# ------------------------------------------------------------------ active profile (set by the CLI)
_active: Profile | None = None


def set_active(profile: Profile | None) -> None:
    global _active
    _active = profile


def active() -> Profile | None:
    """The profile selected with --profile for the running command, or None."""
    return _active


__all__ = ["PROFILES_DIR", "PROFILE_ENV", "Profile", "ProfileError", "active", "list_profiles",
           "load_profile", "load_profile_file", "resolve_path", "set_active"]
