# Paradox

**Paradox by thefarawaydev** is an in-game trainer for **Supreme Ruler 2030** (Steam, 64-bit). It also
makes trainer edits safe to use in multiplayer.

Project site: https://github.com/TheFarawayDev/paradox-trainers

Current version: **1.1.0**, for game builds 12.1.1376 and 12.1.1378. See [docs/CHANGELOG.md](docs/CHANGELOG.md) for
what changed.

It is a DLL that the launcher loads into `SupremeRuler2030.exe`. It draws its own menu over the game
(Dear ImGui on Direct3D 11), and you open and close the menu with **Insert**.

In multiplayer, every edit is sent to all players and applied on every PC at the same moment, so
the games stay identical. A watchdog compares game state between players, shows exactly what
differs and repairs it from the host. Every player must run Paradox, and every edit is visible
to everyone in a shared log. It is a tool for co-op and house-rules games, not a way to hide
changes from other players.

## Contents

- [Features](#features)
- [What each page does](#what-each-page-does)
- [Requirements](#requirements)
- [Building](#building)
- [Using it](#using-it)
- [Multiplayer](#multiplayer)
- [After a game update](#after-a-game-update)
- [Troubleshooting](#troubleshooting)
- [File layout](#file-layout)

## Features

**Trainer pages** (sidebar of the Paradox window)

| Group | Page | What it is for |
|---|---|---|
| Nation | Overview | Your nation and the session at a glance, game speed, quick actions, active modifiers |
| Nation | Countries | Treasury, statistics, stockpiles, territory, revolt and country modifiers |
| Nation | Government | Leader, cabinet, government type, elections, AI behaviour, military posture, identity |
| Nation | Diplomacy | Relations, treaties, war and peace, sanctions, world standing, protections |
| Forces | Military | Unit list by category, batch unit edits, unit modifiers, spawning, reinforcements |
| Forces | Technology | Grant, revoke and block technologies and unit designs |
| World | Map | Hex brush for owner, terrain, resources, population, loyalty, roads, rails and facilities |
| World | Cheats | Game-wide cheat switches, one-shot cheats, local map reveal, single-player console |
| Multiplayer | Multiplayer sync | Players, host policy, Paradox state, cheat hygiene, watchdog, shared session log |
| Tools | Fields | Raw game fields, editable game rules, feature signature reference |
| Tools | Offsets | Every game address Paradox uses, its status, and an editor to fix them |
| Tools | Memory scanner | Memory value scanner for finding new fields |
| Tools | Log | Paradox's own diagnostic log |
| Tools | Settings | Toggle key, interface scale, about and unload |

Game pages are greyed out until a scenario is loaded. A feature whose game addresses did not
resolve is greyed out on its own; the rest of the page keeps working.

**Offset tooling**

- Paradox hardcodes no game addresses. Each one is a byte signature in `data/sigs.ini`, so a game
  patch usually means updating that file, not rebuilding.
- On the in-game **Offsets** page you can see which signatures resolved, edit them, make a new
  signature for any address, and reload without restarting the game.
- `tools/offsetfinder/` has Python scripts that check `sigs.ini` against a new game build without
  launching it, and help you find and generate replacements (see
  [After a game update](#after-a-game-update)).

**Multiplayer sync guard**

- **Edits as commands.** The menu never writes game memory directly. An edit such as "set Germany's
  treasury to $5B" becomes a command, and every PC applies the same command.
- **Applied at the same moment.** In the default *Lockstep* mode, edits ride the game's own
  multiplayer command queue, like a player's order, so every PC applies them on the simulation
  thread at the same game minute. Roles follow the game: the match host is the Paradox host.
  *Safe* (the host briefly pauses every game at the same tick) and *Scheduled* (edits applied a few
  ticks ahead) use Paradox's own Steam messages and are the fallback when lockstep is unavailable.
- **Persistent modifiers stay identical.** Modifiers that keep acting over time (invincible units,
  infinite money, war protection, relation and research locks, minimum hex supply, cheat switches
  and so on) live in a replicated *Paradox state*. It only changes through lockstep commands, is
  enforced on the simulation thread of every PC in a fixed order, and the host re-sends it after
  every save load and whenever a player joins.
- **Host policy.** The host decides which areas other players may edit (Countries, Government,
  Diplomacy, Military, Map, Technology, Cheats, Country modifiers), whether they may edit countries
  other than their own, and whether they may reveal the map on their own screen. By default other
  players may use every area except Cheats and Country modifiers, for their own country only.
  Every PC checks the policy when it applies a command, so a refused edit changes nothing anywhere
  and the refusal is logged for everyone.
- **Cheat hygiene.** In multiplayer, Paradox holds the game's global cheat switches at the value
  set through the Cheats page on every PC, so a local console toggle cannot desync the match.
- **Desync watchdog.** Each PC hashes key state (countries, map, units, diplomacy, the Paradox
  state and global switches) at the same game minute and compares it with the host. If something
  differs, the Multiplayer page names the entry (for example "Country 12 (Germany)") and Paradox
  copies the host's values to the player who drifted. Repairs are automatic, or one click if
  auto-repair is off. The game's own "Sync Error" messages are reported in the same place.
- **Shared event log.** Every edit and every refusal appears for all players, with the name of the
  player who made it.
- **Steam networking.** Paradox uses the Steam connection the game already has. You don't need
  port forwarding, IP addresses or extra accounts.
- **Local only.** A few things never affect the match and are not synced: the whole-map reveal
  (allowed in multiplayer only if the host's policy permits it), the single-player console and all
  read-only views. Features that depend on the local player (the game's "launchattack" switch,
  switching the played country, raw console commands) are refused in multiplayer.

## What each page does

**Countries.** Edit any country's treasury, approval, loyalty, economy and integrity values; add
money in steps or a custom amount; edit or fill product stockpiles; annex, liberate, make a puppet
or start a revolt; make every country known to a country. Country modifiers: *Infinite money*
(treasury never falls below a floor) and *Freeze approval*.

**Government.** View the head of state, opposition leader and cabinet. Appoint a new leader (by
the game's rules or directly), remove the leader, appoint ministers, reshuffle or form a new
government. Change the government type, set the next election or call elections now. Set AI
stance and agenda, DEFCON and the AI initiative per branch, optionally locked so the game cannot
change them back. Conquest presets (annex, colonize or liberate), including "AI colonizes instead
of annexing". Identity: rename, flag, map colour, adopt or revert an identity.

**Diplomacy.** Works on a country pair. Relations (diplomatic, civilian, war justification) with
optional locks. Sign or end any treaty, cancel treaties, declare war, make peace or a ceasefire,
set sanctions, adjust war justification, join or leave the World Market, set treaty and world
integrity. Protections: "no war with this country" and "keep these two at peace", enforced every
game day. World peace and mass war run in small steps per game minute, so large worlds do not
stall the game.

**Military.** All units in a sortable table with tabs for All, Land, Air, Naval, Missiles and
Facilities (Other when present), optional grouping by category and filters by country and damage.
Batch edits on the selected units (or the units selected in the game): health, efficiency,
experience, morale, fuel and supply, panic, armour upgrade, change owner, move to a hex and
destroy. Spawn any unit design with count, placement, reserve, veteran, supply, experience and
strength options. Spawn the best design per class, refill every unit, or decimate a country's
enemies or its own units. Unit modifiers per country: *Invincible* (combat damage only), *No
resupply needed*, *Fast movement*, *One-day construction*, *Build any design*, *Max morale,
efficiency and experience*, *Instant reinforcement* and the experimental *Instant construction*.

**Technology.** Grant or revoke technologies (with the designs a revoke also removes), unlock or
lock unit designs, block research of a technology or design, grant everything up to a level, and
copy known technologies and designs from another country.

**Map.** A brush (single hex, radius or rectangle) for hex owner, terrain, raw resources,
population, loyalty, roads and rails (build, remove, destroy, repair) and facilities or bridges.
A live readout shows the hovered and the selected hex. A minimum supply level can be kept on
every hex.

**Cheats.** Game-wide switches such as one-day construction, instant production, freeze time,
events now, AI offers and acceptance, reveal hidden units, triple movement speed, charge and magic
resupply, plus experimental ones. One-shot cheats: add money, make every enemy target a country,
hold elections now. Local view: reveal the whole map on this PC only. In single player, a console
runs the game's own cheat commands.

**Multiplayer sync.** Sync status, the players in the match, the host policy, the active Paradox
state with "Re-send to everyone" and "Clear all modifiers", the cheat words Paradox holds, the
desync watchdog and the session log.

**Fields.** Raw fields of the country record and the game rules block. Rule bits Paradox knows to
be safe can be edited and are synced. Also lists the signature groups the feature pages use.

## Requirements

- Windows 10 or 11, 64-bit.
- Supreme Ruler 2030 from Steam.
- To build: **Visual Studio 2022** or **Build Tools for Visual Studio 2022** with the
  *Desktop development with C++* workload (MSVC v143 and a Windows 10/11 SDK). CMake comes with it.
- Only for the offset tools: Python 3.11+ (the scripts run with `python -P`) and
  `pip install -r tools\offsetfinder\requirements.txt`.

## Building

From the project folder, in PowerShell:

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

The script finds CMake from your Visual Studio install, configures the project into `.\build` and
builds Release. At the end it prints the output folder, for example `build\bin\Release\`, which
contains:

| File | Purpose |
|---|---|
| `ParadoxLauncher.exe` | Run this to load Paradox into the game |
| `Paradox.dll` | The trainer itself |
| `sigs.ini` | Game signatures (copied from `data\sigs.ini`) |
| `Paradox.pdb` | Debug symbols, useful for crash reports |

| Option | Effect |
|---|---|
| `-Config Debug` | Debug build (default `Release`) |
| `-Clean` | Delete the build folder and configure from scratch |
| `-Tests` | Also build and run the unit tests (`SC_BUILD_TESTS=ON`; they go to `build\tests\<config>\`) |
| `-BuildDir <path>` | Use a different build folder |

If the project is in a very deep folder, MSBuild hits the Windows 260-character path limit. The
script then builds in `%LOCALAPPDATA%\Paradox\build-<id>` and tells you so.

Manual build, if you prefer:

```powershell
$cmake = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
& $cmake -S . -B build -G "Visual Studio 17 2022" -A x64
& $cmake --build build --config Release --parallel
```

## Using it

1. Run `ParadoxLauncher.exe` from the output folder.
   - If the game isn't running, the launcher offers to start it through Steam, waits for the main
     menu, and then loads Paradox.
   - If the game is already running, it loads Paradox right away. It won't load it twice.
2. In the game, press **Insert** to show or hide the Paradox window. You can change the key in
   Settings. It is stored as `ui.toggle_key` in `Paradox.ini`.

Launcher options:

| Option | Effect |
|---|---|
| `--no-launch` | Don't start the game through Steam; fail if it isn't running |
| `--wait` | Keep the console window open at the end |
| `--dll <path>` | Load a different `Paradox.dll` |

The launcher prints where the log file is (`Paradox.log` next to the DLL). Settings are saved in
`Paradox.ini` in the same folder.

## Multiplayer

Every player needs the same Paradox build and the same `sigs.ini`, and must load it with the
launcher before starting or joining the game.

1. Set up the multiplayer game in Supreme Ruler 2030 as usual.
2. With the default *Lockstep* mode there is nothing to host or join: the match's host is the
   Paradox host and every player running Paradox takes part automatically. Open **Multiplayer
   sync** and check that every player shows as *Ready*. (In the *Safe* and *Scheduled* fallback
   modes the host clicks **Host session** and the others join from the friends list or by
   Steam ID.)
3. **Host:** review the **Host policy** card. It decides what the other players may change.
4. Use the trainer as usual. Edits from any player are applied on every PC at the same game minute
   and appear in everyone's session log. Refused edits are logged too.
5. Persistent modifiers are listed in the **Paradox state** card. The host re-sends them after
   every save load and when a player joins, and can re-send or clear them by hand.
6. The status pill in the corner shows sync health at all times. If a player drifts, the
   Multiplayer page shows what differs and the host's values are pushed to that player.

Paradox refuses to sync players with a different Paradox version, game build or resolved
signatures, because their edits would not do the same thing. Everyone should update together.
Version 1.1.0 does not sync with 1.0.0.

## After a game update

A Supreme Ruler 2030 patch can move code, so some signatures may stop matching. Paradox then
turns off only the features that depend on them. It does not write to the wrong address.

1. Check what broke without launching the game:

   ```powershell
   python -P tools\offsetfinder\verify_sigs.py
   ```

2. For each failed entry, find the code again and generate a new section:

   ```powershell
   python -P tools\offsetfinder\re_query.py str "treasury"          # find code through its strings
   python -P tools\offsetfinder\re_query.py fn 523AEB                # read the function
   python -P tools\offsetfinder\re_query.py ini 523AEB my_sig_name   # ready-to-paste sigs.ini section
   ```

3. Paste the result into `data\sigs.ini`, run `verify_sigs.py` again, and copy the file next to the
   DLL (or rebuild).

You can also do this inside the game on the **Offsets** page: see which signatures failed, edit a
pattern or set a manual RVA, generate a signature for an address, and reload.
`tools/offsetfinder/README.md` explains the whole workflow and the `sigs.ini` format.

## Troubleshooting

| Problem | What to do |
|---|---|
| `build.ps1` cannot be run ("running scripts is disabled") | Use `powershell -ExecutionPolicy Bypass -File .\build.ps1`. |
| "CMake / Visual Studio 2022 C++ tools not found" | Install the *Desktop development with C++* workload in the Visual Studio Installer. |
| Build fails with `FTK1011` or "path not found" for `.tlog` files | The path is too long. Use `-BuildDir C:\sc-build` or move the project to a shorter folder. |
| Launcher: "Cannot open the game process" (access denied) | The game runs as administrator. Start it normally through Steam, or run the launcher as administrator too. |
| Launcher: "LoadLibraryW returned NULL" | Antivirus software is the usual cause. Allow the output folder and check `Paradox.log`. |
| Launcher: "Paradox is already loaded" | It is already running in this game session. Restart the game to load a new build. |
| The menu does not appear | Check the toggle key in `Paradox.ini` and read `Paradox.log` for overlay errors. |
| Game pages are greyed out | Load a scenario first. If they stay grey, open **Offsets** and check for failed signatures (see [After a game update](#after-a-game-update)). |
| Multiplayer: a player shows "incompatible" | Different Paradox build, game build or `sigs.ini`. Everyone should use the same files. |
| Multiplayer: an edit is refused ("host only", "not your country") | The host's policy does not allow it. The host can change the policy on the Multiplayer sync page. |
| Multiplayer: repeated desyncs | Make sure every player runs the same Paradox version and keep the default *Lockstep* apply mode (or *Safe* if lockstep is unavailable). Send the Multiplayer page details and the logs from both sides. |

## File layout

```
CMakeLists.txt          build definition (DLL, launcher, third-party libs, optional tests)
build.ps1               one-command build
data/sigs.ini           game signatures (copied next to the DLL on build)
loader/                 ParadoxLauncher.exe (finds/starts the game, loads the DLL)
src/core/               logging, memory access, signatures, hooks, config
src/render/             Direct3D 11 overlay and ImGui setup
src/net/                Steam networking wrapper, wire format, sync engine and watchdog
src/ui/                 menu shell, theme, widgets and pages
src/game/               game structures, edit commands per area (edits_*.cpp), Paradox state
                        (mods), extra game hooks (hooks_ext)
tools/offsetfinder/     Python tools for finding/validating offsets
tools/tests/            unit tests (optional, -Tests)
tools/uiharness/        offscreen renderer that draws every page to PNG without the game
tools/check.bat         compile-check single files without a full build
third_party/            Dear ImGui 1.91.9, MinHook
docs/                   changelog, feature spec, UI kit, reverse-engineering notes
```
