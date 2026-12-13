# Paradox RE - module contracts

This file is the shared agreement between the people (and agents) working on Paradox RE in
parallel. It lists who owns which file, the shared APIs everybody may rely on, and the APIs each
feature module promises to the others. If you need something that is not here, do not edit a file
you do not own: implement it privately in your own module and raise the request (see "Changing a
contract" at the end).

## 1. Hard safety rules (apply to code and to tests)

* Never attach to, read, write, debug, suspend or kill a process you did not start yourself. The
  user's real game (for example `SupremeRuler2030.exe`) may be running while you work.
* Dynamic features are tested only against the test target (`tests/target`), launched through
  `tests/helpers.py` and stopped by that helper (its own child, by handle/PID).
* `tests/helpers.py` adds `SupremeRuler2030.exe` to the `PARADOX_RE_DENY` list; `Process` refuses to
  open denied names. Never remove that from tests.
* Static analysis may read game executables on disk; never modify them.
* Open targets by PID in tests (`Process.open(t.pid)`). Never open by the shared name `target.exe`,
  because other test runs may have their own instance. Use `TargetProcess(unique_name=True)` when a
  test must open by name.
* Write only inside `tools/paradox-re`. Scratch files go under `.work/` (gitignored), saved user
  sessions under `sessions/` (gitignored).

## 2. Ownership

| Path | Owner | Notes |
| --- | --- | --- |
| `paradox_re/__init__.py`, `__main__.py`, `cli.py` | integrator | command line; feature commands plug in (section 5) |
| `paradox_re/wizard.py` | integrator | the `find` wizard (section 6.6) |
| `paradox_re/profiles/` | integrator | profile loader (`__init__.py`) and game profiles (`*.toml`) |
| `paradox_re/process.py`, `winapi.py`, `types.py`, `util.py` | scaffold | frozen shared core |
| `paradox_re/pe.py`, `sigsfile.py`, `sigdsl.py` | scaffold | frozen shared core |
| `paradox_re/native.py` | scaffold | frozen loader |
| `native/pre_native.h`, `native/pre_native.c`, `native/build.bat` | scaffold | frozen (ABI) |
| `native/scan.c` | scanner agent | exports `pre_scan_*` only |
| `native/pointers.c` | pointer agent | exports `pre_ptr_*` only |
| `paradox_re/scan.py` | scanner agent | |
| `paradox_re/pointers.py` | pointer agent | |
| `paradox_re/access.py` | access agent | |
| `paradox_re/sigmaker.py`, `sigmaker_index.py`, `paradox_re/updater.py` | signatures agent | |
| `tests/helpers.py`, `tests/target/*`, `tests/data/*` | scaffold | frozen |
| `tests/test_<module>.py` | owner of `<module>` | e.g. `tests/test_scanner.py` |
| `tests/test_e2e.py` | integrator | wizard, update workflow and CLI end to end |
| `CONTRACTS.md`, `README.md`, `requirements.txt`, `.gitignore`, `paradox-re.cmd` | integrator | |

A feature module may contain any private helpers it needs (prefix them with `_`). Extra files are
allowed only with the owner's module name as prefix (for example `paradox_re/scan_session.py`,
`tests/test_scan_native.py`), so two agents never create the same file.

## 3. Shared core API (frozen, safe to depend on)

All user-facing errors derive from `util.ParadoxError`; the CLI prints them as `error: <message>`
and exits 1 without a traceback.

### 3.1 `paradox_re.process`

```python
Process.open(target: int | str, write: bool = False) -> Process   # pid, "1234" or exe name
Process(pid: int, write: bool = False)
p.pid, p.name, p.path, p.writable, p.handle   # handle: PROCESS_QUERY_INFORMATION|PROCESS_VM_READ
                                               # (+ PROCESS_VM_WRITE|PROCESS_VM_OPERATION if write)
p.close(); with Process.open(...) as p: ...; p.is_running()

p.modules(refresh=False) -> list[Module]      # sorted by base; Module(name, base, size, path, end, contains())
p.module(name) -> Module | None               # case-insensitive, extension optional
p.main_module -> Module
p.module_at(addr) -> Module | None
p.symbolize(addr) -> str                       # "game.exe+0x1A40" or "0x00001234ABCD"

p.regions(start=0, end=USER_SPACE_END, readable=True, writable=None, executable=None,
          types=None) -> Iterator[Region]      # committed only, ascending, clipped to [start, end)
p.region_at(addr) -> Region | None
# Region(base, size, protect, state, type, alloc_base, alloc_protect) with .end .readable .writable
#        .executable .is_image .is_private .is_mapped .protection ("rw-", "r-x", ...) .type_name

p.read(addr, n) -> bytes                       # raises MemoryAccessError (has .address, .size)
p.try_read(addr, n) -> bytes | None            # None unless fully readable
p.read_into(addr, ctypes_buf, size=None, offset=0) -> int   # no-copy read, returns bytes read
p.read_value(addr, vt) / p.try_read_value(addr, vt) / p.read_values(addr, vt, count)
p.read_ptr / try_read_ptr / read_i32 / read_u32 / read_u64 / read_f32 / read_f64 / read_cstring
p.write(addr, data, force=False)               # force: temporarily lifts page protection
p.write_value(addr, vt, value)

p.follow_chain(base, offsets) -> int | None    # Cheat Engine semantics, see 3.7
p.eval_address("[[game.exe+0x10]+8]+0x20") -> int   # hex numbers, module names, [..] = deref
p.threads() -> list[int]

list_processes() -> list[ProcessInfo(pid, ppid, name, threads)]; find_pids(name); process_name(pid)
add_target_argument(parser); open_from_args(args, write=False)   # standard "-p NAME|PID" option
```

Environment: `PARADOX_RE_DENY` (names that must never be opened), `PARADOX_RE_PROCESS` (default
`-p` target for the CLI).

Rights beyond read/write (debugging, thread contexts, suspend) are not requested by `Process`; the
module that needs them opens its own handles (the access module does this).

### 3.2 `paradox_re.types`

`ValueType` members `I8 U8 I16 U16 I32 U32 I64 U64 F32 F64` with `.code` (native `PRE_VT_*`),
`.size`, `.fmt` (struct, little-endian), `.signed`, `.is_float`, `.is_int`, `.short` ("i32"),
`.min`, `.max`, `.is_dsl_width`; `ValueType.parse_name("float")`, `from_code(n)`, `names()`;
`vt.parse(text)`, `vt.check(v)`, `vt.wrap(v)`, `vt.pack(v)`, `vt.unpack(data, offset=0)`,
`vt.format(v, hex=False)`. Tuples `INT_TYPES`, `FLOAT_TYPES`, `DSL_WIDTHS` (i8..u32, the widths the
resolve DSL can read).

### 3.3 `paradox_re.pe`

`PEImage.from_file(path)`, `PEImage.from_process(proc, module)`, `PEImage.from_mapped(bytes)`. The
image is held in loader layout (`img.img`, indexed by RVA). Attributes `base` (load base or
preferred base), `image_base`, `load_base`, `timestamp`, `size_of_image`, `entry_rva`, `sections`
(`Section(name, va, vsize, raw_ptr, rsize, chars)` with `.end .executable .writable .is_code
.contains()`). Methods `section(name)`, `section_of(rva)`, `section_name(rva)`, `text()` ->
(begin, end) RVAs of the range the trainer scans, `code_ranges()`, `rva_to_offset`,
`offset_to_rva`, `rva_to_va`, `va_to_rva`, `in_image`, `is_static(rva, n)` (read-only file-backed),
`read(rva, n)`, `u8/i32/u32/u64`, `functions()` / `function_of(rva)` (.pdata), `exports()`.

### 3.4 `paradox_re.sigsfile`

Lossless reader/writer of the trainer's `data/sigs.ini` (the format of `sigs::LoadFile` /
`sigs::SaveFile`). `SigsFile.load(path)`, `.parse(text)`, `.create()`; `sf.entries`, `sf.names()`,
`sf.get(name)`, `sf[name]`, `name in sf`, `len(sf)`, `sf.groups()`, `sf.preamble`, `sf.warnings`;
edits `sf.add(entry, after=None, replace=False)`, `sf.insert_comment(name, lines)` (comment block
above a section), `sf.remove(name)`, `sf.rename(old, new)` or
assign fields of an entry; output `sf.dumps()`, `sf.save(path=None)` (atomic).

`SigEntry(name, group="", desc="", pattern="", resolve="", kind="address", required=False, rva=0,
extra=[])`; `.is_value`; `.problems` (parse problems). Unchanged files round-trip byte for byte;
edits rewrite only the lines that changed; new entries use the canonical layout (key padded to 8,
` = `, `EncodeValue` quoting) and are placed after the last entry of their group (or at the end
with a `; ---- Group` divider).

File policy of the shipped file (keep it when generating entries): entries that have a pattern carry
no `rva` key; `desc` records the build-specific result as `[v<build> RVA 0x...]` for reference only.

### 3.5 `paradox_re.sigdsl`

A faithful port of the trainer's pattern scanner and resolve DSL (`src/core/sigs.cpp`):

```python
Pattern(text_or_tokens); Pattern.from_bytes(data, wildcards=()); pat.tokens (-1 = wildcard)
str(pat) -> "48 8B 05 ? ? ? ?"; pat.fixed; pat.bytes_and_mask(); pat.matches_at(data, off)
pat.find_all(data, start=0, end=None, limit=None) -> list[int]   # native when available
resolve_at(resolve, match, read, base=0, manual_rva=0, is_value=False) -> int   # ResolveError
check_resolve(resolve, is_value, manual_rva=0) -> list[str]     # static syntax problems
resolve_entry(entry, image, read=None, base=None, scan_range=None) -> SigResult
# SigResult(name, status, result, match, matches, error, ok); status one of
# "Ok", "Not found", "Ambiguous", "Bad resolve", "Manual", "Deferred" (static deref of runtime data)
```

Trainer semantics that generated signatures must respect: the pattern is matched only in the
module's `.text` (`PEImage.text()`), it must match exactly once (counting stops at 64), steps are
`+N -N rip4 rip4+K(K<=16) call deref rva i8 u8 i16 u16 i32 u32`, `kind = value` needs exactly one
width step as the last step, `kind = address` results must be non-zero. A signature is valid only
if `resolve_entry` gives status `Ok` with `matches == 1` and the expected result.

### 3.6 `paradox_re.native` and `paradox_re.util`

`native.available()`, `native.error()`, `native.info()`, `native.bind(name, restype, argtypes)`
(returns `None` when the DLL or the export is missing), `native.buffer_address(data)`,
`native.find_pattern(...)`, status codes `OK E_NOTIMPL E_ARG E_SPACE`. Environment:
`PARADOX_RE_NO_NATIVE=1` forces the Python fallbacks, `PARADOX_RE_NATIVE_DLL=<path>` loads another
build. The DLL is loaded from a per-process shadow copy, so rebuilding never fails on a locked file.

`util`: `TOOL_ROOT`, `WORK_DIR`, `SESSIONS_DIR`, `NATIVE_DIR`, `work_path(*parts)`, `ensure_dir`;
`ParadoxError`, `die`, `warn`; `parse_int` (decimal/0x), `parse_hex` (addresses, also WinDbg
backtick form), `fmt_hex`, `fmt_addr` (0x + 12 digits), `fmt_size`, `hexdump`, `bytes_to_hex`;
`format_table` / `print_table(headers, rows, align="lrr...")`, `print_kv(pairs)`; `run_main`.

`winapi` holds the ctypes prototypes the core uses. A feature module that needs further Win32 APIs
(for example the debug API in `access.py`) declares them in its own module.

### 3.7 Pointer chain semantics (used everywhere)

Cheat Engine style: `p = [module_base + base_rva]`; for every offset except the last `p = [p + off]`;
the address is `p + last offset`. The text form is the `eval_address` syntax, e.g.
`[[[target.exe+0x35D30]+0x8]+0x10]+0x88` for base RVA 0x35D30 and offsets (0x8, 0x10, 0x88).
The test target's truth file stores chains in exactly this form (section 7).

## 4. Native accelerator (`native/`)

* `build.bat [out.dll]` compiles `pre_native.c scan.c pointers.c` into one DLL with
  `/W4 /WX /O2 /MT`; default output `native/pre_native.dll`. It is safe to run concurrently.
* ABI (full text in `pre_native.c`): plain C exports, x64 default calling convention; the DLL never
  touches another process: Python reads memory and passes `(buffer, length, base address)`;
  caller-owned buffers with explicit capacity; return `>= 0` count or `< 0` `PRE_E_*` status; no
  state between calls; value types are `PRE_VT_*` codes (= `ValueType.code`).
* Owners change only their own `.c` file and keep every export prefixed (`pre_scan_*` in `scan.c`,
  `pre_ptr_*` in `pointers.c`); internal helpers are `static`. Signatures of your own exports may
  change as long as your Python module changes in the same step. Do not touch `pre_native.h` or
  bump `PRE_ABI_VERSION`.
* The initial stubs (documented at the top of `scan.c` / `pointers.c`) return `PRE_E_NOTIMPL`.
* Keep your `.c` file compiling at all times: the other agent builds it too. Write complete file
  versions; while iterating build a private copy and point the loader at it:
  `native\build.bat .work\scan\pre_native.dll` + `set PARADOX_RE_NATIVE_DLL=...\.work\scan\pre_native.dll`.
  If a build fails in the other agent's file, wait and retry; never edit it.
* Every native path must have a pure-Python fallback producing identical results, used when
  `native.bind` returns `None` or the export returns `E_NOTIMPL`. Tests compare both paths.
  numpy is not available and must not be installed.

## 5. Command line

`python -P -m paradox_re <command>` (with `tools/paradox-re` on `PYTHONPATH`: `-P` does not add the
current directory) or `paradox-re.cmd <command>`, which sets `PYTHONPATH` itself.

Commands built by `cli.py`: `find` (wizard.py), `ps`, `modules`, `regions`, `sig` (profile-aware
front end of sigmaker: `make`, `global`, `function`, `string`, `verify`), `update` (front end of
updater: old/new exe + sigs.ini -> updated sigs.ini + report), `read`, `write`, `pe`, `sigs`,
`profiles`, `doctor`. `--profile NAME` is accepted anywhere on the command line (or
`PARADOX_RE_PROFILE`): `cli.main` makes it the active profile (`profiles.active()`) and, for the
duration of the command, its process the default `-p` (`PARADOX_RE_PROCESS`).

A feature module plugs in by defining:

```python
def register_commands(subparsers) -> None:
    p = subparsers.add_parser("scan", help="...")      # its reserved top-level name
    ...
    p.set_defaults(func=handler)                        # handler(args) -> int exit code
```

`cli.py` imports `wizard`, `scan`, `pointers`, `access`, `sigmaker`, `updater` if they exist and
calls `register_commands`. Reserved top-level command names (use sub-commands below them as you like):

| Module | Command |
| --- | --- |
| wizard.py | `find` |
| scan.py | `scan` (sub-commands first, next, list, info, undo, sessions, delete, save, load, write (alias set), freeze, watch) |
| pointers.py | `pointers` (alias `ptr`) |
| access.py | `access` |
| sigmaker.py | `sigmake` (low level; `sig` is the front end) |
| updater.py | `refind` (low level; `update` is the front end) |

Output conventions: plain ASCII, no colour, no emoji; tables through `util.print_table`; addresses
via `fmt_addr`/`fmt_hex`, module-relative as `symbolize()`; values via `ValueType.format`;
progress and warnings to stderr, results to stdout; exit 0 success, 1 error (`ParadoxError`),
2 usage; target selection with `add_target_argument` / `open_from_args`; long lists capped with a
`--limit` option and a "N more" line.

## 6. Feature module contracts

Each provider implements at least these names with these meanings; consumers may rely on nothing
else from another feature module. Everything else is the owner's choice.

### 6.1 `paradox_re.scan` (scanner agent)

```python
OPS = ("exact", "range", "gt", "lt", "unknown",                      # first scan
       "changed", "unchanged", "increased", "decreased", "inc_by", "dec_by")  # next scan
class ScanSession:
    vtype: ValueType
    count: int                                    # current number of candidates
    def results(self, limit: int | None = None) -> list[tuple[int, int | float]]  # (address, value)
    def save(self, path: str) -> None
    @classmethod
    def load(cls, path: str) -> "ScanSession"
def first_scan(proc, vtype, op, a=None, b=None, *, writable_only=True, align=None,
               start=0, end=None, tolerance=None, progress=None) -> ScanSession
def next_scan(proc, session, op, a=None, b=None, *, tolerance=None, progress=None) -> ScanSession
```

Floats compare with a tolerance (default: rounded to the typed precision, e.g. `12.5` matches
values in `[12.45, 12.55)` unless `tolerance` is given). Must handle multi-GB processes in chunks
without holding all memory at once. Sessions live under `sessions/` by default. Test against the
target: find `treasury`, change it with `t.set`/`t.tick`, narrow to exactly the truth address.

### 6.2 `paradox_re.pointers` (pointer agent)

```python
@dataclass(frozen=True)
class PointerPath:
    module: str
    base_rva: int
    offsets: tuple[int, ...]
    def expression(self) -> str                   # eval_address syntax, section 3.7
    def resolve(self, proc) -> int | None         # proc.follow_chain(module base + base_rva, offsets)
    @classmethod
    def parse(cls, text: str) -> "PointerPath"    # accepts expression() output
class PointerMap:                                 # snapshot of "qword at A holds pointer V"
    def save(self, path: str) -> None
    @classmethod
    def load(cls, path: str) -> "PointerMap"
def build_pointer_map(proc, progress=None) -> PointerMap
def find_paths(proc, address, *, max_depth=5, max_offset=0x2000, modules=None, pmap=None,
               limit=1000, progress=None) -> list[PointerPath]     # best (shortest) first
def filter_paths(proc, paths, address) -> list[PointerPath]          # keep paths that still hit
```

Base pointers must lie in a module image (static data). Test: `find_paths` for the target's
`treasury` and `gold` contains `t.chain(name)`; after `t.realloc()` or with a second target run,
`filter_paths` keeps the true chain.

### 6.3 `paradox_re.access` (access agent)

```python
@dataclass
class AccessHit:
    address: int              # absolute address of the start of the accessing instruction
    module: str | None        # module containing it
    rva: int | None           # address - module base
    raw: bytes                # instruction bytes
    text: str                 # capstone text, e.g. "movsd qword ptr [rcx + 0x88], xmm0"
    access: str               # "read" or "write" (read-modify-write counts as "write")
    count: int                # times it fired
    data_address: int         # the watched address
    regs: dict                # register snapshot at the first hit ("rax".."r15", "rip", ...)
def find_accesses(pid_or_proc, address, size=4, mode="write", duration=5.0, max_hits=1000,
                  stop_event=None) -> list[AccessHit]   # mode "write" or "access" (read or write)
```

Implementation notes: debug API with hardware data breakpoints (DR0-DR3, DR7 RW bits) on every
thread, including threads created while tracing. Data breakpoints trap after the instruction:
report the instruction that caused the access, not the next one. Always clear the debug registers,
`DebugSetProcessKillOnExit(FALSE)` and `DebugActiveProcessStop` before returning, also on errors
and Ctrl+C; never leave the target suspended or killed. The debug loop must run on the thread that
called `DebugActiveProcess`. While the target is stopped at a debug event it cannot answer stdin
commands, so in tests drive it from another thread (`t.tick()`) or use `t.auto(ms)`.
Test: watching `treasury` with mode "write" and calling `t.tick()` finds an instruction inside the
truth function `sim_tick`; `t.set("treasury", ...)` finds one inside `apply_set`.

### 6.4 `paradox_re.sigmaker` (signatures agent)

```python
@dataclass
class SigCandidate:
    pattern: str              # sigdsl text, unique in image.text()
    resolve: str              # DSL steps
    kind: str                 # "address" | "value"
    match_rva: int            # RVA of the pattern match
    result: int               # expected result: RVA (address) or value (value)
    length: int               # pattern length in bytes
    notes: list[str]
    def to_entry(self, name, group="", desc="", required=False) -> SigEntry
def make_signature(image, insn_rva, *, want="auto", max_len=64) -> SigCandidate
    # insn_rva: instruction to anchor on. "address": rip-relative operand -> "+N rip4[+K]",
    # call/jmp rel32 -> "+N call"; "value": displacement/immediate of a memory operand
    # (e.g. struct offset 0x88 in "mov [rcx+0x88], eax") -> "+N i32" / "+N u8" ...
def make_for_address(image, target_rva, *, limit=10, max_len=64) -> list[SigCandidate]
    # code references to a static address (e.g. a PointerPath.base_rva), best first
```

Every candidate is verified with `sigdsl.resolve_entry(candidate.to_entry(...), image)` (status Ok,
one match, expected result) before it is returned. Patterns wildcard rip displacements, rel32
targets and 64-bit immediates (like `MakeSignature` in sigs.cpp) and must not contain the value a
`kind = value` entry reads. Inputs come from `AccessHit.rva` and `PointerPath.base_rva` (the
module image from `PEImage.from_file` or `PEImage.from_process`).

### 6.5 `paradox_re.updater` (signatures agent)

```python
@dataclass
class RefindResult:
    name: str
    old_status: str           # sigdsl status against the new image before repair
    status: str               # "ok" (still valid), "fixed", "failed"
    entry: SigEntry           # repaired entry (or the original when ok/failed)
    confidence: float         # 0..1
    method: str               # how it was re-found
    notes: list[str]
def refind(old_image, new_image, entry) -> RefindResult
def refind_file(sigs, old_image, new_image, names=None) -> list[RefindResult]
    # updates the SigsFile entries in place (only changed lines are rewritten)
```

Test with `tests/target/target.exe` (old) vs `target_v2.exe` (new): struct offsets change (for
example `Country.treasury` 24 -> 32, `World.countries` 16 -> 32) and code moves.

### 6.6 `paradox_re.wizard` (integrator)

```python
run_wizard(answers: dict | None = None, *, interactive=None, hook=None, sync=False, profile=None,
           out=None, inp=None) -> WizardResult
# WizardResult: name, vtype, address, location (Location: kind static|chain, module, root_rva,
#   root_deref, links [Link(offset, insn_rva, text, add)], index, field_offset, source, verified),
#   pointer_path (PointerPath), expression (sigs formula), entries [WizardEntry(role root|link|field|
#   value, entry: SigEntry, expected, state added|reused|replaced|dry-run, check, live)], sigs_path,
#   written, ok
slice_register(image, insn_rva, register) -> SliceResult | None   # static backward slice to a global
parse_round(text) -> (scan op, operands)
```

Uses only the contracts above plus `scan.first_scan/next_scan`, `access.trace_accesses`,
`pointers.search_paths/save_paths`, `sigmaker.make_signature/make_for_address/default_desc`,
`sigdsl.resolve_entry` and `SigsFile.insert_comment`. Every entry is verified against the exe on
disk before anything is written; entries that already exist with the same result are reused.

## 7. Test target and helpers

`tests/target/target.exe <truth.json>` (variant 1) and `target_v2.exe` (variant 2, simulated game
update) are built by `tests/target/build.bat`; `tests/helpers.py` builds them on demand.

The target allocates its data on the heap (addresses change per run, extra random allocations),
reachable only from two static globals:

* `g_game -> Game{world @+8} -> World{ticks u64 @+8, countries @+16, turn u32 @+24}
  -> Country[8] (56 bytes each; player index 2) {treasury f64 @+24, approval f32 @+32,
  population i32 @+36, tech i16 @+40, flags u8 @+42}`
* `g_session -> Session{player @+24} -> Player{inventory @+40} -> Inventory{gold i32 @+4,
  health f32 @+8, score i64 @+16, ammo u16 @+24, morale i8 @+26}` (three levels)

Offsets above are variant 1; always take them from the truth file. Initial player values: treasury
12345.5, approval 61.25, population 4812345, tech 7, flags 0x42, ticks 0, turn 1, gold 777,
health 87.5, score 9000000001, ammo 321, morale -5.

Commands on stdin (one reply line each, `ok ...` or `err ...`): `ping`, `get <name>`,
`set <name> <v>` (written by `ApplySet`), `add <name> <d>` (by `ApplyAdd`), `tick [n]` (runs
`SimTick`, which reads and writes the values: treasury += 25, population += 3, approval += 0.5,
ticks/turn += 1, gold += 1, score += gold, ammo -= 1, morale = health / 10), `auto <ms>`
(background ticks), `realloc` (moves the country array and inventory, rewrites truth), `dump`,
`quit`.

Truth file (JSON): `pid`, `variant`, `module`, `module_base`, `module_size`,
`globals.{g_game,g_session}.{rva,address}`, `functions.{sim_tick,apply_set,apply_add}.{rva,address}`,
`objects` (heap addresses), `player_index`, `country_count`, `struct_sizes`, `offsets`, and
`values.<name> = {type, address, value, chain: {module, base_rva, root, offsets}}`.

```python
import helpers                                   # first: sys.path + deny list
from paradox_re.process import Process

with helpers.TargetProcess(unique_name=True) as t:   # variant=2 for target_v2.exe
    with Process.open(t.pid) as p:
        p.read_value(t.address("treasury"), t.value_type("treasury"))   # 12345.5
    t.set("treasury", 500.25); t.add("gold", 5); t.tick(3); t.get("treasury")
    module, base_rva, offsets = t.chain("treasury")
    t.truth["functions"]["sim_tick"]["rva"]
    t.realloc(); t.reload_truth(); t.auto(10)
# on exit: "quit", then kill of the own child if needed; run directory removed
```

Also: `helpers.build_target()`, `helpers.build_native()`, `helpers.TARGET_EXE`,
`helpers.TARGET_V2_EXE`, `helpers.GAME_EXE` (read-only static tests; skip if missing),
`helpers.TOOL_ROOT`, `helpers.WORK_DIR`.

Tests run with `python -P -m unittest discover -s tests` from `tools/paradox-re`, must pass with and
without the native DLL (`PARADOX_RE_NO_NATIVE=1`), clean up after themselves, and should finish in
well under a minute per module.

## 8. Changing a contract

Frozen files change only through the scaffold owner. If you need a change (a new shared helper, a
target command, a fix in a core module), keep a private workaround in your own module and list the
requested change in your final report with the exact proposed diff; the integrator applies it.
