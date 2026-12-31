# Games

Per-game content of the Paradox platform lives here, one folder per game:

```
games/
  <game-id>/
    trainer.json   the cheat file (format: docs/platform/CHEAT_FILE.md)
    sigs.ini       the signatures it uses
    <name>.dll     optional in-game helper, built from plugins/ (never committed)
```

A game whose code has no fixed place in memory needs an in-game helper: a DLL the engine loads into
the game, which offers its values to the cheat file. Its source is in `plugins/<game-id>/`; see
"In-game helpers" in the cheat file format. RimWorld, Eden Crafters, Volcanoids, WorldBox, Terraria, Ages of Conflict, Railroader, First Strike and Hacknet use one.

The engine (`engine/`) and the app (`app/`) load these files; no game needs its own build.

`catalog.json` is the index the Paradox library reads: one entry per trainer (id, name, process,
store ids, trainer version, cheat count, status). Do not edit it by hand: run

```
python tools/catalog/build_catalog.py           # rewrite games/catalog.json
python tools/catalog/build_catalog.py --check   # fail if it is out of date (the tests run this)
```

It is built from every `<game-id>/trainer.json` (catalog fields go in an optional `x_catalog`
object: `status`, `hidden`, `summary`, `stores`) and from `catalog_extra.json`, which lists
trainers that have no cheat file (Supreme Ruler 2030, an in-game trainer). The
build copies this folder next to Paradox.exe (`bin\<config>\games`).

An entry of `catalog_extra.json` may also carry `"plugin": {"file": "games/<id>/<name>.dll",
"menu_key": "Insert"}` for a trainer that is a DLL with its own menu inside the game. With it and
`"status": "ready"`, the app starts the game and loads that DLL. Supreme Ruler 2030 uses this; its
DLL is built next to the app by `build.ps1 -Trainers`.

`supremeruler2030/` (the Supreme Ruler 2030 trainer) moves into `games/supremeruler2030/` at
milestone M5 of the [platform plan](../docs/platform/PLAN.md). Until then it stays at the
repository root and keeps building with its own `build.ps1`.
