# Paradox Trainers

Free trainers and multiplayer-safe game tools by thefarawaydev.

Website: https://thefarawaydev.github.io/paradox-trainers/ (downloads and supported games; source in `site/`, published by `.github/workflows/pages.yml`).

Each game has its own folder. Tools shared across all games live in `tools/`.

## Games

| Folder | Game | Status |
|---|---|---|
| [supremeruler2030](supremeruler2030/) | Supreme Ruler 2030 (Steam, v12.1) | 1.1.0. Trainer menu in the game, with multiplayer sync guard |
| [games/dirttown](games/dirttown/) | Dirt Town (Steam) | 0.2.0. Cheat file for the Paradox app: edit and freeze credits, free shop purchases, paint jobs and recovery. Single player. Made by reading the game's code; not yet tried in the running game |

## Tools

| Folder | What it does |
|---|---|
| [tools/paradox-re](tools/paradox-re/) | Finds game values and builds signatures for them: value scanner, pointer scanner, access tracer, signature maker, a guided `find` wizard, and `update` to re-find signatures after a game patch |

## Platform

Paradox is growing into a free trainer app: a game library where each trainer is a data file that
Paradox RE builds automatically.

- [Platform plan](docs/platform/PLAN.md): engine, library app, updates and signing.
- [Cheat file format](docs/platform/CHEAT_FILE.md): the `trainer.json` that drives each menu.

The app (`app/`, Paradox.exe) already has the game library, trainer pages, running-game detection
(it reads only process names), a Help page that answers questions using the trainer's live state
and checks your setup, Remember cheats (switches come back on at the next attach), presets (named sets
of switches you save and apply), cards over each game's cover art (from Steam's cache, or fetched
once from Steam's image server), a startup animation, a slow background
animation you can turn off, and window settings (notification area, start with Windows, start
minimized). The library lists only games installed on your PC that have a trainer, and says so
plainly when there are none. Screenshots:
[library](docs/platform/screenshots/library.png), [trainer](docs/platform/screenshots/trainer-window.png),
[game page](docs/platform/screenshots/game-page.png), [help](docs/platform/screenshots/help.png), [startup](docs/platform/screenshots/startup.png), [installer](docs/platform/screenshots/installer.png).

## Building

- **Supreme Ruler 2030:** needs Visual Studio 2022 Build Tools (C++ desktop workload) and CMake. Run `build.ps1 -Config Release` in `supremeruler2030/`. See its README for details.
- **Paradox platform (engine, app and installer):** needs the same Build Tools. Run `.\build.ps1` at the repository root; `.\build.ps1 -Tests` also builds and runs the tests, and `-Trainers` builds the Supreme Ruler 2030 trainer into the app. The build leaves `Paradox.exe` and the installer `Paradox-Setup.exe` in `build\bin\Release`.
- **Releases:** every push to `main` that changes the app, the engine, the installer or a trainer runs `.github/workflows/release.yml`. It builds, runs every test and publishes `Paradox-Setup.exe` as a new release (the installer is the only file; every trainer is inside the app, which then updates itself from the newest release), which the website's download page then offers. The version is the first two numbers of `PARADOX_VERSION` in `CMakeLists.txt` and the workflow's run number.
- **Paradox RE:** needs Python 3.12+. Run `pip install -r requirements.txt` in `tools/paradox-re/`. Its optional native accelerator builds with `native/build.bat`; without it, the tool falls back to pure Python.

## Layout

```
paradox-trainers/
  engine/             Paradox platform engine (C++ library: cheat files, signatures, actions, hotkeys)
  app/                the Paradox app (library and trainer window)
  installer/          Paradox-Setup.exe and Uninstall.exe
  games/              per-game cheat files (supremeruler2030/ moves here later)
  supremeruler2030/   one folder per game
  tools/              shared tools (paradox-re)
```

## Notice

These tools are for single-player use and for multiplayer sessions where every player agrees to use them. They are not affiliated with or endorsed by any game publisher.
