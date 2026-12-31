# Paradox platform plan

Goal: a free trainer platform in the spirit of WeMod and Cheat Happens. One app holds a library of
games. Each game's trainer is a data file that Paradox RE builds automatically, and the app keeps
itself and the trainers up to date.

This document covers the five agreed steps:

1. Step 1: a generic, data-driven trainer engine.
2. The UI mockup.
3. Cheat files built automatically.
4. Auto-update and keeping the repo private.
5. Signing.

The cheat file format is in [CHEAT_FILE.md](CHEAT_FILE.md).

## Ground rules

These hold for every game and every release:

- **Single player only.** Plus co-op sessions where every player agrees, and games whose plugin
  syncs edits the way the Supreme Ruler 2030 plugin does.
- **No online games and no anti-cheat.** The engine refuses to attach when a known anti-cheat
  module is loaded (EasyAntiCheat, BattlEye, Vanguard, nProtect, XIGNCODE, PunkBuster, Ricochet).
  A cheat file marks a single-player trainer `multiplayer: blocked`. The engine has the switch that
  turns every cheat off for an online session, but nothing detects a session yet, so today this is
  a label and a warning on each cheat, not an enforced block.
- **No DRM bypass and no game files shipped.** Trainers only change memory of a game the user owns
  and has already started.
- **Our own brand.** Paradox's own name, look and text; nothing copied from other products.
- **Plain ASCII text, no emoji.**

## Architecture

```
Paradox app (library + trainer UI)  -- one exe, C++ / Dear ImGui / D3D11, the Paradox UI kit
  |-- Library: finds installed games (Steam, Epic, GOG, manual), shows covers and trainer status
  |-- Engine (in-process library): attaches to the game from outside, resolves signatures,
  |   evaluates values and runs cheat actions (set, freeze, add, bits, patch), plus global hotkeys
  |-- Updater: downloads the app, cheat files and plugins, verifies their signatures
  `-- Optional in-game overlay: a small injected DLL that draws the same menu (D3D11 first)

Per-game content (data, no code):    <game>/trainer.json + <game>/sigs.ini
Per-game plugin (only when needed):  <game>/<plugin>.dll, injected, for logic that is more than
                                     memory edits (the Supreme Ruler 2030 lockstep sync)
Paradox RE (developer tool):         finds values, writes sigs.ini and trainer.json, re-finds
                                     signatures after game patches
```

### Why the engine works from outside the game

The engine works externally, with ReadProcessMemory and WriteProcessMemory from the app, the way
WeMod does:

- **Compatibility.** It works with any graphics API (D3D9/11/12, Vulkan, OpenGL), any engine and
  any window mode, with no hooks to break.
- **Stability.** A bug in a trainer cannot crash the game through a broken hook, and turning a
  cheat off restores the original bytes.
- **Fewer antivirus false positives.** No injector is needed for data-only trainers.

Injection stays available:

- for plugins, such as Supreme Ruler 2030's lockstep commands;
- for the optional overlay, for players who want the menu inside the game.

### Reuse from Supreme Ruler 2030

These pieces move into a shared `engine/` tree:

- the UI kit (`ui.h`, `theme.cpp`, `widgets.cpp`) with its 4px grid, cards and form rows;
- the signature DSL and resolver (`sigs.cpp`, `core.h`);
- the logging, config and hotkey code;
- the injector from `ParadoxLauncher`.

## Step 1: the engine (detailed)

Target: about 2 to 3 weeks of focused work, in six milestones.

### M1. Repository layout (1 day)

```
paradox-trainers/
  engine/            shared C++: ui kit, sigs, expression evaluator, actions, hotkeys
  app/               Paradox app (library + trainer window)
  overlay/           optional injected overlay DLL
  games/
    supremeruler2030/   trainer.json, sigs.ini, plugin source (today's supremeruler2030/)
    <next game>/
  tools/paradox-re/
  docs/platform/
```

`supremeruler2030/` keeps building exactly as now until M5 moves it. Nothing is broken in between.

### M2. Engine core (4 to 5 days)

- **Cheat file loader:** parses and validates format 1, with the same rules as `paradox-re cheats
  check`, implemented once in C++. It uses a single-header JSON parser (nlohmann/json or yyjson),
  vendored in third_party.
- **Signatures:** the existing sigs.cpp resolver runs on a remote module image. The engine reads
  the module once and scans it locally.
- **Expression evaluator:** a C++ port of the Paradox RE evaluator (numbers, signature names,
  `module+off`, `[deref]`, `${value}`, `+ - *`). Both implementations share a test file of
  expressions and expected results.
- **Actions:**
  - **set, add, multiply:** typed writes.
  - **freeze:** one engine thread at 10 Hz for all frozen values.
  - **bits:** read, modify and write.
  - **patch:** VirtualProtectEx, check the original bytes, write; restore when turned off.
- **Process lifecycle:**
  - waits for the process and attaches with the least access rights it needs;
  - detects a game restart or update (PE timestamp) and re-resolves;
  - on detach, unfreezes everything and restores all patches.
- **Safety:** the anti-cheat module deny list and the online policy (see Ground rules).
- **Hotkeys:** RegisterHotKey for global hotkeys, with a low-level keyboard hook as fallback, and
  key names parsed per the spec.
- **Tests:** a test target exe with known values (ported from Paradox RE's target), unit tests for
  the loader, evaluator and actions, and an end-to-end test that runs every action type.

### M3. Trainer window (3 days)

- **Menu built from the file:** the categories become cards, and each cheat becomes a form row
  using its control: toggle, number, slider, button or select.
- **Live values:** read 4 times a second and shown next to each control.
- **Status tiles:** game found or not, one "Cheats" tile (Ready, Some unavailable, Not available:
  the build check and the signature count behind it are in its tooltip and, on click, in the
  signatures list), and multiplayer policy.
- **Unavailable cheats:** shown disabled, with the reason on hover.
- **Hotkey editor:** per cheat, saved in `%APPDATA%\Paradox\games\<id>.ini`.
- **Pinned cheats:** a pin on each row; pinned cheats also show in a "Pinned" card at the top of
  the page (a view made by the app, not a category of the cheat file). Saved per game in the same
  file, `[pinned] cheats = a, b`.
- **Hotkey sounds:** a short tone made in code (no sound files) when a hotkey turns a cheat on or
  off, and a lower one when the key could not do anything. The app tells this from two engine
  statuses, so a button or number hotkey that worked is silent until the engine reports hotkey
  results itself. `hotkey_sounds` in `paradox.ini`, on by default.

### M4. Library (3 days)

- **Game detection:**
  - Steam: libraryfolders.vdf, app manifests, and covers from the Steam library cache;
  - Epic: LauncherInstalled.dat;
  - GOG: registry;
  - Manual: "Add game" with an exe picker.
- **Catalog:** an index file (`catalog.json`) lists every trainer: id, name, store ids, trainer
  version, cheat count and last update.
- **Library grid:** shows installed games first. Badges: "Trainer ready", "Update available", "Not
  verified on your game version".
- **Launch:** Play starts the game through its store and attaches when it appears.
- **Favourites:** a star on each card and game page; favourites come first in the grid.
  `favourites` in `paradox.ini`.
- **Play time:** counted while Paradox sees a library game running, with the day it was last
  played. Kept on this PC in `%APPDATA%\Paradox\playtime.ini` and never sent anywhere.

### M5. Supreme Ruler 2030 on the engine (2 days)

- `games/supremeruler2030/trainer.json` covers the simple values directly. It sets
  `plugin = "paradox_sr2030"` and `multiplayer = "plugin"`.
- Today's DLL becomes that plugin. It keeps the lockstep sync, the custom pages and the commands.
  The plugin API is a small C interface:
  - `plugin_init(api)`
  - `plugin_command(name, args)`
  - `plugin_page_count()` and `plugin_draw_page(i)`, used for the overlay
- The app injects the plugin only for games that declare one.

### M6. Release plumbing (2 days)

- GitHub Actions on Windows:
  - build;
  - run all tests (engine, Paradox RE, SR2030 sync tests);
  - check every `trainer.json` with `paradox-re cheats check`;
  - package.
- Done so far: the installer and the release workflow.
  - `installer/` builds `Paradox-Setup.exe`, written here with no installer toolkit. The app's
    files are packed into it with Windows' own compression (`paradox_pack`, resource 100). It
    installs for the current Windows account (`%LOCALAPPDATA%\Programs\Paradox`, no administrator
    rights), makes the Start menu shortcut (it carries the app's identity, `TheFarawayDev.Paradox`, which the app
    also sets on its process, so Paradox can be pinned to Start and the taskbar and its window
    sits on the pin) and the entry in Windows' installed apps, and updates
    an older install in place. `Uninstall.exe` is the same program without the files; it removes
    exactly the files the installer listed in `install.manifest`, never a whole folder tree.
    `/S` runs either without a window. Its window is drawn with the app's kit.
  - `.github/workflows/release.yml` builds, tests and publishes `Paradox-Setup.exe` on every
    push to `main` that changes the product; the website's download page shows the latest
    release. The installer is the only file of a release: every trainer, the Supreme Ruler 2030
    one included, is inside the app. The version's third number is the workflow's run number.
- Release artifacts:
  - `Paradox-Setup.exe`;
  - `catalog.json`;
  - one content pack per game (`<id>-<version>.zip` with trainer.json, sigs.ini and plugin);
  - all of them signed (see Signing).

Done means: a new single-player game gets a working menu in the app, with no C++ written for it,
in under an hour of Paradox RE work.

## Step 2: the UI mockup

Done, and replaced by the app itself. The mockup was an HTML page with three screens (library,
game page, in-game overlay) and made-up games; it was removed once the app had the same screens
with real data. Screenshots of the app are in `docs/platform/screenshots/`.

## Step 3: cheat files built automatically

The path from "I can see this number" to a menu entry:

1. `paradox-re find --profile <game>` finds the value, the code that writes it and the object it
   belongs to. It writes signatures to `sigs.ini`.
2. The wizard adds the value to `trainer.json`, with the full address expression, and offers
   suggested cheats from the name and type. For example, money gives an editable number, Freeze
   and "Add" buttons, and health gives "Infinite health".
3. `paradox-re cheats check -p <game>` validates the file and reads every value live.
4. After a game patch, `paradox-re update` re-finds the signatures. `cheats check` then proves
   every cheat still resolves. CI runs the same check, so a broken trainer cannot ship.

Later steps make discovery more automatic:

- **Unity:** a dumper for Mono and IL2CPP games reads class and field metadata, so values like
  `PlayerStats.health` become cheat file entries without any scanning.
- **Unreal:** an Unreal dumper (GObjects and GNames) does the same for Unreal Engine games.
- **Custom engines:** screen reading (OCR of the HUD) drives the scan rounds automatically.

## Step 4: auto-update and keeping the repo private

The repo stays public for now. When it goes private, keep these facts in mind:

- **Never ship a GitHub token in the app.** Anything inside a client exe can be extracted in
  minutes. A leaked token gives read access to the whole private repo, and write access too if
  it has write scope.
- **Recommended setup:**
  - **Source repo** (`paradox-trainers`): private. It holds code, Paradox RE and research.
  - **Release repo** (`paradox-releases`): public, containing only build outputs. GitHub Actions
    in the source repo publish releases there with a token stored as a repository secret on
    GitHub's side, never in the app.
  - **The app** reads only public URLs: the release repo's latest release and `catalog.json`. No
    token, no rate-limit problems for normal use (60 unauthenticated API calls an hour per IP;
    downloads from release assets do not count against it).
- **Alternative,** if even the release files must stay private: a small Cloudflare Worker (free
  tier) holds the token and serves only the release files. The app talks to the Worker, never to
  GitHub. The token stays on the server, and the Worker can rate-limit or require a free account.
- **Update integrity, at no cost:**
  - every release ships `manifest.json` with the SHA-256 of each file, signed with an Ed25519 key
    (minisign format);
  - the public key is built into the app, and the app refuses any update whose signature does not
    verify;
  - this protects users even without a paid code-signing certificate;
  - the private key lives only in the GitHub Actions secret store, with an offline backup.
- **Update flow:**
  - on start, and every 6 hours, the app fetches the signed manifest;
  - it downloads changed content packs in the background and applies them when the trainer is
    not attached;
  - app updates download to a staging folder and are swapped on the next start, with the
    previous version kept for rollback.
- **What is built today** (`app/src/core/update.*`, setting `auto_update`, on by default):
  - on start, and every six hours while it stays open, the app asks GitHub for this repo's
    latest release. The request carries no token and nothing about the PC;
  - a newer `Paradox-Setup.exe` is downloaded into `<settings>\updates` and kept only when its
    size and SHA-256 match what the release list says (the `digest` GitHub records for the
    file, else the SHA-256 line the workflow writes into the notes);
  - it is installed at the next start, or at once from the Updates page: the app runs the
    installer with `/UPDATE /WAITPID=<pid> /D=<its folder>` and closes; the installer shows a
    small "Updating Paradox" window (none when Paradox was started minimized), waits for it,
    replaces the files, leaves shortcuts and registration as they are and starts the app
    again with `--updated`, which makes it say once which version it now is. A version is handed over by itself once, so a failed install does not repeat at
    every start; the Updates page then offers it again;
  - only a copy the installer set up (it has `install.manifest`) replaces itself; any other
    copy is pointed at the download page;
  - trainers are inside the app, so they update with it. There are no content packs yet.
- **Not built yet:** the signed manifest. Today the check is the SHA-256 from GitHub's own
  release list over https, which catches a damaged or swapped download but not a release
  published by someone who has taken over the GitHub account. The Ed25519 signature above
  closes that, and there is no rollback copy of the previous version.

## Step 5: signing

Two different things get signed:

- **Update signing (Ed25519, free):** covered above. It proves updates come from us.
- **Code signing (Authenticode):** it lets Windows SmartScreen and antivirus trust the exe.

Code-signing options, cheapest first. Check each provider's current terms before applying; they
change often.

| Option | Cost | Notes |
|---|---|---|
| Self-signed | Free | Useless for SmartScreen. Only for internal testing. |
| SignPath Foundation | Free | For open-source projects: OSI license, public repo, reproducible CI build. Fits while the repo stays public; it ends if the source goes private. |
| Certum Open Source Code Signing | Low yearly fee | For open-source developers. Smart card or cloud key. Builds SmartScreen reputation slowly. |
| Azure Trusted Signing | About $10 a month | Cloud HSM, signs from GitHub Actions. Identity validation required. Check eligibility for individuals in your country. |
| Standard OV / EV certificate | $200 to $500+ a year | Normal commercial route. Since 2023 the keys must be on hardware or a cloud HSM. |

Trainers write to other processes' memory, so antivirus products often flag them as "HackTool" or
"PUA" whatever the signature. Plan for it:

- Submit each release to the Microsoft Defender portal (Submit a file, "incorrectly detected"),
  and to other vendors as reports come in.
- Keep the app external (no injection) for data-only trainers. This lowers detections a lot.
- Sign consistently with the same identity, so reputation builds up.

**Recommendation:**

- **Now:**
  - Ed25519 update signing;
  - SignPath Foundation, if the repo stays public and gets an OSI license;
  - Defender submissions for every release.
- **When the source goes private:** move to Azure Trusted Signing or Certum.

## Order of work from here

1. Paradox RE: cheat files and polish. Done.
2. M1 to M3: engine core and trainer window, tested on Paradox RE's test target.
   Done: `engine/`, `app/` (Paradox.exe), `games/test-target/`; build with `.\build.ps1 -Tests`.
3. M4: library. Done: Paradox.exe opens the library when started without a cheat file
   (`app/src/library_window.*`, detection and catalog in `app/src/core/`), with Updates (placeholder
   until M6), Settings and Credits pages. `games/catalog.json` is generated by
   `tools/catalog/build_catalog.py` (`--check` runs in the tests). "Update available" waits for M6.
   Added after M4: running games (process names only, every 2 s; the library shows what is
   running and can open its trainer by itself), a Help page (local answers that use the live
   trainer state, plus a setup check with fix buttons), a quick-start guide the first time a
   trainer attaches, and a short startup animation (skippable, off with Windows animations
   off). Code: `app/src/core/running.*`, `app/src/core/helper.*`, `app/src/splash.*`.
   Then a visual pass on the game page: the game's art behind the page with glass panels on it, a
   larger header with the Play button, foldable categories, Off / On switches, filled sliders and
   key caps, and Remember cheats (per game, `[options] remember_cheats` and `[restore]` in the
   game's ini; switches turned on, by click or hotkey, come back on at the next attach).
   Then a lighter palette with the app's grid (`PageGrid`, `GridField`), a new startup animation
   (grid, memory trace and a checklist of what Paradox found), and an owned-only library: only
   installed games (and the hidden test target in developer mode) are listed, with an empty state
   that links the list of supported games when none of the user's games has a trainer. Window settings in
   `paradox.ini`: `minimize_to_tray`, `close_to_tray`, `start_with_windows` (the user's own
   `HKCU\...\Run` value `Paradox`, with `--minimized`) and `start_minimized`, all off by default.
   While hidden, the app still follows running games and shows its messages as notifications.
   Screenshots for the docs and the website come from the real catalog with a Steam fixture
   holding only Supreme Ruler 2030 (`app/tests/data/real-library`).
   Polish after that: a featured banner at the top of the library (the running game with a
   trainer, else the first of the user's games with one: art behind glass, cover, a few of its
   cheats, Open trainer and Play), a "Your games" label over the grid, a short fade when the page
   changes, and an icon tile on Updates.
   Then the current look: near-black navy surfaces with thin hairlines, flat matte fills and
   rectangles with small radii (controls 4 px, cards 10 px, popups 8 px, the two shell panels 16 px, no pills, no gloss); depth from black
   shadows under cards, buttons and popups; a short mirror image under a cover (`Reflection`);
   edges fade: scrolling pages fade at the edge they run under, dividers fade out at both
   ends (`FadeLine`), outlines are brighter at the top than the bottom (`FadeOutline`) and the
   shell panels stand in a soft shadow; the game page header is a title row and a row
   of equal status tiles as tall as the buttons, with no process name, process id or dates (the
   page is for people who want the cheats; those facts are in the side card and in tooltips);
   the window is two panels floating on a navy backdrop with a gap between them, the sidebar
   (brand, pages, and at its foot the one thing that is running: the open trainer or the running
   game, then the credit) and the page (`ShellFor`, `ShellPanel`; `ShellCorners` rounds the page
   off after it is drawn); Windows' title bar is gone and the window draws its own title strip
   above the panels, with its own minimize, maximize and close buttons (`kit/frame.h`; the
   window stays a normal Windows window, so it keeps its shadow, rounded corners on Windows 11,
   snapping, snap layouts and the system menu; the installer uses the same frame);
   the game page has a strip along its top with Back to library at its right end; a cheat
   file opened on its own is one such panel; headings are heavy (Segoe UI Black for page and game
   titles, Bold for card titles and the brand, with Semibold as the fallback);
   the side cards are fact rows with hairlines (`InfoRow`) and a hotkey quick-reference list, and
   the Cheat file card and technical tooltips show only for a cheat file opened on its own or in
   developer mode (`HeroChrome::plain`); Settings leads with General, Appearance and Window and
   startup, with the settings folder and developer mode last; Help offers questions and related
   topics as small chips (`Chip`); the startup animation happens in a small 3D space (a camera over a grid floor; the flat
   layout is moved through it vertex by vertex, see `Warp` in `app/src/splash.cpp`) and leaves in
   two stages, its panel and list flying at the viewer first and the backdrop clearing after, so
   the app never shows through them;
   buttons in a few shared widths; the mark is two interlocked diamonds (drawn by `BrandMarkAt`,
   and by `tools/brand/logo.py` for the icon `app/res/paradox.ico` and the website); and one azure accent
   (`theme::Accent` for text and icons, `theme::AccentFill` for filled controls), with two faint
   blue lights behind the window that drift slowly (`w::Backdrop`; `background_animation` in
   `paradox.ini` turns the movement off, and so does turning Windows animations off).
   Presets: named sets of switches per game (`[presets]` in the game's ini, at most 24). Applying
   one turns its switches on and every other switch off; switches that need a warning accepted or
   are unavailable are skipped and named. Code: `app/src/core/settings.*` (`planPreset`).
   Covers: a Steam game's cover comes from the Steam client's library cache; when it is not there,
   the app fetches it once from Steam's image server into `<settings>\covers` (`core/covers.*`,
   `download_covers` in `paradox.ini`; the request carries only the Steam app id). The render
   harness and the tests never go online. Docs and site screenshots use real art when
   `.work\art\<app>_library_600x900.jpg` exists (not committed); the website's posters and share
   image are built from app screenshots by `tools/site/posters.py`.
   In-game trainers: a catalog entry may carry `"plugin": {"file", "menu_key"}` for a trainer that
   is a DLL with its own menu. The app then starts the game through its store, waits for its
   window and loads the DLL (`app/src/core/plugin.*`). Supreme Ruler 2030 uses it: its entry is
   `ready` with a `plugin` key, and `build.ps1 -Trainers` (the release workflow passes it)
   builds its DLL next to the app before the installer is packed. The loading sequence is
   tested against the test target only; in the real game it is the same DLL the trainer's own
   launcher loaded before.
   In-game helpers: a cheat file may name a DLL in `trainer.plugin` that the engine loads into the
   game and talks to through a shared block (CHEAT_FILE.md, "In-game helpers"). RimWorld is the
   first (`plugins/rimworld`): the DLL carries a C# helper and starts it in the game's own .NET
   runtime. It is built without the game, against generated stubs, and was tested on a copy of the
   game's runtime with a stand-in game; nothing has been tried in the running game yet.
   Eden Crafters is the second (`plugins/eden-crafters`), in Java. Its names are hidden and change with
   every build, so the helper finds them by what the code does, and it changes 9 of the game's classes
   while they run. It works in co-op without a sync layer (`multiplayer: "local"`). Tested with the
   game's own classes in a Java program of our own, for two versions of the game; nothing has been
   tried in the running game yet.
   Volcanoids is the third (`plugins/volcanoids`), a Unity game on Mono. The DLL starts a C# helper through
   Mono's embedding interface, and the helper goes to Unity's main thread by the engine's public way, so
   nothing of the game is patched. It works for the host in co-op (`multiplayer: "local"`). Started and
   tested in a copy of the game's Mono runtime without the engine around it; nothing has been tried in the
   running game yet.
   WorldBox is the fourth (`plugins/worldbox`), also Unity on Mono, but an older Unity without that public
   way: the helper goes through the game's own queue for other threads instead. Single player only, like
   the game. Tested the same way as Volcanoids; nothing has been tried in the running game yet.
   Terraria is the fifth (`plugins/terraria`), and the first 32-bit game: the engine now loads a helper
   into a 32-bit process too (through the 32-bit `LoadLibraryW`, found in the game's own copy of
   kernel32), and a second CMake tree (`x86/`) builds the 32-bit DLL. That DLL starts the C# helper in the
   game's .NET Framework runtime, which then runs on the game's per-update event for other software.
   The game's graphics library cannot be loaded by a 64-bit tool, so the stubs are checked by comparing
   the members the helper uses when built against the stubs and against the installed game. Single
   player only. Tested with a stand-in of our own that loads the game's code without starting it;
   nothing has been tried in the running game yet.
   Ages of Conflict, Railroader (both Unity on Mono) and Hacknet (32-bit, .NET Framework) are the sixth to
   eighth, built from the same parts. Hacknet's helper finds every member of the game by name, so it needs
   no stubs. Checked against the installed games' files; nothing has been tried in the running games yet.
   First Strike (Unity on Mono) is the ninth. It is single player only: the helper waits for a match that has
   proven to be one, and an online match switches every cheat off. Not tried in the running game yet either.
4. M5: Supreme Ruler 2030 moved onto the engine.
5. M6: CI, release repo, signed manifest.
6. The second game, picked to prove "no C++ per game". A single-player Unity title is a good
   first choice.
