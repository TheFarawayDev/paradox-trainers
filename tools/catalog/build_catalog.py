"""Builds games/catalog.json, the index of every Paradox trainer.

The Paradox app (library) and the website both read the catalog. It is generated, never edited by
hand:

    python tools/catalog/build_catalog.py           write games/catalog.json
    python tools/catalog/build_catalog.py --check   fail (exit 1) when the committed file is stale

Sources, in this order:

1. games/<id>/trainer.json (docs/platform/CHEAT_FILE.md). Store ids come from game.steam_appid,
   game.epic_id and game.gog_id. Catalog-only data comes from an optional top-level "x_catalog"
   object (x_ keys are allowed and ignored by the engine):

       "x_catalog": {
         "status": "ready",              ready | beta | legacy | planned (default ready)
         "hidden": false,                hidden entries show only in the app's dev mode
         "summary": "One short sentence.",
         "stores": { "steam": 123 }      optional, overrides the game.* store ids
       }

2. games/catalog_extra.json, for games that have no trainer.json (for example an in-game trainer:
   a DLL the app loads into the game). Each entry is written in the catalog format itself;
   "trainer.cheats" defaults to the number of cheat_names and "path" to null. An in-game trainer
   adds "plugin": {"file": "games/<id>/Name.dll", "menu_key": "Insert"} ("file" is relative to the
   repository root; "menu_key" names the key that opens its menu and defaults to Insert).

The top-level "updated" is the newest trainer "updated" date, so the output only changes when the
data does. Standard library only; plain ASCII output with LF line endings.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

FORMAT = 1
STATUSES = ("ready", "beta", "legacy", "planned")
MULTIPLAYER = ("blocked", "local", "plugin")
STORES = ("steam", "epic", "gog")
DATE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}$")
VERSION_RE = re.compile(r"^\d+\.\d+\.\d+$")
ID_RE = re.compile(r"^[a-z0-9][a-z0-9-]*$")
EXTRA_FILE = "catalog_extra.json"
CATALOG_FILE = "catalog.json"


class CatalogError(Exception):
    """A source file is missing data or has a wrong value."""


def _repo_root() -> Path:
    return Path(__file__).resolve().parent.parent.parent


def _ascii(text: str, where: str) -> str:
    if not isinstance(text, str):
        raise CatalogError(f"{where}: must be text")
    if any(ord(c) < 0x20 or ord(c) > 0x7E for c in text):
        raise CatalogError(f"{where}: must be plain printable ASCII")
    return text


def _load_json(path: Path) -> dict:
    try:
        text = path.read_text(encoding="utf-8-sig")
    except OSError as exc:
        raise CatalogError(f"{path}: cannot read ({exc.strerror})") from exc

    def no_duplicates(pairs):
        out = {}
        for key, value in pairs:
            if key in out:
                raise CatalogError(f"{path}: duplicate key {key!r}")
            out[key] = value
        return out

    try:
        doc = json.loads(text, object_pairs_hook=no_duplicates)
    except json.JSONDecodeError as exc:
        raise CatalogError(f"{path}: not valid JSON ({exc.msg}, line {exc.lineno})") from exc
    if not isinstance(doc, dict):
        raise CatalogError(f"{path}: must be a JSON object")
    return doc


def _store_id(value, store: str, where: str):
    if value is None:
        return None
    if store == "epic":
        if not isinstance(value, str) or not value:
            raise CatalogError(f"{where}: stores.epic must be text or null")
        return _ascii(value, f"{where}: stores.epic")
    if isinstance(value, bool) or not isinstance(value, int) or value <= 0:
        raise CatalogError(f"{where}: stores.{store} must be a positive integer or null")
    return value


def _stores(raw: dict, where: str) -> dict:
    if not isinstance(raw, dict):
        raise CatalogError(f"{where}: stores must be an object")
    unknown = sorted(set(raw) - set(STORES))
    if unknown:
        raise CatalogError(f"{where}: unknown store {unknown[0]!r} (known: {', '.join(STORES)})")
    return {s: _store_id(raw.get(s), s, where) for s in STORES}


def _check_entry(entry: dict, where: str) -> dict:
    """Validates a finished catalog entry and returns it with keys in the catalog order."""
    gid = entry.get("id")
    if not isinstance(gid, str) or not ID_RE.match(gid):
        raise CatalogError(f"{where}: id must be lowercase letters, digits and '-'")
    for key in ("name", "process"):
        if not isinstance(entry.get(key), str) or not entry[key]:
            raise CatalogError(f"{where}: {key} is required")
        _ascii(entry[key], f"{where}: {key}")
    trainer = entry.get("trainer")
    if not isinstance(trainer, dict):
        raise CatalogError(f"{where}: trainer is required")
    version = trainer.get("version")
    if not isinstance(version, str) or not VERSION_RE.match(version):
        raise CatalogError(f"{where}: trainer.version must look like 1.2.0")
    updated = trainer.get("updated")
    if not isinstance(updated, str) or not DATE_RE.match(updated):
        raise CatalogError(f"{where}: trainer.updated must be a YYYY-MM-DD date")
    _ascii(trainer.get("author") or "", f"{where}: trainer.author")
    if not trainer.get("author"):
        raise CatalogError(f"{where}: trainer.author is required")
    for key in ("cheats", "categories"):
        n = trainer.get(key)
        if isinstance(n, bool) or not isinstance(n, int) or n < 0:
            raise CatalogError(f"{where}: trainer.{key} must be a number >= 0")
    if trainer.get("multiplayer") not in MULTIPLAYER:
        raise CatalogError(f"{where}: trainer.multiplayer must be one of {', '.join(MULTIPLAYER)}")
    if entry.get("status") not in STATUSES:
        raise CatalogError(f"{where}: status must be one of {', '.join(STATUSES)}")
    if not isinstance(entry.get("hidden"), bool):
        raise CatalogError(f"{where}: hidden must be true or false")
    summary = entry.get("summary")
    if not isinstance(summary, str) or not summary:
        raise CatalogError(f"{where}: summary is required (one short sentence)")
    _ascii(summary, f"{where}: summary")
    names = entry.get("cheat_names")
    if not isinstance(names, list):
        raise CatalogError(f"{where}: cheat_names must be a list")
    for i, n in enumerate(names):
        _ascii(n, f"{where}: cheat_names[{i}]")
    path = entry.get("path")
    if path is not None:
        _ascii(path, f"{where}: path")
    plugin = entry.get("plugin")
    if plugin is not None:
        if not isinstance(plugin, dict) or not isinstance(plugin.get("file"), str) or not plugin["file"]:
            raise CatalogError(f"{where}: plugin.file is required (the trainer DLL, relative to the repository root)")
        unknown = sorted(k for k in plugin if k not in ("file", "menu_key"))
        if unknown:
            raise CatalogError(f"{where}: unknown plugin key {unknown[0]!r} (known: file, menu_key)")
        _ascii(plugin["file"], f"{where}: plugin.file")
        if plugin["file"].startswith(("/", "\\")) or ":" in plugin["file"] or ".." in plugin["file"].replace("\\", "/").split("/"):
            raise CatalogError(f"{where}: plugin.file must be a path inside the repository")
        key = plugin.get("menu_key", "Insert")
        if not isinstance(key, str) or not key:
            raise CatalogError(f"{where}: plugin.menu_key must be a key name")
        _ascii(key, f"{where}: plugin.menu_key")
        plugin = {"file": plugin["file"].replace("\\", "/"), "menu_key": key}
    out = {
        "id": gid,
        "name": entry["name"],
        "process": entry["process"],
        "stores": _stores(entry.get("stores", {}), where),
        "trainer": {
            "version": version,
            "updated": updated,
            "author": trainer["author"],
            "cheats": trainer["cheats"],
            "categories": trainer["categories"],
            "multiplayer": trainer["multiplayer"],
        },
        "path": path,
        "status": entry["status"],
        "hidden": entry["hidden"],
        "summary": summary,
        "cheat_names": list(names),
    }
    if plugin is not None:
        out["plugin"] = plugin
    return out


def entry_from_trainer(path: Path, root: Path) -> dict:
    """The catalog entry of one games/<id>/trainer.json."""
    rel = path.relative_to(root).as_posix()
    doc = _load_json(path)
    game = doc.get("game") if isinstance(doc.get("game"), dict) else {}
    trainer = doc.get("trainer") if isinstance(doc.get("trainer"), dict) else {}
    extra = doc.get("x_catalog", {})
    if not isinstance(extra, dict):
        raise CatalogError(f"{rel}: x_catalog must be an object")
    known = {"status", "hidden", "summary", "stores"}
    unknown = sorted(k for k in extra if k not in known and not k.startswith("x_"))
    if unknown:
        raise CatalogError(f"{rel}: x_catalog has an unknown key {unknown[0]!r}")
    if game.get("id") != path.parent.name:
        raise CatalogError(f"{rel}: game.id {game.get('id')!r} must equal the folder name {path.parent.name!r}")

    stores = {"steam": game.get("steam_appid"), "epic": game.get("epic_id"), "gog": game.get("gog_id")}
    overrides = extra.get("stores", {})
    if not isinstance(overrides, dict):
        raise CatalogError(f"{rel}: x_catalog.stores must be an object")
    stores.update(overrides)

    categories = doc.get("categories") if isinstance(doc.get("categories"), list) else []
    cheats = doc.get("cheats") if isinstance(doc.get("cheats"), list) else []
    cheats = [c for c in cheats if not (isinstance(c, dict) and "part_of" in c)]   # what the player sees
    names = [c.get("name", "") for c in cheats if isinstance(c, dict)]
    return _check_entry({
        "id": game.get("id"),
        "name": game.get("name"),
        "process": game.get("process"),
        "stores": stores,
        "trainer": {
            "version": trainer.get("version"),
            "updated": trainer.get("updated"),
            "author": trainer.get("author"),
            "cheats": len(cheats),
            "categories": len(categories),
            "multiplayer": trainer.get("multiplayer", "blocked"),
        },
        "path": rel,
        "status": extra.get("status", "ready"),
        "hidden": extra.get("hidden", False),
        "summary": extra.get("summary"),
        "cheat_names": names,
    }, rel)


def entries_from_extra(path: Path, root: Path) -> list:
    rel = path.relative_to(root).as_posix()
    doc = _load_json(path)
    if doc.get("format") != FORMAT:
        raise CatalogError(f"{rel}: format must be {FORMAT}")
    games = doc.get("games")
    if not isinstance(games, list):
        raise CatalogError(f"{rel}: games must be a list")
    out = []
    for i, g in enumerate(games):
        if not isinstance(g, dict):
            raise CatalogError(f"{rel}: games[{i}] must be an object")
        where = f"{rel}: {g.get('id') or f'games[{i}]'}"
        trainer = dict(g.get("trainer") or {})
        names = g.get("cheat_names", [])
        trainer.setdefault("cheats", len(names) if isinstance(names, list) else 0)
        trainer.setdefault("categories", 0)
        trainer.setdefault("multiplayer", "blocked")
        entry = dict(g)
        entry["trainer"] = trainer
        entry.setdefault("path", None)
        entry.setdefault("hidden", False)
        entry.setdefault("stores", {})
        out.append(_check_entry(entry, where))
    return out


def build(root: Path) -> dict:
    """The catalog document for the repository at 'root'."""
    games_dir = root / "games"
    entries = [entry_from_trainer(p, root) for p in sorted(games_dir.glob("*/trainer.json"))]
    extra = games_dir / EXTRA_FILE
    if extra.exists():
        entries += entries_from_extra(extra, root)
    seen = set()
    for e in entries:
        if e["id"] in seen:
            raise CatalogError(f"game id {e['id']!r} is listed twice (trainer.json and {EXTRA_FILE}?)")
        seen.add(e["id"])
    entries.sort(key=lambda e: (e["name"].lower(), e["id"]))
    updated = max((e["trainer"]["updated"] for e in entries), default="1970-01-01")
    return {"format": FORMAT, "updated": updated, "games": entries}


def render(catalog: dict) -> str:
    return json.dumps(catalog, indent=2, ensure_ascii=True) + "\n"


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description="Build games/catalog.json from games/*/trainer.json and games/catalog_extra.json.")
    parser.add_argument("--root", type=Path, default=_repo_root(), help="repository root (default: this script's repository)")
    parser.add_argument("--check", action="store_true", help="do not write; exit 1 when games/catalog.json is missing or stale")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    out = root / "games" / CATALOG_FILE
    try:
        text = render(build(root))
    except CatalogError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    if args.check:
        try:
            current = out.read_text(encoding="utf-8").replace("\r\n", "\n")
        except OSError:
            current = None
        if current != text:
            print("error: games/catalog.json is stale. Run: python tools/catalog/build_catalog.py", file=sys.stderr)
            return 1
        print("games/catalog.json is up to date")
        return 0
    with open(out, "w", encoding="ascii", newline="\n") as f:
        f.write(text)
    count = len(json.loads(text)["games"])
    print(f"wrote games/catalog.json ({count} games)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
