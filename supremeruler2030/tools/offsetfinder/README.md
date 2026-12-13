# Offset finder

Python tools for finding game addresses in `SupremeRuler2030.exe` and checking `data/sigs.ini`
against a new game build. They read the exe file on disk, so the game never has to run.

| Script | What it does |
|---|---|
| `verify_sigs.py` | Checks every signature in `data/sigs.ini` against the exe and prints a status table. Exits non-zero if a required one fails. |
| `re_query.py` | Searches strings and cross-references, disassembles functions, and builds signatures and ready-to-paste `sigs.ini` sections. |
| `re_index.py` | Builds the cross-reference index that `re_query.py` uses. You rarely need to run it yourself, because `re_query.py` builds the index on first use. |
| `offsetlib.py` | Shared code: PE mapping, the pattern scanner, the `sigs.ini` parser and the resolve DSL. |

## Setup

```powershell
python -m pip install -r tools\offsetfinder\requirements.txt
```

You need Python 3.11 or newer. Run the scripts with `python -P` (new in 3.11) so that Python
does not import modules from the current folder.

The scripts look for the game in the default Steam folder:
`C:\Program Files (x86)\Steam\steamapps\common\Supreme Ruler 2030\SupremeRuler2030.exe`.
If yours is somewhere else, pass `--exe <path>` or set it once for the session:

```powershell
$env:SR2030_EXE = 'D:\SteamLibrary\steamapps\common\Supreme Ruler 2030\SupremeRuler2030.exe'
```

| Option | Environment variable | Default |
|---|---|---|
| `--exe` | `SR2030_EXE` | Steam install path above |
| `--index` / `--out` | `SR2030_IDX` | `tools/offsetfinder/cache/<exe>_<PE timestamp>.idx` |
| `--sigs` | `PARADOX_SIGS` | `data/sigs.ini` |

The index file is named after the exe's PE timestamp. After a game update, the next query builds
a new index automatically (about 30 seconds).

## Workflow after a game patch

1. **Check what broke.**

   ```powershell
   python -P tools\offsetfinder\verify_sigs.py
   ```

   ```
   NAME                    GROUP      REQ  STATUS       HITS  RESULT           NOTE
   country_table           Countries  yes  OK           1     rva 0xF3C200     -> .data
   country_treasury_field  Countries  yes  NOT FOUND    0     -                pattern not found
   ```

   | Status | Meaning |
   |---|---|
   | `OK` | Exactly one match, and the resolve steps worked. |
   | `MANUAL` | The pattern failed or is empty, so the manual `rva =` override is used. Check that the value still fits this build. `--strict` counts this as a failure. |
   | `NOT FOUND` | The bytes are gone. The function changed, so you need a new signature. |
   | `AMBIGUOUS` | More than one match. Make the pattern longer. |
   | `BAD RESOLVE` | One match, but the resolve steps fail or point outside the exe. The entry can also be malformed. |

   Other flags: `--failed` lists only the problems, and `--json` prints machine-readable output.
   A `deref` of writable data can only be followed while the game runs. Those signatures still
   show `OK`, with a note.

2. **Find the code again.** Strings rarely change between builds, so they are the easiest anchor:

   ```powershell
   python -P tools\offsetfinder\re_query.py str "treasury"         # strings + the code that uses them
   python -P tools\offsetfinder\re_query.py fn 523AEB               # disassemble that function
   python -P tools\offsetfinder\re_query.py xref F3AF80             # who reads/writes this global
   python -P tools\offsetfinder\re_query.py globals 523AEB          # globals the function touches
   python -P tools\offsetfinder\re_query.py callers 523823          # who calls this function
   ```

   All addresses are RVAs in hex (the offset from the image base `0x140000000`).

3. **Generate the new entry.** Point `ini` at the instruction that uses what you need:

   ```powershell
   # the global/string/function the instruction references (kind = address)
   python -P tools\offsetfinder\re_query.py ini 523AEB cheat_treasury_str --group Countries --required
   # a struct field offset or immediate inside the instruction (kind = value)
   python -P tools\offsetfinder\re_query.py ini 523BD7 country_treasury_field --value --group Countries
   ```

   The tool builds the shortest unique pattern. RIP-relative displacements and branch targets are
   wildcarded, and so is the value itself for `--value`, so the signature keeps working when the
   offset moves. It also works out the `resolve` steps and checks the result with the same resolver
   that `verify_sigs.py` uses. Paste the output into `data/sigs.ini`, replacing the old section.

4. **Verify again** with `verify_sigs.py`, then copy `data/sigs.ini` next to `Paradox.dll` (or
   rebuild). Inside the game, you can reload and edit signatures on the **Offsets** page without
   restarting.

## Other commands

```text
re_query.py sig <rva> [maxlen]   shortest unique signature for the instruction at rva
re_query.py scan <ida-sig>       where does a signature match?  e.g.  scan 48 8D 15 ? ? ? ? 48 8B CB
re_query.py bytes <rva> [n]      raw bytes
re_query.py callees <rva>        calls made by the function containing rva
```

## sigs.ini format (short version)

The full definition is in `src/core/core.h`. `verify_sigs.py` follows the same rules as the DLL.

```ini
[country_table]
group    = Countries
desc     = Pointer to the country record array
pattern  = 48 8B 05 ? ? ? ? 48 63 C9     ; '?' = any byte; scanned in .text, must match once
resolve  = +3 rip4                        ; steps applied to the match address
kind     = address                        ; address | value
required = 1                              ; features depending on it stay off if it fails
rva      = 0x123456                       ; optional manual fallback (RVA)
```

| Step | Effect on the cursor (starts at the match) |
|---|---|
| `+N` / `-N` | Move by N bytes (decimal or `0x` hex). |
| `rip4` | The cursor is on a disp32: `cursor = cursor + 4 + disp32`. |
| `rip4+K` | Same, for instructions with K more bytes after the disp32 (e.g. an imm8: `rip4+1`). |
| `call` | The cursor is on `E8`/`E9`: `cursor = cursor + 5 + rel32`. |
| `deref` | `cursor = *(uint64*)cursor`. Only works at runtime for writable data. |
| `i8 u8 i16 u16 i32 u32` | Read an immediate. That number becomes the result (`kind = value`). |
| `rva` | Ignore the match and use the `rva =` key. |
