# UI render harness

Renders every Paradox page offscreen (D3D11 WARP, no game needed) to PNG with the real `src/ui/*.cpp`, real core (log/config/sigs/memory/util) and fake game/net/overlay data from `stubs.cpp` (in game, 28 Jun 1914, player United States, 44 countries, 312 units, world map, tech, field tables, the Paradox modifier state, a seeded memory scan) plus one fake file per feature area of `src/game/edits.h`.

**Build** (VS 2022 Build Tools; objects and exe go to the given folder, so parallel builds into different folders do not clash):

    tools\uiharness\build.bat [outdir]          (default: tools\uiharness\out)

**Run**

    <outdir>\harness.exe <pngdir> --all                     every page at 1.0 + 1.25, tall + min size at 1.25, host variants, extras
    <outdir>\harness.exe <pngdir> [--scale 1.0|1.25] [--page <id>] [--tall] [--size WxH] [--mp host|solo] [--items] [--no-extras]

- Files: `<page>[_host]_<scale>[_tall|_min|_WxH].png`, e.g. `diplomacy_1.25.png`, `countries_1.25_tall.png`, `multiplayer_host_1.25.png`.
- Pages (sidebar order): overview countries government diplomacy military tech map cheats multiplayer fields offsets scanner log settings.
- Fakes: `stubs.cpp` (game, sync, steam, overlay, existing edits, modifiers / policy, `sc::mods` read side; shared helpers in `stubs_common.h`), and per area of `edits.h`: `stubs_cheats.cpp` (Cheats), `stubs_country.cpp` (Countries + Government), `stubs_diplomacy.cpp`, `stubs_units.cpp` (Military), `stubs_map.cpp`, `stubs_tech.cpp`. Each area package edits only its own file; `build.bat` compiles them all.
- Default window 1040x680 * scale at (0,0); the PNG is cropped to the window. `--size` is in logical px (x scale); 760x480 is the minimum and gets `_min`.
- `--tall` grows the window until the content area needs no scrolling. `--mp host` = Host with 3 peers and one open divergence (header shows "Desync detected"). In host mode the fake Paradox state also owns the multiplayer cheat-hygiene bits and runs a world-peace cursor (Diplomacy progress bar).
- Extras (without `--page`): `pill_{solo,host,desync}_<scale>.png`, `toasts_<scale>.png`, `unload_dialog_<scale>.png`.
- `--items` also writes `<png>.items.tsv` (screen rect + label of every interactive ImGui item) for numeric alignment checks.
- The Military page pre-selects its first unit so the unit editor shows. `page_scanner.cpp` is compiled inside `harness.cpp` (to seed the scan); it is not modified.
- Build defines `IMGUI_ENABLE_TEST_ENGINE` (harness-only) to capture item rects; the DLL build is unaffected. Nothing under `src/` is modified.
