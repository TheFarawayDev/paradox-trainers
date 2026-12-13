# Games

Per-game content of the Paradox platform lives here, one folder per game:

```
games/
  <game-id>/
    trainer.json   the cheat file (format: docs/platform/CHEAT_FILE.md)
    sigs.ini       the signatures it uses
    plugin/        optional game plugin source, for what a data file cannot express
```

The engine (`engine/`) and the app (`app/`) load these files; no game needs its own build.

`supremeruler2030/` (the Supreme Ruler 2030 trainer) moves into `games/supremeruler2030/` at
milestone M5 of the [platform plan](../docs/platform/PLAN.md). Until then it stays at the
repository root and keeps building with its own `build.ps1`.
