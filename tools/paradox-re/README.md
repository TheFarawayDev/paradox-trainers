# Paradox RE

Paradox RE is the reverse-engineering toolkit of Paradox Trainers. It finds the values a trainer
needs in a running game and turns them into entries for the trainer's signature file
(`sigs.ini`) and menu entries in its cheat file (`trainer.json`). You don't need a disassembler or
an AI assistant for this.

It works with any Windows x64 game. For a 32-bit game it reads the program on disk (`sigmake insn`,
`sigs --exe` and `cheats check --exe`); the live tools are for 64-bit games:

* **scan** a running game for a number you can see on screen and narrow the results down;
* find a **stable pointer path** from a module base to the value;
* find the **instructions** that read or write the value (hardware breakpoints);
* make a robust **AOB signature** with resolve steps and **verify** it against the exe on disk;
* write a **ready sigs.ini entry**, with a name and a comment;
* add the value to the game's **cheat file** with suggested menu entries, and **check** the file
  against the exe on disk and the running game;
* after a game patch, **re-find broken signatures** automatically;
* **detect the engine** (Unity Mono/IL2CPP, Unreal, Godot, GameMaker, ...) and list a Unity Mono
  game's classes and likely cheat fields straight from its files;
* read the **classes of a Unity IL2CPP or Unreal Engine 5 game** with their field offsets from the
  files on disk;
* **collect** everything a developer or an AI assistant needs to build a trainer into one zip you
  can attach to a chat.

The `find` wizard does all of this in one guided session. The individual commands are there for
the cases the wizard does not cover.

## Contents

1. [Install](#install)
2. [Five-minute walkthrough: the find wizard](#five-minute-walkthrough-the-find-wizard)
3. [From value to menu entry](#from-value-to-menu-entry)
4. [Game profiles](#game-profiles)
5. [Cheat files](#cheat-files)
6. [Command reference](#command-reference)
7. [After a game patch: the update workflow](#after-a-game-patch-the-update-workflow)
8. [Sending data to get a trainer made faster](#sending-data-to-get-a-trainer-made-faster)
9. [Scripted use of the wizard (answers file)](#scripted-use-of-the-wizard-answers-file)
10. [Safety](#safety)
11. [Troubleshooting](#troubleshooting)
12. [Development](#development)

## Install

You need Windows 10/11 x64 and Python 3.12 or newer.

The quick way: run `setup.cmd` in `tools\paradox-re`. It checks the Python version, installs the
packages, builds the native accelerator when the Visual Studio C++ build tools are installed
(found with `vswhere`), and runs `doctor`. It is safe to run again. The manual steps are:

1. Install the Python packages (capstone and pefile; numpy is not used):

   ```
   cd tools\paradox-re
   python -m pip install -r requirements.txt
   ```

2. Optional but recommended: build the native accelerator. It makes value scans and pointer maps
   10 to 50 times faster. Without it every feature still works, only slower. The build needs the
   Visual Studio 2022 Build Tools (C++ workload):

   ```
   native\build.bat
   ```

3. Check the installation:

   ```
   paradox-re.cmd doctor
   ```

   `doctor` checks the setup and prints one row per item with `ok`, `WARN` or `FAIL` and what to
   do: the Python version, capstone and pefile, the native accelerator, the feature modules, the
   profiles, whether `sessions\` and `.work\` are writable and whether the console is elevated.
   It exits with 1 when a required part is missing.

Run every command from `tools\paradox-re` as `paradox-re.cmd <command>`. You can also put that
folder on `PATH`. `python -P -m paradox_re <command>` works too, if `tools\paradox-re` is on
`PYTHONPATH`.

Some games need an elevated console before Paradox RE can open them. If you get "access denied",
run the console as administrator.

## Five-minute walkthrough: the find wizard

Example: you want the trainer to edit your country's treasury in Supreme Ruler 2030.

1. Start the game, load a single-player save and pause it. Note the exact treasury value, for
   example `12345.5`.
2. Start the wizard with the game's profile:

   ```
   paradox-re.cmd find --profile supremeruler2030
   ```

3. Answer the questions. Press Enter to accept the default shown in brackets.

   | Step | What happens | What you do |
   | --- | --- | --- |
   | 1 Process | Attaches to `SupremeRuler2030.exe` (read only). | Nothing, or type the pid if several copies run. |
   | 2 First scan | Asks for a name, the type and the current value. | `treasury`, `auto` (or `f64` if you know it), `12345.5`. |
   | 3 Narrow down | Shows how many addresses hold the value. | Change the value in the game (build something, end a turn), then type the new value. You can also type `increased`, `decreased`, `changed`, `unchanged`, `+25` (went up by 25), `-=25` (went down by 25), `list`, `undo` or `done`. Repeat until one candidate remains. |
   | 4 Confirm | Writes a test value to the candidate. | Look at the game. Answer `y` if it shows the test value. The original value is restored. |
   | 5 Find the code | Sets a hardware breakpoint on the value. | Press Enter, then make the game change the value (unpause, end a turn). The wizard lists the instructions that wrote it. |
   | 6 Find the object | Walks back from that instruction to the global the object comes from (for example `mov rax, [rip+global]` then `mov r9, [rax+8]` then `mov rdx, [r9+0x10]`) and checks the result against the live registers. If the code does not show it, it runs a pointer scan instead. | Nothing. |
   | 7 Signatures | Makes a signature for the global, for each pointer link and for the field offset. Verifies each one against the exe on disk and appends them to the profile's `sigs.ini`. | Name the object (`country`) and accept or change the entry names. |
   | 8 Cheat file | Adds the value to the game's `trainer.json` (the profile's `cheats`, or the one next to `sigs.ini`) and shows the suggested menu entries. | Answer `y` to add the suggestions too. |
   | 9 Share | Saves the result under `sessions\finds` and asks "Pack this for sharing?". | Answer `y` to write a `collect` zip (see [Sending data](#sending-data-to-get-a-trainer-made-faster)). |

4. The result looks like this:

   ```
   treasury (f64) = [[[g_game] + game_off_world] + world_off_countries] + 0x70 + country_off_treasury
   pointer path (this run): SupremeRuler2030.exe+0x34E30 -> +0x8 -> +0x10 -> +0x88
   ```

   The new entries are in `sigs.ini`, with a comment block above them that explains the chain.
   `0x70` is the element offset measured in this run (array index times element size). The
   trainer usually computes it, for example from the player's country index.

Tips:

* Pause the game while scanning. Unpause it only when the wizard asks you to make the game use
  the value.
* Not sure about the type? Answer `auto`. The wizard scans the profile's types (or `i32 f32 f64`)
  at the same time and drops the ones that stop matching.
* If the game shows a rounded number (`12.3k`), start with `?` and an explicit type, then narrow
  down with `increased` and `decreased`.
* `--dry-run` runs every step and verifies the signatures, but writes nothing (neither
  `sigs.ini` nor the cheat file).
* `--report out.json` saves the full result: the instructions found, the path, the entries and
  their checks.
* The second value of the same object is quicker: entries that already exist and resolve to the
  same result (the global, the pointer links) are reused, so only the new field offset is added.

## From value to menu entry

The wizard ends with a value in `sigs.ini` and in the cheat file. Turning it into menu entries
takes three commands. Example: the wizard just found `treasury` (f64) in a game whose profile is
`mygame`.

1. **find** (see above) writes the signatures and adds the value to `trainer.json`:

   ```
   paradox-re.cmd find --profile mygame --name treasury -t f64 --value 12345.5 --object country
   ```

   The value is stored with its full address expression and an `x_found` note (the pointer path
   of that run and the date):

   ```
   "treasury": {
     "type": "f64",
     "address": "[[[g_game] + game_off_world] + world_off_countries] + 0x70 + country_off_treasury",
     ...
   ```

   If the element offset (`0x70` here) depends on an index, make the index a value of its own and
   use it: `cheats add-value treasury -t f64 --replace -a "[[[g_game] + game_off_world] +
   world_off_countries] + ${player_index} * country_size + country_off_treasury"`.

2. **cheats suggest** proposes menu entries from the value's name and type. `-p` reads the current
   value (read only) to size the add buttons; `--around N` does the same without a game:

   ```
   paradox-re.cmd cheats suggest treasury --profile mygame --around 12345.5
   ID                   NAME               CATEGORY  CONTROL  ACTION  DETAILS                              STATE
   -------------------  -----------------  --------  -------  ------  -----------------------------------  -----
   treasury             Treasury           money     number   set     min 0, max 1000000000000000, step 1  new
   freeze_treasury      Freeze treasury    money     toggle   freeze                                       new
   add_treasury_10000   Treasury +10,000   money     button   add     amount 10000                         new
   add_treasury_100000  Treasury +100,000  money     button   add     amount 100000                        new
   ```

   Add them with `--apply`, or add exactly what you want with `cheats add` (any control and action
   of the spec, with `--hotkey`, `--description`, `--requires` and so on). The wizard offers the
   same suggestions at its last step.

3. **cheats check** applies every rule of the format, resolves each signature the file uses
   against the exe on disk and, with `-p`, evaluates every value in the running game and prints
   it (read only). Exit code 1 means there is an error:

   ```
   paradox-re.cmd cheats check --profile mygame -p MyGame.exe
   ```

   A `cheats check` with `-p` is the quickest way to confirm, after a game restart or a patch,
   that every value still points at the right number.

## Game profiles

A profile stores per-game settings in `paradox_re/profiles/<name>.toml`:

```toml
name    = "supremeruler2030"
aliases = ["sr2030"]
process = "SupremeRuler2030.exe"               # default -p for every command
module  = "SupremeRuler2030.exe"               # module the trainer scans
exe     = "C:/Program Files (x86)/Steam/steamapps/common/Supreme Ruler 2030/SupremeRuler2030.exe"
sigs    = "../../supremeruler2030/data/sigs.ini"   # relative to tools/paradox-re
group   = "Wizard"                             # group of entries the wizard writes
[scan]
types = ["f64", "i32", "f32"]                  # what "auto" tries
[pointers]
max_depth = 5
max_offset = 0x4000
[trace]
duration = 20
```

`--profile NAME` works with every command and can go anywhere on the command line. You can also
set `PARADOX_RE_PROFILE=NAME` instead. The profile's process becomes the default `-p`. Its `exe`
and `sigs` become the defaults of `find`, `sig`, `update`, `pe` and `sigs`. Relative paths are
resolved against `tools/paradox-re`. `paradox-re.cmd profiles` lists the profiles and shows
whether their files exist; `profiles NAME` shows one profile and its notes. To add a game, copy
`supremeruler2030.toml` and edit it, or let `profiles new` write the files:

```
paradox-re.cmd profiles new mygame --process MyGame.exe --exe "C:\Games\My Game\MyGame.exe"
```

This creates `paradox_re/profiles/mygame.toml`, an empty `<repo>/mygame/sigs.ini` with a header
comment, and `<repo>/mygame/trainer.json` (`cheats init`: game info and the exe's build filled in).
`--sigs`, `--cheats`, `--title`, `--module` and `-o` change the defaults.

A profile may name its cheat file with `cheats = "../../mygame/trainer.json"`. Without it the
cheat file is `trainer.json` next to the profile's `sigs.ini`.

## Cheat files

A cheat file (`trainer.json`) describes a game's trainer as data: named **values** (a type and an
address expression over `sigs.ini` signatures) and the **cheats** (menu entries: toggles, numbers,
sliders, buttons, selects) that act on them. The Paradox engine builds the menu from it. The
format is specified in [docs/platform/CHEAT_FILE.md](../../docs/platform/CHEAT_FILE.md), with a
JSON Schema in [cheatfile.schema.json](../../docs/platform/cheatfile.schema.json).

```
paradox-re.cmd cheats init --profile mygame                     create it (game info, exe build)
paradox-re.cmd cheats add-value gold -t i32 -a "[[g_session] + session_off_player] + gold_off"
paradox-re.cmd cheats add freeze_gold -c money --control toggle --action freeze --value gold --hotkey F1
paradox-re.cmd cheats add add_gold -c money --control button --action add --value gold --amount 1000
paradox-re.cmd cheats suggest gold -p MyGame.exe --apply        suggested entries for a value
paradox-re.cmd cheats list                                      values and cheats as tables
paradox-re.cmd cheats remove add_gold                           (--value NAME removes a value)
paradox-re.cmd cheats check [-p MyGame.exe]                     validate, resolve, read
paradox-re.cmd cheats schema -o schema.json                     the JSON Schema
```

The file is `-f FILE`, else the profile's `cheats`, else `trainer.json` next to the profile's
`sigs.ini`. Address expressions: numbers (`0x1F0` hex, `16` decimal), signature names,
`module.exe+0x10` (single quotes for names with spaces), `[expr]` reads an 8-byte pointer,
`${value}` uses another integer value, and `+ - *` with parentheses.

The commands keep the file's key order, `x_` keys (notes the engine ignores) and number spelling,
and write 2-space indented JSON with a trailing newline, so a diff shows only what changed. `add`
and `add-value` refuse a change that would add a validation error (a missing value, a duplicate
hotkey, a number that does not fit the type, an unknown signature); `--force` adds it anyway.
`check` and `suggest` only read a game when you pass `-p`: `--profile` alone never opens it.

Categories are the six standard ones of the format (`player`, `money`, `items`, `units`, `world`,
`game`): `-c` takes one of these ids, `suggest` and the `find` wizard pick one from the value's
name and type, and the commands keep the file's list in the standard order and without empty
categories. `check` warns when a trainer has no cheat with a `number` control.

A `kind = capture` signature (a code site where a register holds a pointer to an object that no
global leads to; see "Capture signatures" in the format document) is written by hand in sigs.ini.
`cheats check --exe GAME.exe` and `sigs --exe GAME.exe` decode its site and report whether the
bytes to move are whole, position independent instructions that no branch of the function lands
in, and whether a patch cheat overlaps them. Paradox RE never installs such a hook itself: with
`-p`, values behind a capture are listed as "needs the engine".


## Command reference

Every command prints `--help`. Output is plain ASCII with aligned tables. Results go to stdout,
progress and warnings to stderr. Exit code 0 means success, 1 an error or a failed check, 2 a
usage error. `-p NAME|PID` selects the process. Address expressions accept `0x1F2A3B4C5D0`,
`game.exe+0x10` and `[[game.exe+0x10]+8]+0x88` (`[..]` reads a pointer).

### find: the guided wizard

```
paradox-re.cmd find --profile sr2030                          interactive
paradox-re.cmd find -p Game.exe --sigs data\sigs.ini          without a profile
paradox-re.cmd find --profile sr2030 --name treasury -t f64 --value 12345.5 --object country
paradox-re.cmd find --answers answers.json --report out.json  no prompts (see below)
```

Options: `--exe` (the exe on disk to verify against; default: the profile's exe, or the module's
file), `--group`, `--build v1348` (label for the desc tags), `--cheat-file FILE` (default: the
profile's cheat file, or `trainer.json` next to `sigs.ini`), `--cheats yes|no|suggest` (add the
suggested cheats, leave the cheat file alone, or add only the value and print the suggestions;
default: ask), `--dry-run`, `--keep-sessions`, `--sync` (driver mode, see below), `--collect` (pack
the result with `collect` at the end without asking), `--no-save` (do not keep the result under
`sessions\finds`, where `collect` picks it up).

### ps, modules, regions: processes

```
paradox-re.cmd ps                         all processes
paradox-re.cmd ps --profile sr2030        only the game (by the profile's process name)
paradox-re.cmd ps game -m                 matching processes and their modules
paradox-re.cmd modules -p Game.exe
paradox-re.cmd regions -p Game.exe --writable --type private
```

### scan: the value scanner

Scans are session based. Results are stored under `sessions/<name>` (default `default`; choose
another with `-s NAME`).

```
paradox-re.cmd scan first -p Game.exe f64 12345.5         exact (OP may be omitted)
paradox-re.cmd scan first -p Game.exe i32 range 100 200
paradox-re.cmd scan first -p Game.exe f32 unknown         snapshot; refine with next
paradox-re.cmd scan next 12370.5                          exact again
paradox-re.cmd scan next increased | decreased | changed | unchanged
paradox-re.cmd scan next inc_by 25 | dec_by 25 | gt 100 | lt 100
paradox-re.cmd scan list --limit 50                       results with current values
paradox-re.cmd scan write 99999 --first 1                 write to results (alias: set)
paradox-re.cmd scan freeze -p Game.exe 0x1F2A3B4C5D0 f64 99999 --duration 30
paradox-re.cmd scan watch -p Game.exe --results --interval 250
paradox-re.cmd scan undo                                  one step back
paradox-re.cmd scan save treasury-run1                    copy the session
paradox-re.cmd scan load treasury-run1                    continue from a saved session
paradox-re.cmd scan info | sessions | delete NAME
```

Types: `i8 u8 i16 u16 i32 u32 i64 u64 f32 f64` (aliases: `int`, `float`, `double`, ...). Floats
match at the precision you type them: `12.5` matches 12.45 up to, but not including, 12.55. You
can change that with `--tolerance exact|round:N|eps:X`. Memory filters: `--memory
heap|private|image|mapped`, `--module`, `--start/--end`, `--all-memory` (include read-only
memory). `heap` is private memory without the thread stacks (locals and return addresses that
change all the time); `--include-stacks` keeps them, which is the same as `private`. `--python` forces the
pure-Python kernels. A session belongs to the process run it was started on: `scan next` and
`scan write` with a `-p` that names another process (the game restarted) stop with an error,
because the stored addresses mean nothing there. Start a new `scan first` instead.

### pointers: stable pointer paths (alias: ptr)

```
paradox-re.cmd pointers find -p Game.exe 0x1F2A3B4C5D0 -t f64 -m Game.exe -o sessions\treasury.ptrs.json
paradox-re.cmd pointers rescan -p Game.exe sessions\treasury.ptrs.json -v 12345.5 -o sessions\treasury.ptrs.json
paradox-re.cmd pointers resolve -p Game.exe "Game.exe+0x34E30 -> +0x8 -> +0x10 -> +0x88" -t f64
paradox-re.cmd pointers dissect -p Game.exe "[[Game.exe+0x34E30]+8]+0x10" -n 0x100
paradox-re.cmd pointers map -p Game.exe -o sessions\game.pmap      snapshot for offline searches
```

`find` searches from module images (`-d` depth, default 5; `-x` largest offset per level, default
0x2000; `-m` limits the bases to a module). The best paths come first: fewer levels, then the main
exe, then smaller offsets. A single run cannot tell stable paths from accidental ones. Restart the
game, find the value again, then run `rescan` with the new address (`-a`) or the value (`-v`)
until only stable paths remain. When no path survives, `rescan -o FILE` leaves FILE as it was
(and exits with 1), so a typo in `-v` cannot wipe the saved paths.

Address arguments (here and in `access`, `scan freeze`, ...) accept a hex address, `module+0x...`
and `[...]` dereferences. Module names may contain spaces, `-` and `+`
(`"Game-Win64-Shipping.exe+0x34E30"`); quote the argument when it has spaces.

### access: the code that touches an address

```
paradox-re.cmd access -p Game.exe 0x1F2A3B4C5D0 -t f64                 writes (default), 10 s
paradox-re.cmd access -p Game.exe "[[[Game.exe+0x34E30]+8]+0x10]+0x88" -t f64 -m access -d 30
paradox-re.cmd access -p Game.exe Game.exe+0x1FA0 -m execute            callers of a function
```

A trace with hits is also saved under `sessions\traces` (for `collect`); `--no-save` turns that
off. This command uses hardware breakpoints through the Windows debug API (modes `write`, `access`
for reads and writes, and `execute`). For each instruction it prints the context disassembly, the
operand and its address breakdown (`rdx + rcx + 0x18`), the struct offset, the object address and
the module RVA. That RVA is the anchor for `sig make`. Ctrl+C or Ctrl+Break stops the trace and
still prints the results. Closing the console window during a trace also detaches the debugger
first. The debugger always detaches cleanly, and the game is never killed.

```
paradox-re.cmd access -p Game.exe clear          remove leftover hardware breakpoints
```

If Paradox RE itself is killed during a trace (Task Manager, a crash, a power cut of the console),
nothing can remove the breakpoints: the game's threads keep them in their debug registers and the
game crashes with a single-step exception the next time it touches the value. Run `access clear`
right away: it sets DR0-DR3 and DR7 to 0 in every thread of the process (without attaching the
debugger) and prints what it cleared.

### sig: signatures

`-i IMAGE` is an exe or dll path, or `pid:<pid>[:module]` for a module loaded in a process. With
a profile it defaults to the profile's exe. RVAs may be given as an RVA, a VA or `module+0x...`.

```
paradox-re.cmd sig make 0x76DE48 --profile sr2030                 instruction from 'access'
paradox-re.cmd sig make 0x1FF3 -i Game.exe --want disp --name country_off_treasury
paradox-re.cmd sig global 0x17C9020 --profile sr2030 --name world --add profile
paradox-re.cmd sig function 0x1F90 -i Game.exe
paradox-re.cmd sig string "Treasury" -i Game.exe
paradox-re.cmd sig verify --profile sr2030                         every entry of the profile's sigs.ini
paradox-re.cmd sig verify data\sigs.ini -i Game.exe world clock    selected entries
```

`make` resolves what the instruction refers to. A rip-relative operand gives `+N rip4`, a call
gives `+N call`, a struct displacement gives `+N i8`/`i32` with `kind = value`, an immediate gives
the same with `--want imm`. Build-dependent bytes (rip displacements, branch targets, absolute
addresses, the value being read) are wildcarded. Every candidate is checked with the trainer's own
resolver: exactly one match in the module's code (`.text` and the code sections right behind it)
and the expected result. `--add FILE` (or `--add profile`)
appends the best entry; `--robust` also wildcards neighbouring struct offsets. The low-level
equivalent with positional image arguments is `sigmake insn|addr|func|string|verify`.
`verify`, `sigs` and `update` print a warning for each value the trainer would reject (an unknown
`kind`, a bad `rva` or `required`), and an entry name that is not in the file is an error rather
than an empty table. Entries with no value are written as `key =`, the way the trainer saves them.

### update: after a game patch

```
paradox-re.cmd update OLD.exe NEW.exe data\sigs.ini -o data\sigs.updated.ini --build v1400
paradox-re.cmd update --profile sr2030 D:\backup\SupremeRuler2030-v1348.exe
```

See the next section. The low-level equivalent is `refind`.

### engine: what the game is made with

```
paradox-re.cmd engine --exe "C:\Games\My Game\MyGame.exe"
paradox-re.cmd engine --profile mygame --candidates 30      Unity Mono: likely cheat fields
paradox-re.cmd engine --exe MyGame.exe --json
```

Static and read only: it looks at the exe, the file names next to it and a few file headers.

| Engine | How it is recognised | Extra facts |
| --- | --- | --- |
| Unity | `UnityPlayer.dll`, `<Game>_Data\` | Unity version; **Mono** (`Managed\Assembly-CSharp.dll`, or the DLL the game uses in its place) or **IL2CPP** (`GameAssembly.dll`, `il2cpp_data\Metadata\global-metadata.dat` and its version) |
| Unreal Engine | `*-Win64-Shipping.exe`, `Engine\`, `Content\Paks` | UE4/UE5 and the version from the exe; the real process when you named the launcher |
| Godot | `<exe>.pck` or a pack embedded in the exe | engine version from the pack header |
| GameMaker | `data.win` | chunks, bytecode version, VM or YYC |
| RPG Maker | `rpg_core.js` / `rmmz_core.js`, `Game.rgss*a`, `RPG_RT` | MV, MZ, VX Ace, VX, XP, 2000/2003 |
| Source / Source 2 | `bin\engine.dll` with `gameinfo.txt` / `engine2.dll` | |
| others | CryEngine, XNA/FNA/MonoGame, NW.js, Electron, Ren'Py, Java, LOVE, plain .NET | |

Anything else is `custom`; the imports still show the graphics API (Direct3D 9/11/12, Vulkan,
OpenGL), networking libraries and the Steam API. Anti-cheat files in the install folder are listed.

For a Unity **Mono** game (and any .NET game) Paradox RE reads the ECMA-335 metadata of
`Assembly-CSharp.dll` itself: every class with its fields (name and type) and methods, and a
ranked list of fields whose names look like cheat targets (health, gold, ammo, stamina, xp, ...).
Field offsets are decided by the Mono runtime when the game runs, so they are not in the files:
use the names to know what to scan for. For **IL2CPP** the report gives the metadata version; the
`il2cpp` command below reads the classes.

### il2cpp: classes of a Unity IL2CPP game

```
paradox-re.cmd il2cpp info --game "C:\Games\My Game"
paradox-re.cmd il2cpp types money --game "C:\Games\My Game"
paradox-re.cmd il2cpp type MyGame.Player --inherited --game ...   fields with offsets, methods with RVAs
paradox-re.cmd il2cpp methods "*Player::Take*" --game ...
paradox-re.cmd il2cpp at 0x5F3A10 --game ...                      which method an RVA belongs to
paradox-re.cmd il2cpp globals Player --game ...                   globals that hold class and method pointers
paradox-re.cmd il2cpp dump -o types.txt --game ...                everything, as text
```

Static and read only: it reads `GameAssembly.dll` and `global-metadata.dat` (metadata versions 24 as
written by Unity 2019 and 2020.1, 27, 29, 31 and 108; other versions are refused) and gives, for every class, the namespace and name, the
fields with their types and offsets (static fields with their offset in the class's static block)
and the address of every method. `paradox_re/il2cpp.py` documents how to get from these to an
address expression. The game's own code is in the `il2cpp` section of `GameAssembly.dll`, right
behind `.text`; signatures are searched in both (see `pe` for the range).

### unreal: classes of an Unreal Engine 5 game

```
paradox-re.cmd unreal info --exe "C:\Games\My Game\MyGame\Binaries\Win64\MyGame-Win64-Shipping.exe"
paradox-re.cmd unreal classes character --exe ...                 native classes by name, with size and base
paradox-re.cmd unreal classes --package Script/MyGame --exe ...   the game's own module
paradox-re.cmd unreal class PlayerController --inherited --exe ...   properties with offsets, native functions
paradox-re.cmd unreal props "*money*" --exe ...                   properties by name, in every class
```

Static and read only: it reads the shipping exe. Every native class with reflected members has
tables in the exe that the Unreal Header Tool generated: a class record, one record per `UPROPERTY`
(name, type, offset; for a bit-field bool the offset and bit come from the small function that sets
it) and the list of native functions with their script thunks. They are not exported, so the reader
finds them by their shape and takes each class's name, package and size from the function that
returns the class. Engine classes are read the same way, so the offsets for a pointer path
(`GameInstance.LocalPlayers`, `Player.PlayerController`, `Controller.Pawn`, ...) come from the build
at hand. Two layouts are known, Unreal Engine 5.3 and 5.1 (each checked against one game), and the reader
picks the one that fits; an exe with other
layouts is refused with a message. Class names are the engine's: `SCharacter` for the C++ class `ASCharacter` (the
`A`/`U` prefix may be given). Blueprint classes and their variables are not in the exe; they live in
the game's assets. The thunk of a native function reads the parameters from the script stack and
calls the function, which is where reading the code usually starts.

A pointer taken from a controller or a player state can be an object of another class in another
level (a main menu with its own character class, for example), and an address expression cannot
ask an object for its class. When the class at the end of a path is not certain in every state of
the game, compare its table of virtual functions (`[object]`) with the one the class's constructor
stores (see `player_class` in `games/panelki/sigs.ini`), or capture the object at the entry of one of its own member functions instead (see
[Capture signatures](../../docs/platform/CHEAT_FILE.md#capture-signatures)).

### java: the classes of a Java game

A Java game has no fixed code for signatures, but its classes can be read without running it. This is
the first step for an in-game helper (`plugins/eden-crafters` is one).

```
paradox-re.cmd java info --exe "C:\Games\My Game\game.exe"     the jar, its packages, how many names are hidden
paradox-re.cmd java find health oxygen --exe ...               classes, members and texts with a word in them
paradox-re.cmd java show Container --code --exe ...            one class and what each method touches
paradox-re.cmd java uses Container.energy --exe ...            where a field or method is used
paradox-re.cmd java compare Container --jar old.jar --with new.jar    members that have another name now
```

Hidden names (`a`, `bL`) change with every build. A helper should find them while it starts, by what
the code does: the texts a method uses and the members that kept their names.

### pdb: names and layouts from a game's debug information

Some games ship a `.pdb` file next to the exe. It names every function and lists every structure, so
no scanning is needed. The commands check that both files come from the same build.

```
paradox-re.cmd pdb info --exe "C:\Games\My Game\game.exe"
paradox-re.cmd pdb funcs "*Player::heal*" --exe ...        functions by name: RVA, size, full name
paradox-re.cmd pdb type Player --inherited --exe ...       every member with its offset and type
paradox-re.cmd pdb types "*inventory*" --exe ...           structures by name
paradox-re.cmd pdb globals "*game*" --exe ...              global variables, where address expressions start
paradox-re.cmd pdb at 0x5F3A10 --exe ...                   which function an address belongs to
```

### collect: one file to share

```
paradox-re.cmd collect --exe "C:\Games\My Game\MyGame.exe"     static, the game need not run
paradox-re.cmd collect -p MyGame.exe                              plus the running game (read only)
paradox-re.cmd collect --profile mygame --preview                 what would be included; writes nothing
```

Options: `--out FILE|FOLDER` (default `paradox-collect-<game>-<yyyymmdd-hhmm>.zip` in the current
folder), `--preview` (with `--show-report` it also prints REPORT.md), `--max-mb N` (default 10;
optional parts are cut or left out to fit), `--no-strings`, `--no-sigs`. See the next sections for
what the zip contains.

### Utilities

```
paradox-re.cmd read -p Game.exe "[Game.exe+0x34E30]+8" u64 -n 4
paradox-re.cmd write -p Game.exe 0x1F2A3B4C5D0 f64 50000
paradox-re.cmd pe --profile sr2030                          PE header and sections
paradox-re.cmd sigs --profile sr2030 --exe "C:\...\Game.exe"   resolve a sigs.ini statically
paradox-re.cmd profiles [NAME]
paradox-re.cmd doctor                                       setup check (exit 1 when something required is missing)
```

## After a game patch: the update workflow

Signatures survive most patches. When the developer recompiles, some patterns stop matching or
the struct offsets move. `update` repairs those entries automatically.

1. **Before the patch** (or before Steam updates the game), keep a copy of the current exe, for
   example `D:\backup\SupremeRuler2030-v1348.exe`. Steam cannot roll back, so set the game to
   "only update when I launch it" if possible.
2. Let the game update.
3. Run the update with the old copy, the new exe and the trainer's `sigs.ini`:

   ```
   paradox-re.cmd update --profile sr2030 D:\backup\SupremeRuler2030-v1348.exe --build v1400
   ```

   For every entry it compares the old and the new build. Entries that still resolve to the same
   kind of result are `ok` (or `moved`, when only the address changed). Broken entries are
   re-found: their instruction is located in the old build, the surrounding function is
   fingerprinted (instruction shapes, strings, constants, imports, callees), the matching function
   is found in the new build, and a new pattern is made and verified. Each repair gets a
   confidence score. Repairs below `--min-confidence` (default 0.5) are reported as `FAILED`, with
   the best guess in the notes. A repair that lands on the same address as another entry that
   pointed somewhere else in the old build is also `FAILED`: that usually means the function was
   removed and the repair picked its most similar neighbour. The entry is left unchanged.
4. Read the report. The table is printed, and the full report with notes is written next to the
   output as `<name>.report.txt`. The updated file is `<sigs>.updated.ini`, unless you pass `-o`
   or `--in-place`. Comments and unchanged lines are kept byte for byte. `--build` rewrites the
   `[v1348 RVA 0x...]` tags in the descs.
5. Check the result against the new exe, then replace the trainer's file:

   ```
   paradox-re.cmd sig verify ..\..\supremeruler2030\data\sigs.updated.ini -i "C:\...\SupremeRuler2030.exe"
   ```

6. For entries that stay `FAILED`, run the find wizard again for that value. It reuses all the
   entries that still work.

The exit code is 0 when nothing failed, so scripts can use it.

## Sending data to get a trainer made faster

If you want a trainer for a new game and someone else (a developer, or an AI assistant in a chat)
builds it, send them one file instead of answering questions one by one:

```
paradox-re.cmd collect --exe "C:\...\TheGame.exe"
paradox-re.cmd collect -p TheGame.exe          better: with the game running a loaded single-player save
```

It prints the path and size of `paradox-collect-<game>-<date>.zip`. Attach that file to the chat.
Run `collect --preview` first if you want to see what goes in; open `REPORT.md` in the zip to read
exactly what is shared. After a `find` run the wizard offers the same ("Pack this for sharing?").

What the zip contains:

| File | What |
| --- | --- |
| `REPORT.md` | Summary for the reader: game, exe version, size, PE timestamp, machine, sections, imports (graphics API, networking, Steam API), engine, anti-cheat, Steam app id, the profile and `cheats check` results, everything found so far, and a "What to do next" checklist. |
| `game.json` | The same facts as data. |
| `modules.txt` | With `-p`: the loaded modules (base, size, name; paths only for the game's own files). |
| `profile.toml`, `sigs.ini`, `trainer.json` | The game's profile and trainer files, if they exist. |
| `sessions/*.json` | Saved results for this game: find wizard results, scan sessions (the addresses and values of the candidates), pointer paths, access traces. |
| `write_sites.txt` | For each instruction that wrote a found value: about 24 bytes of code before and after it (hex and disassembly, read from the exe on disk) and a suggested, verified signature. |
| `unity_types.txt`, `unity_candidates.txt` | Unity Mono / .NET: the classes and fields of the game's assembly, and the likely cheat fields. |
| `strings.txt`, `rtti_classes.txt` | Class- and field-like names from the exe (capped). |

Privacy: the zip never contains memory dumps, only the values above. Every path is rewritten:
the install folder becomes `<GAME>`, your profile folder (and any `C:\Users\<name>`) `<USER>`,
this repository `<REPO>`. Your user name, the computer name, Steam account ids, Steam `userdata`
folders and e-mail addresses are replaced too. No environment variables and no other files are
included. The zip stays under 10 MB (`--max-mb`). If anti-cheat files are found in the install
folder, or an anti-cheat module is loaded, `collect` does not read the running game at all; the
static facts are still collected, and the report says the game cannot be supported.

## Scripted use of the wizard (answers file)

`find --answers answers.json` runs the wizard without prompts. Every prompt is read from the file.
Missing optional keys use their defaults; a missing required key is an error.

```json
{
  "process": "Game.exe",
  "name": "treasury", "object": "country",
  "type": "f64", "value": "12345.5",
  "rounds": ["12370.5", "increased", "+25", {"op": "inc_by", "value": "25", "delay": 2.0}],
  "max_candidates": 1,
  "confirm": {"value": "54321.25", "accept": true, "restore": true},
  "trace": {"mode": "write", "duration": 15, "max_hits": 500},
  "method": "auto",
  "names": {"root": "g_game", "links": ["game_off_world", "world_off_countries"],
            "field": "country_off_treasury"},
  "group": "Economy", "build": "v1348",
  "sigs": "../../supremeruler2030/data/sigs.ini",
  "report": "treasury.json"
}
```

* `rounds` are used one per narrowing step, until `max_candidates` remain. A round's `delay`
  waits before that scan (time for a running game to change the value).
* `confirm: false` skips the test write and uses candidate `pick` (after sorting heap and
  game-module addresses first). When more than `max_candidates` are left after the last round, the
  wizard stops with an error unless `pick` is given: guessing would build signatures for an
  arbitrary address. With a test write, a Ctrl+C or an error before the answer restores the
  original value.
* `method`: `auto` tries the code first and falls back to a pointer scan; `code` uses the code
  only; `pointers` skips the code analysis.
* `type: "auto"` with `types: [...]` lists the types to try.
* `--sync` turns the player's actions into a handshake. At each one the wizard prints
  `ACTION <event> <json>` and waits for a line on stdin. The events are `change` (before a
  narrowing scan), `confirm` (after the test write; answer `yes` or `no`), `use` (before a trace),
  `used` (after it) and `done`. A driver program can act in the game and then answer.
* From Python: `paradox_re.wizard.run_wizard(answers, hook=fn)` calls `fn(event, info)` at the
  same points. For `confirm` the hook may return True or False. `tests/test_e2e.py` drives the
  wizard this way.

## Safety

* **Only use Paradox RE on games you own, in single-player or offline mode.** Never attach it to
  online or multiplayer sessions, and never to games protected by anti-cheat (EasyAntiCheat,
  BattlEye, Vanguard and others). Debugging or writing to such a process can get your account
  banned, and it breaks the terms of service.
* Paradox RE opens processes only when you name them (`-p`, a profile or the wizard). Handles are
  read-only unless a command writes (`write`, `scan write/freeze`, the wizard's test write).
* `access` and the wizard's step 5 attach the Windows debugger. They always restore the debug
  registers and detach on time-out, Ctrl+C, Ctrl+Break, closing the console window, or errors,
  and the game is never killed (kill-on-exit is off). Do not end the Paradox RE process from Task
  Manager during a trace: nothing can run then, so the game keeps the breakpoints and crashes the
  next time it touches the value.
  If it happens anyway, run `paradox-re.cmd access -p Game.exe clear` before you touch the value.
* Static commands (`sig`, `update`, `pe`, `sigs`, `engine`, `collect` and `cheats` without `-p`)
  only read files. They never modify them. `collect -p` reads the module list and, through
  `cheats check`, the trainer's values; it refuses to open a game with anti-cheat.
* `PARADOX_RE_DENY=Game.exe;Other.exe` makes Paradox RE refuse to open those processes at all.
  The test suite uses it to keep the real game out of reach.
* Save the game before you write test values or freeze anything.

## Troubleshooting

| Problem | What to do |
| --- | --- |
| `cannot open pid ...: Access is denied` | Run the console as administrator, or the game runs under another user. |
| `... is on the PARADOX_RE_DENY deny list` | The process is excluded on purpose; remove it from `PARADOX_RE_DENY` if that is wrong. |
| `N processes named Game.exe` | Pass the pid: `-p 1234` (see `ps`). |
| The first scan finds nothing | Check the type: money is often `f64`, counts `i32`, percentages `f32`. Displayed values may be rounded or scaled (x100, thousands): start with `?` and narrow with increased/decreased. |
| Too many candidates | Do more rounds. Change the value by an unusual amount and type the exact new value. |
| The test value does not show in the game | That address is a copy (display cache). Answer `n`; the wizard tries the next candidate. |
| The trace finds no instruction | Make the game really change the value during the trace (unpause, end a turn). The wizard then offers a trace of reads as well. |
| "pointer path from a single run" note | The code did not show a global, so a pointer scan was used. Restart the game and run the printed `pointers rescan` command to confirm the path. |
| `verification failed ...; nothing was written` | The exe on disk differs from the running build (patch pending, or a different exe in `--exe`). Restart the game after updating, or pass the right exe. |
| A signature says `Ambiguous` | Use `sig make --max-len 96`, or anchor on another instruction (`access` lists them). |
| Slow scans | Build the native accelerator (`native\build.bat`); `doctor` must show it as loaded. |
| `--profile` paths "not found" | `paradox-re.cmd profiles NAME` shows the resolved paths; fix them in the `.toml` file. |
| The game crashes when it touches a value after Paradox RE was killed during a trace | Leftover hardware breakpoints. Run `paradox-re.cmd access -p Game.exe clear`. |
| Scan results in stack memory that change constantly | Use `--memory heap` (private memory without thread stacks) instead of `private` or `all`. |
| `cheats check` says `signatures not resolved: no exe on disk` | Pass `--exe`, set `exe` in the profile, or add `-p` to use the running module's file. |
| `cheats check`: `value X: cannot evaluate` | A pointer on the way is null or unreadable in this run (for example no game loaded yet). Load a save and check again. |
| `collect` says "anti-cheat found" | The game ships EasyAntiCheat, BattlEye or similar. Paradox Trainers does not support it; do not attach any tool. |
| `engine` says `custom` for a known engine | Pass the real game exe (for Unreal the `*-Win64-Shipping.exe`), not a launcher in another folder. |
| `cheats add` refuses with an error | The message names the rule (see docs/platform/CHEAT_FILE.md). Fix the arguments, or use `--force` to add it anyway and fix the file later. |

## Development

* Layout: `paradox_re/` (package), `native/` (C accelerator), `tests/` (unittest),
  `paradox_re/profiles/` (game profiles). `CONTRACTS.md` describes the module ownership, the
  shared APIs and the safety rules for contributors.
* `cli.py` builds the command line. Feature modules plug in through `register_commands`. The
  wizard lives in `wizard.py`.
* `unreal.py` (Unreal Engine reflection tables; needs capstone) has a made-up game built in memory
  as its fixture (`tests/test_unreal.py`); set `PARADOX_RE_UNREAL_EXE` to also test a real exe.
* `java.py` (Java class reader) is tested on classes the test puts together (`tests/test_java.py`).
* `pdb.py` (debug information reader) has a made-up file built in memory as its fixture
  (`tests/test_pdb.py`).
* `engine.py` (engine detection), `peinfo.py` (PE32/PE32+ facts: imports, version resource, RTTI,
  strings), `dotnet.py` (ECMA-335 metadata reader) and `collect.py` (the bundle, its privacy
  scrubbing and REPORT.md) are stdlib only. `tests/test_collect.py` builds fake game folders under
  `.work/` and compiles a small C# assembly with the .NET Framework's `csc.exe` when it exists.
* Cheat files: `cheatfile.py`. `docs/platform/cheatfile.schema.json` is generated by `cheats schema
  -o`; `tests/test_cheatfile.py` fails when it is stale and checks that the schema and the Python
  validator accept and reject the same files. `tests/data/target/` holds the test target's
  `sigs.ini` and `trainer.json`.
* Tests: `python -P -m unittest discover -s tests` from `tools\paradox-re`. They build the test
  target (`tests\target`) and the accelerator on demand, and only ever touch target processes
  they start themselves. Set `PARADOX_RE_NO_NATIVE=1` to test the pure-Python paths. Tests that
  need the real game exe (read only) skip themselves when it is missing or a different build.
* Scratch files go to `.work/` and sessions to `sessions/` (both gitignored).
